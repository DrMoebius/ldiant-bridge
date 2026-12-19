/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ldi_live_data: decoder for the Bosch eBike Live Data Interface (LDI)
 * protobuf message com.bosch.ebike.LiveData (proto/ebike_live_data.proto).
 *
 * Hand-rolled proto3 wire-format decoder. Only the fields used by the bridge
 * are decoded; unknown fields are skipped. "out" must be zero-initialized
 * before the call; only fields present in the payload are set.
 */
#ifndef LDI_LIVE_DATA_H
#define LDI_LIVE_DATA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* LightState enum values from the proto. */
enum ldi_light_state {
	LDI_LIGHT_INVALID = 0,
	LDI_LIGHT_OFF = 1,
	LDI_LIGHT_ON = 2,
};

/* Decoded com.bosch.ebike.LiveData message. */
struct ldi_live_data {
	/* The bike speed in 1/100 km/h. */
	bool has_speed;
	uint32_t speed;
	/* Rider cadence in rpm (proto allows negatives; LDI sends 0..32767). */
	bool has_cadence;
	int16_t cadence;
	/* Rider power in W. */
	bool has_rider_power;
	uint16_t rider_power;
	/* Ambient brightness in 1/1000 lux. */
	bool has_ambient_brightness;
	uint32_t ambient_brightness;
	/* Battery state of charge in % (0..100). */
	bool has_battery_soc;
	uint8_t battery_soc;
	/* Current time, UTC seconds since epoch. */
	bool has_time;
	int64_t time;
	/* Total distance in meters. */
	bool has_odometer;
	uint32_t odometer;
	/* Bike light state (enum ldi_light_state). */
	bool has_bike_light;
	uint8_t bike_light;
	/* True if the system is locked. */
	bool has_system_locked;
	bool system_locked;
	/* True if a charger is connected (not necessarily charging). */
	bool has_charger_connected;
	bool charger_connected;
	/* True if the light reserve state is active. */
	bool has_light_reserve_state;
	bool light_reserve_state;
	/* True while a Bosch Diagnosis Tool is connected to the bike. */
	bool has_diagnosis_program_active;
	bool diagnosis_program_active;
	/* True if the bike is (approximately) standing still. */
	bool has_bike_not_driving;
	bool bike_not_driving;
};

/* Decode one LDI notification payload.
 *
 * @param out     zero-initialized destination; fields absent from the payload
 *                keep their zero values.
 * @param buf     payload bytes (one protobuf message).
 * @param len     payload length.
 * @return true on success, false on malformed input (out may be partially
 *         filled; treat as invalid).
 */
bool ldi_live_data_decode(struct ldi_live_data *out, const uint8_t *buf, size_t len);

#endif /* LDI_LIVE_DATA_H */
