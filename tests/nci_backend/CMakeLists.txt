# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_nci_backend_test)

# The backend's ops are reached through its instance only; the test side
# reaches the emulated controller, its RF side and the tag models.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend
  ${NFC_STACK_ROOT}/subsys/nfc_stack/nci
  ${NFC_STACK_ROOT}/drivers/nfc/pn7160
  ${NFC_STACK_ROOT}/tests/support
  src
)

if(NOT CONFIG_NFC_STACK_NCI_BACKEND)
  # The scenario without the backend: build and link only.
  target_sources(app PRIVATE src/build_only.c)
  return()
endif()

# The backend conformance cases, shared with every backend (the Type 2 and
# Type 4 tag models come with them); src/test_conformance.c is this
# backend's fixture for them.
include(${NFC_STACK_ROOT}/tests/backend/conformance/lib/be_conf.cmake)

target_sources(app PRIVATE
  src/fixture.c
  src/test_conformance.c
  src/test_nci.c
  src/test_listen.c
  src/test_session_power.c
  ${NFC_STACK_ROOT}/tests/support/mutate.c
  ${NFC_STACK_ROOT}/tests/support/nci_be_conf.c
  ${NFC_STACK_ROOT}/tests/support/nci_rf_tags.c
  ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
)

# A power-state scenario (CONFIG_PM_DEVICE) builds the files that read the power
# state (doc/testing.md, Variants): the three above name pm_device_runtime_*,
# CONFIG_PM_DEVICE_RUNTIME or the VEN pin. The four below name no power state.
if(NOT CONFIG_PM_DEVICE)
  target_sources(app PRIVATE
    src/test_faults.c
    src/test_mutate.c
    src/test_vendor.c
  )
  if(CONFIG_NFC_STACK_TEST_CARD_MODEL)
    # The backend against the card models of the public test support.
    target_sources(app PRIVATE src/test_card_model.c)
  endif()
endif()

if(CONFIG_NFC_STACK_NCI_TRACE)
  # The bench trace and the stored poll configuration, through the log capture.
  target_sources(app PRIVATE
    src/test_trace.c
    ${NFC_STACK_ROOT}/tests/support/log_capture.c
  )
endif()
