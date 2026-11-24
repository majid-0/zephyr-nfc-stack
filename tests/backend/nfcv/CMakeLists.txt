# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_backend_nfcv)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend/digital
  ${NFC_STACK_ROOT}/subsys/nfc_stack/tag
  ${NFC_STACK_ROOT}/subsys/nfc_stack/rf
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE src/main.c)
if(CONFIG_NFC_STACK_POLL_V)
  target_sources(app PRIVATE
    src/test_mutate.c
    src/test_nfcv.c
    ${NFC_STACK_ROOT}/tests/support/mutate.c
    ${NFC_STACK_ROOT}/tests/support/nfcv_tag.c
    ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
  )
endif()
if(CONFIG_NFC_STACK_POLL_B AND CONFIG_NFC_STACK_POLL_F)
  target_sources(app PRIVATE
    src/test_bf_emul.c
    ${NFC_STACK_ROOT}/tests/support/nfcb_card.c
    ${NFC_STACK_ROOT}/tests/support/nfcf_card.c
  )
endif()
