/*
 * SPDX-License-Identifier: GPL-2.0
 */

#include <stdio.h>
#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/can.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/console/console.h>

#include "lcc-gridconnect.h"
#include "computer_to_can.h"
#include "can_to_computer.h"
#include "dcc-decode-stm32.h"
#include "dcc_to_computer.h"
#include "firmware_upgrade.h"

#include "lcc.h"
#include "lcc-common.h"
#include "lcc-memory.h"
#include "lcc-datagram.h"
#include "lcc-memory-map.h"
#include "cdi.h"

#include "partition_utils.h"
#include "dcc-decoder.h"
#include "dcc-packet-parser.h"
#include "lcc-link-config.h"

#include <zephyr/app_version.h>

USBD_DEVICE_DEFINE(lcc_link_usbd,
		   DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)),
		   0x0483, 0x5740);

USBD_DESC_LANG_DEFINE(lcc_link_lang);
USBD_DESC_MANUFACTURER_DEFINE(lcc_link_mfr, "Snowball Creek Electronics");
USBD_DESC_PRODUCT_DEFINE(lcc_link_product, "LCC Link");

USBD_DESC_CONFIG_DEFINE(lcc_link_fs_cfg_desc, "FS Configuration");
USBD_CONFIGURATION_DEFINE(lcc_link_fs_config, 0, 100, &lcc_link_fs_cfg_desc);

struct tx_remain_buffer{
	uint8_t buffer[64];
	int len;
};

const struct device *const can_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_canbus));
const struct device *const can_usb_dev = DEVICE_DT_GET(DT_NODELABEL(cdc_acm_can));
const struct device *const dcc_usb_dev = DEVICE_DT_GET(DT_NODELABEL(cdc_acm_dcc));
const struct device *const console_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

static struct computer_to_can computer_to_can;
static struct can_to_computer can_to_computer;
static struct dcc_to_computer dcc_to_computer;
static uint32_t last_rx_dcc_msg;
static uint32_t last_rx_can_msg = 0;
static uint32_t last_tx_can_msg = 0;
struct lcc_context* lcc_ctx = NULL;
struct dcc_decoder_stm32 dcc_decode_ctx;
struct lcc_link_config lcc_link_data;
struct tx_remain_buffer tx_remain;

static void blink_status_led();
static void blink_activity_led();
K_THREAD_DEFINE(status_blink, 512, blink_status_led, NULL, NULL, NULL,
		7, 0, 0);
K_THREAD_DEFINE(activity_blink, 512, blink_activity_led, NULL, NULL, NULL,
		7, 0, 0);

//struct lcc_memory_segment{
//    uint8_t space;
//    uint8_t space_flags;
//    uint32_t low_address;
//    uint32_t high_address;
//    void* memory;
//};
const struct lcc_memory_segment memory_segments[] = {
		{
				.space = 251,
				.space_flags = 0,
				.low_address = 0,
				.high_address = sizeof(struct node_info_segment),
				.memory = &lcc_link_data.node_info,
		},
		{
				.space = 253,
				.space_flags = 0,
				.low_address = 0,
				.high_address = 1, //sizeof(struct dcc_decoding_info), // <-- min size to write needs to be 8, but we only have 1 byte
				.memory = &lcc_link_data.dcc_decoding_info,
		},
		{
				.space = 0,
				.space_flags = 0,
				.low_address = 0,
				.high_address = 0,
				.memory = NULL,
		}
};
static void memory_space_written(struct lcc_memory_map* map, uint8_t space, uint32_t offset, uint32_t len);

// VID:PID
// 0483:5740
// This VID/PID combination is what is used by ST for their 'Virtual COM port'
// it is also used by RR-cirkits

static void irq_handler_can_usb(const struct device *dev, void *user_data){
	static uint8_t buffer[64];
	struct tx_remain_buffer* remain_buffer = user_data;

	for (uart_irq_update(dev); uart_irq_is_pending(dev) > 0; uart_irq_update(dev)) {
		if (uart_irq_rx_ready(dev)) {
				int recv_len, rb_len;

				recv_len = uart_fifo_read(dev, buffer, sizeof(buffer));
				if (recv_len < 0) {
//						LOG_ERR("Failed to read UART FIFO");
					recv_len = 0;
				}

				rb_len = computer_to_can_append_data(&computer_to_can, buffer, recv_len);
				if (rb_len < recv_len) {
					printf("Drop %u rx bytes.  recv len %d rb len %d\n", recv_len - rb_len, recv_len, rb_len);
				}
		}

		if (uart_irq_tx_ready(dev)) {
			int rb_len, send_len;

			if(remain_buffer->len){
				rb_len = remain_buffer->len;
				memcpy(buffer, remain_buffer->buffer, rb_len);
			}else{
				rb_len = ring_buf_get(&can_to_computer.ringbuf_outgoing, buffer, sizeof(buffer));
				if (!rb_len) {
	//				printf("Ring buffer empty, disable TX IRQ");
					uart_irq_tx_disable(dev);
					continue;
				}
			}

			send_len = uart_fifo_fill(dev, buffer, rb_len);
			if (send_len < rb_len) {
				int bytes_remain = rb_len - send_len;
				memcpy(remain_buffer->buffer, buffer + sizeof(buffer) - bytes_remain, bytes_remain);
				remain_buffer->len = bytes_remain;
			}else{
				// data was able to be transmitted
				memset(remain_buffer, 0, sizeof(struct tx_remain_buffer));
			}
		}
	}
}

static void irq_handler_dcc_usb(const struct device *dev, void *user_data){
	static uint8_t buffer[64];

	for (uart_irq_update(dev); uart_irq_is_pending(dev) > 0; uart_irq_update(dev)) {
			if (uart_irq_rx_ready(dev)) {
					int recv_len, rb_len;

					recv_len = uart_fifo_read(dev, buffer, sizeof(buffer));
					if (recv_len < 0) {
	//						LOG_ERR("Failed to read UART FIFO");
						recv_len = 0;
					};
					// Drop it on the floor, since we can't do anything with DCC data(yet).
					// We may eventually allow you to configure the DCC packet filter
			}


			if (uart_irq_tx_ready(dev)) {
				int rb_len, send_len;

				rb_len = ring_buf_get(&dcc_to_computer.ringbuf_outgoing, buffer, sizeof(buffer));
				if (!rb_len) {
	//				printf("Ring buffer empty, disable TX IRQ");
					uart_irq_tx_disable(dev);
					continue;
				}

				send_len = uart_fifo_fill(dev, buffer, rb_len);
				if (send_len < rb_len) {
					printf("Drop %d bytes\n", rb_len - send_len);
				}

	//			printf("ringbuf -> tty fifo %d bytes\n", send_len);
			}
		}
}

static void blink_status_led(){
	const struct gpio_dt_spec status_led = GPIO_DT_SPEC_GET(DT_NODELABEL(status_led), gpios);

	while(1){
		uint64_t diff = k_cycle_get_32() - last_rx_dcc_msg;

		if(k_cyc_to_ms_ceil32(diff) < 500){
			// Receiving DCC signal, double blink
			gpio_pin_set_dt(&status_led, 1);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&status_led, 0);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&status_led, 1);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&status_led, 0);
			k_sleep(K_MSEC(1500));
		}else{
			// No DCC signal, single blink
			gpio_pin_set_dt(&status_led, 1);
			k_sleep(K_MSEC(100));
			gpio_pin_set_dt(&status_led, 0);
			k_sleep(K_MSEC(1500));
		}
	}
}

static void blink_activity_led(){
	const struct gpio_dt_spec rx_led = GPIO_DT_SPEC_GET(DT_NODELABEL(rx_led), gpios);
	const struct gpio_dt_spec tx_led = GPIO_DT_SPEC_GET(DT_NODELABEL(tx_led), gpios);

	if (!gpio_is_ready_dt(&rx_led)) {
		return;
	}

	if (!gpio_is_ready_dt(&tx_led)) {
		return;
	}

	if(gpio_pin_configure_dt(&rx_led, GPIO_OUTPUT) < 0){
		return;
	}
	if(gpio_pin_configure_dt(&tx_led, GPIO_OUTPUT) < 0){
		return;
	}

	while(1){
		uint64_t diff_tx = k_cycle_get_32() - last_tx_can_msg;
		uint64_t diff_rx = k_cycle_get_32() - last_rx_can_msg;
		int blinked = 0;

		if(k_cyc_to_ms_ceil32(diff_tx) < 25){
			gpio_pin_set_dt(&tx_led, 1);
			blinked = 1;
		}
		if(k_cyc_to_ms_ceil32(diff_rx) < 25){
			gpio_pin_set_dt(&rx_led, 1);
			blinked = 1;
		}

		if(blinked){
			k_sleep(K_MSEC(50));
			gpio_pin_set_dt(&tx_led, 0);
			gpio_pin_set_dt(&rx_led, 0);
		}
		k_sleep(K_MSEC(20));
	}
}

static void incoming_dcc(struct dcc_decoder* decoder, const uint8_t* packet_bytes, int len){
	last_rx_dcc_msg = k_cycle_get_32();

	// Check to see if we should add this packet
	if(len == 3 && !lcc_link_data.dcc_decoding_info.pass_idle_packets){
		// if this is an idle packet, drop it
		const uint8_t idle_packet[] = { 0xFF, 0x00, 0xFF };
		if(memcmp(packet_bytes, idle_packet, 3) == 0){
			return;
		}
	}

	dcc_to_computer_add_packet(&dcc_to_computer, packet_bytes, len);
}

static int do_usb_init(){
	int ret;

	if (!device_is_ready(can_usb_dev)) {
		printf("CDC ACM device not ready\n");
		return -1;
	}

	if (!device_is_ready(dcc_usb_dev)) {
		printf("CDC ACM device not ready\n");
		return -1;
	}

	ret = usbd_add_descriptor(&lcc_link_usbd, &lcc_link_lang);
	if (ret) return ret;

	ret = usbd_add_descriptor(&lcc_link_usbd, &lcc_link_mfr);
	if (ret) return ret;

	ret = usbd_add_descriptor(&lcc_link_usbd, &lcc_link_product);
	if (ret) return ret;

	ret = usbd_add_configuration(&lcc_link_usbd, USBD_SPEED_FS, &lcc_link_fs_config);
	if (ret) return ret;

	ret = usbd_register_all_classes(&lcc_link_usbd, USBD_SPEED_FS, 1, NULL);
	if (ret) return ret;

	usbd_device_set_code_triple(&lcc_link_usbd, USBD_SPEED_FS,
				    USB_BCC_MISCELLANEOUS, 0x02, 0x01);

	ret = usbd_init(&lcc_link_usbd);
	if (ret) return ret;

	ret = usbd_enable(&lcc_link_usbd);
	return ret;
}

static void reboot(struct lcc_memory_context* ctx){
	sys_reboot(SYS_REBOOT_COLD);
}

static void factory_reset(struct lcc_memory_context* ctx){
	memset(&lcc_link_data.dcc_decoding_info, 0, sizeof(lcc_link_data.dcc_decoding_info));
	memset(&lcc_link_data.node_info, 0, sizeof(lcc_link_data.node_info));

	lcc_link_data.dcc_decoding_info.pass_idle_packets = 1;
	memory_space_written(NULL, 251, 0, 0);
	memory_space_written(NULL, 253, 0, 0);
}

static uint64_t load_lcc_id(){
	uint64_t ret = 0;
	int do_reboot = 0;

	const struct flash_area* lcc_storage_area = NULL;
	int id = PARTITION_ID(lcc_partition);

	if(flash_area_open(id, &lcc_storage_area) < 0){
		return 1;
	}

	if(flash_area_read(lcc_storage_area, 0, &ret, sizeof(ret)) < 0){
		return 1;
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

		// Do our birthing checks to validate that the outputs and inputs are working
//		smtc8_birthing();

		while(!valid){
			printf("LCC ID blank!  Please input lower 2 bytes of LCC ID as a single hex string followed by enter:\n");
			char id_buffer[32];
			char* console_data = console_getline();
			printf("console line: %s\n", console_data);
			new_id = strtoull(console_data, NULL, 16);
			new_id = new_id & 0xFFFF;
			new_id = new_id | (0x02020202ull << 16);
			lcc_node_id_to_dotted_format(new_id, id_buffer, sizeof(id_buffer));

			printf("New node ID will be %s.  Type 'y'<ENTER> to accept\n", id_buffer);
			console_data = console_getline();
			printf("response: %s\n", console_data);
			if(console_data[0] == 'y'){
				valid = 1;
				ret = new_id;
			}
		}

		flash_area_write(lcc_storage_area, 0, &ret, sizeof(ret));

		// Do a 'factory reset' to make sure everything is initialized
		factory_reset(NULL);
		do_reboot = 1;
	}

out:
	flash_area_close(lcc_storage_area);

	if(do_reboot){
		printf("Birthing complete, rebooting...\n");
		sys_reboot(SYS_REBOOT_COLD);
	}

	return ret;
}

static void splash(){
	printf("LCC-Link starting up\n");
	printf("  Version: " APP_VERSION_STRING "\n");

	struct mcuboot_img_header versions[2];
	struct mcuboot_img_sem_ver semver[2] = {0};

	if(boot_read_bank_header(PARTITION_ID(slot0_partition), &versions[0], sizeof(struct mcuboot_img_header)) == 0){
	  semver[0] = versions[0].h.v1.sem_ver;
	}
	if(boot_read_bank_header(PARTITION_ID(slot1_partition), &versions[1], sizeof(struct mcuboot_img_header)) == 0){
	  semver[1] = versions[1].h.v1.sem_ver;
	}

	printf("  This slot version: %d.%d.%d\n", semver[0].major, semver[0].minor, semver[0].revision);
	printf("  Secondary slot version: %d.%d.%d\n", semver[1].major, semver[1].minor, semver[1].revision);
}

static void init_dcc(){
	dcc_to_computer_init(&dcc_to_computer, dcc_usb_dev);
	dcc_decoder_init(&dcc_decode_ctx);
//	dcc_decoder_set_packet_callback(dcc_decode_ctx.dcc_decoder, incoming_dcc);
	uart_irq_callback_set(dcc_usb_dev, irq_handler_dcc_usb);

	dcc_decoder_set_packet_callback(dcc_decode_ctx.dcc_decoder, incoming_dcc);
}

static void parse_from_computer(struct computer_to_can* computer_to_can){
	static struct can_frame rx_frame;
	static struct lcc_can_frame lcc_rx;

	while(k_msgq_get(computer_to_can_parsed_queue(computer_to_can), &rx_frame, K_NO_WAIT) == 0){
		memset(&lcc_rx, 0, sizeof(lcc_rx));
		lcc_rx.can_id = rx_frame.id;
		lcc_rx.can_len = rx_frame.dlc;
		memcpy(lcc_rx.data, rx_frame.data, 8);

		// Send out to CAN
		computer_to_can_tx_frame(computer_to_can, &rx_frame);

		lcc_context_incoming_frame(lcc_ctx, &lcc_rx);
	}
}

static void main_loop(struct computer_to_can* computer_to_can, struct can_to_computer* can_to_computer){
	static struct k_poll_event poll_data[3] = {0};
	static struct k_timer alias_timer;

	k_timer_init(&alias_timer, NULL, NULL);
	k_timer_start(&alias_timer, K_MSEC(250), K_NO_WAIT);

	k_poll_event_init(&poll_data[0],
			K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
			K_POLL_MODE_NOTIFY_ONLY,
			computer_to_can_parsed_queue(computer_to_can));
	k_poll_event_init(&poll_data[1],
			K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
			K_POLL_MODE_NOTIFY_ONLY,
			can_to_computer_msgq(can_to_computer));
	k_poll_event_init(&poll_data[2],
			K_POLL_TYPE_MSGQ_DATA_AVAILABLE,
			K_POLL_MODE_NOTIFY_ONLY,
			&dcc_decode_ctx.readings);

	while (1) {
		int rc = k_poll(poll_data, ARRAY_SIZE(poll_data), K_MSEC(250));
		if(poll_data[0].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE){
			// A frame has been parsed from the computer
			parse_from_computer(computer_to_can);
			poll_data[0].state = K_POLL_STATE_NOT_READY;
			last_tx_can_msg = k_cycle_get_32();
		}else if(poll_data[1].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE){
			// A frame has been received from the CAN bus
			static struct can_frame rx_frame;
			static struct lcc_can_frame lcc_rx;
			while(k_msgq_get(can_to_computer_msgq(can_to_computer), &rx_frame, K_NO_WAIT) == 0){
				can_to_computer_send_frame(can_to_computer, &rx_frame);

				// also send it to our local processing so we do stuff too
				memset(&lcc_rx, 0, sizeof(lcc_rx));
				lcc_rx.can_id = rx_frame.id;
				lcc_rx.can_len = rx_frame.dlc;
				memcpy(lcc_rx.data, rx_frame.data, 8);

				lcc_context_incoming_frame(lcc_ctx, &lcc_rx);
			}
			poll_data[1].state = K_POLL_STATE_NOT_READY;
			last_rx_can_msg = k_cycle_get_32();
		}
		else if(poll_data[2].state == K_POLL_STATE_MSGQ_DATA_AVAILABLE){
			uint32_t timediff;
			while(k_msgq_get(&dcc_decode_ctx.readings, &timediff, K_NO_WAIT) == 0){
				if(dcc_decoder_polarity_changed(dcc_decode_ctx.dcc_decoder, timediff) == 1){
					dcc_decoder_pump_packet(dcc_decode_ctx.dcc_decoder);
				}
			}
			poll_data[2].state = K_POLL_STATE_NOT_READY;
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
			}else{
			  printf("Claimed alias %X\n", lcc_context_alias(lcc_ctx) );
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

	// Send the frame to the computer
	can_to_computer_send_frame(&can_to_computer, &zephyr_can_frame_tx);

	// also send it to the bus
	computer_to_can_tx_frame(&computer_to_can, &zephyr_can_frame_tx);

	return LCC_OK;
}

static void memory_space_written(struct lcc_memory_map* map, uint8_t space, uint32_t offset, uint32_t len){
	const struct flash_area* storage_area = NULL;
	int id;
	void* ram_location;
	uint32_t size;
	int ret = 0;

	if(space == 253){
		id = PARTITION_ID(segment_253);
		ram_location = memory_segments[1].memory;
		size = 8; // memory_segments[1].high_address; // need to write at least 8 bytes
	}else if(space == 251){
		id = PARTITION_ID(segment_251);
		ram_location = memory_segments[0].memory;
		size = memory_segments[0].high_address;
	}else{
		printf("Memory space %d written to, but no such space defined\n", space);
		return;
	}

	if(flash_area_open(id, &storage_area) < 0){
		return;
	}

	ret = flash_area_erase(storage_area, 0, storage_area->fa_size);
	if(ret){
		goto out;
	}

	ret = flash_area_write(storage_area, 0, ram_location, size);

out:
	if(ret){
		printf("Unable to save space %d to flash(reason: %d)\n", space, ret);
	}
	flash_area_close(storage_area);
}

static int load_global_config(){
	const struct flash_area* storage_area = NULL;
	int id = PARTITION_ID(segment_253);
	int ret = 0;

	if(flash_area_open(id, &storage_area) < 0){
		return 1;
	}

	if(flash_area_read(storage_area, 0, &lcc_link_data.dcc_decoding_info, sizeof(struct dcc_decoding_info)) < 0){
		ret = 1;
	}

out:
	flash_area_close(storage_area);
	if(ret){
		printf("Unable to load global config\n");
	}

	return ret;
}

static int load_node_info(){
	const struct flash_area* storage_area = NULL;
	int id = PARTITION_ID(segment_251);
	int ret = 0;

	if(flash_area_open(id, &storage_area) < 0){
		return 1;
	}

	if(flash_area_read(storage_area, 0, &lcc_link_data.node_info, sizeof(struct node_info_segment)) < 0){
		ret = 1;
	}

out:
	flash_area_close(storage_area);
	if(ret){
		printf("Unable to load global config\n");
	}

	return ret;
}

static int enable_status_led(){
	struct gpio_dt_spec status_led = GPIO_DT_SPEC_GET(DT_NODELABEL(status_led), gpios);

	if (!gpio_is_ready_dt(&status_led)) {
		return -1;
	}

	if(gpio_pin_configure_dt(&status_led, GPIO_OUTPUT_INACTIVE) < 0){
		return -1;
	}

	return 0;
}

static void fail_usb(){
	struct gpio_dt_spec status_led = GPIO_DT_SPEC_GET(DT_NODELABEL(status_led), gpios);

	while(1){
		gpio_pin_set_dt(&status_led, 1);
		k_msleep(50);
		gpio_pin_set_dt(&status_led, 0);
		k_msleep(250);
	}
}

int main(void)
{
	int ret;

	splash();

	if(enable_status_led() < 0){
		printf("unable to enable status LED\n");
		return -1;
	}

	if(do_usb_init() < 0){
		fail_usb();
	}

	if (!device_is_ready(can_dev)) {
		printf("CAN: Device %s not ready.\n", can_dev->name);
		return 0;
	}

	ret = can_start(can_dev);
	if(ret != 0){
		printf("Can't start CAN\n");
		return 0;
	}

	computer_to_can_init(&computer_to_can, can_dev);
	can_to_computer_init(&can_to_computer, can_dev, can_usb_dev);

	memset(&tx_remain, 0, sizeof(tx_remain));
	uart_irq_callback_user_data_set(can_usb_dev, irq_handler_can_usb, &tx_remain);
	uart_irq_rx_enable(can_usb_dev);

	init_dcc();

	lcc_ctx = lcc_context_new();
	if(lcc_ctx == NULL){
		// This uses only static data to initialize, so this should never happen.
		printf("error: unable to initialize! %d\n", __LINE__);
		return -1;
	}

	uint64_t lcc_id = load_lcc_id();
	lcc_context_set_unique_identifer( lcc_ctx,
			lcc_id );
	lcc_context_set_simple_node_information(lcc_ctx,
			"Snowball Creek Electronics",
			"LCC-Link",
			"R1",
			APP_VERSION_STRING);


	lcc_context_set_write_function(lcc_ctx, lcc_write_cb, 0);
	// need datagram context and memory context in order to support firmware upgrades
	lcc_datagram_context_new(lcc_ctx);
	struct lcc_memory_context* mem_ctx = lcc_memory_new(lcc_ctx);
	struct lcc_memory_map* mem_map = lcc_memory_map_new(mem_ctx, memory_segments);
	lcc_memory_map_set_written_callback(mem_map, memory_space_written);

	lcc_memory_set_factory_reset_function(mem_ctx, factory_reset);
	lcc_memory_set_reboot_function(mem_ctx, reboot);
	lcc_memory_set_cdi(mem_ctx, cdi, strlen(cdi), 0);

	firmware_upgrade_init(lcc_ctx);

	int stat = lcc_context_generate_alias(lcc_ctx);
	if(stat < 0){
		printf("error: can't gen alias: %d\n", stat);
		return 0;
	}

	load_global_config();
	load_node_info();

	lcc_context_set_simple_node_name_description(lcc_ctx,
			lcc_link_data.node_info.name,
			lcc_link_data.node_info.description);

	main_loop(&computer_to_can, &can_to_computer);

	return 0;
}
