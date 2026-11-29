<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Test architecture

What exists, how the test doubles work, and what each level proves. The practical guide ("where
does a test for my change go") is `doc/testing.md`; parts of it are out of date, see
[findings.md](findings.md).

## Idea

Almost everything runs in QEMU, on `mps2/an385` or `qemu_cortex_m3`, against **emulated chips**.
An emulated chip sits on Zephyr's emulated SPI, I2C and GPIO buses, so the real driver code runs
unchanged, down to the register writes. Above the chip, **card models** stand on the emulated
antenna. Real hardware is a separate, manual level.

```
   test case
      |
   stack / backend / provider / driver        <- the real code
      |
   emulated bus (spi-emul, i2c-emul, gpio-emul)
      |
   emulated chip  ----  "air"  ----  card model / scripted reader
```

## Levels

| Level | Directories | Runs against | Proves |
|---|---|---|---|
| Unit | `tests/ndef`, `tests/ndef_wkt`, `tests/tag/t2t`, `t4t`, `t5t` | Tag models behind an exchange function | A codec or tag layer follows its specification, as the author read it. |
| Core | `tests/core`, `tests/ce` | A scripted fake backend (`tests/support/fake_backend.c`) | States, error codes, stop, events, context rules. |
| NCI core | `tests/nci` | The generic NCI emulator with a stub chip | Packet engine, segmentation, credits, reset. |
| Backend | `tests/backend/digital`, `digital_fake`, `nfcbf`, `nfcv`, `direct_digital`, `direct_nci`, `tests/nci_backend` | Emulated ST25R3916 or PN7160 | Discovery, activation, ISO-DEP, error paths. |
| Radio | `tests/rf/conformance`, `rf/st25r3916`, `rf/nfct`, `rf/skelfe` | Fake provider, emulated chip, NFCT model | Each provider keeps the `rf.h` contract. |
| Chip | `tests/drivers/st25r3916`, `pn7160`, `nfct`, `skelnci` | The chip's own emulator or model | Register sequences, interrupts, power. |
| Integration | `tests/integration/*`, `tests/card_model` | Emulated chips plus card models | Whole paths: NDEF read/write, card emulation, three radios, PM. |
| Samples | `samples/*` | Emulated chip, empty field, console checked by regex | The samples build and start. |
| Build only | `tests/build/*`, `tests/footprint` | Nothing is run | Every option-off variant and every profile links; sizes. |
| Hardware | `tests/hw/*` | Real chips | See below. |

There are 38 `testcase.yaml` and 6 `sample.yaml` files with 185 scenarios, 49 of them build-only.

## Test doubles

### ST25R3916 emulator

`drivers/nfc/st25r3916/st25r3916_emul*.c`. It plugs in as a Zephyr SPI emulator; the IRQ pin is an emulated GPIO. It models both
register spaces, the FIFO, passive-target memory, oscillator start, an NFC-A reader at
106 kbit/s, the no-response and mask-receive timers, and listen mode
(`drivers/nfc/st25r3916/st25r3916_emul.c:21-50`). Time comes from kernel timers.

It also **counts violations**: anything the datasheet forbids or the emulator does not model
(`drivers/nfc/st25r3916/st25r3916_emul.h:25-28`). Tests assert the count is zero, so a driver
change that writes a register at the wrong moment fails even if the frames still look right.

Not modelled (`drivers/nfc/st25r3916/st25r3916_emul.c:48-60`): the analog side (levels, gain,
RSSI), the field detector's analog behaviour, wake-up measurement values.

### PN7160 emulator and generic NCI emulator

`subsys/nfc_stack/nci/nci_emul*.c` is a chip-neutral NCI 2.0 controller with no bus. It was
written from the specification, not from the host core
(`subsys/nfc_stack/nci/nci_emul.h:11-13`), so the two are independent readings. It can be scripted
to misbehave: no answer, late answer, segmented answer, withheld credits, self-reset
(`subsys/nfc_stack/nci/nci_emul.h:27-37`).

`drivers/nfc/pn7160/pn7160_emul.c` puts that controller behind an emulated I2C or SPI bus and
adds VEN and boot timing, the non-volatile configuration tags and the TAG-CMD interface
(`drivers/nfc/pn7160/pn7160_emul.h:1-70`).

### NFCT model

`drivers/nfc/nfct/nfct_model.c` stands where the register block stands: it implements the
`nfct_hw_*` functions (`drivers/nfc/nfct/nfct_hw.h:9-17`). It models the registers, the tag state
machine, hardware collision resolution, frames with parity and CRC, and raises the real
interrupt line. Tests play the reader through back-door calls. The header says plainly that each
modelling choice is a question for the bench (`drivers/nfc/nfct/nfct_model.h:36-37`).

### Card models

`include/nfc_stack/test/card_model.h`. A test creates a card (Type 2, frame, APDU, on A, B, F or
V) and *places* it on a reader's antenna, named by the reader's device
(`include/nfc_stack/test/card_model.h:459-521`). Up to four cards per antenna; placing works
while the reader polls. The ST25R3916 emulator superposes the answers of several cards bit by
bit, so collisions appear as they would on air
(`drivers/nfc/st25r3916/st25r3916_emul_card.h:12-16`).

Where the protocol runs differs, as on real hardware
(`include/nfc_stack/test/card_model.h:79-91`): on the ST25R3916 the model answers SENS_REQ,
anticollision and ISO-DEP blocks; on the NCI emulator the controller does those and the model
sees Type 2 frames or whole APDUs.

### Fakes

- `tests/support/rf_fake.c`: a scripted radio provider behind `rf_provider.h`.
- `tests/support/fake_backend.c`: a scripted backend for core tests.
- `tests/support/bf_field.c`: a radio whose far end is modelled NFC-B and NFC-F cards.

## Conformance suites: one body, several implementations

**Radio conformance** (`tests/rf/conformance/lib/`, nine files). The test body is written once
against `rf.h`. Each provider's test application supplies a small descriptor: the radio handle
and hooks that play the far end (`tests/rf/conformance/lib/rf_conf.h`). Cases skip themselves when
a capability or a hook is missing. It runs against a fake provider in five poses, the ST25R3916
on its emulator, the NFCT on its model (listen cases only), and the skeleton front end.

**Backend conformance** (`tests/backend/conformance/lib/`). The same idea for the backend
interface: operations, error codes, activation. It runs against the digital backend on the
ST25R3916 emulator, the NCI backend on the PN7160 emulator, and the skeleton controller. It covers
NFC-A polling only.

Why: the core must not care which backend it has. One body per contract is the only way to keep
three implementations returning the same code for the same condition.

## Mutation tests

`tests/support/mutate.c`: every parser of received bytes is fed 2000 mutated inputs per entry
point (bit flips, bytes forced to 00h or FFh, truncation, changed length fields) from a fixed
seed (`tests/support/mutate.h:26-29`). Guard bytes around buffers detect overruns; the return
value must be a code of `errors.h`. Ten suites have a `test_mutate.c`. One seed makes the run
repeatable, and also shallow.

## Hardware tests

| Suite | Board | What it does |
|---|---|---|
| `tests/hw/three_radios` | nRF54LM20 DK with an ST25R3916B and a PN7160 wired on | The three radios face each other: one presents a card, another polls it. Hands-free, except one case that needs an NFC-V tag. |
| `tests/hw/st25r3916_check` | Any board with the chip | Not a suite: a step-by-step log program for bring-up (identity, timing, REQA, anticollision, receiver sweep). In QEMU its log structure is checked by regex. |
| `tests/hw/nfct_check` | nRF54LM20 DK | Build only. Listens as a fixed Type 2 tag for a phone. Its README says nothing in it has run on hardware. |

Wiring of `three_radios` (`tests/hw/three_radios/boards/nrf54lm20dk_nrf54lm20a_cpuapp.overlay:8-22`):
ST25R3916B on SPI at 2 MHz with a 5 V supply setting; PN7160 on I2C at 100 kHz, address 28h; the
SoC's own NFCT on its antenna pins.

Cases where the ST25R3916 presents a card run in a second image built without the digital
backend. The suite's own notes say that image is kept although a stack with the digital backend
can now emulate on the node's radio too (`tests/hw/three_radios/testcase.yaml:22-24`).

The hardware suites are **not** part of the default run: `scripts/verify.sh` uses the QEMU boards
only. `--build-only` builds them.

## Tooling

`scripts/verify.sh` is the one command. In order:

1. Clone the revision into a scratch directory (`scripts/verify.sh:99-110`).
2. `check_gates.sh --self-test`: plant one violation per gate in a copy and fail if a gate misses
   it.
3. Twister over `tests` and `samples` on both QEMU boards, warnings as errors.
4. `check_headers.sh`: copyright, licence and "Sources:" line in every file.
5. `check_gates.sh`: layering, heap, citations, card-family words, option-off scenarios, API
   snapshot ([modules.md](modules.md)).
6. clang-format (pinned version) and Zephyr's checkpatch.
7. With `--coverage`: a list of lines never run.

Options: `--rev`, `--scope <dirs>`, `--coverage`, `--build-only`.

Not run by `verify.sh`: the MISRA check (`scripts/misra_changed.py`), the footprint budget check
(`scripts/footprint.py --check`) and Doxygen. They are separate commands.

A note on names: `doc/testing.md` and `scripts/footprint.py` refer to a command called `nfcs`
(`nfcs verify`, `nfcs gate`, `nfcs build`). No such tool is in this repository; it appears to be a wrapper
kept outside it. From the repository alone, `scripts/verify.sh` and
`scripts/check_gates.sh` are what exists.

## What the levels do not prove

- **An emulator encodes the author's reading of the datasheet.** When the same person wrote the
  driver and the emulator from the same pages, their agreement proves consistency, not
  correctness. The code says so itself for the NFC-V stream mode
  (`drivers/nfc/st25r3916/st25r3916_emul_bfv.h:25-27`).
- **No analog.** Field strength, coupling, receiver gain, antenna tuning and real collision
  shapes do not exist in QEMU.
- **Timing is modelled.** Reply windows, FDT and oscillator start are kernel timers in an
  emulator. A sub-millisecond race on real silicon will not show.
- **Conformance proves the contract against the provider's own far end**, not that the chip
  behaves that way on a bench.
- **Hardware evidence is narrow.** It is three radios talking to each other on one board, run by
  hand. Phones and commercial readers are outside the tree.
- **No passing hardware run**, by the repository's own statements: the PN7160 SPI transport
  (emulated chip only), NFC-V polling on the ST25R3916 (no radio on the kit presents NFC-V), and
  NFC-F listen on the ST25R3916 (the one recorded bench attempt, a PN7160 as reader, failed;
  `doc/status.md:84`). The NFCT driver, by contrast, has run on the kit many times in
  `tests/hw/three_radios`; `doc/status.md` holds the record. No automated run covers any of it.
