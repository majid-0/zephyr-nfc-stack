# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

# SKELETON: the suites an NCI chip part passes (doc/porting.md, "NCI path",
# step 7), on the emulated skelnci: the core suite of tests/nci/src on two
# chips, and the backend conformance cases of tests/backend/conformance on a third,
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
  ${NFC_STACK_ROOT}/tests/support
  src
)

# The backend conformance cases, shared with every backend (the Type 2 and
# Type 4 tag models come with them); src/fixture.c is this chip's fixture.
include(${NFC_STACK_ROOT}/tests/backend/conformance/lib/be_conf.cmake)

set(NCI_TESTS ${NFC_STACK_ROOT}/tests/nci/src)
target_sources(app PRIVATE
  src/fixture.c
  # What the chip part shows of the session hooks and of the -EBUSY rule.
  src/test_session.c
  # The helper library of the core suite, which the fixture calls.
  ${NCI_TESTS}/nci_test.c
  # What the conformance fixture puts in the field of the emulated controller.
  ${NFC_STACK_ROOT}/tests/support/log_capture.c
  ${NFC_STACK_ROOT}/tests/support/nci_be_conf.c
  ${NFC_STACK_ROOT}/tests/support/nci_rf_tags.c
  ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
)

# The core suite's cases. They name time but no power state (tests/nci has its
# own tick_100hz scenario): a device PM scenario does not run them again.
if(NOT CONFIG_PM_DEVICE)
  target_sources(app PRIVATE
    ${NCI_TESTS}/test_cmd.c
    ${NCI_TESTS}/test_data.c
    ${NCI_TESTS}/test_init.c
    ${NCI_TESTS}/test_msg.c
    ${NCI_TESTS}/test_state.c
  )
endif()
