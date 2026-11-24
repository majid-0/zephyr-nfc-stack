<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# zephyr-nfc-stack

A layered NFC stack for Zephyr: reader/writer and card emulation over a chip
backend, for the ST25R3916 and the PN7160.

**Status: an NFC-A reader for Type 2 tags and ISO-DEP (Type 4A) cards on
the ST25R3916, with NDEF read and write, an NDEF record codec and the
payloads of Text and URI records, tested on an emulated chip and in three
bench runs on an ST25R3916B (below): with Type 2 tags, and with ISO-DEP
and the Type 4 tag layer against an emulated card, not a physical
tag.** The
stack can be started, pumped and stopped. On the ST25R3916 and ST25R3916B
it polls for NFC-A cards, resolves collisions between up to four of them,
activates a Type 2 tag or an ISO-DEP card, reports it with its identifier,
and exchanges commands with it: one Type 2 command, or one whole command
message over ISO-DEP with chaining, waiting-time extension and error
recovery handled below. It reads and writes the NDEF message of a Type 2
tag and of a Type 4 tag, and a codec checks, walks and builds the records
of an NDEF message in a buffer, and reads and builds the payloads of Text
and URI records. The chip layer underneath talks to the chip over
SPI, checks its identity, serves its interrupts, implements Zephyr device
power management, switches the field on and off, and exchanges NFC-A frames
at 106 kbit/s. NFC-A cards of other kinds are found and left alone.

The tests run in QEMU on Cortex-M3 boards (`mps2/an385`, `qemu_cortex_m3`),
the chip layer against an emulated chip written from the same datasheets.

**What has run on hardware.** Three bench runs, all on 2026-11-17, on the
same board: an nRF54LM20 DK (`nrf54lm20dk/nrf54lm20b/cpuapp`) with an
ST25R3916B (IC type 06h, revision 1) on ST's antenna board MB1749-B, VDD 5 V,
VDD_IO 3.3 V, SPI at 2 MHz. The tags were an NTAG213 card and an ST25TN01K
sticker, both NFC Forum Type 2 with a double-size NFCID1. Seen in the first
run, at commit 60949db:

- `tests/hw/st25r3916_check`, runs 1 to 4 of its README (nothing on the
  antenna, each tag alone, both stacked), each ran to `complete`. Run 1,
  with nothing on air, skipped steps 7, 7b and 8 and the sweep's other rows, as the
  application does then; runs 2 to 4 (a tag on the antenna) made 50 of 50
  selections through two cascade levels and the whole of step 9b, the
  receiver sweep and the mask scan (about 30 s).
- `samples/tag_scan` ran 12 minutes, found and read both tags (140 READ
  commands), with no error and no restart.
- `samples/ndef_rw` read a 131-byte NDEF message (a Text record, a URI
  record, a Text record) from the NTAG213. In its write build it wrote its
  61-byte message to the ST25TN01K and read it back equal, and a phone then
  read the three records.
- Main stack never used, of 4096 bytes: 3048 in `tag_scan`; in `ndef_rw`
  2976 in the read build and 2936 in the write build.

Seen in the second run, at commit 3dae432, with the samples in their
default build (ISO-DEP on):

- With the NTAG213 and the ST25TN01K side by side and both lying still,
  `samples/tag_scan` reported the ST25TN01K 155 times in about six minutes,
  every read complete and equal, no error counted, and the NTAG213 once
  per placement. An explanation, not seen: the backend of that commit
  forgot the weaker tag in polls in which the chip reported no collision;
  another, that the tag missed whole polls, is not excluded. The poll that
  goes on after each tag (below) follows from this run.
- `tests/hw/st25r3916_check` with the two tags side by side: the chip
  reported collisions at a later bit than the first one in which the two
  answers differ, both inside the 32 identifier bits and in the check byte,
  at its reset collision level (the facts on collisions below come from
  this run).
- `samples/ndef_rw` read the NTAG213 as in the first run.
- ISO-DEP and the Type 4 tag layer ran against an NFC-A listener emulated
  by the DK's own nRF54 NFCT peripheral, not a physical tag: it was found
  as ISO-DEP, a 46-byte message was read, 61 bytes were written and read
  back equal, and a phone read the result. No waiting-time extension,
  R-block or retransmission occurred in those exchanges.

Seen in the third run, at commit 98b8251, which has the poll that goes on
after each tag (below) but not the Type 2 sector selection added after it,
with the samples in their default build:

- With the NTAG213 and the ST25TN01K side by side, `samples/tag_scan`
  reported each tag once at each of two placements, and neither again
  while they lay still for about three and four and a half minutes; at the
  second placement it reported the NTAG213 twice within 0.75 s as the tags
  were put down. Stacked, it reported each tag once at each of two
  placements, and neither again while they lay. Every read was complete
  and equal, no error was counted and the stack did not restart.
- In its debug build, with the two tags side by side, the poll sent an
  SDD_REQ after a collision, with the split byte, at the first bit in which
  the two identifiers differ; the tag whose bit was sent answered the rest
  of its identifier and was selected. It sent SEL_REQ after a collision
  first reported in the check byte, and found the second tag in a later
  round of polls whose first anticollision answer came back clean. The
  ST25TN01K alone was reported once in about 70 s and forgotten only when
  it was lifted. The debug output dropped thousands of messages, so it
  does not show every poll.
- `tests/hw/st25r3916_check` with the two tags side by side ran to
  `complete`. Step 7 got the NTAG213's answer with no collision, 10 of 10,
  so step 7b was skipped; its option groups were off.
- ISO-DEP and the Type 4 tag layer ran again against the emulated
  listener: `samples/tag_scan` reported it as an ISO-DEP target, and
  `samples/ndef_rw` read a 46-byte message, wrote 61 bytes and read them
  back equal.
- Against Type 2 tags emulated by the same peripheral, `samples/ndef_rw`
  read a tag whose capability container grants no write access and
  refused the write with `-EACCES` without sending a WRITE; it wrote its
  61-byte message to a writable one and read it back equal.

**What has not run on hardware**: a physical Type 4 tag; ISO-DEP's error
recovery (waiting-time extensions, R-blocks, retransmission); a card
resolved twice in one poll; the
check application's three option groups and its corrected step 7b; a tag
above 1 KB and the Type 2 sector selection; a physical locked or read-only
tag, and a tag that refuses a WRITE; a tag at a distance; two tags of
similar strength; Zephyr's device PM (`CONFIG_PM_DEVICE`, runtime PM),
though the chip layer's suspend and resume ran, called directly by the
check application; the ST25R3916 (without B); the PN7160.

## How it runs

- **No thread of its own.** The stack runs in whichever thread calls
  `nfcs_process()`. All other calls come from that thread, except
  `nfcs_stop()`, which may come from any thread.
- **No allocation at run time.** A stack is one static object, defined with
  `NFCS_STACK_DT_DEFINE()` on the devicetree node of its radio. Buffers
  belong to the caller and are borrowed for the call.
- **One macro for every radio.** `NFCS_STACK_DT_DEFINE()` names no chip. A
  backend and a radio of `rf.h` each register for a node under a name made
  from the node's devicetree ordinal; the stack is put on the backend when
  the build has one for the node (it polls), otherwise on the node's radio
  (it emulates a card). Today the ST25R3916 nodes have a backend (the
  digital backend; they have a radio too, so a stack on them polls; built
  with `CONFIG_NFC_STACK_DIGITAL=n` they have their radio only, and a stack
  on them emulates a card, NFC-A, `tests/integration/st25r_ce/`), the
  PN7160 nodes have a backend (the NCI backend, `backend/nci_dt.c`), and
  NFCT nodes have a radio (a stack on them emulates a card).
  `tests/integration/three_radios/` runs one stack on each in one image.
  Card emulation is tested against the scripted fake radio and, for a
  Type 2 tag, on the NFCT radio over the peripheral model, and for a Type 2
  and a Type 4 tag on the ST25R3916B radio over its emulator; it has not run
  on hardware.
- **One meaning per error code.** The table is at the top of
  `include/nfc_stack/stack.h`.

```c
/* The chip's devicetree node names the backend the stack runs on. */
NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfc));

static const struct nfcs_discovery_cfg cfg = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
};

nfcs_start(&stack, &cfg);

while (nfcs_process(&stack, &event, K_FOREVER) == 0) {
	/* event.type == NFCS_EVT_TARGET_FOUND */
	nfcs_rw_exchange(&stack, &xfer);
	nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP);
}
```

To tell a card family from another, `nfcs_target_nfca(event.target)` gives
an NFC-A target's SENS_RES (two bytes, as on air) and SEL_RES, and
`nfcs_target_iso_dep(event.target)` the RATS Response of an ISO-DEP target
from its format byte T0 on (NULL when ISO-DEP is not running). Both are read
only and live as long as the target; both backends fill them at
activation, the digital backend from its collision resolution and RATS, the
NCI backend from RF_INTF_ACTIVATED_NTF (NCI 2.0 Tables 68 and 95).

For a trace or a session runner of the application's own (`stack.h`):
`nfcs_set_frame_tap()` hands every frame of a polling session to a callback
in the pump thread, in order. On the digital backend that is every frame
the radio carries, detection and activation included; on the NCI backend
each data message to the target and its answer (detection and activation
run inside the controller). `nfcs_set_event_cb()` hands each event
`nfcs_process()` returns to a callback just before the call returns. Both
are set while the stack is stopped; `tests/backend/direct_digital/` and
`tests/backend/direct_nci/` check the tap against the emulated chips.
`nfcs_rw_reactivate()` wakes an NFC-A target that stopped answering after an
error, in the same field and without a new discovery (the digital backend
with ALL_REQ and a selection by its NFCID1, after S(DESELECT) and with RATS
for ISO-DEP; the NCI backend with Sleep Mode and RF_DISCOVER_SELECT_CMD);
`nfcs_rw_release()` with `NFCS_RELEASE_FIELD_RESET` switches the field off
for tFIELD_OFF so every card starts from power-off. `nfcs_rw_t3t_poll()`
sends a SENSF_REQ for a System Code while a Type 3 target is active and
returns the SENSF_RES Responses (the digital backend sees the first answer of
a request only; on the NCI backend it is RF_T3T_POLLING_CMD, which reports
every card). The NCI backend now also polls NFC-F for a Type 3 tag on the
Frame RF Interface.

Card emulation (`include/nfc_stack/ce.h`): on a radio (NFC-A), a Type 2 tag the
stack answers from a memory image, a Type 4 tag (Type 4A: RATS, ISO-DEP and
the NDEF Tag Application with one NDEF file, mapping 2.0, short length
fields) the stack answers from a message buffer, or a handler that gets
every frame after activation. On the PN7160 (any NCI controller, through
the NCI backend's listen side over the ISO-DEP RF Interface) the same Type 4
tag profile, on NFC-A and NFC-B: the controller runs ISO-DEP, the stack the
NDEF Tag Application. It runs inside `nfcs_process()` of the thread that started it:

```c
NFCS_STACK_DT_DEFINE(card, DT_NODELABEL(nfc_card));
NFCS_CE_T2T_DEFINE(tag, &id, mem, sizeof(mem), false);

const struct nfcs_discovery_cfg cfg = {.listen = &tag};

nfcs_start(&card, &cfg);
while (nfcs_process(&card, &event, K_FOREVER) == 0) {
	/* NFCS_EVT_FIELD, NFCS_EVT_CE_ACTIVATED, NFCS_EVT_CE_DEACTIVATED, or
	 * NFCS_EVT_CE_NDEF_WRITTEN when a reader wrote a Type 4 tag's message */
}
```

Not built yet: Type 4B on a radio and the extended length fields and mapping 3.0 of a
Type 4 tag, S(WTX) from the card (never needed: every answer is built at
once), bit rates above 106 kbit/s (a PPS for them is ignored), NFC-B on a
radio, NFC-F and NFC-V emulation, a thread of the stack's own for emulation, a
Type 2 tag or a frame handler on an NCI controller (the PN7160 offers the
host ISO-DEP only), field events from an NCI controller. Card emulation on
the PN7160 has run on the emulated chip only. Lock Control and Memory Control TLVs of an emulated
Type 2 image are not read (`ce.h`).

## What is here

| Path | Contents |
|---|---|
| `include/nfc_stack/stack.h` | Stack instance, discovery, events, start/stop/process |
| `include/nfc_stack/rw.h` | Reader/writer calls on the active target |
| `include/nfc_stack/xfer.h` | One command to a tag and its answer |
| `include/nfc_stack/ndef.h` | The NDEF record codec: check and walk the records of a message, build one record by record |
| `include/nfc_stack/ndef_wkt.h` | The payloads of the well-known Text and URI records: read their fields, build one |
| `include/nfc_stack/ce.h` | Card emulation, NFC-A: a Type 2 tag profile answered from a memory image, a Type 4A tag profile answered from an NDEF message buffer, a frame handler profile, and the listen rules the stack applies |
| `subsys/nfc_stack/ce/ce_engine.c` | The listen engine behind `ce.h`: claims the radio, presents the identity, answers frames inside `nfcs_process()` within the radio's reply time, applies SLP_REQ and the idle and sleep rules after activation |
| `subsys/nfc_stack/core/listen_be.c` | Card emulation on a backend whose controller answers the reader itself (the NCI backend): a Type 4 tag profile served by the NDEF Tag Application, one command APDU and its response at a time inside `nfcs_process()` |
| `subsys/nfc_stack/ce/` | The emulated Type 2 tag (`ce_t2t.c`): READ, WRITE, SECTOR SELECT, ACK and NACK, static and default dynamic lock bits, from Type 2 Tag Operation 1.1. The emulated Type 4A tag: listen-side ISO-DEP (`ce_isodep.c`: RATS and the ATS sized from the radio's limits, PPS, chaining both ways, R-blocks, DID, S(DESELECT)) and the NDEF Tag Application over it (`ce_t4t.c`: SELECT, ReadBinary, UpdateBinary, the CC built by the stack, NLEN, status words) |
| `tests/ce/` | Tests of card emulation against the scripted fake radio: the Type 2 rules command by command, a reader (the stack's own Type 2 tag layer) writing and reading the emulated tag end to end, every listen state and radio error, the frame handler, stops during a wait, from the pump and from another thread, `NFCS_STACK_DT_DEFINE()` on nodes with a radio, a backend, both and neither, and a build without `CONFIG_NFC_STACK_CE`; for the Type 4 tag, a reader written in the test from the poll side of Digital 2.3 (`t4t_poller.c`) drives RATS, PPS, every block rule, DID, S(DESELECT), refusals, a vanishing reader and a stop mid-chain, and carries the stack's own Type 4 tag layer (`subsys/nfc_stack/tag/t4t.c`) reading and writing the emulated tag end to end; builds with small buffers and without `CONFIG_NFC_STACK_CE_T4T` |
| `include/nfc_stack/rf.h` | Frame-level access to one radio: capability queries, claim and release, mode, field, one frame and its answer, low-power card detection, listening with an identity per technology, abort |
| `subsys/nfc_stack/rf/` | The dispatch layer behind `rf.h` (`rf.c`): owner thread, state, frame options and capabilities checked before a radio provider is called; the internal provider interface (`rf_provider.h`); the radio provider for the ST25R3916 and ST25R3916B (`rf_st25r3916.c`), poll NFC-A and NFC-B at 106 kbit/s, NFC-F at 212 and 424 kbit/s and NFC-V over the chip layer |
| `subsys/nfc_stack/backend/digital/activity_nfcv.*` | NFC-V poll on the host over any radio of `rf.h` that polls NFC-V at the RF tier (`CONFIG_NFC_STACK_POLL_V`, off by default): INVENTORY_REQ and INVENTORY_RES, the NFC-V Technology Detection and Collision Resolution of Activity 2.3, and the Type 5 exchange function with the resends of Digital Protocol 2.3 section 18.6. Not yet called by a backend |
| `subsys/nfc_stack/backend/backend.h` | The internal interface a chip backend implements |
| `subsys/nfc_stack/backend/digital/`, `subsys/nfc_stack/backend/digital_dt.c` | The host provider, over any radio of `rf.h` that polls NFC-A at the RF tier (`digital_dt.c` defines one per enabled ST25R3916 node): NFC-A discovery, collision resolution, activation, Type 2 exchange and ISO-DEP for Type 4A cards on the host; NFC-A, the activities and the Type 2 exchange from NFC Forum Digital Protocol 2.3 and Activity 2.3, ISO-DEP from Digital Protocol 2.3 with Activity 2.3 for its activation and release |
| `subsys/nfc_stack/backend/digital/` | The backend for the ST25R3916: NFC-A discovery, collision resolution, activation, Type 2 exchange and ISO-DEP for Type 4A cards on the host; NFC-A, the activities and the Type 2 exchange from NFC Forum Digital Protocol 2.3 and Activity 2.3, ISO-DEP from Digital Protocol 2.3 with Activity 2.3 for its activation and release |
| `subsys/nfc_stack/backend/digital/{digital,activity}_nfc{b,f}.*` | NFC-B and NFC-F poll on the host over `rf.h` (`CONFIG_NFC_STACK_POLL_B`, `CONFIG_NFC_STACK_POLL_F`): the commands as bytes (ALLB_REQ, SENSB_REQ, SLOT_MARKER, SLPB_REQ, ATTRIB; SENSF_REQ) and Technology Detection, Collision Resolution and Type 4B activation, from Digital Protocol 2.3 chapters 7, 8 and 15 and Activity 2.3 section 9. Building blocks: no backend calls them yet. One answer per SENSF_REQ is seen (the earliest slot) |
| `subsys/nfc_stack/tag/` | Tag layers. `t2t`: the NDEF message of an NFC Forum Type 2 tag, detect, its length, read whole or a byte range of it, and write, from Type 2 Tag Operation 1.1 |
| `subsys/nfc_stack/tag/t4t.c` | The NDEF message of an NFC Forum Type 4 tag, mapping version 2.x: detect, its length, read whole or a byte range of it, and write, from Type 4 Tag Operation 3.0 |
| `subsys/nfc_stack/tag/t5t.c` | The NDEF message of an NFC Forum Type 5 tag, mapping version 1.x: detect, read and write over the exchange function, from Type 5 Tag 1.0 with Digital Protocol 2.3 chapter 9 and ISO/IEC 15693-3:2019; called by the public NDEF calls for an NFC-V target (below) |
| `subsys/nfc_stack/core/` | Discovery pump, stop protocol, reader/writer path, argument checks |
| `subsys/nfc_stack/ndef/` | The NDEF record codec (`ndef.c`), from NFC Forum NDEF 1.0 and RTD 1.0, and the Text and URI payloads (`wkt.c`), from NFC Forum Text RTD 1.0 and URI RTD 1.0 with RFC 3629 for UTF-8. It needs no tag, backend or chip |
| `drivers/nfc/nfct/` | The NFCT peripheral of the nRF54 series as an NFC-A listener at 106 kbit/s (`CONFIG_NFC_STACK_NFCT`): the chip layer (`nfct.c`, public header `include/nfc_stack/drivers/nfct.h`), its one way to the registers (`nfct_hw.h`) with the SoC's peripheral behind it (`nfct_hw_soc.c`) or a model of the peripheral for the qemu boards (`nfct_model.c`, `CONFIG_NFC_STACK_NFCT_MODEL`) |
| `subsys/nfc_stack/rf/rf_nfct.c` | The NFCT radio behind `rf.h`: listen, NFC-A, 106 kbit/s, one radio per enabled `nordic,nrf-nfct-v2` or `nordic,nrf-nfct` node |
| `dts/bindings/nfc/` | Devicetree bindings: `st,st25r3916`, `st,st25r3916b`, and `nxp,pn7160` on I2C or SPI |
| `subsys/nfc_stack/nci/` | The chip-independent NCI 2.0 core (`nci.h`, internal): packets, segmentation and reassembly, a command and its response, notifications, data messages on the Static RF Connection with credits, CORE_RESET and CORE_INIT, abort. It names no chip; a chip part supplies the transport, the hard reset, its own initialisation steps and its time bounds. `nci_emul.*` is an emulated NCI 2.0 controller for tests, which a chip part extends with its own personality |
| `subsys/nfc_stack/nci/nci_backend.*`, `subsys/nfc_stack/backend/nci_dt.c` | The backend for an NCI controller (`CONFIG_NFC_STACK_NCI_BACKEND`): NFC-A poll, a Type 2 tag on the Frame RF Interface and an ISO-DEP card on the ISO-DEP RF Interface, release with sleep or drop, the ISO-DEP presence check, abort and stop, over the NCI core; and its listen side: host card emulation of an ISO-DEP card on NFC-A and NFC-B over the ISO-DEP RF Interface, its configuration read and written only where it differs, the listen routing the controller announces. It names no chip; what differs between controllers comes from the chip part's description. `nci_dt.c` defines one for every enabled `nxp,pn7160` node, named as the digital backend names its own, for `NFCS_STACK_DEFINE()` |
| `drivers/nfc/pn7160/` | The PN7160 and PN7161 chip part under the NCI core: I2C and SPI transports (a packet the chip refuses is reported to the core, which sends it again with the chip's count and delay), the IRQ, VEN and DWL_REQ pins, the proprietary activation, the clock and supply configuration (read and compared, written only when it differs), the chip's own notifications in the log, device power management, and the PN7160's emulated controller on Zephyr's emulated I2C and SPI buses and GPIO pins (`pn7160_emul.*`). `include/nfc_stack/drivers/pn7160.h` gives the model and firmware the chip reported |
| `drivers/nfc/skelfe/`, `drivers/nfc/skelnci/`, `include/nfc_stack/drivers/skelfe.h`, `subsys/nfc_stack/rf/rf_skelfe.c`, `dts/bindings/nfc/vnd,skel*.yaml` | The two skeleton chips a port starts from (`doc/porting.md`): `skelfe`, an invented front end on SPI with its radio provider (poll NFC-A at the RF tier), and `skelnci`, an invented NCI controller on I2C under the NCI core; each with an emulated chip. Built only for `vnd,skelfe` and `vnd,skelnci` nodes, which only their tests have |
| `drivers/nfc/st25r3916/` | ST25R3916 and ST25R3916B chip layer: register map, SPI frames, identity check, interrupt service, bring-up and power management, field and NFC-A frames as a reader, caller-parity frames included, NFC-B, NFC-F and NFC-V reader frames (`st25r3916_poll.c`; NFC-V through the chip's Sub-carrier stream mode, coded and decoded on the host, not yet run on a chip), and an emulated chip for tests with NFC-B, NFC-F and NFC-V card models (`st25r3916_emul_bfv.*`) |
| `tests/support/` | A scripted chip backend, a scripted exchange function, a model of an NFC-A card written from the listener's side of the specifications, and a log backend that keeps the last messages so that a test can check what a component logged (`log_capture.*`); `emul_buses.dtsi` adds Zephyr's emulated SPI and GPIO controllers to `mps2/an385` for the emulated chip |
| `include/nfc_stack/test/card_model.h`, `subsys/nfc_stack/test/` | Test support for applications (`CONFIG_NFC_STACK_TEST_CARD_MODEL`): an NFC-A card, a Type 2 memory image, the application's frame function or an ISO-DEP card with the application's APDU function (a ready-made Type 4 tag among them), placed on the antenna of the emulated ST25R3916 or the emulated PN7160 at run time, with faults and counts; its README says how to use it |
| `tests/card_model/`, `tests/integration/card_model/` | The card model frame by frame, and NDEF read and write from the public API on modelled Type 2 and Type 4 tags through both emulated chips |
| `tests/core/` | Unit tests of the core; they run in QEMU |
| `tests/ndef/` | Tests of the NDEF record codec, written from NDEF 1.0 and RTD 1.0 with their own record writer, in QEMU |
| `tests/ndef_wkt/` | Tests of the Text and URI payload helpers, written blind from `ndef_wkt.h` and the documents (Text RTD 1.0, URI RTD 1.0, RFC 3629 section 4) with payloads written by hand, in QEMU |
| `tests/drivers/st25r3916/` | Tests of the chip layer against the emulated chip, on `mps2/an385` in QEMU: without device PM, with it, with runtime PM, and at a 100 Hz system tick; NFC-B, NFC-F and NFC-V frames against modelled cards (`test_poll_bfv.c`) |
| `tests/rf/conformance/` | The conformance suite every radio provider runs, as a library, and its run against a fake provider in five poses |
| `tests/rf/st25r3916/` | The conformance suite against the ST25R3916 provider on the emulated chip (`mps2/an385`, without device PM, with it, with runtime PM), with scripted NFC-A cards and NFC-B, NFC-F and NFC-V card models as its far end, and the provider's own cases: real cards activated and read through it, two cards and the split anticollision frame, the wait and mask handed to the chip, the one-user rule with the digital backend |
| `tests/drivers/nfct/` | Tests of the NFCT chip layer against the peripheral model on `mps2/an385`: every event and error path, without device PM, with it and with runtime PM, and a build with the chip layer off |
| `tests/rf/nfct/` | The conformance suite of `rf.h` (`tests/rf/conformance/lib`) against the NFCT radio, the model as the far end, on `mps2/an385`; only the listen cases apply |
| `tests/backend/digital/` | Tests of that backend through the ST25R3916 radio, the real chip layer and the emulated chip, with one to five modelled cards on the antenna: Type 2 tags, and Type 4A cards modelled from the listener's side of the specification (`tests/support/isodep_card.c`) |
| `tests/backend/digital_fake/` | The same backend over the fake radio provider in a build with no chip layer: a Type 2 tag played frame by frame, activated and read through the stack, the frames read back as `rf.h` carried them, direct claims kept out while the stack runs |
| `tests/backend/digital/` | Tests of that backend through the real chip layer and the emulated chip, with one to five modelled cards on the antenna: Type 2 tags, and Type 4A cards modelled from the listener's side of the specification (`tests/support/isodep_card.c`) |
| `tests/backend/nfcv/` | The NFC-V poll over `rf.h` (`activity_nfcv.*`, `CONFIG_NFC_STACK_POLL_V`) on the ST25R3916B radio of the emulated chip with modelled NFC-V tags (`tests/support/nfcv_tag.*`): INVENTORY_REQ and INVENTORY_RES, detection, collision resolution over 1 and 16 slots, the exchange's resends, and the Type 5 tag layer reading and writing through it; and the NFC-B and NFC-F activities over the same radio with the card models of `tests/backend/nfcbf/` (`src/test_bf_emul.c`): NFC-B detection, two cards resolved, ATTRIB; NFC-F detection and resolution at 212 and 424 kbit/s |
| `tests/backend/nfcbf/` | The NFC-B and NFC-F poll activities against a radio whose far end is modelled NFC-B and NFC-F cards written from the Listener side (`tests/support/bf_field.c`, `nfcb_card.c`, `nfcf_card.c`), in QEMU |
| `tests/backend/direct_digital/` | The direct-use calls of `stack.h` and `rw.h` through the stack on the digital backend over the emulated ST25R3916B with modelled cards: the frame tap checked frame by frame against the emulated chip's air log, the event listener; a silent Type 2 card and a failed ISO-DEP session woken in place with no field cycle and no new discovery, a card that left released, the field reset's timing; Type 3 polling of a modelled NFC-F card holding two systems |
| `tests/backend/direct_nci/` | The same calls through the stack on the NCI backend over the emulated PN7160 with the tag models of `tests/support/nci_rf_tags.c`: the frame tap on the Frame and the ISO-DEP RF Interface, a damaged and a missing answer; reactivation through Sleep Mode and RF_DISCOVER_SELECT_CMD, the field reset in RFST_IDLE; NFC-F discovery of a Type 3 tag, its exchanges without LEN and RF_T3T_POLLING_CMD with a card holding two systems and with two cards |
| `tests/integration/bfv_poll/` | The stack on the digital backend over the emulated ST25R3916B finds NFC-B (Type 4B, after ATTRIB), NFC-F (Type 3) and NFC-V (Type 5) targets, and reads and writes a Type 5 tag's NDEF message through the public calls |
| `tests/tag/t2t/` | Tests of the Type 2 tag layer against a model of a tag's memory (`tests/support/t2t_tag.c`), with no chip |
| `tests/tag/t4t/` | Tests of the Type 4 tag layer against a model of a tag's files at command level (`tests/support/t4t_tag.c`) |
| `tests/integration/t2t_ndef/` | The public NDEF calls through core, tag layer, backend and chip layer to the emulated chip, with a modelled NFC-A card whose memory is the Type 2 tag model: read, write and read back, two tags, refusals, a tag removed in mid-call, a chip failure and the recovery, a stop from another thread |
| `tests/integration/pn7160_ce/` | Card emulation from the public API down to the emulated PN7160: a Type 4 tag profile read (NDEF detection and read procedures) and written (the update procedure, `NFCS_EVT_CE_NDEF_WRITTEN`) by a remote reader of the emulated controller's RF side on NFC-A and NFC-B, a command too long, a stop in session, refusals, and builds without the Type 4 tag and without card emulation |
| `tests/integration/t4t_ndef/` | The same for Type 4 tags: the public NDEF calls through core, Type 4 tag layer, ISO-DEP in the digital backend and the chip layer to the emulated chip, with a modelled Type 4A card whose application is the Type 4 tag model (joined by `tests/support/t4t_isodep_app.c`): read and write in one piece and in several, an empty tag, a read-only tag, a message too long for the file, waiting-time extensions during a write, chaining both ways, a card that stops answering in mid-read and the recovery after release, wrong capability containers, a stop from another thread |
| `tests/hw/st25r3916_check/` | An application for a real board: it brings the chip up, sends REQA, an anticollision frame and a select, and prints every result; its last step repeats a short exchange with one card under every documented receiver setting the datasheets print for it (63 rows by default on either chip; with the board-specific options up to 73 on the ST25R3916B and 68 on the ST25R3916; then 13 mask receive times) and prints one table, to find on the bench which settings the antenna needs. Its README says how to run it. It also runs on `mps2/an385` in QEMU against the emulated chip with one scripted card |
| `tests/hw/nfct_check/` | An application for an nRF54LM20 DK: it listens as an NFC-A Type 2 platform device, prints every event and answers READ from a small Type 2 image with an empty NDEF message. Built only; its README says how to run it |
| `samples/tag_scan/` | An application on the stack's API for a real board: it finds NFC-A tags, prints each identifier, technology, protocol and `max_xfer`, reads blocks 0 to 15 of a Type 2 tag, reports an ISO-DEP target without sending it anything, releases each and counts every error. Its README says how to run it, with a section for Type 4 cards, and what to send back. On `mps2/an385` in QEMU no card answers, so only start-up and empty polls are exercised there, with and without ISO-DEP; on a board it has found and read two Type 2 tags and an emulated one, and reported an emulated ISO-DEP card (above) |
| `samples/ndef_rw/` | An application for a real board: it reads the NDEF message of each Type 2 tag and each Type 4 tag and prints it, as bytes and record by record through the NDEF codec, with the fields of each Text and URI record; with a build option it writes a small message of three records (a Text, a URI and an external type record), built with the codec, and reads it back. Its README gives the bench procedure for both kinds of tag. As with `tag_scan`, only start-up and empty polls run on `mps2/an385` in QEMU |
| `tests/nci/` | Tests of the NCI core on stub chip parts with no bus: one with no vendor steps (the core suite), one whose vendor steps and notification hook the tests control (the downward interface), one whose transport is not ready; and tests of the emulated NCI controller alone. On `mps2/an385` in QEMU: at the default tick, at a 100 Hz tick, and with the smallest receive ring |
| `tests/rf/skelfe/`, `tests/drivers/skelnci/` | The skeleton chips' suites on their emulated chips in QEMU on `mps2/an385`: the `rf.h` conformance suite on `skelfe` without device PM, with it and with runtime PM; the NCI core suite on two `skelnci` chips and the backend conformance cases on a third, without device PM and with it |
| `tests/drivers/pn7160/` | Tests of the PN7160 chip part on the emulated chip over I2C and SPI, with the core's suite run again on both real transports, on `mps2/an385` in QEMU: without device PM, with it, with runtime PM, with the clock write option and at a 100 Hz tick; and two builds with one bus only |
| `tests/nci_backend/` | The NCI backend's ops against the emulated PN7160 and the RF side of the emulated NCI controller (`subsys/nfc_stack/nci/nci_emul_rf.*`, remote NFC-A targets built on the tag models through `tests/support/nci_rf_tags.*`): a set of backend conformance cases written against a small description of the backend and its field (`src/conformance.h`, so that another backend can run the same file), and the NCI cases: the commands sent, release, link loss, a failed sleep, interface errors, the ISO-DEP budget, the sleep list, a reset by the controller. In QEMU on `mps2/an385` |
| `tests/integration/pn7160_ndef/` | The public calls (start, process, NDEF read and write, exchange, presence, release, stop) through core, tag layers and the NCI backend to the emulated PN7160, with a Type 2 tag and a Type 4 tag: read, write and read back, two tags at once, a tag that leaves in mid-call, a stop from another thread. In QEMU on `mps2/an385`, also at a 100 Hz tick |
| `tests/build/three_radios/` | Builds three stacks defined with `NFCS_STACK_DT_DEFINE()` at once on `mps2/an385`: on an emulated ST25R3916B, an emulated PN7160 and the NFCT model (`tests/support/three_radios.dtsi`); the link fails when one of the two backends or the NFCT radio is missing |
| `tests/integration/three_radios/` | The same three stacks run in one image: the ST25R3916B and PN7160 stacks each find a Type 2 tag in their emulated chip's field while the NFCT stack emulates a Type 2 tag that the NFCT model, as the reader, activates and reads; a stack on the NFCT radio refuses to poll |
| `tests/build/pn7160/` | Builds the NCI core and the PN7160 chip part on `mps2/an385` with a node on an emulated I2C bus and one on the emulated SPI bus, one bus at a time, with device PM, with the clock write option and with debug logging. It is only built: nothing answers on those buses |
| `scripts/check_headers.sh` | Checks that every file names its licence and its sources |
| `scripts/check_gates.sh` | Checks which part of the tree includes which, that nothing uses a heap, that every feature that can be switched off has a scenario without it, and that nothing cites a working document from outside the repository or names a change by its working label in a comment |
| `scripts/verify.sh` | Runs every check a change has to pass: the tests, the two scripts above, format and style |

Not implemented yet: every technology and bit rate besides NFC-A at
106 kbit/s; frames longer than the chip's FIFO; the
check for another reader's field before the field is switched on (Initial RF
Collision Avoidance), which NFC Forum Activity 2.3 requires; antenna and receiver tuning; on the PN7160 every
technology but NFC-A poll, the Type 2 error recovery of Digital Protocol 2.3
section 12.6, and firmware download; making a Type 2 tag read-only and formatting one; the contents of record types other than
Text and URI (Smart Poster and the others are not parsed or built);
card emulation on a stack that runs on a backend (`ce.h`).

## The NCI core and the PN7160 chip part

The PN7160 is an NCI 2.0 controller. Everything NCI defines without RF is
in a core every NCI chip shares (`subsys/nfc_stack/nci/`); the PN7160 part
(`drivers/nfc/pn7160/`) adds only what its data sheet and user manual add.
A node on I2C or SPI, with the IRQ and VEN pins (DWL_REQ when the board
wires it):

```dts
&i2c1 {
	pn7160: pn7160@28 {
		compatible = "nxp,pn7160";
		reg = <0x28>;
		irq-gpios = <&gpio0 4 GPIO_ACTIVE_HIGH>;
		ven-gpios = <&gpio0 5 GPIO_ACTIVE_HIGH>;
		dwl-req-gpios = <&gpio0 6 GPIO_ACTIVE_HIGH>;
	};
};
```

- **Initialisation** (`nfcs_nci_init()`): VEN low at least 10 us and high
  again with DWL_REQ low, 2.5 ms for the chip to boot, CORE_RESET_CMD and
  its notification, CORE_INIT_CMD, then NCI_PROPRIETARY_ACT_CMD. The model
  and firmware version come from CORE_RESET_NTF (`pn7160_version_get()`).
- **Configuration in EEPROM.** With `nxp,txldo-config` or `nxp,clock` on
  the node, the chip part reads the stored values and writes only those
  that differ, then resets and initialises the chip again. Each write is an
  EEPROM cycle and is logged as a warning. The clock values are only
  compared, and a difference logged, unless
  `CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG=y`: the octet order of the two
  PLL values on the wire is not confirmed on a chip yet.
- **Time bounds.** No document gives the chip's response times. The bounds
  in `pn7160_priv.h` (100 ms per response, 1000 ms for a configuration
  write, 5 s for a credit) are chosen and wait for a bench run. A
  controller that does not answer in time is `-EIO`.
- **Power.** Suspend drives VEN low (Hard Power Down, the chip's lowest
  state); the chip also stays there from boot until it is initialised, and
  resume leaves it there until the next start brings it up. The stack
  state sets the Standby mode, with CORE_SET_POWER_MODE_CMD (UM11495
  section 10.6.1) sent only when the mode changes: off while the stack
  polls, holds a target or serves a reader that activated the card, so
  the pauses of the poll loop do not put it in Standby (on the bench,
  firmware 12.50.05 missed or was slow to find a tag after Standby, 11 of
  36 rounds; 0 of 36 with Standby off; `doc/status.md`); on while it
  listens, where the RF level detector wakes it (section 10.6.2). Standby
  off costs the Idle current, typ. 4.55 mA instead of typ. 20 uA (data
  sheet Table 35), only during the session. The time before Standby,
  TO_BEFORE_STDBY_CFG (UM11495 Table 98), is the devicetree property
  `nxp,standby-timeout-ms` (default 1000), read at each initialisation and
  written only if it differs. At `nfcs_stop()` the device is given back
  through runtime PM: with `CONFIG_PM_DEVICE_RUNTIME` and
  `zephyr,pm-device-runtime-auto;` on the node (or
  `CONFIG_PM_DEVICE_RUNTIME_DEFAULT_ENABLE`, which nRF Connect SDK sets) it
  is suspended, VEN low, before the call returns; without runtime PM, or
  while another user holds a reference, VEN stays high and the stop sends
  Mode 0x01, Standby mode back on. The next start then skips the reset and
  initialisation, since a reset reboots the controller (UM11495 section
  6.1, Table 34); after VEN low it runs them. This start without a reset
  has run on the emulated chip only. No option chooses this.
  The first discovery after a resume starts from a full boot (about 50 ms
  from VEN high to RF_DISCOVER_CMD, its response about 4 ms later than in a
  warm start); no warm-up step is added: with Standby off such starts found
  the tag at the normal time on the bench (4 of 4).
- **SPI.** The SPI transport is built; it has run on the emulated chip
  only, never on a PN7160.

- **The backend** (`nci_backend.h`). Discovery is the controller's: the
  backend maps T2T to the Frame RF Interface and ISO-DEP to the ISO-DEP RF
  Interface, starts an NFC-A poll, and reads what the controller reports.
  Several targets come as candidates; one is selected. On the Frame RF
  Interface an answer carries a Status octet (a 4-bit ACK or NACK, a
  damaged frame); on the ISO-DEP RF Interface the controller runs ISO-DEP and
  the host sees APDUs. A release with `NFCS_RELEASE_SLEEP` sends SLP_REQ
  itself on the Frame RF Interface (the controller sends nothing there, NCI
  2.0 section 8.2.3.3, UM11495 section 5.5) and remembers the target's
  NFCID1, since the controller wakes every target again in its next
  discovery period. The stack is defined on the node as on any other:

```c
NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(pn7160));
```

Nothing of the NCI core, the backend or the PN7160 part has run on hardware.

## The ST25R3916 chip layer

A devicetree node on an SPI bus, with the chip's IRQ pin:

```dts
&spi1 {
	nfc: st25r3916b@0 {
		compatible = "st,st25r3916b";
		reg = <0>;
		spi-max-frequency = <5000000>;
		irq-gpios = <&gpio0 3 GPIO_ACTIVE_HIGH>;
		st,supply-mode = "3v3";
		st,strong-io-drive;
	};
};
```

- **The compatible says which chip is expected.** When the chip is powered
  the driver reads its identity register; if the bus does not answer or the
  other chip answers, the device is left not ready.
- **`st,supply-mode` is required**: `"3v3"` for a supply of 2.4 V to 3.6 V,
  `"5v"` above that. The chip starts in its 5 V mode and the driver sets the
  mode named here before it starts the regulators.
- **`st,strong-io-drive`** selects the stronger drive on the chip's outputs,
  which the datasheets recommend for an I/O supply below 3.3 V.
- **`spi-max-frequency`** can be up to 10 MHz when the I/O supply is 3.0 V or
  more. Below that the datasheets give read timing up to 5 MHz, and with
  almost no margin there (data valid up to 95 ns after the clock edge, read
  100 ns after it), so start lower on a 1.8 V board.
- **The IRQ pin needs an edge interrupt** on the GPIO controller it is wired
  to. On some SoCs not every port has one.
- The chip's MCU_CLK output is switched off. I2C is not supported.

### Power

The device's power states are the chip's operation modes: suspended is
Power-down (about 1 µA), active is Ready (oscillator and regulators on,
several mA). Going to Ready takes an oscillator start, a regulator adjustment
and, on the ST25R3916B, an RC calibration. The regulator adjustment switches
the chip's transmitter on for up to 5 ms, so each resume drives the antenna
briefly. Apart from that the field is on only while the chip layer was asked
to switch it on; a suspend switches it off.

- **Use runtime device PM** to keep the chip in Power-down whenever nothing
  uses it: enable `CONFIG_PM_DEVICE` and `CONFIG_PM_DEVICE_RUNTIME` and add
  `zephyr,pm-device-runtime-auto;` to the node. The chip is resumed while a
  runtime reference is held (`pm_device_runtime_get()`) and suspended when
  the last one is released.
- Without `CONFIG_PM_DEVICE`, or without runtime PM on the node, the chip is
  brought to Ready at boot and stays there until the application suspends it
  from a thread with `pm_device_action_run()`.
- **System-managed device PM does not suspend this device.** It calls from
  the idle thread, where the driver cannot wait for the chip; the driver
  answers `-ENOTSUP` and stays as it is.

Two waits in the bring-up use timeouts that the datasheets do not specify
(oscillator start and RC calibration); they are marked as chosen values in
`st25r3916_priv.h`. Measured on the bench (2026-11-17, the board above,
eight resumes over four runs): oscillator start 517 to 582 µs against a
timeout of 100 ms, Adjust regulators 1707 to 2010 µs and RC calibration
625 to 797 µs, each against 10016 µs. The timeouts stay as they are.

### Field and frames

The calls in `<nfc_stack/drivers/st25r3916.h>` are the chip layer's interface
for a chip backend; an application does not call them. They set the chip up
as an NFC-A reader at 106 kbit/s, switch the field on and off, and send one frame and return the answer: a standard
frame with or without CRC, the REQA and WUPA short frames, or a bit-oriented
anticollision frame, where a collision is reported with the position the chip
gives for it.

- **The chip layer knows the chip, not the protocol.** Command bytes, how
  long a card may take to answer, and how long the field must be on before
  the first frame come from the caller.
- **Antenna and receiver settings are what the chip holds after Set
  default.** The chip layer writes none of them. The datasheets give no
  values per technology; they depend on the antenna. Seen on the bench
  (2026-11-17, the board above): with these values both tags, each flat on
  the antenna, were received without error.
- **A frame fits the chip's FIFO**: 512 bytes each way, counting the two CRC
  bytes of an answer.
- **The chip is given four bit times more than the caller's wait for an
  answer.** The caller counts its wait to the first edge of the answer; the
  chip counts to the start of reception it detects, which with the reset
  setting comes at the earliest once the first four bits arrived clean
  (DS12484 and DS13541 Table 38). So the No-response timer is loaded with the
  wait plus 512 carrier periods, 4 x 128/fc at 106 kbit/s. The datasheets do
  not say whether the start bit is one of the four; if it is not, the chip
  detects the start 640 carrier periods after the first edge, and an answer
  whose first edge comes in up to the last 128 of the wait is taken for no
  answer (less after the rounding to the timer's 64-period step: the last 84
  for the backend's wait of 1428). The delay is needed: seen on the bench
  (2026-11-17, the board above), with the timer loaded with 1472 carrier
  periods (the backend's wait alone, rounded) no REQA was answered, 20 of
  20, in each of the three runs with a tag, with rx_start_emv 0 and with 1;
  SDD_REQ and SEL_REQ were then never sent, so SEL_REQ's 1536 was not
  tried. With 1984 (REQA, SDD_REQ) and 2048 (SEL_REQ), the delay added, 20
  of 20 of each were received. The run does not tell four bits from five,
  so "at the earliest" stands; 512 was enough.
- **An answer whose end never comes is damage, not a chip fault**, when the
  chip shows it began: at the driver's bound the status registers are read
  once, and the start of a reception, an error flag, or a No-response timer
  that stopped without running out gives `-EBADMSG`, as does an end of
  reception read only then. A timer that ran out, read only then, gives
  `-ETIMEDOUT`. A timer still running there, or a bus error, is `-EIO`.
- **Known departures** (the first two still wait for a bench run):
  - The field is switched on without first checking for another reader's
    field: Activity 2.3 Req 7.1.1.4 (RF collision avoidance before the
    field goes on) is not done.
  - On the ST25R3916B the regulator and AM settings are the chip's reset
    pair, dis_reg_am 0 with act_amsink 0, which is neither pair DS13541
    Tables 21 and 79 document (dis_reg_am 0 with act_amsink 1 and 2.2 µF on
    VDD_AM, or dis_reg_am 1 with act_amsink 0 and 10 to 50 nF). Which pair
    fits depends on the board's VDD_AM capacitor.
  - Receiver configuration registers 1 to 3, Correlator configuration 1 and
    the EMD suppression configuration are not written: the receiver runs on
    what the chip holds after Set default. On the bench (2026-11-17, the
    board above) Receiver configuration 1 read 08h (z600k 1) after Set
    default, where DS13541 Table 40 prints 00h, and these values received
    both tags flat on the antenna without error. For ISO14443A the
    datasheets recommend squelch ratio 1 (pulz_61 0) and the AGC algorithm
    with preset (agc_alg 0) in Table 41, and summation mode (corr_s4 1) in
    Table 46, all reset values; they recommend nothing else for the
    receiver. `tests/hw/st25r3916_check` sweeps the rest.
- **Not known yet:** with
  rx_start_emv 0 an error in the first four bits of an answer means the chip
  signals no start of reception at all (Table 38). The datasheets do not say
  whether a bit collision counts as such an error. If it does, two cards
  whose identifiers differ in their first bits answer an SDD_REQ that reads
  as no answer (`-ETIMEDOUT`), and collision resolution never starts. The
  two tags of the bench run did not decide it: their CL1 answers first
  differ in their second byte.
- **Where the chip counts a collision from** is seen on the bench
  (2026-11-17, the board above): with both tags stacked and the
  correlator's collision level lowered by a sweep row of the check
  application, the Collision display read byte 3, bit 1 in most rounds
  (rows `col16`, 13 of 20, and `sdd16`, 15 of 20, both in run 4; also
  `sdd28`, two collision rounds, one of them at byte 3, bit 1, and the gain
  row `rg1pm0`, 15 collision rounds, all at byte 3, bit 1), the first bit in which the two CL1
  answers differ (88 04 .. against 88 02 .., least significant bit first),
  counted from the first bit of the SDD_REQ sent, whose two bytes are bytes
  0 and 1. In the other rounds it read bytes 5 and 6 (5.3, 5.6, 6.6), each
  a later bit in which the two answers differ. None of these positions
  could exist if the chip counted from the answer's first bit. The next
  SDD_REQ after a collision, with the split byte, ran in the third run
  (above), with the tags side by side: the tag whose bit was sent answered
  the rest of its identifier.
- **A damaged answer from one tag can look like a collision.** Seen on the
  bench (2026-11-17, the board above): a damaged answer from one tag was
  reported by the chip with a collision position that fits the frame (byte
  2, bit 1), which the stack takes as a collision between two tags and
  tries to resolve. It was seen only with a mask that ended too late
  (1024/fc to 1152/fc) and once in a row with the first-stage gain at 7
  (`rg1x7`).

The limits on how long the driver waits for the chip to report the end of a
transmission or reception are chosen values, marked as such in
`st25r3916_rf.c`.

## The NFC-A reader

`subsys/nfc_stack/backend/digital/` is the backend for the ST25R3916. For
NFC-A at 106 kbit/s, the poll activities and the Type 2 exchange it follows
NFC Forum Digital Protocol 2.3 and Activity 2.3; the Type 2 waits and the ACK
and NACK values are cited from Digital Protocol 1.0, since later versions of
Digital Protocol moved them to a Type 2 Tag specification newer than the 1.1
on hand. What to know before using it:

- **Type 2 tags and ISO-DEP cards.** A Type 2 tag is found, activated and
  reported with its identifier; `nfcs_rw_exchange()` sends it one Type 2
  command. Other NFC-A cards that do not speak ISO-DEP are found and left
  alone.
- **ISO-DEP** (`CONFIG_NFC_STACK_DIGITAL_ISODEP`, on by default), written
  to NFC Forum Digital Protocol 2.3 (its activation and release steps to
  Activity 2.3). A card whose answer to selection names ISO-DEP is activated with RATS and
  reported as an ISO-DEP target once the start-up guard time it states has
  passed. `nfcs_rw_exchange()` then carries one whole command message of
  at most 512 bytes and returns one whole answer, bounded only by the
  caller's `rx_cap`. Chaining, waiting-time extensions and error recovery
  happen below: at most three R(NAK), or three repeated R(ACK), in a row
  and two resent answers to an extension request, chosen within the
  specification's ranges. `timeout` is a budget for the whole answer, checked between blocks:
  a wait for the card always lasts what the protocol requires, and the
  first extension the card asks for after each block the reader sends is
  answered even once the timeout has run out, as the specification
  requires (Digital Protocol 2.3 Req 16.2.5.2). So a call can run past its
  timeout by one waiting time and one extended waiting time; a further
  extension asked for after that is not answered and the call returns
  `-ETIMEDOUT`. Things to know:
  - A card that says ISO-DEP but does not answer RATS is not reported, and
    costs one unanswered RATS in every poll while it stays.
  - Which number the reader writes into its own blocks is not stated in
    the specification; the one reading that fits all its rules is used,
    and only a real card confirms it.
  - A damaged frame of fewer than 4 bytes (an ATS, an acknowledgement or
    the answer to a release) is acted on like a longer one: a retry block
    500 microseconds later, or a failed activation or release, where the
    specification has the reader ignore it and keep listening until its
    wait ends. The chip layer does not report how long a damaged frame
    was. A stated departure.
  - A card's block may carry a NAD byte, which is skipped, or a DID byte,
    which must name DID 0; a block whose fixed bits are wrong is refused.
  - No presence check: the specification describes none.
  - **A failed exchange ends the session.** After `-ETIMEDOUT`, `-EBADMSG`
    or `-EPROTO` the card may be out of step, and a card the specification
    allows would answer the next command with its old pending block. So
    every further exchange returns `-EPROTO` and sends nothing until the
    target is released and found again.
  - A release whose S(DESELECT) gets no clean answer still counts as done;
    the field goes off next.
- **A tag's refusal is `-EPROTO`.** An ACK comes back as one byte with four
  valid bits; a NACK does not come back as data.
- **A Type 2 exchange recovers once.** A READ or WRITE whose answer is
  damaged is sent once more. After a refusal or no answer to a READ, WRITE
  or SECTOR SELECT, the tag has fallen back out of its active state, so it
  is activated again. A READ or WRITE is then sent once more and that
  result is the call's. The backend takes a newly activated tag to be in
  its first sector (a known limit: the specification gives that only after
  power-up and after an error it does not define); after an activation
  that followed an error of a SECTOR SELECT, the sector is not known and
  the caller selects again before it addresses a block. If a SECTOR SELECT was started
  since the tag was last activated successfully, the backend first selects
  again, with both packets, the sector that the last acknowledged second
  packet named (sector 0 included); if a first packet has gone out since
  then without an acknowledged second packet, or that selection fails, the
  command may have been meant for another sector, so the first error is
  returned and nothing is resent. A
  failed SECTOR SELECT is never resent: the caller starts it again. Any
  answer to the second packet of a SECTOR SELECT is a refusal; only its
  silence accepts it. The backend looks for an answer to the second packet
  it sends itself for at least 20 ms (up to one system tick more), longer
  than the 1 ms after which the
  specification counts silence as acceptance: a chosen departure, so that a
  late refusal is never taken for a change of sector. If the tag cannot be
  activated again, the first error
  is returned and the tag may no longer be listening: release it. So a
  Type 2 call can take up to four frames, an activation and the two packets
  of a selection. An SLP_REQ must
  not be sent through `nfcs_rw_exchange()`; release the target instead.
- **At most four cards are resolved in one poll**, a chosen number. After
  each card it resolves, the poll puts that card to sleep and asks again,
  whether or not the chip reported a collision. It ends when nothing
  answers; after four resolutions (a card new in the fourth is then left
  selected, not put to sleep, and nothing more is asked); on an error on
  air; or when
  a card answers whose reply shows no anticollision (the specification's
  Symbol 23). A card whose sleep command did not take, and that answers
  again, is put to sleep again and not counted twice; its second
  resolution still counts toward the four.
- **What a poll finds when one card hides another.** A card whose answer
  is hidden under a stronger card's is found in a later round of the same
  poll, when the stronger card's answer came back clean. When the chip
  reports the collision at a later one of the 32 identifier bits than the
  first one in which the two answers differ (seen on the bench, 2026-11-17,
  the board above, in the second run: such positions at the chip's reset
  collision level), the next anticollision
  frame matches neither card: the poll ends with nothing reported and
  nothing forgotten, and the next poll tries again. A collision first
  reported in the check byte is different (two points below). Which card
  is found first depends on the identifiers and on how strongly each card couples to
  the antenna, not on the order they were placed.
- **Tags that stay.** A tag
  released with `NFCS_RELEASE_SLEEP` is remembered and not reported again
  while it stays in the field, also beside other tags. It is forgotten after
  one complete poll without it, a poll that ended with nothing answering
  and in which no card answered twice;
  a tag that stays on the antenna but answers nothing for the whole of such
  a poll (one too weakly coupled, for example) is forgotten too and
  reported again once it answers. A poll that ends any other way forgets
  nothing; so a card that ends every poll on an error, or with a reply that
  shows no anticollision, keeps remembered tags from being forgotten while
  it stays. A tag with a random identifier, or with a fixed
  identifier the specification marks as not unique, is reported at every
  poll. Four remembered tags that stay in the field hide a fifth.
  **Two stacked tags gave no collision** on the bench (2026-11-17, the
  board above, at the chip's reset collision level corr_s<1:0> 11, DS13541
  Table 46): the NTAG213's NFCID1 came back clean in 50 of 50 selections,
  and the ST25TN01K never answered on its own in that run. No setting is
  changed for it. In the second run (above) `samples/tag_scan` reported
  the ST25TN01K again and again beside the NTAG213. The poll that goes on
  after each card ran in the third run (above): side by side and stacked,
  each tag was reported once at each placement, except the NTAG213 once
  twice within 0.75 s as it was put down.
- **A collision first reported in the check byte (BCC)** of an
  anticollision answer leaves all 32 bits of that cascade level known. No
  further anticollision frame can carry more bits, so the reader sends
  SEL_REQ with those bits and does not check the BCC (Digital Protocol 2.3
  checks it only for an answer without collision); only a card whose bits
  they are answers, and its answer carries a CRC.
- **The waits between frames are made in the thread that calls
  `nfcs_process()`.** The specifications set only a least gap between
  frames, so a thread that is kept from running makes discovery slower, not
  wrong. The wait for a card's answer is timed by the chip.
- **The 500 microsecond gap before every frame is a busy wait**, and so are
  the 600 microseconds more after each SLP_REQ, which the specification
  wants 1.1 ms clear of the next command. One tag lying still costs 7 to
  11 frames per poll by the size of its identifier, two of them SLP_REQ,
  about 4.7 to 6.7 ms of spinning in the calling thread; the poll that
  reports it adds an ALL_REQ and one SEL_REQ per cascade level to wake and
  select it again. Each further card costs two frames per cascade level,
  one SLP_REQ and one more SENS_REQ, 4 to 8 frames and about 2.6
  to 4.6 ms of spinning, and colliding cards more. Seen on the bench (the
  third run, above), with 7-byte identifiers: a tag lying still cost 9
  frames and the poll 26.6 ms, and the poll that reported it 12 frames up
  to the activation.
- **Known departures from the specifications**, each stated in the header
  it concerns: the field is switched on without checking for another
  reader's field; the receiver is opened 768 carrier periods after each
  frame, earlier than the specification's ignore window, and an answer a
  few bit times late is still accepted, both because the chip's timers
  start at the end of its own frame, a point the datasheets do not place
  exactly against the specification's reference (the header gives the
  arithmetic). The 768 is tuned on the bench (2026-11-17, the board
  above). Seen: with a mask of 960 or less the answers to REQA, SDD_REQ and
  SEL_REQ were clean, 20 of 20 each; from 1024 on the answers to REQA and
  SDD_REQ came back damaged, not lost, and no SEL_REQ was sent. Inferred:
  under the header's first reading an on-time answer starts 1044 plus the
  pause after the chip's timers, so 1024 would still be clean, and the
  bench excludes it; the second (916 plus the pause, below 960) fits if a
  mask that ends a few carrier periods into the answer's first bit still
  lets it be received. 768 is 192 below the last clean value. The others: any damaged answer to the
  first poll command counts as a card being there, where the specification
  names an answer with colliding anticollision bits, because the chip does
  not say where the damage lies; a Type 2 exchange whose
  `timeout` is shorter than the tag's allowed answer time stops waiting at
  the caller's bound; and the reader counts lost answers to
  separate extension requests together, so it gives up on a run of them
  where Digital Protocol 2.3 would still recover.
- **`timeout` in a Type 2 exchange is the wait for each answer**, not the
  length of the call: the call lasts longer by the time the command and the
  answer are on air, a few milliseconds, and after an error by the retry,
  the activation and the second sending, up to four waits in all. A
  `timeout` shorter than the tag's allowed answer time cuts the wait, and a
  silence after such a cut wait is returned as `-ETIMEDOUT` with no
  activation and nothing resent. The chip's timer is loaded with the cut
  wait plus the chip's start-detection delay, so a cut call can pass the
  caller's time by up to 575 carrier periods (42 µs: the delay of 512 and
  up to 63 of rounding to the timer's step): the tag may still answer, or write, late.
  Release it then, or wait out its time before the next command.
- The poll period is `CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS`, 200 ms by
  default, a chosen value. The field is off between polls. The chip is in
  Power-down between polls and after `nfcs_stop()` only when runtime device
  PM is enabled on its node (see "Power" above); otherwise it stays in
  Ready.
- **Stack of the calling thread.** A static analysis of a Cortex-M33 build
  (`nrf54lm20dk/nrf54lm20b/cpuapp`, `-Os`, GCC 14.3, `-fstack-usage`,
  logging off, every indirect call resolved by hand) gives 676 bytes from
  `nfcs_process()` to the deepest leaf: activation of a Type 2 tag, down
  through the chip layer's wait for its interrupt into the kernel's timeout
  code. Through ISO-DEP activation (RATS) it is 652 bytes. Down to the SPI
  call alone the two are 576 and 552 bytes. Not counted: the caller's own
  frames, the SPI and GPIO drivers below their API calls, logging, and
  interrupts (the 32-byte entry frame the core pushes and the handlers,
  which run on the interrupt stack). The figures are the same with runtime
  device PM.
  This analysis is not measured on a board; on the bench (2026-11-17, the
  first run) the samples left 3048 (`tag_scan`) and 2976 and 2936
  (`ndef_rw`, read and write build) of their 4096-byte main stack never
  used, with logging on; in the third run, with ISO-DEP on, 3040
  (`tag_scan`) and 2600 (`ndef_rw` write build, after writing a Type 4
  tag).
- **Not on a hardware CRC unit.** With `CONFIG_CRC_HW_HANDLER` and
  `CONFIG_CRC16_CCITT` both set, Zephyr routes the checksum to a driver
  this code has not been tested on; the build stops with a message.

## NDEF on Type 2 tags

`nfcs_rw_read_ndef()` and `nfcs_rw_write_ndef()` work on a Type 2 tag
(`CONFIG_NFC_STACK_TAG_T2T`, on by default). They hand the NDEF message
over as bytes; the NDEF record codec (below) reads and builds its records.

- **Static and dynamic memory layouts, in every sector the data can lie
  in.** Lock and reserved areas named by the tag's control TLVs are
  skipped. A capability container states at most 2040 data bytes and each
  of at most four areas adds at most 256, so every NDEF byte lies in the
  first 3080 bytes, sectors 0 to 3 (a chosen limit, the smallest that
  covers what a capability container can state; the specification sets
  none). Bytes beyond the first 1024 are reached with SECTOR SELECT; a tag
  whose data lie in its first 1024 bytes is never sent one, and sees
  exactly the commands it saw before sectors were supported.
- **Sectors.** Every call takes the tag to be in sector 0 when it starts
  and selects sector 0 again before it returns, unless it returns `-EIO`,
  `-ECANCELED` or `-ENOTCONN`; when that last selection fails, its code
  replaces the call's result, success included. A selection is tried at
  most three times; a refusal of the first packet (a tag of no more than
  1 KB whose capability container claims more) ends the call with `-EPROTO`
  at once. After any error of a SECTOR SELECT packet the layer does not take
  the tag to be in any sector and selects again before the next block it
  needs. After `-EBADMSG` or `-EPROTO` from a call, release the target
  before the next one: the tag may be listening in another sector (a
  failed return to sector 0 can end with either, `-EPROTO` when the first
  SECTOR SELECT packet was answered with whole bytes on every try). An application that
  selects a sector itself with `nfcs_rw_exchange()` selects sector 0 again
  before the next NDEF call. Known limit: a newly activated tag is taken to
  be in sector 0, which the specification states only after power-up and
  after an error it does not define; a tag that kept its sector through
  sleep and a new activation would be read in the wrong sector after a call
  that failed to return to sector 0.
- **At most four lock or reserved areas, a known limit.** The
  specification sets no number of Lock and Memory Control TLVs
  (RQ_T2T_MEM_021, RQ_T2T_MEM_026); this layer keeps the areas in static
  memory, four of them (`NFCS_T2T_AREAS_MAX`, a chosen number), and refuses
  a tag that names a fifth with `-ENOTSUP`, wherever that area lies.
- **Where an area may start, two chosen rules**: at or after byte address
  16, past the capability container, and past its own control TLV, so that
  bytes already read keep their meaning; otherwise the tag is `-EPROTO`.
  The specification has the reader jump over every area its TLVs name;
  its note that such areas lie from block 16 on is not taken as a limit,
  so an area between byte address 16 and block 16 is jumped over like any
  other.
- **Every call starts with detection**, so nothing is remembered between
  calls and a tag can be swapped at any time.
- **A write that the tag refuses half-way leaves an empty tag.** The
  length is set to zero first, the message is written, and the length is
  written last, as the specification's procedure does. Until the last
  command is acknowledged the tag reads as empty; the old message is gone
  from the first acknowledged command on. A refused write is `-EACCES`, a
  write cut short by `nfcs_stop()` is `-ECANCELED`; `rw.h` says for every
  code whether the tag may have been changed. Lock bits are not read
  before a write: the specification's write procedure has no such step,
  and it defines only a tag with all lock bits clear and one with all set.
  On a tag that its capability container marks as writable but that has
  some lock bits set, the first command goes to the block holding the
  length: if that block is locked the write is refused and the tag is
  unchanged; if a later block is locked the length has already been
  cleared, and the tag is left empty.
- **A tag with a proprietary write-access value is still read**, never
  written. The specification's state rules would have a reader ignore it;
  its detection procedure does not. A stated departure.
- **The calls take no timeout.** A read of a tag whose data end in its
  first sector is at most 69 commands and a write at most 339; with data up
  to the 3080-byte limit, 225 and 1051, SECTOR SELECT packets included. An
  ordinary tag needs a handful. A change of sector costs at least about
  23 ms, most of it the at least 21 ms the layer waits for silence after
  the second packet; that timeout is rounded up to whole system ticks, so
  at a 100 Hz tick it is 30 ms and the change costs about 32 to 42 ms. A
  tag that stops answering is activated again after one wait of under
  30 ms; if nothing answers, the call ends with `-ETIMEDOUT` about 0.7 ms
  later, and if the tag answers the activation and stays silent, after a
  second wait. The formal worst case, in which every command is sent four
  times with an activation between and every frame takes the longest the
  chip layer allows, is a fixed time plus a number of system ticks: at a
  1 kHz tick about 85.8 s for a read and 422.1 s (7.0 min) for a write
  (about 5.5 min and 26.5 min with data up to the 3080-byte limit), and at
  a 100 Hz tick about 118.1 s and 580.8 s (9.7 min), or 7.6 min and
  36.6 min, the SPI transfers not counted and the chip's start-detection
  delay of 512 carrier periods per frame counted; `rw.h` shows the
  arithmetic. Only `nfcs_stop()` from another
  thread ends a call early.
- **Stack of the calling thread in an NDEF call** (static analysis,
  Cortex-M33, `-Os`): about 900 bytes from the public call to the deepest
  leaf with logging off, about 2.4 KB with the tag layer's log module at
  debug level. Both figures were derived before SECTOR SELECT was added,
  which put the frames of a selection under a READ in the tag layer and of
  the selection again under an exchange in the backend; they are lower
  bounds now. Not measured on a board.
- **How far this has been tested.** The tag layer runs against a model of
  a tag's memory, the public calls against a scripted backend, and
  `tests/integration/t2t_ndef/` runs the public calls through every layer
  down to the emulated chip, with a modelled card that has that tag memory
  behind it. On real tags (the first bench run of 2026-11-17, above):
  `samples/ndef_rw` read a 131-byte message from an NTAG213, and wrote a
  61-byte message to an ST25TN01K and read it back equal. On tags
  emulated by the DK's NFCT peripheral (the third run, above): a write to
  one whose capability container grants no write access was refused with
  `-EACCES` and no WRITE was sent, and a writable one was written and
  read back equal. Not on a real tag: one above 1 KB (so SECTOR SELECT,
  and the selection again before a resend, have run against models only),
  and a locked or read-only one.
- Not there: making a tag read-only and formatting a blank tag.

## NDEF on Type 4 tags

`nfcs_rw_read_ndef()` and `nfcs_rw_write_ndef()` use the Type 4 tag layer
(`CONFIG_NFC_STACK_TAG_T4T`, on by default) for an ISO-DEP target, which
the digital backend reports (`CONFIG_NFC_STACK_DIGITAL_ISODEP`). The tag
layer is tested against a model of a tag's files, ISO-DEP against a model
of a card with a test application behind it, and
`tests/integration/t4t_ndef/` runs the public calls through both and the
chip layer down to the emulated chip, with a modelled Type 4A card whose
application is that tag model. None of it on a physical tag; on a board
only against a card emulated by the DK's NFCT peripheral (the second and
third bench runs, above).

- **Mapping version 2.x only**, as NFC Forum Type 4 Tag Operation 3.0
  specifies it. A tag of mapping version 3.x is refused with `-ENOTSUP`,
  which Table 5 of that document prescribes for a reader that implements
  2.x only: the Extended NDEF File Control TLV (section 5.1.2.3), the
  4-byte length ENLEN of an Extended NDEF file (section 5.3) and commands
  with an offset data object (Tables 18 and 26) are not implemented. A tag
  with only the version 1.0 application reads as having no NDEF message.
- **Short length fields only**: every command carries a one-byte Lc or Le.
  Type 4 Tag Operation 3.0 asks for the extended form as well
  (RQ_T4T_CSE_003, section 4.2.1); a known departure. A tag whose MLe and
  MLc are at most 255 is not affected.
- The write clears the length, writes the message, then writes the length,
  as the specification's numbered procedure does; until the last command is
  accepted the tag reads as empty.
- A message is read and written in pieces of at most 255 bytes, or fewer if
  the tag says so; so, with file offsets up to 7FFFh (Tables 17 and 25),
  the longest message is 32 895 bytes. Both are chosen values, not limits
  of the specification; a longer message is `-ENOTSUP`.
- Each command is given 5 s for its whole answer, a chosen value: Type 4
  Tag Operation gives no time per command. The longest frame waiting time a
  card may state is 4.95 s (FWI 14; Digital Protocol 2.3 section 14.8.1,
  Table 114), so a card that answers in its own time is never cut. A wait the card asks for before
  the 5 s are up is answered and waited for in full. After that, the first
  wait the card asks for after each block the reader sends is still
  answered, as Digital Protocol 2.3 Req 16.2.5.2 requires; one asked for
  right after the reader's answer to an extension is not, the call returns
  `-ETIMEDOUT` and the session is over. One command can last about
  15.2 s, and the formal worst case is about 9.2 h for a read and 69 h for
  a write; `rw.h` shows the arithmetic. Only `nfcs_stop()` from another
  thread ends a call early.
- A tag whose capability container gives MLc 0001h, which Type 4 Tag
  Operation 3.0 allows (Table 4), is read but not written (`-ENOTSUP`):
  the layer sets NLEN, two bytes, in one UpdateBinary (section 5.5.7), and
  such a tag takes one byte per command. A chosen limit.
- Both calls need an ISO-DEP target that takes commands of 260 bytes (its
  `max_xfer`; the digital backend's is 512). With less they return
  `-ENOTSUP` before sending anything.
- A tag whose write-access value is anything but 00h (read-only, RFU or
  proprietary) is read and never written, as Type 4 Tag Operation 3.0 has
  it (READ-ONLY state, section 5.4.3).
- A tag whose read-access value is not 00h holds no NDEF data for the
  stack, for a write too (`-ENOENT`), as the specification's detection
  procedure says (section 5.5.1); a note in section 5.1.2.1 that would have
  such a tag written is not followed.
- After a call fails with `-ETIMEDOUT`, `-EBADMSG` or `-EPROTO` the target
  has to be released before another call can succeed, because the ISO-DEP
  session below has ended.
- **Stack of the calling thread in an NDEF call** (the static analysis
  above, Cortex-M33, `-Os`, logging off): 1092 bytes for a read and 1076
  for a write, from the public call through the tag layer, ISO-DEP and the
  chip layer to the deepest leaf in the kernel; 992 and 976 bytes down to
  the SPI call. The tag layer's frame is about 400 bytes of it, most of
  that one 328-byte structure that holds a 260-byte work buffer (the answer
  of every select and ReadBinary, the command of every UpdateBinary).
  Not counted, as above: the SPI and GPIO drivers, logging and interrupts.
  Not measured on a board.

## The length of an NDEF message, and a part of it

`nfcs_rw_ndef_len()` gives the length of the NDEF message on the active
Type 2 or Type 4 tag without reading the message, and
`nfcs_rw_read_ndef_range()` reads a byte range of it, so that a message
can be read in chunks into a small buffer. `rw.h` has the full contract.

- **Each call runs the tag's detection again**, as `nfcs_rw_read_ndef()`
  does, and keeps nothing for the next call. The tag types implemented
  give no way to see that a message changed between two calls; a range
  call gives the length it found (`*msg_len`, which may be NULL), so a
  caller sees a change of length, but not a change that keeps it. For one
  consistent copy, read the whole message with `nfcs_rw_read_ndef()`.
- **Edges**, those of `nfcs_ndef_payload_copy()` for a payload: a range
  that runs past the end is read short; an offset equal to the length
  reads 0 bytes (0, `*len` 0); an offset beyond it is `-EINVAL`, after
  the detection. `*msg_len` is written in both cases. A caller reading in
  chunks stops on a read shorter than its buffer, or reads on until
  `*len` is 0. Unlike payload copy, a buffer of 0 bytes is `-EINVAL`. A
  range at offset 0 into a buffer that holds the message sends the
  commands `nfcs_rw_read_ndef()` sends.
- **Type 2**: a message is at most 2036 bytes, and every byte can be read.
- **Type 4**: the length (NLEN) is given whatever it is, up to 65 532
  (the maximum NDEF file size FFFEh of Type 4 Tag Operation 3.0 section
  5.1.2.1, less 2 by section 5.5.1 item 7). A range is read in pieces of
  at most 255 bytes, or the tag's MLe, laid from its first byte; it is `-ENOTSUP`, before any of them is sent, when the
  last piece would start above file offset 7FFFh. A range that starts
  close enough reaches the first 33 020 bytes of a message with 255-byte
  pieces. How far chunks of a fixed size from offset 0 reach depends on
  MLe: 64-byte chunks reach the first 32 768 bytes when the pieces are of
  64 bytes or more, the first 32 704 when they are of 63 or 21.
- Run against models and scripted exchanges only; not on a real tag.
## NDEF on Type 5 tags

The Type 5 tag layer (`CONFIG_NFC_STACK_TAG_T5T`, on by default) detects,
reads and writes the NDEF message of an NFC Forum Type 5 tag through an
exchange function, as the Type 2 and Type 4 layers do.
`nfcs_rw_read_ndef()` and `nfcs_rw_write_ndef()` use it for an active
target of protocol `NFCS_PROTO_T5T` on NFC-V whose identifier is its 8-byte
UID (least significant byte first, as INVENTORY_RES carries it) and whose
`max_xfer` is at least 44 bytes; `nfcs_rw_ndef_len()` and
`nfcs_rw_read_ndef_range()` return `-ENOTSUP` for it. No backend reports
NFC-V targets yet (the host-run NFC-V poll exists over `rf.h` but is not
wired into the digital backend). Its contract is
`subsys/nfc_stack/tag/t5t.h`.

- **Mapping version 1.x**, block sizes of 4, 8, 16 and 32 bytes, a 4-byte
  and an 8-byte capability container, 1-byte and 2-byte block numbers
  (blocks from 256 on only on a tag whose capability container allows
  them). READ_MULTIPLE_BLOCK is used when the capability container allows
  it, at most 64 data bytes per command (a chosen limit).
- **Every command is addressed** to the UID it is given, least significant
  byte first as on air; a UID whose last byte is not E0h is refused before
  anything is sent, which catches one given in the printed order.
- **Each command is sent once** with a 100 ms timeout (a chosen value,
  longer than the longest answer time Digital Protocol 2.3 allows); resending
  after a lost or damaged answer is the exchange function's job.
- **The write** sets the length to zero first, writes the message and the
  Terminator, and writes the length last, so the tag reads as empty until
  the last command is accepted. A TLV after the NDEF message is never
  changed: a message that would reach it is refused with `-ENOSPC`.
- **A length below 4 is an empty message**: as Type 5 Tag 1.0 Requirement
  41 has it, a message of 1 to 3 bytes is not read and the read returns
  `-ENOENT`, as for a length of 0. Such a message can still be written; a
  reader that follows the specification then takes the tag as empty.
- **Not there**: writing a tag that needs the Special Frame (it is read but
  not written, `-ENOTSUP`), making a tag read-only, formatting a blank tag,
  and the move from a written tag back to an empty NDEF message.
- **How far this has been tested**: the layer builds in every suite (it is
  on by default). Its tests against a modelled Type 5 tag are written
  separately from the code and are not described here yet. Nothing of it
  has run on hardware.

## NDEF records

`include/nfc_stack/ndef.h` (`CONFIG_NFC_STACK_NDEF`, on by default) works
on an NDEF message in a buffer of the caller, such as the one
`nfcs_rw_read_ndef()` stored. It needs no tag, backend or chip, keeps no
state of its own and allocates nothing.

- **The whole message is checked before any record is given.**
  `nfcs_ndef_iter_init()` returns `-EPROTO` for a message that breaks NFC
  Forum NDEF 1.0, with the fault, the offset and the index of the record at
  fault; only a message that passed can be walked, so `nfcs_ndef_next()`
  cannot fail while the buffer is unchanged. The faults and the order they
  are checked in are listed in the header.
- **A buffer changed after the check is still read only inside its
  bounds**: the records and bytes `nfcs_ndef_next()` and
  `nfcs_ndef_payload_copy()` then give are unspecified, as they are read
  from the buffer as it now is, but nothing is read outside the message and
  nothing is written outside the caller's buffer.
- **Chosen, or departing from NDEF 1.0, each marked in the header**: bytes
  after the record that ends the message are a fault; an Empty record with
  CF set is a fault; TNF 07h is accepted and given as it is, where NDEF
  would have a parser treat it as Unknown; an initial chunk of TNF Unknown
  is accepted; duplicate IDs are not looked for when reading.
- **A chunked payload is one record.** Its bytes are not in one piece, so
  `nfcs_ndef_payload_copy()` gathers them; it reads any payload.
- **Record types are not checked when reading.** `nfcs_ndef_is_wkt()` and
  `nfcs_ndef_is_ext()` compare a record's type with a name that follows
  RTD 1.0, with case for well-known names and without for external ones.
- **`nfcs_ndef_append()` adds one record to a message**, which is complete
  after every call. It refuses a record that breaks a rule NDEF or RTD sets
  for a generator (a media or absolute-URI record with no TYPE among them,
  and a well-known or external name with the `urn:nfc:` prefix), and an ID
  already in the message, and writes no chunks. TYPE and ID are C strings;
  a media type, an absolute URI and an ID are not checked further. The
  payload length is 32 bits, the range of NDEF's PAYLOAD_LENGTH. Records
  already in the message are kept as they are.
- The contents of record types other than Text and URI (below) are not
  interpreted: those specifications are not among the sources.

## Text and URI records

`include/nfc_stack/ndef_wkt.h`, part of the same codec
(`CONFIG_NFC_STACK_NDEF`), reads the fields of the payload of an NFC Forum
well-known Text record (`T`) or URI record (`U`), and builds such a payload,
in buffers of the caller. It works on payload bytes: a record's payload is
gathered with `nfcs_ndef_payload_copy()`, its type told with
`nfcs_ndef_is_wkt()`, and a payload built here becomes a record with
`nfcs_ndef_append()`.

- **Nothing is transcoded or normalised.** A text in UTF-16 is given and
  taken as bytes, with its encoding named and a byte order mark kept; a URI
  is given and taken as the record's octets, with no conversion of an IRI
  to a URI.
- **Text, read**: the encoding, the language code and the text, as the
  record holds them. The RFU bit is ignored. A language code of length 0
  passes (chosen). The text and the language code are not checked further
  (no UTF-8 or UTF-16 validity, no RFC 3066 grammar, no control
  characters).
- **Text, build**: a language code of 1 to 63 US-ASCII octets, the RFU bit
  written 0, and a payload of at most 0xFFFFFFFF bytes, the most one
  record's PAYLOAD_LENGTH holds (NDEF 3.2.9; NDEF carries a longer payload
  in chunks, which this builder does not make).
- **URI, read**: the identifier code, the prefix it stands for (Table 3 of
  the URI RTD; an RFU code is read as 0x00, with no prefix) and the URI
  field. A field with an octet 0x00 to 0x1F, or one that is not valid UTF-8,
  is refused with `-EPROTO`: the URI RTD has such a record discarded. The URI
  RTD names no definition of UTF-8; RFC 3629 section 4 is the one this stack
  takes (chosen). The discard rule is applied whatever the URI's scheme
  (chosen), although the URI RTD lets a scheme specify another encoding. An empty field passes (chosen).
- **URI, build**: from a whole URI, with the code of the longest Table 3
  string the URI starts with, matched with case (chosen), or 0x00. A URI
  that a reader would have to discard is refused with `-EINVAL`.
- A malformed payload is reported with the fault of
  `enum nfcs_ndef_wkt_fault` and its offset, in the order the header lists.

## Frame-level radio interface

`include/nfc_stack/rf.h` (`CONFIG_NFC_STACK_RF`, off by default) gives one
radio frame by frame. Two radio providers exist: the ST25R3916 and
ST25R3916B (`subsys/nfc_stack/rf/rf_st25r3916.c`,
`CONFIG_NFC_STACK_RF_ST25R3916`, on whenever the interface and the chip
layer are both on), poll only (NFC-A, NFC-B, NFC-F, NFC-V; NFC-V on the
chip's stream mode, not yet run on a chip, and no Special Frame), and the
NFCT peripheral (below), listen only. `NFCS_RF_DT_GET()` gives a radio for every enabled `st,st25r3916`,
`st,st25r3916b`, `nordic,nrf-nfct` or `nordic,nrf-nfct-v2` node whose
provider is built, and is a build error for any other. The stack uses the
interface for card emulation (`ce.h`), and the digital backend polls over
it: it reaches its chip through the radio only, so it runs over any radio
with the RF tier for poll NFC-A (`tests/backend/digital_fake` runs it over
the fake radio in a build with no chip layer).

- **What a radio carries is advertised in advance**, per role and
  technology, as tiers, features and limits. A call the radio cannot carry
  returns `-ENOTSUP` before anything reaches the chip.
- **One owner thread.** A thread takes the radio with `nfcs_rf_claim()`;
  every other call from another thread, or on a radio nobody owns, returns
  `-EBUSY` and does nothing. The capability queries and `nfcs_rf_abort()`
  may come from any thread and from an interrupt. `nfcs_rf_release()` and
  `nfcs_rf_listen_stop()` may also come from another thread while no call is
  in progress on the radio: that thread takes the claim in one atomic step,
  and the former owner's next call returns `-EBUSY`. This is how a stack is
  stopped while its pump thread is idle.
- **Checks in a fixed order**, stated in the header, before the provider
  is called: handle, operation, thread, state, arguments and frame
  options, capabilities, pending abort. Nothing is sent when one fails.
- **Abort is sticky** until `nfcs_rf_reset()`, `nfcs_rf_release()`,
  `nfcs_rf_claim()` or a `nfcs_rf_set_mode()` that succeeds; a blocked call
  returns `-ECANCELED` within 30 ms (a bound chosen for this stack, to be
  measured). Claim, release, set_mode, reset and chip reset are never cut
  short: they run to their end and the abort stays pending for the next call.
- **Frame options**: CRC per direction, NFC-A short frames of 1 to 7 bits,
  bit-oriented SDD frames of 16 to 48 bits with the collision position,
  caller parity (NFC-A at 106 kbit/s), send-only; the NFC-V special frame and
  isolated EoF are defined, and every radio returns `-ENOTSUP` for them for
  now.
- **Listening**: the radio answers collision resolution from the identity;
  after activation every frame the reader sends is the caller's, sleep
  requests included unless the radio handles them itself
  (`NFCS_RF_FEAT_LISTEN_AUTO_SLEEP`). An answer can send the listener to
  sleep or idle afterwards (`NFCS_RF_THEN_SLEEP`, `NFCS_RF_THEN_IDLE`), as
  after the answer to S(DESELECT). An NFC-A identity is refused only where
  it would make collision resolution impossible; anything else is presented
  as given.
- **Sessions.** A radio has at most one stack session open. While it is
  open, the radio's own handle refuses every call but the queries and abort;
  the session handle carries frames for the stack's pump thread. An abort on
  the radio's own handle aborts the open session too.
- Nothing allocated; the record of each radio's state is one static object.

The ST25R3916 radio:

- **Poll NFC-A at 106 kbit/s, at the RF tier**, and low-power card
  detection; no listen, no session handle.
  It reports collision positions after an anticollision frame, carries
  caller parity in poll and allows a direct claim. Frames of up to 512 bytes
  either way (the FIFO), an answer checked with `NFCS_RF_RX_CRC` up to 510
  (its CRC_A takes the FIFO too); waits up to 65535 x 4096/fc, the chip's longest.
- **Short frames**: only SENS_REQ and ALL_REQ (26h, 52h, 7 bits), which the
  chip makes itself; any other short frame is `-ENOTSUP` and nothing is sent.
- **Waits**: a wait shorter than FDT_A,LISTEN,MIN (1236/fc) is raised to it,
  as the receiver is masked for 768/fc after every frame (tuned on the
  bench) and no card answers sooner.
- **CRC**: with `NFCS_RF_RX_CRC` and `NFCS_RF_TX_CRC` the chip checks CRC_A,
  and a 4-bit answer comes back whole. With `NFCS_RF_RX_CRC` alone CRC_A is
  checked by the provider, and `rx_cap` must then hold its two bytes too.
- **Caller parity** (`NFCS_RF_FEAT_POLL_CALLER_PARITY`): the chip sends the
  FIFO as a bit stream without making parity bits and puts the received
  stream in the FIFO, parity bits included, checking nothing (no_tx_par and
  no_rx_par, DS12484 Table 27, DS13541 Table 28). The chip layer
  (`ST25R3916_NFCA_CALLER_PARITY`) builds that stream, 9 bits a byte, from
  the bytes and the caller's parity bits, and takes the answer apart the
  same way: a 4-bit answer comes back as 4 bits, wrong parity bits come
  back as they were sent, a collision is `-EBADMSG` with no position. At
  most 455 bytes either way (9 bits a byte in the 4096-bit FIFO). The chip
  has this in reader modes only (footnote 1 of DS12484 section 4.5.6 Table
  27 and DS13541 section 4.5.6 Table 28), so no card emulation on it could
  carry the parity bits as data.
- **Departures from `rf.h`**: the field goes on without initial RF collision
  avoidance (`nfcs_rf_field()` never returns `-EAGAIN`); a first collision in
  a parity bit is reported as a parity error, not a collision. A
  caller-parity frame longer than 455 bytes is `-EMSGSIZE`: that is the
  radio's `NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY`, below its 512-byte
  `NFCS_RF_LIMIT_MAX_FRAME`.
- **Low-power card detection** (`nfcs_rf_lpcd_wait()`,
  `NFCS_RF_FEAT_LPCD`): the chip's Wake-up mode (DS12484 section 4.2.5,
  `st25r3916_wake_up_wait()`), amplitude and phase measurement every 100 ms
  against an auto-averaged reference, a difference of 2 (am_d, pm_d; chosen,
  to be tuned on the bench), and back to Ready mode through a resume's whole
  bring-up (Adjust regulators again). The ST25R3916B measures its reference anew at every
  entry (DS13541 section 4.2.4), so a card already on the antenna when the
  wait begins is not seen. The emulated chip reports a scripted change at
  once; it models neither the measured values nor the timer.
- **One user at a time**: while a stack is started on a chip (the digital
  backend attaches to the radio from its start to its stop),
  `nfcs_rf_claim()` on that chip's radio returns `-EBUSY`, and while the
  radio is claimed the backend's start returns `-EBUSY`. The backend claims
  the radio for each poll and releases it in between, so the chip is in
  Power-down between polls with runtime PM.
- **Power**: a claim takes a runtime PM reference and the release gives it
  back; without runtime PM the chip stays in Ready mode with the field off,
  as with the digital backend. `nfcs_rf_chip_reset()` suspends and resumes
  the device.
- Not run on hardware.

## The NFCT radio

`CONFIG_NFC_STACK_NFCT` (off unless chosen) makes the NFCT peripheral of an
nRF54 SoC a radio of `rf.h`, `NFCS_RF_DT_GET(DT_NODELABEL(nfct))`: an
NFC-A listener at 106 kbit/s, written from the nRF54LM20A/B datasheet v1.0,
section 8.13.

- **Collision resolution in the peripheral.** It answers ALL_REQ, SENS_REQ,
  SDD_REQ and SEL_REQ from the identity given to `nfcs_rf_listen_start_a()`
  with an NFCID1 of 4, 7 or 10 bytes. SENS_RES and SEL_RES are not exact:
  the registers hold the size, bit frame SDD and platform bits of SENS_RES
  and the two protocol bits of SEL_RES; an identity with any other bit set
  is refused with `-ENOTSUP`. `CONFIG_NFC_STACK_NFCT_SELRES_RFU` (off by
  default) also lets SEL_RES bits 0, 3 and 4 through: a departure from the
  datasheet (section 8.13.14.73, "shall be 0"), seen to work on the bench.
- **Events**: field on and off, activated, a frame, and deactivated (field
  lost, or SLP_REQ, which the radio handles itself: the listener goes to
  sleep). Damaged frames are dropped.
- **Answers** go out on the NFC-A bit grid between FRAMEDELAYMIN (nine bit
  durations) and FRAMEDELAYMAX, set to its largest value: an answer entered
  up to `NFCS_RF_LIMIT_REPLY_US` (77 328 us) after the end of the frame is
  sent; later, `-ETIMEDOUT`. Whole bytes with or without CRC_A, and 4-bit
  ACK and NACK. Frames up to 255 bytes without CRC_A.
- **One owner thread.** The interrupt handler clears and records the events,
  notes the time of a received frame and wakes the thread; it also arms the
  receiver at selection and sets the receive length back when an answer
  starts, since the next frame may follow within 86 us (datasheet section
  8.13.6). Everything else runs in the caller's thread.
- **Back to idle or sleep.** Automatic collision resolution is off while
  selected (section 8.13.8), and that setting may change only while the
  peripheral is not activated (section 8.13.14.71); so after SLP_REQ or an
  answer or skip that ends in idle or sleep the driver puts the
  peripheral in its sense mode and activates it again, then sends it to idle or sleep, where it
  answers the next ALL_REQ or SENS_REQ itself.
  `CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON` keeps it on instead (a
  damaged frame then ends the selection). The driver keeps one 257-byte buffer for the
  peripheral's EasyDMA.
- **Power.** The peripheral is disabled when nothing listens. Listening
  without a field it waits in its sense mode with the crystal oscillator
  off; the oscillator runs from a field detected to that field lost.
  Device PM: suspend is refused while the radio is claimed; with runtime PM
  the claim holds a reference.
- Not with Nordic's NFC platform library (`CONFIG_NFC_PLATFORM`): the build
  fails if both are enabled. No poll, no caller parity, no low-power card
  detection.

The tests run against a model of the peripheral (`nfct_model.c`) on
`mps2/an385`; `tests/hw/nfct_check` builds for `nrf54lm20dk/nrf54lm20b/cpuapp`
with Zephyr 4.5 and with the nRF Connect SDK v3.4.1. Nothing of it has run on
hardware yet.

## Build and test

Inside a Zephyr 4.5 workspace, with the Zephyr SDK (its toolchain for
`arm-zephyr-eabi`) and `qemu-system-arm` installed. The tests and the
samples run in QEMU on two Cortex-M3 boards, `qemu_cortex_m3` and
`mps2/an385`; each `testcase.yaml` and `sample.yaml` names the one it runs
on. Every suite and sample with the emulated chip runs on `mps2/an385`: one
emulated chip keeps about 75 KB of state (its logs of SPI frames and of
what went on air), more than the 64 KB of RAM `qemu_cortex_m3` has.

```bash
west twister -T /path/to/zephyr-nfc-stack/tests -T /path/to/zephyr-nfc-stack/samples \
  -p qemu_cortex_m3 -p mps2/an385
```

The module also builds on Zephyr 4.4 as shipped in nRF Connect SDK v3.4;
`include/nfc_stack/compat.h` maps the few names that differ, and
`CONTRIBUTING.md` says how to use it. A workspace module that binds the
same devicetree compatibles as this one must be left out of the build
(`-DZEPHYR_MODULES=` with the list without it).

`scripts/verify.sh` runs the same, with warnings as errors, and the other
checks; `CONTRIBUTING.md` says how to use it.

On `mps2/an385` the emulated chip sits on Zephyr's emulated SPI controller,
with its IRQ line on Zephyr's emulated GPIO controller, which
`tests/support/emul_buses.dtsi` adds to the board; each suite's
`boards/mps2_an385.overlay` puts its chips on them. Each
`boards/mps2_an385.conf` also sets two things the suites need on this
board: a 64-bit cycle counter for the emulated chip's air log
(`CONFIG_CORTEX_M_SYSTICK_64BIT_CYCLE_COUNTER`), and QEMU's instruction
counter at 1 ns an instruction (`CONFIG_QEMU_ICOUNT_SHIFT=0`), so that the
code between two timed points takes next to no emulated time, as the
suites' timing windows expect.

The suites of the NCI core and the PN7160 chip part are `tests/nci/` (the
core on stub chip parts with no bus), `tests/drivers/pn7160/` (the chip
part on the emulated PN7160) and `tests/build/pn7160/` (builds only); those
of the NCI backend are `tests/nci_backend/` (the backend on the emulated
PN7160 with NFC-A targets in its field) and `tests/integration/pn7160_ndef/`
(the public calls down to the emulated PN7160). The
emulated PN7160 sits on Zephyr's emulated I2C controller, which each such
suite's `boards/mps2_an385.overlay` adds, or on the emulated SPI controller.
To run only these:

```bash
west twister -T /path/to/zephyr-nfc-stack/tests/nci \
  -T /path/to/zephyr-nfc-stack/tests/drivers/pn7160 \
  -T /path/to/zephyr-nfc-stack/tests/build/pn7160 \
  -T /path/to/zephyr-nfc-stack/tests/nci_backend \
  -T /path/to/zephyr-nfc-stack/tests/integration/pn7160_ndef -p mps2/an385
```

To add a new NFC chip, see [doc/porting.md](doc/porting.md).

## Known limits

The emulated ST25R3916 holds its lock while it calls a listener's
callbacks, which trips the spinlock validation Zephyr 4.4 enables by
default in two suites, so those suites run on Zephyr 4.5 only.

## How this code is written

See [PROVENANCE.md](PROVENANCE.md). In short: from public documents, and
every file names the documents it was written from.

## Licence

Apache-2.0. See [LICENSE](LICENSE).
