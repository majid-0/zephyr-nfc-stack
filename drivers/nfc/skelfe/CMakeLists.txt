# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

zephyr_library()
zephyr_library_sources(skelfe.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_SKELFE_EMUL skelfe_emul.c)
