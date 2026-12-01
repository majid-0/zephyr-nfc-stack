<!--
Copyright (c) 2026 zephyr-nfc-stack contributors
SPDX-License-Identifier: Apache-2.0
Sources: none
-->

# Provenance

This file says where the code in this repository comes from and how it is
written. It is updated in the same change as any file it describes.

## Who writes it

The code is written by an AI coding assistant under the owner's
direction. The owner reads and signs off every file before it is published.

## Rules

1. **Allowed inputs:** public datasheets, user manuals and standards; this
   repository's own interface headers; this repository's own tests.
2. **Code and tests are written from the specifications and data sheets,
   never from another implementation:** vendor source code, including NXP's
   NCI example library, ST's RFAL and the Flipper Zero firmware, any other
   driver or stack for these chips, and the owner's earlier implementations
   below. Those who write the code and tests do not open them. Since
   2026-11-16 only a separate reader, who writes no code or tests
   here, looks at them, and passes on what they do in a named case in plain
   words, with no code, names, structure or values. That raises a question;
   the documents or the bench settle it, and anything it suggests is a
   candidate for the bench, never a source. Nothing is ported from older
   repositories.
3. **Tests first,** written from the documents.
4. **Every constant cites its document and section.** A value with no citable
   source is tuned on the bench and recorded as tuned.
5. **Every file** starts with a copyright line, an SPDX licence identifier and
   a `Sources:` line naming the documents it was written from.
   `scripts/check_headers.sh` checks that the three lines are present.

## Earlier work

The owner has two earlier, private implementations for the same chips. One
follows NXP's NCI example library. The other was taken from the Flipper Zero
firmware, which is licensed under GPL-3.0, and parts of it follow ST's RFAL.
They are not published and nothing is imported from them. They serve to
compare behaviour: on hardware, and since 2026-11-16 through the
separate reader of rule 2 alone, who describes in plain words what they do in a case
the documents leave open or where this stack may be wrong. What is found that way is settled
from the documents, which stay the only source a file names. A value tuned
on the bench may have been tried first because such code uses it; it is
recorded as tuned, with the run that confirmed it.

The assistant and the owner have both read those implementations, and the
assistant has read parts of the vendor code while comparing them. This
repository is therefore traceable to documents, file by file, but it is not a
clean-room implementation.

No file from the earlier work is ported into this repository. A comparison
can show that a file matches a known source; it cannot show that a file has
none.

## What each part was written from

| Part | Sources |
|---|---|
| `include/nfc_stack/` except `ndef.h`, `ndef_wkt.h`, `rf.h` and `ce.h`, what `rw.h` says about tags, and what the error table of `errors.h` says about tags, NDEF messages and Text and URI payloads (their Sources lines name the sections, or the header that states them), `subsys/nfc_stack/core/` except `listen_be.c`, `subsys/nfc_stack/backend/backend.h`, `tests/core/` except `test_rw_ndef.c`, `tests/support/` except the card and tag models and the NDEF record writer, `scripts/` | None: the stack's own interfaces, its discovery pump and stop protocol, argument checks and test scaffolding. No protocol or chip content besides what those two Sources lines name |
| `drivers/nfc/st25r3916/`, `dts/bindings/nfc/st,st25r3916*.yaml`, `tests/drivers/st25r3916/` | ST DS12484 Rev 8 (ST25R3916, ST25R3917) and ST DS13541 Rev 11 (ST25R3916B, ST25R3917B, ST25R3919B), the Wake-up mode of `st25r3916_wake_up.c` from DS12484 section 4.2.5 and Tables 21, 64, 103 to 105 and 109 (DS13541 section 4.2.4 for the ST25R3916B's reference), its difference threshold chosen; NFC Forum Digital Protocol 2.3 (2021-08-03) section 3.1 for the bit duration in the chip's start-detection delay, sections 6.3.2 and 6.3.3 for the bit stream of caller-parity frames, and Activity 2.3 (2023-02-03) Req 7.1.1.4 for a departure the public header states |
| `subsys/nfc_stack/backend/digital/`, `subsys/nfc_stack/backend/digital_dt.c`, `tests/backend/digital/`, `tests/backend/digital_fake/`, `tests/support/nfca_card*`, `tests/support/isodep_card*` | NFC-A, the poll activities and the Type 2 exchange: NFC Forum Digital Protocol 2.3 (2021-08-03) and Activity 2.3 (2023-02-03), with the Type 2 command codes, the sector a tag is in after power-up and the states of a tag around SECTOR SELECT (its Appendix D) from Type 2 Tag Operation 1.1 (2011-05-31), and the Type 2 waits, the ACK and NACK values and the SECTOR SELECT passive ACK from Digital Protocol 1.0 (2010-11-17) section 9, which no current document on hand gives. ISO-DEP: NFC Forum Digital Protocol 2.3 (2021-08-03), with Activity 2.3 (2023-02-03) for its activation and release |
| `subsys/nfc_stack/backend/digital/digital_isodep.*` (ISO-DEP for Type 4A cards; this row, not the one above, for these files) | NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 1.11, 4.1, 5, 6, 14 and 16 and Appendix B, and Activity 2.3 (2023-02-03) for the activation and deactivation steps |
| `subsys/nfc_stack/tag/t2t.*`, `tests/tag/t2t/`, `tests/support/t2t_tag*`, `tests/support/t2t_card*`, `tests/integration/t2t_ndef/`, `tests/core/src/test_rw_ndef.c` | NFC Forum Type 2 Tag Operation 1.1 (2011-05-31), SECTOR SELECT and the sectors beyond the first 1024 bytes included; Digital Protocol 2.3 (2021-08-03) section 12 for the Type 2 frames (sections 12.1 to 12.5, the 4-bit answer frame among them) and the recovery after an error (Req 12.6.1.2; the tag states in its NOTE are those of the Type 2 Tag Technical Specification it refers to, not of Type 2 Tag Operation 1.1); Digital Protocol 1.0 section 9 for the ACK value, the Type 2 waits and the passive acknowledgement of SECTOR SELECT (Req 9.8.3.3, PAT_T2T,SL,MAX in Table 118, from which the wait after packet 2 is a stated departure) |
| `subsys/nfc_stack/tag/t4t.*`, `tests/tag/t4t/`, `tests/support/t4t_tag*`, `tests/core/src/test_rw_ndef_t4t.c`, and the Type 4 content of `tests/integration/t4t_ndef/` and `tests/support/t4t_isodep_app*` | NFC Forum Type 4 Tag Operation 3.0 (2014-01-23), as a reader and writer of mapping version 2.x; for the check of the exchange timeout in `t4t.h`, Digital Protocol 2.3 (2021-08-03) sections 14.8.1 and 16.3.2 and Req 16.2.5.2 |
| `subsys/nfc_stack/tag/t5t.*`, `tests/tag/t5t/`, `tests/support/t5t_tag*` | NFC Forum Type 5 Tag Technical Specification 1.0 (2018-04-27), as a reader and writer of mapping version 1.x; NFC Forum Digital Protocol 2.3 (2021-08-03) chapter 9 for the NFC-V frames and the UID, section 18.6 and Appendix B for the waits and the recovery the timeout is checked against; ISO/IEC 15693-3:2019 for the UID order and the extended commands (Type 5 Tag 1.0 refers to the 2009 edition, which is not on hand; the 2019 clauses are cited) |
| `tests/integration/t4t_ndef/`, `tests/support/t4t_isodep_app*`, besides their Type 4 content | NFC Forum Digital Protocol 2.3 (2021-08-03) sections 14 and 16 |
| `include/nfc_stack/ndef.h`, `subsys/nfc_stack/ndef/ndef.c`, `tests/ndef/`, `tests/support/ndef_raw*` | NFC Forum NDEF 1.0 (2006-07-24) and NFC Forum RTD 1.0 (2006-07-24); the sections are on each file's Sources line |
| `include/nfc_stack/ndef_wkt.h`, `subsys/nfc_stack/ndef/wkt.c`, `tests/ndef_wkt/` | NFC Forum Text RTD 1.0 (2006-07-24) and NFC Forum URI RTD 1.0 (2006-07-24); NFC Forum NDEF 1.0 (2006-07-24) section 3.2.9 for the range of a payload length, and for the tests also section 3.2 for the whole records some of them check; IETF RFC 3629 (November 2003) section 4 for what is valid UTF-8, a definition this stack chose because the URI RTD names none. `tests/ndef_wkt/` was written blind, from the header and the documents, without sight of `wkt.c`. The sections are on each file's Sources line |
| `include/nfc_stack/rf.h`, `subsys/nfc_stack/rf/rf.c`, `subsys/nfc_stack/rf/rf_provider.h`, `subsys/nfc_stack/rf/Kconfig` | NFC Forum Digital Protocol 2.3 (2021-08-03) sections 3.1 and 3.2, 6.3 to 6.8, 6.10, 7.3 to 7.6, 8.3 to 8.6, 9.3 to 9.7 and 14.6.2 (frame formats, EoD, divisors, reply timing and the listen identities); NFC Forum Activity 2.3 (2023-02-03) sections 3.3, 6.2.1.13, 6.6.1, 6.10.1 and 6.14.1 (collision avoidance, the System Code match, the listen states); NFC Forum NCI 2.0 sections 5.3, 6.1.8 to 6.1.11, 7.3, 8.2.1 and 8.2.4.2 (the shapes of identities, events, activation and the frame tier); the sections are on each file's Sources line. The dispatch layer holds no chip code |
| `subsys/nfc_stack/rf/rf_st25r3916.c`, `tests/rf/st25r3916/` | ST DS12484 Rev 8 and DS13541 Rev 11, section 4.3.1 (FIFO), Tables 48 to 51 (the timers), DS12484 Table 27 and DS13541 Table 28 (caller parity, reader modes only), as the chip layer's header states them; NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3.2 to 6.3.4 and 6.4 (short, standard and bit oriented SDD frames, CRC_A), Tables 7, 8, 22 and 23 (ALL_REQ, SENS_REQ, FDT_A,LISTEN,MIN), and for the tests sections 6.6 to 6.8 (SENS_REQ, SDD_REQ, SEL_REQ); Type 2 Tag Operation 1.1 section 5 for the READ a test sends. The mask receive time and the start-detection delay are bench-tuned values, kept here since the digital backend moved onto `rf.h`; low-power card detection is the chip layer's Wake-up mode |
| `drivers/nfc/nfct/`, `include/nfc_stack/drivers/nfct.h`, `subsys/nfc_stack/rf/rf_nfct.c`, `tests/drivers/nfct/`, `tests/rf/nfct/`, `tests/support/nfct_model.dtsi`, `tests/hw/nfct_check/` | Nordic nRF54LM20A/B Datasheet v1.0 (4539_001), sections 8.1.6 to 8.1.10 (tasks, events, shortcuts, interrupts) and 8.13 (NFCT: states, EasyDMA, frame assembler and disassembler, frame timing controller, collision resolution, registers); NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 6.3, 6.4, 6.6 to 6.10 and Appendix B.2 (NFC-A frames, CRC_A, the commands of collision resolution, SLP_REQ, FDTA,LISTEN); NCI 2.0 section 6.1.8 (Table 33); for `tests/hw/nfct_check`, Type 2 Tag Operation 1.1 sections 2.1, 2.3, 5.1 and 5.4. Register access in `nfct_hw_soc.c` is plain 32-bit reads and writes at the datasheet's offsets, which are checked at build time against the register structure of the SoC headers of Zephyr's hal_nordic module (BSD-3-Clause), whose `hal/nrf_nfct.h` and `hal/nrf_clock.h` it includes for that structure and for feature macros only; the crystal oscillator is requested through Zephyr's nRF clock control API. No NFC driver or library of Nordic's (the nrfx NFCT driver, the NFC libraries of the nRF Connect SDK) was opened. Where the datasheet leaves the peripheral's behaviour open, the model makes a choice and says so in a comment; those choices are bench questions, not facts |
| `include/nfc_stack/ce.h`, `subsys/nfc_stack/ce/` (the engine `ce_engine.c` too), `tests/ce/` | NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1, 2.1.2, 2.2.2, 2.3, 5.1 to 5.4, 6.1 and Appendix D (the tag's memory, lock bits, commands and listen states); NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.8.2, 6.9, 12.3, 12.4 and 12.6 (SEL_RES of a Type 2 tag, SLP_REQ, the 4-bit answer frame, the tag's state after an error in the NOTE of Req 12.6.1.2); Digital Protocol 1.0 (2010-11-17) Tables 51 and 53 to 56 for the command codes and the ACK and NACK values, which no current document on hand gives; NFC Forum Activity 2.3 (2023-02-03) sections 6.6 and 6.7 (ACTIVE_A, SLEEP_A). What the documents leave open (a READ past the end of the image, which NACK value, a value of the static lock bytes with some bits set, how the default dynamic lock bits map to bytes) is marked as chosen in `ce.h`. The test of the reader end to end drives the stack's own Type 2 tag layer (`subsys/nfc_stack/tag/t2t.c`) as the reader. The Type 4A tag (`ce_isodep.c`, `ce_t4t.c`): NFC Forum Digital Protocol 2.3 sections 1.11, 6.9, 14.6, 14.8, 16.1 and 16.2 and Appendix B.7 and B.9 (RATS, the ATS, frame sizes, waiting times and the ISO-DEP block rules, listen side; Tables 20, 54 to 63, 74 to 78, 114, 116); NFC Forum Activity 2.3 sections 6.6 and 6.10 (ACTIVE_A, CARD_EMULATOR_4A); ISO/IEC 14443-4:2018 sections 5.4 to 5.7, 7.2.2, 7.6 and 8.1 for what Digital leaves out (PPS, the PCB coding errors, CID, the PICC rules 11 to 13); NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2, 5.1, 5.1.2.1, 5.2 and 5.5 (the CC, the NDEF file, the commands); ISO/IEC 7816-4:2020 sections 5.6, 11.3.2 and 11.3.3 for the status words Type 4 Tag Operation leaves to it. The choices (FWI from the radio's reply time, the file identifier E104h, which status word for each refusal, PPS handling, an I-block with the card's own number) are marked as chosen in `ce.h`. The test reader of `tests/ce/src/t4t_poller.c` is written from the poll side of Digital 2.3; the end-to-end tests drive the stack's own Type 4 tag layer (`subsys/nfc_stack/tag/t4t.c`) through it |
| `samples/tag_scan/` | NFC Forum Type 2 Tag Operation 1.1 sections 2 and 5.1 (the READ command and the block layout) and Digital Protocol 1.0 section 9.9 (the wait for a READ) |
| `samples/ndef_rw/` | NFC Forum NDEF 1.0 (2006-07-24) sections 2.3.1, 2.3.3 and 3.2 and Table 1, and NFC Forum RTD 1.0 (2006-07-24) sections 2.2 and 3, for the records it prints and the message it writes (README); NFC Forum Text RTD 1.0 (2006-07-24) sections 3.2.1 and 3.4 and NFC Forum URI RTD 1.0 (2006-07-24) sections 3.2.1, 3.2.2 and 3.2.3, only as `ndef_wkt.h` states them, for the Text and URI records it prints and writes; NFC Forum Type 4 Tag Operation 3.0 (2014-01-23), only as `rw.h` states it, for the meaning of each code on a Type 4 tag |
| `subsys/nfc_stack/nci/` (the core, `nci.h` and `nci.c`, and the emulated NCI controller, `nci_emul.*`), `tests/nci/` | NFC Forum NCI 2.0: sections 1.11, 3.2 to 3.6 (messages, packets, segmentation and reassembly, logical connections), 4.1 to 4.3 (reset, initialisation, configuration), 4.4.4 (credits), 5.2.5 (the RF interface a failed Sleep deactivation leaves active), 7.3.1 and 7.3.2 (the fields of RF_INTF_ACTIVATED_NTF the core reads, and RF_DEACTIVATE_NTF), 12, 12.2 and 12.3.1 (the transport and the controller's request line), and the Tables named on each file's Sources line. No chip document: the core names no chip, which `scripts/check_gates.sh` checks |
| `drivers/nfc/pn7160/` (the chip part and its emulated personality, `pn7160_emul.*`), `include/nfc_stack/drivers/pn7160.h`, `dts/bindings/nfc/nxp,pn7160*.yaml`, `tests/drivers/pn7160/` | NXP PN7160/PN7161 data sheet Rev 4.2 (pins, power states, host interfaces, timings, the model ID) and NXP UM11495 Rev 1.8 (host interface framing, reset and initialisation, the proprietary activation, the clock and supply configuration and the parameters of Table 98, the chapter 11 note on EEPROM writes, the chip's own notifications; for the description the NCI backend reads, the device limit and discovery period of Table 14 and the presence notification of Table 73); the sections are on each file's Sources line, with NFC Forum NCI 2.0 for the messages they extend. The emulated controllers and both suites were first written from the same documents without sight of the core's and the chip part's code. The SPI transport is built and has run on the emulated chip only. The response, configuration-write and credit bounds and the count of resends are chosen, not taken from a document, and are marked so |
| `subsys/nfc_stack/nci/nci_backend.*`, `subsys/nfc_stack/nci/nci_emul_rf.*` | NFC Forum NCI 2.0: sections 4.3 (configuration), 5.2 (the RF state machine, its listen states 5.2.6 and 5.2.7), 6.1.8, 6.1.9 and 6.1.12 (the Listen A, Listen B and Listen ISO-DEP parameters), 6.2 (RF interface mapping), 6.3 (Listen Mode Routing), 7.1 to 7.3 (discovery, select, activation and deactivation), 8.2 (the Frame RF Interface) and 8.3 (the ISO-DEP RF Interface, poll and listen sides), and the Tables named on each file's Sources line; NFC Forum Digital Protocol 2.3 (2021-08-03) for SLP_REQ, the nfcid10 values and the longest frame waiting time; Digital Protocol 1.0 (2010-11-17) for the ACK value; Type 4 Tag Operation 3.0 (2014-01-23) for the longest short APDU. No chip document: what a chip does differently comes from the chip part's description, and `scripts/check_gates.sh` checks that nothing here names a chip. The candidate and sleep list sizes and the forget time are chosen and marked so. Every start, poll and listen, resets with Keep Configuration, and the listen side writes only differing parameters (reading them one by one when the controller lacks one), and starts again after a write to a controller whose description says its configuration is non-volatile (the PN7160's chip part says so from UM11495 chapter 11). The NFC-B identity left to the controller and LI_A_RATS_TC1 without DID are chosen and marked so |
| The activation data of `stack.h` (`nfcs_target_nfca()`, `nfcs_target_iso_dep()`) and where the backends fill it, `tests/backend/conformance/lib/be_conf_activation.c`, the `test_activation.c` of `tests/integration/t4t_ndef/` and `tests/integration/pn7160_ndef/` | NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Tables 9 to 11, Req 6.6.3.9), 6.8.2 (SEL_RES) and 14.6.2 (the RATS Response, Table 58, Reqs 14.6.2.4 to 14.6.2.6); NFC Forum NCI 2.0 sections 7.1 (Table 68) and 8.3.2 (Table 95). The bound of 19 bytes from T0 on and the cut of a longer RATS Response are chosen and stated in `stack.h` |
| The frame tap and the event listener of `stack.h` (`nfcs_set_frame_tap()`, `nfcs_set_event_cb()`), the tap of `rf_provider.h` (`nfcs_rf_tap_set()`) and of the two backends, `tests/backend/direct_digital/`, `tests/backend/direct_nci/`, `tests/core/src/test_event_tap.c` | Written for this stack. What a frame is follows `rf.h` (struct nfcs_rf_frame) on the host and NFC Forum NCI 2.0 sections 8.2.1.1 and 8.2.1.2 (the Frame RF Interface data and its Status octet) and 8.3 on a controller |
| `nfcs_rw_reactivate()` (`rw.h`), `NFCS_RELEASE_FIELD_RESET` (`stack.h`), the reactivate op and the field reset of the digital and NCI backends, `tests/backend/direct_digital/src/test_reactivate.c`, `tests/backend/direct_nci/src/test_reactivate.c`, `tests/core/src/test_reactivate.c` | NFC Forum Activity 2.3 (2023-02-03) section 9.4 (Device Activation), Req 6.6.1.5 (OTHER in ACTIVE_A) and Req 7.1.1.1 with Appendix C Table 26 (tFIELD_OFF, 5.1 ms); NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.2, 6.8, 14.6 and 16.2.7; NFC Forum NCI 2.0 sections 5.2.1, 5.2.4, 5.2.5, 7.2 and 8.2.3.3. The wait for the activation after RF_DISCOVER_SELECT_RSP is chosen |
| `nfcs_rw_t3t_poll()` (`rw.h`), `nfcs_act_nfcf_poll()`, the t3t_poll op of the digital and NCI backends, NFC-F poll in the NCI backend and in the emulated controller (`nci_emul_rf.*`), the second system of `tests/support/nfcf_card.*`, `tests/backend/direct_digital/src/test_t3t_poll.c`, `tests/backend/direct_nci/src/test_t3t_poll.c` | NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.4 (LEN), 8.6.1 and 8.6.2 (SENSF_REQ, SENSF_RES, Tables 42 to 48), 8.7.1; NFC Forum NCI 2.0 sections 8.2.1.1, 8.2.1.2 (NFC-F data with LEN), 8.2.2.2 (Table 93), Tables 27, 72, 129, 131, 132, 133, 139. A card holding two systems answering for the one named is chosen: Digital 2.3 Req 8.6.1.6 defers to JIS X 6319-4, which is not on hand. The wait for RF_T3T_POLLING_NTF and the FFh FFh in place of a missing RD are chosen |
| `subsys/nfc_stack/core/listen_be.c` | Card emulation on a backend: Digital Protocol 2.3 Table 20 (SEL_RES of a Type 4A tag) and NCI 2.0 section 8.3.3; the NDEF Tag Application is `ce/ce_t4t.c`, above |
| `subsys/nfc_stack/backend/nci_dt.c`, `tests/nci_backend/`, `tests/integration/pn7160_ndef/`, `tests/integration/pn7160_ce/`, `tests/support/nci_rf_tags.*` | The backend's contract (`nci_backend.h`) and the stack's (`stack.h`, `rw.h`, `xfer.h`); the tests' constants from the documents their Sources lines name (NCI 2.0, Digital Protocol 2.3 and 1.0, Type 2 Tag Operation 1.1, Type 4 Tag Operation 3.0, UM11495 Rev 1.8 for the emulated chip's description) |
| `drivers/nfc/skelfe/`, `drivers/nfc/skelnci/`, `include/nfc_stack/drivers/skelfe.h`, `subsys/nfc_stack/rf/rf_skelfe.c`, `dts/bindings/nfc/vnd,skel*.yaml`, `tests/rf/skelfe/`, `tests/drivers/skelnci/` | None: two invented chips, whose register map (`skelfe_reg.h`) and facts (`skelnci.h`) stand in for a data sheet and are chosen; written against the interfaces of this repository (`rf_provider.h`, `nci.h`, `nci_emul.h`, the conformance suites) |
| `tests/build/pn7160/` | None: a build of the core and the chip part |
| `tests/build/three_radios/`, `tests/integration/three_radios/`, `tests/support/three_radios.dtsi` | None for the build and the devicetree; for the run test, NFC Forum Digital Protocol 2.3 (2021-08-03) Req 6.8.2.3 (SEL_RES of a Type 2 tag) and Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ), as its Sources line names them |
| `LICENSE` | The Apache License 2.0 text, as distributed with Zephyr 4.5.0 |

## How it is written

Every part follows the same order:

1. A cited digest of the document's sections is made first. The digests are
   not in this repository.
2. The contract comes next: the public or internal header, Kconfig and
   bindings, with the points the documents leave open settled and marked
   as chosen.
3. Then two halves that cannot see each other's files: the implementation on
   one side, and on the other a model of the far end (the emulated chip, a
   card or tag model, a fake radio) with the tests, written from the other
   side of the same documents.
4. The result is reviewed against the documents' pages, for correctness and
   against Zephyr's rules, and the findings are applied. Some parts also had
   a run of deliberate faults to find what the tests did not cover.

A few parts were written in one pass without separate halves: the NFC-B, NFC-F and NFC-V frames of the ST25R3916 chip
layer and its emulated cards, and the NCI backend with the RF side of the
emulated controller.

Where the datasheets are silent or contradict themselves, the emulated chips
pick a behaviour and list it as an assumption (for the ST25R3916, under
"Assumptions" at the top of `st25r3916_emul.c`). An assumption later seen on a
chip is marked so where it is stated. Values tuned on the bench are marked as
tuned, with the run that confirmed them. What has run on hardware, and on which
Zephyr tree, is in [doc/status.md](doc/status.md); everything else has run on
`qemu_cortex_m3` and `mps2/an385` only.

Files ported from the earlier work: none, and none will be.

Third-party material included: none besides the licence text.

## Tools

Formatting follows Zephyr's `.clang-format`; style is checked with Zephyr's
`checkpatch.pl` and its options. Neither file is copied into this repository.
