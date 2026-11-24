# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_tag_t5t_test)

# The layer's internal header and the tag model.
target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/subsys/nfc_stack/tag
  ${NFC_STACK_ROOT}/tests/support
)

# The model's self-tests run in every scenario, also without the layer.
target_sources(app PRIVATE
  src/test_model.c
  ${NFC_STACK_ROOT}/tests/support/t5t_tag.c
)

# The layer's suites need the layer.
if(CONFIG_NFC_STACK_TAG_T5T)
  target_sources(app PRIVATE
    src/common.c
    src/test_pure.c
    src/test_detect.c
    src/test_mutate.c
    src/test_read.c
    src/test_write.c
    ${NFC_STACK_ROOT}/tests/support/mutate.c
  )
endif()
