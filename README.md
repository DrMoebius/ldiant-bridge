# ldiant-bridge

A single-board bridge from **Bosch Smart System eBikes to ANT+**:
connects to the bike's **Live Data Interface (LDI)** over Bluetooth Low Energy
and re-emits rider power, speed and cadence as standard **ANT+ Bicycle Power**
and **Bike Speed/Cadence** sensors - for Garmin watches (fenix 6S and friends)
and any ANT+ head unit that will never speak LDI or FTMS.

Built on the [RadiANT](https://github.com/winedarksea/RadiANT) clean-room ANT+
stack (Apache-2.0, Zephyr module) for an nRF52840, so no Nordic ANT SoftDevice
and no Garmin license are needed.

## Status

Pre-alpha, Phase 4 (ride testing and tuning). Phases 1-3 are done:

- Phase 1 (host-testable protocol core): `src/ldi_live_data.[ch]` - proto3
  wire-format decoder for the Bosch LDI `com.bosch.ebike.LiveData` message
  (no nanopb dependency); `src/ldi_state.[ch]` - partial-update merge state
  for the connected bike; `src/csc_converter.[ch]` - instantiates rpm / km/h
  into the cumulative wheel/crank revolution counters and event timestamps
  the ANT+ profiles need; `tests/` - host unit tests, no SDK required.
- Phase 2 (Zephyr app in `apps/ldi_bridge/`): Bicycle Power master (0x0B)
  and Bike Speed/Cadence master (0x79) via the RadiANT module, bench dummy
  feed (200 W / 90 rpm / 25 km/h), battery page 82 on the power channel.
- Phase 3 (BLE LDI link, `dual.conf` overlay): spec-compliant roles (bridge
  is GAP peripheral + GATT client), Just Works LESC bonding persisted via
  settings/FCB, MTU 247 / DLE 251, reconnect with backoff. Ride-tested on
  real commutes.
- Phase 4 (in progress): wheel circumference as Kconfig, prompt 0 W on
  idle, bridge battery ADC on page 82, dummy feed latched off after first
  live contact - all verified; speed channel proven accurate against the
  Bosch ground truth. Open: a cadence underread vs Bosch. See
  docs/PORT_PLAN.md "Phase 4" for the scoreboard, gotchas and open threads.

Target board: nice!nano/Pro-Micro nRF52840 clone; built against nRF Connect
SDK v3.4.3.

## Run the tests

    cd tests && make test

## Build

The dev board is a nice!nano/Pro-Micro nRF52840 clone (Adafruit-style UF2
bootloader + SoftDevice S140 7.3.0), so the target is
`promicro_nrf52840/nrf52840/uf2`. The app carries
`boards/promicro_nrf52840_nrf52840_uf2.overlay`, which links the app at
0x27000 (the end of S140 7.3.0) because this bootloader jumps to the first
page after the installed SoftDevice, not a fixed offset - see
docs/PORT_PLAN.md "FLASH LAYOUT".

In a workspace created from this repo's manifest (RadiANT comes in as a west
project via `west.yml`):

    west init -m https://github.com/DrMoebius/ldiant-bridge
    west update
    west build -b promicro_nrf52840/nrf52840/uf2 ldiant-bridge/apps/ldi_bridge

Or against an existing NCS v3.4.3 workspace with RadiANT v1.3.0 cloned at
`modules/lib/radiant` (the app appends the module itself; override with
`-DRADIANT_MODULE_DIR=<path>` if it lives elsewhere):

    cd /opt/nordic/ncs/v3.4.3
    west build -b promicro_nrf52840/nrf52840/uf2 ~/git/ldiant-bridge/apps/ldi_bridge \
      -d ~/git/ldiant-bridge/build/ldi_bridge

The build outputs `zephyr.uf2` in the build dir itself
(`CONFIG_BUILD_OUTPUT_UF2` - no uf2conv step needed). With this workspace's
default sysbuild it lands one domain level deeper, at
`<build-dir>/ldi_bridge/zephyr/zephyr.uf2` (`--no-sysbuild` gives the flat
`<build-dir>/zephyr/zephyr.uf2`). Double-tap reset on the board, then drag
the .uf2 onto the NICENANO drive.

Phase 2 builds with `prj.conf` only (no BLE). Phase 3 adds:
`-- -DEXTRA_CONF_FILE=dual.conf`.

## Credits

- **BEStie** (GPL-3.0) by Michał Lower (keton),
  <https://github.com/bestie-org/BEStie> - LDI GATT client reference, protocol
  findings, and the revolution converter, which is ported into this project.
- **RadiANT** (Apache-2.0) by winedarksea,
  <https://github.com/winedarksea/RadiANT> - the ANT+ link layer, BLE plumbing
  and dual-radio samples, used as a Zephyr module.
- Bosch's official `LiveDataInterface` protobuf (Apache-2.0) is vendored under
  `proto/`.

## License

GPL-3.0-or-later. Files ported from BEStie are derivative works of GPL-3.0
code; the proto file keeps its original Apache-2.0 SPDX header.
