# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

zephyr_library()
# The NCI core's chip interface (nci.h) and, for the emulator, the generic emulated controller.
zephyr_library_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../../../subsys/nfc_stack/nci)
zephyr_library_sources(skelnci.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_SKELNCI_EMUL skelnci_emul.c)
