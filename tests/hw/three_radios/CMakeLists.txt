# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_hw_three_radios)

# The application uses the public API only. One exception, in test_recover.c: it takes VEN
# of the PN7160's devicetree node and pulses it, to reset the chip in a session.
target_sources(app PRIVATE
  src/test_poll.c
  src/test_ce.c
  src/test_paths.c
  src/test_select.c
  src/test_recover.c
  src/test_st25r_card.c
  src/test_nfct_raw.c
  src/test_pn7160_pair.c
)
