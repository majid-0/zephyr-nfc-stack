/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.3, 4.3.1, 4.3.2, 4.4.1 to 4.4.4, 5.1.1, 5.1.2, 5.2, 5.3, 5.5 to 5.7, 5.9, 5.12,
 *          7.2, 7.4, 7.5.1 to 7.5.3, 7.6, Tables 2 to 6, 10, 11, 14 to 22, 25 to 30, 33, 34
 *          and Appendix C; NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.3.1, 9.3.3,
 *          9.4, 9.5.2, 9.7.1, 9.7.6, 18.6 and Appendix B.5 Table 112, B.11 Table 118;
 *          ISO/IEC 15693-3:2019 clauses 4.1, 7.1, 7.4.2, 9.6, 10.3.1, 10.4.4, 10.4.15, 10.4.16,
 *          10.4.18 and Annex E
 */

/**
 * @file
 * @brief NDEF detection, read and write on an NFC Forum Type 5 tag.
 *
 * Internal to the stack. The core is to call nfcs_t5t_read_ndef() and
 * nfcs_t5t_write_ndef() when the active target's protocol is
 * NFCS_PROTO_T5T. The layer reaches the tag only through an
 * nfcs_exchange_fn and its context, keeps nothing between calls, and runs
 * the NDEF detection procedure (T5T section 7.5.1, Req 40) at the start of
 * every read and every write.
 *
 * Bit and byte numbering. Bits are numbered b0 (lsb) to b7 as in T5T
 * section 1.7.1; ISO/IEC 15693-3 numbers the same bits b1 to b8 (T5T
 * section 5.1, NOTE). On air a field of more than one byte is sent least
 * significant byte first (Digital 2.3 section 9.3.1; T5T Req 17.13): the
 * UID and the 2-byte block number. In tag memory a field of more than one
 * byte is big-endian (T5T section 4.1, last paragraph): MLEN of an 8-byte
 * CC and the 2-byte length of a 3-byte L field.
 *
 * Editions. T5T 1.0 refers to ISO/IEC 15693-3:2009; the clauses and tables
 * of ISO/IEC 15693-3 cited here are those of the 2019 edition. One
 * difference bears on this layer: the 2019 edition lists every command sent
 * here (20h, 21h, 23h, 30h, 31h, 33h) as a legacy command whose RFU bits a
 * tag of an earlier edition may have used in its own way (Annex E, Table
 * E.1), and so exempts these commands from the rule that an answer with an
 * RFU bit set is disregarded (clause 7.1 i), clause 7.4.2 for RES_FLAG).
 * Such an answer is -EPROTO here (nfcs_t5t_resp_check() step 4).
 *
 * Scope. A reader and writer of mapping version 1.x (T5T section 7.2): block
 * sizes of 4, 8, 16 and 32 bytes (Req 6.1), a 4-byte and an 8-byte
 * capability container (CC, Tables 3 and 4), 1-byte and 2-byte block
 * addresses (Req 7.4, 7.6), READ_SINGLE_BLOCK, READ_MULTIPLE_BLOCK when the
 * CC allows it, WRITE_SINGLE_BLOCK, and their EXTENDED_ forms. Limits:
 * - No Special Frame. Whether a Write-Alike command goes out as the Special
 *   Frame of Digital 2.3 section 9.3.3 is for the exchange function to
 *   decide from the command's Option flag (T5T Req 4.3, Req 4.4), and no
 *   exchange function does so yet. So a tag whose CC byte 3 has
 *   NFCS_T5T_CC3_SPECIAL_FRAME set (T5T Req 12.24) is read but not
 *   written: nfcs_t5t_write_ndef() returns -ENOTSUP for it. Reading never
 *   needs a Special Frame (T5T Table 13: Write-Alike commands only).
 * - KNOWN DEPARTURE from T5T Req 43 (section 7.6.2), which asks the reader
 *   to perform the transitions of Table 39: READ/WRITE to INITIALIZED
 *   (an empty NDEF Message TLV, Req 45) is not offered, since a write takes
 *   a message of at least 1 byte; READ/WRITE to READ-ONLY (Req 46: CC write
 *   access 11b and LOCK_SINGLE_BLOCK on every block) is not implemented. The
 *   layer never sends LOCK_SINGLE_BLOCK, EXTENDED_LOCK_SINGLE_BLOCK, SELECT
 *   or SLPV_REQ, and never sets a lock.
 * - Only the first NDEF Message TLV is used (T5T Req 15.1). Proprietary TLVs
 *   are skipped, their value never read (Req 14.3 MAY).
 * - The layer never formats a tag: a tag without a CC is reported as holding
 *   no NDEF data (-ENOENT).
 * - Memory outside the T5T_Area is never read or written (T5T section 4.2,
 *   NOTE), except the CC itself and, in its block, the bytes around it; and,
 *   when E lies inside a block, the bytes of that block from E on: they are
 *   read and, in a write, sent back unchanged.
 *
 * Terms used below.
 * - Byte address: a byte's position counted from byte 0 of block 0. Block
 *   x holds byte addresses x x BLEN to x x BLEN + BLEN - 1 (T5T section 4.1,
 *   Table 2).
 * - BLEN: the block length, the number of data bytes in the answer to
 *   READ_SINGLE_BLOCK of block 0 (T5T Req 6.3, section 5.2).
 * - L_CC: the CC length, NFCS_T5T_CC_LEN_SHORT when CC byte 2 is not 00h,
 *   else NFCS_T5T_CC_LEN_LONG (T5T Req 11.14 to 11.16). The T5T_Area starts
 *   at byte address L_CC (T5T Req 13.1).
 * - Area end, E: one past the last byte address the layer uses,
 *   MIN(L_CC + 8 x MLEN, NB_MAX x BLEN), with NB_MAX = NFCS_T5T_BLOCKS_1B
 *   for magic number E1h and NFCS_T5T_BLOCKS_2B for E2h (T5T section 4.1,
 *   Req 9.8, Req 11.17). CHOSEN: T5T does not say what a tag with magic E1h
 *   and an area that runs past block 255 means; T5T Req 9.8 forbids the
 *   2-byte commands that would reach it, so the bytes there are taken to
 *   lie outside the area. The same holds for E2h beyond block 65535.
 * - b: the number of blocks from block 0 to the block of byte E - 1,
 *   DIV_ROUND_UP(E, BLEN), at most NFCS_T5T_BLOCKS_2B. Bounds below are in b.
 * - t: byte address of the T byte of the first NDEF Message TLV. Lf: the
 *   bytes of an L field, 1 or 3. n: a message length.
 * - UID: the tag's 8-byte unique identifier in the order it is sent on air,
 *   byte 1 (the least significant byte) first and byte 8, E0h, last
 *   (Digital 2.3 section 9.5.2, Figure 34; ISO/IEC 15693-3:2019 clause 4.1,
 *   Table 1, and clause 7.1 g), a field of several bytes least significant
 *   byte first). It is the order of bytes 3 to 10 of INVENTORY_RES (Digital
 *   2.3 section 9.6.2, Table 52; ISO/IEC 15693-3:2019 clause 10.3.1, Table
 *   20), kept unchanged: the layer never reverses it. A UID printed for a
 *   person is usually shown the other way round, E0h first.
 *
 * The UID, and the mode of every command. CHOSEN: every command is sent in
 * Addressed mode (T5T Req 17.5): REQ_FLAG NFCS_T5T_REQ_FLAG (AMS set, SMS
 * clear, High Data Rate, single subcarrier, Option flag clear), followed by
 * the command code and the UID. Non-addressed mode would have every tag in
 * the field carry out a WRITE (T5T section 5.1.1, NOTE); Select mode needs
 * a SELECT that no caller has sent. The layer learns the UID from its
 * caller: every procedure takes it as a parameter and copies it into each
 * command unchanged. The core passes the identifier of the active target,
 * which for an NFC-V target is the UID as above (NFCS_T5T_UID_LEN bytes);
 * the core returns -ENOTSUP before calling this layer when the target's
 * identifier is not NFCS_T5T_UID_LEN bytes long or its max_xfer is below
 * NFCS_T5T_CMD_MAX. The layer checks only that byte 8 is NFCS_T5T_UID_MSB,
 * so that a UID given in the other byte order is refused (-EINVAL) before
 * anything is sent.
 *
 * What struct nfcs_xfer carries. tx is one command from REQ_FLAG on, without
 * CRC_V; rx is one answer from RES_FLAG on, without CRC_V (Digital 2.3
 * section 9.4: CRC_V is the EoD, computed and checked below this
 * structure). flags is 0; timeout is K_MSEC(NFCS_T5T_XFER_TIMEOUT_MS). The
 * commands, byte by byte in the order sent (U0 to U7: the UID; BNo and NB
 * of 2 bytes least significant byte first):
 * - READ_SINGLE_BLOCK, block < 256: 22 20 U0..U7 BNo, 11 bytes (T5T Table
 *   19).
 * - READ_MULTIPLE_BLOCK, k blocks from BNo, BNo + k - 1 <= 255, 2 <= k:
 *   22 23 U0..U7 BNo k-1, 12 bytes (T5T Table 25).
 * - EXTENDED_READ_SINGLE_BLOCK, block >= 256: 22 30 U0..U7 BNo_lo BNo_hi,
 *   12 bytes (T5T Table 27).
 * - EXTENDED_READ_MULTIPLE_BLOCK, first block >= 256: 22 33 U0..U7 BNo_lo
 *   BNo_hi NB_lo NB_hi, 14 bytes. NB has 2 bytes as T5T Table 33 and
 *   ISO/IEC 15693-3 clause 10.4.18 (Table 76) show; the text of T5T section
 *   5.9 speaks of one byte, which is not followed.
 * - WRITE_SINGLE_BLOCK, block < 256: 22 21 U0..U7 BNo D0..D(BLEN-1),
 *   11 + BLEN bytes (T5T Table 21).
 * - EXTENDED_WRITE_SINGLE_BLOCK, block >= 256: 22 31 U0..U7 BNo_lo BNo_hi
 *   D0..D(BLEN-1), 12 + BLEN bytes, at most NFCS_T5T_CMD_MAX (T5T Table 29).
 * D0 is the first byte of the block (T5T section 5.1.1).
 * CHOSEN, which form a block gets: a block below 256 always gets the 1-byte
 * form, also on a tag with magic E2h, and a block at or above 256 the
 * EXTENDED_ form, which only a tag with magic E2h is sent (E caps the area
 * of an E1h tag). T5T Table 9 describes such a tag as read with
 * READ_SINGLE_BLOCK below 256 blocks; ISO/IEC 15693-3 clauses 10.4.15,
 * 10.4.16 and 10.4.18 oblige a tag that has an EXTENDED_ command to have the
 * 1-byte command for the first 256 blocks. No READ_MULTIPLE_BLOCK spans
 * blocks 255 and 256.
 * The answers, and the rx_cap given:
 * - READ of k blocks: RES_FLAG 00h then k x BLEN data bytes (T5T Tables 20,
 *   26, 28, 34 with the Option flag clear, Req 19.5, Req 22.6). rx_cap is
 *   1 + k x BLEN, except the READ of block 0, sent before BLEN is known,
 *   whose rx_cap is 1 + NFCS_T5T_BLEN_MAX.
 * - WRITE: RES_FLAG 00h alone (T5T Tables 22, 30). rx_cap is
 *   NFCS_T5T_ERR_RESP_LEN, so that an error answer fits.
 * - Error answer to either: RES_FLAG with NFCS_T5T_RES_ERROR set, then one
 *   error code byte, NFCS_T5T_ERR_RESP_LEN bytes (T5T Table 16, Table 17,
 *   section 5.1.2).
 * How an exchange's result becomes the layer's result is
 * nfcs_t5t_resp_check(), applied to every exchange; the first failing one
 * ends the call.
 *
 * Retries and timing. CHOSEN: the layer sends each command once. The error
 * recovery of Digital 2.3 section 18.6 (Reqs 18.6.1.1 and 18.6.1.2: send the
 * last command again, up to nT5T,RETRY,ERROR times, after a Timeout Error or
 * a Transmission Error) belongs to the exchange function, as it does for the
 * Type 2 layer; so do the waits between frames (FDTV,POLL and FDTV,PP,
 * Digital 2.3 sections 9.7.2 and 9.7.3). The layer does not wait between
 * exchanges. An exchange function that sends a WRITE again after a lost
 * answer writes the same block with the same bytes.
 *
 * READs. The layer keeps the answer of its last accepted READ, a window of
 * one or more consecutive blocks, and fetches a block only when a byte it
 * needs is not in that window. Rules, which tests check:
 * - The first exchange of every call is READ_SINGLE_BLOCK of block 0 (T5T
 *   Req 8.1, Req 40 symbol 1). When BLEN is 4 and CC byte 2 is 00h, the
 *   second is READ_SINGLE_BLOCK of block 1, for CC bytes 4 to 7 (T5T NOTE
 *   under Req 40).
 * - Every later READ starts at the block of the first byte needed that is
 *   not in the window. With NFCS_T5T_CC3_MBREAD clear in CC byte 3 it is a
 *   single-block READ. With it set (T5T Req 12.20) it covers k blocks, k =
 *   MIN(NFCS_T5T_WIN_MAX / BLEN, blocks left up to the block of E - 1,
 *   blocks left up to block 255 when it starts below 256); k = 1 is sent as
 *   a single-block READ. CHOSEN: T5T gives no limit on the blocks of one
 *   READ_MULTIPLE_BLOCK; NFCS_T5T_WIN_MAX bounds the answer buffer.
 * - No READ asks for a block past the block of byte E - 1 (CHOSEN: T5T
 *   section 4.2 NOTE puts memory outside the area out of scope).
 * - Detection, the message read and the walk of a write go through the
 *   memory in ascending order, so each block is fetched at most once by
 *   them; a write reads again at most the two blocks it writes only in part.
 * - No READ is sent only to learn a block whose bytes the WRITE to it sets
 *   in full.
 *
 * Run context. Thread only, never from an interrupt, for every function
 * here. The procedures block for their exchanges, one after another, and for
 * nothing else; the pure helpers do not block. Exchanges, with b of the tag
 * read: detection at most NFCS_T5T_READ_MAX_READS(b) READs; a read the same;
 * a write at most NFCS_T5T_WRITE_MAX_READS(b) READs and
 * NFCS_T5T_WRITE_MAX_WRITES(b) WRITEs. b is at most NFCS_T5T_BLOCKS_1B on a
 * tag with magic E1h and NFCS_T5T_BLOCKS_2B with E2h. Each exchange is given
 * NFCS_T5T_XFER_TIMEOUT_MS; how long one lasts in all, recovery included, is
 * bounded by the exchange function, not by this layer.
 *
 * Memory. The layer has no mutable static state. A call keeps on the calling
 * thread's stack, besides what the exchange function uses: one struct
 * nfcs_t5t_tag (it holds the window of NFCS_T5T_WIN_MAX bytes), one struct
 * nfcs_xfer, one command buffer of NFCS_T5T_CMD_MAX bytes, one answer buffer
 * of NFCS_T5T_RX_MAX bytes and, while detection reads the CC, a copy of it
 * of NFCS_T5T_CC_LEN_LONG bytes. A write also keeps two buffers of
 * NFCS_T5T_BLEN_MAX bytes: the first-pass content of the block of t + 1,
 * for its final WRITE, and the image of the block being built. The caller's
 * buffers are borrowed for the call.
 *
 * Logging. Log module nfc_stack_t5t (Kconfig NFC_STACK_TAG_T5T). A debug line
 * gives the cause of every error return, with the tag's error code when it
 * sent one; every command and answer is dumped at debug level.
 */

#ifndef NFC_STACK_TAG_T5T_H_
#define NFC_STACK_TAG_T5T_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes of a UID. T5T section 5.1.1 (Table 14); Digital 2.3 section 9.5.2, Figure 34. */
#define NFCS_T5T_UID_LEN 8U

/**
 * Value of UID byte 8, the most significant byte, sent last. Digital 2.3
 * section 9.5.2, Figure 34; ISO/IEC 15693-3 clause 4.1, Table 1.
 */
#define NFCS_T5T_UID_MSB 0xE0U

/** REQ_FLAG b1: High Data Rate. T5T Table 15; Req 17.3. */
#define NFCS_T5T_FLAG_HIGH_RATE BIT(1)

/** REQ_FLAG b5: Address mode Selector (AMS). T5T Table 15; Req 17.5. */
#define NFCS_T5T_FLAG_ADDRESS BIT(5)

/**
 * REQ_FLAG of every command: Addressed mode, High Data Rate, single
 * subcarrier (b0 0), no inventory (b2 0), no protocol format extension
 * (b3 0), SMS (b4) 0, Option flag (b6) 0, RFU (b7) 0: 22h. T5T Table 15,
 * Req 17.1 and 17.5; Option flag 0 for reads, T5T Req 19.5, and for
 * Write-Alike commands without Special Frame, T5T Req 4.3.
 */
#define NFCS_T5T_REQ_FLAG (NFCS_T5T_FLAG_ADDRESS | NFCS_T5T_FLAG_HIGH_RATE)

/** READ_SINGLE_BLOCK. T5T section 5.2, Table 19. */
#define NFCS_T5T_CMD_READ_SINGLE 0x20U

/** WRITE_SINGLE_BLOCK. T5T section 5.3, Table 21. */
#define NFCS_T5T_CMD_WRITE_SINGLE 0x21U

/** READ_MULTIPLE_BLOCK. T5T section 5.5, Table 25. */
#define NFCS_T5T_CMD_READ_MULTI 0x23U

/** EXTENDED_READ_SINGLE_BLOCK. T5T section 5.6, Table 27. */
#define NFCS_T5T_CMD_EXT_READ_SINGLE 0x30U

/** EXTENDED_WRITE_SINGLE_BLOCK. T5T section 5.7, Table 29. */
#define NFCS_T5T_CMD_EXT_WRITE_SINGLE 0x31U

/** EXTENDED_READ_MULTIPLE_BLOCK. T5T section 5.9, Table 33. */
#define NFCS_T5T_CMD_EXT_READ_MULTI 0x33U

/** Bytes before the parameters of a command: REQ_FLAG, CMD_CODE, UID. T5T Table 14. */
#define NFCS_T5T_CMD_HDR_LEN (2U + NFCS_T5T_UID_LEN)

/** Largest block length. T5T section 4.1, Req 6.1. */
#define NFCS_T5T_BLEN_MAX 32U

/**
 * Longest command: EXTENDED_WRITE_SINGLE_BLOCK with a 2-byte BNo and 32
 * data bytes, 44 bytes. T5T Table 29, Req 6.1.
 */
#define NFCS_T5T_CMD_MAX (NFCS_T5T_CMD_HDR_LEN + 2U + NFCS_T5T_BLEN_MAX)

/** RES_FLAG b0: ERROR. T5T Table 17. */
#define NFCS_T5T_RES_ERROR BIT(0)

/** An error answer: RES_FLAG and one error code byte. T5T Table 16, section 5.1.2. */
#define NFCS_T5T_ERR_RESP_LEN 2U

/** Blocks a 1-byte block number reaches (Regular Memory). T5T section 4.1. */
#define NFCS_T5T_BLOCKS_1B 256U

/** Blocks a 2-byte block number reaches (Extended Memory). T5T section 4.1. */
#define NFCS_T5T_BLOCKS_2B 65536U

/** CC byte 0, magic number: only 1-byte address mode. T5T Req 9.7, Req 9.8. */
#define NFCS_T5T_CC_MAGIC_1B 0xE1U

/** CC byte 0, magic number: 2-byte address mode supported. T5T Req 9.9. */
#define NFCS_T5T_CC_MAGIC_2B 0xE2U

/** Bytes of a CC whose byte 2 is not 00h. T5T section 4.3.1, Table 3, Req 11.15. */
#define NFCS_T5T_CC_LEN_SHORT 4U

/** Bytes of a CC whose byte 2 is 00h. T5T section 4.3.1, Table 4, Req 11.16. */
#define NFCS_T5T_CC_LEN_LONG 8U

/**
 * Major mapping version this layer implements, CC byte 1 bits b7..b6 (01b,
 * version 1.x); the minor version, bits b5..b4, is not examined (T5T Req 35
 * items 1 and 2). T5T Table 5, section 7.2.
 */
#define NFCS_T5T_CC_MAJOR 1U

/** Shift and mask of the major version in CC byte 1. T5T Table 5. */
#define NFCS_T5T_CC1_MAJOR_SHIFT 6U
#define NFCS_T5T_CC1_MAJOR_MASK  0x03U

/** Shift and mask of the read access field, CC byte 1 bits b3..b2. T5T Table 5. */
#define NFCS_T5T_CC1_READ_SHIFT 2U
#define NFCS_T5T_CC1_READ_MASK  0x03U

/** Mask of the write access field, CC byte 1 bits b1..b0. T5T Table 5. */
#define NFCS_T5T_CC1_WRITE_MASK 0x03U

/** Read or write access value "Always". T5T Table 5; Req 37, Req 38. */
#define NFCS_T5T_ACCESS_ALWAYS 0x0U

/** T5T_Area bytes per unit of MLEN. T5T Req 11.17. */
#define NFCS_T5T_MLEN_UNIT 8U

/** CC byte 3 b0, MBREAD: READ_MULTIPLE_BLOCK may be used. T5T Table 6, Req 12.20. */
#define NFCS_T5T_CC3_MBREAD BIT(0)

/** CC byte 3 b4, Special Frame needed for Write-Alike commands. T5T Table 6, Req 12.24. */
#define NFCS_T5T_CC3_SPECIAL_FRAME BIT(4)

/** TLV tag field: NDEF Message TLV. T5T Table 10, Table 11. */
#define NFCS_T5T_TLV_NDEF 0x03U

/** TLV tag field: Terminator TLV, the only TLV without an L field. T5T Table 10, Table 12. */
#define NFCS_T5T_TLV_TERMINATOR 0xFEU

/**
 * First byte of a 3-byte L field; the two bytes after it are the length,
 * most significant byte first. T5T section 4.4.1, Figure 2; Table 11.
 */
#define NFCS_T5T_LEN_3BYTE 0xFFU

/** Longest value a 1-byte L field codes. T5T section 4.4.1, Table 11; Req 42 symbol 5. */
#define NFCS_T5T_LEN_1BYTE_MAX 254U

/** Longest value a 3-byte L field codes; FFFFh is RFU. T5T section 4.4.1, Table 11. */
#define NFCS_T5T_LEN_MAX 0xFFFEU

/**
 * Shortest NDEF Message TLV length the read procedure reads; a length below
 * it is an empty NDEF message. T5T Req 41 symbols 3 to 5.
 */
#define NFCS_T5T_MSG_LEN_MIN 4U

/**
 * CHOSEN, not from a document: timeout of every exchange, in milliseconds.
 * Longer than the longest wait Digital 2.3 gives the poller for an answer,
 * that of a Write-Alike command, FDTV,LISTEN,MAX2 + Delta TV,POLL (Req
 * 9.7.1.5), with the Poll Mode values of Appendix B.5 Table 112: 270644/fc
 * + 50 ms = 69.96 ms (Read-Alike, Req 9.7.1.3: 4394/fc + 50 ms = 50.32 ms).
 * A longer timeout does not lengthen the wait (struct nfcs_xfer). Whole
 * ticks at 100 Hz, 1 kHz and 10 kHz.
 */
#define NFCS_T5T_XFER_TIMEOUT_MS 100U

/**
 * CHOSEN, not from a document: most data bytes of one READ, so the most
 * blocks of one READ_MULTIPLE_BLOCK is NFCS_T5T_WIN_MAX / BLEN (16 blocks
 * of 4 bytes, 2 of 32). T5T sections 5.5 and 5.9 set no limit; ISO/IEC
 * 15693-3 clause 7.1 b) bounds a frame at 8192 bytes.
 */
#define NFCS_T5T_WIN_MAX 64U

/** Answer buffer: RES_FLAG and NFCS_T5T_WIN_MAX data bytes. */
#define NFCS_T5T_RX_MAX (1U + NFCS_T5T_WIN_MAX)

/** Most READs of detection or of nfcs_t5t_read_ndef(), for @p b blocks: each once. */
#define NFCS_T5T_READ_MAX_READS(b) (b)

/**
 * Most READs of nfcs_t5t_write_ndef(): those of detection and of the walk
 * after the NDEF Message TLV, each block once, and the two blocks written
 * in part fetched again.
 */
#define NFCS_T5T_WRITE_MAX_READS(b) ((b) + 2U)

/**
 * Most WRITEs of nfcs_t5t_write_ndef(): one per block of the first pass
 * (at most @p b) and the final WRITE of the block of t + 1.
 */
#define NFCS_T5T_WRITE_MAX_WRITES(b) ((b) + 1U)

/** What a command is, for nfcs_t5t_resp_check(). */
enum nfcs_t5t_cmd {
	/** Any READ: READ_SINGLE_BLOCK, READ_MULTIPLE_BLOCK or their EXTENDED_ form. */
	NFCS_T5T_READ,
	/** WRITE_SINGLE_BLOCK or EXTENDED_WRITE_SINGLE_BLOCK. */
	NFCS_T5T_WRITE,
};

/** @brief The fields of a capability container this layer uses. */
struct nfcs_t5t_cc {
	/** Byte 0, NFCS_T5T_CC_MAGIC_1B or NFCS_T5T_CC_MAGIC_2B. */
	uint8_t magic;
	/** Byte 1: version and access conditions. */
	uint8_t access;
	/** Byte 3: additional features. */
	uint8_t features;
	/** L_CC: NFCS_T5T_CC_LEN_SHORT or NFCS_T5T_CC_LEN_LONG. */
	uint8_t len;
	/** T5T_Area size in bytes, NFCS_T5T_MLEN_UNIT x MLEN; 0 to 524280. */
	uint32_t area_size;
};

/**
 * @brief What NDEF detection found on a tag.
 *
 * Lives on the caller's stack for one call. The fields are valid after
 * nfcs_t5t_detect() returned 0; after any other return they are undefined.
 */
struct nfcs_t5t_tag {
	/** The CC as parsed. */
	struct nfcs_t5t_cc cc;
	/** BLEN: 4, 8, 16 or 32. */
	uint8_t blen;
	/** E, the area end (file description, "Terms"). */
	uint32_t area_end;
	/** t, byte address of the T byte of the first NDEF Message TLV. */
	uint32_t tlv;
	/** Lf of that TLV as found on the tag: 1 or 3. */
	uint8_t len_size;
	/** The message length its L field holds; 0 for an empty TLV. */
	uint16_t msg_len;
	/** @cond INTERNAL_HIDDEN */
	/* The data of the last accepted READ, its first block (-1: none) and its block count. */
	uint8_t win[NFCS_T5T_WIN_MAX];
	int32_t win_block;
	uint8_t win_blocks;
	/** @endcond */
};

/**
 * @brief Take the CC fields this layer uses from the CC bytes.
 *
 * Pure. In this order:
 * 1. @p cc or @p out NULL, or @p len below NFCS_T5T_CC_LEN_SHORT: -EINVAL.
 * 2. Byte 0 neither NFCS_T5T_CC_MAGIC_1B nor NFCS_T5T_CC_MAGIC_2B: -ENOENT
 *    (T5T Req 40 symbol 2).
 * 3. Byte 1 bits b7..b6 not NFCS_T5T_CC_MAJOR: -ENOTSUP (T5T Req 35 item 3;
 *    item 4 for a major version 0, which this layer does not implement).
 * 4. Byte 1 bits b3..b2 not NFCS_T5T_ACCESS_ALWAYS: -ENOENT (T5T Req 40
 *    symbol 2: b3b2 must be 00b).
 * 5. Byte 2 00h and @p len below NFCS_T5T_CC_LEN_LONG: -EINVAL.
 * 6. out->magic, access and features are bytes 0, 1 and 3. Byte 2 not 00h:
 *    out->len = NFCS_T5T_CC_LEN_SHORT and area_size = byte 2 x
 *    NFCS_T5T_MLEN_UNIT. Byte 2 00h: out->len = NFCS_T5T_CC_LEN_LONG and
 *    area_size = (byte 6 x 256 + byte 7) x NFCS_T5T_MLEN_UNIT (T5T Req
 *    11.15 to 11.17). Bytes 4 and 5 (RFU), the minor version, the write
 *    access field and the RFU bits of byte 3 are not examined.
 *
 * Example (T5T Table 9): E2h 40h 00h 01h 00h 00h 03h FFh is magic E2h,
 * len 8, area_size 8184, MBREAD set.
 *
 * Thread only (it logs the cause of an error at debug level); does not
 * block.
 *
 * @param cc  The CC bytes, byte 0 first.
 * @param len Bytes at @p cc.
 * @param out Where to store the result; written only on 0.
 *
 * @retval 0        @p out holds the CC.
 * @retval -EINVAL  An argument is wrong, as listed.
 * @retval -ENOENT  Not an NDEF tag, or read access is not granted.
 * @retval -ENOTSUP The major mapping version is not 1.
 */
int nfcs_t5t_cc_parse(const uint8_t *cc, size_t len, struct nfcs_t5t_cc *out);

/**
 * @brief The area end E of a parsed CC.
 *
 * Pure: MIN(cc->len + cc->area_size, NB_MAX x @p blen), with NB_MAX
 * NFCS_T5T_BLOCKS_1B when cc->magic is NFCS_T5T_CC_MAGIC_1B and
 * NFCS_T5T_BLOCKS_2B otherwise (file description, "Terms").
 *
 * Examples: E1h, len 4, area_size 2040, BLEN 4: 1024 (block 255 is the
 * last one reached). E2h, len 8, area_size 2040, BLEN 4: 2048.
 *
 * Thread only; does not block.
 *
 * @param cc   A CC nfcs_t5t_cc_parse() returned 0 for. Must not be NULL.
 * @param blen BLEN, 4, 8, 16 or 32.
 *
 * @return E.
 */
uint32_t nfcs_t5t_area_end(const struct nfcs_t5t_cc *cc, uint8_t blen);

/**
 * @brief Build a READ command.
 *
 * Pure. Writes the command for @p count blocks from @p block (file
 * description, "What struct nfcs_xfer carries"):
 * - @p count 1, @p block < 256: READ_SINGLE_BLOCK.
 * - @p count 1, @p block >= 256: EXTENDED_READ_SINGLE_BLOCK.
 * - @p count 2 to 256, @p block + @p count - 1 <= 255: READ_MULTIPLE_BLOCK,
 *   NB = @p count - 1.
 * - @p count >= 2, @p block >= 256: EXTENDED_READ_MULTIPLE_BLOCK, NB =
 *   @p count - 1, 2 bytes, least significant first.
 * Every form starts with NFCS_T5T_REQ_FLAG, the command code and @p uid.
 *
 * Thread only; does not block.
 *
 * @param cmd   Where to write the command, NFCS_T5T_CMD_MAX bytes.
 * @param uid   The UID, NFCS_T5T_UID_LEN bytes, as sent on air.
 * @param block The first block.
 * @param count Blocks to read, at least 1.
 *
 * @return The command length, 11 to 14 bytes.
 * @retval -EINVAL @p cmd or @p uid is NULL, @p count is 0, @p block +
 *                 @p count - 1 exceeds 65535, the blocks span 255 and 256,
 *                 or @p count exceeds 256 below block 256.
 */
int nfcs_t5t_build_read(uint8_t cmd[NFCS_T5T_CMD_MAX], const uint8_t uid[NFCS_T5T_UID_LEN],
			uint32_t block, uint32_t count);

/**
 * @brief Build a WRITE command.
 *
 * Pure. WRITE_SINGLE_BLOCK for @p block < 256, EXTENDED_WRITE_SINGLE_BLOCK
 * otherwise (file description), with @p blen data bytes from @p data, the
 * first byte of the block first (T5T section 5.1.1, Req 20.5).
 *
 * Thread only; does not block.
 *
 * @param cmd   Where to write the command, NFCS_T5T_CMD_MAX bytes.
 * @param uid   The UID, NFCS_T5T_UID_LEN bytes, as sent on air.
 * @param block The block, 0 to 65535.
 * @param data  The new block content.
 * @param blen  BLEN: 4, 8, 16 or 32.
 *
 * @return The command length, 11 + @p blen or 12 + @p blen bytes.
 * @retval -EINVAL A pointer is NULL, @p block exceeds 65535 or @p blen is
 *                 not 4, 8, 16 or 32.
 */
int nfcs_t5t_build_write(uint8_t cmd[NFCS_T5T_CMD_MAX], const uint8_t uid[NFCS_T5T_UID_LEN],
			 uint32_t block, const uint8_t *data, uint8_t blen);

/**
 * @brief Turn the result of one exchange into the layer's result.
 *
 * Pure. In this order:
 * 1. @p ret not 0: -EMSGSIZE is returned as -EPROTO (the core checks that
 *    every command fits, so it is an answer longer than rx_cap; and
 *    -EMSGSIZE from nfcs_t5t_read_ndef() means the caller's buffer is too
 *    small); any other code is returned unchanged.
 * 2. rx_len 0 or rx_last_bits not 0: -EPROTO (Digital 2.3 Req 9.3.1.3,
 *    9.3.1.5: whole bytes only).
 * 3. RES_FLAG has NFCS_T5T_RES_ERROR set: rx_len not NFCS_T5T_ERR_RESP_LEN
 *    is -EPROTO; otherwise the tag refused the command (T5T section 5.1.2,
 *    Table 18), whatever its error code (it is logged): -EPROTO for
 *    NFCS_T5T_READ and -EACCES for NFCS_T5T_WRITE (stack.h: a refused READ
 *    is -EPROTO, a refused write of nfcs_rw_write_ndef() -EACCES).
 * 4. RES_FLAG not 00h (an RFU bit set, T5T Table 17): -EPROTO. CHOSEN: T5T
 *    shows bits b1 to b7 as RFU 0 and does not say what a reader does with an
 *    answer that has one set (the editions of ISO/IEC 15693-3: file
 *    description, "Editions").
 * 5. NFCS_T5T_READ: with @p data_len 0 (the READ of block 0, BLEN not yet
 *    known), rx_len - 1 must be 4, 8, 16 or 32 (T5T Req 6.1, 6.3), else
 *    -EPROTO; with @p data_len not 0, rx_len must be 1 + @p data_len, else
 *    -EPROTO. NFCS_T5T_WRITE: rx_len must be 1, else -EPROTO.
 * 6. 0.
 *
 * Thread only (it logs the cause at debug level); does not block.
 *
 * @param cmd      What the command was.
 * @param ret      What the exchange function returned.
 * @param xfer     The exchange; only rx, rx_len and rx_last_bits are read,
 *                 and only when @p ret is 0. Must not be NULL.
 * @param data_len Data bytes expected in a READ answer: k x BLEN, or 0 for
 *                 the READ of block 0. Ignored for NFCS_T5T_WRITE.
 *
 * @retval 0         The answer is the expected one.
 * @retval -EPROTO   The answer breaks T5T, or the tag refused a READ.
 * @retval -EACCES   The tag refused a WRITE.
 * @retval <0        @p ret, when it was not 0 or -EMSGSIZE.
 */
int nfcs_t5t_resp_check(enum nfcs_t5t_cmd cmd, int ret, const struct nfcs_xfer *xfer,
			size_t data_len);

/**
 * @brief Run the NDEF detection procedure.
 *
 * T5T section 7.5.1, Req 40, in this order:
 * 1. READ_SINGLE_BLOCK of block 0; its data length is BLEN (T5T Req 6.3).
 *    When BLEN is 4 and CC byte 2 is 00h, READ_SINGLE_BLOCK of block 1 too.
 * 2. nfcs_t5t_cc_parse() of the CC bytes; its -ENOENT and -ENOTSUP are
 *    returned. E = nfcs_t5t_area_end().
 * 3. The TLV walk from byte address i = L_CC (T5T Req 40 symbol 3), reading
 *    each byte it needs as "READs" in the file description says. While
 *    i < E, by the T byte at i:
 *    - NFCS_T5T_TLV_TERMINATOR: -EPROTO; no NDEF Message TLV comes before
 *      it (T5T Req 40 symbol 4, Req 16.3).
 *    - Any other value: the L field at i + 1 is read: one byte, or, when it
 *      is NFCS_T5T_LEN_3BYTE, that byte and a 16-bit length, most
 *      significant byte first. Any 16-bit length below FFFFh is accepted (a
 *      value below FFh too); FFFFh is RFU, -EPROTO (T5T section 4.4.1). The
 *      L field must end before E, and i + 1 + Lf + length <= E, else
 *      -EPROTO.
 *      - NFCS_T5T_TLV_NDEF: t = i, Lf and the length are recorded and the
 *        walk ends with 0 (T5T Req 15.1, Req 40 symbols 5 to 7).
 *      - Every other value (00h to 02h, 04h to FCh and FFh, RFU; FDh,
 *        Proprietary): i += 1 + Lf + length; its value field is not read
 *        (T5T Req 14.1, 14.3; Req 40 symbol 3 MAY). Unlike a Type 2 tag,
 *        00h is not a one-byte NULL TLV: it has an L field (T5T Table 10
 *        and the NOTE under Req 14).
 *    Reaching i = E: -EPROTO, no NDEF Message TLV (T5T Req 40 symbol 4).
 *    With an area size of 0 this is the first step of the walk.
 * A length of 0 returns 0 (the tag is INITIALIZED, T5T Req 40 symbol 6).
 *
 * Thread only; blocks for at most NFCS_T5T_READ_MAX_READS(b) READs.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param uid The tag's UID, NFCS_T5T_UID_LEN bytes, as sent on air.
 *            Borrowed for the call.
 * @param tag Where to store what was found. Borrowed for the call; its
 *            fields are valid only on 0.
 *
 * @retval 0        An NDEF Message TLV was found; @p tag describes it.
 * @retval -EINVAL  @p fn, @p uid or @p tag is NULL, or @p uid's byte 8 is
 *                  not NFCS_T5T_UID_MSB. Nothing was sent.
 * @retval -ENOENT  No NDEF data: the magic number is neither E1h nor E2h,
 *                  or read access is not granted.
 * @retval -ENOTSUP The major mapping version is not 1.
 * @retval -EPROTO  The structure breaks T5T as listed above, BLEN is not 4,
 *                  8, 16 or 32, a READ was refused (error flag) or its
 *                  answer was malformed (nfcs_t5t_resp_check()).
 * @retval <0       Any other error of the exchange, unchanged.
 */
int nfcs_t5t_detect(nfcs_exchange_fn fn, void *ctx, const uint8_t uid[NFCS_T5T_UID_LEN],
		    struct nfcs_t5t_tag *tag);

/**
 * @brief Read the NDEF message of a Type 5 tag.
 *
 * T5T section 7.5.2, Req 41, in this order:
 * 1. nfcs_t5t_detect(); its errors are returned.
 * 2. n below NFCS_T5T_MSG_LEN_MIN (0 to 3): -ENOENT. T5T Req 41 symbols 3
 *    and 4: a length below 04h is an empty NDEF message (00h: an empty NDEF
 *    Message TLV; 03h: the empty NDEF message D0h 00h 00h, Appendix B). No
 *    READ for the message is sent, @p msg and *len are not written, whatever
 *    @p cap is.
 * 3. n > @p cap: *len = n, -EMSGSIZE. No READ for the message is sent and
 *    @p msg is not written.
 * 4. The message bytes, byte addresses t + 1 + Lf to t + Lf + n, are read
 *    (T5T Req 41 symbol 5, only for a length above 03h) and copied to @p msg
 *    in order; *len = n.
 *
 * Thread only; blocks for at most NFCS_T5T_READ_MAX_READS(b) READs.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param uid The tag's UID, as for nfcs_t5t_detect().
 * @param msg Where to store the message. Borrowed for the call.
 * @param cap Bytes available at @p msg.
 * @param len Where to store the message length; written in steps 3 and 4
 *            only.
 *
 * @retval 0         @p msg holds the message, *len its length.
 * @retval -EINVAL   @p fn, @p uid, @p msg or @p len is NULL, @p cap is 0,
 *                   or @p uid's byte 8 is not NFCS_T5T_UID_MSB. Nothing was
 *                   sent.
 * @retval -ENOENT   The tag holds no NDEF message: not an NDEF tag, read
 *                   access is not granted, or the length is below
 *                   NFCS_T5T_MSG_LEN_MIN.
 * @retval -ENOTSUP  The major mapping version is not 1.
 * @retval -EPROTO   As for nfcs_t5t_detect(), for the message READs too.
 * @retval -EMSGSIZE The message is longer than @p cap; *len holds its
 *                   length.
 * @retval <0        Any other error of the exchange, unchanged.
 */
int nfcs_t5t_read_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t uid[NFCS_T5T_UID_LEN],
		       uint8_t *msg, size_t cap, size_t *len);

/**
 * @brief Replace the tag's NDEF message with the caller's bytes.
 *
 * T5T section 7.5.3, Req 42, in this order:
 * 1. nfcs_t5t_detect(); its errors are returned.
 * 2. CC byte 1 bits b1..b0 not NFCS_T5T_ACCESS_ALWAYS: -EACCES (T5T Req 42
 *    symbol 3: INITIALIZED or READ/WRITE, Req 37, Req 38; write access RFU,
 *    proprietary or never; with a message on the tag, 11b and 10b are the
 *    READ-ONLY state, Req 39).
 * 3. NFCS_T5T_CC3_SPECIAL_FRAME set in CC byte 3: -ENOTSUP (file
 *    description, "Scope").
 * 4. @p len above NFCS_T5T_LEN_MAX: -ENOSPC (no L field codes it, T5T
 *    Table 11).
 * 5. The room. o = t + 1 + Lf + old length, the byte after the old TLV. When
 *    o >= E, or the byte at o is NFCS_T5T_TLV_TERMINATOR, the room ends at
 *    R = E; otherwise a TLV follows, whose bytes may not be changed (T5T Req
 *    14.4), and R = o: a write never changes a TLV after the NDEF Message
 *    TLV, and a message that would reach it is refused (-ENOSPC, step 6).
 * 6. Lf = 1 for @p len up to NFCS_T5T_LEN_1BYTE_MAX, else 3 (T5T Req 42
 *    symbol 5). e = t + Lf + @p len, the last message byte. e >= R: -ENOSPC.
 * Nothing has been written when any of these returns.
 *
 * What the tag holds afterwards, by byte address:
 * - t: NFCS_T5T_TLV_NDEF, as before;
 * - t + 1 to t + Lf: the length, @p len in one byte, or NFCS_T5T_LEN_3BYTE
 *   and @p len most significant byte first;
 * - t + Lf + 1 to e: @p msg;
 * - e + 1, only when e + 1 < R: NFCS_T5T_TLV_TERMINATOR (T5T Req 42 symbol
 *   7, Req 16.2);
 * - every other byte, the CC and any byte of the CC's block included: as
 *   before the call.
 * KNOWN LIMIT: when R < E (a TLV follows the NDEF Message TLV) and e + 1 < R,
 * the Terminator written at e + 1 hides that TLV from a reader (T5T Req
 * 16.3), although none of its bytes changes.
 * KNOWN LIMIT: a message of 1 to 3 bytes is written as given, but a reader
 * that follows T5T Req 41 symbols 3 and 4, nfcs_t5t_read_ndef() included,
 * takes a length below 04h as an empty NDEF message and does not read it.
 *
 * The WRITEs, each of a whole block; every byte of a block that is not
 * being set is sent with the value the tag returned for it during this
 * call (BLEN bytes, T5T Req 20.5):
 * a. First pass, in ascending block order, once each: every block that
 *    holds any of t + 1 to e, or e + 1 when the Terminator is written. Byte
 *    t + 1 is set to 00h (T5T Req 42 symbol 4), t + 2 and t + 3 (Lf = 3) to
 *    their final values, the message bytes and the Terminator to theirs.
 * b. Final pass: the block that holds t + 1, with t + 1 set to its final
 *    value (@p len, or NFCS_T5T_LEN_3BYTE) and every other byte as sent in
 *    the first pass. It is the last WRITE (T5T Req 42 symbol 6).
 * CHOSEN: T5T Req 42 lists the Terminator (symbol 7) after the length
 * update (symbol 6); the example of T5T Appendix C.3 (Tables 46, 49 and 51:
 * block 1 with length 00h and the first message bytes, blocks 2 to 0Bh with
 * the rest and the Terminator, block 1 again with length 28h) is followed,
 * so that the tag reads as holding no message (length 00h) until the last
 * WRITE is accepted and as holding @p msg after it. CHOSEN: the bytes
 * t + 2 and t + 3 of a 3-byte L field are set in the first pass, while the
 * length byte t + 1 is 00h and the TLV reads as empty, so that the final
 * pass is one WRITE, as T5T Req 42 symbol 6 has it, even when the L field
 * crosses a block boundary.
 *
 * Thread only; blocks for at most NFCS_T5T_WRITE_MAX_READS(b) READs and
 * NFCS_T5T_WRITE_MAX_WRITES(b) WRITEs.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param uid The tag's UID, as for nfcs_t5t_detect().
 * @param msg The message. Borrowed for the call. Its content is not
 *            judged.
 * @param len Its length in bytes, at least 1.
 *
 * @retval 0         The tag holds @p msg as described above.
 * @retval -EINVAL   @p fn, @p uid or @p msg is NULL, @p len is 0, or
 *                   @p uid's byte 8 is not NFCS_T5T_UID_MSB. Nothing was
 *                   sent.
 * @retval -ENOENT   The tag holds no NDEF data: not an NDEF tag, or read
 *                   access is not granted. Nothing was written.
 * @retval -ENOTSUP  The major mapping version is not 1, or the tag needs
 *                   the Special Frame. Nothing was written.
 * @retval -EPROTO   As for nfcs_t5t_detect(), for every READ of the call;
 *                   or a WRITE answer was malformed
 *                   (nfcs_t5t_resp_check()).
 * @retval -EACCES   Write access is not granted (nothing was written), or
 *                   the tag refused a WRITE (error flag). When that was the
 *                   first WRITE and its error code one of those listed
 *                   below, nothing was written.
 * @retval -ENOSPC   The message does not fit. Nothing was written.
 * @retval <0        Any other error of the exchange, unchanged.
 *
 * After an error before the first WRITE, nothing was written. After the
 * tag's refusal of the first WRITE with error code 01h, 02h, 03h, 10h, 12h
 * or 15h nothing was written either (ASSUMED: T5T Table 18 names for these
 * a command or option the tag does not carry out, a block that does not
 * exist, or one that is locked or protected; T5T does not say in so many
 * words that the block is unchanged). After an error that follows the first
 * accepted WRITE, or any other error of the first WRITE (the tag may have
 * carried it out), the old message may be gone and the tag reads as holding
 * no message (byte t + 1 is 00h), unless the failed exchange was the last
 * WRITE and the tag carried it out without its answer arriving. Except:
 * after a refusal with any other error code (13h, "not successfully
 * programmed", which says the tag tried; 0Fh, no information; a code T5T
 * Table 18 does not list), the block of that WRITE may hold anything. For
 * the first and the last WRITE that is the block of t + 1, so the NDEF
 * Message TLV may then read as anything; when that block is block 0, the CC
 * may be changed too.
 */
int nfcs_t5t_write_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t uid[NFCS_T5T_UID_LEN],
			const uint8_t *msg, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TAG_T5T_H_ */
