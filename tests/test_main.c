/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host-side unit tests for the ldi-bridge protocol core.
 * Build and run: make && ./test_ldi
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "csc_converter.h"
#include "ldi_live_data.h"
#include "ldi_state.h"

static int failures;

#define CHECK(cond)                                                        \
	do {                                                                   \
		if(!(cond)) {                                                      \
			failures++;                                                    \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
		}                                                                  \
	} while(0)

/* ---- protobuf decoder tests ---------------------------------------- */

static void test_decode_empty(void)
{
	struct ldi_live_data m;

	memset(&m, 0, sizeof(m));
	CHECK(ldi_live_data_decode(&m, (const uint8_t *)"", 0));
	CHECK(!m.has_speed && !m.has_rider_power && !m.has_battery_soc);
}

static void test_decode_full_message(void)
{
	/* Hand-encoded protobuf:
	 *   field 1  (speed=1234):          08 D2 09
	 *   field 2  (cadence=-5):          10 FB FF FF FF FF FF FF FF FF 01
	 *   field 5  (rider_power=250):     28 FA 01
	 *   field 10 (battery_soc=87):      50 57
	 *   field 12 (odometer=123456):     60 C0 C4 07
	 *   field 17 (bike_light=ON):       88 01 02
	 *   field 21 (system_locked=true):  A8 01 01
	 */
	static const uint8_t msg[] = {
		0x08, 0xD2, 0x09,
		0x10, 0xFB, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01,
		0x28, 0xFA, 0x01,
		0x50, 0x57,
		0x60, 0xC0, 0xC4, 0x07,
		0x88, 0x01, 0x02,
		0xA8, 0x01, 0x01,
	};
	struct ldi_live_data m;

	memset(&m, 0, sizeof(m));
	CHECK(ldi_live_data_decode(&m, msg, sizeof(msg)));
	CHECK(m.has_speed && m.speed == 1234);
	CHECK(m.has_cadence && m.cadence == -5);
	CHECK(m.has_rider_power && m.rider_power == 250);
	CHECK(m.has_battery_soc && m.battery_soc == 87);
	CHECK(m.has_odometer && m.odometer == 123456);
	CHECK(m.has_bike_light && m.bike_light == LDI_LIGHT_ON);
	CHECK(m.has_system_locked && m.system_locked);
	CHECK(!m.has_time && !m.has_charger_connected);
}

static void test_decode_unknown_fields_skipped(void)
{
	/* unknown field 3 varint, field 30 length-delimited "ABC",
	 * field 40 32-bit, then a known field 10 after them. */
	static const uint8_t msg[] = {
		0x18, 0x07,
		0xF2, 0x01, 0x03, 'A', 'B', 'C',
		0xC5, 0x02, 0x01, 0x02, 0x03, 0x04,
		0x50, 0x2A,
	};
	struct ldi_live_data m;

	memset(&m, 0, sizeof(m));
	CHECK(ldi_live_data_decode(&m, msg, sizeof(msg)));
	CHECK(m.has_battery_soc && m.battery_soc == 42);
}

static void test_decode_rejects_malformed(void)
{
	struct ldi_live_data m;
	static const uint8_t truncated[] = { 0x08 };        /* tag, no value */
	static const uint8_t bad_wire[] = { 0x12, 0x01, 0x41 }; /* field 1, wire 2 */
	static const uint8_t bad_soc[] = { 0x50, 0x65 };    /* 101% battery */
	static const uint8_t bad_power[] = { 0x28, 0x80, 0x80, 0x04 }; /* > 65535 W */

	memset(&m, 0, sizeof(m));
	CHECK(!ldi_live_data_decode(&m, truncated, sizeof(truncated)));
	memset(&m, 0, sizeof(m));
	CHECK(!ldi_live_data_decode(&m, bad_wire, sizeof(bad_wire)));
	memset(&m, 0, sizeof(m));
	CHECK(!ldi_live_data_decode(&m, bad_soc, sizeof(bad_soc)));
	memset(&m, 0, sizeof(m));
	CHECK(!ldi_live_data_decode(&m, bad_power, sizeof(bad_power)));
}

/* ---- converter tests ----------------------------------------------- */

static void test_converter_speed(void)
{
	struct ldi_csc_data d;

	ldi_csc_reset();
	CHECK(fabsf(ldi_csc_wheel_circumference_m() - 2.20f) < 0.01f);

	/* rolling at 25 km/h for 30 s: ~3.16 rev/s -> ~95 revolutions */
	ldi_csc_process_speed(25.0f, 0);
	for(uint64_t t = 500; t <= 30000; t += 500) {
		ldi_csc_process_speed(25.0f, t);
	}
	ldi_csc_get(&d);
	CHECK(d.wheel_revolutions >= 90 && d.wheel_revolutions <= 100);
	CHECK(d.wheel_event_time_csc != 0xFFFF);
	CHECK(d.wheel_event_time_power != 0xFFFF);

	/* stopping parks the event timestamps */
	ldi_csc_process_speed(0.0f, 31000);
	ldi_csc_get(&d);
	CHECK(d.wheel_event_time_csc == 0xFFFF);
	CHECK(d.wheel_event_time_power == 0xFFFF);

	/* Resuming after a pause longer than SPEED_TIMEOUT_MS (1500 ms)
	 * re-primes the counter without phantom revolutions. A resume
	 * within the timeout integrates across the gap instead - that is
	 * the BEStie reference behavior, kept deliberately. */
	uint16_t revs_before = d.wheel_revolutions;
	ldi_csc_process_speed(25.0f, 33000);
	ldi_csc_get(&d);
	CHECK(d.wheel_revolutions == (uint16_t)(revs_before + 1));
	CHECK(d.wheel_event_time_csc != 0xFFFF);
}

static void test_converter_cadence(void)
{
	struct ldi_csc_data d;

	ldi_csc_reset();

	/* 80 rpm for 5 s: ~1.33 rev/s -> 1 prime + ~6 whole revolutions */
	ldi_csc_process_cadence(80, 100000);
	ldi_csc_get(&d);
	CHECK(d.crank_revolutions == 1);
	CHECK(d.crank_event_time != 0xFFFF);

	for(uint64_t t = 100500; t <= 105000; t += 500) {
		ldi_csc_process_cadence(80, t);
	}
	ldi_csc_get(&d);
	CHECK(d.crank_revolutions >= 6 && d.crank_revolutions <= 8);

	/* coasting parks the crank event time */
	ldi_csc_process_cadence(0, 106000);
	ldi_csc_get(&d);
	CHECK(d.crank_event_time == 0xFFFF);
}

/* ---- state tests ---------------------------------------------------- */

static int handler_calls;
static void counting_handler(const struct ldi_live_data *merged)
{
	(void)merged;
	handler_calls++;
}

static void test_state_merge(void)
{
	struct ldi_live_data a, b;

	CHECK(ldi_state_register_handler(counting_handler));

	ldi_state_on_connected();
	CHECK(ldi_state_is_connected());

	memset(&a, 0, sizeof(a));
	a.has_rider_power = true;
	a.rider_power = 210;
	a.has_battery_soc = true;
	a.battery_soc = 63;
	ldi_state_merge(&a);

	/* partial update: cadence only; power must be retained */
	memset(&b, 0, sizeof(b));
	b.has_cadence = true;
	b.cadence = 77;
	ldi_state_merge(&b);

	const struct ldi_live_data *s = ldi_state_get();
	CHECK(s->has_rider_power && s->rider_power == 210);
	CHECK(s->has_battery_soc && s->battery_soc == 63);
	CHECK(s->has_cadence && s->cadence == 77);
	CHECK(handler_calls == 2);

	ldi_state_on_disconnected();
	CHECK(!ldi_state_is_connected());
	CHECK(!ldi_state_get()->has_rider_power);
}

int main(void)
{
	test_decode_empty();
	test_decode_full_message();
	test_decode_unknown_fields_skipped();
	test_decode_rejects_malformed();
	test_converter_speed();
	test_converter_cadence();
	test_state_merge();

	if(failures) {
		printf("%d test(s) FAILED\n", failures);
		return 1;
	}
	printf("all tests passed\n");
	return 0;
}
