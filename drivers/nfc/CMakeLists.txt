# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

add_subdirectory_ifdef(CONFIG_NFC_STACK_ST25R3916 st25r3916)
add_subdirectory_ifdef(CONFIG_NFC_STACK_NFCT nfct)
add_subdirectory_ifdef(CONFIG_NFC_STACK_PN7160 pn7160)
add_subdirectory_ifdef(CONFIG_NFC_STACK_SKELFE skelfe)
add_subdirectory_ifdef(CONFIG_NFC_STACK_SKELNCI skelnci)
