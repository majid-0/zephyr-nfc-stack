# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_integration_t4t_ndef_test)

# The application uses the public API only. The test side reaches the
# emulated chip's back door and the three models: the NFC-A card, the ISO-DEP
# layer above it, and the Type 4 tag behind that, joined by t4t_isodep_app.c.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/itest.c
  src/test_chaining.c
  src/test_failures.c
  src/test_range.c
  src/test_read.c
  src/test_stop.c
  src/test_write.c
  src/test_wtx_budget.c
  src/test_ce.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card_emul.c
  ${NFC_STACK_ROOT}/tests/support/isodep_card.c
  ${NFC_STACK_ROOT}/tests/support/isodep_card_emul.c
  ${NFC_STACK_ROOT}/tests/support/t4t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t4t_isodep_app.c
)

# Every file builds in every scenario but one (doc/testing.md, Variants): they
# call it_expect_idle_power() or it_stop_idle() (itest.c), which assert the
# runtime PM usage count and the chip's power mode, and it_find() and
# it_check_air() (itest.c), which wait up to IT_FIND_TIMEOUT and assert the gap
# between frames. test_activation.c calls only it_find(): it reads a time and no
# power state, so a power-state scenario does not build it.
if(NOT CONFIG_PM_DEVICE)
  target_sources(app PRIVATE src/test_activation.c)
endif()
