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
    shows it). Corrected 2026-12-22: sensor battery DOES reach the FIT
    file - device_info.battery_voltage records the page 82 voltage (ride
    FITs show it, e.g. 4.199 V from the old dummy). Not on the 0x79 speed
    channel: RadiANT's combined page fills every message slot, so it has
    no background rotation for page 82. Decided: battery on the speed
    sensor is not needed; the fenix shows battery status on the power
    sensor only.
- RadiANT references for this phase (v1.3.0 has no samples/csc_sensor):
  radiant/samples/hr_transmitter (master TX pattern), apps/power_meter
  (ANT+ bike power master), radiant/src/radiant_radio_*.c (radio backends),
  radiant/include/radiant/radiant_sensor_power.h and radiant_sensor_csc.h
  (the publisher APIs the app feeds). Per its README: add only the west
  module, never `import:` its own west.yml.

## Phase 3 - LDI link (BLE) - DONE (ride-tested)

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

- Note: RadiANT v1.3.0's radiant_ble_central is a fitness-sensor reference
  (HR/CPS/CSC); the LDI link is written on stock Zephyr host APIs
  following its patterns.
- Outcome (2026-12-21/22): bonded link with the bike, notifications decoded
  at 2.5-4.3 Hz, four real commutes recorded on the fenix. Ride evidence:
  distance -0.1% vs Bosch, power corr 0.95-0.98 with identical max power,
  zero ANT+ dropouts. The dummy feed is suppressed while the live link is
  up, and since 7c23f19 it never resumes after first live contact (brief
  mid-ride dropouts used to leak dummy 200 W records into the ride's power
  history - 7 exact-200 W records in one ride).

## Phase 4 - bring-up, tuning, ride testing - CODE-COMPLETE (known issues below carry forward)

Scoreboard (2026-12-22, HEAD 98a3cde):

- Item 2 wheel circumference: DONE, ride-verified (baa25e5).
  CONFIG_LDI_BRIDGE_WHEEL_CIRC_MM (default 2200 mm) is pure transport
  encoding - revs are synthesized from LDI speed, so a MATCHED pair
  (converter constant == fenix wheel size setting) cancels exactly in
  distance and speed. The fenix wheel size must be set to 2200 mm
  manually. Ride-verified: fenix 7.92 km = Bosch 7.92 km.
- Item 3 stale power coasting: DONE, ride-verified (0a5b929). main.c
  forces 0 W when the bike reports idle (rider_power == 0 or cadence <= 0);
  stale_ms = 2500 now governs only total feed silence. Stale power after
  stopping went from 25 s to 3 s max on ride 3.
- Item 4 bridge battery: DONE, bench-verified (98a3cde). SAADC channel 0
  on the built-in VDDH/5 divider (upstream Zephyr commit 3012bd7 pattern
  for promicro_nrf52840) -> voltage-divider node at the radiant,battery
  chosen node -> RadiANT's glue polls it (at boot, then every 60 s) and
  maps volts to state of charge through its Li-ion OCV table. Page 82 on
  the POWER channel only. Caveats: on USB power VDDH follows VBUS
  (~4.85 V measured on the bench), so the reading cannot distinguish USB
  from a full cell - on a ride it is the cell voltage; the fenix shows
  the status ("good" at 100% SOC) on the power sensor, and the speed
  sensor never shows a battery.
- Dummy feed leak: FIXED (7c23f19). feed_tick used to re-enable the dummy
  on any brief BLE dropout, leaking dummy 200 W / 25 km/h into the ride
  (7 exact-200 W records in ride 4; 2-6 in the other recent rides). A
  live_data_seen latch now keeps the dummy off after first live contact;
  power-cycling the board restores it for bench sessions. The latch path
  itself is not yet exercised against a real dropout.
- Item 1 event times: speed PROVEN accurate - ratio median 1.000, corr
  0.987 vs Bosch on ride 4. The suspected "speed freeze" was a FIT
  misreading, not a firmware bug: enhanced_altitude raw/1000 (444-464 m
  of valley elevation) looks deceptively like m/s; the real speed is
  record field 73 (enhanced_speed). Legacy field 6 is absent on this
  fenix and session/lap speed summaries are invalid - verify unknown FIT
  field IDs against the profile before interpreting them.
  OPEN: cadence underread -8 rpm vs Bosch while pedaling (corr ~0.6-0.7) -
  suspect the crank event-time path (CADENCE_TIMEOUT_MS = 4500; the fast
  path primes +1 crank rev back-dated one period).

Open threads for the next testing round:

- Cadence underread (-8 rpm vs Bosch) - investigate the crank event-time
  path in csc_converter.c.
- Fast-path resume transient: after a feed gap > 1.5 s (SPEED_TIMEOUT_MS)
  the converter primes +1 rev back-dated only one period, so the
  event-time jump spans the whole gap (bench: 1646 ticks for 1 rev ->
  implied 4.93 km/h vs fed 22.75). Small robustness fix sketched, not
  implemented.
- Dummy-latch dropout test: connect the bike, force a brief link loss,
  confirm no dummy 200 W reaches the watch.
- A longer ride (rides so far are ~20-25 min commutes).
- Capture hygiene: USB log lines are LOST when nobody reads the port -
  start `cat /dev/cu.usbmodem*` before the session. One capture showed a
  ~123 s byte-loss hole at the bike-connect transition (mid-line cut;
  suspected USB CDC buffer overflow at the connect printk burst).

State at pause (2026-12-22): HEAD 98a3cde, commits local (pushed via VS
Code). The board runs the DIAG build of HEAD (diag logging on; over the
air identical to production - previous rides ran on diag builds without
issue). Rebuild production with `-DEXTRA_CONF_FILE="dual.conf"` before
riding if the console spam is unwanted.

## Phase 5 - power management + second-bike support - PLANNED, ON HOLD

Status 2026-12-22: plan received from the Vibe Work assistant; NO code
written yet. On hold until bench verification is possible again (user
resumes in a few days). Commits happen only after bench verification,
per the rules below. When resuming, start with workstream 1.

Baseline (do not regress): Phase 4 code-complete and ride-tested (see
scoreboard above). Power -0.1% bias, corr 0.95-0.98 vs Bosch; distance
-0.1% (matched 2200 mm pair); speed corr 0.987, ratio 1.000 (no speed
bug - the "freeze" was a FIT field misread); zero radio dropouts.
Cadence ~8 rpm low vs Bosch: known, low priority, OUT of scope here.

Workstream 1 - ANT+ broadcast gating (land first, lowest risk):
- Open channels at boot as today; stop transmitting ride pages when
  there is no data source (no live LDI link AND no dummy feed).
  CONFIG_LDI_BRIDGE_DUMMY_FEED=y makes the dummy a data source, so bench
  pairing keeps working.
- CLOSE the channels rather than broadcasting zeros (honest "sensor
  absent" on the head unit). Resume immediately when data returns; the
  fenix must re-find both sensors within seconds (bench-verify).
- Mid-ride LDI dropouts must NOT stop ANT+: sustained-loss timeout as a
  Kconfig option, default ~120 s. Design sketch: with the dummy default
  y, boot always has a data source; a ride's source is the live link; on
  dropout the 7c23f19 latch keeps the dummy off, so broadcast the last
  state until the timeout, then close; data returns -> resume.
- The gating state machine goes in src/ (host-testable), with tests/
  coverage - not buried in main.c.

Workstream 2 - duty-cycled burst sleep (Kconfig, default n until proven):
- Observed: the cell on VDDH drained to "low" after ~1 week of powered
  standby; LDI advertising idles ~1 mA. Target: months of battery via
  ~2-5 uA sleep most of the time with RTC-scheduled wake.
- Scheme: from idle (no BLE connection) sleep; RTC wakes every N seconds
  (Kconfig burst length/period, e.g. 3 s / 30 s); during the burst
  advertise the LDI solicitation; on BLE connection stay fully active;
  otherwise back to sleep.
- FEASIBILITY FLAG, spike first: on the nRF52840 the RTC is NOT a
  System OFF wake source (the PS lists GPIO DETECT, LPCOMP ANADETECT,
  NFC field, reset only) - true system-off + RTC wake is not achievable
  on this chip. The ~2-5 uA target matches System ON sleep with RTC
  wake and RAM retention, which is achievable. With the SoftDevice
  present, system-off goes via sd_power_system_off().
- Bench-verify: SoftDevice/RadiANT re-init across many wake cycles
  (soak test), bike connects within one burst period, no bond loss
  across sleep cycles, battery ADC still reports after resume, page-82
  value sane after resume. Document expected average current and the
  state machine in this section.

Workstream 3 - second-bike support (one bike at a time):
- The link layer is already peer-agnostic (re-advertise + per-connection
  LDI service validation, mandatory Just Works bonding in settings/FCB).
  Verify/bump CONFIG_BT_MAX_PAIRED >= 2 and confirm settings/FCB has
  room for multiple bonds, so bike A's bond survives pairing bike B.
- Audit the reconnect state machine for cross-peer state leaks:
  drop_streak, subscribe_pending and the cached GATT handles
  (svc_end_handle, chrc_value_handle, mtu_done, secured, read_done,
  subscribed) are file-statics in ldi_link.c with single-peer
  assumptions. Keep per-connection service re-discovery exactly as today.
- DECIDE and document the new-pairing policy - USER'S CALL (trust
  model): open acceptance (current; note the neighbor's-bike scenario)
  vs a pairing window after boot. Document the add-a-bike procedure
  (Flow app component flow). Bench pairing test with bike B is deferred
  until that bike exists; everything else code-complete.

Rules of engagement:
- Each workstream = separate commits with bench verification notes in
  the commit messages.
- Do NOT touch: the power path, the Phase 1 pipeline merge logic, the
  ANT+ channel configs, the cancellation-documented circumference
  semantics. New constants/options go in Kconfig, not hardcoded.
- Extend host unit tests (tests/, `cd tests && make test`) for anything
  changed in the link state machine or feed gating.
- Update this document with progress as we go.

Acceptance (non-blocking): the long validation ride - hour-plus, full
system live, FIT pair from fenix + Flow afterward, battery observed
before/after plus standby decline rate. Design everything so that ride
is a validation, not a debugging session.

## Known non-goals

- Assist mode / motor power / range: not present in LDI at all.
- LEV profile: fenix 6S cannot consume it; LEV also lacks rider power.
- FTMS output: unnecessary for the fenix (no BLE FTMS support); RadiANT's
  BLE CPS/CSCS/FTMS encoders could be added later for other head units.

## License

GPL-3.0-or-later (BEStie-derived code ported: csc_converter, state mgr).
Proto file stays Apache-2.0 (Bosch). See README.md Credits section.

## Appendix - resuming on this Mac (environment notes, 2026-12-22)

- Toolchain env (west is NOT on PATH in a fresh shell):
  TC=/opt/nordic/ncs/toolchains/fa36dcc52a
  export PATH=$TC/bin:$TC/usr/bin:$TC/opt/bin:$TC/opt/zephyr-sdk/gnu/arm-zephyr-eabi/bin:$PATH
  export ZEPHYR_TOOLCHAIN_VARIANT=zephyr
  export ZEPHYR_SDK_INSTALL_DIR=$TC/opt/zephyr-sdk
- Build (workspace /opt/nordic/ncs/v3.4.3 is healthy; sdk-nrf sits on
  the v3.4.3 tag - a "failed manifest import" error from some other
  tool is NOT this workspace):
  cd /opt/nordic/ncs/v3.4.3 && west build -b promicro_nrf52840/nrf52840/uf2 \
    ~/git/ldiant-bridge/apps/ldi_bridge -d ~/git/ldiant-bridge/build/ldi_bridge \
    -- -DEXTRA_CONF_FILE="dual.conf"
  (append ";diag.conf" for the diagnostic build; the UF2 lands at
  build/ldi_bridge/ldi_bridge/zephyr/zephyr.uf2)
- Flash: double-tap reset, then copy the UF2 onto /Volumes/NICENANO;
  the drive disappearing means the board rebooted into the app.
- Console log: /dev/cu.usbmodem101 on this Mac; capture with
  `timeout N cat /dev/cu.usbmodem101 > file` IMMEDIATELY - log lines
  are lost when nobody reads the port.
- FIT files: the fenix is read over MTP, not USB mass storage. Tools
  installed on this Mac: libmtp (brew; mtp-files / mtp-getfile) and
  python fitparse. Activities live in GARMIN/Activity; pull with
  `mtp-getfile <file-id> out.fit`. FIT reminders: real speed is record
  field 73 (enhanced_speed), legacy field 6 is absent, enhanced_altitude
  raw/1000 mimics m/s (the false "freeze"), and device_info.
  battery_voltage records our page 82 voltage.
