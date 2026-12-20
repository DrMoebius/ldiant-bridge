# SPDX-License-Identifier: GPL-3.0-or-later
#
# ldi_bridge Phase 2: two ANT+ masters (Bicycle Power 0x0B and Bike
# Speed/Cadence 0x79) broadcasting dummy data, fed through the Phase 1
# pipeline (ldi_state -> csc_converter). No BLE yet; see dual.conf for the
# Phase 3 overlay.
#
# Build from the NCS workspace (RadiANT v1.3.0 cloned at modules/lib/radiant):
#   cd /opt/nordic/ncs/v3.4.3
#   west build -b promicro_nrf52840/nrf52840/uf2 /Users/michael/git/ldiant-bridge/apps/ldi_bridge \
#     -d /Users/michael/git/ldiant-bridge/build/ldi_bridge
# Output: zephyr.uf2 in the build dir (CONFIG_BUILD_OUTPUT_UF2 - the build runs
# uf2conv itself, no manual conversion). With this workspace's default sysbuild
# it lands at <build-dir>/ldi_bridge/zephyr/zephyr.uf2 (--no-sysbuild gives
# <build-dir>/zephyr/zephyr.uf2). Double-tap reset on the board, then drag the
# .uf2 onto the NICENANO drive.

cmake_minimum_required(VERSION 3.20.0)

# RadiANT module. In this workspace the manifest is sdk-nrf's, so west does
# not list RadiANT; append the clone explicitly. In a workspace created from
# this repo's own west.yml (west init -m) west lists it and the append is
# harmless: both entries are named "radiant" and Zephyr keys modules by name.
# Override the location with -DRADIANT_MODULE_DIR=<path>.
if(NOT DEFINED RADIANT_MODULE_DIR)
  set(_zb "$ENV{ZEPHYR_BASE}")
  if(NOT _zb AND DEFINED ZEPHYR_BASE)
    set(_zb "${ZEPHYR_BASE}")
  endif()
  if(_zb)
    get_filename_component(_ncs_root "${_zb}" DIRECTORY)
    set(RADIANT_MODULE_DIR "${_ncs_root}/modules/lib/radiant")
  endif()
endif()
if(NOT EXISTS "${RADIANT_MODULE_DIR}/zephyr/module.yml")
  message(FATAL_ERROR
    "RadiANT module not found at '${RADIANT_MODULE_DIR}'.\n"
    "  Pass -DRADIANT_MODULE_DIR=<path to the RadiANT v1.3.0 clone> "
    "(expected at <ncs>/modules/lib/radiant).")
endif()
list(APPEND ZEPHYR_EXTRA_MODULES "${RADIANT_MODULE_DIR}")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(ldi_bridge)

# Phase 1 protocol core, compiled straight into the app.
target_include_directories(app PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_sources(app PRIVATE
  src/main.c
  ../../src/ldi_live_data.c
  ../../src/ldi_state.c
  ../../src/csc_converter.c
)

# Phase 3 BLE link layer (GAP peripheral + GATT client, ldi_link.c).
# Only built with Bluetooth enabled (dual.conf); plain bench builds have
# no BT host stack to link against.
if(CONFIG_BT)
  target_sources(app PRIVATE src/ldi_link.c)
endif()
