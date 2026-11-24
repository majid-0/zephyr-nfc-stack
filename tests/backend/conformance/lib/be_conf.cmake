# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

# The conformance suites of backend.h as a library: include this file from a
# test application that defines be_conf_target for its backend. The
# application's include path must reach subsys/nfc_stack/backend, as the
# backend's own headers need it.

set(BE_CONF_DIR ${CMAKE_CURRENT_LIST_DIR})
get_filename_component(BE_CONF_STACK_ROOT ${BE_CONF_DIR}/../../../.. ABSOLUTE)

target_include_directories(app PRIVATE
  ${BE_CONF_DIR}
  ${BE_CONF_STACK_ROOT}/subsys/nfc_stack/backend
  ${BE_CONF_STACK_ROOT}/tests/support
)

# The tag models the cases put behind the fixture's targets.
target_sources(app PRIVATE
  ${BE_CONF_DIR}/be_conf_activation.c
  ${BE_CONF_DIR}/be_conf_common.c
  ${BE_CONF_DIR}/be_conf_errors.c
  ${BE_CONF_DIR}/be_conf_ops.c
  ${BE_CONF_STACK_ROOT}/tests/support/t2t_tag.c
  ${BE_CONF_STACK_ROOT}/tests/support/t4t_tag.c
)
