/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ldi_state.h"

#include <string.h>

/* copy only optional fields that are set in src to dst, leave the rest untouched
 * (the merge semantics that keep partial LDI notifications coherent) */
static void ldi_state_cpy(struct ldi_live_data *dst, const struct ldi_live_data *src)
{
	if(src->has_speed) {
		dst->has_speed = true;
		dst->speed = src->speed;
	}
	if(src->has_cadence) {
		dst->has_cadence = true;
		dst->cadence = src->cadence;
	}
	if(src->has_rider_power) {
		dst->has_rider_power = true;
		dst->rider_power = src->rider_power;
	}
	if(src->has_ambient_brightness) {
		dst->has_ambient_brightness = true;
		dst->ambient_brightness = src->ambient_brightness;
	}
	if(src->has_battery_soc) {
		dst->has_battery_soc = true;
		dst->battery_soc = src->battery_soc;
	}
	if(src->has_time) {
		dst->has_time = true;
		dst->time = src->time;
	}
	if(src->has_odometer) {
		dst->has_odometer = true;
		dst->odometer = src->odometer;
	}
	if(src->has_bike_light) {
		dst->has_bike_light = true;
		dst->bike_light = src->bike_light;
	}
	if(src->has_system_locked) {
		dst->has_system_locked = true;
		dst->system_locked = src->system_locked;
	}
	if(src->has_charger_connected) {
		dst->has_charger_connected = true;
		dst->charger_connected = src->charger_connected;
	}
	if(src->has_light_reserve_state) {
		dst->has_light_reserve_state = true;
		dst->light_reserve_state = src->light_reserve_state;
	}
	if(src->has_diagnosis_program_active) {
		dst->has_diagnosis_program_active = true;
		dst->diagnosis_program_active = src->diagnosis_program_active;
	}
	if(src->has_bike_not_driving) {
		dst->has_bike_not_driving = true;
		dst->bike_not_driving = src->bike_not_driving;
	}
}

struct ldi_state {
	bool bike_connected;
	struct ldi_live_data data;
	ldi_state_handler_t handlers[LDI_STATE_MAX_HANDLERS];
	size_t handler_count;
};

static struct ldi_state state = {0};

bool ldi_state_register_handler(const ldi_state_handler_t handler)
{
	if(!handler || state.handler_count >= LDI_STATE_MAX_HANDLERS) {
		return false;
	}
	state.handlers[state.handler_count++] = handler;
	return true;
}

static void ldi_state_clear(void)
{
	memset(&state.data, 0, sizeof(state.data));
}

void ldi_state_on_connected(void)
{
	state.bike_connected = true;
	ldi_state_clear();
}

void ldi_state_on_disconnected(void)
{
	state.bike_connected = false;
	ldi_state_clear();
}

bool ldi_state_is_connected(void)
{
	return state.bike_connected;
}

void ldi_state_merge(const struct ldi_live_data *incoming)
{
	if(!incoming) {
		return;
	}

	ldi_state_cpy(&state.data, incoming);

	for(size_t i = 0; i < state.handler_count; i++) {
		state.handlers[i](&state.data);
	}
}

const struct ldi_live_data *ldi_state_get(void)
{
	return &state.data;
}
