/*
 * crossing-gate.c
 *
 *  Created on: Jun 9, 2025
 *      Author: robert
 */
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/drivers/led.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/logging/log.h>

#include "crossing-gate.h"
#include "lcc.h"
#include "lcc-event.h"

LOG_MODULE_REGISTER(crossing_gate, LOG_LEVEL_DBG);

static int real_brightness(struct pwm_bank* bank, int current_brightness){
	if(bank->config->polarity == CROSSINGGATE_PWM_POLARITY_REVERSED){
		return 100 - current_brightness;
	}
	return current_brightness;
}

/**
 * Change the LED brightness for both outputs at once
 */
static void change_led_brightness(struct pwm_bank* bank, int phasea_bright, int phaseb_bright){
	int real_phasea_brightness;
	int real_phaseb_brightness;

	if(bank->config->usage == 1){
		// Servo bank - ignore any LED brightness requests
		return;
	}

	real_phasea_brightness = real_brightness(bank, phasea_bright);
	real_phaseb_brightness = real_brightness(bank, phaseb_bright);

	if(bank->config->output1_usage == PWM_OUTPUT_LED_PHASE_A){
		led_set_brightness(bank->led_pwm, 0, real_phasea_brightness);
	}else if(bank->config->output1_usage == PWM_OUTPUT_LED_PHASE_B){
		led_set_brightness(bank->led_pwm, 0, real_phaseb_brightness);
	}

	if(bank->config->output2_usage == PWM_OUTPUT_LED_PHASE_A){
		led_set_brightness(bank->led_pwm, 1, real_phasea_brightness);
	}else if(bank->config->output2_usage == PWM_OUTPUT_LED_PHASE_B){
		led_set_brightness(bank->led_pwm, 1, real_phaseb_brightness);
	}
}

static void blink_gates(){
	k_sleep(K_MSEC(20));
	int phasea_brightness = 0;
	int phaseb_brightness = 0;
	int dir = 0;

	while(1){
		for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.pwm_banks); x++){
			change_led_brightness(&crossing_gate_state.pwm_banks[x], phasea_brightness, phaseb_brightness);
		}

		if(crossing_gate_state.gate_flash_state == FLASH_OFF &&
						phasea_brightness == 0 &&
						phaseb_brightness == 0){
					k_sleep(K_MSEC(100));
					dir = 1;
					continue;
		}else if(crossing_gate_state.gate_flash_state == FLASH_OFF){
			// Ramp down until everything is off
			if(phasea_brightness){
				phasea_brightness--;
			}
			if(phaseb_brightness){
				phaseb_brightness--;
			}
			for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.pwm_banks); x++){
				change_led_brightness(&crossing_gate_state.pwm_banks[x], phasea_brightness, phaseb_brightness);
			}
			k_sleep(K_MSEC(2));
		}else{
			for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.pwm_banks); x++){
				change_led_brightness(&crossing_gate_state.pwm_banks[x], phasea_brightness, phaseb_brightness);
			}

			if(dir){
				phasea_brightness++;
				phaseb_brightness--;
				if(phasea_brightness >= 100){
					dir = 0;
				}
				if(phaseb_brightness < 0){
					phaseb_brightness = 0;
				}
			}else{
				phasea_brightness--;
				phaseb_brightness++;
				if(phasea_brightness <= 0){
					dir = 1;
				}
				if(phaseb_brightness > 100){
					phaseb_brightness = 100;
				}
			}
		}

		k_sleep(K_MSEC(2));
		if(crossing_gate_state.gate_flash_state == FLASH_ON &&
				(phasea_brightness == 0 || phasea_brightness == 100)){
			k_sleep(K_MSEC(250));
		}
	}
}

K_THREAD_DEFINE(gate_blink, 512, blink_gates, NULL, NULL, NULL,
		7, 0, 0);

static void start_neighbor_reactivation(struct route* route){
	for(int x = 0; x < NUM_ROUTES; x++){
		if(!(route->neighbor_routes_mask & (1 << x))){
			continue;
		}
		struct route* neighbor = &crossing_gate_state.crossing_routes[x];
		if(neighbor->current_train.location == LOCATION_UNOCCUPIED){
			k_timer_start(&neighbor->reactivation_timeout, K_MSEC(5000), K_NO_WAIT);
		}
	}
}

static void route_update_train_seen(struct route* route, int location){
	const char* train_location = "unknown";
	switch(location){
	case LOCATION_UNOCCUPIED:
		train_location = "unoccupied";
		break;
	case LOCATION_PRE_ISLAND_OCCUPIED:
		train_location = "pre-island";
		break;
	case LOCATION_ISLAND_OCCUPIED_INCOMING:
		train_location = "island occupied incoming";
		break;
	case LOCATION_ISLAND_OCCUPIED:
		train_location = "island occupied";
		break;
	case LOCATION_POST_ISLAND_OCCUPIED_INCOMING:
		train_location = "post-island occupied incoming";
		break;
	case LOCATION_POST_ISLAND_OCCUPIED:
		train_location = "post island";
		break;
	}

	LOG_DBG("Route %s: updating train seen.  Current location: %s Timeout ms: %d", 
		route->config->route_name,
		train_location,
		crossing_gate_state.general_config.timeout * 1000);
	k_timer_start(&route->timeout, K_MSEC(crossing_gate_state.general_config.timeout * 1000), K_NO_WAIT);
}

static void handle_route_ltr(struct route* route, int left_input, int left_island_input, int right_island_input, int right_input){
	unsigned long time_since_last_change = k_uptime_get() - route->current_train.last_seen_millis;
	if(time_since_last_change < 500){
		// Debounce how fast we change state
		return;
	}

	if(left_island_input == 1 &&
			route->current_train.location == LOCATION_PRE_ISLAND_OCCUPIED){
		route->current_train.location = LOCATION_ISLAND_OCCUPIED_INCOMING;
		route_update_train_seen(route, route->current_train.location);
	}else if(right_island_input == 1 &&
			route->current_train.location == LOCATION_ISLAND_OCCUPIED_INCOMING){
		route->current_train.location = LOCATION_ISLAND_OCCUPIED;
		route_update_train_seen(route, route->current_train.location);
	}else if(right_island_input == 0 &&
			left_island_input == 0 &&
			route->current_train.location == LOCATION_ISLAND_OCCUPIED){
		route->current_train.location = LOCATION_POST_ISLAND_OCCUPIED_INCOMING;
		route_update_train_seen(route, route->current_train.location);
	}else if(right_input == 1 &&
			route->current_train.location == LOCATION_POST_ISLAND_OCCUPIED_INCOMING){
		route->current_train.location = LOCATION_POST_ISLAND_OCCUPIED;
		route_update_train_seen(route, route->current_train.location);
	}else if(right_input == 0 &&
			route->current_train.location == LOCATION_POST_ISLAND_OCCUPIED){
		LOG_INF("Route %s: train out LTR", route->config->route_name);
		route->current_train.location = LOCATION_UNOCCUPIED;
		route->current_train.direction = DIRECTION_UNKNOWN;
		k_timer_start(&route->reactivation_timeout, K_MSEC(5000), K_NO_WAIT);
		start_neighbor_reactivation(route);
	}
}

static void handle_route_rtl(struct route* route, int left_input, int left_island_input, int right_island_input, int right_input){
	unsigned long time_since_last_change = k_uptime_get() - route->current_train.last_seen_millis;
	if(time_since_last_change < 500){
		// Debounce how fast we change state
		return;
	}

	if(right_island_input == 1 &&
			route->current_train.location == LOCATION_PRE_ISLAND_OCCUPIED){
		route->current_train.location = LOCATION_ISLAND_OCCUPIED_INCOMING;
		route_update_train_seen(route, route->current_train.location);
	}else if(left_island_input == 1 &&
			route->current_train.location == LOCATION_ISLAND_OCCUPIED_INCOMING){
		route->current_train.location = LOCATION_ISLAND_OCCUPIED;
		route_update_train_seen(route, route->current_train.location);
	}else if(left_island_input == 0 &&
			right_island_input == 0 &&
			route->current_train.location == LOCATION_ISLAND_OCCUPIED){
		route->current_train.location = LOCATION_POST_ISLAND_OCCUPIED_INCOMING;
		route_update_train_seen(route, route->current_train.location);
	}else if(left_input == 1 &&
			route->current_train.location == LOCATION_POST_ISLAND_OCCUPIED_INCOMING){
		route->current_train.location = LOCATION_POST_ISLAND_OCCUPIED;
		route_update_train_seen(route, route->current_train.location);
	}else if(left_input == 0 &&
			route->current_train.location == LOCATION_POST_ISLAND_OCCUPIED){
		LOG_INF("Route %s: train out RTL", route->config->route_name);
		route->current_train.location = LOCATION_UNOCCUPIED;
		route->current_train.direction = DIRECTION_UNKNOWN;
		k_timer_start(&route->reactivation_timeout, K_MSEC(5000), K_NO_WAIT);
		start_neighbor_reactivation(route);
	}
}

static void crossing_gate_handle_single_route(struct route* route){
	if(!route->config->route_enabled){
		return;
	}

	int left_input = sensor_input_value(&route->sensors[0]);
	int left_island_input = sensor_input_value(&route->sensors[1]);
	int right_island_input = sensor_input_value(&route->sensors[2]);
	int right_input = sensor_input_value(&route->sensors[3]);
//	unsigned long millis_diff = k_uptime_get() - route->current_train.last_seen_millis;
//	unsigned long time_since_route_clear = k_uptime_get() - route->time_cleared_ms;

	LOG_INF("Route %s: left: %d left island: %d right island: %d right: %d",
			route->config->route_name,
			left_input,
			left_island_input,
			right_island_input,
			right_input);

	// LOG_DBG("Location: %d reactivation timeout: %d",
	// 	route->current_train.location,
	// 	k_timer_status_get(&route->reactivation_timeout));

	// First check to see if this is a new train coming into the route
	if((left_input || right_input) &&
			route->current_train.location == LOCATION_UNOCCUPIED &&
			route->can_be_activated){
		// There is a new train coming into the route.
		// Let's see if this route is valid or not
		for(int x = 0; x < sizeof(route->switch_inputs) / sizeof(route->switch_inputs[0]); x++){
			if(!switch_input_enabled(&route->switch_inputs[x])){
				LOG_DBG("Route: %s input %d not enabled", route->config->route_name, x);
				continue;
			}
			if(switch_input_value(&route->switch_inputs[x]) != route->config->switch_inputs[x].position_for_route){
				// The switch is not set to the right position for this route to be active
				LOG_DBG("Route: %s switch %d not in correct location",
					route->config->route_name,
					x);
				return;
			}
		}

		// All switches are in the correct position for this route.
		// This route now has a train in it
		route->current_train.last_seen_millis = k_uptime_get();
		route->current_train.location = LOCATION_PRE_ISLAND_OCCUPIED;
		if(left_input){
			route->current_train.direction = DIRECTION_LTR;
			route_update_train_seen(route, route->current_train.location);
			LOG_INF("Route %s: Incoming train LTR", route->config->route_name);
		}else{
			route->current_train.direction = DIRECTION_RTL;
			route_update_train_seen(route, route->current_train.location);
			LOG_INF("Route %s: Incoming train RTL", route->config->route_name);
		}

		return;
	}

	if(route->current_train.direction == DIRECTION_RTL){
		handle_route_rtl(route, left_input, left_island_input, right_island_input, right_input);
	}else if(route->current_train.direction == DIRECTION_LTR){
		handle_route_ltr(route, left_input, left_island_input, right_island_input, right_input);
	}

	// Keep refreshing the time out while the island is actively occupied so a long
	// train that spans the crossing doesn't trigger a spurious timeout gate raise
	if(route->current_train.location == LOCATION_ISLAND_OCCUPIED &&
			(left_island_input || right_island_input)){
		route_update_train_seen(route, route->current_train.location);
	}
}

/**
 * Determine if a route is occupied for a flash state.
 * The route is occupied if:
 *  - The pre-island is occupied
 *  - the island is occupied
 *
 * Once the train passes the island, it is no longer considered occupied for flashing purposes
 */
int is_route_occupied_for_flash(struct route* route){
	if(route->current_train.location == LOCATION_PRE_ISLAND_OCCUPIED ||
		route->current_train.location == LOCATION_ISLAND_OCCUPIED_INCOMING ||
		route->current_train.location == LOCATION_ISLAND_OCCUPIED){
		return 1;
	}

	return 0;
}

static void crossing_gate_flash(){
	enum GateFlashState expectedGateFlashState = FLASH_OFF;

	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.crossing_routes); x++){
		if(is_route_occupied_for_flash(&crossing_gate_state.crossing_routes[x])){
			expectedGateFlashState = FLASH_ON;
		}
	}

	if(expectedGateFlashState != crossing_gate_state.gate_flash_state){
		crossing_gate_state.gate_flash_state = expectedGateFlashState;

		if(crossing_gate_state.gate_flash_state == FLASH_ON){
			LOG_INF("Tracks occupied: flash on");
			crossing_gate_lower_arms();
		}else if(crossing_gate_state.gate_flash_state == FLASH_OFF){
			LOG_INF("Tracks not occupied: flash off");
			crossing_gate_raise_arms();
		}
	}
}

void crossing_gate_update(){
	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.crossing_routes); x++){
		crossing_gate_handle_single_route(&crossing_gate_state.crossing_routes[x]);
	}

	crossing_gate_flash();
}

void crossing_gate_incoming_event(uint64_t event_id){
	LOG_DBG("id: %llx activate: %llx", event_id, __builtin_bswap64(crossing_gate_state.general_events.BE_manual_gates_activate_event));
	if(event_id == __builtin_bswap64(crossing_gate_state.general_events.BE_manual_gates_activate_event)){

		// Find the first route that can be activated and activate it
		for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.crossing_routes); x++){
			struct route* route = &crossing_gate_state.crossing_routes[x];
			if(!route->config->route_enabled || !route->can_be_activated){
				continue;
			}

			route->current_train.last_seen_millis = k_uptime_get();
			route->current_train.location = LOCATION_PRE_ISLAND_OCCUPIED;
			route->current_train.direction = DIRECTION_RTL;
			route_update_train_seen(route, route->current_train.location);
			LOG_INF("Route %s: Manual activation", route->config->route_name);
			crossing_gate_update();
			break;
		}
	}
}

void crossing_gate_raise_arms(){
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[0].gpios[0], 0);
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[0].gpios[1], 1);
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[1].gpios[0], 0);
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[1].gpios[1], 1);

	if(crossing_gate_state.general_config.bell_behavior == BELL_RING_RAISE ||
			crossing_gate_state.general_config.bell_behavior == BELL_RING_LOWER_AND_RAISE){
		gpio_pin_set_dt(&crossing_gate_state.bell.enable, 1);
		k_timer_start(&crossing_gate_state.bell_disable_timer, K_MSEC(__builtin_bswap16(crossing_gate_state.general_config.bell_ring_time)), K_FOREVER);
	}else if(crossing_gate_state.general_config.bell_behavior == BELL_RING_WHILE_FLASH){
		gpio_pin_set_dt(&crossing_gate_state.bell.enable, 0);
	}

	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.pwm_config.pwm_configs); x++){
		struct pwm_bank* bank = &crossing_gate_state.pwm_banks[x];
		struct pwm_output_config* cfg = &crossing_gate_state.pwm_config.pwm_configs[x];
		int is_led = cfg->usage == 0;
		int step_size = 100;
		int msec_step = 100;

		if(is_led || cfg->output1_usage < 20){
			continue;
		}

		switch(cfg->servo_speed){
		case 1:
			step_size = 50;
			msec_step = 150;
			break;
		case 2:
			step_size = 50;
			msec_step = 100;
			break;
		case 3:
		default:
			break;
		case 4:
			step_size = 150;
			msec_step = 100;
			break;
		case 5:
			step_size = 150;
			msec_step = 50;
			break;
		}

		bank->servo_direction = 1;
		bank->servo1_step = step_size;
		bank->servo2_step = step_size;
		if(__builtin_bswap16(bank->config->BE_servo1_down_position) > __builtin_bswap16(bank->config->BE_servo1_up_position)){
			bank->servo1_step = step_size * -1;
		}
		if(__builtin_bswap16(bank->config->BE_servo2_down_position) > __builtin_bswap16(bank->config->BE_servo2_up_position)){
			bank->servo2_step = step_size * -1;
		}
		k_timer_start(&bank->servo_timer, K_MSEC(msec_step), K_MSEC(msec_step));
	}

	struct lcc_event_context* evt_ctx = lcc_context_get_event_context(crossing_gate_state.lcc_ctx);
	uint64_t produced_event = __builtin_bswap64(crossing_gate_state.general_events.BE_gates_active_event);
	lcc_event_produce_event(evt_ctx, produced_event);
}

void crossing_gate_lower_arms(){
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[0].gpios[0], 1);
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[0].gpios[1], 0);
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[1].gpios[0], 1);
	gpio_pin_set_dt(&crossing_gate_state.tortoise_control[1].gpios[1], 0);

	if(crossing_gate_state.general_config.bell_behavior == BELL_RING_LOWER ||
			crossing_gate_state.general_config.bell_behavior == BELL_RING_LOWER_AND_RAISE){
		gpio_pin_set_dt(&crossing_gate_state.bell.enable, 1);
		k_timer_start(&crossing_gate_state.bell_disable_timer, K_MSEC(__builtin_bswap16(crossing_gate_state.general_config.bell_ring_time)), K_FOREVER);
	}else if(crossing_gate_state.general_config.bell_behavior == BELL_RING_WHILE_FLASH){
		gpio_pin_set_dt(&crossing_gate_state.bell.enable, 1);
	}

	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.pwm_config.pwm_configs); x++){
		struct pwm_bank* bank = &crossing_gate_state.pwm_banks[x];
		struct pwm_output_config* cfg = &crossing_gate_state.pwm_config.pwm_configs[x];
		int is_led = cfg->usage == 0;
		int step_size = -100;
		int msec_step = 100;

		if(is_led || cfg->output1_usage < 20){
			continue;
		}

		switch(cfg->servo_speed){
		case 1:
			step_size = -50;
			msec_step = 150;
			break;
		case 2:
			step_size = -50;
			msec_step = 100;
			break;
		case 3:
		default:
			break;
		case 4:
			step_size = -150;
			msec_step = 100;
			break;
		case 5:
			step_size = -150;
			msec_step = 50;
			break;
		}

		bank->servo_direction = 0;
		bank->servo1_step = step_size;
		bank->servo2_step = step_size;
		if(__builtin_bswap16(bank->config->BE_servo1_down_position) > __builtin_bswap16(bank->config->BE_servo1_up_position)){
			bank->servo1_step = step_size * -1;
		}
		if(__builtin_bswap16(bank->config->BE_servo2_down_position) > __builtin_bswap16(bank->config->BE_servo2_up_position)){
			bank->servo2_step = step_size * -1;
		}
		k_timer_start(&bank->servo_timer, K_MSEC(msec_step), K_MSEC(msec_step));
	}

	struct lcc_event_context* evt_ctx = lcc_context_get_event_context(crossing_gate_state.lcc_ctx);
	uint64_t produced_event = __builtin_bswap64(crossing_gate_state.general_events.BE_gates_inactive_event);
	lcc_event_produce_event(evt_ctx, produced_event);
}

void crossing_gate_timer_expired(struct k_timer* timer_id){
	struct route* route = NULL;

	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.crossing_routes); x++){
		if(&(crossing_gate_state.crossing_routes[x].timeout) == timer_id){
			route = &crossing_gate_state.crossing_routes[x];
		}
	}

	if(route == NULL){
		LOG_ERR("Unable to find route for timer??");
		return;
	}

	k_timer_stop(timer_id);

	if(route->current_train.location != LOCATION_UNOCCUPIED){
		LOG_WRN("Route %s: timeout", route->config->route_name);
		route->current_train.location = LOCATION_UNOCCUPIED;
		route->current_train.direction = DIRECTION_UNKNOWN;
		k_timer_start(&route->reactivation_timeout, K_MSEC(5000), K_NO_WAIT);
		start_neighbor_reactivation(route);

		int data = 0xFFFF;
		k_msgq_put(&crossing_gate_state.pin_change_msgq, &data, K_NO_WAIT);
	}
}

void crossing_gate_reactivation_expired(struct k_timer* timer_id){
	struct route* route = NULL;

	for(int x = 0; x < ARRAY_SIZE(crossing_gate_state.crossing_routes); x++){
		if(&(crossing_gate_state.crossing_routes[x].reactivation_timeout) == timer_id){
			route = &crossing_gate_state.crossing_routes[x];
		}
	}

	if(route == NULL){
		LOG_ERR("Unable to find route for timer??");
		return;
	}

	k_timer_stop(timer_id);

	route->can_be_activated = 1;
}

void crossing_gate_servo_timer_expired(struct k_timer* timer_id){
	struct pwm_bank* bank = k_timer_user_data_get(timer_id);
	const struct pwm_dt_spec *ch = bank->servo_ch;
	int max_pwm1 = MAX(__builtin_bswap16(bank->config->BE_servo1_up_position), __builtin_bswap16(bank->config->BE_servo1_down_position));
	int min_pwm1 = MIN(__builtin_bswap16(bank->config->BE_servo1_up_position), __builtin_bswap16(bank->config->BE_servo1_down_position));
	int max_pwm2 = MAX(__builtin_bswap16(bank->config->BE_servo2_up_position), __builtin_bswap16(bank->config->BE_servo2_down_position));
	int min_pwm2 = MIN(__builtin_bswap16(bank->config->BE_servo2_up_position), __builtin_bswap16(bank->config->BE_servo2_down_position));
	int bank1_done = 0;
	int bank2_done = 0;

	bank->servo1_current_pos += bank->servo1_step;
	bank->servo2_current_pos += bank->servo2_step;
	if(bank->servo1_current_pos > max_pwm1){
		bank->servo1_current_pos = max_pwm1;
		bank1_done = 1;
	}else if(bank->servo1_current_pos < min_pwm1){
		bank->servo1_current_pos = min_pwm1;
		bank1_done = 1;
	}
	if(bank->servo2_current_pos > max_pwm2){
		bank->servo2_current_pos = max_pwm2;
		bank2_done = 1;
	}else if(bank->servo2_current_pos < min_pwm2){
		bank->servo2_current_pos = min_pwm2;
		bank2_done = 1;
	}
	pwm_set(ch[0].dev, ch[0].channel, PWM_MSEC(20), PWM_USEC(bank->servo1_current_pos), ch[0].flags);
	pwm_set(ch[1].dev, ch[1].channel, PWM_MSEC(20), PWM_USEC(bank->servo2_current_pos), ch[1].flags);

	if(bank1_done && bank2_done){
		k_timer_stop(timer_id);
	}
}

void crossing_gate_bell_timer_expired(struct k_timer* timer_id){
	gpio_pin_set_dt(&crossing_gate_state.bell.enable, 0);
}
