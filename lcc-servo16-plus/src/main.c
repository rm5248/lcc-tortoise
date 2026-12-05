/*
 * SPDX-License-Identifier: GPL-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/can.h>
#include <zephyr/drivers/eeprom.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/drivers/led.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/device.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/console/console.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_uart.h>

#include "firmware_upgrade.h"
#include "lcc.h"
#include "lcc-event.h"
#include "lcc-memory.h"
#include "lcc-memory-map.h"
#include "servo16-config.h"
#include "cdi.h"
#include "pca9685_board.h"
#include "servo16-output-state.h"
#include "power-handler.h"
#include "partition_utils.h"
#include "lua_embedded.h"

#include "dcc-packet-parser.h"
#include "app_version.h"

LOG_MODULE_REGISTER(servo16_main, LOG_LEVEL_DBG);

const struct device *const can_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_canbus));
static struct lcc_can_frame lcc_rx;
static struct lcc_context* lcc_ctx;

static struct gpio_callback blue_button_cb_data;
static struct gpio_callback gold_button_cb_data;

const struct gpio_dt_spec green_led = GPIO_DT_SPEC_GET(DT_ALIAS(greenled), gpios);
const struct gpio_dt_spec blue_led = GPIO_DT_SPEC_GET(DT_ALIAS(blueled), gpios);
const struct gpio_dt_spec gold_led = GPIO_DT_SPEC_GET(DT_ALIAS(goldled), gpios);

K_THREAD_STACK_DEFINE(tx_stack, 512);
struct k_thread tx_thread_data;
k_tid_t tx_thread_tid;
CAN_MSGQ_DEFINE(rx_msgq, 55);
CAN_MSGQ_DEFINE(tx_msgq, 12);

K_MSGQ_DEFINE(button_msgq, sizeof(uint8_t), 10, 1);

static struct adc_readings power_readings;

const struct lcc_memory_segment memory_segments[] = {
	{
		.space = 253,
		.space_flags = 0,
		.low_address = 0,
		.high_address = sizeof(servo16_state.pwm_boards_config),
		.memory = &servo16_state.pwm_boards_config,
	},
	{
		.space = 251,
		.space_flags = 0,
		.high_address = sizeof(servo16_state.name_desc),
		.memory = &servo16_state.name_desc,
	},
	{
		.space = 250,
		.space_flags = 0,
		.high_address = sizeof(servo16_state.servo_config),
		.memory = &servo16_state.servo_config,
	},
	{
		.space = 249,
		.space_flags = 0,
		.high_address = sizeof(servo16_state.led_config),
		.memory = &servo16_state.led_config,
	},
	{
		.space = 248,
		.space_flags = 0,
		.high_address = sizeof(servo16_state.bank_config),
		.memory = &servo16_state.bank_config,
	},
	{
		.space = 247,
		.space_flags = 0,
		.high_address = sizeof(servo16_state.current_voltage),
		.memory = &servo16_state.current_voltage,
	},
	{ .space = 0 },
};

static void blink_led_green();
K_THREAD_DEFINE(green_blink, 512, blink_led_green, NULL, NULL, NULL,
		7, 0, 0);

static void blink_led_green(){
	while(1){
		uint64_t diff = k_cycle_get_32() - servo16_state.last_rx_dcc_message;

		if(k_cyc_to_ms_ceil32(diff) < 500){
			// Receiving DCC signal, double blink
			gpio_pin_set_dt(&green_led, 1);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&green_led, 0);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&green_led, 1);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&green_led, 0);
			k_sleep(K_MSEC(1500));
		}else{
			// No DCC signal, single blink
			gpio_pin_set_dt(&green_led, 1);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&green_led, 0);
			k_sleep(K_MSEC(1500));
		}

		gpio_pin_toggle_dt(&blue_led);
		gpio_pin_toggle_dt(&gold_led);
	}
}

char *state_to_str(enum can_state state)
{
	switch (state) {
	case CAN_STATE_ERROR_ACTIVE:
		return "error-active";
	case CAN_STATE_ERROR_WARNING:
		return "error-warning";
	case CAN_STATE_ERROR_PASSIVE:
		return "error-passive";
	case CAN_STATE_BUS_OFF:
		return "bus-off";
	case CAN_STATE_STOPPED:
		return "stopped";
	default:
		return "unknown";
	}
}

static void can_frame_send_thread(void *unused1, void *unused2, void *unused3)
{
	static struct can_frame tx_frame;
	struct can_bus_err_cnt err_cnt = {0, 0};
	enum can_state state;

	while(1){
		if(k_msgq_get(&tx_msgq, &tx_frame, K_FOREVER) == 0){
			int err = can_get_state(can_dev, &state, &err_cnt);
			if(err != 0){
				printf("Can't get CAN state\n");
				continue;
			}

			if(state == CAN_STATE_BUS_OFF){
				printf("CAN bus off, dropping packet\n");
				continue;
			}

			int stat = can_send(can_dev, &tx_frame, K_FOREVER, NULL, NULL );
			if(stat < 0){
				printf("Unable to send: %d\n", stat);
			}
		}
	}
}

static int lcc_write_cb(struct lcc_context*, struct lcc_can_frame* lcc_frame){
	static struct can_frame zephyr_can_frame_tx;
	memset(&zephyr_can_frame_tx, 0, sizeof(zephyr_can_frame_tx));
	zephyr_can_frame_tx.id = lcc_frame->can_id;
	zephyr_can_frame_tx.dlc = lcc_frame->can_len;
	zephyr_can_frame_tx.flags = CAN_FRAME_IDE;
	memcpy(zephyr_can_frame_tx.data, lcc_frame->data, 8);

	if(k_msgq_put(&tx_msgq, &zephyr_can_frame_tx, K_NO_WAIT) < 0){
		return LCC_ERROR_TX;
	}

	return LCC_OK;
}

static void init_can_txrx(){
	const struct can_filter filter = {
			.flags = CAN_FILTER_IDE,
			.id = 0x0,
			.mask = 0
	};
	int filter_id;

	filter_id = can_add_rx_filter_msgq(can_dev, &rx_msgq, &filter);
	printf("Filter ID: %d\n", filter_id);

	tx_thread_tid = k_thread_create(&tx_thread_data,
				tx_stack,
				K_THREAD_STACK_SIZEOF(tx_stack),
				can_frame_send_thread, NULL, NULL, NULL,
				0, 0,
				K_NO_WAIT);
	if (!tx_thread_tid) {
		printf("ERROR spawning tx thread\n");
	}
}

static void update_power_readings(){
	// Get a new reading and convert it to big-endian LCC format
	powerhandle_current_volts_mv(&power_readings);
	power_readings.current = __builtin_bswap32(power_readings.current);
	power_readings.vin_mv = __builtin_bswap32(power_readings.vin_mv);
	power_readings.volts_mv = __builtin_bswap32(power_readings.volts_mv);
}

static void reboot(struct lcc_memory_context* ctx){
	configuration_flusher_force_write_if_dirty(&servo16_state.config_flusher);
	sys_reboot(SYS_REBOOT_COLD);
}

static void write_dirty_segment(int space){
	LOG_INF("Writing dirty segment %d", space);
	if(space == 253){
		if(partition_util_save_eeprom(DEVICE_DT_GET(DT_ALIAS(eeprom_0)),
				servo16_state.eeprom_offsets.segment_253_offset,
				&servo16_state.pwm_boards_config,
				sizeof(servo16_state.pwm_boards_config)) < 0){
			LOG_ERR("Unable to save EEPROM");
		}
	}else if(space == 251){
		if(partition_util_save_eeprom(DEVICE_DT_GET(DT_ALIAS(eeprom_0)),
				servo16_state.eeprom_offsets.segment_251_offset,
				&servo16_state.name_desc,
				sizeof(servo16_state.name_desc)) < 0){
			LOG_ERR("Unable to save EEPROM");
		}
	}else if(space == 250){
		if(partition_util_save_eeprom(DEVICE_DT_GET(DT_ALIAS(eeprom_0)),
				servo16_state.eeprom_offsets.segment_250_offset,
				&servo16_state.servo_config,
				sizeof(servo16_state.servo_config)) < 0){
			LOG_ERR("Unable to save EEPROM");
		}
	}else if(space == 249){
		if(partition_util_save_eeprom(DEVICE_DT_GET(DT_ALIAS(eeprom_0)),
				servo16_state.eeprom_offsets.segment_249_offset,
				&servo16_state.led_config,
				sizeof(servo16_state.led_config)) < 0){
			LOG_ERR("Unable to save EEPROM");
		}
	}
}

static void factory_reset(struct lcc_memory_context* ctx){
	struct Servo16PlusGlobals global;

	if(partition_util_load_eeprom(DEVICE_DT_GET(DT_ALIAS(eeprom_0)), 256, &global, sizeof(global)) < 0){
		printf("ERR: unable to load from EEPROM!  Will not do a factory reset\n");
		return;
	}

	if(global.base_lcc_event_address == 0 || global.base_lcc_event_address == 0xFFFFFFFFFFFFFFFFull){
		global.base_lcc_event_address = servo16_state.lcc_id << 16;
	}

	memset(&servo16_state.pwm_boards_config, 0, sizeof(servo16_state.pwm_boards_config));
	memset(&servo16_state.servo_config, 0, sizeof(servo16_state.servo_config));
	memset(&servo16_state.led_config, 0, sizeof(servo16_state.led_config));
	memset(&servo16_state.name_desc, 0, sizeof(servo16_state.name_desc));

	for(int x = 0; x < NUM_EXPANSION_BOARDS; x++){
		servo16_state.pwm_boards_config[x].address = 0x40 + x;
		servo16_state.pwm_boards_config[x].board_type = BOARD_TYPE_SERVO;

		for(int output = 0; output < 16; output++){
			for(int event = 0; event < 6; event++){
				servo16_state.servo_config[x][output].events[event].BE_event_id = __builtin_bswap64(global.base_lcc_event_address++);
				servo16_state.servo_config[x][output].events[event].BE_servo_position = __builtin_bswap16(1000);

				servo16_state.led_config[x][output].events[event].BE_event_id = __builtin_bswap64(global.base_lcc_event_address++);
			}
		}
	}

	write_dirty_segment(253);
	k_sleep(K_MSEC(2));
	write_dirty_segment(251);
	k_sleep(K_MSEC(2));
	write_dirty_segment(250);
	k_sleep(K_MSEC(2));
	write_dirty_segment(249);
	LOG_INF("Done all dirty");
	log_flush();
	LOG_INF("Done flush");
}

static uint64_t load_lcc_id(){
	uint64_t ret = 0;
	int do_reboot = 0;

	if(partition_util_load_eeprom(DEVICE_DT_GET(DT_ALIAS(eeprom_0)), 0, &ret, sizeof(ret)) < 0){
		printf("ERROR: Unable to read EEPROM!\n");
		k_panic();
	}

	// Check to see if the first 8 bytes are 0xFF.  If so, we assume the data is uninitialized
	const uint8_t mem[8] = {
			0xFF, 0xFF, 0xFF, 0xFF,
			0xFF, 0xFF, 0xFF, 0xFF
	};
	if(memcmp(&ret, mem, 8) == 0){
		uint64_t new_id = 0;
		int valid = 0;

		console_getline_init();

		// Do any birthing checks here to see if it's good or bad

		while(!valid){
			printf("LCC ID blank!  Please input lower 2 bytes of LCC ID as a single hex string followed by enter:\n");
			char id_buffer[32];
			char* console_data = console_getline();
			printf("console line: %s\n", console_data);
			new_id = strtoull(console_data, NULL, 16);
			new_id = new_id & 0xFFFF;
			new_id = new_id | (0x02020204ull << 16);
			lcc_node_id_to_dotted_format(new_id, id_buffer, sizeof(id_buffer));

			printf("New node ID will be %s.  Type 'y'<ENTER> to accept\n", id_buffer);
			console_data = console_getline();
			printf("response: %s\n", console_data);
			if(console_data[0] == 'y'){
				valid = 1;
				ret = new_id;
			}
		}

		printf("Going to save to EEPROM\n");
		if(partition_util_save_eeprom(DEVICE_DT_GET(DT_ALIAS(eeprom_0)), 0, &ret, sizeof(ret)) < 0){
			printf("ERROR: Unable to save EEPROM!\n");
			k_panic();
		}

		// Do a 'factory reset' to make sure everything is initialized
		printf("Do factory reset\n");
		factory_reset(NULL);
		do_reboot = 1;
	}

out:
	if(do_reboot){
		printf("Birthing complete, rebooting...\n");
		sys_reboot(SYS_REBOOT_COLD);
	}

	return ret;
}

static void parse_button(uint8_t* button){
	if((uint8_t)button[0] != (uint8_t)(~button[1])){
		printf("bytes are not complements: ignore\n");
		return;
	}

	int button_up = button[0] & (0x01 << 7);
	int button_number = button[0] & 0x0F;

	LOG_DBG("Button number %d is: %s\n", button_number, button_up ? "up" : "down");
}

static void main_loop(){
	enum btn_parse_state{
		BUTTON_BYTE0,
		BUTTON_BYTE1
	};

	struct k_poll_event poll_data[3];
	struct k_timer alias_timer;
	struct can_frame rx_frame;
	uint8_t button_bytes[2];
	enum btn_parse_state button_parse_state = BUTTON_BYTE0;
	struct k_timer button_clear_timer;
	struct k_timer query_power_timer;

	k_poll_event_init(&poll_data[0],
			K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
			K_POLL_MODE_NOTIFY_ONLY,
			&rx_msgq);
	k_poll_event_init(&poll_data[1],
			K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
			K_POLL_MODE_NOTIFY_ONLY,
			&servo16_state.dcc_decoder_stm32.readings);
	k_poll_event_init(&poll_data[2],
			K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
			K_POLL_MODE_NOTIFY_ONLY,
			&button_msgq);

	k_timer_init(&alias_timer, NULL, NULL);
	k_timer_start(&alias_timer, K_MSEC(250), K_NO_WAIT);
	k_timer_init(&button_clear_timer, NULL, NULL);
	k_timer_init(&query_power_timer, NULL, NULL);
	k_timer_start(&query_power_timer, K_MSEC(250), K_MSEC(250));

	while (1) {
		int rc = k_poll(poll_data, ARRAY_SIZE(poll_data), K_MSEC(250));

		if(k_timer_status_get(&button_clear_timer) > 0){
			// Timer expired, clear out our parsing state for the button
			button_parse_state = BUTTON_BYTE0;
		}

		if(k_timer_status_get(&query_power_timer) > 0){
			update_power_readings();
		}

		if(poll_data[0].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE){
			// Receive a CAN frame if there is any
			while(k_msgq_get(&rx_msgq, &rx_frame, K_NO_WAIT) == 0){
				memset(&lcc_rx, 0, sizeof(lcc_rx));
				lcc_rx.can_id = rx_frame.id;
				lcc_rx.can_len = rx_frame.dlc;
				memcpy(lcc_rx.data, rx_frame.data, 8);

				lcc_context_incoming_frame(lcc_ctx, &lcc_rx);
			}
			poll_data[0].state = K_POLL_STATE_NOT_READY;
		}else if(poll_data[1].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE){
			uint32_t timediff;
			while(k_msgq_get(&servo16_state.dcc_decoder_stm32.readings, &timediff, K_NO_WAIT) == 0){
				if(dcc_decoder_polarity_changed(servo16_state.dcc_decoder_stm32.dcc_decoder, timediff) == 1){
					dcc_decoder_pump_packet(servo16_state.dcc_decoder_stm32.dcc_decoder);
				}
			}
			poll_data[1].state = K_POLL_STATE_NOT_READY;
		}else if(poll_data[2].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE){
			uint8_t byte;
			while(k_msgq_get(&button_msgq, &byte, K_NO_WAIT) == 0){
				if(button_parse_state == BUTTON_BYTE0){
					button_bytes[0] = byte;
					button_parse_state = BUTTON_BYTE1;
				}else{
					button_bytes[1] = byte;
					parse_button(button_bytes);
					button_parse_state = BUTTON_BYTE0;
				}

				k_timer_start(&button_clear_timer, K_MSEC(500), K_NO_WAIT);
				poll_data[2].state = K_POLL_STATE_NOT_READY;
			}
		}

		if(k_timer_status_get(&alias_timer) > 0 &&
		    lcc_context_current_state(lcc_ctx) == LCC_STATE_INHIBITED){
		    int stat = lcc_context_claim_alias(lcc_ctx);
		    if(stat == LCC_ERROR_ALIAS_TX_NOT_EMPTY){
		    	k_timer_start(&alias_timer, K_MSEC(500), K_NO_WAIT);
		    	continue;
		    }
		    if(stat != LCC_OK){
		      // If we were unable to claim our alias, we need to generate a new one and start over
		      lcc_context_generate_alias(lcc_ctx);
		      k_timer_start(&alias_timer, K_MSEC(250), K_NO_WAIT);
		    }else{
		      printf("Claimed alias %X\n", lcc_context_alias(lcc_ctx) );
		    }
		}
	}
}

static int tx_queue_size_cb(struct lcc_context*){
	return k_msgq_num_free_get(&tx_msgq);
}

static void splash(){
	printf("lcc-servo-16plus\n");
	printf("  Version: " APP_VERSION_STRING);
	printf("  Rev: R" CONFIG_BOARD_REVISION "\n");

	struct mcuboot_img_header versions[2];
	struct mcuboot_img_sem_ver semver[2] = {0};

	if(boot_read_bank_header(FIXED_PARTITION_ID(slot0_partition), &versions[0], sizeof(struct mcuboot_img_header)) == 0){
	  semver[0] = versions[0].h.v1.sem_ver;
	}
	if(boot_read_bank_header(FIXED_PARTITION_ID(slot1_partition), &versions[1], sizeof(struct mcuboot_img_header)) == 0){
	  semver[1] = versions[1].h.v1.sem_ver;
	}

	printf("  This slot version: %d.%d.%d\n", semver[0].major, semver[0].minor, semver[0].revision);
	printf("  Secondary slot version: %d.%d.%d\n", semver[1].major, semver[1].minor, semver[1].revision);
}

static int test_servo(){
	const struct pwm_dt_spec pwm = PWM_DT_SPEC_GET_BY_IDX(DT_NODELABEL(builtin), 0);
	const struct pwm_dt_spec pwm2 = PWM_DT_SPEC_GET_BY_IDX(DT_NODELABEL(builtin), 2);
	const struct gpio_dt_spec oe_pin = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), oe_gpios);
//	const struct led_dt_spec pwm_led = LED_DT_SPEC_GET_BY_IDX(DT_NODELABEL(n2), 0);
	int DOWN = 0;
	int dir = 0;
	int UP = 1;
	int min_pulse = PWM_USEC(700);
	int max_pulse = PWM_USEC(2500);
	int STEP = PWM_USEC(100);
	int pulse_width = min_pulse;
	int ret;

	gpio_pin_configure_dt(&oe_pin, GPIO_OUTPUT_INACTIVE);

	gpio_pin_set_dt(&oe_pin, 1);

	if (!pwm_is_ready_dt(&pwm)) {
		printf("Error: PWM device %s is not ready\n", pwm.dev->name);
		return 0;
	}

	while (1) {
//		printf("setting pulse %d\n", pulse_width);
//		ret = pwm_set_pulse_dt(&pwm, pulse_width);
		if (ret < 0) {
			printf("Error %d: failed to set pulse width\n", ret);
			return 0;
		}

		if (dir == DOWN) {
			pwm_set_pulse_dt(&pwm, min_pulse);
			pwm_set_pulse_dt(&pwm2, min_pulse);
//			if (pulse_width <= min_pulse) {
//				dir = UP;
//				pulse_width = min_pulse;
//			} else {
//				pulse_width -= STEP;
//			}
		} else {
			pwm_set_pulse_dt(&pwm, max_pulse);
			pwm_set_pulse_dt(&pwm2, max_pulse);
//			pulse_width += STEP;
//
//			if (pulse_width >= max_pulse) {
//				dir = DOWN;
//				pulse_width = max_pulse;
//			}
		}
		dir = !dir;

		k_sleep(K_SECONDS(3));
	}

	return 1;
}

static void incoming_event(struct lcc_context* ctx, uint64_t event_id){
//	pca9685_board_handle_event(&servo16_state.boards[0], event_id);
	for(int idx = 0; idx < 4; idx++){
		struct Board* board = &servo16_state.boards[idx];
		int board_type = board->config->board_type;

		if(!board->ok){
			continue;
		}

		for(int out = 0; out < 16; out++){
//			output_state_perform_action(&board->output_state[out], board_type, event_id);
		}
	}

	LOG_DBG("Incoming event ID %llX", event_id);
	emblua_incoming_event(event_id);
}

static void incoming_dcc(struct dcc_decoder* decoder, const uint8_t* packet_bytes, int len){
	servo16_state.last_rx_dcc_message = k_cycle_get_32();
}

static void accy_cb(struct dcc_packet_parser* parser, uint16_t accy_number, enum dcc_accessory_direction accy_dir){
	printf("Accy %d to dir %d\n", accy_number, accy_dir);
}

static void blue_button_pressed(const struct device *dev, struct gpio_callback *cb,
		    uint32_t pins)
{
	int blue_value = gpio_pin_get_dt(&servo16_state.blue_button);

	printf("blue %d\n", blue_value);
}

static void gold_button_pressed(const struct device *dev, struct gpio_callback *cb,
		    uint32_t pins)
{
	int gold_value = gpio_pin_get_dt(&servo16_state.gold_button);

	printf("gold %d\n", gold_value);
}

static void enable_powersupplies(){
	struct gpio_dt_spec oe_gpio = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), oe_gpios);
	struct gpio_dt_spec powersupply_gpio = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), powersupply_gpios);
	struct gpio_dt_spec i2c_enable_gpio = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), i2c_enable_gpios);

	gpio_pin_configure_dt(&oe_gpio, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&powersupply_gpio, GPIO_OUTPUT_INACTIVE);
	gpio_pin_configure_dt(&i2c_enable_gpio, GPIO_OUTPUT_INACTIVE);

	gpio_pin_set_dt(&oe_gpio, 1);
	gpio_pin_set_dt(&powersupply_gpio, 1);
	gpio_pin_set_dt(&i2c_enable_gpio, 1);
}

static void uart_irq_handler(const struct device* dev, void* user_data){
	static uint8_t buffer[8];

	while(uart_irq_update(dev) && uart_irq_is_pending(dev)){
		if(uart_irq_rx_ready(dev)){
			int recv_len = uart_fifo_read(dev, buffer, sizeof(buffer));
			if(recv_len < 0){
				continue;
			}

			for(int x = 0; x < recv_len; x++){
				k_msgq_put(&button_msgq, &buffer[x], K_NO_WAIT);
			}
		}
	}
}

static void initialize_button_board(){
	const struct device* const button_uart = DEVICE_DT_GET(DT_NODELABEL(usart1));

	if (!device_is_ready(button_uart)) {
		printf("Button UART not ready\n");
		return;
	}

	uart_irq_callback_set(button_uart, uart_irq_handler);
	uart_irq_rx_enable(button_uart);
}

static void memory_space_written(struct lcc_memory_map* map, uint8_t space, uint32_t offset, uint32_t len){
	configuration_flusher_set_dirty(&servo16_state.config_flusher, space);

	if(space == 253){
		add_all_events_consumed(lcc_context_get_event_context(lcc_ctx));
	}else if(space == 251){
		lcc_context_set_simple_node_name_description(lcc_ctx,
				servo16_state.name_desc.node_name,
				servo16_state.name_desc.node_description);
	}
}

static void test_eeprom(){
	static char foo_data[64];
	const char* fake_data = "farts farts farts";

	const struct device* const dev = DEVICE_DT_GET(DT_ALIAS(eeprom_0));
	if(!dev){
		printf("can't find eeprom??\n");
		return;
	}

	// read memory
	eeprom_read(dev, 0, &foo_data, sizeof(foo_data));
	foo_data[63] = 0;
	printf("eeprom memory: %s\n", foo_data);

//	// write out memory
//	memset(foo_data, 0, sizeof(foo_data));
//	strcpy(foo_data, fake_data);
//	eeprom_write(dev, 0, foo_data, strlen(foo_data));
//
//
//	// zero out our memory and then read it back
//	memset(foo_data, 0, sizeof(foo_data));
//	eeprom_read(dev, 0, &foo_data, sizeof(foo_data));
//
//	printf("foo data: %s\n", foo_data);
}

int main(void)
{
	int ret;

	// Sleep for a bit before we start to allow power to become stable and
	// to make sure that our daughter boards come up
	// This is probably not needed, but it shouldn't hurt.
	// This will also give other devices on the network a chance to come up.
	k_sleep(K_MSEC(500));

	splash();
	uint64_t lcc_id = load_lcc_id();

	{
		char buffer[40];
		lcc_node_id_to_dotted_format(lcc_id, buffer, sizeof(buffer));
		printf("LCC ID: %s\n", buffer);
	}

	enable_powersupplies();

	if (!device_is_ready(can_dev)) {
		printf("CAN: Device %s not ready.\n", can_dev->name);
		return 0;
	}

	ret = can_start(can_dev);
	if(ret != 0){
		printf("Can't start CAN\n");
		return 0;
	}

	init_can_txrx();

	struct lcc_context* ctx = lcc_context_new();
	lcc_ctx = ctx;
	lcc_context_set_unique_identifer( ctx,
			lcc_id );
	lcc_context_set_simple_node_information(ctx,
			"Snowball Creek Electronics",
			"Servo16 Plus",
			"R" CONFIG_BOARD_REVISION,
			APP_VERSION_STRING);

	lcc_context_set_write_function( ctx, lcc_write_cb, tx_queue_size_cb );
	struct lcc_event_context* evt_ctx = lcc_event_new(ctx);

	lcc_event_set_incoming_event_function(evt_ctx, incoming_event);

	lcc_datagram_context_new(ctx);
	struct lcc_memory_context* mem_ctx = lcc_memory_new(ctx);
	lcc_memory_set_cdi(mem_ctx, cdi, sizeof(cdi), 0);
	lcc_memory_set_reboot_function(mem_ctx, reboot);
	lcc_memory_set_factory_reset_function(mem_ctx, factory_reset);
	struct lcc_memory_map* mem_map = lcc_memory_map_new(mem_ctx, memory_segments);
	lcc_memory_map_set_written_callback(mem_map, memory_space_written);

	firmware_upgrade_init(ctx);

	configuration_flusher_init(&servo16_state.config_flusher, memory_segments, ARRAY_SIZE(memory_segments));
	configuration_flusher_set_write_callback(&servo16_state.config_flusher, write_dirty_segment);

	int stat = lcc_context_generate_alias( ctx );
	if(stat < 0){
		printf("error: can't gen alias: %d\n", stat);
		return 0;
	}

	init_state(lcc_id);

	// Init our callbacks
	//gpio_init_callback(&gold_button_cb_data, gold_button_pressed, BIT(lcc_tortoise_state.gold_button.pin));
	//gpio_add_callback(lcc_tortoise_state.gold_button.port, &gold_button_cb_data);
	//gpio_init_callback(&blue_button_cb_data, blue_button_pressed, BIT(lcc_tortoise_state.blue_button.pin));
	//gpio_add_callback(lcc_tortoise_state.blue_button.port, &blue_button_cb_data);

	// Load all of our configs
	if(load_config() == 2){
		// flash is empty, do a factory reset
		factory_reset(NULL);
	}

	// inintialize all of our daughterboards now that we have loaded the config
	// that includes their address
	init_all_daughterboards();

	// Initialize the starting state of all of the outputs
	init_start_state();

	// Now that we have initialized the outputs, enable the outputs on the PCA9685
	output_enable();

	lcc_context_set_simple_node_name_description(lcc_ctx,
			servo16_state.name_desc.node_name,
			servo16_state.name_desc.node_description);
	add_all_events_consumed(evt_ctx);

	dcc_decoder_init(&servo16_state.dcc_decoder_stm32);
	dcc_decoder_set_packet_callback(servo16_state.dcc_decoder_stm32.dcc_decoder, incoming_dcc);
	dcc_decoder_set_packet_parser(servo16_state.dcc_decoder_stm32.dcc_decoder, servo16_state.dcc_decoder_stm32.packet_parser);

	dcc_packet_parser_set_accessory_cb(servo16_state.dcc_decoder_stm32.packet_parser, accy_cb);

	powerhandle_init();

	// initialize the button board
	initialize_button_board();

	// Init button callbacks
	gpio_init_callback(&gold_button_cb_data, gold_button_pressed, BIT(servo16_state.gold_button.pin));
	gpio_add_callback(servo16_state.gold_button.port, &gold_button_cb_data);
	gpio_init_callback(&blue_button_cb_data, blue_button_pressed, BIT(servo16_state.blue_button.pin));
	gpio_add_callback(servo16_state.blue_button.port, &blue_button_cb_data);

	printf("board 0 type: %d\n", servo16_state.boards[0].config->board_type);

//	test_eeprom();

//	printf("servooutput: %d\n", sizeof(struct BoardOutput));
//	printf("servoevent: %d\n", sizeof(struct BoardEvent));
//	printf("minpulse offset: %d\n", offsetof(struct BoardOutput, BE_min_pulse));
//	printf("maxpulse offset: %d\n", offsetof(struct BoardOutput, BE_max_pulse));
//	printf("events offset: %d\n", offsetof(struct BoardOutput, events));
//	printf("events size: %d\n", sizeof(servo16_state.pwm_boards_config[0].outputs[0].events));
//	printf("outputs offset:%d\n", offsetof(struct BoardConfig, outputs));

	// Initialize our lua interpreter
	LOG_DBG("Initialize lua");
	emblua_init(servo16_state.lua_script);

	// switch 1
	lcc_event_add_event_consumed(evt_ctx, 0x0101020000ff0008ull);
	lcc_event_add_event_consumed(evt_ctx, 0x0101020000ff0009ull);

	// Start the shell once we have initialized everything
	const struct shell *sh = shell_backend_uart_get_ptr();
	shell_start(sh);

	main_loop();
//	test_servo();

	return 0;
}

