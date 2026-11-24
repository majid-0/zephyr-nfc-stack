# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_nfcbf_test)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend/digital
  ${NFC_STACK_ROOT}/subsys/nfc_stack/rf
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/common.c
  src/test_abort.c
  src/test_mutate.c
  ${NFC_STACK_ROOT}/tests/support/bf_field.c
  ${NFC_STACK_ROOT}/tests/support/mutate.c
  ${NFC_STACK_ROOT}/tests/support/nfcb_card.c
  ${NFC_STACK_ROOT}/tests/support/nfcf_card.c
)
if(CONFIG_NFC_STACK_POLL_B)
  target_sources(app PRIVATE src/test_nfcb_pure.c src/test_nfcb_poll.c)
endif()
if(CONFIG_NFC_STACK_POLL_F)
  target_sources(app PRIVATE src/test_nfcf.c)
endif()
