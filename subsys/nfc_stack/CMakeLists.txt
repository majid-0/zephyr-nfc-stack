# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none


zephyr_library()
zephyr_library_include_directories(backend core tag ce rf)
zephyr_library_sources(
  core/stack.c
  core/state.c
  core/xfer_check.c
)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RW core/rw.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TAG_T2T tag/t2t.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TAG_T4T tag/t4t.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TAG_T5T tag/t5t.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NDEF ndef/ndef.c ndef/wkt.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RF rf/rf.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RF_ST25R3916 rf/rf_st25r3916.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NFCT rf/rf_nfct.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RF_SKELFE rf/rf_skelfe.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_CE core/listen_be.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_CE_T4T ce/ce_t4t.c)
if(CONFIG_NFC_STACK_CE AND CONFIG_NFC_STACK_RF)
  zephyr_library_sources(core/listen.c ce/ce_t2t.c)
  zephyr_library_sources_ifdef(CONFIG_NFC_STACK_CE_ISODEP ce/ce_isodep.c)
endif()
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_DIGITAL
  backend/digital_dt.c
  backend/digital/activity_nfca.c
  backend/digital/digital_backend.c
  backend/digital/digital_nfca.c
  backend/digital/digital_t2t.c
)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_DIGITAL_ISODEP backend/digital/digital_isodep.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE backend/digital/digital_trace.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_POLL_V backend/digital/activity_nfcv.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_POLL_B
  backend/digital/activity_nfcb.c
  backend/digital/digital_nfcb.c
)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_POLL_F
  backend/digital/activity_nfcf.c
  backend/digital/digital_nfcf.c
)

if(CONFIG_NFC_STACK_NCI_BACKEND)
  zephyr_library_include_directories(nci)
  zephyr_library_sources(backend/nci_dt.c)
endif()

zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TEST_CARD_MODEL test/card_model.c test/card_model_t4t.c)

add_subdirectory_ifdef(CONFIG_NFC_STACK_NCI nci)
