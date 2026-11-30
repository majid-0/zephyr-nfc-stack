<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Testing

This guide says where a test for a change goes and how small it should be. It
describes the suites as they are now and says where one is missing. Every
suite runs in QEMU (`qemu_cortex_m3` or `mps2/an385`) unless a row says
otherwise: `tests/hw/three_radios` and `tests/hw/nfct_check` allow only the
nRF54LM20 DK boards.

`doc/skills/nfcs-testing/SKILL.md` is the short form of this guide as a
skill. To use it with a coding agent, link or copy that directory into
the agent's skills directory.

## Levels

Each level proves one kind of thing. A level whose directory does not exist
yet says "none yet".

| Level | Proves | Where today | Runs on |
|---|---|---|---|
| unit | A codec or a tag layer, against the documents | `tests/ndef`, `tests/ndef_wkt`, `tests/tag/t2t`, `tests/tag/t4t`, `tests/tag/t5t` | QEMU |
| core | States, errors, stop and events on a fake backend; the NCI core on a stub chip | `tests/core`, `tests/ce`, `tests/nci` | QEMU |
| conformance, radios | One contract of `rf.h`, one test body, run once per radio provider | `tests/rf/conformance` (a fake radio) with the library in `tests/rf/conformance/lib`; the library is also built into `tests/rf/st25r3916`, `tests/rf/nfct` and `tests/rf/skelfe` | QEMU |
| conformance, backends | One contract of the backend interface, run once per backend | the library in `tests/backend/conformance/lib` (`be_conf.cmake`), with no suite of its own: `tests/backend/digital`, `tests/nci_backend` and `tests/drivers/skelnci` build it. The NCI backend's own cases are `tests/nci_backend/src/test_conformance.c`. The digital backend has its own suites: `tests/backend/digital`, `tests/backend/digital_fake`, `tests/backend/nfcbf`, `tests/backend/nfcv`. `tests/backend/direct_digital` and `tests/backend/direct_nci` run the direct-use calls of `stack.h` and `rw.h` on the digital and the NCI backend | QEMU |
| chip | A chip layer against its emulated chip | `tests/drivers/st25r3916`, `tests/drivers/pn7160`, `tests/drivers/skelnci`, `tests/drivers/nfct` | QEMU |
| integration | A whole path on emulated chips and modelled cards | `tests/integration/*` (`bfv_poll`, `card_model`, `pn7160_ce`, `pn7160_ndef`, `st25r_ce`, `t2t_ndef`, `t4t_ndef`, `three_radios`), `tests/card_model`; `tests/build/pn7160` and `tests/build/three_radios` only build | QEMU |
| robustness | Every parser of received bytes, against mutated input with a fixed seed | the `test_mutate.c` of `tests/ndef`, `tests/ndef_wkt`, `tests/tag/t2t`, `tests/tag/t4t`, `tests/tag/t5t`, `tests/nci`, `tests/nci_backend`, `tests/ce`, `tests/backend/digital`, `tests/backend/nfcbf` and `tests/backend/nfcv`, with the helpers of `tests/support/mutate.c` | QEMU |
| hardware | The three radios against each other, hands-free | `tests/hw/three_radios`, on the nRF54LM20 DK with the three radios stacked; Twister only builds it, the bench runs it. `tests/hw/nfct_check` only builds. `tests/hw/st25r3916_check` runs on the emulated chip in QEMU, and a person runs it by hand on a board | a development kit |

`tests/integration/three_radios` puts the three radios in one image, but on
emulated chips. It is not a hardware test.

## Where a test goes

Find the source directory you changed, extend the suite in the next column,
and run the command in the last column while you work. The commands are
scoped: they build and run only the suites under the directories you name,
then the header, gate, format and style checks.

Run the commands from the top of the checkout, with `ZEPHYR_BASE` set to a
Zephyr tree, the Zephyr SDK installed (it provides QEMU) and the Python
environment of the Zephyr workspace active. `scripts/verify.sh` is the
check, `scripts/check_gates.sh` and `scripts/check_headers.sh` are the gate
and header scripts, and an application is built with `west build` with this
repository as an extra Zephyr module (`-DZEPHYR_EXTRA_MODULES=<path>`).

| Source directory | Suite to extend | Command |
|---|---|---|
| `subsys/nfc_stack/core` | `tests/core`; `tests/ce` for `ce/ce_engine.c` and `core/listen_be.c` | `scripts/verify.sh --scope tests/core --scope tests/ce` |
| `subsys/nfc_stack/test` | `tests/card_model` | `scripts/verify.sh --scope tests/card_model` |
| `subsys/nfc_stack/ndef` | `tests/ndef` for `ndef.c`; `tests/ndef_wkt` for `wkt.c` | `scripts/verify.sh --scope tests/ndef --scope tests/ndef_wkt` |
| `subsys/nfc_stack/backend` | `tests/backend/digital` for `digital_dt.c`; `tests/nci_backend` for `nci_dt.c` | `scripts/verify.sh --scope tests/backend/digital --scope tests/nci_backend` |
| `subsys/nfc_stack/backend/digital` | `tests/backend/digital`; `tests/backend/nfcbf` for the B and F cases; `tests/backend/nfcv` for the V cases; `tests/backend/direct_digital` for the direct-use calls | `scripts/verify.sh --scope tests/backend` |
| `subsys/nfc_stack/rf` | `tests/rf/conformance` (and its library) for the contract; `tests/rf/st25r3916`, `tests/rf/nfct` or `tests/rf/skelfe` for one provider | `scripts/verify.sh --scope tests/rf` |
| `subsys/nfc_stack/nci` | `tests/nci` for the core and the emulated controller; `tests/nci_backend` for `nci_backend.c` and `nci_trace.c`; `tests/backend/direct_nci` for the direct-use calls | `scripts/verify.sh --scope tests/nci --scope tests/nci_backend` |
| `subsys/nfc_stack/ce` | `tests/ce` | `scripts/verify.sh --scope tests/ce` |
| `subsys/nfc_stack/tag` | `tests/tag/t2t`, `tests/tag/t4t`, `tests/tag/t5t`, one per layer | `scripts/verify.sh --scope tests/tag` |
| `drivers/nfc/pn7160` | `tests/drivers/pn7160`; `tests/build/pn7160` for the build-only scenarios | `scripts/verify.sh --scope tests/drivers/pn7160 --scope tests/build/pn7160` |
| `drivers/nfc/skelnci` | `tests/drivers/skelnci` | `scripts/verify.sh --scope tests/drivers/skelnci` |
| `drivers/nfc/st25r3916` | `tests/drivers/st25r3916` | `scripts/verify.sh --scope tests/drivers/st25r3916` |
| `drivers/nfc/nfct` | `tests/drivers/nfct` | `scripts/verify.sh --scope tests/drivers/nfct` |
| `drivers/nfc/skelfe` | `tests/rf/skelfe`; there is no `tests/drivers/skelfe` | `scripts/verify.sh --scope tests/rf/skelfe` |

Gaps, as directories with no suite: none. One file has no running suite:
`drivers/nfc/nfct/nfct_hw_soc.c`, the register access for the real
peripheral, is built only by the build-only `tests/hw/nfct_check`.

A change that crosses layers also extends the integration suite of its path
(`tests/integration/...`) and runs it with `--scope`.

## How small

These rules say how much to test and where.

1. Add the smallest set of cases that fails without your change. Put them in
   the existing suite of the area (table above). For a change of behaviour,
   write the test first and watch it fail.
2. One contract, one body. A rule of `rf.h` is tested once, in
   `tests/rf/conformance/lib`, and every radio provider runs it through
   `rf_conf.cmake`. Do not copy a case into a provider's suite. A rule of the
   backend interface goes in `tests/backend/conformance/lib` (`be_conf.cmake`),
   which every backend's suite builds; a case for the NCI backend alone goes in
   `tests/nci_backend/src/test_conformance.c`. Do not copy either.
3. A variant compiles only the files whose cases depend on it (see
   Variants). A Kconfig option gets one build-only scenario that builds
   without it, plus the cases that exercise it.
4. Same body, different constant: write one table-driven case, not one case
   per constant.
5. Do not test a mock's own bookkeeping. A helper or an emulator gets one
   small suite of its own, not a test in every suite that uses it.
6. Every parser of received bytes gets a mutated-input case beside its unit
   suite, in that suite's `test_mutate.c` (helpers in `tests/support/mutate.c`).
7. Hardware has one suite, `tests/hw/three_radios`, where each radio is the
   other's card. Do not add a second hardware suite.
8. Build everything, run what the change touches. `scripts/verify.sh --build-only`
   builds every scenario of every `testcase.yaml` and `sample.yaml` without
   running it, so no merge leaves a suite that does not build: Twister with `--build-only` over `tests` and `samples` on the three
   boards, one line `builds` that says how many of the named scenarios were
   built (a scenario built on no board fails it). A build does not show a red
   case; the run of the mapped suites does, and `scripts/verify.sh --scope <dirs>`
   runs the ones you work in. A full `scripts/verify.sh` with no scope runs
   once, at a release verification, never for an ordinary change.

## Variants

A scenario is one entry under `tests:` in a suite's `testcase.yaml`. It
changes the build in one of three ways:

- `extra_configs` sets Kconfig options, for example
  `CONFIG_PM_DEVICE=y` or `CONFIG_SYS_CLOCK_TICKS_PER_SEC=100`.
- `extra_args` passes build arguments, for example
  `EXTRA_DTC_OVERLAY_FILE="pm_runtime.overlay"` for runtime power
  management.
- `build_only: true` builds and links but does not run.

The suite's `CMakeLists.txt` can then choose files with a CMake condition on
a Kconfig option. This is how a scenario runs only the cases that depend on
it. Today these suites do it:

- `tests/drivers/nfct`: with `CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US` not 0,
  only `test_activation.c` is built.
- `tests/backend/digital`: the ISO-DEP files with
  `CONFIG_NFC_STACK_DIGITAL_ISODEP` (one file when it is off), the field
  trace file with `CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE`.
- `tests/ce`: files by `CONFIG_NFC_STACK_CE`, `_CE_T4T` and `_CE_APDU`.
- `tests/backend/nfcv`: files by `CONFIG_NFC_STACK_POLL_V`, `_POLL_B` and
  `_POLL_F`.
- `tests/nci_backend`: files by `CONFIG_NFC_STACK_NCI_BACKEND`,
  `_TEST_CARD_MODEL` and `_NCI_TRACE`.
- `tests/drivers/pn7160`: files by the two bus options and
  `CONFIG_NFC_STACK_PN7160_TAGCMD`.
- `tests/tag/t5t`: the layer's files only with `CONFIG_NFC_STACK_TAG_T5T`.

The power-state and time variants are `pm_device`, `pm_device_runtime`
(`CONFIG_PM_DEVICE`, `CONFIG_PM_DEVICE_RUNTIME`), `tick_100hz`
(`CONFIG_SYS_CLOCK_TICKS_PER_SEC=100`) and `period_1ms`
(`tests/backend/digital`). A power-state scenario (`pm_device`,
`pm_device_runtime`) builds the files that read the power state: they name
`pm_device` or `PM_DEVICE`, or call a helper that does. A time scenario
(`tick_100hz`, `period_1ms`) builds the files that read a time: they name
`k_uptime`, `k_sleep`, `k_busy_wait`, `sys_timepoint`, `K_MSEC`, `K_USEC`,
`K_TICKS`, `CONFIG_SYS_CLOCK_TICKS_PER_SEC`, or a constant of the stack whose
name ends in `_MS` or `_US` (a constant a test defines for itself does not
count), or call a helper that does. The rule applies to the file and to every
header of its own suite and of `tests/support` that it includes; a mention in a
comment does not count. A file that reads neither runs in the base scenario
only, and when in doubt a file stays. The helpers that read a power state are
named in the `CMakeLists.txt` that uses them (`test_expect_idle_power()` of
`tests/backend/digital`, `it_expect_idle_power()` and `it_stop_idle()` of the
`itest.c` files, the `test_expect_*` mode checks of `tests/drivers/st25r3916`).

Today these suites leave files out of the variants:

- `tests/rf/conformance/lib` (`rf_conf.cmake`): no file of the library names a
  power state, so a power-state scenario of a provider does not build the
  library at all; the slow-tick scenario of a provider (it passes
  `RF_CONF_TIMED_ONLY=y`: the tick rate is an argument because `qemu_cortex_m3`
  runs at 100 Hz by default) builds every file but `rf_conf_frame.c` (attach and
  claim read a time through `rf_conf_later()` and `rf_conf_join()`). The suite
  itself runs on one platform per pose. `tests/rf/st25r3916` does not build
  `test_card_model.c` in a power-state scenario.
- `tests/drivers/st25r3916`: by file, in its `CMakeLists.txt`.
- `tests/drivers/pn7160`: a power-state scenario builds the standby, power,
  chip, config and emul files (they assert the VEN pin and Hard Power Down),
  the fixture and the helper library, and not the core suite's cases of
  `tests/nci/src` or `test_hook.c`.
- `tests/drivers/nfct`: a power-state scenario builds `test_power.c` and
  `test_open.c`.
- `tests/drivers/skelnci`: a power-state scenario does not build the core
  suite's cases of `tests/nci/src` (they name time but no power state, and
  `tests/nci` runs its own `tick_100hz`).
- `tests/backend/digital`: a power-state scenario builds the files that call
  the power helpers; a time scenario everything but `test_mutate.c` and
  `test_isodep_card.c`.
- `tests/nci_backend`: a power-state scenario does not build `test_faults.c`,
  `test_mutate.c`, `test_vendor.c` and `test_card_model.c`.
- `tests/integration/t4t_ndef`: a power-state scenario does not build
  `test_activation.c`, which calls `it_find()` (a time) and no power helper. The
  other files of the two integration suites call both kinds of helper of
  `itest.c` (`it_expect_idle_power()`, `it_stop_idle()`, `it_find()`,
  `it_check_air()`) and stay in every scenario.

Everything else in these variants still builds and runs, among them
`tests/hw/st25r3916_check`, `tests/rf/nfct`, `tests/integration/st25r_ce`,
`tests/integration/three_radios`, `tests/integration/card_model`,
`tests/integration/pn7160_ndef`, `tests/nci`, the build-only
`tests/build/pn7160`, and the backend conformance library (`be_conf.cmake`) in
every suite that builds it. Some files compile a case in or out with `#if` on
the option (for example `tests/drivers/pn7160/src/test_power.c` and
`tests/drivers/nfct/src/test_power.c`).

Twister scans the C files of a suite's own `src` directory for `ZTEST_SUITE`
names and fails a scenario ("Testsuite mismatch") when a suite from outside
`src` runs while a scanned one does not, an empty suite included. So a scenario
either builds none of a library's files (`rf_conf` in a power-state scenario)
or keeps every suite of its own `src` (`test_card_model.c` in the slow-tick
scenario of `tests/rf/st25r3916`).

To add a variant, follow `tests/drivers/nfct`: put the cases that read the
power state or a time bound in their own files, build them in the scenario
with a CMake condition on its option, and leave the other files out of that
scenario.

## Shared helpers

Three places hold code that suites share. A suite compiles the files it needs
by path from its `CMakeLists.txt`. "if" means the file is built only when the
option holds.

### `tests/support`

| File | Suites that compile it |
|---|---|
| `tests/support/bf_field.c` | `tests/backend/nfcbf` |
| `tests/support/fake_backend.c` | `tests/core`, `tests/ce` |
| `tests/support/isodep_card.c` | `tests/backend/digital`, `tests/backend/direct_digital`, `tests/integration/t4t_ndef` |
| `tests/support/isodep_card_emul.c` | `tests/backend/digital`, `tests/backend/direct_digital`, `tests/integration/t4t_ndef` |
| `tests/support/mutate.c` | the suites with a `test_mutate.c` (robustness, above) and `tests/rf/st25r3916` |
| `tests/support/log_capture.c` | `tests/nci`, `tests/drivers/pn7160`, `tests/drivers/skelnci`, `tests/nci_backend` (if `CONFIG_NFC_STACK_NCI_TRACE`), `tests/backend/digital` (if `CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE`) |
| `tests/support/nci_be_conf.c` | `tests/nci_backend`, `tests/drivers/skelnci`: the fixture of the backend conformance library for the NCI backend; a chip part defines its `struct nci_be_chip` and its `be_conf_target` with `NCI_BE_CONF_COMMON` |
| `tests/support/nci_rf_tags.c` | `tests/nci_backend`, `tests/backend/direct_nci`, `tests/drivers/skelnci`, `tests/integration/pn7160_ndef`, `tests/integration/three_radios` |
| `tests/support/ndef_raw.c` | `tests/ndef` |
| `tests/support/nfca_card.c` | `tests/backend/digital`, `tests/backend/direct_digital`, `tests/drivers/st25r3916`, `tests/rf/st25r3916`, `tests/integration/t2t_ndef`, `tests/integration/t4t_ndef`, `tests/integration/three_radios` |
| `tests/support/nfca_card_emul.c` | `tests/backend/digital`, `tests/backend/direct_digital`, `tests/drivers/st25r3916`, `tests/rf/st25r3916`, `tests/integration/t2t_ndef`, `tests/integration/t4t_ndef`, `tests/integration/three_radios` |
| `tests/support/nfcb_card.c` | `tests/backend/nfcbf`, `tests/backend/nfcv` (if `CONFIG_NFC_STACK_POLL_B` and `_POLL_F`), `tests/integration/bfv_poll` |
| `tests/support/nfcf_card.c` | `tests/backend/nfcbf`, `tests/backend/nfcv` (if `CONFIG_NFC_STACK_POLL_B` and `_POLL_F`), `tests/backend/direct_digital`, `tests/backend/direct_nci`, `tests/integration/bfv_poll` |
| `tests/support/nfcv_tag.c` | `tests/backend/nfcv` (if `CONFIG_NFC_STACK_POLL_V`), `tests/integration/bfv_poll` |
| `tests/support/rf_fake.c` | `tests/rf/conformance`, `tests/backend/digital_fake`, `tests/ce` |
| `tests/support/t2t_card.c` | `tests/backend/digital`, `tests/integration/t2t_ndef`, `tests/integration/three_radios` |
| `tests/support/t2t_tag.c` | `tests/core`, `tests/tag/t2t`, `tests/backend/digital`, `tests/nci_backend`, `tests/backend/direct_nci`, `tests/drivers/skelnci`, `tests/integration/pn7160_ndef`, `tests/integration/t2t_ndef`, `tests/integration/three_radios` |
| `tests/support/t4t_isodep_app.c` | `tests/backend/digital`, `tests/integration/t4t_ndef` |
| `tests/support/t4t_tag.c` | `tests/core`, `tests/tag/t4t`, `tests/backend/digital`, `tests/nci_backend`, `tests/backend/direct_nci`, `tests/drivers/skelnci`, `tests/integration/pn7160_ndef`, `tests/integration/t4t_ndef`, `tests/integration/three_radios` |
| `tests/support/t5t_tag.c` | `tests/core`, `tests/tag/t5t`, `tests/backend/nfcv` (if `CONFIG_NFC_STACK_POLL_V`), `tests/nci_backend`, `tests/backend/direct_nci`, `tests/drivers/skelnci`, `tests/integration/pn7160_ndef`, `tests/integration/three_radios`, `tests/integration/bfv_poll` |
| `tests/support/xfer_script.c` | `tests/core`, `tests/ce` |

### `tests/rf/conformance/lib`

`rf_conf.cmake` adds all nine `.c` files of the library to a suite's `app`
target, so a suite that includes it compiles every file below. Four suites
include it: `tests/rf/conformance`, `tests/rf/st25r3916`, `tests/rf/nfct`
and `tests/rf/skelfe`.

| File | Suites that compile it |
|---|---|
| `tests/rf/conformance/lib/rf_conf.cmake` | included by `tests/rf/conformance`, `tests/rf/st25r3916`, `tests/rf/nfct`, `tests/rf/skelfe` |
| `tests/rf/conformance/lib/rf_conf_abort.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_attach.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_caps.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_claim.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_common.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_frame.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_listen.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_lpcd.c` | the same four, through `rf_conf.cmake` |
| `tests/rf/conformance/lib/rf_conf_session.c` | the same four, through `rf_conf.cmake` |

### `tests/nci/src`

`tests/nci` compiles its own `src`. `tests/drivers/pn7160` and
`tests/drivers/skelnci` compile six of its files, so the core cases run on
those chips too. `tests/drivers/pn7160` does this only when both bus options
are on (`CONFIG_NFC_STACK_PN7160_I2C` and `_SPI`).

| File | Suites that compile it |
|---|---|
| `tests/nci/src/nci_suite.c` | `tests/nci` |
| `tests/nci/src/nci_test.c` | `tests/nci`, `tests/drivers/pn7160`, `tests/drivers/skelnci` |
| `tests/nci/src/stub_chip.c` | `tests/nci` |
| `tests/nci/src/test_cmd.c` | `tests/nci`, `tests/drivers/pn7160`, `tests/drivers/skelnci` |
| `tests/nci/src/test_data.c` | `tests/nci`, `tests/drivers/pn7160`, `tests/drivers/skelnci` |
| `tests/nci/src/test_emul.c` | `tests/nci` |
| `tests/nci/src/test_init.c` | `tests/nci`, `tests/drivers/pn7160`, `tests/drivers/skelnci` |
| `tests/nci/src/test_msg.c` | `tests/nci`, `tests/drivers/pn7160`, `tests/drivers/skelnci` |
| `tests/nci/src/test_mutate.c` | `tests/nci` |
| `tests/nci/src/test_state.c` | `tests/nci`, `tests/drivers/pn7160`, `tests/drivers/skelnci` |
| `tests/nci/src/test_vendor.c` | `tests/nci` |
