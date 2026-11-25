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

# The bring-up shell defines a stack on every node a polling backend serves, which the footprint
# application does too: the scenario with the shell takes an application that defines none.
if(CONFIG_NFC_STACK_SHELL)
  target_sources(app PRIVATE src/shell_app.c)
else()
  target_sources(app PRIVATE ../../footprint/src/main.c)
endif()
