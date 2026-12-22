/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ldi_csc: converter from LDI instantaneous values (rpm, km/h) to the
 * cumulative revolution counters and event timestamps required by the
 * ANT+ Bicycle Power and Bike Speed/Cadence profiles.
 *
 * Ported from BEStie (https://github.com/bestie-org/BEStie, GPL-3.0)
 * csc_converter.c by Michał Lower (keton). Filter constants and the
 * stationary/timeout handling encode real-ride testing; keep them unless
 * you have reasons to retune.
 *
 * ANT+ BSC pages want:
 *   - cumulative wheel/crank revolution counts (uint16, wrap-around)
 *   - last event time in 1/1024 s ticks (BSC) or 1/2048 s (Bicycle Power)
 * LDI instead reports instantaneous speed/cadence, sparsely (cadence gaps
 * up to ~4.2 s at low rpm). This module low-pass filters the inputs and
 * integrates them into whole revolutions, back-dating each event to the
 * estimated moment the revolution completed.
 */
#ifndef LDI_CSC_H
#define LDI_CSC_H

#include <stdbool.h>
#include <stdint.h>

struct ldi_csc_data {
	uint16_t wheel_revolutions;
	uint16_t wheel_event_time_csc;     /* 1/1024 s ticks, 0xFFFF = never/stationary */
	uint16_t wheel_event_time_power;   /* 1/2048 s ticks, 0xFFFF = never/stationary */
	uint16_t crank_revolutions;
	uint16_t crank_event_time;         /* 1/1024 s ticks, 0xFFFF = never/stopped */
};

/* Feed one LDI cadence sample (rpm). timestamp_ms is a monotonic ms clock. */
void ldi_csc_process_cadence(int16_t cadence_rpm, uint64_t timestamp_ms);

/* Feed one LDI speed sample (km/h, already scaled down from 1/100 km/h). */
void ldi_csc_process_speed(float speed_kph, uint64_t timestamp_ms);

/* Current counter state, for the ANT+ master pages. */
void ldi_csc_get(struct ldi_csc_data *out);

/* Virtual wheel circumference in meters. Pure transport encoding - see the
 * cancellation note at the constant in csc_converter.c / app Kconfig
 * (LDI_BRIDGE_WHEEL_CIRC_MM): matched constant pairs cancel exactly. */
float ldi_csc_wheel_circumference_m(void);

/* Reset all counters (e.g. on bike disconnect). */
void ldi_csc_reset(void);

#endif /* LDI_CSC_H */
