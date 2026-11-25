# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_rf_nfct_conformance)

include(${NFC_STACK_ROOT}/tests/rf/conformance/lib/rf_conf.cmake)

target_include_directories(app PRIVATE ${NFC_STACK_ROOT}/drivers/nfc/nfct
  ${NFC_STACK_ROOT}/tests/support)
target_sources(app PRIVATE src/nfct_target.c src/test_rf_nfct.c)
