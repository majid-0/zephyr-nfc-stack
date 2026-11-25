# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_rf_conformance)

# Which radio the fake poses as: full, listen_only, frame_only,
# no_claim or poll_basic.
set(RF_CONF_POSE full CACHE STRING "Pose of the fake radio")
string(TOUPPER ${RF_CONF_POSE} RF_CONF_POSE_UPPER)
target_compile_definitions(app PRIVATE RF_CONF_POSE_${RF_CONF_POSE_UPPER}=1)

include(${CMAKE_CURRENT_SOURCE_DIR}/lib/rf_conf.cmake)

# The fake radio provider, a test double shared with the other suites.
target_include_directories(app PRIVATE ${NFC_STACK_ROOT}/tests/support)

target_sources(app PRIVATE
  src/fake_target.c
  src/test_provider_check.c
  ${NFC_STACK_ROOT}/tests/support/rf_fake.c
)
