---
name: nfcs-testing
description: Use when adding or changing code or tests in zephyr-nfc-stack and deciding which test level, which suite, how many cases and which scoped verify command to run.
---
<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Testing in zephyr-nfc-stack

The full guide is [doc/testing.md](../../testing.md). Read it for the
tables; this page is the short form of its decision steps.

## Steps

1. **Pick the level.** The Levels table names what each level proves: unit,
   core, conformance (radios, backends), chip, integration, robustness,
   hardware. A level marked "none yet" has no suite.
2. **Find the suite** from the source directory you changed (Where a test
   goes). If the level has no suite yet, do not invent one: say it is a gap,
   and use what the guide names for that level in the meantime.
3. **Size the test.**
   - The smallest set of cases that fails without the change.
   - For a change of behaviour, write the test first and watch it fail.
   - One contract, one body: an `rf.h` rule is tested once, in
     `tests/rf/conformance/lib`. Do not copy it into a provider suite.
   - Same body, different constant: one table-driven case.
   - Do not test a mock's own bookkeeping.
   - A parser of received bytes gets a mutated-input case with a fixed seed.
4. **Variants.** Power-management and tick-rate cases go in their own files,
   chosen by a CMake condition on the scenario's Kconfig option. Follow
   `tests/drivers/nfct`. Do not make a scenario re-run a whole suite.
5. **Shared helpers.** Reuse `tests/support`, `tests/rf/conformance/lib` and
   `tests/nci/src`. Before you change one of those files, look it up in the
   guide's helper tables: several suites compile it, so run all of them.
6. **Run.** Only what the change touches: `scripts/verify.sh --scope <dirs>` for the
   suites of the directories you changed, and `scripts/check_gates.sh`. A full
   `scripts/verify.sh` with no scope runs once, at a release verification,
   never for an ordinary change.

## Common mappings

| Source directory | Suite to extend | Command |
|---|---|---|
| `subsys/nfc_stack/core` | `tests/core`, `tests/ce` | `scripts/verify.sh --scope tests/core --scope tests/ce` |
| `subsys/nfc_stack/ndef` | `tests/ndef`, `tests/ndef_wkt` | `scripts/verify.sh --scope tests/ndef --scope tests/ndef_wkt` |
| `subsys/nfc_stack/rf` | `tests/rf/conformance` and a provider | `scripts/verify.sh --scope tests/rf` |
| `subsys/nfc_stack/nci` | `tests/nci`, `tests/nci_backend` | `scripts/verify.sh --scope tests/nci --scope tests/nci_backend` |
| `subsys/nfc_stack/tag` | `tests/tag/t2t`, `t4t`, `t5t` | `scripts/verify.sh --scope tests/tag` |
| `drivers/nfc/nfct` | `tests/drivers/nfct` | `scripts/verify.sh --scope tests/drivers/nfct` |

A change that crosses layers also extends the integration suite of its path
(`tests/integration/...`) and adds it to `--scope`.
