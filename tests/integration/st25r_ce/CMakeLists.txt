# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_integration_st25r_ce_test)

# The application uses the public API only; the test side plays the reader
# through the emulated chip's back door.
target_include_directories(app PRIVATE ${NFC_STACK_ROOT}/drivers/nfc/st25r3916)

target_sources(app PRIVATE src/test_ce.c)
