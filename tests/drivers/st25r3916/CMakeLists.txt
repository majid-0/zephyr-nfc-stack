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

target_sources(app PRIVATE
  src/test_air.c
  src/test_bus.c
  src/test_common.c
  src/test_config.c
  src/test_emul.c
  src/test_eof_model.c
  src/test_fifo.c
  src/test_id.c
  src/test_irq.c
  src/test_listen.c
  src/test_nfca_card.c
  src/test_poll_bfv.c
  src/test_power.c
  src/test_rf.c
  src/test_rf_emul.c
  src/test_rf_parity.c
  src/test_rf_share.c
  src/test_wake_up.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card_emul.c
)
