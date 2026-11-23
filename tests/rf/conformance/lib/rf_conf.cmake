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

target_sources(app PRIVATE
  ${RF_CONF_DIR}/rf_conf_abort.c
  ${RF_CONF_DIR}/rf_conf_attach.c
  ${RF_CONF_DIR}/rf_conf_caps.c
  ${RF_CONF_DIR}/rf_conf_claim.c
  ${RF_CONF_DIR}/rf_conf_common.c
  ${RF_CONF_DIR}/rf_conf_frame.c
  ${RF_CONF_DIR}/rf_conf_listen.c
  ${RF_CONF_DIR}/rf_conf_lpcd.c
  ${RF_CONF_DIR}/rf_conf_session.c
)
