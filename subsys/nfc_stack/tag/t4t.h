/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 2, 3, 4.2, 4.2.1,
 *          4.2.2, 5.1, 5.1.1, 5.1.2, 5.1.2.1 to 5.1.2.3, 5.2, 5.3, 5.4, 5.4.1 to 5.4.3, 5.5.1 to
 *          5.5.8, 5.6, Tables 3 to 6, 8 to 30 and Appendices C, E and F; NFC Forum Digital
 *          Protocol 2.3 (2021-08-03) sections 14.8.1 and 16.3.2, Reqs 14.6.2.23, 16.2.5.2
 *          and 16.3.2.1, Table 114 (the exchange timeout)
 */

/**
 * @file
 * @brief NDEF detection, read and write on an NFC Forum Type 4 tag.
 *
 * Internal to the stack. The core calls nfcs_t4t_ndef_len(),
 * nfcs_t4t_read_ndef(), nfcs_t4t_read_ndef_range() and nfcs_t4t_write_ndef()
 * when the active target's protocol is NFCS_PROTO_ISO_DEP. The layer reaches
 * the tag only through an nfcs_exchange_fn and its context, keeps nothing
 * between calls, and runs the NDEF detection procedure (T4TOP section 5.5.1,
 * RQ_T4T_NDA_014) at the start of every call (CHOSEN for the length and
 * range calls too: nothing found by one call is used by the next,
 * include/nfc_stack/rw.h, "The length of the message, and a part of it").
 *
 * Scope. A reader and writer of mapping version 2.x under T4TOP 3.0: the
 * NDEF Tag Application named NFCS_T4T_APP_NAME and a Capability Container
 * (CC) whose major version is NFCS_T4T_MAJOR, any minor version (T4TOP
 * section 5.1.1; Table 5 cases 1 and 2). In the terms of Table 5 the
 * layer's NFCDevVNo is 2.0. Limits under T4TOP 3.0:
 * - Mapping version 3.x is not implemented: no Extended NDEF File Control
 *   TLV (section 5.1.2.3, RQ_T4T_NDA_019_1), no Extended NDEF file and so
 *   no ENLEN (section 5.3, Table 9), no ReadBinary or UpdateBinary with an
 *   offset data object (Tables 18, 19, 26, 27; RQ_T4T_NDA_045_1 and
 *   RQ_T4T_NDA_060_1 allow them only with an Extended NDEF File Control
 *   TLV). A CC of major version 3 is -ENOTSUP, as Table 5 case 3 prescribes
 *   for a reader whose major version is the lower one: it SHALL reject the
 *   tag.
 * - KNOWN DEPARTURE from RQ_T4T_CSE_003 (section 4.2.1), which asks for
 *   extended length fields as well as short ones: only short length fields
 *   are sent, a one-byte Lc and a one-byte Le. A tag whose MLe and MLc are
 *   at most 255 is not affected: Tables 17 and 25 have short fields used
 *   then. With a larger MLe a reader with extended fields reaches more of
 *   the NDEF file, up to all of it; this layer reaches the messages of the
 *   next point only.
 * - CHOSEN: the message is read and written in pieces of at most
 *   NFCS_T4T_PIECE_MAX (255) bytes, the most a short Lc carries (section
 *   4.2.1; a short Le of 00h would ask for 256, which is not used, so that
 *   one bound serves both commands). With offsets up to NFCS_T4T_OFFSET_MAX
 *   (Tables 17, 25) the longest message is then 32895 bytes; a longer one
 *   is -ENOTSUP (nfcs_t4t_pieces()).
 * Mapping version 1.0 (T4TOP section 5.6, Appendix F) is not handled either:
 * a tag that has only the 1.0 application fails the select of the
 * application above and is reported as holding no NDEF message (-ENOENT);
 * the 1.0 select, which section 5.5.1 item 2 asks only of a reader that
 * implements 1.0, is never sent.
 * CHOSEN, within the document: only the first NFCS_T4T_CC_READ_LEN bytes of
 * the CC file are ever read. The TLV blocks from CC offset 000Fh on
 * (Proprietary File Control TLVs, and any further TLV of any type) are never
 * read, so they are skipped without being seen, whatever CCLEN says. T4TOP
 * section 5.1.2.2 says the reader SHALL be able to read and process the TLV
 * blocks (and MAY ignore a Proprietary File Control TLV's data),
 * RQ_T4T_NDA_003 and RQ_T4T_NDA_004 (section 5.1.2) that it SHALL implement
 * both length field formats, and RQ_T4T_NDA_005 that it SHALL jump over a
 * TLV whose tag field value is reserved; section 5.5.4 says it MAY read the
 * CC file after offset 000Fh. The layer takes that MAY not to: nothing after
 * 000Fh is needed to detect, read or write the NDEF file, which the NDEF
 * File Control TLV at 0007h names (RQ_T4T_NDA_002, RQ_T4T_NDA_002_1,
 * section 5.5.1), and the CC read procedure reads CCLEN and the fields up
 * to the end of that TLV only (section 5.5.4 items 1 and 2). The layer
 * never makes a tag read-only and never changes an access condition (T4TOP
 * section 4.2, second NOTE: not covered by the document; section 5.5.8 NOTE
 * says what a reader would have to change).
 *
 * A tag in no valid state (T4TOP section 5.4, RQ_T4T_NDA_010). Its code says
 * what the reader found. No NDEF Tag Application of mapping 2.x: not an NDEF
 * tag, -ENOENT. An NDEF file whose read access is not 00h: no NDEF data the
 * reader may read, -ENOENT, for a write too, as for a Type 2 tag whose read
 * access is not granted. Here the layer follows the normative text of T4TOP
 * 3.0, where a note says otherwise: section 5.5.1 item 6, RQ_T4T_NDA_052
 * item 2 and RQ_T4T_NDA_058 item 1 (a write starts with detection) require
 * read access 00h, and every valid state does too (RQ_T4T_NDA_011 to
 * RQ_T4T_NDA_013), whereas the second NOTE of section 5.1.2.1 says an RFU
 * or proprietary read access is not an invalid state and that writing is to
 * be possible when write access is 00h. An application that is there but
 * whose CC file or NDEF file is missing (its select refused), cannot be read
 * (a ReadBinary refused) or is malformed (a field or NLEN out of range): a
 * broken tag, -EPROTO, as a broken memory structure is for a Type 2 tag. A
 * mapping major version other than 2 is -ENOTSUP (T4TOP Table 5, and Scope
 * above).
 *
 * Terms used below.
 * - SW: the status word, the last NFCS_T4T_SW_LEN bytes of an answer, SW1
 *   first, read as SW1 x 256 + SW2 (T4TOP section 4.2.2, Table 3).
 * - MLe, MLc, file identifier (FID), maximum NDEF file size (S), read access
 *   and write access: the CC fields of struct nfcs_t4t_cc.
 * - NLEN: the 2-byte length at offset 0 of the NDEF file, most significant
 *   byte first (T4TOP Table 8, section 2).
 * - Piece size: pr = MIN(MLe, NFCS_T4T_PIECE_MAX) for ReadBinary of the
 *   message, pw = MIN(MLc, NFCS_T4T_PIECE_MAX) for UpdateBinary of the
 *   message. T4TOP Table 17 bounds the data of one ReadBinary by MLe. That
 *   MLc bounds the data of one UpdateBinary rests on MLc's definition in
 *   Table 4 alone; Table 25 does not restate it. NFCS_T4T_PIECE_MAX is
 *   CHOSEN (Scope). The document says only "one or more" commands (sections
 *   5.5.6, 5.5.7).
 * - The pieces of an n-byte message with piece size p, n >= 1: piece k, for
 *   k = 0 to K with K = (n - 1) / p (integer division), covers message bytes
 *   k x p to MIN((k + 1) x p, n) - 1, at NDEF file offset 2 + k x p, and has
 *   MIN(p, n - k x p) bytes. The pieces are sent in ascending k, each once.
 *   The message cannot be addressed when the offset of piece K, 2 + K x p,
 *   exceeds NFCS_T4T_OFFSET_MAX (T4TOP Tables 17, 25); see nfcs_t4t_pieces().
 *
 * Commands, byte by byte (CLA NFCS_T4T_CLA in all of them, T4TOP
 * RQ_T4T_CSE_004; hex bytes in the order sent):
 * - SELECT APP, NFCS_T4T_SELECT_APP_LEN bytes (T4TOP Table 10, Appendix E.1):
 *   00 A4 04 00 07 D2 76 00 00 85 01 01 00.
 * - SELECT FILE fid, NFCS_T4T_SELECT_FILE_LEN bytes (T4TOP Tables 13, 21,
 *   Appendix E.1): 00 A4 00 0C 02 fid_hi fid_lo. The CC select is SELECT
 *   FILE E103h. P2 is NFCS_T4T_P2_FILE (0Ch) for both file selects: T4TOP
 *   Tables 13, 14, 21 and Appendix E.1 print 0Ch, Table 22 prints 00h for the
 *   NDEF select; 0Ch is followed. A tag that takes only 00h fails the NDEF
 *   select with -EPROTO; no second select with 00h is sent.
 * - READ off le, NFCS_T4T_READ_CMD_LEN bytes (T4TOP Tables 16, 17):
 *   00 B0 off_hi off_lo le, with off <= NFCS_T4T_OFFSET_MAX, 1 <= le <= FFh
 *   (a short Le, section 4.2.1). No Lc and no data (RQ_T4T_NDA_043,
 *   RQ_T4T_NDA_044).
 * - UPDATE off data[lc], NFCS_T4T_UPDATE_HDR_LEN + lc bytes (T4TOP Tables 24,
 *   25): 00 D6 off_hi off_lo lc data[0] .. data[lc - 1], with off <=
 *   NFCS_T4T_OFFSET_MAX, 1 <= lc <= FFh (a short Lc, section 4.2.1,
 *   RQ_T4T_CSE_007). No Le (RQ_T4T_NDA_060).
 * Only SELECT APP has both Lc and Le, both short (RQ_T4T_V2.1_CSE_001: one
 * coding within one command). The select commands carry no Le except SELECT
 * APP (Table 10: Le 00h; RQ_T4T_NDA_038 and RQ_T4T_NDA_049: no Le on the file
 * selects).
 *
 * Exchanges. Every command is one struct nfcs_xfer with flags 0 and a
 * timeout of NFCS_T4T_XFER_TIMEOUT_MS; tx is the whole command above. The
 * exchange function must take commands of up to NFCS_T4T_BUF_LEN bytes, the
 * longest UpdateBinary: rw.c returns -ENOTSUP for an ISO-DEP target whose
 * max_xfer is smaller before this layer is called. rx and rx_cap are, per
 * command:
 * - SELECT APP and SELECT FILE: rx_cap NFCS_T4T_SELECT_RX_CAP. Any bytes
 *   before the SW (file control information) are ignored (T4TOP
 *   RQ_T4T_NDA_017, RQ_T4T_NDA_035 to _037, RQ_T4T_NDA_046 to _048).
 * - READ off le: rx_cap le + NFCS_T4T_SW_LEN.
 * - UPDATE: rx_cap NFCS_T4T_SW_LEN.
 * How an exchange's result becomes the layer's result is nfcs_t4t_resp_check(),
 * applied to every exchange, the first failing one ending the call:
 * - The exchange returned an error: returned unchanged, except -EMSGSIZE from
 *   SELECT APP, SELECT FILE or READ, which is returned as -EPROTO (their
 *   commands are at most 13 bytes, which every exchange function this layer
 *   may be given takes, so it is an answer longer than rx_cap; and -EMSGSIZE
 *   from nfcs_t4t_read_ndef() means the caller's buffer is too small; the
 *   Type 2 layer maps a READ's -EMSGSIZE the same way). -EMSGSIZE from UPDATE
 *   (the answer is longer than 2 bytes; through rw.c the command always fits)
 *   and -EPROTO from any command are returned unchanged: the tag refuses a
 *   command through its SW, not through the exchange, so the Type 2 layer's
 *   -EPROTO to -EACCES mapping for a WRITE has no counterpart here.
 * - The exchange returned 0 with rx_last_bits not 0 or rx_len below
 *   NFCS_T4T_SW_LEN: -EPROTO, for every command (T4TOP section 4.2.2: SW1
 *   and SW2 are mandatory).
 * - SW not NFCS_T4T_SW_OK (T4TOP Tables 12, 15, 20, 23, 28 name only 9000h as
 *   success; any other SW, 6A82h included, is a failure): SELECT APP
 *   -ENOENT; SELECT FILE -EPROTO; READ -EPROTO; UPDATE -EACCES. ASSUMED, not
 *   stated by T4TOP: a refused UpdateBinary wrote nothing. The document says
 *   nothing of what a tag does on a refused command (it points to ISO/IEC
 *   7816-4 for status words, Table 28 NOTE), and every "unchanged" said of a
 *   refused UpdateBinary below rests on this assumption.
 * - READ answered with SW 9000h and rx_len not le + NFCS_T4T_SW_LEN (fewer
 *   bytes than asked for): -EPROTO. A longer answer cannot arrive with 0
 *   (rx_cap), see -EMSGSIZE above. CHOSEN, stricter than T4TOP section
 *   4.2.2 NOTE, which lets an answer hold fewer bytes than Le at the end of
 *   a file: the layer never asks for a byte past NLEN + 2, which detection
 *   has checked against the maximum NDEF file size, so a short answer means
 *   a file smaller than its CC states.
 * - UPDATE answered with SW 9000h: rx_len is then exactly 2 (rx_cap).
 *
 * Run context. Thread only, never from an interrupt, for every function
 * here. The procedures block for their exchanges, one after another, and for
 * nothing else; the pure helpers do not block. With n the message length:
 * - detection: NFCS_T4T_DETECT_XFERS exchanges;
 * - length: NFCS_T4T_DETECT_XFERS exchanges;
 * - read: NFCS_T4T_READ_XFERS(n, MLe) exchanges, at most
 *   NFCS_T4T_DETECT_XFERS + 2185 = 2190 (MLe 15, n = 32775);
 * - range read of m bytes: NFCS_T4T_READ_XFERS(m, MLe) exchanges, the same
 *   bound of 2190 (the pieces of a range start at or below
 *   NFCS_T4T_OFFSET_MAX, so there are at most 2185 of 15 bytes);
 * - write: NFCS_T4T_WRITE_XFERS(n, MLc) exchanges, at most
 *   NFCS_T4T_DETECT_XFERS + 2 + 16383 = 16390 (MLc 2, n = 32766).
 * Each exchange is given NFCS_T4T_XFER_TIMEOUT_MS; how long one lasts in all
 * is bounded by the exchange function, not by this layer.
 *
 * Memory. The layer has no mutable static state. A call keeps on the calling
 * thread's stack, besides what the exchange function uses: one struct
 * nfcs_t4t_tag, one struct nfcs_xfer, one buffer of NFCS_T4T_BUF_LEN bytes
 * (the answer of every select and READ, and the command of every UPDATE) and
 * one of NFCS_T4T_SELECT_APP_LEN bytes (the command of every select and READ,
 * and the answer of every UPDATE). The two buffers are declared once per call
 * and lent to every step, so no more than NFCS_T4T_BUF_LEN +
 * NFCS_T4T_SELECT_APP_LEN = 273 bytes of buffers are live at any time; with
 * struct nfcs_t4t_tag (16 bytes) and struct nfcs_xfer (36 bytes) that is 325
 * bytes as measured on native_sim, before locals, frame overhead and logging. The 260
 * bytes stay on the stack rather than in a caller-supplied buffer: rw.c has
 * no buffer of its own to lend without a change to struct nfcs_stack, and a
 * smaller piece would only multiply the exchanges. The pure helpers use no
 * buffer of their own. The caller's buffers are borrowed for the call.
 *
 * Logging. Log module nfc_stack_t4t (Kconfig NFC_STACK_TAG_T4T). A debug line
 * gives the cause of every error return; every command and answer is dumped
 * at debug level.
 */

#ifndef NFC_STACK_TAG_T4T_H_
#define NFC_STACK_TAG_T4T_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** CLA of every command: no secure messaging. T4TOP RQ_T4T_CSE_004. */
#define NFCS_T4T_CLA 0x00U

/** INS of Select. T4TOP Tables 10, 13, 21. */
#define NFCS_T4T_INS_SELECT 0xA4U

/** INS of ReadBinary. T4TOP Table 16. */
#define NFCS_T4T_INS_READ 0xB0U

/** INS of UpdateBinary (NDEF Update). T4TOP Table 24. */
#define NFCS_T4T_INS_UPDATE 0xD6U

/** P1 of the application select: select by name. T4TOP Table 11. */
#define NFCS_T4T_P1_BY_NAME 0x04U

/** P2 of the application select: first or only occurrence. T4TOP Table 11. */
#define NFCS_T4T_P2_APP 0x00U

/** P1 of the file selects: select by file identifier. T4TOP Tables 14, 22. */
#define NFCS_T4T_P1_BY_FID 0x00U

/**
 * P2 of the CC select and of the NDEF select. T4TOP Tables 13, 14, 21 and
 * Appendix E.1; Table 22 prints 00h for the NDEF select, which is not
 * followed (see the file description).
 */
#define NFCS_T4T_P2_FILE 0x0CU

/** Length of the NDEF Tag Application name. T4TOP Table 10 (Lc 07h). */
#define NFCS_T4T_APP_NAME_LEN 7U

/**
 * NDEF Tag Application name, D2760000850101h, as an array initializer, first
 * byte first. T4TOP Table 10; Figures 3 and 4 give the same name for mapping
 * versions 2.0 and 3.0.
 */
#define NFCS_T4T_APP_NAME {0xD2U, 0x76U, 0x00U, 0x00U, 0x85U, 0x01U, 0x01U}

/** Le of the application select: response data may be present. T4TOP Tables 10, 11. */
#define NFCS_T4T_LE_APP 0x00U

/** Lc of a file select: a 2-byte file identifier. T4TOP Tables 13, 14, 21, 22. */
#define NFCS_T4T_LC_FID 0x02U

/** Bytes of the application select: CLA INS P1 P2 Lc, the name, Le. T4TOP Table 10. */
#define NFCS_T4T_SELECT_APP_LEN 13U

/** Bytes of a file select: CLA INS P1 P2 Lc and the identifier. T4TOP Tables 13, 21. */
#define NFCS_T4T_SELECT_FILE_LEN 7U

/** Bytes of a ReadBinary: CLA INS P1 P2 and a short Le. T4TOP Table 16, section 4.2.1. */
#define NFCS_T4T_READ_CMD_LEN 5U

/**
 * Bytes of an UpdateBinary before its data: CLA INS P1 P2 and a short Lc.
 * T4TOP Table 24, section 4.2.1.
 */
#define NFCS_T4T_UPDATE_HDR_LEN 5U

/** Bytes of the status word that ends every answer. T4TOP section 4.2.2, Table 3. */
#define NFCS_T4T_SW_LEN 2U

/** SW "command completed". T4TOP Tables 12, 15, 20, 23, 28. */
#define NFCS_T4T_SW_OK 0x9000U

/** File identifier of the CC file. T4TOP RQ_T4T_NDA_001, Table 13. */
#define NFCS_T4T_CC_FID 0xE103U

/**
 * Bytes of the CC file read by detection, from offset 0: CCLEN, Mapping
 * Version, MLe, MLc and the NDEF File Control TLV of a mapping 2.x CC (T4TOP
 * section 5.5.4 items 1 and 2, Table 4). CHOSEN: items 1 and 2 are made as
 * one ReadBinary of these 15 bytes, as the NOTE under Table 17 describes the
 * first read of the CC (short Le, MLe not yet known).
 */
#define NFCS_T4T_CC_READ_LEN 15U

/** CC offsets of CCLEN, Mapping Version, MLe, MLc and the NDEF File Control TLV. T4TOP Table 4. */
#define NFCS_T4T_CC_CCLEN   0U
#define NFCS_T4T_CC_VERSION 2U
#define NFCS_T4T_CC_MLE     3U
#define NFCS_T4T_CC_MLC     5U
#define NFCS_T4T_CC_TLV     7U

/**
 * CC offsets of the NDEF File Control TLV's L field and of its value fields:
 * file identifier, maximum NDEF file size, read access, write access. The
 * TLV starts at 0007h and has 8 bytes (T4TOP Table 4), a 1-byte T and a
 * 1-byte L before its value (sections 5.1.2 and 5.1.2.1).
 * INFERRED, not printed by T4TOP: Table 4 gives no offset inside the TLV.
 * The value fields' order, and so offsets 9, 11, 13 and 14, follow from the
 * order of the bullets of section 5.1.2.1 that encode the value and agree
 * with the bytes of Table 29 and Appendix E.1 (E104h, 0032h, 00h, 00h). The
 * sentence of section 5.1.2.1 that introduces the value lists its fields in
 * another order (size, read access, write access, identifier); that order is
 * not followed.
 */
#define NFCS_T4T_CC_TLV_LEN   8U
#define NFCS_T4T_CC_FID_OFF   9U
#define NFCS_T4T_CC_SIZE_OFF  11U
#define NFCS_T4T_CC_READ_OFF  13U
#define NFCS_T4T_CC_WRITE_OFF 14U

/** Valid CCLEN range. T4TOP Table 4 (CCLEN); section 5.5.4 item 3 for mapping 2.0. */
#define NFCS_T4T_CCLEN_MIN 0x000FU
#define NFCS_T4T_CCLEN_MAX 0xFFFEU

/** Major mapping version handled; Mapping Version bits 7..4. T4TOP section 5.1.1, Table 5. */
#define NFCS_T4T_MAJOR 2U

/** Lowest valid MLe; every 16-bit value from it up is valid. T4TOP Table 4 (MLe). */
#define NFCS_T4T_MLE_MIN 0x000FU

/** Lowest valid MLc; every 16-bit value from it up is valid. T4TOP Table 4 (MLc). */
#define NFCS_T4T_MLC_MIN 0x0001U

/**
 * CHOSEN, not from a document: lowest MLc nfcs_t4t_write_ndef() writes
 * with. Each NLEN update is one UpdateBinary of the 2 NLEN bytes (T4TOP
 * section 5.5.7, update procedure items 2 and 4); with MLc 1 it would take
 * two commands and the tag would show a length made of one old and one new
 * byte in between.
 */
#define NFCS_T4T_MLC_WRITE_MIN 2U

/** T and L of the NDEF File Control TLV. T4TOP Table 6, section 5.1.2.1. */
#define NFCS_T4T_TLV_NDEF_CTRL     0x04U
#define NFCS_T4T_TLV_NDEF_CTRL_LEN 0x06U

/** Valid maximum NDEF file size range. T4TOP section 5.1.2.1 (Maximum NDEF file size). */
#define NFCS_T4T_FILE_SIZE_MIN 0x0005U
#define NFCS_T4T_FILE_SIZE_MAX 0xFFFEU

/** Read or write access granted without any security. T4TOP section 5.1.2.1. */
#define NFCS_T4T_ACCESS_FREE 0x00U

/** Bytes of NLEN, and NDEF file offset of the message. T4TOP Table 8. */
#define NFCS_T4T_NLEN_LEN   2U
#define NFCS_T4T_MSG_OFFSET 2U

/**
 * Highest file offset of ReadBinary and UpdateBinary without an offset data
 * object. T4TOP Tables 17, 25.
 */
#define NFCS_T4T_OFFSET_MAX 0x7FFFU

/**
 * CHOSEN: most data bytes of one ReadBinary (Le) or UpdateBinary (Lc), the
 * most a short Lc carries (T4TOP section 4.2.1, RQ_T4T_CSE_007). Extended
 * length fields are not sent, a KNOWN DEPARTURE from RQ_T4T_CSE_003 (see
 * the file description, "Scope").
 */
#define NFCS_T4T_PIECE_MAX 255U

/** Bytes of the work buffer: the longest UpdateBinary. T4TOP Tables 24, 25. */
#define NFCS_T4T_BUF_LEN (NFCS_T4T_UPDATE_HDR_LEN + NFCS_T4T_PIECE_MAX)

/**
 * rx_cap of every select: 256 bytes and the SW. 256 is the most a short Le
 * of 00h asks for (T4TOP section 4.2.1), the Le of the application select
 * (Table 10). T4TOP gives neither the format nor the length of file control
 * information (Table 12, RQ_T4T_NDA_017). The file selects carry no Le
 * (RQ_T4T_NDA_038, RQ_T4T_NDA_049) and may still return file control
 * information (sections 5.5.3, 5.5.5); CHOSEN: they are given the same cap.
 * A longer answer is -EPROTO.
 */
#define NFCS_T4T_SELECT_RX_CAP 258U

/**
 * CHOSEN, not from a document: timeout of every exchange, in milliseconds.
 * T4TOP gives no time per command (section 3 leaves ISO-DEP to NFC Forum
 * Digital Protocol, RQ_T4T_FTH_001, RQ_T4T_FTH_002) and no write time. The
 * exchange function counts this as the budget for the whole answer, including the
 * extra time a tag asks for while it writes (xfer.h). Checked against the
 * digital backend's ISO-DEP (digital_isodep.h):
 * - 5000 ms is longer than the longest frame waiting time, FWT for FWI 14,
 *   4096 x 2^14 fc = 4.95 s (Digital 2.3 section 14.8.1, Req 14.6.2.23,
 *   Table 114), so a card that answers within its own FWT is never cut.
 * - A waiting-time extension the card asks for before the budget ends is
 *   answered and waited for in full: the backend never cuts a wait it has
 *   begun (Digital 2.3 section 16.3.2, Req 16.3.2.1).
 * - After the budget ended, the first S(WTX) request the card sends after
 *   each I-block or R-block of the reader is still answered and waited for
 *   (Digital 2.3 Req 16.2.5.2). A request that follows the reader's own
 *   S(WTX) response is not answered then: the call returns -ETIMEDOUT and the
 *   ISO-DEP session is over. Cutting an UpdateBinary short this way can
 *   leave NLEN at 0000h.
 * So one command runs at most one block wait and one extended wait past the
 * budget, about 15.2 s in all (digital_isodep.h, Bound; the arithmetic is in
 * rw.h).
 */
#define NFCS_T4T_XFER_TIMEOUT_MS 5000U

/**
 * Exchanges of detection: two selects, a READ, a select, a READ. T4TOP section 5.5.1.
 * Its users are the tests, which check the code and the bound in rw.h against it.
 */
#define NFCS_T4T_DETECT_XFERS 5U

/**
 * Pieces of an @p n byte message, n >= 1, with data limit @p ml (MLe or MLc).
 * Its users are the tests, which check the code and the bound in rw.h against it.
 */
#define NFCS_T4T_PIECES(n, ml) DIV_ROUND_UP((n), MIN((ml), NFCS_T4T_PIECE_MAX))

/**
 * Exchanges of nfcs_t4t_read_ndef() for an @p n byte message (0 for none) and MLe @p mle.
 * Its users are the tests, which check the code and the bound in rw.h against it.
 */
#define NFCS_T4T_READ_XFERS(n, mle) (NFCS_T4T_DETECT_XFERS + NFCS_T4T_PIECES(n, mle))

/**
 * Exchanges of nfcs_t4t_write_ndef() for an @p n byte message and MLc @p mlc.
 * Its users are the tests, which check the code and the bound in rw.h against it.
 */
#define NFCS_T4T_WRITE_XFERS(n, mlc) (NFCS_T4T_DETECT_XFERS + 2U + NFCS_T4T_PIECES(n, mlc))

/** The command an answer belongs to, for nfcs_t4t_resp_check(). */
enum nfcs_t4t_cmd {
	/** The NDEF Tag Application select. */
	NFCS_T4T_CMD_SELECT_APP,
	/** The CC select or the NDEF select. */
	NFCS_T4T_CMD_SELECT_FILE,
	/** A ReadBinary. */
	NFCS_T4T_CMD_READ,
	/** An UpdateBinary. */
	NFCS_T4T_CMD_UPDATE,
};

/**
 * @brief The fields of the first NFCS_T4T_CC_READ_LEN bytes of a CC file.
 *
 * Multi-byte fields are read most significant byte first (T4TOP section 2).
 * The offsets of fid, max_size, read_access and write_access are INFERRED
 * (see NFCS_T4T_CC_FID_OFF).
 */
struct nfcs_t4t_cc {
	/** CCLEN, CC offset 0000h. */
	uint16_t cclen;
	/** MLe, CC offset 0003h: most data bytes one ReadBinary returns. */
	uint16_t mle;
	/** MLc, CC offset 0005h: most data bytes one UpdateBinary takes. */
	uint16_t mlc;
	/** File identifier of the NDEF file, CC offset 0009h. */
	uint16_t fid;
	/** Maximum NDEF file size in bytes, NLEN included, CC offset 000Bh. */
	uint16_t max_size;
	/** Mapping Version byte, CC offset 0002h: major in bits 7..4, minor in 3..0. */
	uint8_t version;
	/** NDEF file read access condition, CC offset 000Dh. */
	uint8_t read_access;
	/** NDEF file write access condition, CC offset 000Eh. */
	uint8_t write_access;
};

/**
 * @brief What NDEF detection found on a tag.
 *
 * Lives on the caller's stack for one call. The fields are valid after
 * nfcs_t4t_detect() returned 0; after any other return they are undefined.
 */
struct nfcs_t4t_tag {
	/** The CC, as nfcs_t4t_cc_parse() decoded it. */
	struct nfcs_t4t_cc cc;
	/** NLEN as read; 0 for an empty NDEF file (INITIALIZED, T4TOP RQ_T4T_NDA_011). */
	uint16_t nlen;
};

/**
 * @brief Decode and check the first NFCS_T4T_CC_READ_LEN bytes of a CC file.
 *
 * Pure. Fills @p out from @p cc at the offsets of struct nfcs_t4t_cc, then
 * checks, in this order, the first failure ending the call:
 * 1. CCLEN within NFCS_T4T_CCLEN_MIN to NFCS_T4T_CCLEN_MAX, else -EPROTO
 *    (T4TOP Table 4; section 5.5.4 item 3).
 * 2. Mapping Version bits 7..4 equal to NFCS_T4T_MAJOR, else -ENOTSUP (T4TOP
 *    Table 5: case 3 for a higher major, mapping 3.x included, see the file
 *    description, "Scope"; case 4 without 1.0 support for a lower one). Bits
 *    3..0 are not examined.
 * 3. MLe at least NFCS_T4T_MLE_MIN, else -EPROTO (T4TOP Table 4).
 * 4. MLc at least NFCS_T4T_MLC_MIN, else -EPROTO (T4TOP Table 4).
 * 5. CC byte 0007h NFCS_T4T_TLV_NDEF_CTRL and byte 0008h
 *    NFCS_T4T_TLV_NDEF_CTRL_LEN, else -EPROTO (T4TOP RQ_T4T_NDA_002_1,
 *    RQ_T4T_NDA_006, section 5.1.2.1). A three-byte L field (FFh) is not
 *    accepted there.
 * 6. File identifier not one of 0000h, E102h, E103h, 3F00h, 3FFFh and FFFFh,
 *    else -EPROTO; every other value is valid. T4TOP section 5.1.2.1 prints
 *    valid ranges that are inconsistent (E104h to 3EFFh is empty, and 0001h
 *    to E101h and 4000h to FFFEh contain the reserved 3F00h, 3FFFh, E102h
 *    and E103h) beside a list of the reserved values (0000h, E102h, E103h,
 *    3F00h, 3FFFh) and the RFU FFFFh; the list is followed.
 * 7. Maximum NDEF file size within NFCS_T4T_FILE_SIZE_MIN to
 *    NFCS_T4T_FILE_SIZE_MAX, else -EPROTO (T4TOP section 5.1.2.1). Any size
 *    in that range is accepted, also one whose last bytes lie beyond what
 *    the layer can address; nfcs_t4t_pieces() refuses a message that cannot
 *    be reached.
 * The access bytes are not judged here: every value of both is defined
 * (T4TOP section 5.1.2.1). nfcs_t4t_detect() judges read access,
 * nfcs_t4t_write_ndef() write access.
 *
 * Example (T4TOP Table 29, Appendix E.1): 00 0F 20 00 3B 00 34 04 06 E1 04
 * 00 32 00 00 gives cclen 15, version 20h, mle 59, mlc 52, fid E104h,
 * max_size 50, read and write access 00h, and 0. MLe is 003Bh = 59: Table 29
 * prints "49 bytes" beside 003Bh, Appendix E.1 prints 59; the value 003Bh,
 * and so 59, is followed.
 *
 * Thread only (it logs the cause of an error at debug level); does not
 * block.
 *
 * @param cc  The NFCS_T4T_CC_READ_LEN bytes, CC offset 0000h first.
 * @param out Where to store the fields. Written in full whenever both
 *            pointers are valid, whatever the result.
 *
 * @retval 0        @p out holds a CC this layer can use.
 * @retval -EINVAL  A pointer is NULL.
 * @retval -ENOTSUP The major mapping version is not NFCS_T4T_MAJOR.
 * @retval -EPROTO  A field breaks T4TOP as listed above.
 */
int nfcs_t4t_cc_parse(const uint8_t cc[NFCS_T4T_CC_READ_LEN], struct nfcs_t4t_cc *out);

/**
 * @brief Build the NDEF Tag Application select.
 *
 * Pure. Writes the NFCS_T4T_SELECT_APP_LEN bytes 00 A4 04 00 07 D2 76 00 00
 * 85 01 01 00 (T4TOP Table 10, Appendix E.1).
 *
 * Thread only; does not block.
 *
 * @param cmd Where to write the command; NFCS_T4T_SELECT_APP_LEN bytes.
 *
 * @retval NFCS_T4T_SELECT_APP_LEN The command is in @p cmd.
 * @retval -EINVAL                 @p cmd is NULL.
 */
int nfcs_t4t_build_select_app(uint8_t cmd[NFCS_T4T_SELECT_APP_LEN]);

/**
 * @brief Build a select of an elementary file by its identifier.
 *
 * Pure. Writes the NFCS_T4T_SELECT_FILE_LEN bytes 00 A4 00 0C 02 fid_hi
 * fid_lo (T4TOP Tables 13, 21, Appendix E.1; P2 as NFCS_T4T_P2_FILE). @p fid
 * is not judged: detection only passes NFCS_T4T_CC_FID or a checked NDEF file
 * identifier.
 *
 * Example: fid E104h gives 00 A4 00 0C 02 E1 04 (T4TOP Appendix E.1).
 *
 * Thread only; does not block.
 *
 * @param cmd Where to write the command; NFCS_T4T_SELECT_FILE_LEN bytes.
 * @param fid The file identifier.
 *
 * @retval NFCS_T4T_SELECT_FILE_LEN The command is in @p cmd.
 * @retval -EINVAL                  @p cmd is NULL.
 */
int nfcs_t4t_build_select_file(uint8_t cmd[NFCS_T4T_SELECT_FILE_LEN], uint16_t fid);

/**
 * @brief Build a ReadBinary.
 *
 * Pure. Writes the NFCS_T4T_READ_CMD_LEN bytes 00 B0 off_hi off_lo le
 * (T4TOP Tables 16, 17; a short Le, section 4.2.1).
 *
 * Example: offset 0, le 0Fh gives 00 B0 00 00 0F (T4TOP Appendix E.1).
 *
 * Thread only; does not block.
 *
 * @param cmd    Where to write the command; NFCS_T4T_READ_CMD_LEN bytes.
 * @param offset File offset of the first byte, at most NFCS_T4T_OFFSET_MAX.
 * @param le     Bytes to read, 1 to NFCS_T4T_PIECE_MAX.
 *
 * @retval NFCS_T4T_READ_CMD_LEN The command is in @p cmd.
 * @retval -EINVAL               @p cmd is NULL, @p offset is above
 *                               NFCS_T4T_OFFSET_MAX, or @p le is 0.
 *                               Nothing is written.
 */
int nfcs_t4t_build_read(uint8_t cmd[NFCS_T4T_READ_CMD_LEN], uint16_t offset, uint8_t le);

/**
 * @brief Build an UpdateBinary.
 *
 * Pure. Writes the NFCS_T4T_UPDATE_HDR_LEN + @p lc bytes 00 D6 off_hi off_lo
 * lc and then @p data (T4TOP Tables 24, 25; a short Lc, section 4.2.1).
 *
 * Example: offset 0, data 00 03 D0 00 00 gives 00 D6 00 00 05 00 03 D0 00 00
 * (T4TOP Appendix E.3).
 *
 * Thread only; does not block.
 *
 * @param cmd    Where to write the command.
 * @param cap    Bytes available at @p cmd.
 * @param offset File offset of the first byte, at most NFCS_T4T_OFFSET_MAX.
 * @param data   The bytes to write; may lie anywhere but inside @p cmd.
 * @param lc     Number of bytes at @p data, 1 to NFCS_T4T_PIECE_MAX.
 *
 * @return NFCS_T4T_UPDATE_HDR_LEN + @p lc: the command is in @p cmd.
 * @retval -EINVAL  A pointer is NULL, @p offset is above NFCS_T4T_OFFSET_MAX,
 *                  or @p lc is 0. Nothing is written.
 * @retval -ENOBUFS @p cap is below NFCS_T4T_UPDATE_HDR_LEN + @p lc. Nothing
 *                  is written.
 */
int nfcs_t4t_build_update(uint8_t *cmd, size_t cap, uint16_t offset, const uint8_t *data,
			  uint8_t lc);

/**
 * @brief Turn one exchange's outcome into this layer's result.
 *
 * Pure. Applies the rules of the file description ("Exchanges"), in this
 * order, the first that applies giving the result:
 * 1. @p cmd not an enum nfcs_t4t_cmd value: -EINVAL, whatever @p ret.
 * 2. @p ret not 0: -EPROTO when @p ret is -EMSGSIZE and @p cmd is not
 *    NFCS_T4T_CMD_UPDATE, else @p ret. @p xfer is not read.
 * 3. @p xfer or @p xfer->rx NULL: -EINVAL.
 * 4. @p xfer->rx_last_bits not 0, or @p xfer->rx_len below NFCS_T4T_SW_LEN:
 *    -EPROTO.
 * 5. The SW, @p xfer->rx[rx_len - 2] x 256 + @p xfer->rx[rx_len - 1], not
 *    NFCS_T4T_SW_OK: -ENOENT for NFCS_T4T_CMD_SELECT_APP, -EACCES for
 *    NFCS_T4T_CMD_UPDATE, -EPROTO for the others.
 * 6. NFCS_T4T_CMD_READ with @p xfer->rx_len not @p le + NFCS_T4T_SW_LEN:
 *    -EPROTO.
 * 7. Otherwise 0.
 *
 * Thread only (it logs the cause of a failure at debug level); does not
 * block.
 *
 * @param cmd  The command the exchange carried.
 * @param ret  What the exchange function returned.
 * @param xfer The exchange; read only when @p ret is 0.
 * @param le   For NFCS_T4T_CMD_READ, the Le sent; ignored otherwise.
 *
 * @retval 0         The command completed and its answer has the length
 *                   this layer expects.
 * @retval -EINVAL   @p cmd is not an enum nfcs_t4t_cmd value (whatever
 *                   @p ret), or @p ret is 0 and @p xfer or its @c rx is NULL.
 * @retval -ENOENT   The application select was answered with an SW other
 *                   than 9000h.
 * @retval -EACCES   An UpdateBinary was answered with an SW other than
 *                   9000h.
 * @retval -EPROTO   A file select or a ReadBinary was answered with an SW
 *                   other than 9000h, an answer was shorter than its SW or
 *                   ended in a partial byte, a ReadBinary answer did not
 *                   hold exactly @p le data bytes, or the exchange gave
 *                   -EMSGSIZE (an answer longer than its buffer) for a
 *                   command other than UpdateBinary.
 * @retval <0        @p ret, unchanged, in every other case of step 2.
 */
int nfcs_t4t_resp_check(enum nfcs_t4t_cmd cmd, int ret, const struct nfcs_xfer *xfer, uint8_t le);

/**
 * @brief Lay out the pieces of a message and check they can be addressed.
 *
 * Pure. With p = MIN(@p ml, NFCS_T4T_PIECE_MAX): *piece = p and *count =
 * ceil(@p n / p), the pieces of the file description ("Terms"), computed
 * without overflow for every @p n up to SIZE_MAX.
 * The last piece's offset is 2 + (*count - 1) x p; above NFCS_T4T_OFFSET_MAX
 * it is -ENOTSUP. The longest message that can be addressed is therefore
 * ((NFCS_T4T_OFFSET_MAX - NFCS_T4T_MSG_OFFSET) / p + 1) x p bytes (integer
 * division): 32895 for p = 255, 32775 for p = 15, 32766 for p = 2. These
 * limits are CHOSEN with the piece size (file description, "Scope"), not
 * set by T4TOP: a last piece moved to start at 7FFFh, or a longer piece
 * with an extended Le or Lc, would reach further. Pieces are not moved.
 *
 * Example (T4TOP Appendix C tag, MLe 59 as in Appendix E.1, MLc 52): n 3,
 * ml 59: piece 59, count 1. n 100, ml 52: piece 52, count 2, offsets 0002h
 * and 0036h.
 *
 * Thread only (it logs the cause of an error at debug level); does not
 * block.
 *
 * @param n     Message length, at least 1.
 * @param ml    MLe for a read, MLc for a write; at least 1.
 * @param piece Where to store p; written on 0 and on -ENOTSUP.
 * @param count Where to store the number of pieces; written on 0 and on
 *              -ENOTSUP.
 *
 * @retval 0        Every piece can be addressed.
 * @retval -EINVAL  A pointer is NULL, or @p n or @p ml is 0.
 * @retval -ENOTSUP The last piece would start above NFCS_T4T_OFFSET_MAX.
 */
int nfcs_t4t_pieces(size_t n, uint16_t ml, uint8_t *piece, size_t *count);

/**
 * @brief Lay out the pieces of a byte range of a message and check they can be addressed.
 *
 * Pure. As nfcs_t4t_pieces(), for the @p n message bytes from message byte
 * @p offset: p = MIN(@p ml, NFCS_T4T_PIECE_MAX), *piece = p, *count =
 * ceil(@p n / p); piece k covers message bytes @p offset + k x p to
 * @p offset + MIN((k + 1) x p, @p n) - 1, at NDEF file offset
 * NFCS_T4T_MSG_OFFSET + @p offset + k x p. CHOSEN: pieces are laid from the
 * range's first byte and are not moved, so nfcs_t4t_range_pieces(0, n, ml)
 * gives what nfcs_t4t_pieces(n, ml) gives, for every input. The last piece's
 * file offset, 2 + @p offset + (*count - 1) x p, above NFCS_T4T_OFFSET_MAX is
 * -ENOTSUP (T4TOP Tables 17, 18: a higher offset needs an offset data
 * object, mapping 3.x). Computed without overflow for every @p offset and
 * @p n up to SIZE_MAX. A message byte i can lie in some readable range when
 * 2 + i <= NFCS_T4T_OFFSET_MAX + p - 1: the first 32765 + p bytes.
 *
 * Example: offset 32765, n 255, ml 255: piece 255, count 1, file offset
 * 7FFFh, 0. offset 32766, n 1, ml 255: -ENOTSUP. offset 100, n 100, ml 52:
 * piece 52, count 2, file offsets 0066h and 009Ah.
 *
 * Thread only (it logs the cause of an error at debug level); does not
 * block.
 *
 * @param offset First message byte of the range.
 * @param n      Bytes in the range, at least 1.
 * @param ml     MLe; at least 1.
 * @param piece  Where to store p; written on 0 and on -ENOTSUP.
 * @param count  Where to store the number of pieces; written on 0 and on
 *               -ENOTSUP.
 *
 * @retval 0        Every piece can be addressed.
 * @retval -EINVAL  A pointer is NULL, or @p n or @p ml is 0.
 * @retval -ENOTSUP The last piece would start above NFCS_T4T_OFFSET_MAX.
 */
int nfcs_t4t_range_pieces(size_t offset, size_t n, uint16_t ml, uint8_t *piece, size_t *count);

/**
 * @brief Run the NDEF detection procedure.
 *
 * T4TOP section 5.5.1, in this order, the first failure ending the call
 * (each exchange as in the file description, its result by
 * nfcs_t4t_resp_check()):
 * 1. SELECT APP (T4TOP section 5.5.2). Its SW not 9000h: -ENOENT (section
 *    5.5.1 item 2: not a valid state; the 1.0 select is not tried).
 * 2. SELECT FILE NFCS_T4T_CC_FID (section 5.5.3). SW not 9000h: -EPROTO.
 * 3. READ offset 0000h, le NFCS_T4T_CC_READ_LEN (section 5.5.4 items 1 and
 *    2 in one ReadBinary). SW not 9000h, which includes a CC file without
 *    read access, or not 15 data bytes: -EPROTO (section 5.5.4 item 3: the
 *    read failed).
 * 4. nfcs_t4t_cc_parse() of the 15 bytes; its -EPROTO or -ENOTSUP is
 *    returned.
 * 5. Read access not NFCS_T4T_ACCESS_FREE: -ENOENT (section 5.5.1 item 6,
 *    RQ_T4T_NDA_052 item 2; RFU and proprietary values included). The
 *    second NOTE of section 5.1.2.1 says such a value is not an invalid
 *    state; the normative text is followed, see the file description ("A tag
 *    in no valid state"). Write access is not judged: a tag whose read
 *    access is 00h and whose write access is not 00h, FFh, RFU (01h to 7Fh)
 *    and proprietary (80h to FEh) values alike, is READ-ONLY when NLEN is
 *    not 0000h (RQ_T4T_NDA_013), and its message is read (section 5.1.2.1,
 *    first NOTE). It is never written (nfcs_t4t_write_ndef() step 3).
 * 6. SELECT FILE fid (section 5.5.5, RQ_T4T_NDA_046 to _048). SW not 9000h,
 *    6A82h included (RQ_T4T_NDA_007, RQ_T4T_NDA_008, Table 23): -EPROTO.
 * 7. READ offset 0000h, le NFCS_T4T_NLEN_LEN (section 5.5.6, read procedure
 *    item 1). SW not 9000h or not 2 data bytes: -EPROTO. NLEN is the two
 *    bytes, most significant first.
 * 8. NLEN above max_size - NFCS_T4T_NLEN_LEN: -EPROTO (section 5.5.1 item 7;
 *    this also refuses the RFU FFFFh of Table 8).
 * NLEN 0 returns 0 (the tag may be INITIALIZED, section 5.5.1 item 7);
 * nfcs_t4t_read_ndef() judges it. On 0 the NDEF file was the last file
 * selected.
 *
 * Example (T4TOP Appendices C and E.1): the five commands of Appendix E.1,
 * 00 A4 04 00 07 D2 76 00 00 85 01 01 00, 00 A4 00 0C 02 E1 03,
 * 00 B0 00 00 0F, 00 A4 00 0C 02 E1 04, 00 B0 00 00 02. Appendix E.1 shows
 * the last answered with NLEN 000Fh, where Table 30 and Appendix E.2 have
 * 0003h for the same tag; 0003h is followed in the examples here.
 *
 * Thread only; blocks for at most NFCS_T4T_DETECT_XFERS exchanges.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param tag Where to store what was found. Borrowed for the call; its
 *            fields are valid only on 0.
 *
 * @retval 0         The NDEF file was found and selected; @p tag describes
 *                   it.
 * @retval -EINVAL   @p fn or @p tag is NULL. Nothing was sent.
 * @retval -ENOENT   No NDEF data: the NDEF Tag Application of mapping 2.x
 *                   is not there, or the NDEF file's read access is not 00h.
 * @retval -ENOTSUP  The CC's major mapping version is not 2 (a tag of
 *                   mapping 3.x included).
 * @retval -EPROTO   The CC or NLEN breaks T4TOP as listed above, a file
 *                   select or a ReadBinary was refused, an answer had the
 *                   wrong length or a partial byte, or an answer was longer
 *                   than its buffer (the exchange gave -EMSGSIZE).
 * @retval <0        Any other error of the exchange, unchanged.
 */
int nfcs_t4t_detect(nfcs_exchange_fn fn, void *ctx, struct nfcs_t4t_tag *tag);

/**
 * @brief Read the NDEF message of a Type 4 tag.
 *
 * T4TOP section 5.5.6, in this order:
 * 1. Arguments as below, else -EINVAL with nothing sent.
 * 2. nfcs_t4t_detect(); its errors are returned. It makes the operations
 *    RQ_T4T_NDA_052 asks for before a read. The NLEN it read is used (the
 *    read procedure's item 1 allows it); NLEN is not read again.
 * 3. NLEN 0: -ENOENT (section 5.5.1 item 7: no NDEF message).
 * 4. nfcs_t4t_pieces(NLEN, MLe); its -ENOTSUP is returned.
 * 5. NLEN > @p cap: *len = NLEN, -EMSGSIZE. No READ for the message is sent
 *    and @p msg is not written.
 * 6. For each piece k, READ offset 2 + k x pr, le the piece's length (the
 *    read procedure's item 2); its data bytes are copied to @p msg + k x pr.
 *    Then *len = NLEN.
 * The message content is not parsed; bytes of the file past NLEN + 2 are
 * never asked for.
 *
 * Example (T4TOP Appendix C tag, NLEN 0003h of Table 30 and Appendix E.2,
 * not the 000Fh of Appendix E.1): after detection,
 * 00 B0 00 02 03, answered D0 00 00 90 00; @p msg holds D0 00 00.
 *
 * Thread only; blocks for at most NFCS_T4T_READ_XFERS(NLEN, MLe) exchanges.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param msg Where to store the message. Borrowed for the call. Written only
 *            in step 6, in order; an error in step 6 leaves the pieces read
 *            so far in it.
 * @param cap Bytes available at @p msg.
 * @param len Where to store the message length; written on 0 and on
 *            -EMSGSIZE only.
 *
 * @retval 0         @p msg holds the message, *len its length.
 * @retval -EINVAL   @p fn, @p msg or @p len is NULL, or @p cap is 0.
 *                   Nothing was sent.
 * @retval -ENOENT   The tag holds no NDEF message: no NDEF Tag Application
 *                   of mapping 2.x, read access not 00h, or NLEN 0.
 * @retval -ENOTSUP  The major mapping version is not 2 (a tag of mapping 3.x
 *                   included), or the message would need a ReadBinary offset
 *                   above 7FFFh with pieces of at most NFCS_T4T_PIECE_MAX
 *                   bytes.
 * @retval -EPROTO   As for nfcs_t4t_detect(), for every ReadBinary of the
 *                   message too.
 * @retval -EMSGSIZE The message is longer than @p cap; *len holds its
 *                   length.
 * @retval <0        Any other error of the exchange, unchanged.
 */
int nfcs_t4t_read_ndef(nfcs_exchange_fn fn, void *ctx, uint8_t *msg, size_t cap, size_t *len);

/**
 * @brief Give the length of the NDEF message of a Type 4 tag.
 *
 * T4TOP section 5.5.1 (its NOTE: detection reads the stored length and does
 * not parse the message), in this order:
 * 1. Arguments as below, else -EINVAL with nothing sent.
 * 2. nfcs_t4t_detect(); its errors are returned.
 * 3. NLEN 0: -ENOENT (section 5.5.1 item 7: no NDEF message). CHOSEN, as
 *    nfcs_t4t_read_ndef() step 3.
 * 4. *len = NLEN.
 * CHOSEN: NLEN is not judged against what nfcs_t4t_read_ndef() can address
 * (nfcs_t4t_pieces()); a message it would refuse with -ENOTSUP still has its
 * length given, at most NFCS_T4T_FILE_SIZE_MAX - NFCS_T4T_NLEN_LEN (detection
 * step 8). No command after detection is sent.
 *
 * Example (T4TOP Appendix C tag, NLEN 0003h of Table 30 and Appendix E.2):
 * the five commands of detection, *len 3, 0.
 *
 * Thread only; blocks for at most NFCS_T4T_DETECT_XFERS exchanges.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param len Where to store NLEN; written on 0 only.
 *
 * @retval 0         *len holds NLEN, at least 1.
 * @retval -EINVAL   @p fn or @p len is NULL. Nothing was sent.
 * @retval -ENOENT   The tag holds no NDEF message: no NDEF Tag Application
 *                   of mapping 2.x, read access not 00h, or NLEN 0.
 * @retval -ENOTSUP  The major mapping version is not 2 (a tag of mapping 3.x
 *                   included).
 * @retval -EPROTO   As for nfcs_t4t_detect().
 * @retval <0        Any other error of the exchange, unchanged.
 */
int nfcs_t4t_ndef_len(nfcs_exchange_fn fn, void *ctx, size_t *len);

/**
 * @brief Read a byte range of the NDEF message of a Type 4 tag.
 *
 * T4TOP section 5.5.6, over part of the message, in this order:
 * 1. Arguments as below, else -EINVAL with nothing sent.
 * 2. nfcs_t4t_detect(); its errors are returned. Its NLEN is used, as
 *    nfcs_t4t_read_ndef() step 2 says.
 * 3. NLEN 0: -ENOENT, whatever @p offset (section 5.5.1 item 7).
 * 4. @p offset past NLEN: *msg_len = NLEN when @p msg_len is given, and
 *    -EINVAL. @p offset equal to NLEN: *len = 0, *msg_len = NLEN when
 *    @p msg_len is given, and 0, before step 5, so also where step 5 would
 *    refuse a range at that offset. Both with no READ for the message
 *    (include/nfc_stack/rw.h, the edges of nfcs_ndef_payload_copy()).
 *    Otherwise m = MIN(@p cap, NLEN - @p offset).
 * 5. nfcs_t4t_range_pieces(@p offset, m, MLe); its -ENOTSUP is returned. No
 *    READ for the message has been sent and @p buf is not written.
 * 6. For each piece k, READ offset 2 + @p offset + k x pr, le the piece's
 *    length (the read procedure's item 2, over a part of the message: a
 *    CHOSEN departure, the procedure reads the message); its data bytes are
 *    copied to @p buf + k x pr.
 * 7. *len = m, *msg_len = NLEN when @p msg_len is given.
 * Bytes of the file past NLEN + 2 are never asked for, so the strict length
 * rule of "Exchanges" for a ReadBinary answer holds here too. CHOSEN: with
 * @p offset 0 and @p cap >= NLEN the commands are those of
 * nfcs_t4t_read_ndef() on the same tag, and the -ENOTSUP of step 5 is that
 * call's. The message content is not parsed.
 *
 * Example (T4TOP Appendix C tag, NLEN 0003h, MLe 59): offset 1, cap 8: after
 * detection, 00 B0 00 03 02, answered 00 00 90 00; @p buf holds 00 00, *len
 * 2, *msg_len 3.
 *
 * Thread only; blocks for at most NFCS_T4T_READ_XFERS(m, MLe) exchanges.
 *
 * @param fn      The exchange function.
 * @param ctx     Its context, passed unchanged.
 * @param offset  First message byte to read.
 * @param buf     Where to store the bytes. Borrowed for the call. Written only
 *                in step 6, in order; an error in step 6 leaves the pieces
 *                read so far in it.
 * @param cap     Bytes available at @p buf, at least 1.
 * @param len     Where to store m; written in steps 4 (0) and 7 only.
 * @param msg_len Where to store NLEN, or NULL; written in steps 4 and 7 only.
 *
 * @retval 0         @p buf holds the *len bytes from @p offset, *msg_len NLEN;
 *                   *len is 0 when @p offset is NLEN.
 * @retval -EINVAL   @p fn, @p buf or @p len is NULL, or @p cap is 0: nothing
 *                   was sent. Or @p offset is past NLEN (step 4).
 * @retval -ENOENT   The tag holds no NDEF message: no NDEF Tag Application
 *                   of mapping 2.x, read access not 00h, or NLEN 0.
 * @retval -ENOTSUP  The major mapping version is not 2 (a tag of mapping 3.x
 *                   included), or the range would need a ReadBinary offset
 *                   above 7FFFh with pieces of at most NFCS_T4T_PIECE_MAX
 *                   bytes laid from @p offset.
 * @retval -EPROTO   As for nfcs_t4t_detect(), for every ReadBinary of the
 *                   range too.
 * @retval <0        Any other error of the exchange, unchanged.
 */
int nfcs_t4t_read_ndef_range(nfcs_exchange_fn fn, void *ctx, size_t offset, uint8_t *buf,
			     size_t cap, size_t *len, size_t *msg_len);

/**
 * @brief Write an NDEF message to a Type 4 tag.
 *
 * T4TOP section 5.5.7, in this order:
 * 1. Arguments as below, else -EINVAL with nothing sent.
 * 2. nfcs_t4t_detect() (RQ_T4T_NDA_058 item 1); its errors are returned, so
 *    a tag whose read access is not 00h is -ENOENT whatever its write
 *    access (nfcs_t4t_detect() step 5). Its NLEN, 0 included, is not
 *    judged (a write turns INITIALIZED into READ/WRITE, RQ_T4T_NDA_063).
 * 3. Write access not NFCS_T4T_ACCESS_FREE: -EACCES (RQ_T4T_NDA_058 item 2;
 *    FFh, RFU and proprietary values alike: the tag is READ-ONLY,
 *    RQ_T4T_NDA_013).
 * 4. @p len + NFCS_T4T_NLEN_LEN above max_size: -ENOSPC (section 5.5.7,
 *    update procedure item 1).
 * 5. MLc below NFCS_T4T_MLC_WRITE_MIN: -ENOTSUP. nfcs_t4t_pieces(@p len,
 *    MLc); its -ENOTSUP is returned.
 * Nothing has been written when any of these returns. Then, the NDEF file
 * being selected by detection (RQ_T4T_NDA_058 item 3), the UpdateBinary
 * commands of the update procedure's items 2 to 4, each a separate command:
 * a. UPDATE offset 0000h, data 00 00: 00 D6 00 00 02 00 00.
 * b. For each piece k of @p msg with piece size pw, UPDATE offset
 *    2 + k x pw, data the piece's bytes of @p msg.
 * c. UPDATE offset 0000h, data @p len most significant byte first:
 *    00 D6 00 00 02 len_hi len_lo.
 * The number of UpdateBinary commands is 2 + the number of pieces.
 * KNOWN DEPARTURE from T4TOP Appendix E.3, which writes NLEN and the message
 * in one command at offset 0 with the final NLEN: NLEN is cleared first and
 * set last, so a write torn after step a leaves NLEN 0000h (no message), not
 * a length covering bytes not yet written. Section 5.5.7 lets items 2 and 3
 * (steps a and b) share one command; they are not combined, so that the
 * command list does not depend on @p len and MLc.
 *
 * Example (T4TOP Appendix C tag, MLc 52, @p msg D0 00 00): after detection,
 * 00 D6 00 00 02 00 00, 00 D6 00 02 03 D0 00 00, 00 D6 00 00 02 00 03, each
 * answered 90 00.
 *
 * Thread only; blocks for at most NFCS_T4T_WRITE_XFERS(@p len, MLc)
 * exchanges.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param msg The message. Borrowed for the call. Its content is not judged.
 * @param len Its length in bytes, at least 1.
 *
 * @retval 0         The tag acknowledged every command: it holds @p msg
 *                   and NLEN @p len.
 * @retval -EINVAL   @p fn or @p msg is NULL, or @p len is 0. Nothing was
 *                   sent.
 * @retval -ENOENT   No NDEF data (as for nfcs_t4t_detect()). Unchanged.
 * @retval -ENOTSUP  The major mapping version is not 2 (a tag of mapping 3.x
 *                   included), MLc is 1, or the message would need an
 *                   UpdateBinary offset above 7FFFh with pieces of at most
 *                   NFCS_T4T_PIECE_MAX bytes. Unchanged.
 * @retval -ENOSPC   The message does not fit the NDEF file. Unchanged.
 * @retval -EACCES   Write access is not 00h: unchanged. Or the tag answered
 *                   an UpdateBinary with an SW other than 9000h: after step
 *                   a, assumed unchanged; after any later one, NLEN is
 *                   assumed to be 0000h (both rest on the assumption that a
 *                   refused UpdateBinary wrote nothing, see "Exchanges").
 * @retval -EPROTO   During detection (unchanged), or an UpdateBinary answer
 *                   was shorter than its SW or ended in a partial byte, or
 *                   the exchange returned -EPROTO for one (may be changed).
 * @retval -EMSGSIZE An UpdateBinary answer was longer than 2 bytes (or the
 *                   command longer than the exchange function takes, which
 *                   "Exchanges" rules out). May be changed.
 * @retval <0        Any other error of the exchange, unchanged: during
 *                   detection the tag is unchanged; during an UpdateBinary
 *                   it may be changed.
 *
 * "May be changed", after a failure of the exchange of an UpdateBinary that
 * may have been carried out: the tag holds the old message (step a not
 * carried out), or NLEN 0000h with part of @p msg written (a failure from
 * step a on), or the new message (step c carried out without its answer
 * arriving).
 */
int nfcs_t4t_write_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t *msg, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TAG_T4T_H_ */
