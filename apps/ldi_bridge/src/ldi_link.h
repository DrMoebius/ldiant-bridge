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

#endif /* LDI_LINK_H */
