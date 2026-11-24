# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_integration_three_radios_test)

# The application uses the public API only. The test side reaches the two
# emulated chips' back doors, the NFCT model and the tag models.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/drivers/nfc/pn7160
  ${NFC_STACK_ROOT}/drivers/nfc/nfct
  ${NFC_STACK_ROOT}/subsys/nfc_stack/nci
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/test_three.c
  src/test_power.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card_emul.c
  ${NFC_STACK_ROOT}/tests/support/t2t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t2t_card.c
  ${NFC_STACK_ROOT}/tests/support/nci_rf_tags.c
  ${NFC_STACK_ROOT}/tests/support/t4t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
)
