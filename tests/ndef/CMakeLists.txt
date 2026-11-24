# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_ndef_test)

# The raw record writer that makes the parser's inputs.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/common.c
  src/test_append.c
  src/test_check.c
  src/test_copy.c
  src/test_mutate.c
  src/test_names.c
  src/test_raw.c
  src/test_walk.c
  ${NFC_STACK_ROOT}/tests/support/mutate.c
  ${NFC_STACK_ROOT}/tests/support/ndef_raw.c
)
