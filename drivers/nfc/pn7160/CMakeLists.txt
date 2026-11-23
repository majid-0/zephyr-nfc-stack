# Copyright (c) 2026 zephyr-nfc-stack contributors
# SPDX-License-Identifier: Apache-2.0
# Sources: none

zephyr_library()
zephyr_library_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../../../subsys/nfc_stack/nci)
zephyr_library_sources(
  pn7160.c
  pn7160_vendor.c
)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_PN7160_TAGCMD pn7160_tagcmd.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_PN7160_I2C pn7160_bus_i2c.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_PN7160_SPI pn7160_bus_spi.c)
zephyr_library_sources_ifdef(CONFIG_NFC_STACK_PN7160_EMUL pn7160_emul.c)
if(CONFIG_NFC_STACK_PN7160_EMUL AND CONFIG_NFC_STACK_TEST_CARD_MODEL)
  zephyr_library_sources(pn7160_emul_card.c)
endif()
