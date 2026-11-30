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
| `include/nfc_stack/` except `ndef.h`, `ndef_wkt.h`, `rf.h` and `ce.h`, what `rw.h` says about tags, and what `stack.h`'s error table says about tags, NDEF messages and Text and URI payloads (their Sources lines name the sections, or the header that states them), `subsys/nfc_stack/core/` except `listen_be.c`, `subsys/nfc_stack/backend/backend.h`, `tests/core/` except `test_rw_ndef.c`, `tests/support/` except the card and tag models and the NDEF record writer, `scripts/` | None: the stack's own interfaces, its discovery pump and stop protocol, argument checks and test scaffolding. No protocol or chip content besides what those two Sources lines name |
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
| The activation data of `stack.h` (`nfcs_target_nfca()`, `nfcs_target_iso_dep()`) and where the backends fill it, `tests/backend/digital/src/test_activation_data.c`, `tests/nci_backend/src/test_activation_data.c`, the `test_activation.c` of `tests/integration/t4t_ndef/` and `tests/integration/pn7160_ndef/` | NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Tables 9 to 11, Req 6.6.3.9), 6.8.2 (SEL_RES) and 14.6.2 (the RATS Response, Table 58, Reqs 14.6.2.4 to 14.6.2.6); NFC Forum NCI 2.0 sections 7.1 (Table 68) and 8.3.2 (Table 95). The bound of 19 bytes from T0 on and the cut of a longer RATS Response are chosen and stated in `stack.h` |
| The frame tap and the event listener of `stack.h` (`nfcs_set_frame_tap()`, `nfcs_set_event_cb()`), the tap of `rf_provider.h` (`nfcs_rf_tap_set()`) and of the two backends, `tests/backend/direct_digital/`, `tests/backend/direct_nci/`, `tests/core/src/test_event_tap.c` | Written for this stack. What a frame is follows `rf.h` (struct nfcs_rf_frame) on the host and NFC Forum NCI 2.0 sections 8.2.1.1 and 8.2.1.2 (the Frame RF Interface data and its Status octet) and 8.3 on a controller |
| `nfcs_rw_reactivate()` (`rw.h`), `NFCS_RELEASE_FIELD_RESET` (`stack.h`), the reactivate op and the field reset of the digital and NCI backends, `tests/backend/direct_digital/src/test_reactivate.c`, `tests/backend/direct_nci/src/test_reactivate.c`, `tests/core/src/test_reactivate.c` | NFC Forum Activity 2.3 (2023-02-03) section 9.4 (Device Activation), Req 6.6.1.5 (OTHER in ACTIVE_A) and Req 7.1.1.1 with Appendix C Table 26 (tFIELD_OFF, 5.1 ms); NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.2, 6.8, 14.6 and 16.2.7; NFC Forum NCI 2.0 sections 5.2.1, 5.2.4, 5.2.5, 7.2 and 8.2.3.3. The wait for the activation after RF_DISCOVER_SELECT_RSP is chosen |
| `nfcs_rw_t3t_poll()` (`rw.h`), `nfcs_act_nfcf_poll()`, the t3t_poll op of the digital and NCI backends, NFC-F poll in the NCI backend and in the emulated controller (`nci_emul_rf.*`), the second system of `tests/support/nfcf_card.*`, `tests/backend/direct_digital/src/test_t3t_poll.c`, `tests/backend/direct_nci/src/test_t3t_poll.c` | NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.4 (LEN), 8.6.1 and 8.6.2 (SENSF_REQ, SENSF_RES, Tables 42 to 48), 8.7.1; NFC Forum NCI 2.0 sections 8.2.1.1, 8.2.1.2 (NFC-F data with LEN), 8.2.2.2 (Table 93), Tables 27, 72, 129, 131, 132, 133, 139. A card holding two systems answering for the one named is chosen: Digital 2.3 Req 8.6.1.6 defers to JIS X 6319-4, which is not on hand. The wait for RF_T3T_POLLING_NTF and the FFh FFh in place of a missing RD are chosen |
| `subsys/nfc_stack/core/listen_be.c` | Card emulation on a backend: Digital Protocol 2.3 Table 20 (SEL_RES of a Type 4A tag) and NCI 2.0 section 8.3.3; the NDEF Tag Application is `ce/ce_t4t.c`, above |
| `subsys/nfc_stack/backend/nci_dt.c`, `tests/nci_backend/`, `tests/integration/pn7160_ndef/`, `tests/integration/pn7160_ce/`, `tests/support/nci_rf_tags.*` | The backend's contract (`nci_backend.h`) and the stack's (`stack.h`, `rw.h`, `xfer.h`); the tests' constants from the documents their Sources lines name (NCI 2.0, Digital Protocol 2.3 and 1.0, Type 2 Tag Operation 1.1, Type 4 Tag Operation 3.0, UM11495 Rev 1.8 for the emulated chip's description) |
| `drivers/nfc/skelfe/`, `drivers/nfc/skelnci/`, `include/nfc_stack/drivers/skelfe.h`, `subsys/nfc_stack/rf/rf_skelfe.c`, `dts/bindings/nfc/vnd,skel*.yaml`, `tests/rf/skelfe/`, `tests/drivers/skelnci/` | None: two invented chips, whose register map (`skelfe_reg.h`) and facts (`skelnci.h`) stand in for a data sheet and are chosen; written against the interfaces of this repository (`rf_provider.h`, `nci.h`, `nci_emul.h`, the conformance suites) |
| `tests/build/pn7160/` | None: a build of the core and the chip part |
| `tests/build/three_radios/`, `tests/integration/three_radios/`, `tests/support/three_radios.dtsi` | None for the build and the devicetree; for the run test, NFC Forum Digital Protocol 2.3 (2021-08-03) Req 6.8.2.3 (SEL_RES of a Type 2 tag) and Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ), as its Sources line names them |
| `LICENSE` | The Apache License 2.0 text, as distributed with Zephyr 4.5.0 |

### How the ST25R3916 chip layer was written

- The register tables and the host-interface sections of the two datasheets
  were first extracted into structured notes: names, addresses, bit positions,
  default values, command codes, each with its table number. The notes are not
  in this repository.
- `st25r3916_reg.h` and `st25r3916_emul_regs.h` were produced from those notes
  by a script and are maintained by hand from here on. Register and bit names
  are the datasheets' own titles and bit names in upper case, so each can be
  looked up there.
- Each part of the chip layer is written in two halves by separate assistant
  sessions that cannot see each other's files, each from the datasheets and
  the shared interface headers: the driver (`st25r3916.c`, `st25r3916_bus.c`,
  `st25r3916_irq.c`, `st25r3916_power.c`, `st25r3916_rf.c`) on one side,
  the emulated chip and the tests (`st25r3916_emul.c`,
  `tests/drivers/st25r3916/`) on the other.
  The interface headers (`st25r3916_bus.h`, `st25r3916_irq.h`,
  `st25r3916_priv.h`, `<nfc_stack/drivers/st25r3916.h>`) are written first.
- A third session then reviews the result against the datasheet text, and
  its findings are applied before the next part starts. So far: SPI frames
  and identity check; interrupt service, bring-up and power management;
  field and NFC-A frames as a reader.
- The protocol code above the chip layer is written the same way from the
  NFC Forum Digital Protocol 1.0 and Activity 1.0 specifications. A cited
  digest of the sections is made first, then the contract headers
  (`subsys/nfc_stack/backend/digital/*.h`), then two halves that cannot see
  each other's files: the implementation, written from the poller's side,
  and a model of a card (`tests/support/nfca_card.c`) with the tests,
  written from the listener's side of the same documents. So far: NFC-A
  discovery, collision resolution, activation and Type 2 exchange. A
  further session reviewed it against the specification text, reading the
  flow charts and state tables from the page images, and its findings are
  applied.
- Its NFC-A, activity and Type 2 parts were then moved to Digital Protocol
  2.3 and Activity 2.3. A review mapped every citation of the old versions
  to its place in the new ones and listed what changed; the code was
  re-cited from that map and changed where the new versions ask for it (the
  wait after SLP_REQ, the SLP_REQ and ALL_REQ that frame collision
  resolution, the SENS_RES check, the retry and recovery of a Type 2
  command, the non-unique identifier). The Type 2 waits and the ACK and
  NACK values keep their Digital Protocol 1.0 citation, since the Type 2
  Tag specification that now holds them is on hand only in version 1.1,
  which refers back to Digital Protocol for them.
- ISO-DEP for Type 4A cards was added to that backend the same way, from
  Digital Protocol 1.0 sections 11 and 13: the implementation on one side,
  a model of a card (`tests/support/isodep_card.c`) and the tests on the
  other. Further sessions reviewed it for correctness, against the
  specification's pages and against Zephyr's rules, and the findings are
  applied. A run of deliberate faults was then used to find what the tests
  did not cover, and tests were added for what it found. The ISO-DEP code
  (`digital_isodep.*`) was then moved to Digital Protocol 2.3 from a review
  of what changed between the two versions: its waits, the checks of a
  card's blocks and the retry after an extension request follow 2.3, and
  every citation names 2.3. Its activation and release steps were then
  re-cited to Activity 2.3.
- The tag layers follow the same order. So far: the Type 2 tag layer
  (`subsys/nfc_stack/tag/t2t.c`), with a model of a tag's memory
  (`tests/support/t2t_tag.c`) and the tests on the other side. Further
  sessions reviewed it for correctness, against the specification's pages
  and against Zephyr's rules, and a run of deliberate faults was used to
  find what the tests did not cover; the findings are applied. And the
  Type 4 tag layer (`subsys/nfc_stack/tag/t4t.c`), with a model of a tag's
  files (`tests/support/t4t_tag.c`): reviewed for correctness, against the
  specification's pages and against Zephyr's rules, findings applied, and
  covered by the same run of deliberate faults. Type 2 tags above 1 KB
  (SECTOR SELECT in the tag layer, and the backend selecting the sector
  again before it resends a READ or WRITE after its recovery) were added
  the same way: the contract headers first, with the points they left open
  settled from the documents' pages, then the implementation and, on the
  other side, the sectors in the tag and card models with the tests. ISO-DEP and the
  Type 4 tag layer are tested together in `tests/integration/t4t_ndef/`,
  through the chip layer down to the emulated chip.
- The length of the NDEF message and the read of a byte range of it
  (`nfcs_rw_ndef_len()` and `nfcs_rw_read_ndef_range()` in `rw.h`, and the
  calls below them in `t2t.*` and `t4t.*`) were added the same way, from
  Type 2 Tag Operation 1.1 (the L field, section 2.3; detection and the
  read procedure, sections 6.4.1 and 6.4.2) and Type 4 Tag Operation 3.0
  (NLEN, Table 8; detection and the read procedure, sections 5.5.1 and
  5.5.6; the ReadBinary offsets, Tables 17 and 18): a cited digest, then
  the contract headers with the open points settled, then the
  implementation on one side and the tests on the other, written without
  sight of each other's files. The implementation reuses the detection and
  the read loop of the existing read, so that a range from offset 0 into a
  buffer that holds the message sends the same commands. Not run on a real
  tag.
- The Type 5 tag layer (`subsys/nfc_stack/tag/t5t.c`) was written the same
  way: a cited digest of Type 5 Tag 1.0, Digital Protocol 2.3 chapter 9 and
  ISO/IEC 15693-3:2019, then the contract header (`t5t.h`) with its open
  points settled, then the implementation on one side and a model of a tag
  with the tests on the other, neither seeing the other's files.
- The NFC-B, NFC-F and NFC-V reader frames of the ST25R3916 chip layer
  (`drivers/nfc/st25r3916/st25r3916_poll.c`), the cards of its emulated
  chip (`st25r3916_emul_bfv.*`), and the NFC-V poll over `rf.h`
  (`subsys/nfc_stack/backend/digital/activity_nfcv.*`) were written from
  DS12484 and DS13541, NFC Forum Digital Protocol 2.3 chapters 7 to 9 and
  18, Activity 2.3 section 9.3.7, Type 5 Tag 1.0 and ISO/IEC 15693-2 and -3
  (2019), in one pass without a digest or separate halves. The chip layer
  and the emulated chip share one reading of the datasheets' stream mode,
  marked CHOSEN where the datasheets are silent; neither has run on a chip.
- The NDEF record codec (`subsys/nfc_stack/ndef/ndef.c`) was written the
  same way from NFC Forum NDEF 1.0 and RTD 1.0: a cited digest of both,
  then the contract header (`include/nfc_stack/ndef.h`), then two halves
  that cannot see each other's files: the codec on one side, and on the
  other the tests (`tests/ndef/`), which make their input with a record
  writer of their own, not with the codec's builder. Further sessions
  reviewed it for correctness, against the pages of both documents and
  against Zephyr's rules; the findings are applied, and a run of deliberate
  faults was used to find what the tests did not cover.
- The Text and URI payloads (`subsys/nfc_stack/ndef/wkt.c`) were written
  the same way from NFC Forum Text RTD 1.0 and URI RTD 1.0, with RFC 3629
  section 4 as the definition of valid UTF-8: a cited digest, then the
  contract header (`include/nfc_stack/ndef_wkt.h`), then the code on one
  side and the tests on the other, written without sight of each other's
  files. The table of URI identifier codes was typed from the URI RTD's
  pages.
- After the move to the current documents (Digital Protocol 2.3, Activity
  2.3, Type 4 Tag 3.0), further sessions reviewed the changed code against
  the pages of those documents and for correctness, twice where a round of
  fixes changed behaviour again, and a run of deliberate faults over the
  whole stack was used to find what the tests did not cover; the findings
  are applied.
- Collision resolution was then changed after the second bench run below
  (2026-11-17, commit 3dae432), in which `samples/tag_scan` reported one of
  two tags lying still side by side again and again. One explanation the
  run allows, not confirmed, is that the backend forgot that tag in polls
  in which the chip reported no collision; another, that the tag missed
  whole polls, is not excluded. The change was written from Activity 2.3
  (Collision
  Resolution, Symbol 19 onwards, and Device Activation from sleep) and
  Digital Protocol 2.3 (the anticollision frame and the check byte), in the
  same order: the contract text in the headers first, then the
  implementation, and the model of the chip and cards with the tests on the
  other side, written without sight of each other's files. The poll now
  goes on after each device until nothing answers; it also ends after four
  resolutions, on an error on air, or on an answer that shows no
  anticollision, and only a poll that ended with nothing answering, and in
  which no device was resolved twice, counts as complete. A device resolved
  a second time in one poll is put to sleep again and not stored twice. A
  collision first reported in the check byte is followed by SEL_REQ. The
  check application's step 7b was corrected in the
  same change to send no anticollision frame longer than Digital Protocol
  2.3 allows.
- The frame-level radio interface (`include/nfc_stack/rf.h`) and its
  internal provider interface (`subsys/nfc_stack/rf/rf_provider.h`) were
  written first as contract headers from the documents above, with the
  points they left open settled by the owner. Then two halves that cannot
  see each other's files: the dispatch layer (`subsys/nfc_stack/rf/rf.c`)
  on one side, and a fake radio provider and a conformance suite every
  later provider runs on the other.
- The ST25R3916 radio provider (`subsys/nfc_stack/rf/rf_st25r3916.c`) was
  written against the conformance suite and the chip layer's public header
  only, with its own cases and a far end of scripted NFC-A cards in
  `tests/rf/st25r3916/`. For it the chip layer gained a holder and an
  abort mark (`st25r3916_take()`, `st25r3916_give()`, `st25r3916_abort()`,
  `st25r3916_abort_clear()`), the `ST25R3916_NFCA_RX_SHORT` option and the
  damage causes of `-EBADMSG`, each with cases in
  `tests/drivers/st25r3916/src/test_rf_share.c`; the digital backend takes
  and gives the chip through the same holder.
- Caller parity on the ST25R3916 (`ST25R3916_NFCA_CALLER_PARITY` in the chip
  layer, `NFCS_RF_FEAT_POLL_CALLER_PARITY` in the provider) was written from
  DS12484 Table 27 and DS13541 Table 28 (no_tx_par, no_rx_par and their
  footnote, reader modes only), Tables 67, 68 and 71 and section 4.4.4, and
  NFC Forum Digital 2.3 sections 6.3.2 and 6.3.3 for the bit stream; the
  emulated chip models the two bits and the stream, and the cases in
  `tests/drivers/st25r3916/src/test_rf_parity.c` use streams worked out by
  hand from section 6.3.3. Whether the chip raises a bit collision with
  no_rx_par set is not in either datasheet and is assumed.
- Where the datasheets are silent or contradict themselves, the emulated chip
  had to pick a behaviour. Those choices are listed under "Assumptions" at
  the top of `st25r3916_emul.c`; they are assumptions until checked on a chip.
  One of them, where the chip counts a collision position from, has since
  been seen on a chip and is marked so there. One reset value of the
  ST25R3916B model, Receiver configuration 1, is the value read on a chip
  after Set default (08h), not the 00h DS13541 Table 40 prints; it is marked
  so in `st25r3916_emul_regs.h`.

Files ported from the earlier work: none, and none will be.

Third-party material included: none besides the licence text.

## What has been checked on hardware

The first three bench runs, all on 2026-11-17, on the same board: an nRF54LM20 DK
(`nrf54lm20dk/nrf54lm20b/cpuapp`) with an ST25R3916B (IC type 06h,
revision 1) on ST's antenna board MB1749-B, with an NTAG213 card and an
ST25TN01K sticker (both Type 2). `doc/status.md` lists what ran there, and
every run since. The
first, at commit 60949db: `tests/hw/st25r3916_check` runs 1 to 4,
`samples/tag_scan` and `samples/ndef_rw` with Type 2 tags, ISO-DEP
switched off. The second, at commit 3dae432, the samples in their default
build (ISO-DEP on): `samples/tag_scan` with both tags side by side, which
reported the ST25TN01K 155 times in about six minutes while both lay still
and the NTAG213 once per placement, every read complete and equal and no
error counted (the change above follows from it); `samples/ndef_rw`
reading the NTAG213; and ISO-DEP and the Type 4 tag layer against an NFC-A
listener emulated by the DK's own nRF54 NFCT peripheral, not a physical
tag: found as ISO-DEP, a 46-byte message read, 61 bytes written and read
back equal, the result read by a phone, with no waiting-time extension,
R-block or retransmission in those exchanges. The third, at commit
98b8251, which has the changed collision resolution above but not the
Type 2 sector selection, the samples in their default build:
`samples/tag_scan` with both tags side by side and stacked, which reported
each tag once at each placement (the NTAG213 once twice within 0.75 s,
as it was put down), every read complete and equal and no
error counted; its debug build, in which the poll sent an SDD_REQ after a
collision and SEL_REQ after a collision first reported in the check byte;
`tests/hw/st25r3916_check` with both tags side by side, step 7b skipped
for want of a collision; and, against the same emulated listener and
emulated Type 2 tags, ISO-DEP and both tag layers: a Type 4 message read,
written and read back equal, a write refused with `-EACCES` and no WRITE
sent to a Type 2 tag whose capability container grants no write access,
and a Type 2 message written and read back equal. Facts from the first run are recorded as seen
on the bench, with its date and board, next to the code they concern: the mask
receive time of 768 carrier periods, marked as tuned
(`subsys/nfc_stack/backend/digital/digital_nfca.h`); that the chip's
start-detection delay of 512 carrier periods is needed
(`<nfc_stack/drivers/st25r3916.h>`); the origin of the collision position
and what two stacked tags gave at the chip's reset collision level (the same
header); and Receiver configuration 1 after Set default (above).

### How the NCI core and the PN7160 chip part were written

- A cited digest of the PN7160 data sheet, UM11495 and NCI 2.0 was made
  first; it is not in this repository. Then the contract: the core's
  internal header (`subsys/nfc_stack/nci/nci.h`) and the chip part's
  headers, Kconfig and bindings, with the points the documents leave open
  settled before any code.
- Then two halves that cannot see each other's files: the core and the
  chip part on one side; the emulated NCI controller, the PN7160's
  emulated buses and pins, and the tests on the other, from the same
  contract and documents.
- The core is split from the chip part so that a second NCI controller
  needs only a thin part of its own: the core includes no chip header and
  names no chip, and its suite is written to run it on a test chip part with no vendor steps.
- The NCI backend and the RF side of the emulated controller were then
  written in one pass, contract first, from NCI 2.0 sections 5.2 and 6 to 8
  and UM11495 sections 5.3, 5.5 and 7 for what the PN7160 does differently
  (the device limit, the coding of the presence notification, the
  deactivation of a tag on the Frame RF Interface). The emulated controller
  is written from the controller's side of NCI 2.0; the tags in its field are
  the existing tag models. Its tests and the backend's were written in the
  same pass, and the whole was then reviewed once against the documents.

Not verified on hardware in those three runs: a physical Type 4 tag, ISO-DEP's error recovery
(waiting-time extensions, R-blocks, retransmission), a device resolved
twice in one poll, the
check application's three option groups and its corrected step 7b, a tag above 1 KB (SECTOR SELECT
and the backend's selection again before a resend have run against models only), a physical locked or read-only tag and a tag that refuses a WRITE, a tag at a distance, two tags of similar
strength, Zephyr's device PM (`CONFIG_PM_DEVICE`, runtime PM; the chip
layer's suspend and resume ran, called directly by the check application),
the ST25R3916 (without B), the PN7160, and the NFCT radio (`drivers/nfc/nfct/`, built for the nRF54LM20 DK only). What has run
on hardware since is in `doc/status.md`; the rest has run on `qemu_cortex_m3` and `mps2/an385` only.

## Tools

Formatting follows Zephyr's `.clang-format`; style is checked with Zephyr's
`checkpatch.pl` and its options. Neither file is copied into this repository.
