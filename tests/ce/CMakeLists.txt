# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_ce_test)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend
  ${NFC_STACK_ROOT}/subsys/nfc_stack/ce
  ${NFC_STACK_ROOT}/subsys/nfc_stack/core
  ${NFC_STACK_ROOT}/subsys/nfc_stack/rf
  ${NFC_STACK_ROOT}/subsys/nfc_stack/tag
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/common.c
  src/test_dt.c
  ${NFC_STACK_ROOT}/tests/support/rf_fake.c
  ${NFC_STACK_ROOT}/tests/support/fake_backend.c
  ${NFC_STACK_ROOT}/tests/support/xfer_script.c
)

if(CONFIG_NFC_STACK_CE)
  target_sources(app PRIVATE
    src/test_t2t_rules.c
    src/test_t2t_reader.c
    src/test_listen.c
    src/test_frame.c
    src/test_raw.c
    src/test_stop.c
    src/test_both.c
    src/test_frame_bfv.c
    src/test_refusals.c
    src/test_latency.c
    src/test_mutate.c
    ${NFC_STACK_ROOT}/tests/support/mutate.c
  )
  if(CONFIG_NFC_STACK_CE_T4T OR CONFIG_NFC_STACK_CE_APDU)
    target_sources(app PRIVATE src/t4t_poller.c)
  endif()
  if(CONFIG_NFC_STACK_CE_APDU)
    target_sources(app PRIVATE src/test_apdu.c)
  else()
    target_sources(app PRIVATE src/test_no_apdu.c)
  endif()
  if(CONFIG_NFC_STACK_CE_T4T)
    target_sources(app PRIVATE
      src/test_t4t_isodep.c
      src/test_t4t_app.c
      src/test_t4t_reader.c
      src/test_t4t_stop.c
    )
  else()
    target_sources(app PRIVATE src/test_no_t4t.c)
  endif()
else()
  target_sources(app PRIVATE src/test_no_ce.c)
endif()
