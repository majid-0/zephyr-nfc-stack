# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

cmake_minimum_required(VERSION 3.20.0)

get_filename_component(NFC_STACK_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES ${NFC_STACK_ROOT})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(nfc_stack_pn7160_test)

target_include_directories(app PRIVATE
  ${NFC_STACK_ROOT}/drivers/nfc/pn7160
  ${NFC_STACK_ROOT}/subsys/nfc_stack/nci
  ${NFC_STACK_ROOT}/tests/nci/src
  ${NFC_STACK_ROOT}/tests/support
  src
)

if(CONFIG_NFC_STACK_PN7160_I2C AND CONFIG_NFC_STACK_PN7160_SPI)
  # The chip suite, and the core suite again on the PN7160 on each bus. The
  # core suite is declared in src/core_suite.c, its cases come from tests/nci.
  set(NCI_TESTS ${NFC_STACK_ROOT}/tests/nci/src)
  if(CONFIG_NFC_STACK_POLL_LPCD)
    # Every node declares the detector on (lpcd.overlay), so the chip writes it at
    # each start: the suites above count writes. This build runs its own suite.
    target_sources(app PRIVATE
      src/fixture.c
      src/test_lpcd.c
      ${NCI_TESTS}/nci_test.c
      ${NFC_STACK_ROOT}/tests/support/log_capture.c
    )
  else()
    # A power-state scenario (CONFIG_PM_DEVICE) builds the files that read the
    # power state (doc/testing.md, Variants): the chip's power cases, the standby
    # cases, and test_chip.c, test_config.c and test_emul.c, which assert the VEN
    # pin and Hard Power Down (pn7160_emul_ven, traffic_in_hpd, ven_pulses,
    # chip_assert_clean). The cases below do not; they name time (nci_test.h),
    # which the 100 Hz tick scenario keeps. nci_test.c is the helper library the
    # fixture and the chip files call.
    target_sources(app PRIVATE
      src/fixture.c
      src/test_chip.c
      src/test_config.c
      src/test_emul.c
      src/test_power.c
      src/test_standby.c
      ${NCI_TESTS}/nci_test.c
      ${NFC_STACK_ROOT}/tests/support/log_capture.c
    )
    if(NOT CONFIG_PM_DEVICE)
      # The hook cases and the core suite on the PN7160 (tests/nci has its own
      # tick_100hz scenario).
      target_sources(app PRIVATE
        src/core_suite.c
        src/test_hook.c
        ${NCI_TESTS}/test_cmd.c
        ${NCI_TESTS}/test_data.c
        ${NCI_TESTS}/test_init.c
        ${NCI_TESTS}/test_msg.c
        ${NCI_TESTS}/test_state.c
      )
    endif()
    if(CONFIG_NFC_STACK_PN7160_TAGCMD)
      target_sources(app PRIVATE src/test_tagcmd.c)
    endif()
  endif()
else()
  # A chip on one bus only (i2c_only.overlay, spi_only.overlay): build and link.
  target_sources(app PRIVATE src/build_only.c)
endif()
