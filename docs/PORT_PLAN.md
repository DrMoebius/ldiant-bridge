# Port plan (LDI -> ANT+ on one nRF52840)

Goal: Bosch Smart System eBike (LDI over BLE) -> ANT+ Bicycle Power + Bike
Speed/Cadence sensors, for a Garmin fenix 6S. No ANT SoftDevice, no Garmin
license: RadiANT (Apache-2.0) provides the ANT+ link layer and BLE plumbing
as a Zephyr module pinned at v1.3.0 in west.yml (NCS v3.4.3).

## Development workflow

- Build/flash/debug happens locally (macOS, VS Code, nRF Connect extension,
  Mistral Vibe Code agent) against this repo.
- The Vibe Work assistant that authored Phase 1 has READ-only GitHub access:
  it can review pushed code, issues and build logs, but cannot push. Design
  questions, protocol research and the weekly BEStie/RadiANT repo watch stay
  with it (its Knowledge holds the full project history).
- Build-error iteration: run `west build`, paste errors into the Code agent
  or a GitHub issue titled "build fails: ...".

## Phase 1 - protocol core (host-testable, no SDK) - DONE

- `src/ldi_live_data.[ch]`: hand-rolled proto3 decoder for
  `com.bosch.ebike.LiveData` (no nanopb dependency).
  LDI facts: 128-bit base UUID E4CCDBE2-2A2A-B481-E911-A2EA-..., service
  0xEB20, characteristic 0xEB21 (notify + read). Reference: BEStie
  `src/ble/ble_ldi_c/` (GPL-3.0).
- `src/ldi_state.[ch]`: partial-update merge, ported from BEStie
  ebike_state_mgr.
- `src/csc_converter.[ch]`: rpm/km-h -> cumulative revolution counters +
  event timestamps, ported from BEStie (constants are ride-tested; see file
  header).
- `tests/`: host unit tests. Run: `cd tests && make test`.

## Phase 2 - Zephyr app skeleton (ANT+ side first) - WORKBENCH DONE

- `apps/ldi_bridge/`: prj.conf + dual.conf (BLE central + ANT+ concurrent).
  Dev board is a nice!nano/Pro-Micro nRF52840 clone (not the DK): Adafruit-style
  UF2 bootloader (volume NICENANO) + SoftDevice S140 7.3.0, flashed per the
  BEStie manual - the bootloader runs on top of the SD, so the SD must stay.
  Build target: `promicro_nrf52840/nrf52840/uf2`.
- FLASH LAYOUT (hard-won, do not regress): this bootloader jumps to the first
  page after the installed SoftDevice - it reads the SD size field at flash
  0x3008 at runtime (S140 7.3.0 => app at 0x27000), not a fixed offset. The
  promicro uf2 target defaults to the S140 v6 layout (app at 0x26000); with
  S140 7.3.0 installed that one-page mismatch means the app never runs
  (symptoms: no USB port, fenix hears nothing, red LED flickers - the flicker
  is the bootloader's own 300 ms breathing pattern during its reset loop, not
  app code). Fix: `apps/ldi_bridge/boards/promicro_nrf52840_nrf52840_uf2.overlay`
  switches the target to the sdv7 layout (app at 0x27000). Any image flashed to
  this board - including RadiANT release UF2s, which are linked at 0x26000 -
  must be linked at the installed SD's end address.
- Workbench result: fenix 6S pairs with both dummy masters (Bicycle Power ID
  12345, 200 W / 90 rpm; BSC ID 12346, 25 km/h). In app mode the red LED stays
  dark (P0.15; blue LED is the charge indicator). Console is USB CDC ACM on
  the USB-C port - the promicro target's board default (cdc_acm_serial
  devicetree include + Kconfig) routes printk there; verified by reading the
  boot banner from /dev/cu.usbmodem* on the Mac. Bring-up debug signals: the
  fenix, the red LED, and the USB serial log.
- ANT+ masters up early with dummy data so the fenix can pair on the
  workbench before the bike link works:
  - Bicycle Power (device type 11): instant power (W) via power-only pages,
    cadence via crank event data (csc_converter).
  - Bike Speed (BSC 0x79): wheel revolutions + event time.
  - Common battery page on the POWER master only: the BRIDGE BOARD's
    battery (bike battery_soc goes to the debug log only - the Kiox already
    shows it, and sensor battery does not reach the FIT file anyway).
    Not on the 0x79 speed channel: RadiANT's combined page fills every
    message slot, so it has no background rotation for page 82. Decided:
    battery on the speed sensor is not needed.
- RadiANT references for this phase (v1.3.0 has no samples/csc_sensor):
  radiant/samples/hr_transmitter (master TX pattern), apps/power_meter
  (ANT+ bike power master), radiant/src/radiant_radio_*.c (radio backends),
  radiant/include/radiant/radiant_sensor_power.h and radiant_sensor_csc.h
  (the publisher APIs the app feeds). Per its README: add only the west
  module, never `import:` its own west.yml.

## Phase 3 - LDI link (BLE) - IN PROGRESS

- Roles per the Bosch LDI spec (bundled with BEStie at
  proto/20260501_LiveDataInterface_V1_28042026.pdf): the bridge is the GAP
  PERIPHERAL and GATT client; the eBike is the GAP central and GATT server.
  The bike never advertises 0xEB20 - the bridge advertises connectable with
  the LDI service UUID in the Service Solicitation AD type (spec 2.1.3.4,
  2.1.5.3.1) and the bike connects to it. (An earlier draft of this plan
  had the bridge as a scanning central; the spec rules that out.)
- GATT client flow (BEStie ble_ldi_c), implemented in
  apps/ldi_bridge/src/ldi_link.c: discover service 0xEB20 / characteristic
  0xEB21 (128-bit base 0000xxxx-EAA2-11E9-81B4-2A2AE2DBCCE4), ATT MTU
  exchange >= 247 initiated by us (spec 2.1.5.7.1), Data Length Update
  >= 251 initiated by us (spec 2.1.5.7.2; eBike known issue LDI-001),
  initial read of 0xEB21, subscribe to notifications, decode with
  src/ldi_live_data.c -> ldi_state -> csc_converter -> ANT+ masters.
  Decoded messages are handed from the BT RX thread to the system
  workqueue, so the publisher chain runs on one thread.
- Security (spec 2.1.7): the eBike initiates pairing and requests
  encryption (mode 1 level 2, Just Works with LE Secure Connections,
  mandatory bonding); the bridge only accepts. Bonds persist via
  settings/FCB in the storage_partition (0xEC000). "Add component"
  happens in the Bosch Flow app; the bridge advertises as "ldi-bridge"
  (CONFIG_BT_DEVICE_NAME, scan response).
- Connection params: requested 100-250 ms interval, slave latency 0,
  3000 ms timeout (BEStie app_config.h); the eBike dictates as central.
  Zero latency matters because the bridge must stay awake to RECEIVE
  notifications. Advertising interval 250 ms (BEStie: longer intervals
  cause pairing failures).
- Reconnect (spec 2.1.6.1.3): on link loss re-enter connectable
  advertising (with backoff); ANT+ keeps broadcasting regardless of link
  state - never silence.
- Radio sharing: ANT + BLE concurrent via RadiANT's MPSL gate
  (RADIANT_BACKEND_NRF_GATE_MPSL) + CONFIG_MPSL_TIMESLOT_SESSION_COUNT=2;
  build with dual.conf. Acceptance: fenix still pairs and receives data
  with BLE active.
- Bench feed stays available via CONFIG_LDI_BRIDGE_DUMMY_FEED (app
  Kconfig, default y); suppressed at runtime while a live LDI link is up.
- Note: RadiANT v1.3.0's radiant_ble_central is a fitness-sensor reference
  (HR/CPS/CSC); the LDI link is written on stock Zephyr host APIs
  following its patterns.

## Phase 4 - bring-up, tuning, ride testing

- Filter constants and page rates under real rides; dropout/reconnect
  handling; power draw.

## Known non-goals

- Assist mode / motor power / range: not present in LDI at all.
- LEV profile: fenix 6S cannot consume it; LEV also lacks rider power.
- FTMS output: unnecessary for the fenix (no BLE FTMS support); RadiANT's
  BLE CPS/CSCS/FTMS encoders could be added later for other head units.

## License

GPL-3.0-or-later (BEStie-derived code ported: csc_converter, state mgr).
Proto file stays Apache-2.0 (Bosch). See README.md Credits section.
