/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ldi_state: merged state of the connected eBike.
 *
 * Ported in spirit from BEStie (https://github.com/bestie-org/BEStie, GPL-3.0)
 * src/handlers/ebike_state_mgr.c by Michał Lower (keton): LDI notifications
 * carry partial updates (only fields that changed), so a merge of the latest
 * values must be kept and only single-ebike connection semantics enforced
 * upstream (in the Zephyr BLE layer).
 */
#ifndef LDI_STATE_H
#define LDI_STATE_H

#include <stdbool.h>

#include "ldi_live_data.h"

#define LDI_STATE_MAX_HANDLERS 4

/* Called after each merged update; merged is the combined latest state.
 * The application (ANT+ publisher) reads it to refresh outgoing pages. */
typedef void (*ldi_state_handler_t)(const struct ldi_live_data *merged);

/* Register a handler. Returns false when LDI_STATE_MAX_HANDLERS is full. */
bool ldi_state_register_handler(ldi_state_handler_t handler);

/* Mark bike connected and clear the merged state (fresh ride). */
void ldi_state_on_connected(void);

/* Mark bike disconnected (clears merged state). */
void ldi_state_on_disconnected(void);

bool ldi_state_is_connected(void);

/* Merge one decoded LDI message into the state and notify handlers.
 * Call for both the initial read and every notification. */
void ldi_state_merge(const struct ldi_live_data *incoming);

/* Current merged state (valid only while connected). */
const struct ldi_live_data *ldi_state_get(void);

#endif /* LDI_STATE_H */
