# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_nci_test)

# The core's internal header and the generic emulated controller; no chip part.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/nci
  ${NFC_STACK_ROOT}/tests/support
  src
)

target_sources(app PRIVATE
  src/nci_suite.c
  src/nci_test.c
  src/stub_chip.c
  src/test_cmd.c
  src/test_data.c
  src/test_emul.c
  src/test_init.c
  src/test_msg.c
  src/test_mutate.c
  src/test_state.c
  src/test_vendor.c
  ${NFC_STACK_ROOT}/tests/support/log_capture.c
  ${NFC_STACK_ROOT}/tests/support/mutate.c
)
