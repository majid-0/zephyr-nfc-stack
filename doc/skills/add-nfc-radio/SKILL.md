---
name: add-nfc-radio
description: Use when adding a new NFC chip to zephyr-nfc-stack, either as a register-level front end behind rf.h or as an NCI controller under the NCI core.
---
<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Adding an NFC chip

The full guide is [doc/porting.md](../../porting.md). Read it for the tables;
this page is the short form of its steps. A port starts from a skeleton chip
that is built and run green with every other suite, and changes it step by
step.

## Choose the path

- **Front end** (a chip that only moves frames): the host runs the protocol.
  You write a chip layer and a radio provider behind `rf.h`. Start from
  `skelfe`.
- **NCI controller** (a chip that runs the protocol itself): you write a thin
  chip part under the NCI core. Start from `skelnci`.

Pick the chip name first: lower case letters and digits, no underscore.
`git grep -i <name>` must find nothing, or `scripts/check_gates.sh` will confuse it with
another chip, a header or a word of the NCI core.

## Front-end path

1. Pick the name as above. Copy `drivers/nfc/skelfe/`,
   `include/nfc_stack/drivers/skelfe.h`, `subsys/nfc_stack/rf/rf_skelfe.c`,
   `dts/bindings/nfc/vnd,skelfe.yaml` and `tests/rf/skelfe/` to the same
   places with `<chip>` for `skelfe`.
2. Rename `skelfe` and `SKELFE` in the copies. The compatible `vnd,skelfe`
   becomes `<vendor>,<chip>` and `vnd_skelfe` becomes `<vendor>_<chip>`.
   Rewrite the `SKELETON:` comments and the prompts by hand.
3. Binding: rename the file to `dts/bindings/nfc/<vendor>,<chip>.yaml` and
   set its `compatible` (skill: devicetree).
4. Kconfig: the copied `drivers/nfc/<chip>/Kconfig` defines `NFC_STACK_<CHIP>`
   and `NFC_STACK_<CHIP>_EMUL`. Add a hidden `NFC_STACK_RF_<CHIP>` to
   `subsys/nfc_stack/rf/Kconfig` after `NFC_STACK_RF_SKELFE`. Add the
   `rsource` line in `drivers/nfc/Kconfig`, the `add_subdirectory_ifdef`
   line in `drivers/nfc/CMakeLists.txt` and the `rf/rf_<chip>.c` source line
   in `subsys/nfc_stack/CMakeLists.txt`.
5. Register: add `DT_FOREACH_STATUS_OKAY(<vendor>_<chip>, NFCS_RF_DT_EXTERN)`
   to `include/nfc_stack/rf.h`, under `CONFIG_NFC_STACK_RF_<CHIP>`. The
   provider defines `NFCS_RF_DT_NAME(node)` for each node.
6. Add `NFC_STACK_<CHIP>` and `NFC_STACK_<CHIP>_EMUL` to `kconfig_exempt` in
   `scripts/check_gates.sh`, with the reason, or give each a scenario that
   builds with it off. Add the chip's rows to `README.md` and
   `PROVENANCE.md`.
7. Format the copied files with `clang-format -i --style=file:$ZEPHYR_BASE/.clang-format <files>`.
8. Run the copied suite before you change anything else. It must give the
   skeleton's counts (`rf_conf`: 66 cases run, 64 skip; four scenarios):
   `scripts/verify.sh --scope tests/rf/<chip>`. Then run `scripts/check_gates.sh` and
   `scripts/check_headers.sh`.
9. Replace `skelfe_reg.h` with the chip's own register map. Rewrite every
   `PORT` comment in the chip layer and in the emulator from the data sheet,
   with the suite green after each change. The bus, the IRQ pin and the
   pinctrl come from the node (skill: hardware-io).
10. Capability table in `rf_<chip>.c`: fill `struct nfcs_rf_caps` (tiers,
    features, limits; what stays 0 means "cannot") and `struct nfcs_rf_api`
    (`abort` is required). A NULL operation must match a zero capability and
    a non-NULL one a non-zero capability (iff rule, `rf_provider.h`).
    `nfcs_rf_provider_check()` must return 0; the conformance suite runs it.
11. Update `tests/rf/<chip>/src/target.c` (`rf_conf_target`, peer hooks) so
    every skip is something the chip cannot do. Keep the three scenarios:
    without PM, with PM, with runtime PM (skill: power-performance). Run
    `scripts/verify.sh --scope tests/rf/<chip>` again.
12. Bench: write the board overlay and the first run (skill: board-bringup,
    skill: devicetree). Keep the log. Finish with the checklist, section 9
    of the guide, and `scripts/check_gates.sh`.

## NCI path

1. Pick the name as above. Copy `drivers/nfc/skelnci/`,
   `dts/bindings/nfc/vnd,skelnci.yaml` and `tests/drivers/skelnci/` to the
   same places with `<chip>` for `skelnci`.
2. Rename `skelnci` and `SKELNCI` in the copies. The compatible
   `vnd,skelnci` becomes `<vendor>,<chip>` and `vnd_skelnci` becomes
   `<vendor>_<chip>`. Rewrite the `SKELETON:` comments by hand.
3. Binding: rename the file to `dts/bindings/nfc/<vendor>,<chip>.yaml` and
   set its `compatible` (skill: devicetree).
4. Kconfig: the copied Kconfig defines `NFC_STACK_<CHIP>` (it selects
   `NFC_STACK_NCI`) and `NFC_STACK_<CHIP>_EMUL`. Add the `rsource` line in
   `drivers/nfc/Kconfig` and the `add_subdirectory_ifdef` line in
   `drivers/nfc/CMakeLists.txt`.
5. Register: add `DT_FOREACH_STATUS_OKAY(<vendor>_<chip>, NCI_DT_DEFINE)` to
   `subsys/nfc_stack/backend/nci_dt.c`, after the `vnd_skelnci` line.
6. Add `NFC_STACK_<CHIP>` and `NFC_STACK_<CHIP>_EMUL` to `kconfig_exempt` in
   `scripts/check_gates.sh`, with the reason, or give each a scenario that
   builds with it off. Add the chip's rows to `README.md` and
   `PROVENANCE.md`.
7. Format the copied files with `clang-format -i --style=file:$ZEPHYR_BASE/.clang-format <files>`.
8. Run the copied suites before you change anything else (`nci_core`: 66
   cases; `be_conf`, `be_conf_errors` and `be_conf_activation`: 33 cases, 2
   skip; three scenarios):
   `scripts/verify.sh --scope tests/drivers/<chip>`. Then run `scripts/check_gates.sh` and
   `scripts/check_headers.sh`.
9. Replace `skelnci.h` with the chip's own facts. Chip description: fill
   `struct nfcs_nci_chip_desc` (`boot_time_us`, `rsp_timeout_ms`,
   `credit_timeout_ms`, `write_retries` and the rest), and cite the chip's
   document for each value or mark it as chosen.
10. Chip interface: fill `struct nfcs_nci_chip_api` in `<chip>.c`. `ready`,
    `pending`, `write`, `read` and `hard_reset` are required; `vendor_init`,
    `ntf_hook`, `session_state` and `session_end` are optional. The bus, the
    IRQ and enable pins and the pinctrl come from the node (skill:
    hardware-io). Device PM suspend calls `nfcs_nci_power_lost()` and is
    refused with `-EBUSY` while the usage count is above 0 or, without runtime
    PM, while a session is open; TURN_ON is handled (skill: power-performance).
    The chip layer never takes the runtime PM reference: the backend does,
    through `subsys/nfc_stack/core/power.h`.
11. Rewrite the emulated personality `<chip>_emul.c` from the user manual and
    fill `src/fixture.c` of `tests/drivers/<chip>`. Keep the suites green in
    all three scenarios: `scripts/verify.sh --scope tests/drivers/<chip>`.
12. Bench: write the board overlay and the first run (skill: board-bringup,
    skill: devicetree). Keep the log. Finish with the checklist, section 9
    of the guide, and `scripts/check_gates.sh`.

## Rules

- Write from the chip's documents and the NFC Forum and ISO/IEC
  specifications only. Cite the document next to each constant.
- A port adds no card-family name, cipher or family API.
- Every new source, build and devicetree file starts with the copyright,
  SPDX and `Sources:` lines.
