/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ldi_live_data.h"

/* Field numbers of com.bosch.ebike.LiveData (see proto/ebike_live_data.proto). */
enum {
	LDI_FIELD_SPEED = 1,
	LDI_FIELD_CADENCE = 2,
	LDI_FIELD_RIDER_POWER = 5,
	LDI_FIELD_AMBIENT_BRIGHTNESS = 9,
	LDI_FIELD_BATTERY_SOC = 10,
	LDI_FIELD_TIME = 11,
	LDI_FIELD_ODOMETER = 12,
	LDI_FIELD_BIKE_LIGHT = 17,
	LDI_FIELD_SYSTEM_LOCKED = 21,
	LDI_FIELD_CHARGER_CONNECTED = 22,
	LDI_FIELD_LIGHT_RESERVE_STATE = 23,
	LDI_FIELD_DIAGNOSIS_PROGRAM_ACTIVE = 24,
	LDI_FIELD_BIKE_NOT_DRIVING = 25,
};

struct ldi_pb_buf {
	const uint8_t *p;
	size_t len;
	size_t pos;
};

/* proto3 wire types */
#define LDI_WT_VARINT 0u
#define LDI_WT_64BIT 1u
#define LDI_WT_LEN 2u
#define LDI_WT_32BIT 5u

static bool ldi_pb_varint(struct ldi_pb_buf *b, uint64_t *out)
{
	uint64_t v = 0;
	unsigned shift = 0;

	while (b->pos < b->len) {
		uint8_t byte = b->p[b->pos++];
		v |= (uint64_t)(byte & 0x7fu) << shift;
		if (!(byte & 0x80u)) {
			*out = v;
			return true;
		}
		shift += 7;
		if (shift >= 64) {
			return false; /* more than 10 varint bytes: malformed */
		}
	}
	return false; /* truncated varint */
}

static bool ldi_pb_skip(struct ldi_pb_buf *b, uint8_t wire)
{
	switch (wire) {
	case LDI_WT_VARINT: {
		uint64_t v;
		return ldi_pb_varint(b, &v);
	}
	case LDI_WT_64BIT:
		if (b->len - b->pos < 8) {
			return false;
		}
		b->pos += 8;
		return true;
	case LDI_WT_LEN: {
		uint64_t n;
		if (!ldi_pb_varint(b, &n) || n > (uint64_t)(b->len - b->pos)) {
			return false;
		}
		b->pos += (size_t)n;
		return true;
	}
	case LDI_WT_32BIT:
		if (b->len - b->pos < 4) {
			return false;
		}
		b->pos += 4;
		return true;
	default:
		return false;
	}
}

/* Read a varint and store it as an unsigned field with a maximum value. */
static bool ldi_pb_read_u32(struct ldi_pb_buf *b, uint32_t max, uint32_t *dst)
{
	uint64_t v;

	if (!ldi_pb_varint(b, &v) || v > max) {
		return false;
	}
	*dst = (uint32_t)v;
	return true;
}

bool ldi_live_data_decode(struct ldi_live_data *out, const uint8_t *buf, size_t len)
{
	struct ldi_pb_buf b;

	if (!out || (!buf && len)) {
		return false;
	}

	b.p = buf;
	b.len = len;
	b.pos = 0;

	while (b.pos < b.len) {
		uint64_t key;
		uint32_t field;
		uint8_t wire;

		if (!ldi_pb_varint(&b, &key)) {
			return false;
		}
		field = (uint32_t)(key >> 3);
		wire = (uint8_t)(key & 7u);
		if (field == 0) {
			return false; /* field number 0 is invalid */
		}

		switch (field) {
		case LDI_FIELD_SPEED:
			if (wire != LDI_WT_VARINT ||
			    !ldi_pb_read_u32(&b, UINT32_MAX, &out->speed)) {
				return false;
			}
			out->has_speed = true;
			break;

		case LDI_FIELD_CADENCE: {
			uint64_t v;
			int32_t cadence;

			if (wire != LDI_WT_VARINT || !ldi_pb_varint(&b, &v)) {
				return false;
			}
			/* proto3 int32: negative values use 10-byte two's complement. */
			cadence = (int32_t)(uint32_t)v;
			if (cadence < -32768 || cadence > 32767) {
				return false;
			}
			out->cadence = (int16_t)cadence;
			out->has_cadence = true;
			break;
		}

		case LDI_FIELD_RIDER_POWER: {
			uint32_t v;

			if (wire != LDI_WT_VARINT ||
			    !ldi_pb_read_u32(&b, 65535u, &v)) {
				return false;
			}
			out->rider_power = (uint16_t)v;
			out->has_rider_power = true;
			break;
		}

		case LDI_FIELD_AMBIENT_BRIGHTNESS:
			if (wire != LDI_WT_VARINT ||
			    !ldi_pb_read_u32(&b, UINT32_MAX, &out->ambient_brightness)) {
				return false;
			}
			out->has_ambient_brightness = true;
			break;

		case LDI_FIELD_BATTERY_SOC: {
			uint32_t v;

			if (wire != LDI_WT_VARINT ||
			    !ldi_pb_read_u32(&b, 100u, &v)) {
				return false;
			}
			out->battery_soc = (uint8_t)v;
			out->has_battery_soc = true;
			break;
		}

		case LDI_FIELD_TIME: {
			uint64_t v;

			if (wire != LDI_WT_VARINT || !ldi_pb_varint(&b, &v)) {
				return false;
			}
			out->time = (int64_t)v;
			out->has_time = true;
			break;
		}

		case LDI_FIELD_ODOMETER:
			if (wire != LDI_WT_VARINT ||
			    !ldi_pb_read_u32(&b, UINT32_MAX, &out->odometer)) {
				return false;
			}
			out->has_odometer = true;
			break;

		case LDI_FIELD_BIKE_LIGHT: {
			uint32_t v;

			if (wire != LDI_WT_VARINT ||
			    !ldi_pb_read_u32(&b, 2u, &v)) {
				return false;
			}
			out->bike_light = (uint8_t)v;
			out->has_bike_light = true;
			break;
		}

		case LDI_FIELD_SYSTEM_LOCKED:
		case LDI_FIELD_CHARGER_CONNECTED:
		case LDI_FIELD_LIGHT_RESERVE_STATE:
		case LDI_FIELD_DIAGNOSIS_PROGRAM_ACTIVE:
		case LDI_FIELD_BIKE_NOT_DRIVING: {
			uint64_t v;
			bool value;

			if (wire != LDI_WT_VARINT || !ldi_pb_varint(&b, &v)) {
				return false;
			}
			value = (v != 0);
			switch (field) {
			case LDI_FIELD_SYSTEM_LOCKED:
				out->system_locked = value;
				out->has_system_locked = true;
				break;
			case LDI_FIELD_CHARGER_CONNECTED:
				out->charger_connected = value;
				out->has_charger_connected = true;
				break;
			case LDI_FIELD_LIGHT_RESERVE_STATE:
				out->light_reserve_state = value;
				out->has_light_reserve_state = true;
				break;
			case LDI_FIELD_DIAGNOSIS_PROGRAM_ACTIVE:
				out->diagnosis_program_active = value;
				out->has_diagnosis_program_active = true;
				break;
			default:
				out->bike_not_driving = value;
				out->has_bike_not_driving = true;
				break;
			}
			break;
		}

		default:
			if (!ldi_pb_skip(&b, wire)) {
				return false;
			}
			break;
		}
	}

	return true;
}
