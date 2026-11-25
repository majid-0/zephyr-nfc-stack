# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_integration_t2t_ndef_test)

# The application uses the public API only. The test side reaches the
# emulated chip's back door, the two models and the Type 2 tag suite's
# reference of the write procedure (tests/tag/t2t/src/common.c, oracle_write()),
# which needs the tag layer's header.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/subsys/nfc_stack/tag
  ${NFC_STACK_ROOT}/tests/support
  ${NFC_STACK_ROOT}/tests/tag/t2t/src
)

# Every file builds in every scenario (doc/testing.md, Variants): all of them
# call it_expect_idle_power() or it_stop_idle() (itest.c), which assert the
# runtime PM usage count and the chip's power mode, and it_find() and
# it_check_air() (itest.c), which wait up to IT_FIND_TIMEOUT and assert the
# 500 us gap between frames: they read the power state and a time.
target_sources(app PRIVATE
  src/itest.c
  src/test_range.c
  src/test_read.c
  src/test_write.c
  src/test_two_tags.c
  src/test_failures.c
  src/test_stop.c
  src/test_sectors.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card_emul.c
  ${NFC_STACK_ROOT}/tests/support/t2t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t2t_card.c
  ${NFC_STACK_ROOT}/tests/tag/t2t/src/common.c
)
