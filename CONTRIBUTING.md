<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Contributing

Thank you for helping. This file is the one place that says how code in this
repository must be written and how to send a change. Read it before you open
a pull request.

## Sending a change

1. **Open an issue first for anything large** (a new feature, a new chip, a
   change to the public API), so the design can be agreed before the work.
   Small fixes can go straight to a pull request.
2. **Fork the repository and branch from `main`.** One change per pull
   request; keep unrelated clean-ups out of it.
3. **Write the test first** in the suite for the area you change
   (`doc/testing.md` says which), then the change.
4. **Run the checks** (see "Commands" below). While you work, run the suites
   of the directories you touched:
   `scripts/verify.sh --scope <dir> [--scope <dir>...]`. Before you open the
   pull request, run `scripts/check_headers.sh`, `scripts/check_gates.sh` and,
   when you touched the public API, `python3 scripts/check_api.py`.
5. **Sign off every commit** (`git commit -s`); every commit from release
   1.1.1 on carries it. The `Signed-off-by:` line
   certifies the [Developer Certificate of Origin](https://developercertificate.org/):
   you wrote the change, or have the right to submit it under the Apache
   License 2.0 of this repository.
6. **Write a commit message** with a short subject in the imperative
   (`ndef: reject a record with a zero type length`), and a body that says
   what changed and why. Squash fixup commits before review.
7. **Open the pull request** against `main`. It must say what it changes,
   which tests cover it, and what was not run (for example, on which boards
   it has not been tried). Maintainers review it; a change is merged when the
   checks pass and a maintainer approves it.

A change that touches how the code is derived (a new constant, a new chip
behaviour) also follows the rules below: public documents only, and every
constant cites its document and section.

`zephyr-nfc-stack` is a layered NFC stack for Zephyr: reader/writer and card
emulation over a chip backend, for the ST25R3916(B), the PN7160 and the nRF54
NFCT. It is one
Zephyr module, `nfc_stack`. Read `README.md` for what exists today and
`PROVENANCE.md` for how the code is written.

## Rules that are not negotiable

1. **Write from public documents only.** Allowed inputs: chip datasheets, user
   manuals and application notes; the ISO/IEC, JIS and NFC Forum documents the
   maintainers hold; the IETF RFC that defines a format those documents name
   without defining it (UTF-8: RFC 3629); Zephyr's own source and
   documentation for API usage; this repository.
2. **Code and tests are written from the specifications and data sheets,
   never from another implementation.** Other implementations are NXP's NCI
   example library, ST's RFAL and its ports, the Flipper Zero firmware, any
   other driver or stack for these chips, and the maintainers' two earlier private
   implementations, which follow such code. Nobody who writes code or tests
   here opens any of them, or reproduces them from memory. Only a separate
   reader, who writes no code or tests here, ever looks at them, and
   passes on what they do in a named case in plain words: no code, names,
   structure or values. That description raises a question; the documents or
   the bench settle it. Anything it suggests, a value included, is a
   candidate for a check application on the bench, never a source; it enters
   the stack only after a run confirms it, marked as tuned. Nothing is ported
   from older repositories.
3. **Every constant that comes from a chip or a standard cites its document
   and section** in a comment next to it, for example
   `/* DS12484 Rev 8, Table 17 */`. If no document gives the value, do not
   invent it: stop and say so. A value tuned on the bench is marked as tuned.
   Kconfig help text carries no bench counts, which go stale: it says what the
   option does, cites its document, and for a measurement names
   `doc/status.md`, where the counts are.
4. **Every file starts with three lines**: a copyright line, an SPDX licence
   identifier, and a `Sources:` line naming the documents it was written from
   (`Sources: none` for files with no chip or protocol content).
   `scripts/check_headers.sh` checks this.
5. **Tests come first** and are written from the documents, not from the
   implementation.
6. **Do not copy sentences from datasheets or standards** into code or
   comments. Names, addresses, bit positions and values are facts; prose is
   not ours to copy.
7. **Nothing but code, tests and user documentation goes into this
   repository.** No datasheets, no standards, no vendor material, no plans,
   no drafts of upstream posts.

## Layout and names

```
include/nfc_stack/            public API (stack.h, rw.h, xfer.h, ndef.h, ndef_wkt.h, ce.h, rf.h, errors.h, types.h)
include/nfc_stack/drivers/    chip-specific public headers
include/nfc_stack/test/       test support for applications (the card model)
subsys/nfc_stack/core/        discovery pump, stop protocol, reader/writer path
subsys/nfc_stack/backend/     backend interface and the backends (digital/ is the host-side digital protocol over rf.h)
subsys/nfc_stack/nci/         the chip-independent NCI 2.0 core and an emulated NCI controller
subsys/nfc_stack/rf/          the dispatch layer behind rf.h and the radio providers
subsys/nfc_stack/ce/          card emulation: the listen engine (ce_engine.h is what the core calls) and the Type 2 and Type 4 tags
subsys/nfc_stack/tag/         tag layers: Type 2, Type 4, Type 5
subsys/nfc_stack/ndef/        the NDEF record codec and the Text and URI payloads
subsys/nfc_stack/test/        the card model (CONFIG_NFC_STACK_TEST_CARD_MODEL)
drivers/nfc/<chip>/           chip layers (st25r3916, pn7160, nfct, and the skeletons skelfe and skelnci); one chip never includes another's headers
dts/bindings/nfc/             devicetree bindings
tests/support/                fakes and scripts shared by tests
tests/<area>/                 ztest suites, run on qemu_cortex_m3 and mps2/an385
tests/hw/                     for a real board: the hardware suite three_radios and check applications that print a log
samples/                      applications on the public API
scripts/                      the checks: verify.sh, check_headers.sh, check_gates.sh, check_api.py, footprint.py, misra_changed.py
doc/                          status.md, architecture/, configuration.md, porting.md, testing.md, footprint.md, misra-deviations.md, release.md, api-symbols.txt, west-snippet.yml
doc/skills/                   public skills, one directory per skill with a SKILL.md
zephyr/                       module.yml
.github/workflows/            the CI workflow, started by hand
```

| Thing | Name |
|---|---|
| Kconfig | `NFC_STACK_…`; a chip driver is `NFC_STACK_<CHIP>` |
| Public C API | `nfcs_…` |
| Chip layers | `st25r3916_…`, `pn7160_…` |
| Headers | `<nfc_stack/…>` |
| Devicetree compatibles | `st,st25r3916`, `st,st25r3916b`, `nxp,pn7160` |

## How the stack is built

- **Run context.** The stack has no thread. It runs in the thread that calls
  `nfcs_process()`. Only `nfcs_stop()` may come from another thread. Nothing
  may be called from an interrupt except a backend's `abort`.
- **One thread inside a backend at a time.** The core guarantees it, so a
  chip layer does not take locks to protect itself from the stack.
- **Memory.** Static allocation only: no heap, no `k_malloc`. Instances come
  from devicetree or from a `…_DEFINE()` macro. Constant data is `const` and
  split from mutable state (`config` and `data`, as in the device model).
  Buffers belong to the caller and are borrowed for the call.
- **Errors.** `0` or a negative `errno`, with one meaning per code. The table
  is `include/nfc_stack/errors.h`. In short: `-EBADMSG` is damage
  on air (retry), `-EIO` is the chip misbehaving (restart the stack),
  `-ETIMEDOUT` is no answer, `-EAGAIN` is a wait with nothing to report,
  `-ECANCELED` is a stop.
- **Blocking calls take a `k_timeout_t`.**
- **Logging.** One log module per component, registered once with
  `LOG_MODULE_REGISTER` and declared elsewhere with `LOG_MODULE_DECLARE`. No
  logging on a path that can run in an interrupt.
- **Power.** A chip layer implements Zephyr device PM with real suspend and
  resume, and keeps the chip in its lowest-power state when no field is on
  and no listener is armed.
- **Zephyr versions.** The module builds on upstream Zephyr 4.5 and on
  Zephyr 4.4 as shipped in nRF Connect SDK v3.4. Write against the 4.5 names.
  Where 4.4 has the same thing under an older name, the mapping goes in
  `include/nfc_stack/compat.h`, keyed on the symbol itself (`#ifndef` the
  new name), never on a version number, and only as a rename: same value,
  same behaviour. A file that uses a mapped name includes
  `<nfc_stack/compat.h>` after the Zephyr header that defines it. The header
  is internal: applications do not include it.
- **No speculative code.** Do not add options, fields, events or parameters
  for features that are not implemented in the same change.

## Style

- Zephyr coding style: tabs, 100 columns, braces on every block.
- Format with Zephyr's `.clang-format` and clang-format version 23.1.5 exactly
  (`pip install clang-format==23.1.5`); `scripts/verify.sh` refuses any other
  version, because versions disagree on macro initialisers and line wrapping.
  Check with Zephyr's `checkpatch.pl`
  run from the Zephyr tree so it picks up Zephyr's options. Neither file is
  copied into this repository.
- Devicetree access in a chip layer through the `DT_INST_…` and
  `…_DT_SPEC_INST_GET` macros. Code that is not a device driver and only
  names nodes (a backend defining one instance per chip node) uses the
  node-based macros, such as `DT_FOREACH_STATUS_OKAY`.
- Byte-order helpers from `<zephyr/sys/byteorder.h>`, bit helpers from
  `<zephyr/sys/util.h>`.
- Document every public function with what it does, each parameter, and
  every return code it can produce.
- Plain English in comments and documents. Say what the code does and why.

## Commands

`ZEPHYR_BASE` points at a Zephyr 4.5 tree. One script runs every check
(Twister on `qemu_cortex_m3` and `mps2/an385` with warnings as errors, the
header and gate scripts, `clang-format`, `checkpatch`) and prints one line
per check. The single commands it runs are listed at its top.

The whole check, on a clean checkout of `HEAD`. A change is not done until
this passes on the commit that holds it:

```bash
scripts/verify.sh
```

While working: only the suites under the directories you name, built
incrementally, in your own tree. Add `--coverage` to list the lines of the
stack that no test ran:

```bash
scripts/verify.sh --scope tests/tag/t4t --scope tests/core
```

To format:

```bash
clang-format -i --style=file:$ZEPHYR_BASE/.clang-format $(git ls-files '*.c' '*.h')
```

Three more checks have a command of their own. A change that touches their
area runs them, and `doc/release.md` runs them on the whole tree:

```bash
python3 scripts/check_api.py                                    # the public API against doc/api-symbols.txt
python3 scripts/footprint.py --build-root <directory> --check   # flash and RAM against tests/footprint/budgets.txt
python3 scripts/misra_changed.py --all                          # MISRA C:2012 on subsys, drivers and include
```

`scripts/check_api.py` also runs inside `scripts/check_gates.sh`. The
footprint builds are described in `doc/footprint.md`. Without `--all`,
`scripts/misra_changed.py` checks the files that differ from `HEAD~1`
(`--base <rev>` changes that).

## Versions and the public API

From 1.0.0 the module follows semantic versioning. The version is
`NFCS_VERSION_MAJOR`, `NFCS_VERSION_MINOR` and `NFCS_VERSION_PATCH` in
`<nfc_stack/types.h>`; `CHANGELOG.md` lists the changes of each version.

- The public API is the symbols of `include/nfc_stack/*.h` and
  `include/nfc_stack/drivers/*.h` outside `@cond INTERNAL_HIDDEN`, and the
  `NFC_STACK_*` Kconfig symbols.
- `doc/api-symbols.txt` is the snapshot of that API. A change to it goes with
  an entry in `CHANGELOG.md` under Unreleased that names each added or removed
  symbol, then `python3 scripts/check_api.py --update` rewrites the snapshot.
- A symbol is deprecated for one minor release before it is removed: it is
  marked `__deprecated` (a Kconfig symbol gets a `deprecated` text) and listed
  under Deprecated in `CHANGELOG.md`.
- Removing or changing a symbol is a major release, and comes at least one
  minor release after the one that deprecated it. Adding a symbol is a minor
  release. A change that touches no symbol is a patch release.

## Gates

Each concern below is a check with a named checker, not an intention. A
change that fails one is not done.

| Concern | Gate | Checked by |
|---|---|---|
| Layering | A chip layer includes no other chip's header and nothing of the stack above it. Code above the backend interface includes no chip header. A tag layer includes no backend's own files. A public header includes no private one | `scripts/check_gates.sh` |
| Memory | No heap call anywhere. `config` is `const` and separate from `data`. Buffers are borrowed for the call | `scripts/check_gates.sh`; review |
| Complexity | No option, field, event or parameter without a user in the same change. Code that no test needs is deleted or gets a test | `scripts/verify.sh --coverage` (lines no test ran); deliberate-fault run; review |
| Readability | Every function in a header documents what it does, each parameter and every return code it can produce | Review; `checkpatch`; `clang-format` |
| Debuggability | One log module per component. A debug line with the cause at every error return and every state change. Frames are dumped at debug level where they are built and parsed. No logging where an interrupt can run | Review |
| Run context | Every function in a header says whether it may be called from a thread only, from an interrupt, and whether it blocks. A call allowed from an interrupt has a test that makes it from one. A blocking call takes a `k_timeout_t` or documents its bound | Review; Twister |
| Power | A chip layer's suspend and resume are tested without device PM, with it, and with runtime PM. The field is off and the chip in its lowest-power state whenever nothing is armed, and a test checks the chip's state after stop | Twister |
| Kconfig | One symbol per component, with its dependencies stated. A feature that can be switched off has a Twister scenario that builds without it | `scripts/check_gates.sh` (the scenario exists); Twister (it builds) |
| Zephyr usage | Zephyr's API is used as its source and documentation in `$ZEPHYR_BASE` say, not from memory. The Zephyr skills, where installed, are checklists; the Zephyr tree is the authority | Review |
| API | The public headers and `NFC_STACK_*` symbols match `doc/api-symbols.txt`; a difference goes with a `CHANGELOG.md` entry | `scripts/check_api.py`, called by `scripts/check_gates.sh` |
| Sources | Rules 1 to 7 above. A comment states the fact and the public document's section; it does not cite a review, a ruling or any other working document that is not in this repository | `scripts/check_headers.sh`; `scripts/check_gates.sh` (citations of working documents); review |

## Done means

- The tests for the change were written first.
- `scripts/verify.sh` passes on a clean checkout of the commit: Twister on
  `qemu_cortex_m3` and `mps2/an385` with warnings as errors, `checkpatch`, `clang-format`,
  `scripts/check_headers.sh` and `scripts/check_gates.sh`.
- A deliberate fault in the new code makes at least one test fail.
- Every gate above holds for the change, and the ones a script cannot check
  were looked at by a reviewer who did not write the change.
- `README.md` and `PROVENANCE.md` describe the repository as it now is.
- What was not verified is stated: nothing in this repository has run on
  hardware until a commit says it has, on which board, on which date.
