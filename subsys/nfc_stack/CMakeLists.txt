# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

# One include path per layer (doc: plans/ARCHITECTURE-target.md, section 2). A source file sees
# its own directory (the compiler's rule for a quoted include), the interface of the layer
# below, and the public headers. There is no flat path shared by every layer: each group of
# files below gets the directories it needs, and no others.
#
# nfcs_layer_include(<files...> DIRS <directories...>): adds the directories, relative to this
# directory, to the include path of those files only.
function(nfcs_layer_include)
  cmake_parse_arguments(L "" "" "DIRS" ${ARGN})
  set(abs_dirs "")
  foreach(dir ${L_DIRS})
    list(APPEND abs_dirs ${CMAKE_CURRENT_SOURCE_DIR}/${dir})
  endforeach()
  set_property(SOURCE ${L_UNPARSED_ARGUMENTS} APPEND PROPERTY INCLUDE_DIRECTORIES ${abs_dirs})
endfunction()

zephyr_library()
zephyr_library_sources(
  core/stack.c
  core/state.c
  core/xfer_check.c
)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_PM core/power.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RW core/rw.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TAG_T2T tag/t2t.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TAG_T4T tag/t4t.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TAG_T5T tag/t5t.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NDEF ndef/ndef.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NDEF_WKT ndef/wkt.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RF rf/rf.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RF_ST25R3916 rf/rf_st25r3916.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_NFCT rf/rf_nfct.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_RF_SKELFE rf/rf_skelfe.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_CE core/listen_be.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_CE_T4T ce/ce_t4t.c)
if(CONFIG_NFC_STACK_CE AND CONFIG_NFC_STACK_RF)
  zephyr_library_sources(ce/ce_engine.c)
  zephyr_library_sources_ifdef(CONFIG_NFC_STACK_CE_T2T ce/ce_t2t.c)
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
  zephyr_library_sources(backend/nci_dt.c)
  nfcs_layer_include(backend/nci_dt.c DIRS nci backend)
endif()

zephyr_library_sources_ifdef(CONFIG_NFC_STACK_TEST_CARD_MODEL test/card_model.c test/card_model_t4t.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_SHELL shell/nfc_shell.c)

# L3 core: the backend interface below it, and the card-emulation engine's one interface (ce/ce_engine.h).
nfcs_layer_include(
  core/stack.c core/state.c core/xfer_check.c core/rw.c core/listen_be.c
  DIRS backend ce
)
# The reader/writer path calls the tag layers; no interface header stands between them yet.
nfcs_layer_include(core/rw.c DIRS tag)
# L4 card emulation: the core's interface above the engine (stack_priv.h, which names backend.h).
nfcs_layer_include(ce/ce_engine.c DIRS core backend)
# L2 host-side backend: the backend interface and the radio providers' interface below it.
nfcs_layer_include(
  backend/digital_dt.c
  backend/digital/activity_nfca.c backend/digital/activity_nfcb.c
  backend/digital/activity_nfcf.c backend/digital/activity_nfcv.c
  backend/digital/digital_backend.c backend/digital/digital_nfca.c
  backend/digital/digital_nfcb.c backend/digital/digital_nfcf.c
  backend/digital/digital_t2t.c backend/digital/digital_isodep.c
  backend/digital/digital_trace.c
  DIRS backend rf
)

# The radio providers take and give back the runtime PM reference of their radio through the power
# helper of the core.
nfcs_layer_include(rf/rf_st25r3916.c rf/rf_nfct.c rf/rf_skelfe.c DIRS core)

add_subdirectory_ifdef(CONFIG_NFC_STACK_NCI nci)
