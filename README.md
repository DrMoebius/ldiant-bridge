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

Pre-alpha, Phase 1 (host-testable protocol core):

- `src/ldi_live_data.[ch]` - proto3 wire-format decoder for the Bosch LDI
  `com.bosch.ebike.LiveData` message (no nanopb dependency).
- `src/ldi_state.[ch]` - partial-update merge state for the connected bike.
- `src/csc_converter.[ch]` - instantiates rpm / km/h into the cumulative
  wheel/crank revolution counters and event timestamps the ANT+ profiles need.
- `tests/` - host unit tests, no SDK required.

Phase 2 (Zephyr app: BLE central + ANT+ masters via the RadiANT module)
follows. Target board: any nRF52840; built against nRF Connect SDK v3.4.3.

## Run the tests

    cd tests && make test

## Build (Phase 2, once the app lands)

    west init -m https://github.com/DrMoebius/ldiant-bridge
    west update
    west build -b nrf52840dk/nrf52840 ldiant-bridge/apps/ldi_bridge -- -DEXTRA_CONFIG_FILE=ldiant-bridge/apps/ldi_bridge/dual.conf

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
