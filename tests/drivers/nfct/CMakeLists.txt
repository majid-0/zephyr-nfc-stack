# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_nfct_test)

if(CONFIG_NFC_STACK_NFCT)
  target_include_directories(app PRIVATE ${NFC_STACK_ROOT}/drivers/nfc/nfct)
  target_sources(app PRIVATE src/common.c)
  # A power-state scenario (CONFIG_PM_DEVICE) builds the files that read the
  # power state (doc/testing.md, Variants): test_power.c, and test_open.c, which
  # asserts that a closed NFCT is disabled with its clock off, as test_power.c
  # does; the others name time (common.h: T_WAIT) and no power state.
  if(NOT CONFIG_PM_DEVICE)
    target_sources(app PRIVATE src/test_activation.c)
  endif()
  # With an activation delay only the cases of test_activation.c apply.
  if(CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US EQUAL 0)
    target_sources(app PRIVATE src/test_open.c src/test_power.c)
    if(NOT CONFIG_PM_DEVICE)
      target_sources(app PRIVATE
        src/test_listen.c
        src/test_frames.c
        src/test_timing.c
        src/test_raw.c
      )
    endif()
  endif()
else()
  target_sources(app PRIVATE src/test_off.c)
endif()
