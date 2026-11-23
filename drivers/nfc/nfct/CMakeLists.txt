# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

if(CONFIG_NFC_PLATFORM)
  message(FATAL_ERROR "NFC_STACK_NFCT and Nordic's NFC platform library (NFC_PLATFORM) "
    "both drive the NFCT peripheral; enable one of them")
endif()

zephyr_library()
zephyr_library_sources(nfct.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NFCT_MODEL nfct_model.c)
if(NOT CONFIG_NFC_STACK_NFCT_MODEL)
  zephyr_library_sources(nfct_hw_soc.c)
endif()
