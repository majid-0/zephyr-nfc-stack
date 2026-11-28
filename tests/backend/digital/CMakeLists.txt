# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_digital_backend_test)

# The backend's headers, the backend interface, and the emulated chip with the
# card models in its field.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend/digital
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/tests/support
)

# The backend conformance cases, shared with every backend (the Type 2 and
# Type 4 tag models come with them); src/test_conformance.c is this
# backend's fixture for them.
include(${NFC_STACK_ROOT}/tests/backend/conformance/lib/be_conf.cmake)

# A power-state scenario (CONFIG_PM_DEVICE) builds the files that read the
# power state, a slow-tick or short-period scenario the files that read a time
# (doc/testing.md, Variants). "Read" is the token list and the helpers of
# common.c that read them: test_expect_idle_power and test_chip_power_down for
# the power state; common.h, which every file but two includes, names
# CONFIG_SYS_CLOCK_TICKS_PER_SEC and the poll period, so nearly every file reads
# a time.
set(NFC_TEST_VARIANT none)
if(CONFIG_PM_DEVICE)
  set(NFC_TEST_VARIANT power)
elseif(CONFIG_SYS_CLOCK_TICKS_PER_SEC EQUAL 100 OR CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS EQUAL 1)
  set(NFC_TEST_VARIANT time)
endif()

# The helpers, the conformance fixture and the card models.
target_sources(app PRIVATE
  src/common.c
  src/test_conformance.c
  ${NFC_STACK_ROOT}/tests/support/mutate.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card_emul.c
  src/isodep_fixture.c
  ${NFC_STACK_ROOT}/tests/support/isodep_card.c
  ${NFC_STACK_ROOT}/tests/support/isodep_card_emul.c
  ${NFC_STACK_ROOT}/tests/support/t2t_card.c
  ${NFC_STACK_ROOT}/tests/support/t4t_isodep_app.c
)

# They read the power state and a time.
target_sources(app PRIVATE
  src/test_abort.c
  src/test_discovery.c
  src/test_errors.c
  src/test_faults.c
  src/test_first_find.c
  src/test_hidden.c
  src/test_poll_flow.c
  src/test_release.c
  src/test_stack.c
  src/test_timing_power.c
)

if(NOT NFC_TEST_VARIANT STREQUAL power)
  # They read a time and no power state.
  target_sources(app PRIVATE
    src/test_answer_times.c
    src/test_direct.c
    src/test_exchange.c
    src/test_masks.c
    src/test_pure.c
    src/test_t2t_errors.c
    src/test_two_chips.c
  )
endif()

if(NFC_TEST_VARIANT STREQUAL none)
  # They read neither.
  target_sources(app PRIVATE
    src/test_isodep_card.c
    src/test_mutate.c
  )
endif()

# The ISO-DEP suites call digital_isodep.h, which is built only with
# CONFIG_NFC_STACK_DIGITAL_ISODEP; without it one suite checks that ISO-DEP
# cards are found and left alone.
if(CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE)
  # The bench field trace, through the log capture. It reads a time (common.h),
  # no power state.
  target_sources(app PRIVATE
    ${NFC_STACK_ROOT}/tests/support/log_capture.c
  )
  if(NOT NFC_TEST_VARIANT STREQUAL power)
    target_sources(app PRIVATE src/test_field_trace.c)
  endif()
endif()

if(CONFIG_NFC_STACK_DIGITAL_ISODEP)
  target_sources(app PRIVATE
    src/test_isodep_activate.c
    src/test_isodep_release.c
    src/test_isodep_stack.c
  )
  if(NOT NFC_TEST_VARIANT STREQUAL power)
    target_sources(app PRIVATE
      src/test_isodep_counters.c
      src/test_isodep_exchange.c
      src/test_isodep_pure.c
      src/test_isodep_recovery.c
      src/test_isodep_session.c
      src/test_isodep_timing.c
    )
  endif()
else()
  target_sources(app PRIVATE src/test_isodep_off.c)
endif()
