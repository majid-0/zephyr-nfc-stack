# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

# Build only: the application of tests/footprint, once per option switched off and once per
# profile, so that every combination the Kconfig offers compiles and links.
cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_profiles_build)

target_sources(app PRIVATE ../../footprint/src/main.c)
