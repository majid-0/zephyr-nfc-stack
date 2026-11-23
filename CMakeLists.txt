# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

zephyr_include_directories(include)

add_subdirectory(drivers/nfc)
add_subdirectory_ifdef(CONFIG_NFC_STACK subsys/nfc_stack)
