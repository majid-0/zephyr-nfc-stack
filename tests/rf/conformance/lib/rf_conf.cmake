# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

# The conformance suite of <nfc_stack/rf.h> as a library: include this file
# from a test application that defines rf_conf_target for its radio.

set(RF_CONF_DIR ${CMAKE_CURRENT_LIST_DIR})
get_filename_component(RF_CONF_STACK_ROOT ${RF_CONF_DIR}/../../../.. ABSOLUTE)

target_include_directories(app PRIVATE
  ${RF_CONF_DIR}
  ${RF_CONF_STACK_ROOT}/subsys/nfc_stack/rf
)

# A power-state scenario (CONFIG_PM_DEVICE) compiles only the files that read
# the power state, a slow-tick scenario only the files that read a time
# (doc/testing.md, Variants); the other files run in the provider's base
# scenario. No file of the library names a power state: they test the contract
# of rf.h, and the power state of a provider is that provider's own suite. So a
# power-state scenario does not build the library at all (its suite rf_conf
# would run empty, and Twister fails a run that names a suite outside the
# scanned src: "Testsuite mismatch"). The tick rate is a scenario argument
# (RF_CONF_TIMED_ONLY), not read from the Kconfig value: qemu_cortex_m3 runs at
# 100 Hz by default. Attach and claim read a time through rf_conf_later() and
# rf_conf_join() (k_msleep, k_uptime_get); frame reads none.
if(NOT CONFIG_PM_DEVICE)
  target_sources(app PRIVATE
    ${RF_CONF_DIR}/rf_conf_common.c
    ${RF_CONF_DIR}/rf_conf_abort.c
    ${RF_CONF_DIR}/rf_conf_attach.c
    ${RF_CONF_DIR}/rf_conf_caps.c
    ${RF_CONF_DIR}/rf_conf_claim.c
    ${RF_CONF_DIR}/rf_conf_listen.c
    ${RF_CONF_DIR}/rf_conf_lpcd.c
    ${RF_CONF_DIR}/rf_conf_session.c
  )
  if(NOT RF_CONF_TIMED_ONLY)
    target_sources(app PRIVATE ${RF_CONF_DIR}/rf_conf_frame.c)
  endif()
endif()
