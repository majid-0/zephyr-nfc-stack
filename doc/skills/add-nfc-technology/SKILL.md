---
name: add-nfc-technology
description: Use when adding a new poll technology (the way NFC-V was added) to zephyr-nfc-stack: its activity file on the digital backend, its Kconfig symbol, the discovery loop, candidates, the tag layer and the tests.
---
<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Adding a poll technology

The guide is [doc/porting.md](../../porting.md), "Adding a technology". This
page is the short form of its steps, in the order NFC-V took them. NFC-V is
the model because it is the smallest technology that needs every step: its
own frames, its own collision resolution, its own tag layer (Type 5) and its
own radio frame kinds. Read its files beside this page; each step names them.

There is no single place where a technology plugs in. The steps below are
every place a contributor must touch today (a finding in
[doc/architecture/findings.md](../../architecture/findings.md)).

Write from the technology's NFC Forum and ISO/IEC documents only, and cite the
document and section next to every constant, as `activity_nfcv.h` does
(Digital Protocol 2.3 section 9.6 and Appendix B; Activity 2.3 sections 9.2
and 9.3.7; Type 5 Tag 1.0; ISO/IEC 15693-3). A value no document gives is
marked as chosen. A technology adds no card-family name, cipher or family API.

## Steps

1. **The name.** Add the technology to `enum nfcs_tech` in
   `include/nfc_stack/types.h` before `NFCS_TECH_COUNT`. This is a public API
   change: add the entry to `CHANGELOG.md` under Unreleased, then
   `python3 scripts/check_api.py --update`. If the technology has a tag
   protocol of its own, add its `enum nfcs_protocol` value (NFC-V:
   `NFCS_PROTO_T5T`) in the same file.
2. **The activity file.** `subsys/nfc_stack/backend/digital/activity_<tech>.h`
   and `.c`, as `activity_nfcv.h` is laid out:
   - the frame builders and checkers, as pure functions of bytes
     (`nfcs_dig_nfcv_inventory_req()`, `nfcs_dig_nfcv_inventory_res()`,
     `nfcs_dig_nfcv_write_alike()`);
   - the radio mode call (`nfcs_act_nfcv_mode()`), technology detection
     (`nfcs_act_nfcv_detect()`) and collision resolution
     (`nfcs_act_nfcv_resolve()`) over `nfcs_rf_transceive()`, with every
     bound named and cited or marked chosen (`NFCS_ACT_NFCV_ROUNDS_MAX`);
   - the exchange function of the tag layer, of type `nfcs_exchange_fn`
     (`nfcs_dig_nfcv_exchange()`), with the technology's error recovery
     and a finite timeout check.
   The file includes `<nfc_stack/rf.h>` and `<nfc_stack/xfer.h>` and no chip
   header.
3. **The Kconfig symbol.** In the root `Kconfig`, a symbol `NFC_STACK_POLL_<T>`
   with `depends on NFC_STACK_DIGITAL`, a help text that says what it does
   and cites its document, and its log module block
   (`module = NFC_STACK_POLL_V`, `module-str = nfcs_l2_poll_v`, the log
   template). Help text carries no bench counts.
4. **The build.** In `subsys/nfc_stack/CMakeLists.txt`: one
   `zephyr_library_sources_ifdef(CONFIG_NFC_STACK_POLL_<T> ...)` line for
   the activity file, and the file in the `nfcs_layer_include()` list of the
   digital backend so that it sees `backend` and `rf` and nothing else.
5. **The discovery loop.** In `digital_backend.c`: the technology's bit in
   `BACKEND_TECHS`, a `BACKEND_<T>_MAX_XFER` for the largest command, a
   `poll_<t>()` that resolves devices and reports one of them
   (`fill_other()`) or `NFCS_BE_EVT_DISCOVERED` for several or for manual
   selection, a branch in `poll_one_tech()` for its bit rate and guard time,
   and its place in the `order[]` of `poll_once()`. A device found is kept
   in an array of `struct nfcs_digital_data` (`vdevs`), declared in
   `digital_backend.h` with the activity header included there.
6. **Candidates and selection.** Where the backend copies out candidates
   (`struct nfcs_candidate`: technology, identifier, `protocols` mask) and
   accepts `nfcs_select()`, add the technology's branch; it activates
   nothing on air when the protocol needs no activation frame (Type 5
   commands carry the UID). The same branch fills the event for the next
   device when several answered. `stack.h` documents the identifier's byte
   order for the technology (`struct nfcs_target`, `id`): state it there.
7. **The exchange.** In the backend's exchange function, a dispatch on the
   active technology to the activity file's exchange, returning `-ENOTSUP`
   when the symbol is off (`nfcv_exchange()`).
8. **The radio.** The radio provider states what it can do for the
   technology: `tiers`, `max_frame` and `bitrates` in its
   `struct nfcs_rf_caps` (`rf_st25r3916.c`), a bit rate in `enum
   nfcs_bitrate` of `rf.h` when none fits (`NFCS_BITRATE_V_26`), and frame
   options in `rf.h` when the technology has frames the others do not
   (`NFCS_RF_SPECIAL_FRAME`, `NFCS_RF_ISOLATED_EOF`, checked by `rf.c`).
   The chip layer's own header gets the matching setup call
   (`st25r3916_poll_setup()`, `include/nfc_stack/drivers/st25r3916.h`).
   On an NCI controller, `nci_backend.c` maps the technology's RF Protocol
   into the discovery map, reads its Poll Mode parameters and reports the
   protocol (`parse_tech_v()`, `PROTO_T5T`).
9. **The tag layer.** If the technology has an NDEF tag type, add
   `subsys/nfc_stack/tag/t<n>t.c` and `.h` under its own symbols
   (`NFC_STACK_TAG_T5T`, `_WRITE`, `_EXTENDED`), built from the same
   `CMakeLists.txt`, and hook it into `core/rw.c`: a `t<n>t_fits()` check of
   the target (identifier length, `max_xfer`), then the dispatch on
   `stack->target.protocol` in `nfcs_rw_read_ndef()` and
   `nfcs_rw_write_ndef()`; `nfcs_rw_ndef_len()` and
   `nfcs_rw_read_ndef_range()` dispatch only Type 2 and Type 4 today, so a
   Type 5 target gets `-ENOTSUP` from them (`rw.h` says so). The layer
   reaches the tag through `tag_xfer` only. Document its limits in `rw.h` and the codes it adds in
   `errors.h`; every call keeps the order of checks `errors.h` gives.
10. **Public documents.** `rw.h`, `stack.h` and `errors.h` say what the
    technology adds (run context and return codes of every call that
    behaves differently). `doc/api-symbols.txt` follows `check_api.py`.
11. **Footprint.** Add the symbol to the profiles of `tests/footprint/profiles`
    that should have it (`reader_ndef.conf`, `all.conf`).

## Tests

Write them first, from the documents, in the suites of the area. The smallest
set that fails without the change; no whole suite again for a variant.

- **Modelled tag.** `tests/support/<tech>_tag.c` and `.h` (NFC-V:
  `nfcv_tag.c`), a card that answers as the document says, and for the tag
  layer `tests/support/t<n>t_tag.c`. Add the files to the table of
  `doc/testing.md`.
- **The backend suite.** `tests/backend/<tech>/` (NFC-V: `tests/backend/nfcv`):
  frame builders and checkers against the document's bytes, detection,
  collision resolution (one device, two in one round, a slot collision, the
  limits, an abort), the exchange with its resends and its refusal of
  `K_FOREVER` and `K_NO_WAIT`, and the tag layer end to end. Its
  `testcase.yaml` has a second scenario that builds with the symbol off
  (`CONFIG_NFC_STACK_POLL_V=n`, `build_only`): the Kconfig gate wants a
  scenario without every option, and `scripts/check_gates.sh` checks that it
  exists.
- **Mutation.** One robustness case per parser of received bytes, against
  mutated input with a fixed seed, in the parser's suite
  (`tests/backend/nfcv/src/test_mutate.c`, with `tests/support/mutate.c`):
  a check function gives 0 or the one code of the error table for a damaged
  frame (`nfcv_mutate`: `test_inventory_res_gives_0_or_eproto`). A change to
  the NCI mapping has its case in `tests/nci_backend/src/test_mutate.c`.
- **Conformance.** The radio contract runs once per radio in
  `tests/rf/conformance`; a radio that gains the technology gets the cases
  that depend on it unskipped in its `tests/rf/<chip>` target, and its
  provider test has a case for its tier
  (`tests/backend/nfcv/src/main.c`, `test_radio_polls_nfc_v`). The cases
  every NCI backend must pass are `tests/nci_backend/src/test_conformance.c`.
- **Core and integration.** `tests/core` for the NDEF calls on the new tag
  (`test_rw_ndef_t5t.c`), `tests/tag/t<n>t` for the layer, and the whole path
  on emulated chips and modelled cards in `tests/integration/bfv_poll`; the
  card model for application tests (`include/nfc_stack/test/card_model.h`,
  `tests/integration/card_model`).
- **Hardware.** A scenario of `tests/hw/three_radios` with the tag placed by
  a person (`nfc_stack.hw.three_radios.nfcv`), and a line in `doc/status.md`
  once it has run, with the board and the date.

Then run `scripts/check_gates.sh` (layers, heap, citations, the `=n` scenario),
`scripts/check_headers.sh`, `python3 scripts/check_api.py` and the suites you added or
changed with `scripts/verify.sh --scope tests/backend/<tech>` and the other
`--scope` directories above. Format with `clang-format -i --style=file:$ZEPHYR_BASE/.clang-format <files>`.

## Rules

- Write from the technology's documents only. Cite the document and section
  next to each constant; a value tuned on the bench is marked as tuned.
- Every new file starts with the copyright, SPDX and `Sources:` lines.
- No card-family name, cipher or family API anywhere in the stack.
- No option, field or call without a user and a test in the same change.
