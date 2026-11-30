/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1, 2.1.2, 2.2.2 (memory,
 *          static and dynamic lock bits), 5.1 to 5.4 (READ, WRITE, SECTOR SELECT, ACK and NACK),
 *          6.1 (CC) and Appendix D (listen states of a Type 2 tag);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.8.2 (Req 6.8.2.3, SEL_RES of a
 *          Type 2 tag), 6.9 (SLP_REQ), 12.3, 12.4 and 12.6 (Req 12.6.1.2 and its NOTE);
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK values);
 *          NFC Forum Activity 2.3 sections 6.6, 6.7 and 6.10 (ACTIVE_A, SLEEP_A,
 *          CARD_EMULATOR_4A);
 *          NFC Forum Digital Protocol 2.3 sections 14.6, 14.8 and 16 and Appendix B.7, B.9
 *          (Tables 114, 116: RATS, ATS, ISO-DEP and its listen-side values);
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2, 5.1, 5.1.2.1, 5.2 and
 *          5.5 (Tables 4, 8, 10 to 25, 28); ISO/IEC 14443-4:2018 sections 5.4, 5.5, 5.7.2,
 *          7.2.2 and 7.6 (PPS, PCB checks, CID, block rules); ISO/IEC 7816-4:2020 sections 5
 *          (command-response pairs), 5.6 and 11.3.2 (Tables 6 and 7, status bytes);
 *          NFC Forum Digital Protocol 2.3 sections 6.3.2 and 6.3.3 (Short and Standard Frames,
 *          parity bits); NFC Forum NCI 2.0 section 8.3.3 (the ISO-DEP RF Interface in
 *          Listen Mode);
 *          NFC Forum Digital Protocol 2.3 section 14.6.2 (at most 15 historical bytes in the
 *          ATS), sections 7.6.2, 8.6.2 and 9.6.2 (the NFC-B, NFC-F and NFC-V identities a
 *          radio answers from; Tables 30 to 36, Req 7.6.2.22, the Protocol Info);
 *          NFC Forum NCI 2.0 section 6.1.9, Tables 35 to 37 and 132 (the Listen B
 *          parameters); NXP UM11495 Rev 1.8 section 5.3.5, Table 14 (the PN7160's defaults);
 *          NFC Forum Digital Protocol 2.3 section 14.6.2, Tables 58 and 61 (the ATS and TA(1));
 *          NFC Forum NCI 2.0 section 6.1.12, Table 42 (the Listen ISO-DEP parameters)
 */

/**
 * @file
 * @brief Card emulation: the stack answers a reader as a card.
 *
 * A profile says which card to be. It is defined by a macro below, at file
 * scope, and its fields are private to the stack. It is given to
 * nfcs_start() in @c listen of struct nfcs_discovery_cfg instead of
 * @c poll_techs, and is borrowed from nfcs_start() until nfcs_stop(). Its
 * kind (enum nfcs_ce_kind) and technology are read with
 * nfcs_ce_profile_kind() and nfcs_ce_profile_tech().
 *
 * These kinds exist:
 * - NFCS_CE_T2T_DEFINE(): a Type 2 tag. The stack answers READ, WRITE and
 *   SECTOR SELECT itself from a memory image the application owns, with the
 *   lock rules below. No application code runs between a command and its
 *   answer.
 * - NFCS_CE_T4T_DEFINE(): a Type 4 tag (Type 4A: NFC-A, ISO-DEP) holding one
 *   NDEF file. The stack answers RATS and every ISO-DEP block, and the
 *   commands of the NDEF Tag Application, itself from a message buffer the
 *   application owns. No application code runs between a command and its
 *   answer. Needs CONFIG_NFC_STACK_CE_T4T. Also on a controller (below).
 * - NFCS_CE_FRAME_A_DEFINE(): the application's handler gets the payload of
 *   each frame after activation and returns what to do.
 * - NFCS_CE_RAW_A_DEFINE(): the application's handler gets each frame after
 *   activation bit for bit, with its parity bits and nothing checked, and
 *   returns the frame to send with its parity bits, or what to do instead:
 *   for cards whose frames do not follow the standard parity rule or carry
 *   no CRC_A. The stack adds, removes and checks nothing in these frames;
 *   all card logic is the handler's.
 * - NFCS_CE_APDU_A_DEFINE(): an ISO-DEP card on NFC-A (Type 4A activation),
 *   kind @ref NFCS_CE_APDU. The stack answers RATS, PPS and every ISO-DEP
 *   block as for a Type 4 tag below, with the profile's historical bytes in
 *   the ATS, and gives each whole command APDU, its chain assembled, to the
 *   application's handler (nfcs_ce_apdu_fn); the response is sent chained as
 *   the reader's FSD needs. See "APDU handler" below. Needs
 *   CONFIG_NFC_STACK_CE_APDU. Also on a controller (below).
 *   NFCS_CE_APDU_A_ATS_DEFINE() defines the same card with the caller's bytes
 *   of the ATS (struct nfcs_ce_ats): TA(1) and the historical bytes.
 * - NFCS_CE_APDU_B_DEFINE(): the same kind on NFC-B (Type 4B), served by a
 *   controller only (below): the controller answers ALLB_REQ, SENSB_REQ and
 *   ATTRIB and runs ISO-DEP, and each whole command APDU goes to the handler.
 *   On a radio of rf.h nfcs_start() returns @c -ENOTSUP for it: the stack
 *   would have to answer ATTRIB, which it does not.
 * - NFCS_CE_FRAME_B_DEFINE(), NFCS_CE_FRAME_F_DEFINE(),
 *   NFCS_CE_FRAME_V_DEFINE(): the frame kind on NFC-B, NFC-F and NFC-V. The
 *   radio answers the technology's detection from the profile's identity
 *   (rf.h, nfcs_rf_listen_start_b() and the two after it); from then on every
 *   frame, its EoD checked and removed (for NFC-F the LEN byte first, rf.h),
 *   goes to the handler, and its answer is sent with the EoD added.
 *
 * Technologies. nfcs_start() returns @c -ENOTSUP for a profile whose
 * technology the radio does not listen on: its nfcs_rf_tiers(rf,
 * @ref NFCS_RF_ROLE_LISTEN, tech) has neither @ref NFCS_TIER_RF nor
 * @ref NFCS_TIER_FRAME, or its @ref NFCS_RF_LIMIT_LISTEN_BITRATES for the
 * technology is empty. The stack listens at the lowest bit rate of that mask
 * (chosen; on NFC-F that is 212 kbit/s where it is offered). Of
 * the radios of this repository rf_nfct listens on NFC-A, and rf_st25r3916 on
 * NFC-A and, with CONFIG_NFC_STACK_ST25R3916_LISTEN_F (off by default; one
 * passing bench run, doc/status.md), on NFC-F at 212 and 424 kbit/s, for the frame kind
 * of NFCS_CE_FRAME_F_DEFINE(); the scripted fake radio of the tests listens
 * on all four. On a
 * backend the profile's technology must be one it listens on (an NCI
 * controller: NFC-A and NFC-B; "Controller" below).
 *
 * Radio. A stack emulates on a radio of rf.h that answers NFC-A collision
 * resolution itself (@ref NFCS_RF_FEAT_LISTEN_AUTO_SDD), listens at
 * @ref NFCS_BITRATE_106 and can be claimed (@ref NFCS_RF_FEAT_DIRECT_CLAIM):
 * a stack defined with NFCS_STACK_DT_DEFINE() on a node that has such a
 * radio, and either no backend or a backend that listens on no technology
 * (backend.h listen_techs: the digital backend). On such a node the same
 * stack polls on the backend and emulates on the radio, one or the other in
 * one run (stack.h, nfcs_start()). A Type 2 tag also needs @ref NFCS_TIER_RF in listen NFC-A,
 * since its ACK and NACK are 4-bit frames. A Type 4 tag needs frames of at
 * least 30 bytes, CRC_A not counted, from both the radio
 * (@ref NFCS_RF_LIMIT_MAX_FRAME) and CONFIG_NFC_STACK_CE_FRAME_MAX: the
 * smallest frame size a listener may announce is 32 bytes with CRC_A
 * (Digital 2.3 Table 114, FSC_T4AT,MIN). The raw kind needs
 * @ref NFCS_RF_FEAT_LISTEN_CALLER_PARITY and @ref NFCS_TIER_RF in listen
 * NFC-A. nfcs_start() returns @c -ENOTSUP otherwise.
 *
 * Controller. A stack whose backend listens on any technology emulates
 * through it, every profile, whatever radio the node has. Such a backend's
 * controller answers the reader itself: an NCI controller (NFC Forum NCI 2.0
 * section 8.3.3, the ISO-DEP RF Interface in Listen Mode) emulates a Type 4 tag, an
 * NFCS_CE_APDU_A_DEFINE() card and an NFCS_CE_APDU_B_DEFINE() card only; a
 * Type 2, frame or raw profile is @c -ENOTSUP there. For the APDU card the controller's ISO-DEP
 * hands the stack each whole command, which goes to the handler as above.
 * The controller builds the ATS (NCI 2.0 section 6.1.12, Table 42): of it the
 * historical bytes are the profile's, none for a profile without any (a Type
 * 4 tag included), and TA(1) the controller forms from the highest bit rate
 * the profile's TA(1) offers either way (chosen; Digital 2.3 Table 61), 106
 * kbit/s for a profile without a TA(1) of its own, which the controller may
 * lower and then serves itself; TC(1) offers DID as on a radio (DID
 * supported, NCI 2.0 Table 43); T0 with FSCI (also where struct nfcs_ce_ats
 * states one: NCI 2.0 Table 42 has no parameter for it) and the rest of TC(1)
 * are the controller's; TB(1) is the one struct nfcs_ce_ats states, as given
 * (LI_A_RATS_TB1, Table 42; no FWI floor, chosen: the controller terminates
 * ISO-DEP and keeps its own reply time), and the controller's where it states
 * none.
 * SENS_RES byte 1 carries the NFCID1 size bits of the profile's NFCID1
 * length, written by the backend with the SDD bits.
 * @ref NFCS_CE_SILENT, @ref NFCS_CE_GO_IDLE and
 * @ref NFCS_CE_GO_SLEEP all send nothing and leave the link to the
 * controller (chosen: the backend has no listen-side deactivation). The
 * controller answers collision
 * resolution, RATS (on NFC-A) or ATTRIB (on NFC-B) and every ISO-DEP block
 * with values of its own, and the stack the commands of the NDEF Tag
 * Application below, unchanged. A Type 4 tag or an NFCS_CE_APDU_A_DEFINE()
 * card answers on NFC-A alone, with the profile's identity, and no NFC-B poll
 * (chosen: a PN7160 that also listened on NFC-B answered a reader's NFC-B
 * poll for it, and the reader's NFC-A session then failed). The backend still
 * puts the Listen B parameters back to their defaults, those NCI 2.0 Table 35 gives
 * (Application Data 00000000h, 106 kbit/s) and, for the NFCID0, SFGI and
 * FWI, ADC and FO, the chip's own (UM11495 Table 14 for the PN7160), so that
 * nothing of an NFC-B card started before stays in the controller. For the PN7160 that
 * NFCID0 is 00000000h as written; NCI 2.0 Table 35 gives a generated NFCID0 as
 * the default, and UM11495 does not say which the chip presents with that
 * value. A controller whose
 * chip states no such default keeps what it holds of those three. An
 * NFCS_CE_APDU_B_DEFINE() card answers on NFC-B alone. Of its SENSB_RES the
 * NFCID0 and the Application Data are the profile's; of a Protocol Info it
 * states (rf.h, struct nfcs_listen_b) the controller takes these fields,
 * NCI 2.0 section 6.1.9, Tables 35 to 37: the highest bit rate byte 1 offers
 * either way (chosen; LB_BIT_RATE, which the controller may lower, and it
 * builds byte 1 itself), Protocol_Type b1 (Type 4B), FWI, b3 of ADC and the
 * DID bit of FO, and with 4 bytes the SFGI (written as the integer, chosen:
 * Table 35 names the field, where it names a byte of Protocol Info for the
 * other two). FSCI, the minimum TR2B, the NAD
 * bit, b4 of ADC and the rest of byte 1 are the controller's, and so is
 * every field a Protocol Info not stated leaves (the defaults above). The
 * ATTRIB Response carries no Higher Layer Response. What "Type 4 tag,
 * activation and ISO-DEP" below says of RATS, ATS, FSCI, FWI, DID, PPS and
 * the blocks is then the controller's, not the stack's; an S(DESELECT) or
 * a field that goes reports @ref NFCS_EVT_CE_DEACTIVATED, as does a reader
 * that leaves before an answer is sent. @ref NFCS_EVT_FIELD is not
 * reported. A command longer than CONFIG_NFC_STACK_CE_T4T_APDU_MAX, or
 * CONFIG_NFC_STACK_CE_APDU_MAX for an APDU card, is answered 6700h as
 * below. The stack writes the controller's listen configuration only where
 * it differs from what the controller holds
 * (subsys/nfc_stack/nci/nci_backend.h, Listen).
 *
 * Run context. Emulation runs in the thread that calls nfcs_start() and
 * then nfcs_process(), the pump. nfcs_process() waits for the reader,
 * answers every frame inside the call, and returns only for an event:
 * @ref NFCS_EVT_FIELD, @ref NFCS_EVT_CE_ACTIVATED,
 * @ref NFCS_EVT_CE_DEACTIVATED or, for a Type 4 tag,
 * @ref NFCS_EVT_CE_NDEF_WRITTEN. A frame that arrives while the pump is not
 * inside nfcs_process() waits in the radio, and the time until the pump calls
 * again counts against the radio's reply time
 * (@ref NFCS_RF_LIMIT_REPLY_US): call nfcs_process() again at once. An
 * answer the stack cannot start within that time is not sent. A frame
 * handler runs in the pump, inside nfcs_process(); it must not call the
 * stack (nfcs_stop() from a handler returns @c -EPERM, errors.h), and its
 * time counts against the reply time too. A thread of the
 * stack's own for emulation is a possible later addition; there is none.
 *
 * Listen states (Activity 2.3 sections 6.6 and 6.7; Type 2 Tag Operation
 * 1.1 Appendix D). After activation, for both kinds, the stack itself:
 * - goes to the sleep state on SLP_REQ (50h 00h, Digital 2.3 section 6.9)
 *   and reports @ref NFCS_EVT_CE_DEACTIVATED; the handler never sees it;
 * - leaves a frame of fewer than 8 bits, or of whole bytes that is no
 *   command of the kind, unanswered and goes to the idle state, or to the
 *   sleep state when the reader woke the card from sleep, and reports
 *   @ref NFCS_EVT_CE_DEACTIVATED. Whether an activation came from sleep is
 *   not reported by the radio: the stack counts it so when the card went to
 *   sleep and the field has not gone since. On a radio without
 *   @ref NFCS_RF_FEAT_FIELD_INFO a field that went while the card slept is
 *   not seen, so the next activation counts as from sleep and OTHER sends
 *   the card to sleep instead of idle. For the frame kind this applies
 *   to frames of fewer than 8 bits only; the handler decides on whole bytes.
 *   The raw kind applies none of these rules: every frame the radio
 *   delivers goes to the handler, short frames and SLP_REQ included, and
 *   the handler's action moves the card (a radio with
 *   @ref NFCS_RF_FEAT_LISTEN_AUTO_SLEEP handles an SLP_REQ with valid parity
 *   bits and CRC_A itself, and @ref NFCS_EVT_CE_DEACTIVATED is reported).
 *   These rules are those of NFC-A. The frame kind on NFC-B, NFC-F and
 *   NFC-V applies none of them: every frame goes to the handler (on NFC-B
 *   SLPB_REQ too, unless the radio has
 *   @ref NFCS_RF_FEAT_LISTEN_AUTO_SLEEP), and NFCS_CE_GO_SLEEP is taken as
 *   NFCS_CE_GO_IDLE on NFC-F and NFC-V, which have no sleep state in rf.h
 *   (chosen). The APDU kind applies the rules of a Type 4 tag below.
 * A frame the radio received damaged never reaches the stack: the radio
 * drops it and goes on waiting (rf.h, nfcs_rf_listen_wait()). The listen
 * state rule for a damaged frame (a transmission error in ACTIVE_A sends the
 * card to idle, Activity 2.3 section 6.6.1) is therefore not applied yet:
 * the card stays active.
 *
 * Type 2 tag (Type 2 Tag Operation 1.1). The image is the tag's memory from
 * byte 0 of block 0, 64 to 1024 bytes, a multiple of 4 (one sector, so
 * SECTOR SELECT Command Packet 1 is answered with NACK, RQ_T2T_CSE_015). The
 * stack does not fill blocks 0 to 2 from the identity: the image holds them.
 * - READ BNo: 16 bytes from block BNo; bytes past the end of the image are
 *   taken from its start (chosen). BNo past the last block: NACK.
 * - WRITE BNo: blocks 0 and 1 (identifier and internal bytes,
 *   RQ_T2T_MEM_001) and any block past the last: NACK (chosen). Block 2:
 *   bytes 0 and 1 are left as they are (chosen) and the static lock bytes are
 *   OR-ed with the data (section 2.1.2: a lock bit once set stays set). Block
 *   3, the CC: OR-ed with the data (section 6.1). While any static lock bit
 *   is set, blocks 3 to 15 are read only: NACK (section 2.1.2 defines only
 *   all bits clear and all bits set; a value with some bits set is taken as
 *   all set, chosen). In an image of more than 64 bytes whose CC0 is E1h
 *   when nfcs_start() reads it, the dynamic lock bytes sit at their default
 *   place, after the data area of CC2 x 8 bytes, and dynamic lock bit n locks
 *   the 8 bytes from byte address 64 + 8n (section 2.2.2; chosen reading of
 *   its formula); a WRITE that touches a locked byte is NACK, and the lock
 *   bytes are OR-ed. The layout is read from the image once, by nfcs_start(),
 *   and kept until nfcs_stop(), as a real tag's is fixed when it is made: a
 *   WRITE of the CC (OR-ed, section 6.1) cannot move or switch off the lock
 *   bytes, and an image whose CC a reader writes after the start has no
 *   dynamic lock bits for that run. Lock Control and Memory Control TLVs in
 *   the image are not read: an image that places its dynamic lock bits
 *   elsewhere is not protected as it says.
 * - With @p _read_only of NFCS_CE_T2T_DEFINE() true every WRITE is NACK.
 * - ACK is Ah (Digital 1.0 Table 55); every NACK is 0h, one of the values of
 *   Digital 1.0 Table 53 (chosen). After a NACK the card goes to the idle
 *   state, or to sleep when woken from it, and @ref NFCS_EVT_CE_DEACTIVATED
 *   is reported (chosen: the NOTE of Digital 2.3 Req 12.6.1.2 has a tag move
 *   so after an error, citing a Type 2 Tag specification later than Type 2
 *   Tag Operation 1.1, whose Appendix D, Requirements 2, keeps the tag in
 *   its state after an answered READ or WRITE and names no move for a NACK).
 * - The image is written by the pump inside nfcs_process(). Read it from the
 *   pump between calls, or after nfcs_stop().
 *
 * Type 4 tag, activation and ISO-DEP (Digital 2.3 sections 14 and 16; Activity
 * 2.3 sections 6.6 and 6.10). The rules of "Listen states" above apply until
 * the reader sends RATS. SEL_RES b7 and b6 must be 01b (Digital 2.3 Table 20).
 * - RATS (E0h PARAM) is answered with the ATS 05h T0 TA(1) TB(1) TC(1), no
 *   historical bytes, and the card enters CARD_EMULATOR_4A. A RATS with DID
 *   15 is OTHER (Req 14.6.1.13). FSDI Dh to Fh is taken as Ch (Req 14.6.1.9).
 * - FSCI: the largest frame size of Table 60 whose bytes without CRC_A fit
 *   both the radio's @ref NFCS_RF_LIMIT_MAX_FRAME and
 *   CONFIG_NFC_STACK_CE_FRAME_MAX (32 bytes with the smallest buffer). For an
 *   APDU card of NFCS_CE_APDU_A_ATS_DEFINE() whose struct nfcs_ce_ats states
 *   an FSCI, that one when it is not above this, and this otherwise.
 * - FWI: the smallest of 0 to 8 (FWI_T4AT,MAX of a listener, Table 114) whose
 *   frame waiting time, (4096 / fc) x 2^FWI (section 14.8.1), is not shorter
 *   than the radio's @ref NFCS_RF_LIMIT_REPLY_US, so that every answer the
 *   radio still sends starts within it; 8 when the radio states no reply
 *   time, or one longer than FWI 8 allows (chosen). For an APDU card of
 *   NFCS_CE_APDU_A_ATS_DEFINE() whose struct nfcs_ce_ats states a TB(1),
 *   its FWI when it is above this, and this otherwise (chosen: a longer
 *   frame waiting time only lets the reader wait longer, Req 14.8.1.4; a
 *   shorter one than the radio needs is not announced). An answer the stack
 *   cannot start within the frame waiting time is not sent.
 * - TA(1) is 00h: 106 kbit/s both ways only; for an APDU card of
 *   NFCS_CE_APDU_A_ATS_DEFINE() it is the caller's, sent as given, and the
 *   stack still runs at 106 kbit/s both ways. SFGI is 0: the radio holds a
 *   frame that arrives before the pump asks for it; for an APDU card of
 *   NFCS_CE_APDU_A_ATS_DEFINE() whose struct nfcs_ce_ats states a TB(1),
 *   its SFGI, as given (the reader waits that guard time, Req 14.8.2.1). TC(1) is 02h: DID
 *   supported, NAD not (Table 63).
 * - S(WTX) is never sent: every answer is built inside nfcs_process() from
 *   the buffer, with no application code, in far less than the frame
 *   waiting time. The reader's own S(WTX) responses, unasked, are ignored.
 * - Blocks follow Digital 2.3 section 16.2 and ISO/IEC 14443-4 section 7.6:
 *   chaining both ways (R(ACK) to each chained block of the reader; the
 *   card's chained blocks never empty and never longer than the reader's
 *   FSD or the radio), block numbering from 1, R(ACK) and R(NAK) handled as
 *   ISO/IEC 14443-4 rules 11 to 13 say (the last block sent again, R(ACK)
 *   to an R(NAK) of the other number, the card's chain continued), an empty
 *   I-block answered with an empty I-block. An I-block whose block number
 *   is the card's own is ignored (ISO/IEC 14443-4 section 7.6.4.2 NOTE 1,
 *   chosen). A block that breaks the PCB coding of ISO/IEC 14443-4 section
 *   7.2.2.1, carries a NAD, or is any other OTHER is ignored and the card
 *   stays in CARD_EMULATOR_4A (Activity Req 6.10.1.4); so is SLP_REQ there.
 * - DID: the DID of RATS is the card's (Req 16.1.2.12): with DID 0 a block
 *   without the DID field is answered without one and a block with DID 0
 *   with it; with another DID only blocks that carry it are answered. A DID
 *   byte with the power level bits or b6 and b5 set is ignored (Req
 *   16.1.2.14; ISO/IEC 14443-4 section 7.2.2.2).
 * - PPS (ISO/IEC 14443-4 sections 5.4, 5.5, 5.7.2): only as the first frame
 *   after the ATS. One with the card's CID, PPS0 01h or 11h and, when
 *   present, PPS1 00h (divisor 1 both ways, the stack's only bit rate) is
 *   answered with its PPSS; any other is ignored (section 5.7.2.2 b, chosen
 *   for a divisor the ATS does not offer). Either way PPS is then over. A
 *   caller's TA(1) that offers more invites a PPS for a divisor the stack
 *   does not serve: that PPS is ignored too, and a reader that then sends at
 *   the higher rate is not understood; that cost is the caller's.
 * - S(DESELECT) is answered and the card goes to the sleep state
 *   (@ref NFCS_RF_THEN_SLEEP; Activity Req 6.10.1.2);
 *   @ref NFCS_EVT_CE_DEACTIVATED follows. A field that goes away ends the
 *   session too; the next activation starts from RATS.
 * - A block whose answer was not sent in time still counts as sent: the
 *   reader's R(NAK) then gets it again. An ATS not sent in time: a RATS that
 *   is the first frame after it is answered again (chosen; RATS is otherwise
 *   OTHER there). An S(DESELECT) answer not sent in time: the reader's next
 *   S(DESELECT) is answered.
 *
 * Type 4 tag, the NDEF Tag Application (Type 4 Tag Operation 3.0, "T4TOP",
 * mapping version 2.0, short length fields only). The stack holds a
 * Capability Container file, E103h, built from the profile, and one NDEF
 * file, E104h (chosen), whose bytes 0 and 1 are NLEN, the value at
 * @p _msg_len of NFCS_CE_T4T_DEFINE(), and whose bytes from 2 are the
 * message buffer. The CC is 15 bytes: CCLEN 000Fh, mapping version 20h,
 * MLe = min(CONFIG_NFC_STACK_CE_T4T_APDU_MAX - 2, 255), MLc =
 * min(CONFIG_NFC_STACK_CE_T4T_APDU_MAX - 5, 255) (both chosen at most 255, so
 * that readers use short fields, T4TOP Tables 17 and 25), and the NDEF File
 * Control TLV with the maximum NDEF file size @p _cap + 2, read access 00h
 * and write access 00h, or FFh when read only. Commands, with CLA 00h:
 * - SELECT by name (P1 04h, P2 00h or 0Ch, chosen), Lc 07h, the name
 *   D2760000850101h, with or without Le: 9000h, and no file is selected.
 *   Another name: 6A82h (T4TOP Table 12).
 * - SELECT by file identifier (P1 00h, P2 0Ch or 00h: T4TOP Tables 21 and 22
 *   disagree, both are taken), Lc 02h, with or without Le (chosen): E103h or
 *   E104h with the application selected, 9000h; anything else 6A82h (Tables
 *   15 and 23). A failed SELECT leaves the selection as it was (chosen).
 * - ReadBinary (B0h, offset P1-P2, Le; Le 00h asks for 256): the bytes from
 *   the offset, at most Le, MLe and what the file holds, then 9000h (T4TOP
 *   section 4.2.2 NOTE; ISO/IEC 7816-4 section 11.3.3).
 * - UpdateBinary (D6h, offset P1-P2, Lc 01h to FFh, data, no Le) of the NDEF
 *   file: 9000h. Bytes it writes at offsets 0 and 1 change NLEN; an NLEN
 *   above @p _cap is refused (T4TOP section 5.5.1 item 7). An UpdateBinary
 *   that writes NLEN and leaves it above 0, the last step of the update
 *   procedure (T4TOP section 5.5.7), reports @ref NFCS_EVT_CE_NDEF_WRITTEN.
 * - When an UpdateBinary takes effect, one rule on a radio and on a
 *   controller: its bytes are in the buffer, and NLEN in the length, as soon
 *   as the command has arrived, before its answer is built (the card carries
 *   a command out, then answers it: ISO/IEC 7816-4 section 5, command-response
 *   pairs; a lost answer is sent again on R(NAK) and the command is not
 *   carried out again: ISO/IEC 14443-4 section 7.6.5.3 rule 11, Digital 2.3
 *   Req 16.2.5.9). @ref NFCS_EVT_CE_NDEF_WRITTEN
 *   comes once its 9000h has gone out, and only then: on a radio when the
 *   radio sent it, the first time or as the block sent again on the
 *   reader's R(NAK) (once, however often it is sent again); on a controller
 *   when the backend's send of it succeeded. An answer that never goes out
 *   (the reader leaves first, @ref NFCS_EVT_CE_DEACTIVATED, or a send
 *   fails) leaves the buffer and the length changed with no
 *   @ref NFCS_EVT_CE_NDEF_WRITTEN; read the length after the deactivation to
 *   see it. A Type 2 tag differs because its reader repeats a WRITE whose
 *   ACK did not arrive, while ISO-DEP repeats the answer: a Type 2 WRITE
 *   changes the image only once its ACK has gone out.
 * Refusals, status words of ISO/IEC 7816-4 section 5.6 Tables 6 and 7 where
 * T4TOP names none (chosen), each changing nothing: CLA not 00h 6E00h; INS
 * not A4h, B0h or D6h 6D00h; a command whose length does not match its
 * fields, an extended length field, a ReadBinary without Le or with data, an
 * UpdateBinary with Le, or a command longer than
 * CONFIG_NFC_STACK_CE_T4T_APDU_MAX 6700h; other P1-P2 of SELECT 6A86h;
 * ReadBinary or UpdateBinary with no file selected 6986h; an offset with
 * P1 b8 set or at or past the end of the file 6B00h (section 11.3.2);
 * UpdateBinary of the CC file, or of a read-only NDEF file, 6982h (section
 * 11.3.2: access conditions); data past the end of the file 6A84h; an NLEN
 * above @p _cap 6A80h.
 * The buffer and the length are written by the pump inside nfcs_process().
 * Read them from the pump between calls, or after nfcs_stop(); during the
 * update procedure NLEN is 0 for a while. A profile of this kind holds the
 * state of its session (NFCS_CE_T4T_DEFINE() defines it beside the profile):
 * give it to one running stack at a time.
 *
 * APDU handler (kind @ref NFCS_CE_APDU, on NFC-A). Activation, RATS, PPS,
 * DID, block numbering, chaining both ways, R-blocks and S(DESELECT) are
 * those of "Type 4 tag, activation and ISO-DEP" above, with these
 * differences:
 * - The ATS carries the profile's TA(1) (00h, or the caller's) and its
 *   historical bytes after TC(1), at most 15
 *   (Digital 2.3 section 14.6.2); when the ATS would be longer than the
 *   reader's FSD less CRC_A, the historical bytes are cut to fit (chosen).
 * - Each whole command, its chain assembled, goes to the handler in the
 *   pump, inside nfcs_process(). A command longer than
 *   CONFIG_NFC_STACK_CE_APDU_MAX does not: the stack answers it 6700h
 *   (ISO/IEC 7816-4 section 5.6, Table 6; chosen). An empty I-block is
 *   answered with an empty I-block without the handler.
 * - The handler's time counts against the answer's latest start: the radio's
 *   @ref NFCS_RF_LIMIT_REPLY_US and the frame waiting time of the ATS, FWI
 *   chosen as above. S(WTX) is not sent: the handler runs in the pump, so
 *   nothing can be sent while it runs. An answer the stack cannot start
 *   in time is not sent; it is counted (Latency below) and the reader's
 *   R(NAK) gets it again.
 * - Its actions: @ref NFCS_CE_SEND sends @c *rsp_len bytes of @p rsp (0 to
 *   @p rsp_cap; more sends nothing, as @ref NFCS_CE_SILENT). SILENT sends
 *   nothing and leaves the block unanswered, as if it never came: the
 *   reader's retransmission gives the handler the command again.
 *   @ref NFCS_CE_GO_IDLE and @ref NFCS_CE_GO_SLEEP send nothing and move the
 *   card to the idle or the sleep state; @ref NFCS_EVT_CE_DEACTIVATED
 *   follows, and the next activation starts from RATS.
 * - The profile holds the state of its session and its command and response
 *   buffers (NFCS_CE_APDU_A_DEFINE() defines them beside it): give it to one
 *   running stack at a time.
 *
 * Latency. For measuring how fast a radio and a handler answer, a stack
 * records, per answer, the time from the moment the provider handed it the
 * reader's frame (the return of nfcs_rf_listen_wait(), or of the backend's
 * wait on a controller) to the moment it asks the provider to send the
 * answer (the call of nfcs_rf_listen_send(), or of the backend's send). The
 * handler's time is in it; the radio's own time from the frame's last bit to
 * the return of its wait, and from the send call to the answer's first bit
 * on air, are not: a bench adds them from what it sees on air. Attach a
 * struct nfcs_ce_latency with nfcs_ce_latency_attach(); the stack writes it
 * from the pump, and it is read between nfcs_process() calls or after
 * nfcs_stop(). An optional buffer of the caller's keeps the last samples, so
 * a median can be taken.
 *
 * Usage, a Type 2 tag on the radio of node @c nfc_card:
 *
 * @code{.c}
 * #include <nfc_stack/ce.h>
 * #include <nfc_stack/stack.h>
 *
 * NFCS_STACK_DT_DEFINE(card, DT_NODELABEL(nfc_card));
 *
 * static const struct nfcs_listen_a id = {
 *         .sens_res = {0x44, 0x00},       // double-size NFCID1
 *         .sel_res = 0x00,                // Type 2 tag (Digital 2.3 Req 6.8.2.3)
 *         .nfcid1_len = 7,
 *         .nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
 * };
 *
 * static uint8_t mem[64] = {
 *         [12] = 0xE1, 0x10, 0x06, 0x00,  // CC: mapping 1.0, 48 bytes, read and write
 *         [16] = 0x03, 0x00, 0xFE,        // an empty NDEF Message TLV, Terminator TLV
 * };
 *
 * NFCS_CE_T2T_DEFINE(tag, &id, mem, sizeof(mem), false);
 *
 * void emulate(void)
 * {
 *         const struct nfcs_discovery_cfg cfg = {.listen = &tag};
 *         struct nfcs_event evt;
 *         int ret = nfcs_start(&card, &cfg);
 *
 *         while (ret == 0) {
 *                 ret = nfcs_process(&card, &evt, K_FOREVER);
 *                 if ((ret == 0) && (evt.type == NFCS_EVT_CE_DEACTIVATED)) {
 *                         // mem holds what the reader wrote
 *                 }
 *         }
 *         // -ECANCELED: another thread called nfcs_stop(&card)
 * }
 * @endcode
 *
 * Usage, a Type 4 tag holding a message the reader may replace:
 *
 * @code{.c}
 * static const struct nfcs_listen_a id4 = {
 *         .sens_res = {0x44, 0x00},
 *         .sel_res = 0x20,                // Type 4A (Digital 2.3 Table 20)
 *         .nfcid1_len = 7,
 *         .nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
 * };
 * static uint8_t msg[256];
 * static size_t msg_len;                  // 0: no message yet
 *
 * NFCS_CE_T4T_DEFINE(tag4, &id4, msg, sizeof(msg), &msg_len, false);
 *
 * // As above, with .listen = &tag4; then, in the pump loop:
 * //         if ((ret == 0) && (evt.type == NFCS_EVT_CE_NDEF_WRITTEN)) {
 * //                 // msg holds a new message of msg_len bytes
 * //         }
 * @endcode
 */

#ifndef NFC_STACK_CE_H_
#define NFC_STACK_CE_H_

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/toolchain.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_ce Card emulation
 * @ingroup nfc_stack
 * @brief Profiles of the card the stack presents to a reader, and the answer-time record.
 * @{
 */

/** Kinds of profile. */
enum nfcs_ce_kind {
	/** A Type 2 tag memory image (NFC-A); the stack answers every command. */
	NFCS_CE_T2T,
	/** Each frame payload after activation goes to an application handler (NFC-A, B, F or V).
	 */
	NFCS_CE_FRAME,
	/** A Type 4A tag with one NDEF file; the stack answers every command. */
	NFCS_CE_T4T,
	/** Each frame after activation, with its parity bits, goes to an application handler. */
	NFCS_CE_RAW_A,
	/** An ISO-DEP card; each whole command APDU goes to an application handler. */
	NFCS_CE_APDU,
};

/** What a frame handler tells the stack to do. */
enum nfcs_ce_action {
	/** Send what the handler wrote; stay activated. */
	NFCS_CE_SEND,
	/** Send nothing; stay activated. */
	NFCS_CE_SILENT,
	/** Send nothing; go to the idle state. @ref NFCS_EVT_CE_DEACTIVATED follows. */
	NFCS_CE_GO_IDLE,
	/** Send nothing; go to the sleep state. @ref NFCS_EVT_CE_DEACTIVATED follows. */
	NFCS_CE_GO_SLEEP,
};

/**
 * @brief A frame handler.
 *
 * Called in the pump thread, inside nfcs_process(), once per frame of whole
 * bytes the reader sends after activation, SLP_REQ excepted on NFC-A (ce.h,
 * Listen states). Must not call
 * the stack. Its time counts against the radio's reply time
 * (@ref NFCS_RF_LIMIT_REPLY_US); an answer ready later is not sent.
 *
 * @param user     The pointer given to the profile's NFCS_CE_FRAME_*_DEFINE().
 * @param cmd      The frame's payload, its EoD (CRC_A, CRC_B, CRC_F or
 *                 CRC_V) checked and removed. Valid during the call.
 * @param cmd_len  Bytes at @p cmd, at least 1.
 * @param rsp      Where to write the answer; the stack's buffer.
 * @param rsp_cap  Bytes at @p rsp: CONFIG_NFC_STACK_CE_FRAME_MAX.
 * @param rsp_bits Out, with @c NFCS_CE_SEND: bits of the answer at @p rsp.
 *                 8 or more, a multiple of 8: whole bytes, sent with the
 *                 technology's EoD added. 1 to 7, on NFC-A only: a short
 *                 frame without CRC_A (a 4-bit ACK or NACK), bit 0 of
 *                 rsp[0] first; it needs @ref NFCS_TIER_RF in listen
 *                 NFC-A. Any other count, or
 *                 more than @p rsp_cap bytes, sends nothing, as
 *                 @ref NFCS_CE_SILENT does.
 *
 * @return What to do. A value outside enum nfcs_ce_action is taken as
 *         @ref NFCS_CE_SILENT.
 */
typedef enum nfcs_ce_action (*nfcs_ce_frame_fn)(void *user, const uint8_t *cmd, size_t cmd_len,
						uint8_t *rsp, size_t rsp_cap, size_t *rsp_bits);

/**
 * @brief A raw NFC-A frame handler.
 *
 * Called in the pump thread, inside nfcs_process(), once per frame the
 * reader sends after activation, whatever its length and content. Must not
 * call the stack. Its time counts against the radio's reply time
 * (@ref NFCS_RF_LIMIT_REPLY_US); an answer ready later is not sent. The
 * radio starts the answer on the NFC-A reply grid (rf.h).
 *
 * Bits and parity bits are laid out as in struct nfcs_rf_frame: bit 0 of
 * byte 0 first on air; the parity bit after data byte i is bit (i % 8) of
 * byte (i / 8) of the parity array; a partial last byte has none.
 *
 * @param user     The pointer given to NFCS_CE_RAW_A_DEFINE().
 * @param cmd      The frame's data bits as received, nothing checked or
 *                 removed (a CRC_A the reader sent is part of them). Valid
 *                 during the call.
 * @param cmd_par  Its parity bits as received, one per whole byte.
 * @param cmd_bits Bits at @p cmd, at least 1; fewer than 8 for a short
 *                 frame, which has no parity bit.
 * @param rsp      Where to write the answer's data bits; the stack's buffer.
 * @param rsp_par  Where to write its parity bits, one per whole byte; the
 *                 stack's buffer, cleared before the call.
 * @param rsp_cap  Bytes at @p rsp: CONFIG_NFC_STACK_CE_FRAME_MAX.
 * @param rsp_bits Out, with @c NFCS_CE_SEND: bits of the answer. 8 or
 *                 more, a multiple of 8: whole bytes, each sent followed by
 *                 its bit of @p rsp_par, nothing added. 1 to 7: a short frame
 *                 without a parity bit (a 4-bit answer), bit 0 of rsp[0]
 *                 first. Any other count, or more than @p rsp_cap bytes,
 *                 sends nothing, as @ref NFCS_CE_SILENT does; a frame longer
 *                 than the radio carries with caller parity is not sent
 *                 either.
 *
 * @return What to do. A value outside enum nfcs_ce_action is taken as
 *         @ref NFCS_CE_SILENT.
 */
typedef enum nfcs_ce_action (*nfcs_ce_raw_fn)(void *user, const uint8_t *cmd,
					      const uint8_t *cmd_par, size_t cmd_bits, uint8_t *rsp,
					      uint8_t *rsp_par, size_t rsp_cap, size_t *rsp_bits);

/**
 * @brief An APDU handler.
 *
 * Called in the pump thread, inside nfcs_process(), once per whole command
 * APDU the reader sends (ce.h, APDU handler). Must not call the stack. Its
 * time counts against the answer's latest start (the radio's
 * @ref NFCS_RF_LIMIT_REPLY_US and the frame waiting time of the ATS); an
 * answer ready later is not sent.
 *
 * @param user    The pointer given to NFCS_CE_APDU_A_DEFINE().
 * @param cmd     The command APDU. Valid during the call.
 * @param cmd_len Bytes at @p cmd, 1 to CONFIG_NFC_STACK_CE_APDU_MAX.
 * @param rsp     Where to write the response APDU; the profile's buffer, not
 *                the one at @p cmd.
 * @param rsp_cap Bytes at @p rsp: CONFIG_NFC_STACK_CE_APDU_MAX.
 * @param rsp_len Out, with @c NFCS_CE_SEND: bytes of the response at
 *                @p rsp, its status word last, 0 to @p rsp_cap. More than
 *                @p rsp_cap sends nothing, as @ref NFCS_CE_SILENT does.
 *
 * @return What to do. A value outside enum nfcs_ce_action is taken as
 *         @ref NFCS_CE_SILENT.
 */
typedef enum nfcs_ce_action (*nfcs_ce_apdu_fn)(void *user, const uint8_t *cmd, size_t cmd_len,
					       uint8_t *rsp, size_t rsp_cap, size_t *rsp_len);

/**
 * @brief Answer times of a stack, recorded from the pump (ce.h, Latency).
 *
 * The caller owns it and sets @c samples and @c samples_cap; every other
 * field is written by the stack. Times are in microseconds, from the
 * system's cycle counter, rounded down.
 */
struct nfcs_ce_latency {
	/** Answers sent. */
	uint32_t count;
	/**
	 * Answers not sent because their latest start had passed: the stack's
	 * own check, or the radio's -ETIMEDOUT.
	 */
	uint32_t missed;
	/** Smallest time of the answers sent; valid when @c count is above 0. */
	uint32_t min_us;
	/** Largest time of the answers sent; valid when @c count is above 0. */
	uint32_t max_us;
	/** Sum of the times of the answers sent. */
	uint64_t sum_us;
	/** Time of the last answer sent. */
	uint32_t last_us;
	/**
	 * In: NULL, or a buffer of @c samples_cap times. Answer n (0 the first)
	 * is written at samples[n % samples_cap], so the buffer holds the last
	 * min(@c count, @c samples_cap) answers.
	 */
	uint32_t *samples;
	/** In: entries at @c samples. */
	size_t samples_cap;
};

/**
 * @brief The bytes of the ATS a caller gives an ISO-DEP card on NFC-A
 *        (NFCS_CE_APDU_A_ATS_DEFINE(); Digital 2.3 section 14.6.2, Table 58).
 *
 * Set by designated initialisers: a member a later version adds is then left
 * out, and keeps the value the stack chooses for that byte today. The other
 * bytes of the ATS are the stack's (ce.h, "Type 4 tag, activation and
 * ISO-DEP"), or on a controller the controller's (ce.h, "Controller").
 */
struct nfcs_ce_ats {
	/**
	 * Interface byte TA(1), the bit rates offered (Digital 2.3 Table 61): sent
	 * as given. b4 is RFU and must be 0; nfcs_start() returns @c -EINVAL
	 * otherwise. The stack stays at 106 kbit/s both ways whatever it offers
	 * (ce.h, PPS).
	 */
	uint8_t ta1;
	/** The historical bytes T1 to Tk; NULL with @c hist_len 0. */
	const uint8_t *hist;
	/** Their number, 0 to 15 (Digital 2.3 section 14.6.2); more is @c -EINVAL at nfcs_start().
	 */
	size_t hist_len;
	/**
	 * FSCI of T0, the largest frame the card takes (Digital 2.3 Table 60); 0
	 * for not stated. The stack announces it when it is not above the FSCI the
	 * stack would choose (ce.h, "Type 4 tag, activation and ISO-DEP"), and
	 * its own otherwise, so it never announces a frame it cannot take. A
	 * listener announces 2h to Ch (FSC_T4AT,MIN 32 bytes, Table 114; Dh to Fh
	 * RFU): 1h and Dh to Fh are @c -EINVAL at nfcs_start(). On a controller
	 * the FSCI stays the controller's (NCI 2.0 Table 42 has no parameter for
	 * it); a value outside that range is @c -EINVAL there too.
	 */
	uint8_t fsci;
	/**
	 * Interface byte TB(1), FWI in b8 to b5 and SFGI in b4 to b1 (Digital 2.3
	 * Table 62); 0 for not stated. The stack announces the larger of this FWI
	 * and the one it would choose (ce.h, "Type 4 tag, activation and
	 * ISO-DEP"), so the card never announces a frame waiting time shorter than
	 * the radio needs (Req 14.8.1.4), and this SFGI as given, a guard time the
	 * reader keeps before its next frame (Req 14.8.2.1); the stack is ready at
	 * once. 00h (FWI 0, SFGI 0) so gives what not stating does. A listener
	 * sets FWI and SFGI to 8 at most (FWI_T4AT,MAX and SFGI_T4AT,MAX, Table
	 * 114; 15 is RFU): a nibble above 8 is @c -EINVAL at nfcs_start(). On a
	 * controller the backend gives the stated TB(1) to the controller as it
	 * is, its FWI not raised (ce.h, "Controller"); a value outside that range
	 * is @c -EINVAL there too.
	 */
	uint8_t tb1;
};

/** @cond INTERNAL_HIDDEN */

/* Smallest and largest Type 2 image: 16 blocks (T2TOP 2.1), one sector (T2TOP 2). */
#define NFCS_CE_T2T_MEM_MIN 64U
#define NFCS_CE_T2T_MEM_MAX 1024U

/*
 * Smallest and largest Type 4 message buffer: the maximum NDEF file size of
 * the NDEF File Control TLV is at least 0005h (T4TOP section 5.1.2.1), the
 * file holds NLEN, 2 bytes, before the message (T4TOP Table 8), and offsets
 * of ReadBinary and UpdateBinary reach 0000h to 7FFFh (T4TOP Tables 17, 25),
 * so a file of up to 8000h bytes.
 */
#define NFCS_CE_T4T_MSG_MIN 3U
#define NFCS_CE_T4T_MSG_MAX 0x7FFEU
/* Bytes of the CC file: CCLEN 000Fh (T4TOP Table 4). */
#define NFCS_CE_T4T_CC_LEN  15U

/* Most historical bytes of the ATS of an APDU profile. Digital 2.3 section 14.6.2. */
#define NFCS_CE_HIST_MAX 15U

struct nfcs_ce_t4t_data;
struct nfcs_ce_apdu_data;

/*
 * The dynamic lock bytes of a Type 2 profile as nfcs_start() found them in the image: where they
 * start, how many bytes and how many lock bits (T2TOP section 2.2.2); count 0 when there are none.
 * Written by nfcs_start() and nfcs_stop() only (ce/ce_t2t.c).
 */
struct nfcs_ce_t2t_data {
	size_t first;
	size_t count;
	size_t bits;
};

#if defined(CONFIG_NFC_STACK_CE_ISODEP)
/* The ISO-DEP session of a Type 4 or APDU profile, written by the pump only (ce/ce_isodep.c). */
struct nfcs_ce_isodep_data {
	/* Fixed at nfcs_start(): FSCI, FWI, SFGI and the largest block to send. */
	uint8_t fsci;
	uint8_t fwi;
	uint8_t sfgi;
	size_t frame_max;
	/* The command buffer and its size, and where the response is taken from. */
	uint8_t *cmd;
	size_t cmd_cap;
	const uint8_t *rsp;
	/* Per activation. */
	uint8_t state;
	uint8_t bn;
	uint8_t did;
	bool pps_open;
	bool rx_chain;
	bool tx_chain;
	bool overflow;
	/* The last block sent answers an NDEF write and has not gone out (ce.h, Type 4 tag). */
	bool last_written;
	uint16_t fsd;
	/* Bytes of the last block sent, in the stack's tx buffer; 0 for none. */
	size_t last_len;
	/* Command being received, then the response being sent. */
	size_t apdu_len;
	size_t rsp_off;
};
#endif

#if defined(CONFIG_NFC_STACK_CE_APDU)
/* The session and buffers of an APDU profile, written by the pump only. */
struct nfcs_ce_apdu_data {
	struct nfcs_ce_isodep_data iso;
	uint8_t cmd[CONFIG_NFC_STACK_CE_APDU_MAX];
	uint8_t rsp[CONFIG_NFC_STACK_CE_APDU_MAX];
};
#endif

#if defined(CONFIG_NFC_STACK_CE_T4T)
/* The session of a Type 4 profile, written by the pump only (ce/ce_isodep.c, ce/ce_t4t.c). */
struct nfcs_ce_t4t_data {
	/* ISO-DEP; the response is written over the command, in @c apdu. */
	struct nfcs_ce_isodep_data iso;
	uint8_t apdu[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	/* The NDEF Tag Application. */
	bool app_selected;
	uint8_t file;
	uint8_t cc[NFCS_CE_T4T_CC_LEN];
};
#endif

/** @endcond */

/**
 * @brief A card to emulate. Define with one of the NFCS_CE_*_DEFINE() macros below.
 *
 * The fields are private to the stack.
 */
struct nfcs_ce_profile {
	/** @cond INTERNAL_HIDDEN */
	enum nfcs_ce_kind kind;
	const struct nfcs_listen_a *listen_a;
	uint8_t *mem;
	size_t mem_len;
	size_t *msg_len;
	bool read_only;
	nfcs_ce_frame_fn fn;
	void *user;
	struct nfcs_ce_t4t_data *t4t;
	nfcs_ce_raw_fn raw_fn;
	/* Technology, an enum nfcs_tech; 0, NFC-A, for the kinds that have no other. */
	uint8_t tech;
	const struct nfcs_listen_b *listen_b;
	const struct nfcs_listen_f *listen_f;
	const struct nfcs_listen_v *listen_v;
	/* APDU kind: ATS historical bytes, the handler and the session. */
	const uint8_t *hist;
	size_t hist_len;
	nfcs_ce_apdu_fn apdu_fn;
	struct nfcs_ce_apdu_data *apdu;
	/* Type 2 kind: the lock layout nfcs_start() read from the image. */
	struct nfcs_ce_t2t_data *t2t;
	/* APDU kind on NFC-A: the caller's ATS (NFCS_CE_APDU_A_ATS_DEFINE()); NULL for the others.
	 */
	const struct nfcs_ce_ats *ats;
	bool ats_given;
	/** @endcond */
};

/** @cond INTERNAL_HIDDEN */

/* TA(1) b4: RFU, coded 0 by a listener. Digital 2.3 Table 61. */
#define NFCS_CE_TA1_RFU 0x08U

/*
 * FSCI a listener may announce: 2h (FSC 32, FSC_T4AT,MIN of a listener, Digital 2.3 Table 114,
 * Req 14.6.2.13) to Ch (FSC 4096; Dh to Fh RFU, Table 60).
 */
#define NFCS_CE_FSCI_MIN 0x2U
#define NFCS_CE_FSCI_MAX 0xCU

/*
 * FWI and SFGI a listener may announce in TB(1): 0 to 8 (FWI_T4AT,MAX and SFGI_T4AT,MAX of a
 * listener, Digital 2.3 Table 114, Reqs 14.6.2.24 and 14.6.2.27; 15 is RFU, Table 62).
 */
#define NFCS_CE_TB1_NIBBLE_MAX 8U

/*
 * The TA(1) and historical bytes of the ATS of an ISO-DEP profile, for every provider (the
 * stack's ISO-DEP on a radio, the core and a controller's backend): the caller's ATS of
 * NFCS_CE_APDU_A_ATS_DEFINE(), or TA(1) 00h with the profile's own historical bytes (none for a
 * Type 4 tag, or a kind without an ATS). 0, or -EINVAL for an ATS ce.h refuses (its FSCI and
 * TB(1) included, which the stack's ISO-DEP reads, ce_isodep.c, and the TB(1) also an NCI
 * backend, nci_backend.c).
 */
static inline int nfcs_ce_ats_of(const struct nfcs_ce_profile *p, uint8_t *ta1,
				 const uint8_t **hist, size_t *hist_len)
{
	*ta1 = 0x00U;
	*hist = NULL;
	*hist_len = 0U;
	if (p->kind != NFCS_CE_APDU) {
		return 0;
	}
	if (p->ats_given) {
		if (p->ats == NULL) {
			return -EINVAL;
		}
		*ta1 = p->ats->ta1;
		*hist = p->ats->hist;
		*hist_len = p->ats->hist_len;
		if ((p->ats->fsci != 0U) &&
		    ((p->ats->fsci < NFCS_CE_FSCI_MIN) || (p->ats->fsci > NFCS_CE_FSCI_MAX))) {
			return -EINVAL;
		}
		if (((p->ats->tb1 >> 4) > NFCS_CE_TB1_NIBBLE_MAX) ||
		    ((p->ats->tb1 & 0x0FU) > NFCS_CE_TB1_NIBBLE_MAX)) {
			return -EINVAL;
		}
	} else {
		*hist = p->hist;
		*hist_len = p->hist_len;
	}
	if (((*ta1 & NFCS_CE_TA1_RFU) != 0U) || (*hist_len > NFCS_CE_HIST_MAX) ||
	    ((*hist_len != 0U) && (*hist == NULL))) {
		return -EINVAL;
	}
	return 0;
}

/** @endcond */

/**
 * @brief Define a Type 2 tag profile.
 *
 * Defines `const struct nfcs_ce_profile _name`, not static, and the state of
 * its session beside it (the lock layout nfcs_start() reads from the image);
 * use it once, at file scope. The image size is checked at build time.
 *
 * @param _name      Name of the profile.
 * @param _listen_a  Pointer to the NFC-A identity, a `const struct
 *                   nfcs_listen_a` (rf.h) that outlives the profile. Its
 *                   SEL_RES must have b7 and b6 clear (Digital 2.3 Req
 *                   6.8.2.3); nfcs_start() returns @c -EINVAL otherwise.
 * @param _mem       The memory image, a `uint8_t` array the stack reads and
 *                   writes; it outlives the profile.
 * @param _mem_len   Its size in bytes: 64 to 1024, a multiple of 4.
 * @param _read_only true: every WRITE is answered with NACK.
 */
#define NFCS_CE_T2T_DEFINE(_name, _listen_a, _mem, _mem_len, _read_only)                           \
	BUILD_ASSERT(((_mem_len) >= NFCS_CE_T2T_MEM_MIN) && ((_mem_len) <= NFCS_CE_T2T_MEM_MAX) && \
			     (((_mem_len) % 4U) == 0U),                                            \
		     "NFCS_CE_T2T_DEFINE: the image is 64 to 1024 bytes, a multiple of 4");        \
	static struct nfcs_ce_t2t_data _name##_t2t_data;                                           \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_T2T,                                                               \
		.listen_a = (_listen_a),                                                           \
		.mem = (_mem),                                                                     \
		.mem_len = (_mem_len),                                                             \
		.read_only = (_read_only),                                                         \
		.t2t = &_name##_t2t_data,                                                          \
	}

/** @cond INTERNAL_HIDDEN */
#if defined(CONFIG_NFC_STACK_CE_T4T)
#define NFCS_CE_T4T_DATA_DEFINE(_name) static struct nfcs_ce_t4t_data _name##_t4t_data
#define NFCS_CE_T4T_DATA(_name)        (&_name##_t4t_data)
#else
#define NFCS_CE_T4T_DATA_DEFINE(_name) struct nfcs_ce_t4t_data
#define NFCS_CE_T4T_DATA(_name)        NULL
#endif
/** @endcond */

/**
 * @brief Define a Type 4 tag profile (Type 4A) holding one NDEF file.
 *
 * Defines `const struct nfcs_ce_profile _name`, not static, and the state of
 * its session beside it; use it once, at file scope. The buffer size is
 * checked at build time. In a build without CONFIG_NFC_STACK_CE_T4T the
 * profile is defined all the same and nfcs_start() returns @c -ENOTSUP for
 * it.
 *
 * @param _name      Name of the profile.
 * @param _listen_a  Pointer to the NFC-A identity, a `const struct
 *                   nfcs_listen_a` (rf.h) that outlives the profile. Its
 *                   SEL_RES b7 and b6 must be 01b (Digital 2.3 Table 20);
 *                   nfcs_start() returns @c -EINVAL otherwise.
 * @param _msg       The NDEF message: a `uint8_t` array, the NDEF file from
 *                   its byte 2, that the stack reads and writes; it outlives
 *                   the profile.
 * @param _cap       Its size in bytes, 3 to 32766 (offsets stop at 7FFFh):
 *                   the largest message.
 * @param _msg_len   Pointer to a `size_t` that holds the message length
 *                   (NLEN): read at nfcs_start(), which returns @c -EINVAL
 *                   when it is above @p _cap, and written by the stack when a
 *                   reader writes NLEN.
 * @param _read_only true: every UpdateBinary is refused, and the CC says so.
 */
#define NFCS_CE_T4T_DEFINE(_name, _listen_a, _msg, _cap, _msg_len, _read_only)                     \
	BUILD_ASSERT(((_cap) >= NFCS_CE_T4T_MSG_MIN) && ((_cap) <= NFCS_CE_T4T_MSG_MAX),           \
		     "NFCS_CE_T4T_DEFINE: the message buffer is 3 to 32766 bytes");                \
	NFCS_CE_T4T_DATA_DEFINE(_name);                                                            \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_T4T,                                                               \
		.listen_a = (_listen_a),                                                           \
		.mem = (_msg),                                                                     \
		.mem_len = (_cap),                                                                 \
		.msg_len = (_msg_len),                                                             \
		.read_only = (_read_only),                                                         \
		.t4t = NFCS_CE_T4T_DATA(_name),                                                    \
	}

/**
 * @brief Define a frame-level NFC-A card profile.
 *
 * Defines `const struct nfcs_ce_profile _name`, not static; use it once, at
 * file scope.
 *
 * @param _name     Name of the profile.
 * @param _listen_a Pointer to the NFC-A identity, a `const struct
 *                  nfcs_listen_a` (rf.h) that outlives the profile.
 * @param _fn       The frame handler; not NULL, or nfcs_start() returns
 *                  @c -EINVAL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_FRAME_A_DEFINE(_name, _listen_a, _fn, _user)                                       \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_FRAME,                                                             \
		.listen_a = (_listen_a),                                                           \
		.fn = (_fn),                                                                       \
		.user = (_user),                                                                   \
	}

/**
 * @brief Define a raw NFC-A card profile: frames with the caller's parity bits.
 *
 * Defines `const struct nfcs_ce_profile _name`, not static; use it once, at
 * file scope. The radio answers collision resolution from the identity with
 * standard frames; from activation on, frames go to @p _fn and back as
 * nfcs_ce_raw_fn says.
 *
 * @param _name     Name of the profile.
 * @param _listen_a Pointer to the NFC-A identity, a `const struct
 *                  nfcs_listen_a` (rf.h) that outlives the profile.
 * @param _fn       The raw frame handler, a nfcs_ce_raw_fn; not NULL, or
 *                  nfcs_start() returns @c -EINVAL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_RAW_A_DEFINE(_name, _listen_a, _fn, _user)                                         \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_RAW_A,                                                             \
		.listen_a = (_listen_a),                                                           \
		.raw_fn = (_fn),                                                                   \
		.user = (_user),                                                                   \
	}

/** @cond INTERNAL_HIDDEN */
#if defined(CONFIG_NFC_STACK_CE_APDU)
#define NFCS_CE_APDU_DATA_DEFINE(_name) static struct nfcs_ce_apdu_data _name##_apdu_data
#define NFCS_CE_APDU_DATA(_name)        (&_name##_apdu_data)
#else
#define NFCS_CE_APDU_DATA_DEFINE(_name) struct nfcs_ce_apdu_data
#define NFCS_CE_APDU_DATA(_name)        NULL
#endif
/** @endcond */

/**
 * @brief Define an ISO-DEP card on NFC-A whose command APDUs go to a handler.
 *
 * Defines `const struct nfcs_ce_profile _name`, not static, and the state and
 * buffers of its session beside it; use it once, at file scope. The number of
 * historical bytes is checked at build time. In a build without
 * CONFIG_NFC_STACK_CE_APDU the profile is defined all the same and
 * nfcs_start() returns @c -ENOTSUP for it.
 *
 * @param _name     Name of the profile.
 * @param _listen_a Pointer to the NFC-A identity, a `const struct
 *                  nfcs_listen_a` (rf.h) that outlives the profile. Its
 *                  SEL_RES b7 and b6 must be 01b (Digital 2.3 Table 20);
 *                  nfcs_start() returns @c -EINVAL otherwise.
 * @param _hist     The historical bytes of the ATS, a `const uint8_t` array
 *                  that outlives the profile; NULL with @p _hist_len 0.
 * @param _hist_len Their number, 0 to 15 (Digital 2.3 section 14.6.2).
 * @param _fn       The APDU handler, a nfcs_ce_apdu_fn; not NULL, or
 *                  nfcs_start() returns @c -EINVAL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_APDU_A_DEFINE(_name, _listen_a, _hist, _hist_len, _fn, _user)                      \
	BUILD_ASSERT((_hist_len) <= NFCS_CE_HIST_MAX,                                              \
		     "NFCS_CE_APDU_A_DEFINE: at most 15 historical bytes");                        \
	NFCS_CE_APDU_DATA_DEFINE(_name);                                                           \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_APDU,                                                              \
		.tech = (uint8_t)NFCS_TECH_A,                                                      \
		.listen_a = (_listen_a),                                                           \
		.hist = (_hist),                                                                   \
		.hist_len = (_hist_len),                                                           \
		.apdu_fn = (_fn),                                                                  \
		.user = (_user),                                                                   \
		.apdu = NFCS_CE_APDU_DATA(_name),                                                  \
	}

/**
 * @brief Define an ISO-DEP card on NFC-A with the caller's ATS bytes.
 *
 * As NFCS_CE_APDU_A_DEFINE(), with TA(1) and the historical bytes of the ATS
 * from @p _ats (struct nfcs_ce_ats) instead of TA(1) 00h, its FSCI when it
 * states one that the stack can take, and the SFGI and FWI of its TB(1) when
 * it states one, the FWI not below the stack's own. On a radio of rf.h
 * TA(1) is sent as given and the stack stays at 106 kbit/s both ways: a PPS
 * for another divisor is not answered (ce.h, PPS), so a TA(1) that offers
 * more invites a PPS the card ignores; that cost is the caller's. On a
 * controller, ce.h "Controller" says which bytes are the profile's.
 *
 * @param _name     Name of the profile.
 * @param _listen_a Pointer to the NFC-A identity, as for NFCS_CE_APDU_A_DEFINE().
 * @param _ats      Pointer to the ATS bytes, a `const struct nfcs_ce_ats`
 *                  that outlives the profile; not NULL, a TA(1) with b4
 *                  clear, at most 15 historical bytes and not at NULL when
 *                  there are some, an FSCI of 0 or 2h to Ch, a TB(1) whose
 *                  FWI and SFGI are 8 at most, or nfcs_start() returns
 *                  @c -EINVAL.
 * @param _fn       The APDU handler; not NULL, or nfcs_start() returns
 *                  @c -EINVAL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_APDU_A_ATS_DEFINE(_name, _listen_a, _ats, _fn, _user)                              \
	NFCS_CE_APDU_DATA_DEFINE(_name);                                                           \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_APDU,                                                              \
		.tech = (uint8_t)NFCS_TECH_A,                                                      \
		.listen_a = (_listen_a),                                                           \
		.ats = (_ats),                                                                     \
		.ats_given = true,                                                                 \
		.apdu_fn = (_fn),                                                                  \
		.user = (_user),                                                                   \
		.apdu = NFCS_CE_APDU_DATA(_name),                                                  \
	}

/**
 * @brief Define an ISO-DEP card on NFC-B whose command APDUs go to a handler.
 *
 * As NFCS_CE_APDU_A_DEFINE(), on NFC-B. A controller serves it ("Controller"
 * above); on a radio of rf.h nfcs_start() checks the profile (@c -EINVAL as
 * below) and returns @c -ENOTSUP (ce.h, kinds).
 *
 * @param _name     Name of the profile.
 * @param _listen_b Pointer to the NFC-B identity, a `const struct
 *                  nfcs_listen_b` (rf.h) that outlives the profile; not
 *                  NULL, a Protocol Info of 3 or 4 bytes or none, and one
 *                  stated has Protocol_Type b1 set, Type 4B (Digital 2.3
 *                  Table 33, Req 7.6.2.22); nfcs_start() returns
 *                  @c -EINVAL otherwise.
 * @param _fn       The APDU handler; not NULL, or nfcs_start() returns
 *                  @c -EINVAL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_APDU_B_DEFINE(_name, _listen_b, _fn, _user)                                        \
	NFCS_CE_APDU_DATA_DEFINE(_name);                                                           \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_APDU,                                                              \
		.tech = (uint8_t)NFCS_TECH_B,                                                      \
		.listen_b = (_listen_b),                                                           \
		.apdu_fn = (_fn),                                                                  \
		.user = (_user),                                                                   \
		.apdu = NFCS_CE_APDU_DATA(_name),                                                  \
	}

/**
 * @brief Define a frame-level NFC-F card profile.
 *
 * As NFCS_CE_FRAME_A_DEFINE(), on NFC-F: the radio answers SENSF_REQ from
 * @p _listen_f, and every frame after that goes to @p _fn, its LEN byte first
 * and CRC_F removed; the answer, its LEN byte first, is sent with CRC_F
 * added. An answer of fewer than 8 bits is not sent (no short frame on
 * NFC-F).
 *
 * @param _name     Name of the profile.
 * @param _listen_f Pointer to the NFC-F identity, a `const struct
 *                  nfcs_listen_f` (rf.h) that outlives the profile; not
 *                  NULL, or nfcs_start() returns @c -EINVAL.
 * @param _fn       The frame handler; not NULL, or nfcs_start() returns
 *                  @c -EINVAL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_FRAME_F_DEFINE(_name, _listen_f, _fn, _user)                                       \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_FRAME,                                                             \
		.tech = (uint8_t)NFCS_TECH_F,                                                      \
		.listen_f = (_listen_f),                                                           \
		.fn = (_fn),                                                                       \
		.user = (_user),                                                                   \
	}

/**
 * @brief Define a frame-level NFC-B card profile.
 *
 * As NFCS_CE_FRAME_F_DEFINE(), on NFC-B with CRC_B: the radio answers
 * ALLB_REQ and SENSB_REQ from @p _listen_b.
 *
 * @param _name     Name of the profile.
 * @param _listen_b Pointer to the NFC-B identity, not NULL.
 * @param _fn       The frame handler, not NULL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_FRAME_B_DEFINE(_name, _listen_b, _fn, _user)                                       \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_FRAME,                                                             \
		.tech = (uint8_t)NFCS_TECH_B,                                                      \
		.listen_b = (_listen_b),                                                           \
		.fn = (_fn),                                                                       \
		.user = (_user),                                                                   \
	}

/**
 * @brief Define a frame-level NFC-V card profile.
 *
 * As NFCS_CE_FRAME_F_DEFINE(), on NFC-V with CRC_V: the radio answers
 * INVENTORY_REQ from @p _listen_v.
 *
 * @param _name     Name of the profile.
 * @param _listen_v Pointer to the NFC-V identity, not NULL.
 * @param _fn       The frame handler, not NULL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_FRAME_V_DEFINE(_name, _listen_v, _fn, _user)                                       \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_FRAME,                                                             \
		.tech = (uint8_t)NFCS_TECH_V,                                                      \
		.listen_v = (_listen_v),                                                           \
		.fn = (_fn),                                                                       \
		.user = (_user),                                                                   \
	}

/**
 * @brief The kind a profile was defined with.
 *
 * Any thread.
 *
 * @param p The profile; not NULL.
 *
 * @return Its kind.
 */
static inline enum nfcs_ce_kind nfcs_ce_profile_kind(const struct nfcs_ce_profile *p)
{
	return p->kind;
}

/**
 * @brief The technology a profile listens on.
 *
 * Any thread. NFC-A for the kinds that exist on NFC-A only.
 *
 * @param p The profile; not NULL.
 *
 * @return Its technology.
 */
static inline enum nfcs_tech nfcs_ce_profile_tech(const struct nfcs_ce_profile *p)
{
	return (enum nfcs_tech)p->tech;
}

/**
 * @brief Have the stack record its answer times into @p lat (ce.h, Latency).
 *
 * While the stack is stopped, or from the pump between nfcs_process()
 * calls; never from an interrupt, and it does not block. Clears the counters of @p lat (count,
 * missed, min, max, sum, last) and keeps its @c samples and @c samples_cap. The record goes on
 * across nfcs_stop() and nfcs_start() until another call.
 *
 * @param stack The stack.
 * @param lat   Where to record, owned by the caller and outliving the
 *              record; NULL to stop recording.
 *
 * @retval 0        Recording (or stopped, with NULL).
 * @retval -EINVAL  @p stack is NULL, or @c samples is NULL with
 *                  @c samples_cap above 0.
 * @retval -ENOTSUP Built without CONFIG_NFC_STACK_CE.
 */
int nfcs_ce_latency_attach(struct nfcs_stack *stack, struct nfcs_ce_latency *lat);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_CE_H_ */
