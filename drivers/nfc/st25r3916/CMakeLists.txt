# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

zephyr_library()
zephyr_library_sources(
  st25r3916.c
  st25r3916_bus.c
  st25r3916_irq.c
  st25r3916_poll.c
  st25r3916_power.c
  st25r3916_rf.c
)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_ST25R3916_LISTEN st25r3916_listen.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_ST25R3916_WAKE_UP st25r3916_wake_up.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_ST25R3916_EMUL st25r3916_emul.c st25r3916_emul_bfv.c)
if(CONFIG_NFC_STACK_ST25R3916_EMUL AND CONFIG_NFC_STACK_TEST_CARD_MODEL)
  zephyr_library_sources(st25r3916_emul_card.c)
endif()
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_ST25R3916_EMUL st25r3916_emul_listen.c)
