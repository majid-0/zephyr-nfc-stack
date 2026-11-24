/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 1.11, 4.1, 5, 6.4,
 *          6.8.2, 6.10, 14.4, 14.6 to 14.8, 16.1 to 16.3 and B.1, B.2, B.7, B.9 (Figures 6, 38;
 *          Tables 20, 22, 23, 54 to 63, 74 to 80, 108, 109, 114, 116);
 *          NFC Forum Activity 2.3 (2023-02-03) sections 6.10, 9.4.4, 9.5.5 and 9.6.5 and
 *          Tables 20, 22
 */

/**
 * @file
 * @brief Type 4A activation (RATS, ATS) and the ISO-DEP block protocol, poll
 *        side, NFC-A at 106 kbit/s.
 *
 * Written to Digital Protocol 2.3 ("Digital 2.3" below). Its section 14
 * names "Appendix B.6" for the Type 4A values; they are in Appendix B.7,
 * Table 114, which is what this file cites. The Activity citations are
 * those of Activity 2.3.
 *
 * Three calls reach the radio: nfcs_dig_isodep_activate() sends RATS and
 * reads the ATS (Activity 2.3 Req 9.4.4.13, Symbol 12; the ALL_REQ and
 * SEL_REQ before it are nfcs_act_nfca_activate()); nfcs_dig_isodep_exchange()
 * carries one whole command message and returns one whole answer, with
 * chaining both ways, S(WTX) and the error handling of Digital 2.3 section
 * 16.2.6 inside it; nfcs_dig_isodep_deselect() is the Device Deactivation of
 * Activity 2.3 section 9.6.5. The pure helpers below hold the coding and the
 * arithmetic, so that tests reach them directly.
 *
 * Why one header and not an activity_nfca4.h: what Activity 2.3 adds for a
 * Type 4A device beyond the Type 2 activation is one step, "send RATS and
 * handle the ATS as Digital says" (Req 9.4.4.13), and one deactivation step,
 * "send S(DESELECT) as Digital says" (Req 9.6.5.1). Both are Digital
 * Protocol commands (Digital 2.3 sections 14.6 and 16.2.7), like those of
 * digital_nfca.h, and share the block coding and the session state of the
 * exchange. A separate activity header would hold no rule of its own.
 *
 * Fixed choices:
 * - RATS with FSDI 8h and DID 0. No block the reader sends carries a DID or a
 *   NAD byte (PCB b4 = b3 = 0; Digital 2.3 Reqs 16.1.2.11 and 16.1.2.17). A
 *   card block may carry either (nfcs_dig_isodep_block_parse()): a NAD byte
 *   in an I-block is taken off (Req 16.1.2.7); a DID byte is taken off
 *   (Reqs 16.1.2.5, 16.1.2.8) and must name DID 0, else -EPROTO. No Poll
 *   Mode requirement says what the reader does with another DID; CHOSEN,
 *   for the reason that a Listener that supports DID answers with the DID
 *   negotiated (Req 16.1.2.12, a Listen Mode requirement).
 * - No parameter selection: Digital 2.3 defines no bit rate above 106 kbit/s
 *   for NFC-A (NOTE after Req 14.6.2.18), and the reader stays at 106 kbit/s
 *   whatever TA(1) says.
 * - Retries, all CHOSEN within Digital 2.3's ranges: nISODEP,RETRY,WTX = 2,
 *   the least Table 116 prints; nT4AT,RETRY,RATS = 0, within the 0 to 1 of
 *   Table 114 (Req 14.7.1.1): RATS is sent once; nISODEP,RETRY,DESELECT =
 *   0, within the 0 to 5 of Table 116 (Reqs 16.2.7.6, 16.2.7.7):
 *   S(DESELECT) is sent once, as the field goes off right after a release,
 *   which ends the card's session in every case. R(NAK): at most 3 in a row
 *   in all, the first and two more (Reqs 16.2.6.3, 16.2.6.5, Table 116).
 *   R(ACK) sent again for the same card block: at most 3 in a row in all,
 *   the first and two more (Reqs 16.2.6.6, 16.2.6.8, Table 116); the R(ACK)
 *   that acknowledged the card's block is not one of them. Both CHOSEN.
 *   Those Reqs count "error recovery R(NAK) blocks" and "error recovery
 *   R(ACK) blocks", which may mean every block sent after the error or only
 *   those after the first one, which Reqs 16.2.6.3 and 16.2.6.6 order on
 *   their own; 3 in all gives nISODEP,RETRY,NAK and nISODEP,RETRY,ACK = 3
 *   or 2, within 2 to 5 under either reading.
 *
 * Block numbers. Digital 2.3 section 16.2.4 says how each side starts and
 * toggles its number but does not say which number a block carries. It
 * implies one premise without stating it (INFERRED): every block, from
 * either side, carries its sender's current block number. With that premise
 * the numbering is forced. The reader starts at 0 (Req 16.2.4.1) and the
 * card at 1 (Req 16.2.4.2). The card toggles when a valid I-block makes it
 * send an answer, before that answer (Req 16.2.4.4), so it answers the
 * reader's I(n) with I(n) or R(ACK)(n). The reader toggles its number @c bn
 * when a Valid I-block or R(ACK) carries it (Req 16.2.4.3), before it sends
 * anything else, so its R(ACK) for a chained card block carries the toggled
 * number, which is not the card's, and the card goes on with its chain
 * (Reqs 16.2.4.5, 16.2.5.11). An R-block that repeats the number of the
 * reader's last I-block equals the card's when the card got that I-block,
 * and the card sends its last block again (Req 16.2.5.9); when the card did
 * not get it, the number differs, the card answers R(ACK) with its own
 * number (Req 16.2.5.10), and that R(ACK) differs from the reader's number,
 * which is the case of Req 16.2.5.3 in which the reader sends its I-block
 * again; an R(ACK) with the reader's number lets the reader's chain go on
 * (Req 16.2.5.5). Each of these rules holds as written only under the
 * premise. The decision table below, and a card model built from it, rest on
 * it; a real card confirms it.
 *
 * Block lengths. FSC and FSD count the whole block, PCB and CRC_A included:
 * Digital 2.3 Reqs 14.6.1.4 and 14.6.2.9 bound the data bytes of a frame by
 * FSD and FSC, section 6.4 (Figure 6) counts CRC_A among a frame's data
 * bytes, and Figure 38 draws the CRC inside the block. A block is at most
 * NFCS_DIG_ISODEP_BLOCK_MAX bytes before CRC_A, either way.
 *
 * Frames. Every block, RATS and S(DESELECT) is one standard frame through
 * nfcs_dig_nfca_frame(): NFCS_RF_TX_CRC and NFCS_RF_RX_CRC (the radio adds
 * CRC_A, checks the answer's and takes it off; Digital 2.3 Req 16.1.4.1); the
 * receive mask is the radio's (digital_nfca.h; ISO-DEP answers are on the
 * FDT_A,LISTEN grid of the "all other commands" row, Tables 22 and 23), tx at
 * @p buf + NFCS_DIG_ISODEP_BLOCK_MAX with rx_cap NFCS_DIG_ISODEP_BLOCK_MAX.
 * nfcs_dig_nfca_frame() keeps FDT_A,POLL,MIN (Req 6.10.3.1) before each one.
 * What the radio returns for the answer means, here:
 * - 0 with whole bytes: a Correct Frame of 1 to NFCS_DIG_ISODEP_BLOCK_MAX
 *   bytes, CRC_A removed.
 * - -EBADMSG, or 0 with fewer than 8 bits or none (rf.h returns such an
 *   answer whole, without CRC_A): a Transmission Error (wrong CRC_A, parity,
 *   a partial byte, a frame with no byte besides CRC_A), whatever the
 *   frame's length (EMD below).
 * - -EMSGSIZE: a frame longer than FSD, a Syntax Error (Req 14.6.1.4), so a
 *   Protocol Error (section 1.11).
 * - -ETIMEDOUT: a Timeout Error, no answer within the protocol's whole wait.
 * - -EIO, -ECANCELED: passed on.
 *
 * EMD. KNOWN DEPARTURE from Digital 2.3 Req 4.1.1.1: every Transmission
 * Error is acted on, whatever the length of the damaged frame. Req 4.1.1.1
 * has the reader ignore a damaged frame of fewer than 4 bytes when it waits
 * for the ATS or for an ISO-DEP block (the S(DESELECT) response included),
 * and be ready to receive again within tRECOVERY,MAX (1280 fc, Table 108)
 * after its end; only a damaged frame of 4 bytes or more is a Transmission
 * Error to handle (Reqs 14.7.1.3, 16.2.6.3, 16.2.6.6, 16.2.7.6). The reason:
 * rf.h does not report the length of a damaged frame, and a radio does
 * not go on receiving after it has reported one. The cost: after a short
 * damaged frame (noise, or a damaged R-block, S(DESELECT) response or ATS of
 * TL 1) an exchange sends its retry block 500 us (FDT_A,POLL,MIN) later, an
 * activation ends with -EBADMSG and a release reports -EBADMSG, where
 * Digital 2.3 keeps the reader listening until its wait ends; a valid frame
 * the card would still have sent within that wait is lost.
 *
 * Waits handed to the radio as fwt_fc, in carrier periods (fc), with
 * Delta FWT_T4AT = 49152 fc and Delta T_T4AT,POLL = 16.4 ms = 222384 fc
 * (Table 114):
 * - after RATS: NFCS_DIG_ISODEP_RATS_WAIT_FC = FWT_T4AT,ACTIVATION + Delta
 *   FWT_T4AT + Delta T_T4AT,POLL - margin = 71680 + 49152 + 222384 - 13560
 *   = 329656 (Req 14.8.1.1);
 * - after an I-block, R(ACK) or R(NAK): NFCS_DIG_ISODEP_BLOCK_WAIT_FC(FWT) =
 *   FWT + Delta FWT_T4AT + Delta T_T4AT,POLL - margin = FWT + 257976, FWT =
 *   nfcs_dig_isodep_fwt_fc() (Req 14.8.1.3);
 * - after an S(WTX) response: NFCS_DIG_ISODEP_BLOCK_WAIT_FC(FWT_TEMP) =
 *   FWT_TEMP + 257976, FWT_TEMP = nfcs_dig_isodep_fwt_temp_fc() (Req
 *   16.3.2.1);
 * - after S(DESELECT): NFCS_DIG_ISODEP_DESELECT_WAIT_FC =
 *   FWT_ISODEP,DEACTIVATION = 71680 (Reqs 16.2.7.3, 16.2.7.7; see the
 *   constant).
 * Each wait is handed to the radio whole, cut only to the radio's
 * NFCS_RF_LIMIT_FWT_FC_MAX; @c xfer->timeout never shortens one
 * (nfcs_dig_isodep_exchange(), Budget). Every wait but the one after
 * S(DESELECT) is longer than the least wait the documents ask, by at least
 * Delta T_T4AT,POLL - margin = 208824 fc, and ends no later than the point
 * at which the documents have the reader raise a Timeout Error as long as
 * what the radio adds to a wait (its rounding to its timer step, where it
 * counts the wait from, its start-detection delay; the radio provider
 * states them) stays below the margin. The wait after S(DESELECT) has no
 * such room: its least wait and its Timeout Error point are the same (see
 * the constant). The longest, NFCS_DIG_ISODEP_BLOCK_WAIT_FC(
 * NFCS_DIG_ISODEP_FWT_MAX_FC) = 67366840 fc (4.97 s), must not be above the
 * radio's NFCS_RF_LIMIT_FWT_FC_MAX for the protocol's waits to be met in
 * full.
 *
 * Sleeps, as in digital_backend.h: under 1 ms k_busy_wait(); 1 ms and more
 * k_sem_take() on @p wake in a loop until a timepoint of the wait rounded up
 * to whole ticks plus one tick has passed, reading @p cancel after each take.
 *
 * Errors, one code each (digital_nfca.h, digital_t2t.h): Transmission Error
 * -EBADMSG, Protocol Error -EPROTO, Timeout Error -ETIMEDOUT, the radio
 * misbehaving -EIO (also its refusal of a frame this layer built),
 * a cancel -ECANCELED. An Unrecoverable Protocol, Transmission or Timeout
 * Exception of Digital 2.3 is the return of -EPROTO, -EBADMSG or
 * -ETIMEDOUT: error handling stops there (Reqs 5.1.1.1 to 5.1.1.3), and
 * nothing more is sent on the application's behalf.
 *
 * Semantic Errors. Digital 2.3 section 1.11 defines a Semantic Error as a
 * Correct Frame without Syntax Error that comes when it is not expected, and
 * a Protocol Error as a Semantic Error or a Syntax Error; Reqs 16.2.5.4 to
 * 16.2.5.6 name cases of it. The other blocks this header refuses as
 * unexpected (an I-block with the wrong number, an I-block answering a
 * chaining block, an R-block where none can come, S(DESELECT) inside an
 * exchange, anything but the S(DESELECT) response after a request) are
 * cases by the definition, so Protocol Errors, raised as Reqs 16.2.6.4 and
 * 16.2.6.7 (and 16.2.7.5 after S(DESELECT)) say.
 *
 * Rules for every function here that sends a frame: thread only, never from
 * an interrupt; it blocks, within the bound it states; the radio is owned,
 * in poll NFC-A, and has its field on, with the device selected (ACTIVE_A
 * or ACTIVE_A*) or activated; @p cancel is read before every frame and after
 * every sleep. Buffers are borrowed for the call. It logs the cause of every
 * error return at debug level and dumps every block sent and received at
 * debug level, in the log module nfc_stack_digital (LOG_MODULE_DECLARE).
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_ISODEP_H_
#define NFC_STACK_BACKEND_DIGITAL_ISODEP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#include "digital_nfca.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- Activation: RATS and ATS ------------------------------------------- */

/** RATS start byte. Digital 2.3 Table 54. */
#define NFCS_DIG_ISODEP_RATS_CMD 0xE0U

/** FSDI the reader sends: 8h, FSD = 256. Digital 2.3 Req 14.6.1.8, Table 56. */
#define NFCS_DIG_ISODEP_FSDI 0x8U

/**
 * DID the reader sends: 0, in the allowed 0 to 14 (Digital 2.3 Req 14.6.1.10).
 * CHOSEN; Req 14.6.1.12 recommends it for a single Listener.
 */
#define NFCS_DIG_ISODEP_DID 0x0U

/** RATS PARAM: FSDI in b8 to b5, DID in b4 to b1, so 80h. Digital 2.3 Table 55. */
#define NFCS_DIG_ISODEP_RATS_PARAM ((uint8_t)((NFCS_DIG_ISODEP_FSDI << 4) | NFCS_DIG_ISODEP_DID))

/** Bytes of RATS before CRC_A. Digital 2.3 Table 54. */
#define NFCS_DIG_ISODEP_RATS_LEN 2U

/**
 * FSD for FSDI 8h, 256 bytes, which is also FSD_T4AT,MIN. Digital 2.3 Table
 * 56, Req 14.6.1.6, Table 114.
 */
#define NFCS_DIG_ISODEP_FSD 256U

/**
 * Largest block, either way, without its CRC_A: FSD - 2 = 254 bytes. FSC is
 * held to 256 too (NFCS_DIG_ISODEP_FSCI_MAX). FSD and FSC count CRC_A:
 * Digital 2.3 Reqs 14.6.1.4 and 14.6.2.9 with section 6.4 and Figure 38
 * (Block lengths, file comment).
 */
#define NFCS_DIG_ISODEP_BLOCK_MAX (NFCS_DIG_ISODEP_FSD - NFCS_DIG_NFCA_CRC_A_LEN)

/**
 * Bytes of the buffer every radio-facing call here borrows: the block sent at
 * offset 0, the block received at offset NFCS_DIG_ISODEP_BLOCK_MAX.
 */
#define NFCS_DIG_ISODEP_BUF_SIZE (2U * NFCS_DIG_ISODEP_BLOCK_MAX)

/** T0: TA(1), TB(1), TC(1) transmitted (b5, b6, b7); FSCI in b4 to b1. Digital 2.3 Table 59. */
#define NFCS_DIG_ISODEP_T0_TA   BIT(4)
#define NFCS_DIG_ISODEP_T0_TB   BIT(5)
#define NFCS_DIG_ISODEP_T0_TC   BIT(6)
#define NFCS_DIG_ISODEP_T0_FSCI GENMASK(3, 0)

/**
 * TA(1) b4, RFU: when set, TA(1) is read as 106 kbit/s only. Digital 2.3
 * Table 61, Req 14.6.2.20. Its user is the tests, which pin the document's
 * value: the code uses no bit of TA(1), 106 kbit/s being the only rate.
 */
#define NFCS_DIG_ISODEP_TA_RFU BIT(3)

/** TB(1): FWI in b8 to b5, SFGI in b4 to b1. Digital 2.3 Table 62. */
#define NFCS_DIG_ISODEP_TB_FWI  GENMASK(7, 4)
#define NFCS_DIG_ISODEP_TB_SFGI GENMASK(3, 0)

/** FSCI when T0 is absent: 2, FSC = 32. Digital 2.3 section 14.6.2 (text before Table 60). */
#define NFCS_DIG_ISODEP_FSCI_DEFAULT 2U

/**
 * Highest FSCI this reader uses: 8h, FSC = 256; every FSCI above it is read
 * as 8h. CHOSEN: Digital 2.3 Table 60 gives 9h to Ch the sizes 512 to 4096,
 * and Req 14.6.2.14 reads Dh to Fh as Ch, but this reader's FSD and buffers
 * are 256 bytes. Its blocks then stay within the card's FSC (Req 14.6.2.9),
 * and its chaining blocks are 256 bytes long, as Req 16.2.3.2 asks when FSC
 * is above 256.
 */
#define NFCS_DIG_ISODEP_FSCI_MAX 8U

/**
 * FWI when TB(1) is absent, and for a received 15: 4. Digital 2.3 section
 * 14.6.2, Reqs 14.6.2.15 and 14.6.2.25.
 */
#define NFCS_DIG_ISODEP_FWI_DEFAULT 4U

/**
 * SFGI when TB(1) is absent, and for a received 15: 0. Digital 2.3 section
 * 14.6.2, Reqs 14.6.2.15 and 14.6.2.28.
 */
#define NFCS_DIG_ISODEP_SFGI_DEFAULT 0U

/** FWI and SFGI value 15, RFU. Digital 2.3 section 14.6.2, Reqs 14.6.2.25 and 14.6.2.28. */
#define NFCS_DIG_ISODEP_XI_RFU 15U

/** FWI_T4AT,MAX, Poll Mode: 14. Digital 2.3 Table 114, Req 14.6.2.23. */
#define NFCS_DIG_ISODEP_FWI_MAX 14U

/** FWT and SFGT unit: 256 x 16 fc = 4096 fc. Digital 2.3 sections 14.8.1 and 14.8.2. */
#define NFCS_DIG_ISODEP_FWT_UNIT_FC 4096U

/** Longest FWT, and bound of FWT_TEMP: 4096 x 2^14 fc. Digital 2.3 Req 16.2.2.10, Table 114. */
#define NFCS_DIG_ISODEP_FWT_MAX_FC (NFCS_DIG_ISODEP_FWT_UNIT_FC << NFCS_DIG_ISODEP_FWI_MAX)

/** Delta SFGT_T4AT: 384 x 2^SFGI fc; this is its unit. Digital 2.3 section 14.8.2. */
#define NFCS_DIG_ISODEP_DSFGT_UNIT_FC 384U

/** FWT_T4AT,ACTIVATION, Poll Mode: 71680 fc. Digital 2.3 Req 14.8.1.1, Table 114. */
#define NFCS_DIG_ISODEP_FWT_ACTIVATION_FC 71680U

/** FWT_ISODEP,DEACTIVATION, Poll Mode: 71680 fc. Digital 2.3 Reqs 16.2.7.3, 16.2.7.7, Table 116. */
#define NFCS_DIG_ISODEP_FWT_DEACTIVATION_FC 71680U

/** Delta FWT_T4AT, Poll Mode: 49152 fc. Digital 2.3 Reqs 14.8.1.1, 14.8.1.3, Table 114. */
#define NFCS_DIG_ISODEP_DFWT_FC 49152U

/**
 * Delta T_T4AT,POLL, Poll Mode: 16.4 ms = 222384 fc (fc = 13.56 MHz). Digital
 * 2.3 Reqs 14.8.1.1, 14.8.1.3, Table 114.
 */
#define NFCS_DIG_ISODEP_DTPOLL_FC 222384U

/**
 * CHOSEN, not from a document: margin kept inside Delta T_T4AT,POLL, 13560
 * fc (1 ms), for the radio's rounding up to its timer step and its unknown
 * point of counting an answer as started. The value and reason of
 * NFCS_DIG_T2T_NRT_MARGIN_FC. To be checked on the bench.
 */
#define NFCS_DIG_ISODEP_NRT_MARGIN_FC 13560U

/**
 * Wait for the ATS: FWT_T4AT,ACTIVATION + Delta FWT_T4AT + Delta
 * T_T4AT,POLL - margin = 329656 fc. Digital 2.3 Req 14.8.1.1.
 */
#define NFCS_DIG_ISODEP_RATS_WAIT_FC                                                               \
	(NFCS_DIG_ISODEP_FWT_ACTIVATION_FC + NFCS_DIG_ISODEP_DFWT_FC + NFCS_DIG_ISODEP_DTPOLL_FC - \
	 NFCS_DIG_ISODEP_NRT_MARGIN_FC)

/**
 * Wait for a card block after an I-block or R-block (@p fwt = FWT), or after
 * an S(WTX) response (@p fwt = FWT_TEMP): @p fwt + Delta FWT_T4AT + Delta
 * T_T4AT,POLL - margin = @p fwt + 257976 fc. Digital 2.3 Reqs 14.8.1.3,
 * 16.3.2.1.
 */
#define NFCS_DIG_ISODEP_BLOCK_WAIT_FC(fwt)                                                         \
	((uint32_t)(fwt) + NFCS_DIG_ISODEP_DFWT_FC + NFCS_DIG_ISODEP_DTPOLL_FC -                   \
	 NFCS_DIG_ISODEP_NRT_MARGIN_FC)

/**
 * Wait for the S(DESELECT) response: FWT_ISODEP,DEACTIVATION = 71680 fc,
 * derived as the wait for the ATS is. After RATS the reader waits at least
 * FWT_T4AT,ACTIVATION and has a Timeout Error at FWT_T4AT,ACTIVATION + Delta
 * FWT_T4AT + Delta T_T4AT,POLL (Req 14.8.1.1); its wait is that point less
 * the margin. After S(DESELECT) the reader waits at least
 * FWT_ISODEP,DEACTIVATION (Req 16.2.7.3) and has a Timeout Error when no
 * response came within FWT_ISODEP,DEACTIVATION (Req 16.2.7.7): the two
 * points are the same, so no margin fits and the wait is that value. It is
 * a whole number of 64 fc, so a radio whose timer has that step adds no
 * rounding. So the wait equals the document's timeout with no margin of the
 * code's own; the only slack is what the radio adds (it counts the wait
 * from the end of the frame it sent, later than the point the document
 * counts from, and its start-detection delay; the radio provider states
 * them).
 */
#define NFCS_DIG_ISODEP_DESELECT_WAIT_FC NFCS_DIG_ISODEP_FWT_DEACTIVATION_FC

/* --- Blocks ------------------------------------------------------------- */

/**
 * PCB b8 b7, the block type: 00b I, 10b R, 11b S; 01b Not Allowed. Digital
 * 2.3 Tables 74 to 77.
 */
#define NFCS_DIG_ISODEP_PCB_TYPE    GENMASK(7, 6)
#define NFCS_DIG_ISODEP_PCB_TYPE_I  0x00U
#define NFCS_DIG_ISODEP_PCB_TYPE_R  0x80U
#define NFCS_DIG_ISODEP_PCB_TYPE_S  0xC0U
#define NFCS_DIG_ISODEP_PCB_TYPE_NA 0x40U

/** PCB b5 of an I-block: chaining. Of an R-block: NAK. Digital 2.3 Tables 75, 76. */
#define NFCS_DIG_ISODEP_PCB_CHAIN BIT(4)
#define NFCS_DIG_ISODEP_PCB_NAK   BIT(4)

/** PCB b4: DID following. Digital 2.3 Tables 75 to 77. */
#define NFCS_DIG_ISODEP_PCB_DID BIT(3)

/**
 * PCB b3: NAD following in an I-block (Table 75); a Fixed Value 0 in R- and
 * S-blocks (Tables 76, 77). Digital 2.3.
 */
#define NFCS_DIG_ISODEP_PCB_NAD BIT(2)

/**
 * PCB b2: a Fixed Value 1 in all three kinds, sent as given and checked on
 * receipt. Digital 2.3 Tables 75 to 77, Reqs 1.9.3.3 and 1.9.3.4.
 */
#define NFCS_DIG_ISODEP_PCB_B2 BIT(1)

/** PCB b1: block number (I- and R-blocks). Digital 2.3 Tables 75, 76. */
#define NFCS_DIG_ISODEP_PCB_BN BIT(0)

/** I-block PCB b6: a Fixed Value 0. Digital 2.3 Table 75. */
#define NFCS_DIG_ISODEP_PCB_I_B6 BIT(5)

/** R-block PCB b6: a Fixed Value 1. Digital 2.3 Table 76. */
#define NFCS_DIG_ISODEP_PCB_R_B6 BIT(5)

/** S-block PCB b1: a Fixed Value 0. Digital 2.3 Table 77. */
#define NFCS_DIG_ISODEP_PCB_S_B1 BIT(0)

/**
 * S-block PCB b6 b5: 00b DESELECT, 11b WTX; 01b and 10b Not Allowed. Digital
 * 2.3 Table 77.
 */
#define NFCS_DIG_ISODEP_PCB_S_KIND     GENMASK(5, 4)
#define NFCS_DIG_ISODEP_PCB_S_DESELECT 0x00U
#define NFCS_DIG_ISODEP_PCB_S_WTX      0x30U

/**
 * DID field: power level indicator in b8 b7 (ignored by the reader, Req
 * 16.1.2.15), a Fixed Value 00b in b6 b5, DID in b4 to b1. Digital 2.3
 * Table 78.
 */
#define NFCS_DIG_ISODEP_DID_FIXED GENMASK(5, 4)
#define NFCS_DIG_ISODEP_DID_DID   GENMASK(3, 0)

/** S(DESELECT), request and response, no DID: C2h. Digital 2.3 Table 77, Req 16.2.7.1. */
#define NFCS_DIG_ISODEP_DESELECT 0xC2U

/** S(WTX), request and response, no DID: F2h; one INF byte follows. Digital 2.3 Table 77. */
#define NFCS_DIG_ISODEP_WTX     0xF2U
#define NFCS_DIG_ISODEP_WTX_LEN 2U

/**
 * S(WTX) INF: power level indication in b8 b7, WTXM in b6 to b1. The
 * response carries 00b and the request's WTXM. Digital 2.3 Tables 79 and 80,
 * Req 16.2.2.12. NFCS_DIG_ISODEP_WTX_POWER's user is the tests, which pin
 * the document's value; the code keeps only WTXM and sends 00b.
 */
#define NFCS_DIG_ISODEP_WTX_POWER GENMASK(7, 6)
#define NFCS_DIG_ISODEP_WTX_WTXM  GENMASK(5, 0)

/**
 * Valid WTXM: 1 to 59; 0 and 60 to 63 are a Syntax Error, so a Protocol
 * Error. Digital 2.3 Req 16.2.2.8.
 */
#define NFCS_DIG_ISODEP_WTXM_MIN 1U
#define NFCS_DIG_ISODEP_WTXM_MAX 59U

/**
 * NFCS_DIG_ISODEP_N_RETRY_NAK: the R(NAK) blocks after the first, 2, so 3 in
 * all. NFCS_DIG_ISODEP_N_RETRY_ACK: the R(ACK) blocks sent again for one card
 * block after the first one sent again, 2, so 3 in all. nISODEP,RETRY,WTX:
 * 2, the least of Digital 2.3 Table 116. All CHOSEN (Fixed choices, file
 * comment).
 */
#define NFCS_DIG_ISODEP_N_RETRY_NAK 2U
#define NFCS_DIG_ISODEP_N_RETRY_ACK 2U
#define NFCS_DIG_ISODEP_N_RETRY_WTX 2U

/**
 * Sends of one I-block after which a wrong R(ACK) is a Semantic Error, so a
 * Protocol Error: 3. Digital 2.3 Req 16.2.5.4.
 */
#define NFCS_DIG_ISODEP_I_SENDS_MAX 3U

/** INF bytes of one reader I-block for a card's FSC: FSC - PCB - CRC_A. */
#define NFCS_DIG_ISODEP_INF_MAX(fsc) ((size_t)(fsc) - 1U - NFCS_DIG_NFCA_CRC_A_LEN)

/**
 * max_xfer of an ISO-DEP target: 512 bytes. CHOSEN, not from a document.
 * The command is cut into blocks straight from the caller's buffer, so no
 * buffer grows with it; 512 covers the 5 + 255 + 1 bytes of the longest short
 * command APDU a Type 4 tag layer sends, equals NFCS_DIGITAL_MAX_XFER (so
 * caps.max_xfer stays the largest of every protocol) and bounds a command to
 * 41 blocks at the smallest FSC (16, 13 INF bytes each).
 */
#define NFCS_DIG_ISODEP_MAX_XFER 512U

/** Kind of a block received from the card. */
enum nfcs_dig_isodep_kind {
	/** I-block. */
	NFCS_DIG_ISODEP_I,
	/** R(ACK). */
	NFCS_DIG_ISODEP_R_ACK,
	/** R(NAK). */
	NFCS_DIG_ISODEP_R_NAK,
	/** S(DESELECT). */
	NFCS_DIG_ISODEP_S_DESELECT,
	/** S(WTX) request. */
	NFCS_DIG_ISODEP_S_WTX,
};

/** A block received from the card, as nfcs_dig_isodep_block_parse() reads it. */
struct nfcs_dig_isodep_block {
	/** Its kind. */
	enum nfcs_dig_isodep_kind kind;
	/** I-block: chaining bit set. Otherwise false. */
	bool chaining;
	/** I-block and R-block: the block number, 0 or 1. Otherwise 0. */
	uint8_t bn;
	/** S(WTX): WTXM, 1 to 59. Otherwise 0. */
	uint8_t wtxm;
	/** I-block: INF, inside the parsed bytes; NULL when @c inf_len is 0. */
	const uint8_t *inf;
	/** I-block: bytes of INF, 0 or more. Otherwise 0. */
	size_t inf_len;
};

/** What the reader keeps of an ATS. */
struct nfcs_dig_isodep_ats {
	/** FSC in bytes, 16 to 256 (nfcs_dig_isodep_fsc()). */
	uint16_t fsc;
	/** FWI, 0 to 14, after the default and the rule for 15. */
	uint8_t fwi;
	/** SFGI, 0 to 14, after the default and the rule for 15. */
	uint8_t sfgi;
};

/**
 * ISO-DEP state of the active target. Written whole by
 * nfcs_dig_isodep_activate() on success, after its SFGT sleep; read and
 * updated by the exchange; lives in the backend's data.
 */
struct nfcs_dig_isodep {
	/** FWT in fc, nfcs_dig_isodep_fwt_fc() of the ATS's FWI. */
	uint32_t fwt_fc;
	/** FSC in bytes, from the ATS. */
	uint16_t fsc;
	/** The reader's current block number, 0 or 1 (Digital 2.3 Req 16.2.4.1). */
	uint8_t bn;
	/**
	 * The ATS from T0 on, TL left out (Digital 2.3 Table 58), at most its
	 * first NFCS_ISO_DEP_ATS_MAX bytes (stack.h).
	 */
	uint8_t ats[NFCS_ISO_DEP_ATS_MAX];
	/** Bytes at @c ats. */
	uint8_t ats_len;
	/**
	 * The session is dead: an exchange failed after a frame of it went out
	 * (nfcs_dig_isodep_exchange(), Session). Set by the exchange, cleared
	 * only by the next activation.
	 */
	bool dead;
};

/*
 * --- Pure helpers: do not block, touch no radio --------------------------
 *
 * Those that log (nfcs_dig_isodep_ats_parse(), nfcs_dig_isodep_block_parse())
 * are thread only; the others may run in any context.
 */

/**
 * SEL_RES b6, valid when b3 is 0: set for b7 b6 = 01b (Type 4A) and 11b
 * (NFC-DEP and Type 4A). Digital 2.3 Table 20.
 */
#define NFCS_DIG_ISODEP_SEL_RES_ISODEP BIT(5)

/**
 * @brief Whether a SEL_RES names an ISO-DEP device: NFCID1 complete (b3 = 0)
 *        and b6 = 1, so b7 b6 = 01b (Type 4A) or 11b (NFC-DEP and Type 4A).
 *        Digital 2.3 Table 20, Reqs 6.8.2.4 and 6.8.2.8.
 *
 * Pure function: any context, does not block.
 *
 * @param sel_res The SEL_RES of the last cascade level.
 *
 * @return true for an ISO-DEP device, false otherwise.
 */
static inline bool nfcs_dig_isodep_sel_res(uint8_t sel_res)
{
	return nfcs_dig_nfca_sel_res_complete(sel_res) &&
	       ((sel_res & NFCS_DIG_ISODEP_SEL_RES_ISODEP) != 0U);
}

/**
 * @brief FSC in bytes for an FSCI. Digital 2.3 Table 60: 16, 24, 32, 40, 48,
 *        64, 96, 128, 256 for 0h to 8h; every FSCI above 8h is read as 8h
 *        (CHOSEN, NFCS_DIG_ISODEP_FSCI_MAX).
 *
 * Pure function: any context, does not block.
 *
 * @param fsci FSCI; only b4 to b1 are used.
 *
 * @return FSC, 16 to 256.
 */
uint16_t nfcs_dig_isodep_fsc(uint8_t fsci);

/**
 * @brief FWT in fc for an FWI: 4096 x 2^FWI (Digital 2.3 section 14.8.1).
 *
 * FWI 15 is read as 4 (Req 14.6.2.25). FWI 0 gives 4096 fc: FWI ranges from
 * 0 to 14 in the formula of section 14.8.1 and in the TB(1) text of section
 * 14.6.2. Values above 15 cannot come from 4 bits and are read as 15.
 *
 * Pure function: any context, does not block.
 *
 * @param fwi FWI.
 *
 * @return FWT, 4096 to NFCS_DIG_ISODEP_FWT_MAX_FC.
 */
uint32_t nfcs_dig_isodep_fwt_fc(uint8_t fwi);

/**
 * @brief The reader's wait after the ATS before its next frame: SFGT + Delta
 *        SFGT = (4096 + 384) x 2^SFGI fc (Digital 2.3 section 14.8.2, Req
 *        14.8.2.1).
 *
 * SFGI 0 gives 0: no SFGT, FDT_A,POLL,MIN applies (Req 14.8.2.3), which
 * nfcs_dig_nfca_frame() keeps. SFGI 15 is read as 0 (Req 14.6.2.28); values
 * above 15 as 15. SFGI 14 gives 73400320 fc (5.41 s).
 *
 * Pure function: any context, does not block.
 *
 * @param sfgi SFGI.
 *
 * @return The wait in fc, 0 or 8960 to 73400320.
 */
uint32_t nfcs_dig_isodep_sfgt_fc(uint8_t sfgi);

/**
 * @brief FWT_TEMP for a WTXM: FWT x WTXM (Digital 2.3 section 16.2.2), cut
 *        to NFCS_DIG_ISODEP_FWT_MAX_FC.
 *
 * The cut is CHOSEN: Req 16.2.2.10 asks the reader to support up to that
 * bound and says nothing above it; a longer request gets the bound. The
 * product cannot overflow: FWT <= 2^26 and WTXM < 64.
 *
 * Pure function: any context, does not block.
 *
 * @param fwt_fc FWT in fc, as nfcs_dig_isodep_fwt_fc() returns.
 * @param wtxm   WTXM, 1 to 59.
 *
 * @return FWT_TEMP in fc, at most NFCS_DIG_ISODEP_FWT_MAX_FC.
 */
uint32_t nfcs_dig_isodep_fwt_temp_fc(uint32_t fwt_fc, uint8_t wtxm);

/**
 * @brief Read an ATS (RATS Response) without its CRC_A.
 *
 * In order:
 * 1. @p len is 0, or TL (@p ats[0]) differs from @p len: -EPROTO. TL counts
 *    itself (Digital 2.3 Req 14.6.2.4); a TL that disagrees with the bytes
 *    received is a Syntax Error (Req 14.6.2.3), so a Protocol Error (section
 *    1.11). TL above 20 is accepted (Req 14.6.2.5 allows it) up to
 *    NFCS_DIG_ISODEP_BLOCK_MAX, the longest frame the radio is let return.
 * 2. TL = 1 (no T0): every field takes its default (Req 14.6.2.15): FSCI
 *    NFCS_DIG_ISODEP_FSCI_DEFAULT, FWI NFCS_DIG_ISODEP_FWI_DEFAULT, SFGI
 *    NFCS_DIG_ISODEP_SFGI_DEFAULT. Req 14.6.2.15 prescribes the defaults for
 *    every missing field, T0 included, so such an ATS is accepted (Activity
 *    2.3 Tables 20 and 22 describe GRE_RATS as at least 2 bytes, but its
 *    content has no reader here).
 * 3. TL >= 2: T0 = @p ats[1]. Its b8 is RFU and ignored (Req 1.9.3.2, Table
 *    59). The interface bytes it flags follow in the order TA(1), TB(1),
 *    TC(1) (Table 58); TL < 2 + their number is -EPROTO. FSCI from T0.
 * 4. TA(1), if present, is read and its value not used: the reader is ready
 *    for any TA(1) (Req 14.6.2.17) and supports 106 kbit/s (Req 14.6.2.18),
 *    and Digital 2.3 defines no higher bit rate for NFC-A (NOTE after Req
 *    14.6.2.18), so the reader stays at 106 kbit/s whatever the card
 *    announces. b4 set is read as 106 kbit/s only (Req 14.6.2.20), which
 *    comes to the same.
 * 5. TB(1), if present: FWI and SFGI; 15 is read as 4 and 0 respectively
 *    (Reqs 14.6.2.25, 14.6.2.28). Absent: the defaults.
 * 6. TC(1), if present, is not used, and its defaults when it is absent
 *    (Digital 2.3 section 14.6.2, text after Table 63) change nothing: the
 *    reader sends no NAD whatever TC(1) says (Req 16.1.2.17), and with DID 0
 *    negotiated it omits the DID (Req 16.1.2.11).
 * 7. The bytes after the interface bytes (historical bytes, any number) are
 *    not read.
 * 8. fsc = nfcs_dig_isodep_fsc(FSCI).
 *
 * Pure function, but it logs at debug level: thread only, does not
 * block.
 *
 * @param ats The ATS, TL first, CRC_A removed.
 * @param len Bytes at @p ats.
 * @param out Out: written only on 0.
 *
 * @retval 0       @p out is set.
 * @retval -EPROTO TL is 0, disagrees with @p len, or is too short for the
 *                 interface bytes T0 announces.
 */
int nfcs_dig_isodep_ats_parse(const uint8_t *ats, size_t len, struct nfcs_dig_isodep_ats *out);

/**
 * @brief PCB of a reader I-block: 02h, b5 = @p chaining, b1 = @p bn, no DID,
 *        no NAD: 02h, 03h, 12h or 13h. Digital 2.3 Table 75.
 *
 * Pure function: any context, does not block.
 *
 * @param chaining More blocks of the command follow.
 * @param bn       Block number; only bit 0 is used.
 *
 * @return The PCB.
 */
uint8_t nfcs_dig_isodep_pcb_i(bool chaining, uint8_t bn);

/**
 * @brief PCB of a reader R-block: A2h, b5 = @p nak, b1 = @p bn, no DID:
 *        A2h, A3h (ACK), B2h, B3h (NAK). Digital 2.3 Table 76.
 *
 * Pure function: any context, does not block.
 *
 * @param nak true for R(NAK), false for R(ACK).
 * @param bn  Block number; only bit 0 is used.
 *
 * @return The PCB.
 */
uint8_t nfcs_dig_isodep_pcb_r(bool nak, uint8_t bn);

/**
 * @brief Read a block received from the card, CRC_A removed.
 *
 * By PCB b8 b7 (Digital 2.3 Tables 74 to 77), in this order; every coding
 * error is a Syntax Error, so a Protocol Error (section 1.11), -EPROTO:
 * 1. Kind: 00b I-block, 10b R-block, 11b S-block; 01b is Not Allowed (Table
 *    74, Req 1.9.3.6).
 * 2. Fixed Values, checked as Req 1.9.3.4 asks: I-block b6 = 0 and b2 = 1
 *    (Table 75); R-block b6 = 1, b3 = 0 and b2 = 1 (Table 76); S-block
 *    b3 = 0, b2 = 1 and b1 = 0 (Table 77).
 * 3. The optional fields after the PCB, in the order of Figure 38. b4 set
 *    (any kind): a DID byte follows (Req 16.1.2.5); it is taken off, its
 *    b6 b5 must be 00b (Table 78, Req 16.1.2.8) and its DID 0, the DID this
 *    reader negotiated (CHOSEN, Fixed choices in the file comment), and its
 *    power level indicator, b8 b7, is ignored (Req 16.1.2.15). b3 set in an I-block: a NAD byte
 * follows (Req 16.1.2.7); it is taken off and not read. A block that ends before a byte its PCB
 * announces is -EPROTO.
 * 4. The payload, the bytes after those fields:
 *    - I-block: chaining = b5, bn = b1, INF = the payload (may be none).
 *    - R-block: no payload (section 16.1.3), else -EPROTO. ACK when b5 = 0,
 *      NAK when 1; bn = b1.
 *    - S-block: b6 b5 = 00b DESELECT with no payload, 11b WTX with one INF
 *      byte, else -EPROTO (01b and 10b are Not Allowed, Table 77). For WTX,
 *      WTXM = INF b6 to b1, which must be 1 to 59, else -EPROTO (Req
 *      16.2.2.8); INF b8 b7, the power level indication, are ignored, as the
 *      reader accepts any value (Req 16.2.2.3).
 *
 * Pure function, but it logs at debug level: thread only, does not
 * block.
 *
 * @param blk The block, PCB first.
 * @param len Bytes at @p blk.
 * @param out Out: written only on 0; @c inf points into @p blk.
 *
 * @retval 0       @p out is set.
 * @retval -EPROTO @p len is 0, or a coding error listed above.
 */
int nfcs_dig_isodep_block_parse(const uint8_t *blk, size_t len, struct nfcs_dig_isodep_block *out);

/* --- Calls that reach the radio ----------------------------------------- */

/**
 * @brief Type 4A activation of a selected ISO-DEP device: RATS, ATS, SFGT.
 *
 * Activity 2.3 Req 9.4.4.13 (Symbol 12). The device is in ACTIVE_A or
 * ACTIVE_A*: nfcs_act_nfca_activate() has run for it. In order:
 * 1. One frame: NFCS_DIG_ISODEP_RATS_CMD, NFCS_DIG_ISODEP_RATS_PARAM (Frames
 *    in the file comment), no_response_fc NFCS_DIG_ISODEP_RATS_WAIT_FC.
 * 2. The radio's -ETIMEDOUT, -EBADMSG, -EIO, -ECANCELED are returned; its
 *    -EMSGSIZE is -EPROTO (Digital 2.3 Req 14.6.1.4). RATS is not sent
 *    again: nT4AT,RETRY,RATS = 0, CHOSEN within the 0 to 1 of Table 114
 *    (Req 14.7.1.1). So a Timeout Error raises the Unrecoverable Timeout
 *    Exception at once (Req 14.7.1.1), and a Transmission Error the
 *    Unrecoverable Transmission Exception (Req 14.7.1.3; a short damaged ATS
 *    too, EMD in the file comment).
 * 3. nfcs_dig_isodep_ats_parse() of the answer; -EPROTO is returned.
 * 4. If nfcs_dig_isodep_sfgt_fc(sfgi) is not 0, it is slept (Sleeps, file
 *    comment), starting when the frame call returned, which is after the end
 *    of the ATS (Req 14.8.2.1). So the first block can follow at once.
 * 5. Only then, so that an error or a cancel during the sleep leaves it
 *    untouched, @p s is written whole: fwt_fc = nfcs_dig_isodep_fwt_fc(fwi),
 *    fsc, bn = 0 (Req 16.2.4.1), dead = false. Nothing else of the ATS is
 *    kept: GRE_RATS (Activity 2.3 Req 9.4.4.13) has no reader in this stack.
 *    The device's INT_NFCIDX_SLEEP, which that Req clears, is cleared by
 *    nfcs_act_nfca_activate() before.
 *
 * An error leaves the device not activated; the caller treats it as an air
 * error in the activation (the poll found nothing), the radio's -EIO and a
 * cancel as such.
 *
 * Blocks for at most 500 us + B(2, NFCS_DIG_ISODEP_RATS_WAIT_FC) (B() as in
 * nfcs_dig_nfca_frame()), then the SFGT sleep: SFGT + Delta SFGT rounded up
 * to whole ticks plus two ticks, at most 73400320 fc (5.41 s) for SFGI 14 and
 * 1146880 fc (84.6 ms) for a card that keeps SFGI <= 8 (Req 14.6.2.27).
 *
 * @param rf       The radio: owned, poll NFC-A, field on.
 * @param cancel   The backend's cancel flag; read only.
 * @param wake     The backend's wake semaphore, taken by the SFGT sleep.
 * @param s        Out: the session; written only on 0.
 * @param buf      Borrowed: NFCS_DIG_ISODEP_BUF_SIZE bytes or more.
 * @param buf_size Bytes at @p buf.
 *
 * @retval 0          Activated; @p s is set.
 * @retval -ETIMEDOUT No ATS (Timeout Error, Reqs 14.8.1.1 and 14.7.1.1).
 * @retval -EBADMSG   The ATS was damaged (Transmission Error, Req 14.7.1.3).
 * @retval -EPROTO    The ATS breaks its coding (nfcs_dig_isodep_ats_parse())
 *                    or is longer than FSD.
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set, before the frame (nothing sent) or
 *                    during the SFGT sleep.
 * @retval -EINVAL    @p buf_size is below NFCS_DIG_ISODEP_BUF_SIZE; nothing
 *                    was sent.
 */
int nfcs_dig_isodep_activate(const struct nfcs_rf *rf, const atomic_t *cancel, struct k_sem *wake,
			     struct nfcs_dig_isodep *s, uint8_t *buf, size_t buf_size);

/**
 * @brief One command message to the active ISO-DEP device and its whole answer.
 *
 * Checks first, in this order, nothing sent on failure: NFCS_XFER_NO_RX is
 * -EINVAL (an I-block without chaining is always answered, Req 16.2.5.8;
 * CHOSEN); @c xfer->timeout of K_FOREVER or K_NO_WAIT is -EINVAL (every
 * exchange has a finite budget, ARCHITECTURE-target section 5, Timing; xfer.h);
 * @c xfer->tx_len above NFCS_DIG_ISODEP_MAX_XFER is -EMSGSIZE;
 * @p buf_size below NFCS_DIG_ISODEP_BUF_SIZE is -EINVAL; @p cancel set is
 * -ECANCELED; a dead session (@c s->dead, Session below) is -EPROTO.
 *
 * Budget. The deadline D = now + @c xfer->timeout is taken at the start of
 * the call. Every wait for a card block is the protocol's whole wait (file
 * comment): FWT + Delta FWT + Delta T_POLL - margin, or the same with
 * FWT_TEMP after an S(WTX) response, as Digital 2.3 Reqs 14.8.1.3 and
 * 16.3.2.1 ask; @c xfer->timeout never shortens it. The budget is checked
 * between blocks instead: the first I-block is always sent, and before every
 * later frame, each of which starts another wait, the call returns
 * -ETIMEDOUT and sends nothing more if D has passed, with one exception. The
 * S(WTX) response to the first S(WTX) request that follows an I-block or
 * R-block of the reader is sent whatever D says, as Digital 2.3 Req 16.2.5.2
 * has the reader answer that request; D applies to a request that follows
 * the reader's own S(WTX) response, and to every other frame. A wait already
 * begun runs to its end, so a card that answers within it is taken whatever
 * is left of the budget. A call can so overrun @c xfer->timeout by the wait
 * of the block it sent before D passed, one extended wait after it, and the
 * frame times (Bound below). D bounds the time of a card that answers
 * without end; the cap on the blocks of an answer (The answer) bounds their
 * number, whatever the time each takes, so a card that answers at once to
 * every R(ACK) is ended by whichever comes first.
 *
 * The command. It is cut into I-blocks taken from @c xfer->tx: each of
 * NFCS_DIG_ISODEP_INF_MAX(fsc) INF bytes with chaining set, so of length FSC
 * (Req 16.2.3.2), and a last one of 1 to NFCS_DIG_ISODEP_INF_MAX(fsc) bytes
 * without chaining, never empty (Req 16.2.3.4). Each is built at @p buf: PCB
 * (nfcs_dig_isodep_pcb_i()) then INF.
 *
 * The answer. INF of every card I-block is copied to @c xfer->rx in order,
 * straight from the received block; nothing else holds it. If it would pass
 * @c xfer->rx_cap, nothing more is copied, the chain is still followed to
 * its end with R(ACK)s so that the block numbers stay in step, and then the
 * call returns -EMSGSIZE. On 0, @c rx_len is the bytes copied (0 for an empty
 * I-block, Req 16.2.5.8) and @c rx_last_bits is 0.
 *
 * The cap on a chain. The card I-blocks of one answer are at most @c
 * xfer->rx_cap + 1. Every chaining block of a Listener carries INF (Digital
 * 2.3 Req 16.2.3.3), so an answer that fits @c rx_cap is at most @c rx_cap
 * chaining blocks and a last one, which may be empty (Req 16.2.5.8). A chaining
 * block that is the (rx_cap + 1)th card block of the answer, or a later one,
 * announces at least rx_cap + 2 blocks: the card's answer does not fit, or the
 * card does not keep Req 16.2.3.3. It is not acknowledged: the call ends with -EMSGSIZE and the
 * session is dead (Session), after the R(ACK)s of the blocks before it. This
 * is a KNOWN DEPARTURE from Req 16.2.3.1, which has every chaining block
 * acknowledged, for that one block; CHOSEN, so that a card that chains
 * without end holds the reader for a bounded number of blocks, and by the
 * budget (Budget) in time. The card is left inside its chain; the way back is
 * the release, whose S(DESELECT) the card accepts at any time (ISO/IEC
 * 14443-4:2018 7.6.7.2; 7.6.7.1 b) has the PCD recover from a protocol error
 * by S(DESELECT)).
 *
 * Decision table. Variables kept for the call: phase SEND (from the first
 * I-block until the first I-block of the answer) or RECV (after a card I-block
 * with chaining); LAST, the kind of block the reader sent last (I, NAK, ACK
 * or WTX, the S(WTX) response); cur, the I-block in flight, with its chaining
 * bit cur.ch; counters kI (sends of cur), kNAK (consecutive R(NAK) sent), kACK
 * (R(ACK) sent again in a row for the same card block; the R(ACK) that
 * acknowledged the block is not counted) and kWTX (Timeout Errors that followed an S(WTX)
 * response). At the start: SEND, cur = the first I-block with @c bn, sent, LAST = I, kI = 1, kNAK =
 * 0, kWTX = 0. After every frame the reader sends, the next wait is FWT, or FWT_TEMP of the request
 * when that frame was an S(WTX) response. "Toggle" is bn ^= 1 (Req 16.2.4.3).
 *
 * Events, from the radio's result for the frame sent and
 * nfcs_dig_isodep_block_parse() of the answer:
 *   IV0  Valid I-block, no chaining, number = bn
 *   IV1  Valid I-block, chaining, number = bn
 *   IVX  Valid I-block, number != bn
 *   AK=  R(ACK), number = bn          AKX  R(ACK), number != bn
 *   NAK  R(NAK)                       WTX  S(WTX) request, WTXM 1 to 59
 *   DSL  S(DESELECT)
 *   PE   parse -EPROTO, or the radio's -EMSGSIZE
 *   TE   the radio's -EBADMSG
 *   TO   the radio's -ETIMEDOUT, after the protocol's whole wait
 * The radio's -EIO and a cancel end the call with their code in every state,
 * and so does D passed before a frame after the first (Budget), with
 * -ETIMEDOUT, unless that frame is the S(WTX) response owed to the first
 * request after an I-block or R-block.
 *
 * Phase SEND (LAST is I, NAK or WTX):
 * | Event | Condition   | Action                                   | Counters        |
 * |-------|-------------|------------------------------------------|-----------------|
 * | IV0   | cur.ch = 0  | copy INF; toggle; return 0 (or -EMSGSIZE)| -               |
 * | IV1   | cur.ch = 0  | copy INF; toggle; send R(ACK)(bn);       | kACK = 0, kNAK  |
 * |       |             | phase RECV, LAST = ACK                   | = 0, kWTX = 0   |
 * | IV0/1 | cur.ch = 1  | return -EPROTO (S; Req 16.2.6.4)         |                 |
 * | IVX   |             | return -EPROTO (S; Req 16.2.6.4)         |                 |
 * | AK=   | cur.ch = 1  | toggle; cur = next I-block with bn; send;| kI = 1, kNAK =  |
 * |       |             | LAST = I (Req 16.2.5.5)                  | 0, kWTX = 0     |
 * | AK=   | cur.ch = 0  | return -EPROTO (Req 16.2.5.5)            |                 |
 * | AKX   | kI < 3      | send cur again, same bn; LAST = I (Req   | kI += 1, kNAK = |
 * |       |             | 16.2.5.3: SHALL after a timeout R(NAK),  | 0, kWTX = 0     |
 * |       |             | MAY otherwise)                           |                 |
 * | AKX   | kI = 3      | return -EPROTO (Req 16.2.5.4)            |                 |
 * | NAK   |             | return -EPROTO (Req 16.2.5.6)            |                 |
 * | WTX   |             | send S(WTX) response, same WTXM;         | kNAK = 0 (C)    |
 * |       |             | LAST = WTX (Reqs 16.2.5.2, 16.2.2.12)    |                 |
 * | DSL   |             | return -EPROTO (S; Req 16.2.6.4)         |                 |
 * | PE    |             | return -EPROTO (Req 16.2.6.4)            |                 |
 * | TE    | kNAK < 3    | send R(NAK)(bn); LAST = NAK (Req 16.2.6.3)| kNAK += 1      |
 * | TE    | kNAK = 3    | return -EBADMSG (Req 16.2.6.3)           |                 |
 * | TO    | LAST = WTX  | kWTX += 1; at 3 return -ETIMEDOUT, else  | see the rows    |
 * |       |             | go on as the two rows below (16.2.6.5)   | below           |
 * | TO    | kNAK < 3    | send R(NAK)(bn); LAST = NAK (Req 16.2.6.5)| kNAK += 1      |
 * | TO    | kNAK = 3    | return -ETIMEDOUT (Req 16.2.6.5)         |                 |
 *
 * Phase RECV (LAST is ACK, WTX or NAK):
 * | Event | Condition   | Action                                   | Counters        |
 * |-------|-------------|------------------------------------------|-----------------|
 * | IV0   |             | copy INF; toggle; return 0 (or -EMSGSIZE)| -               |
 * | IV1   |             | copy INF; toggle; send R(ACK)(bn);       | kACK = 0, kNAK  |
 * |       |             | LAST = ACK (Req 16.2.3.1)                | = 0, kWTX = 0   |
 * | IVX   |             | return -EPROTO (S; Req 16.2.6.7)         |                 |
 * | AK=   | also AKX,   | return -EPROTO (S, Req 16.2.6.7; for NAK |                 |
 * |       | NAK and DSL | also Req 16.2.5.6)                       |                 |
 * | WTX   |             | send S(WTX) response; LAST = WTX         | kNAK = 0 (C)    |
 * | PE    |             | return -EPROTO (Reqs 16.2.6.4, 16.2.6.7) |                 |
 * | TO    | LAST = WTX  | kWTX += 1; at 3 return -ETIMEDOUT, else  | see the rows    |
 * |       |             | go on as the two NAK rows (16.2.6.5)     | below           |
 * | TE    | LAST = NAK  | send R(NAK)(bn); LAST = NAK (Reqs        | kNAK += 1       |
 * | or TO | or WTX;     | 16.2.6.3, 16.2.6.5: the last block       |                 |
 * |       | kNAK < 3    | received, the S(WTX) request, does not   |                 |
 * |       |             | indicate chaining)                       |                 |
 * | TE    | as above,   | return -EBADMSG for TE, -ETIMEDOUT for TO|                 |
 * | or TO | kNAK = 3    | (Reqs 16.2.6.3, 16.2.6.5)                |                 |
 * | TE    | LAST = ACK, | send R(ACK)(bn) again; LAST = ACK        | kACK += 1       |
 * |       | kACK < 3    | (Req 16.2.6.6)                           |                 |
 * | TE    | LAST = ACK, | return -EBADMSG (Req 16.2.6.6)           |                 |
 * |       | kACK = 3    |                                          |                 |
 * | TO    | LAST = ACK, | send R(ACK)(bn) again; LAST = ACK        | kACK += 1       |
 * |       | kACK < 3    | (Req 16.2.6.8)                           |                 |
 * | TO    | LAST = ACK, | return -ETIMEDOUT (Req 16.2.6.8)         |                 |
 * |       | kACK = 3    |                                          |                 |
 *
 * (C) marks a rule the documents do not give: CHOSEN. (S) marks a block that
 * comes when it cannot be expected: a Semantic Error, so a Protocol Error
 * (Semantic Errors, file comment). The numbers in the table are the
 * constants: 3 for kNAK = NFCS_DIG_ISODEP_N_RETRY_NAK + 1 (the first R(NAK)
 * and two more, Fixed choices in the file comment), 3 for kACK =
 * NFCS_DIG_ISODEP_N_RETRY_ACK + 1 (the first R(ACK) sent again and two
 * more; the one that acknowledged the card's block comes before them, so an
 * error after it is answered three times in all, the fourth error ends the
 * call), 3 for kWTX =
 * NFCS_DIG_ISODEP_N_RETRY_WTX + 1 (Req 16.2.6.5: the S(WTX) response is
 * resent at most nISODEP,RETRY,WTX times, and a Timeout Error after the last
 * one raises the Unrecoverable Timeout Exception), 3 for kI =
 * NFCS_DIG_ISODEP_I_SENDS_MAX. More rules:
 * - The first S(WTX) request after each I-block or R-block the reader sends
 *   is always answered, D passed or not (Req 16.2.5.2). A request that
 *   follows the reader's own S(WTX) response is answered while the budget
 *   lasts; once D has passed the reader stops accepting such requests, which
 *   Req 16.2.5.2 lets it do, and the call returns -ETIMEDOUT with nothing
 *   sent.
 * - A Valid S(WTX) request counts as a Valid answer to the R-block before it:
 *   kNAK = 0 (C). kWTX is cleared only by a Valid I-block or R(ACK) (C), so
 *   three Timeout Errors after S(WTX) responses end the call whatever else
 *   came between them, unless a Valid I-block or R(ACK) did. KNOWN DEPARTURE from Req 16.2.6.5,
 * which counts the S(WTX) responses resent to the same S(WTX) request: kWTX also joins Timeout
 *   Errors after responses to different requests. The two can be told
 *   apart: a request that follows the reader's R(NAK) is the card's last
 *   block sent again (Req 16.2.5.9), the same request; one that follows the
 *   reader's S(WTX) response, I-block or R(ACK) is a new one. So in a run of
 *   lost responses spread over two or three requests the reader raises the
 *   Unrecoverable Timeout Exception at the third Timeout Error, where Req
 *   16.2.6.5 would still send R(NAK) and recover.
 * - So a card that sends S(WTX) requests and damaged blocks in turn keeps an
 *   exchange going until the budget stops it: each request restarts kNAK,
 *   and a damaged block is no Timeout Error, so kWTX does not grow.
 * - Transmission and Timeout Errors share kNAK (or kACK); the code returned
 *   is that of the last error (C: section 16.2.6 does not say which).
 * - A damaged frame of any length is a TE here (EMD in the file comment, a
 *   KNOWN DEPARTURE from Req 4.1.1.1).
 * - tISODEP,RETRANSMISSION and the window after FWT + Delta FWT_T4AT (Reqs
 *   16.2.6.3, 16.2.6.5, 16.2.6.6, 16.2.6.8): an R-block goes out
 *   FDT_A,POLL,MIN after the radio reported the error, which is after the end
 *   of the damaged frame or after the full wait for a timeout, and long
 *   before the largest tISODEP,RETRANSMISSION (16777216 fc, Table 116).
 *
 * Session. A frame "goes out" once nfcs_dig_nfca_frame() has passed it to
 * the radio, that is, unless that call returned -ECANCELED. The line is that
 * call: everything before the first one (the checks above, a cancel found
 * before the first frame) leaves the session as it was. Once a frame of the
 * call has gone out, every code but 0 and -EMSGSIZE makes the session dead
 * (@c s->dead set): every later call returns -EPROTO at once and sends
 * nothing, until the target is released (nfcs_dig_isodep_deselect(), or a
 * drop) and activated again by nfcs_dig_isodep_activate(). Why, by code; bn
 * stays as the last toggle left it:
 * - 0, and -EMSGSIZE for an answer over @c rx_cap that ended within the cap
 *   on its blocks (The answer): the whole answer was followed to its last
 *   block, so the card is in step; the session stays.
 * - -EMSGSIZE for a chain that reached the cap on its blocks (The answer): a
 *   chaining block was left unacknowledged, so the card is inside its chain.
 *   Dead.
 * - -EMSGSIZE for @c tx_len, -EINVAL, and -ECANCELED or -EPROTO from the
 *   checks: nothing was sent; the session is as it was.
 * - -ETIMEDOUT, -EBADMSG, -EPROTO: the card may hold a block the reader
 *   never acknowledged, be inside a chain, or be one block number ahead. A
 *   card that keeps the documents may then answer the first block of the
 *   next command with its old, pending block (Digital 2.3 Req 16.2.5.9),
 *   which the reader cannot tell from a fresh answer. Digital 2.3 leaves the
 *   recovery after an Unrecoverable Exception undefined (Reqs 5.1.1.1 to
 *   5.1.1.3), and section 16 brings the block numbers back in step only by
 *   deactivation and a new activation (Reqs 16.2.4.1, 16.2.4.2). Dead:
 *   CHOSEN.
 * - -ECANCELED after a frame went out: the cancel stops the call before its
 *   next frame, so the card is left in the same states as above. Dead.
 * - -EIO after a frame went out: rf.h does not say whether the frame reached
 *   the air or what came back. Dead. (The radio's refusal of a malformed
 *   frame, which comes before transmission, cannot happen for the frames
 *   this layer builds, and nfcs_dig_nfca_frame() reports it as -EIO like
 *   any other.)
 * Nothing is sent on the application's behalf: release is the way back, as
 * S(DESELECT) carries no block number. After -EIO and -ECANCELED only stop()
 * follows in the backend (digital_backend.h).
 *
 * Bound. With n the bytes of the longest block sent (at most
 * NFCS_DIG_ISODEP_BLOCK_MAX), W the protocol wait of the last frame started
 * no later than D (NFCS_DIG_ISODEP_BLOCK_WAIT_FC() of FWT, or of FWT_TEMP
 * after an S(WTX) response) and W' that of the S(WTX) response owed after it
 * (Budget), each at most NFCS_DIG_ISODEP_BLOCK_WAIT_FC(
 * NFCS_DIG_ISODEP_FWT_MAX_FC) = 67366840 fc, 4.97 s, the call returns within
 *   @c xfer->timeout + 1 system tick
 *   + 500 us + B(n, W) + 500 us + B(2, W')
 * with B() the bound of nfcs_rf_transceive() (digital_nfca.h: the wait, what
 * the radio adds to it, the air time of the frame and its answer and
 * NFCS_RF_LIMIT_TRANSPORT_MS), plus the processing between frames. D is at most @c xfer->timeout
 * and one tick after the call began. A frame started no later than D is followed by at most one
 * frame more: the S(WTX) response owed to the first request after it, when that frame was an
 * I-block or R-block; every frame after that one meets D passed. Each of the two takes
 * nfcs_dig_nfca_frame()'s bound; the S(WTX) response is 2 bytes. So the overrun past @c
 * xfer->timeout is at most one protocol wait, one extended wait and the times of two frames.
 * Without an S(WTX) request after D the second frame does not happen and the bound is that of the
 * first.
 *
 * Thread only, never from an interrupt. Blocks as stated above.
 *
 * @param rf       The radio: owned, poll NFC-A, field on, device activated.
 * @param cancel   The backend's cancel flag; read only.
 * @param s        The session from nfcs_dig_isodep_activate(); @c bn and
 *                 @c dead are updated.
 * @param xfer     The exchange, already checked by nfcs_xfer_check(). Its
 *                 buffers are the caller's, borrowed for the call; the out
 *                 fields are written only on 0, @c rx bytes also on
 *                 -EMSGSIZE and on errors after a first copy. No byte of a
 *                 block whose INF would pass @c rx_cap is copied.
 * @param buf      Borrowed: NFCS_DIG_ISODEP_BUF_SIZE bytes or more.
 * @param buf_size Bytes at @p buf.
 *
 * @retval 0          The whole answer is in @p xfer.
 * @retval -ETIMEDOUT Timeout Error after the retries, three Timeout Errors
 *                    after S(WTX) responses, or @c xfer->timeout used up
 *                    before a frame after the first that is not an owed
 *                    S(WTX) response (Budget). The session is dead.
 * @retval -EBADMSG   Transmission Error after the retries. The session is
 *                    dead.
 * @retval -EPROTO    A Protocol Error, or a block the table above refuses:
 *                    the session is dead. Or the session was dead already:
 *                    nothing was sent.
 * @retval -EMSGSIZE  The answer does not fit @c xfer->rx_cap and its chain
 *                    ended within the cap on its blocks (it was followed to
 *                    its end; the session stays); or the chain reached that
 *                    cap (The answer) and was not followed to its end: the
 *                    session is dead; or @c xfer->tx_len is above
 *                    NFCS_DIG_ISODEP_MAX_XFER (nothing sent).
 * @retval -EIO       The radio misbehaved. The session is dead.
 * @retval -ECANCELED @p cancel was set; a frame already handed to the radio
 *                    ran to its end. The session is dead if a frame had gone
 *                    out, else as it was.
 * @retval -EINVAL    NFCS_XFER_NO_RX, a timeout of K_FOREVER or K_NO_WAIT, or
 *                    @p buf_size too small; nothing sent.
 */
int nfcs_dig_isodep_exchange(const struct nfcs_rf *rf, const atomic_t *cancel,
			     struct nfcs_dig_isodep *s, struct nfcs_xfer *xfer, uint8_t *buf,
			     size_t buf_size);

/**
 * @brief Deactivate the active ISO-DEP device with S(DESELECT).
 *
 * Activity 2.3 Req 9.6.5.1, Digital 2.3 Req 16.2.7.1. One frame:
 * NFCS_DIG_ISODEP_DESELECT, no_response_fc NFCS_DIG_ISODEP_DESELECT_WAIT_FC
 * (Frames in the file comment). It is not sent again whatever comes back
 * (nISODEP,RETRY,DESELECT = 0, CHOSEN within the 0 to 5 of Table 116). The
 * answer must be an S(DESELECT) by nfcs_dig_isodep_block_parse() (Req
 * 16.2.7.2); any other Valid block comes when it cannot be expected, a
 * Semantic Error and so a Protocol Error (Semantic Errors, file comment;
 * Req 16.2.7.5). It is sent the same way on a dead session
 * (nfcs_dig_isodep_exchange(), Session): S(DESELECT) carries no block
 * number.
 *
 * With no resend, each failure is the exception Digital 2.3 raises for it:
 * -EPROTO the Unrecoverable Protocol Exception (Req 16.2.7.5), -EBADMSG the
 * Unrecoverable Transmission Exception (Req 16.2.7.6; a short damaged
 * response too, EMD in the file comment), -ETIMEDOUT the Unrecoverable
 * Timeout Exception (Req 16.2.7.7). The caller counts all three as released
 * (digital_backend.h).
 *
 * The caller switches the field off next, so FDT_A,REACTIVATION (5.1 ms,
 * Digital 2.3 Req 6.10.3.3, Table 109) is kept by tFIELD_OFF, which is as
 * long, and the card's session ends whatever it answered.
 *
 * Thread only, never from an interrupt. Blocks for at most 500 us +
 * B(1, NFCS_DIG_ISODEP_DESELECT_WAIT_FC).
 *
 * @param rf       The radio: owned, poll NFC-A, field on, device activated.
 * @param cancel   The backend's cancel flag; read only.
 * @param buf      Borrowed: NFCS_DIG_ISODEP_BUF_SIZE bytes or more.
 * @param buf_size Bytes at @p buf.
 *
 * @retval 0          A Valid S(DESELECT) response came; the card is in SLEEP_A
 *                    (Activity 2.3 Req 6.10.1.2).
 * @retval -ETIMEDOUT No response (Req 16.2.7.7, without the resend).
 * @retval -EBADMSG   The response was damaged (Req 16.2.7.6, without the
 *                    resend).
 * @retval -EPROTO    A Protocol Error in the response (Req 16.2.7.5), another
 *                    block, or a frame longer than FSD.
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 * @retval -EINVAL    @p buf_size too small; nothing was sent.
 */
int nfcs_dig_isodep_deselect(const struct nfcs_rf *rf, const atomic_t *cancel, uint8_t *buf,
			     size_t buf_size);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_DIGITAL_ISODEP_H_ */
