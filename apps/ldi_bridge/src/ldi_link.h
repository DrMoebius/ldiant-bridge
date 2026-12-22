/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ldi_link: spec-compliant Bosch LDI BLE link (GAP peripheral + GATT client).
 *
 * Roles follow the Bosch LDI spec (bundled with BEStie at
 * proto/20260501_LiveDataInterface_V1_28042026.pdf): the accessory is the
 * GAP peripheral and advertises the LDI service UUID as a solicitation;
 * the eBike is the GAP central and GATT server and connects to us.
 */
#ifndef LDI_LINK_H
#define LDI_LINK_H

#include <stdbool.h>

/* Bring the BLE link layer up: bt_enable, load persisted bonds, register
 * callbacks, start connectable advertising with the LDI solicitation UUID.
 * Returns 0 on success, negative errno otherwise. Call once from main
 * after the ANT+ side is up. Only built when CONFIG_BT=y (dual.conf). */
int ldi_link_start(void);

/* True once at least one real LDI notification has been decoded on the
 * live link. The bench dummy feed (main.c feed_tick) reads this so the
 * synthetic ride stays off after first live contact: a brief BLE dropout
 * mid-ride must not re-inject dummy 200 W / 25 km/h into the merged
 * state (ride-4 evidence: 7 exact-200 W records between 262-1064 s).
 * The latch resets only on reboot. Only built when CONFIG_BT=y. */
bool ldi_link_live_data_seen(void);

#endif /* LDI_LINK_H */
