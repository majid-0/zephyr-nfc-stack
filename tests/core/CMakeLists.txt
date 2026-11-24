# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_core_test)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/core
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/test_common.c
  src/test_errors.c
  src/test_event_tap.c
  src/test_reactivate.c
  src/test_rw.c
  src/test_rw_ndef.c
  src/test_rw_ndef_t4t.c
  src/test_rw_ndef_t5t.c
  src/test_rw_range.c
  src/test_rw_vendor.c
  src/test_select.c
  src/test_stack.c
  src/test_state.c
  src/test_stop.c
  src/test_xfer_check.c
  src/test_xfer_script.c
  ${NFC_STACK_ROOT}/tests/support/fake_backend.c
  ${NFC_STACK_ROOT}/tests/support/xfer_script.c
  ${NFC_STACK_ROOT}/tests/support/t2t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t4t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
)
