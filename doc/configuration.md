<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Configuration: what a user decides

A user decides seven things. Everything below them follows by default (`default y if`,
`depends on`, `select`, `imply`): a normal build sets no other symbol by hand, and the
internal symbols of a component have no prompt. In `menuconfig` the symbols sit in menus that
carry the same names as the rows below.

| Decision | Where | Symbols | Default | What follows |
|---|---|---|---|---|
| The radio | the devicetree: enable the node of the chip | `NFC_STACK_ST25R3916` (`st,st25r3916`, `st,st25r3916b`), `NFC_STACK_PN7160` (`nxp,pn7160`), `NFC_STACK_NFCT` (`nordic,nrf-nfct`, `nordic,nrf-nfct-v2`) | on with its enabled node | the radio interface (`NFC_STACK_RF`) or the NCI core (`NFC_STACK_NCI`), the bus, the digital or NCI backend, and the chip's provider |
| Read and write | menu "Reader and writer" | `NFC_STACK_POLL`, `NFC_STACK_RW` | on | the digital backend over a register-level radio, the reader/writer calls, `NFC_STACK_TARGETS_MAX` |
| Tag layers and NDEF | menu "Reader and writer" | `NFC_STACK_TAG_T2T`, `NFC_STACK_TAG_T4T`, `NFC_STACK_TAG_T5T`, `NFC_STACK_NDEF` | on | each layer's write half (`_WRITE`), Type 2 dynamic memory, Type 5 extended commands, the NDEF builders and the Text and URI records |
| Card emulation | menu "Card emulation" | `NFC_STACK_CE` | on | the kinds `NFC_STACK_CE_T2T`, `NFC_STACK_CE_T4T`, `NFC_STACK_CE_APDU`, and the listen side of the radio's chip layer |
| Poll technologies | menu "Poll technologies and the digital backend" | `NFC_STACK_POLL_A` (on), `NFC_STACK_POLL_B`, `NFC_STACK_POLL_F`, `NFC_STACK_POLL_V` (off) | NFC-A | ISO-DEP (`NFC_STACK_DIGITAL_ISODEP`, `_CHAINING`) with the digital backend |
| Power | menu "Power" | `NFC_STACK_PM`, `NFC_STACK_POLL_LPCD` | `NFC_STACK_PM` on with `PM_DEVICE_RUNTIME`; `NFC_STACK_POLL_LPCD` off | the radio's suspend and resume, and its low-power card detection between polls |
| Diagnostics | menu "Diagnostics" | `NFC_STACK_LOG_DEFAULT_LEVEL`, `NFC_STACK_SHELL` | the application's `LOG_DEFAULT_LEVEL`; shell off | the level of every log module |

A log module is named `nfcs_<layer>_<component>` (for example `nfcs_l2_nci`,
`nfcs_l0_st25r3916`). Each has a level symbol, `NFC_STACK_<COMPONENT>_LOG_LEVEL`, with the
choice symbols of Zephyr's logging (`_LOG_LEVEL_DBG` and the like); its default is
`NFC_STACK_LOG_DEFAULT_LEVEL`.

The footprint of the usual combinations is in [footprint.md](footprint.md), and the state of
each on the bench is in [status.md](status.md).
