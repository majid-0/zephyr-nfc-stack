# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_pn7160_build)

# The NCI core's header is internal: this application reaches it as a
# hardware check application would, through its own include path.
target_include_directories(app PRIVATE ${NFC_STACK_ROOT}/subsys/nfc_stack/nci)
target_sources(app PRIVATE src/main.c)
