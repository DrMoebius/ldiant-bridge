# Port plan (LDI -> ANT+ on one nRF52840)

Goal: Bosch Smart System eBike (LDI over BLE) -> ANT+ Bicycle Power + Bike
Speed/Cadence sensors, for a fenix 6S. No ANT SoftDevice, no Garmin license:
RadiANT (Apache-2.0) provides the ANT+ link layer and BLE plumbing as a Zephyr
module.

## Phase 1 - protocol core (host-testable, no SDK) - DONE

- `ldi_live_data`: hand-rolled proto3 decoder for `com.bosch.ebike.LiveData`.
  LDI facts: 128-bit base UUID E4CCDBE2-2A2A-B481-E911-A2EA-..., service
  0xEB20, characteristic 0xEB21 (notify + read). Reference: BEStie
  `src/ble/ble_ldi_c/` (GPL-3.0).
- `ldi_state`: partial-update merge, ported from BEStie ebike_state_mgr.
- `csc_converter`: rpm/km-h -> cumulative revolution counters + event
  timestamps, ported from BEStie (constants are ride-tested; see file header).
- `tests/`: host unit tests.

## Phase 2 - Zephyr app skeleton (ANT+ side first)

- `apps/ldi_bridge/`: prj.conf + dual.conf (BLE central + ANT+ concurrent),
  board targets: nrf52840dk first.
- ANT+ masters up early with dummy data so the fenix can pair on the
  workbench before the bike link works:
  - Bicycle Power (device type 11): instant power (W) via power-only pages,
    cadence via crank event data (csc_converter).
  - Bike Speed (BSC 0x79): wheel revolutions + event time.
  - Common battery page on both: the BRIDGE BOARD's battery (bike battery_soc
    goes to the debug log only - the Kiox already shows it, and sensor
    battery does not reach the FIT file anyway).

## Phase 3 - LDI central

- Zephyr BLE central port of BEStie's ble_ldi_c: scan for LDI service
  0xEB20, connect, GATT discover, read char 0xEB21 once, subscribe to
  notifications, feed decoder -> ldi_state -> csc_converter -> ANT+ masters.
- Security: standard BLE bonding; "add component" happens in the Bosch Flow
  app (bike pairs to the bridge; bike is GATT server, bridge is central).
- Connection params: zero slave latency on the bike link (LDI notification
  latency matters; BEStie enforces the same).

## Phase 4 - bring-up, tuning, ride testing

- Filter constants and page rates under real rides; dropout/reconnect
  handling; power draw.

## Known non-goals

- Assist mode / motor power / range: not present in LDI at all.
- LEV profile: fenix 6S cannot consume it; LEV also lacks rider power.
- FTMS output: unnecessary for the fenix (no BLE FTMS support); RadiANT's BLE
  CPS/CSCS/FTMS encoders could be added later for head units.

## Repo/flow notes

- GitHub connector is read-only for contents: commits are pushed by the
  owner; build errors travel back as issues or pasted logs.
- License: GPL-3.0-or-later (BEStie-derived code). Proto file Apache-2.0.
