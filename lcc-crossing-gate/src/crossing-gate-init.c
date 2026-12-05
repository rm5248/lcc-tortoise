/*
 * crossing-gate-init.c
 *
 *  Created on: Jun 14, 2025
 *      Author: robert
 */

#include <string.h>
#include <stdio.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/logging/log.h>

LOG_MODULE_DECLARE(crossing_gate, LOG_LEVEL_DBG);

static const struct device *gpio_expander_ext = DEVICE_DT_GET(DT_NODELABEL(gpio_expander_ext));

#include "crossing-gate-init.h"
#include "crossing-gate.h"
#include "partition_utils.h"

// The global singleton instance
struct crossing_gate crossing_gate_state = {
		.gate_flash_state = FLASH_OFF,
		.blue_button = GPIO_DT_SPEC_GET(DT_NODELABEL(blue_switch), gpios),
		.gold_button = GPIO_DT_SPEC_GET(DT_NODELABEL(gold_switch), gpios),
		.config_mode = CONFIG_MODE_NORMAL,
//		.crossing_routes = {0},
		.inputs = {
				GPIO_DT_SPEC_GET(DT_NODELABEL(in0), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(in1), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(in2), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(in3), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(in4), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(in5), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(in6), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(in7), gpios),
		},
		.tortoise_control = {
				{
					.gpios = {
							GPIO_DT_SPEC_GET_BY_IDX(DT_NODELABEL(tortoise0), gpios, 1),
							GPIO_DT_SPEC_GET_BY_IDX(DT_NODELABEL(tortoise0), gpios, 0)
					}
				},
				{
						.gpios = {
							GPIO_DT_SPEC_GET_BY_IDX(DT_NODELABEL(tortoise1), gpios, 1),
							GPIO_DT_SPEC_GET_BY_IDX(DT_NODELABEL(tortoise1), gpios, 0)
					},
				},
		},
		.bell = {
				.enable = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), sound_gpios),
				.time_millis = 0,
				.ring_type = BELL_RING_NONE,
		},
		.pwm_banks = {
				{
					.led_pwm = DEVICE_DT_GET(DT_NODELABEL(pwm_bank_1)),
					.servo_ch = {
							PWM_DT_SPEC_GET(DT_NODELABEL(led_out1)),
							PWM_DT_SPEC_GET(DT_NODELABEL(led_out2)),
					},
					.config = NULL,
				},
				{
					.led_pwm = DEVICE_DT_GET(DT_NODELABEL(pwm_bank_2)),
					.servo_ch = {
							PWM_DT_SPEC_GET(DT_NODELABEL(led_out3)),
							PWM_DT_SPEC_GET(DT_NODELABEL(led_out4)),
					},
					.config = NULL,
				},
				{
					.led_pwm = DEVICE_DT_GET(DT_NODELABEL(pwm_bank_3)),
					.servo_ch = {
							PWM_DT_SPEC_GET(DT_NODELABEL(led_out5)),
							PWM_DT_SPEC_GET(DT_NODELABEL(led_out6)),
					},
					.config = NULL,
				},
		},
		.tortoise_power = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), tortoise_power_gpios),
		.power_5v = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), power_5v_gpios),
		.ext_i2c_enable = GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), ext_i2c_enable_gpios),
		.external_inputs = {
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin0), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin1), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin2), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin3), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin4), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin5), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin6), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin7), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin8), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin9), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin10), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin11), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin12), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin13), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin14), gpios),
				GPIO_DT_SPEC_GET(DT_NODELABEL(extin15), gpios),
		},
};

static struct gpio_callback cb_data[24];

static void input_change(const struct device *dev, struct gpio_callback *cb,
		    uint32_t pins)
{
	int real_pin = -1;

	// Map between the bitmask and our pin input
	for(int bit_num = 0; bit_num < 16; bit_num++){
		if(pins == BIT(bit_num)){
			real_pin = bit_num;
		}
	}

	if(real_pin < 0){
		return;
	}

	if(dev == gpio_expander_ext){
		real_pin += 8;
	}

	k_msgq_put(&crossing_gate_state.pin_change_msgq, &real_pin, K_NO_WAIT);
}

static void init_button(const struct gpio_dt_spec* button){
	if (!gpio_is_ready_dt(button)) {
		return;
	}
	gpio_pin_configure_dt(button, GPIO_INPUT);
	gpio_pin_interrupt_configure_dt(button, GPIO_INT_EDGE_BOTH);
}

static void init_input(const struct gpio_dt_spec* in, struct gpio_callback* cb_data){
	if (!gpio_is_ready_dt(in)) {
		return;
	}

	if(gpio_pin_configure_dt(in, GPIO_INPUT) < 0){
		return;
	}

	if(gpio_pin_interrupt_configure_dt(in, GPIO_INT_EDGE_BOTH) < 0){
		return;
	}

	gpio_init_callback(cb_data, input_change, BIT(in->pin));
	gpio_add_callback(in->port, cb_data);
}

static void init_external_input(const struct gpio_dt_spec* in, struct gpio_callback* cb_data){
	if (!gpio_is_ready_dt(in)) {
		return;
	}

	if(gpio_pin_configure_dt(in, GPIO_OUTPUT_INACTIVE) < 0){
		return;
	}

	if(gpio_pin_interrupt_configure_dt(in, GPIO_INT_EDGE_BOTH) < 0){
		return;
	}

	gpio_init_callback(cb_data, input_change, BIT(in->pin));
	gpio_add_callback(in->port, cb_data);
}

static void init_tortoise(const struct tortoise* tort){
	if(!gpio_is_ready_dt(&tort->gpios[0])){
		return;
	}
	if(!gpio_is_ready_dt(&tort->gpios[1])){
		return;
	}

	if(gpio_pin_configure_dt(&tort->gpios[0], GPIO_OUTPUT) < 0){
		return;
	}
	if(gpio_pin_configure_dt(&tort->gpios[1], GPIO_OUTPUT) < 0){
		return;
	}
}

static void init_single_route(int route_num){
	struct route* current_route = &crossing_gate_state.crossing_routes[route_num];
	struct route_config* route_config = &crossing_gate_state.routes_config.all_routes[route_num];
	current_route->config = route_config;

	for(int sensor = 0; sensor < ARRAY_SIZE(current_route->sensors); sensor++){
		struct sensor_input* input = &current_route->sensors[sensor];
		input->config = &route_config->inputs[sensor];
		if(input->config->sensor_input >= 0 && input->config->sensor_input < 8){
			sensor_input_init(input, &crossing_gate_state.inputs[input->config->sensor_input]);
		}else if(input->config->sensor_input >= 8 && input->config->sensor_input < (8+16)){
			sensor_input_init(input, &crossing_gate_state.external_inputs[input->config->sensor_input - 8]);
		}
	}

	for(int turnout = 0; turnout < ARRAY_SIZE(current_route->switch_inputs); turnout++){
		struct switch_input* input = &current_route->switch_inputs[turnout];
		input->config = &route_config->switch_inputs[turnout];
		if(input->config->swithc_input >= 0 && input->config->swithc_input < 8){
			switch_input_init(input, &crossing_gate_state.inputs[input->config->swithc_input]);
		}else if(input->config->swithc_input >= 8 && input->config->swithc_input < (8+16)){
			switch_input_init(input, &crossing_gate_state.external_inputs[input->config->swithc_input - 8]);
		}
	}
}

static int sensors_share_input(struct sensor_config* a, struct sensor_config* b){
	if(!a->sensor_enabled || !b->sensor_enabled){
		return 0;
	}
	if(a->sensor_type == 0 && b->sensor_type == 0){
		return a->sensor_input == b->sensor_input;
	}
	// Event-based: check if any event IDs overlap
	if(a->BE_event_sensor_on != 0 &&
			(a->BE_event_sensor_on == b->BE_event_sensor_on ||
			 a->BE_event_sensor_on == b->BE_event_sensor_off)){
		return 1;
	}
	if(a->BE_event_sensor_off != 0 &&
			(a->BE_event_sensor_off == b->BE_event_sensor_on ||
			 a->BE_event_sensor_off == b->BE_event_sensor_off)){
		return 1;
	}
	return 0;
}

static void crossing_gate_compute_neighbors(){
	for(int i = 0; i < NUM_ROUTES; i++){
		crossing_gate_state.crossing_routes[i].neighbor_routes_mask = 0;
	}

	for(int i = 0; i < NUM_ROUTES; i++){
		struct route_config* cfg_i = &crossing_gate_state.routes_config.all_routes[i];
		if(!cfg_i->route_enabled) continue;

		for(int j = i + 1; j < NUM_ROUTES; j++){
			struct route_config* cfg_j = &crossing_gate_state.routes_config.all_routes[j];
			if(!cfg_j->route_enabled) continue;

			int is_neighbor = 0;
			for(int si = 0; si < ARRAY_SIZE(cfg_i->inputs) && !is_neighbor; si++){
				for(int sj = 0; sj < ARRAY_SIZE(cfg_j->inputs) && !is_neighbor; sj++){
					if(sensors_share_input(&cfg_i->inputs[si], &cfg_j->inputs[sj])){
						is_neighbor = 1;
					}
				}
			}

			if(is_neighbor){
				crossing_gate_state.crossing_routes[i].neighbor_routes_mask |= (1 << j);
				crossing_gate_state.crossing_routes[j].neighbor_routes_mask |= (1 << i);
				LOG_DBG("Routes %d and %d share a sensor: neighbor inhibit enabled", i, j);
			}
		}
	}
}

void crossing_gate_do_external_gpio_config(void)
{
	if(!crossing_gate_state.general_config.external_gpio_expander){
		LOG_INF("External GPIO expander not configured: not initializing");
		return;
	}
	if (device_init(gpio_expander_ext) != 0) {
		LOG_ERR("External GPIO expander init failed");
		return;
	}
	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.external_inputs); x++){
		init_external_input(&crossing_gate_state.external_inputs[x], &cb_data[x + 8]);
	}
}

void crossing_gate_load_config(){
	partition_util_load(FIXED_PARTITION_ID(segment_253),
			&crossing_gate_state.routes_config,
			sizeof(crossing_gate_state.routes_config));
	partition_util_load(FIXED_PARTITION_ID(segment_252),
			&crossing_gate_state.general_events,
			sizeof(crossing_gate_state.general_events));
	partition_util_load(FIXED_PARTITION_ID(segment_251),
			&crossing_gate_state.node_info,
			sizeof(crossing_gate_state.node_info));
	partition_util_load(FIXED_PARTITION_ID(segment_250),
			&crossing_gate_state.general_config,
			sizeof(crossing_gate_state.general_config));
	partition_util_load(FIXED_PARTITION_ID(segment_249),
			&crossing_gate_state.pwm_config,
			sizeof(crossing_gate_state.pwm_config));

	// Now that we have loaded the config, we need to update our data structures in RAM so
	// that they are pointed at the correct things
	for(int route_num = 0; route_num < ARRAY_SIZE(crossing_gate_state.crossing_routes); route_num++){
		init_single_route(route_num);
	}

	crossing_gate_compute_neighbors();
}

void crossing_gate_set_default_values(uint64_t base_event_id){
	// Segment 250
	crossing_gate_state.general_config.timeout = 25;
	crossing_gate_state.general_config.bell_behavior = 4;
	crossing_gate_state.general_config.bell_ring_time = 0;
	crossing_gate_state.general_config.external_gpio_expander = 0;

	// Segment 251
	memset(crossing_gate_state.node_info.description, 0, sizeof(crossing_gate_state.node_info.description));
	memset(crossing_gate_state.node_info.name, 0, sizeof(crossing_gate_state.node_info.name));

	// Segment 252
	crossing_gate_state.general_events.BE_gates_active_event = __builtin_bswap64(base_event_id++);
	crossing_gate_state.general_events.BE_gates_inactive_event = __builtin_bswap64(base_event_id++);
	crossing_gate_state.general_events.BE_manual_gates_activate_event = __builtin_bswap64(base_event_id++);
	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.general_events.inputs); x++){
		memset(crossing_gate_state.general_events.inputs[x].input_name, 0, sizeof(crossing_gate_state.general_events.inputs[x].input_name));
		crossing_gate_state.general_events.inputs[x].BE_input_activated_event = __builtin_bswap64(base_event_id++);
		crossing_gate_state.general_events.inputs[x].BE_input_deactivated_event = __builtin_bswap64(base_event_id++);
	}

	// Segment 253
	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.routes_config.all_routes); x++){
		struct route_config* cfg = &crossing_gate_state.routes_config.all_routes[x];
		memset(cfg->route_name, 0, sizeof(cfg->route_name));

		for(int y = 0; y < ARRAY_SIZE(cfg->inputs); y++){
			memset(&cfg->inputs[y], 0, sizeof(cfg->inputs[y]));
			cfg->inputs[y].BE_event_sensor_on = __builtin_bswap64(base_event_id++);
			cfg->inputs[y].BE_event_sensor_off = __builtin_bswap64(base_event_id++);
		}

		for(int z = 0; z < ARRAY_SIZE(cfg->switch_inputs); z++){
			memset(&cfg->switch_inputs[z], 0, sizeof(cfg->switch_inputs[z]));
			cfg->switch_inputs[z].BE_event_switch_normal = __builtin_bswap64(base_event_id++);
			cfg->switch_inputs[z].BE_event_switch_reversed = __builtin_bswap64(base_event_id++);
		}
	}

	// Segment 249
	memset(&crossing_gate_state.pwm_config, 0, sizeof(struct pwm_output_segment));
	// PWM configuration: set sane default values for the servo positions
	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.pwm_config.pwm_configs); x++){
		crossing_gate_state.pwm_config.pwm_configs[x].BE_servo1_down_position = __builtin_bswap16(1000);
		crossing_gate_state.pwm_config.pwm_configs[x].BE_servo1_up_position = __builtin_bswap16(2000);
		crossing_gate_state.pwm_config.pwm_configs[x].BE_servo2_down_position = __builtin_bswap16(1000);
		crossing_gate_state.pwm_config.pwm_configs[x].BE_servo2_up_position = __builtin_bswap16(2000);
		crossing_gate_state.pwm_config.pwm_configs[x].servo_speed = 3;
	}

	// The first PWM bank defaults to LED control
	crossing_gate_state.pwm_config.pwm_configs[0].output1_usage = 0;
	crossing_gate_state.pwm_config.pwm_configs[0].output2_usage = 1;

	// The second PWM bank defaults to servo control
	crossing_gate_state.pwm_config.pwm_configs[1].usage = 1;
	crossing_gate_state.pwm_config.pwm_configs[1].output1_usage = 20;
	crossing_gate_state.pwm_config.pwm_configs[1].output2_usage = 20;

	crossing_gate_state.general_config.base_event_id = base_event_id;

	// Now that we have initialized everything to sane values, set up two routes
	// Route 1 uses inputs 1-4, and Route 2 uses inputs 5-8
	struct route_config* route1 = &crossing_gate_state.routes_config.all_routes[0];
	route1->route_enabled = 1;
	strcpy(route1->route_name, "Track 1");
	route1->inputs[0].sensor_enabled = 1;
	route1->inputs[0].sensor_input = 0;
	route1->inputs[1].sensor_enabled = 1;
	route1->inputs[1].sensor_input = 1;
	route1->inputs[2].sensor_enabled = 1;
	route1->inputs[2].sensor_input = 2;
	route1->inputs[3].sensor_enabled = 1;
	route1->inputs[3].sensor_input = 3;

	struct route_config* route2 = &crossing_gate_state.routes_config.all_routes[1];
	route2->route_enabled = 1;
	strcpy(route2->route_name, "Track 2");
	route2->inputs[0].sensor_enabled = 1;
	route2->inputs[0].sensor_input = 4;
	route2->inputs[1].sensor_enabled = 1;
	route2->inputs[1].sensor_input = 5;
	route2->inputs[2].sensor_enabled = 1;
	route2->inputs[2].sensor_input = 6;
	route2->inputs[3].sensor_enabled = 1;
	route2->inputs[3].sensor_input = 7;
}

void crossing_gate_init(){
	k_msgq_init(&crossing_gate_state.pin_change_msgq, (char*)crossing_gate_state.pin_changemsgq_buffer, sizeof(int), 10);

	memset(crossing_gate_state.crossing_routes, 0, sizeof(crossing_gate_state.crossing_routes));
	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.crossing_routes); x++){
		k_timer_init(&crossing_gate_state.crossing_routes[x].timeout, crossing_gate_timer_expired, NULL);
		k_timer_init(&crossing_gate_state.crossing_routes[x].reactivation_timeout, crossing_gate_reactivation_expired, NULL);
		crossing_gate_state.crossing_routes[x].config = &(crossing_gate_state.routes_config.all_routes[x]);
		crossing_gate_state.crossing_routes[x].can_be_activated = 1;
	}

	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.inputs); x++){
		init_input(&crossing_gate_state.inputs[x], &cb_data[x]);
	}

	init_button(&crossing_gate_state.blue_button);
	init_button(&crossing_gate_state.gold_button);

	for(int x = 0; x < 2; x++){
		init_tortoise(&crossing_gate_state.tortoise_control[x]);
	}

	// Enable the power supply for the tortoises (PA1)
	gpio_pin_configure_dt(&crossing_gate_state.tortoise_power, GPIO_OUTPUT);
	gpio_pin_set_dt(&crossing_gate_state.tortoise_power, 1);

	// Enable external I2C bus (PA4)
	gpio_pin_configure_dt(&crossing_gate_state.ext_i2c_enable, GPIO_OUTPUT);
	gpio_pin_set_dt(&crossing_gate_state.ext_i2c_enable, 1);

	crossing_gate_raise_arms();

	gpio_pin_configure_dt(&crossing_gate_state.bell.enable, GPIO_OUTPUT);

	crossing_gate_state.gridconnect = lcc_gridconnect_new();

	k_timer_init(&crossing_gate_state.bell_disable_timer, crossing_gate_bell_timer_expired, NULL);
}

void crossing_gate_do_pwm_config(){
	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.pwm_config.pwm_configs); x++){
		struct pwm_bank* bank = &crossing_gate_state.pwm_banks[x];
		struct pwm_output_config* cfg = &crossing_gate_state.pwm_config.pwm_configs[x];
		int is_led = cfg->usage == 0;
		bank->config = cfg;
		LOG_DBG("Bank %d is set for %s", x,  is_led ? "LED" : "Servo");

		if(is_led){
			// Turn the LED off
			led_set_brightness(bank->led_pwm, 0, 0);
		}else{
			// Set the servo to an initial state
			const struct pwm_dt_spec *ch = bank->servo_ch;

			bank->servo1_current_pos = __builtin_bswap16(cfg->BE_servo1_up_position);
			bank->servo2_current_pos = __builtin_bswap16(cfg->BE_servo2_up_position);
			pwm_set(ch[0].dev, ch[0].channel, PWM_MSEC(20), PWM_USEC(__builtin_bswap16(cfg->BE_servo1_up_position)), ch[0].flags);
			pwm_set(ch[1].dev, ch[1].channel, PWM_MSEC(20), PWM_USEC(__builtin_bswap16(cfg->BE_servo2_up_position)), ch[1].flags);
		}

		k_timer_init(&bank->servo_timer, crossing_gate_servo_timer_expired, NULL);
		k_timer_user_data_set(&bank->servo_timer, bank);
	}

	// Wait a few milliseconds for the PWM to start doing its thing
	k_sleep(K_MSEC(100));

	// Enable 5V power supply (PA2)
	// We must configure the PWM outputs first, so that we don't blow out the servos
	gpio_pin_configure_dt(&crossing_gate_state.power_5v, GPIO_OUTPUT);
	gpio_pin_set_dt(&crossing_gate_state.power_5v, 1);
}
