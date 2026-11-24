# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_rf_st25r3916)

# The conformance suite against the ST25R3916 provider, the provider's own
# cases, the emulated chip with NFC-A card models in its field, and the
# digital backend's interface for the cases where both want the chip.
include(${NFC_STACK_ROOT}/tests/rf/conformance/lib/rf_conf.cmake)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/st25r3916
  ${NFC_STACK_ROOT}/subsys/nfc_stack/backend
  ${NFC_STACK_ROOT}/tests/support
)

target_sources(app PRIVATE
  src/target.c
  src/test_provider.c
  src/test_card_model.c
  ${NFC_STACK_ROOT}/tests/support/mutate.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card.c
  ${NFC_STACK_ROOT}/tests/support/nfca_card_emul.c
)
