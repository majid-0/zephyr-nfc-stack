<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Architecture of zephyr-nfc-stack

This set describes the code as it is at the commit it was written on. Every claim carries a
`file:line` reference to the code that shows it. Where the code and an older document disagree,
the code wins and the disagreement is listed in [findings.md](findings.md).

Line numbers move as the code changes. Treat them as "look near here".

## The big picture

The stack is one Zephyr module. It does two jobs:

- **Reader/writer (poll).** Find a card, activate it, exchange commands, read and write NDEF.
- **Card emulation (listen).** Present a card to a reader: a Type 2 tag, a Type 4 tag, or the
  application's own frame or APDU handler.

It runs on three radios that are very different inside:

| Radio | What the chip does | What the host does |
|---|---|---|
| ST25R3916 / ST25R3916B (SPI) | Moves frames. In listen it answers anticollision itself. | Everything else: discovery, activation, ISO-DEP. |
| PN7160 (I2C or SPI) | A full NCI 2.0 controller: discovery, anticollision, ISO-DEP. | Speaks NCI: commands, notifications, data messages. |
| nRF54 NFCT (SoC peripheral) | Listen only, NFC-A. Answers anticollision itself. | Frames after selection. |

The stack has **no thread, no work item and no heap**. It runs in the thread that calls
`nfcs_process()`; the documents call that thread the *pump*. See [run-context.md](run-context.md).

## Layer map

```
 application                    public headers only: include/nfc_stack/*.h
 ------------------------------------------------------------------------------
 L4  tag/  ndef/  ce/           Type 2/4/5 NDEF, NDEF codec, card-emulation engine
          |          |
 L3  core/           |          one stack object: states, pump, events, stop, faults
          |          |
 L2  backend/digital |  nci/    "make one chip look like a controller"
     (host runs the  |  (NCI core + NCI backend;
      NFC Forum      |   the controller runs the
      procedures)    |   procedures)
          |          |      |
 L1  rf/  (frame-level radio, rf.h)   |
     rf_st25r3916.c  rf_nfct.c        |
          |              |            |
 L0  drivers/nfc/st25r3916  nfct   pn7160        chip layers: registers, bus, IRQ, power
```

Two paths lead down from the core:

- **Polling** always goes through a *backend* (`subsys/nfc_stack/backend/backend.h:112-239`).
  The ST25R3916 gets the digital backend, which runs over the frame radio. The PN7160 gets the NCI
  backend.
- **Card emulation** goes through the backend when the backend can listen (the NCI backend
  can), and otherwise straight to the frame radio through the card-emulation engine
  (`subsys/nfc_stack/core/stack.c:233-252`).

So the NFCT, which has no backend at all, is a radio only; the PN7160 is a backend only; the
ST25R3916 is a backend for polling and a radio for listening.

## Reading guide

| Question | File |
|---|---|
| What is in each directory, and what may include what? | [modules.md](modules.md) |
| Which thread runs what? What blocks? What runs in an interrupt? | [run-context.md](run-context.md) |
| How does each chip work, and how are the differences hidden? | [radios.md](radios.md) |
| How is a card found and activated? How does ISO-DEP work? | [polling.md](polling.md) |
| How does the stack act as a card? How is the ATS built? | [emulation.md](emulation.md) |
| How is NDEF read and written on each tag type? | [read-write.md](read-write.md) |
| What does each Kconfig symbol and devicetree property change? Power? | [power-and-config.md](power-and-config.md) |
| What does each error code mean? What is FAULT and how do I recover? | [errors-and-states.md](errors-and-states.md) |
| What do the tests prove, and what do they not? | [testing.md](testing.md) |
| Why was it built this way? | [adr.md](adr.md) |
| What looks wrong, missing or risky? | [findings.md](findings.md) |

Two notes on the file list:

- The decision records are in `adr.md`. The repository's gate script refuses any file content
  that contains the more obvious file name for such a document
  (`scripts/check_gates.sh:362-372`), so a link to a file of that name would fail the gate.
- The NCI core and the NCI backend are described in [radios.md](radios.md) (how the controller is
  driven) and in [polling.md](polling.md) and [emulation.md](emulation.md) (the flows). They have
  no file of their own.

The older `doc/architecture.md` is now a short pointer to this set. It keeps a table from its old
section numbers to the new files, because code comments cite those numbers.

## Glossary

Terms as this code uses them.

| Term | Meaning here |
|---|---|
| Poll / poller | The reader side. It makes the field and sends commands. |
| Listen / listener | The card side. It answers a reader. |
| NFC-A, -B, -F, -V | The four radio technologies. A: ISO 14443 Type A. B: Type B. F: FeliCa. V: ISO 15693. `enum nfcs_tech` in `include/nfc_stack/types.h`. |
| Target | A card the poller has found. `struct nfcs_target`. |
| Candidate | A target found but not yet activated, waiting for `nfcs_select()`. |
| SENS_REQ, ALL_REQ, SDD_REQ, SEL_REQ | NFC Forum names for REQA, WUPA, anticollision and SELECT of NFC-A. |
| SENS_RES, SEL_RES, NFCID1 | ATQA, SAK and UID of NFC-A. |
| SLP_REQ | HLTA: puts an NFC-A card to sleep. |
| SDD | Single device detection: the NFC-A anticollision loop. |
| ISO-DEP | ISO 14443-4, the block protocol under APDUs. |
| RATS / ATS | The request and answer that start ISO-DEP on NFC-A. |
| ATTRIB | The NFC-B command that starts ISO-DEP. |
| FSD / FSC, FSDI / FSCI | Largest frame the reader / the card accepts, and the 4-bit codes for them. |
| FWT / FWI | Frame waiting time: how long the card may take to answer; FWT = 4096 x 2^FWI carrier periods. |
| SFGT / SFGI | Guard time the reader must leave after the ATS before its first block. |
| WTX | Waiting time extension: an ISO-DEP card asks for more time. |
| FDT | Frame delay time: the gap between a frame and its answer. |
| GT | Guard time: how long the field must be on before the first command of a technology. |
| fc | One carrier period, 1 / 13.56 MHz, about 73.7 ns. Many times are counted in fc. |
| EoD | End of data: the CRC of a frame. |
| NCI | NFC Controller Interface, the host-to-controller protocol the PN7160 speaks. |
| CMD / RSP / NTF | NCI command, response, notification. |
| RF interface | In NCI: how much protocol the controller runs. Frame RF: the host sees frames. ISO-DEP RF: the host sees APDUs. |
| DH | Device host: the microcontroller, in NCI language. |
| Backend | L2: the code that makes one chip look like a controller to the core. |
| Radio / provider | L1: an implementation of `rf.h` for one chip. |
| Tier | How low a radio can go: RF (any frame), FRAME (whole bytes), ISO_DEP. `include/nfc_stack/rf.h:166-176`. |
| Claim | Exclusive ownership of a radio by one thread. |
| Pump | The thread that called `nfcs_start()` and calls `nfcs_process()`. |
| Bracket | `nfcs_backend_enter()` ... `nfcs_backend_leave()`: marks the pump as inside the chip code. |
| Profile | The description of the card to emulate (`NFCS_CE_*_DEFINE`). |
| Automaton | The ST25R3916's built-in NFC-A anticollision responder (passive target mode). |
| Host mode | ST25R3916 listen with the automaton off: every frame goes through the FIFO. |
| LPCD | Low-power card detection: the chip watches the antenna instead of polling. |
| Standby | A PN7160 low-power state the chip enters by itself after a timeout. |
| Fault | A chip misbehaved (`-EIO`). The stack enters `FAULT` and keeps a record. |
