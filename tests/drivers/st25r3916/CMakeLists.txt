# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_st25r3916_test)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/tests/support
)

# A power-state scenario (CONFIG_PM_DEVICE) builds the files that read the power
# state, a slow-tick scenario the files that read a time (doc/testing.md,
# Variants). "Read" is the token list and the helpers of test_common.h that
# assert a power mode (test_expect_turned_on, _power_down, _ready_mode, _ready)
# or a time (test_timeout_ms, test_tick_ms, test_sleep_past). The comments in
# test_common.h that name PM_DEVICE_ACTION_TURN_ON and k_uptime_get do not count.
set(NFC_TEST_VARIANT none)
if(CONFIG_PM_DEVICE)
  set(NFC_TEST_VARIANT power)
elseif(CONFIG_SYS_CLOCK_TICKS_PER_SEC EQUAL 100)
  set(NFC_TEST_VARIANT time)
endif()

target_sources(app PRIVATE
  # The helpers, and the files that read both.
  src/test_common.c
  src/test_config.c
  src/test_id.c
  src/test_listen.c
  src/test_power.c
  src/test_rf.c
  src/test_rf_share.c
  src/test_wake_up.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card_emul.c
)

if(NOT NFC_TEST_VARIANT STREQUAL time)
  # They read the power state, no time.
  target_sources(app PRIVATE
    src/test_eof_model.c
    src/test_poll_bfv.c
    src/test_rf_parity.c
  )
endif()

if(NOT NFC_TEST_VARIANT STREQUAL power)
  # They read a time, no power state.
  target_sources(app PRIVATE
    src/test_air.c
    src/test_bus.c
    src/test_emul.c
    src/test_irq.c
    src/test_rf_emul.c
  )
endif()

if(NFC_TEST_VARIANT STREQUAL none)
  # They read neither.
  target_sources(app PRIVATE
    src/test_fifo.c
    src/test_nfca_card.c
  )
endif()
