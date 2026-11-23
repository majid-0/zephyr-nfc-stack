# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

# SKELETON: the suites an NCI chip part passes (doc/porting.md, "NCI path",
# step 7), on the emulated skelnci: the core suite of tests/nci/src on two
# chips, and the backend conformance cases of tests/nci_backend on a third,
# through the backend nci_dt.c defines for it. A port copies this directory
# to tests/drivers/<chip>/ and rewrites src/fixture.c for its emulator.

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_skelnci_test)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/skelnci
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend
  ${NFC_STACK_ROOT}/subsys/nfc_stack/nci
  ${NFC_STACK_ROOT}/tests/nci/src
  ${NFC_STACK_ROOT}/tests/nci_backend/src
  ${NFC_STACK_ROOT}/tests/support
  src
)

set(NCI_TESTS ${NFC_STACK_ROOT}/tests/nci/src)
target_sources(app PRIVATE
  src/fixture.c
  # The core suite's cases.
  ${NCI_TESTS}/nci_test.c
  ${NCI_TESTS}/test_cmd.c
  ${NCI_TESTS}/test_data.c
  ${NCI_TESTS}/test_init.c
  ${NCI_TESTS}/test_msg.c
  ${NCI_TESTS}/test_state.c
  # The backend conformance cases and the tag models they put in the field.
  ${NFC_STACK_ROOT}/tests/nci_backend/src/test_conformance.c
  ${NFC_STACK_ROOT}/tests/support/log_capture.c
  ${NFC_STACK_ROOT}/tests/support/nci_rf_tags.c
  ${NFC_STACK_ROOT}/tests/support/t2t_tag.c
  ${NFC_STACK_ROOT}/tests/support/t4t_tag.c
)
