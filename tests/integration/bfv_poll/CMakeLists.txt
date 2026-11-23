# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_integration_bfv_poll)

# The application uses the public API; the test side reaches the emulated
# chip's card interface and the card and tag models.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/subsys/nfc_stack/rf
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/test_bfv_poll.c
  ${NFC_STACK_ROOT}/tests/support/nfcv_tag.c
  ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
  ${NFC_STACK_ROOT}/tests/support/nfcb_card.c
  ${NFC_STACK_ROOT}/tests/support/nfcf_card.c
)
