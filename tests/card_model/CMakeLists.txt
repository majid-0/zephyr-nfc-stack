# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_card_model_test)

# The card model through its public header only: frames on air, a
# controller's entry points, the Type 4 tag, and placement on the antennas of
# an emulated ST25R3916 and an emulated PN7160.
target_sources(app PRIVATE
  src/air.c
  src/test_nfca.c
  src/test_t2t.c
  src/test_isodep.c
  src/test_frame.c
  src/test_controller.c
  src/test_t4t.c
  src/test_bv.c
  src/test_f.c
  src/test_place.c
  src/test_several.c
)
