# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_direct_nci_test)

# The application side uses the public API; the test side reaches the
# emulated PN7160, its RF side and the tag models.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/nci
  ${NFC_STACK_ROOT}/drivers/nfc/pn7160
  ${NFC_STACK_ROOT}/subsys/nfc_stack/rf
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/fixture.c
  src/test_tap.c
  src/test_reactivate.c
  src/test_t3t_poll.c
  ${NFC_STACK_ROOT}/tests/support/nci_rf_tags.c
  ${NFC_STACK_ROOT}/tests/support/t2t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t4t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
  ${NFC_STACK_ROOT}/tests/support/nfcf_card.c
)
