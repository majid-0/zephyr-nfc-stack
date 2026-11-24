# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

zephyr_library()
zephyr_library_include_directories(../backend)
zephyr_library_sources(nci.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NCI_TRACE nci_trace.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NCI_BACKEND nci_backend.c)
# The backend takes and gives back the radio's runtime PM reference through the core's one helper.
if(CONFIG_NFC_STACK_NCI_BACKEND)
  nfcs_layer_include(nci_backend.c DIRS ../core)
endif()
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NCI_EMUL nci_emul.c nci_emul_rf.c)
if(CONFIG_NFC_STACK_NCI_EMUL AND CONFIG_NFC_STACK_TEST_CARD_MODEL)
  zephyr_library_sources(nci_emul_card.c)
endif()
