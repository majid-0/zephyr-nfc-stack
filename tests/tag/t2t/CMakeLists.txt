# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_tag_t2t_test)

# The layer's internal header and the tag model.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/tag
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/common.c
  src/test_args.c
  src/test_detect.c
  src/test_model.c
  src/test_mutate.c
  src/test_pure.c
  src/test_range.c
  src/test_read.c
  src/test_sector.c
  src/test_write.c
  ${NFC_STACK_ROOT}/tests/support/mutate.c
  ${NFC_STACK_ROOT}/tests/support/t2t_tag.c
)
