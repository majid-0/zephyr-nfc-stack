---
name: add-ce-kind
description: Use when adding a new card-emulation kind (the way the APDU kind was added) to zephyr-nfc-stack: its profile macro, handler, engine hook, radio capability, Kconfig symbol, suite and hardware case.
---
<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Adding a card-emulation kind

The guide is [doc/porting.md](../../porting.md), "Adding a card-emulation
kind". This page is the short form of its steps, in the order the APDU kind
(`NFCS_CE_APDU`) took them. The APDU kind is the model because it is the
latest kind and has every part: a profile macro, a handler type, a hook in the
listen engine, a need on the radio, its own symbol and its own suite. The Type
2 kind (`NFCS_CE_T2T`) is the model for a kind the stack answers from a memory
image, with no handler.

There is no single place where a kind plugs in. The steps below are every
place a contributor must touch today (a finding in
[doc/architecture/findings.md](../../architecture/findings.md)).

Write from the card's NFC Forum and ISO/IEC documents only, and cite the
document and section next to every constant. A kind adds no card-family name,
cipher or family API: the handler is the application's.

## Steps

1. **The kind and its profile.** In `include/nfc_stack/ce.h`: a value of
   `enum nfcs_ce_kind`, appended at the end so that no value changes; its
   fields in `struct nfcs_ce_profile` (inside `@cond INTERNAL_HIDDEN`: the
   fields are private to the stack); and the profile macro
   `NFCS_CE_<KIND>_<T>_DEFINE()` (`NFCS_CE_APDU_A_DEFINE()`). The macro
   defines `const struct nfcs_ce_profile _name`, not static, and its session
   state beside it (`NFCS_CE_APDU_DATA_DEFINE()`; without the kind's symbol
   the state is not defined and the profile still builds). It checks what it
   can at build time (`BUILD_ASSERT`), so that a wrong profile does not link.
2. **The handler.** A function type for what the application writes, in
   `ce.h` (`nfcs_ce_apdu_fn`), with its run context (called in the pump
   thread, inside `nfcs_process()`, must not call the stack), its time
   budget against `NFCS_RF_LIMIT_REPLY_US`, and the actions it may return
   (`enum nfcs_ce_action`: `NFCS_CE_SEND`, `NFCS_CE_SILENT`,
   `NFCS_CE_GO_IDLE`, `NFCS_CE_GO_SLEEP`). A kind the stack answers itself
   has no handler.
3. **Public documents.** The file comment of `ce.h` lists the kind with what
   the stack does and what the application does; `stack.h` (`nfcs_start()`)
   and `errors.h` state the codes the kind adds. Adding a symbol is a minor
   release: `CHANGELOG.md` under Unreleased, then
   `python3 scripts/check_api.py --update`.
4. **The profile check.** `check_profile()` in `subsys/nfc_stack/ce/ce_engine.c`:
   `-EINVAL` for a malformed profile (no handler, no identity, a SEL_RES
   that does not announce the card), `-ENOTSUP` when the kind's symbol is
   off or its session state is NULL. Every refusal comes before the radio is
   touched (`ce_apdu: test_malformed_profiles_are_refused_before_the_radio`).
   `has_identity()` says which identity the technology needs.
5. **The radio capability it needs.** `radio_can()` in `ce_engine.c` states
   what the radio must offer for the kind: the listen tier of the technology
   (`NFCS_TIER_RF` or `NFCS_TIER_FRAME`), a listen bit rate, and for NFC-A
   `NFCS_RF_FEAT_LISTEN_AUTO_SDD` and, by kind, a tier or a feature
   (`NFCS_RF_FEAT_LISTEN_CALLER_PARITY` for the raw kind). A kind that needs
   a new feature adds it to `enum nfcs_rf_feature` in `rf.h` and to the
   providers that have it (`doc/porting.md`, section 4, step 4), and the
   conformance suite of `tests/rf/conformance` gets its case.
6. **The engine hook.** In `ce_engine.c`: `start_listener()` if the
   technology has no listen start yet, `on_frame()` to route the kind's
   frames (the ISO-DEP kinds go to `isodep_frame()`, a handler kind to
   `handler_frame()`, the raw kind to `raw_frame()`, Type 2 to `t2t_frame()`),
   and `nfcs_listen_process()` for the kind's events (activation,
   deactivation). The kind's protocol code lives in its own file in `ce/`
   (`ce_isodep.c`, `ce_t2t.c`); the engine calls it through the file's header
   and nothing in the core knows the protocol. A start function and a stop
   function, if the kind has session state, are called from
   `nfcs_listen_start()` and `nfcs_listen_release()`.
7. **A controller.** A stack on an NCI controller emulates through
   `subsys/nfc_stack/core/listen_be.c`, which accepts the ISO-DEP kinds only
   (`NFCS_CE_T4T`, `NFCS_CE_APDU`) and refuses the others (`-ENOTSUP` for
   the defined kinds, `-EINVAL` for an unknown value). A
   kind that a controller can serve is added there; one it cannot is left
   out and documented in `ce.h` and in the driver header.
8. **The Kconfig symbol.** In the root `Kconfig`, inside `if NFC_STACK_CE`,
   `NFC_STACK_CE_<KIND>` with the dependencies stated, a help text that
   says what the option does and what `nfcs_start()` returns without it,
   and a size symbol when the kind has a buffer
   (`NFC_STACK_CE_APDU_MAX`). Help text carries no bench counts. The
   hidden `NFC_STACK_CE_ISODEP` is the model for code that two kinds share:
   it defaults to `y` when either has its symbol.
9. **The build.** In `subsys/nfc_stack/CMakeLists.txt`, the kind's source
   file under its symbol, in the `if(CONFIG_NFC_STACK_CE AND
   CONFIG_NFC_STACK_RF)` block; a layer-include line if it includes another
   directory of the module. `tests/footprint/profiles` gets the symbol where
   a profile should carry it.

## Tests

Write them first, from the documents. The smallest set that fails without the
change, in the suite of the area.

- **The suite.** `tests/ce/src/test_<kind>.c` (`test_apdu.c`), over the
  scripted fake radio and, for ISO-DEP, the modelled reader
  `tests/ce/src/t4t_poller.c`: the kind and technology read back, every
  malformed profile refused before the radio is touched, the activation
  data the card announces, what the handler gets and what it may answer,
  each action, a command or response longer than the buffer, an answer that
  comes after the reply time, and a new activation starting again from the
  beginning. The file goes into `tests/ce/CMakeLists.txt` under the kind's
  symbol, with a stub file for the build without it (`test_no_apdu.c`).
- **Scenarios.** `tests/ce/testcase.yaml`: one scenario without the symbol
  (`nfc_stack.ce.no_apdu`: such a profile is `-ENOTSUP`), one without every
  kind that shares code with it (`nfc_stack.ce.no_isodep`: the engine builds
  without that code), and one with a small buffer
  (`nfc_stack.ce.apdu_small`). The Kconfig gate wants a scenario without
  every option; `scripts/check_gates.sh` checks that it exists.
- **A radio that gains the capability.** The provider's own target under
  `tests/rf/<chip>` unskips the conformance cases of the capability.
- **Hardware.** A case in `tests/hw/three_radios/src/test_ce.c`: the profile
  defined at file scope, presented by one radio and read by another
  (`test_st25r_listens_type4_while_pn7160_polls` is the shape), with a
  scenario in `testcase.yaml` when it needs a setting. Then a line in
  `doc/status.md` once it has run, with the board and the date.

Then run `scripts/check_gates.sh`, `scripts/check_headers.sh`, `python3 scripts/check_api.py`, and
`scripts/verify.sh --scope tests/ce` (and the other `--scope` directories you
touched). Format with `clang-format -i --style=file:$ZEPHYR_BASE/.clang-format <files>`.

## Rules

- Write from the documents only; cite them next to every constant.
- Every new file starts with the copyright, SPDX and `Sources:` lines.
- The core holds no card-emulation protocol code: the engine calls the
  kind's file through its header (`ce/ce_engine.h` is what the core calls).
- No option, field or call without a user and a test in the same change.
