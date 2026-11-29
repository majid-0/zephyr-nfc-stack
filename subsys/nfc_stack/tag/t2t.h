/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5.1 to 5.4, 6.1,
 *          6.3, 6.4.1 to 6.4.3 and Appendices B, C and D; NFC Forum Digital Protocol 2.3
 *          (2021-08-03) Reqs 12.3.1.1, 12.4.1.1 and 12.6.1.2; NFC Forum Digital Protocol 1.0
 *          (2010-11-17) Table 55, Reqs 9.8.3.3 and 9.9.1.3 and Appendix A.5 Table 118;
 *          NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) Req 14.4
 */

/**
 * @file
 * @brief NDEF detection, read and write on an NFC Forum Type 2 tag.
 *
 * Internal to the stack. The core calls nfcs_t2t_ndef_len(),
 * nfcs_t2t_read_ndef(), nfcs_t2t_read_ndef_range() and nfcs_t2t_write_ndef()
 * when the active target's protocol is NFCS_PROTO_T2T. The layer reaches the
 * tag only through an nfcs_exchange_fn and its context, keeps nothing between
 * calls, and runs the NDEF detection procedure (T2TOP section 6.4.1) at the
 * start of every call (CHOSEN for the length and range calls too: nothing
 * found by one call is used by the next, include/nfc_stack/rw.h, "The length
 * of the message, and a part of it").
 *
 * Scope. The static and the dynamic memory structure (T2TOP sections 2.1,
 * 2.2), in every sector its data can lie in (Sectors, below). The layer
 * never writes blocks 0 to 3 (internal bytes, static lock bytes, CC), never
 * sets a lock bit and never formats a tag. The transition to READ-ONLY
 * (T2TOP section 6.4.4) is not implemented.
 *
 * Terms used below.
 * - ByteAddr: a byte's address counted from byte 0 of block 0 (T2TOP
 *   RQ_T2T_MEM_023, RQ_T2T_MEM_028). Its block is ByteAddr / 4 (T2TOP
 *   RQ_T2T_CSE_002, RQ_T2T_CSE_008); within the block, byte 0 is the first
 *   byte of a READ or WRITE.
 * - Sector: 256 blocks, 1024 bytes (T2TOP section 2). Block n lies in
 *   sector SecNo = n / 256 and is addressed there by BNo' = n mod 256 (T2TOP
 *   RQ_T2T_CSE_002, RQ_T2T_CSE_008; the sentence after their formula speaks
 *   of the remainder of ByteAddr / 256, and the formula BNo mod 256 is
 *   followed). "Block n" below is always the number counted from block 0 of
 *   sector 0; BNo' is what goes on air.
 * - Area: a lock area (Lock Control TLV) or a reserved area (Memory Control
 *   TLV), the bytes [start, start + len) of struct nfcs_t2t_area. Areas
 *   are skipped by every procedure in every tag state (T2TOP
 *   RQ_T2T_NDA_012, RQ_T2T_NDA_017, RQ_T2T_NDA_021).
 * - D: the data area size, CC2 x 8 bytes (T2TOP section 6.1 item 3). Area
 *   bytes are not counted in it (T2TOP section 2.2.3). The caption of T2TOP
 *   Appendix B.1 reads the other way (CC2 counting the data area, dynamic
 *   lock bytes and reserved bytes); section 2.2.3 and Appendix B.2
 *   (4 x 28 - 1 - 15 = 96 = 0Ch x 8) are followed.
 * - Data index i, 0 <= i < D: the i-th byte of the data area. It is stored
 *   at ByteAddr phys(i) = nfcs_t2t_phys_addr(tag, i).
 * - B, the last known block: phys(D - 1) / 4, computed with the areas
 *   recorded so far. Areas are only ever added during a call, so B only
 *   grows. Defined for D >= 1. B is at least 4 and at most
 *   NFCS_T2T_LAST_DATA_BLOCK.
 * - t: data index of the T byte of the first NDEF Message TLV. Lf: the
 *   number of bytes of an L field, 1 or 3. n: an NDEF message length.
 * - S: the sector the layer takes the tag to be in, a SecNo or "unknown"
 *   (Sectors, below).
 *
 * How large a tag the layer handles. T2TOP sets no largest memory. CC2 is
 * one byte, so D is at most NFCS_T2T_DATA_SIZE_MAX (section 6.1 item 3);
 * each area adds at most NFCS_T2T_CTRL_SIZE_ZERO bytes in front of later
 * data bytes (a reserved area, RQ_T2T_MEM_027; a lock area at most 32,
 * RQ_T2T_MEM_022); a call records at most NFCS_T2T_AREAS_MAX areas; SECTOR
 * SELECT reaches sectors 00h to FEh (RQ_T2T_CSE_018). CHOSEN, the smallest
 * limit that covers what the CC and the areas can state: every data byte
 * lies below NFCS_T2T_DATA_END_MAX, in sectors 0 to NFCS_T2T_SECTORS - 1.
 * This follows from the limits above, so no data byte can lie beyond it and
 * no call has a code for one. Areas themselves may lie anywhere; their bytes
 * are only skipped, never read or written.
 *
 * Sectors. READ and WRITE act on the sector the tag has selected, and only
 * SECTOR SELECT changes it (T2TOP RQ_T2T_CSE_002, RQ_T2T_CSE_008,
 * section 5.3).
 * - S lives in the working memory of the call, on the calling thread's
 *   stack (not in struct nfcs_t2t_tag), and lasts for that call only.
 * - Every call starts with S = 0 and sends no SECTOR SELECT before its first
 *   READ: the tag is taken to be in sector 0, not known to be. That is the
 *   KNOWN LIMIT under "Return to sector 0". It is right after an earlier
 *   call of this layer that left S = 0 or whose return to sector 0
 *   succeeded, and after an application's own SECTOR SELECT only if it
 *   selected sector 0 again (include/nfc_stack/rw.h, nfcs_rw_exchange()).
 *   After a call whose return to sector 0 failed, or that returned -EIO,
 *   -ECANCELED or -ENOTCONN with S not 0, it rests on that limit alone, after
 *   the new activation that rw.h asks for.
 * - Before the READ or WRITE of a block whose sector is not S (S unknown
 *   included), the layer selects that sector (below). No SECTOR SELECT is
 *   sent otherwise: on a tag with B <= NFCS_T2T_LAST_BLOCK none is ever sent.
 * - S changes only as "Selecting sector s" says. An error of a READ or WRITE
 *   leaves S as it was. The exchange function has then made the recovery of
 *   Digital 2.3 Req 12.6.1.2; through the digital backend it has sent the
 *   command again in sector S, selecting S again first, or not sent it again
 *   at all (subsys/nfc_stack/backend/digital/digital_backend.h, exchange()).
 *   The call ends, and the return to sector 0 selects sector 0 explicitly.
 *
 * Selecting sector s: at most NFCS_T2T_SELECT_TRIES tries, each of these
 * two steps (the exchanges are under "Exchanges"):
 * 1. Packet 1. Its answer is accepted as an ACK as the answer to a WRITE is.
 *    - ACK: step 2.
 *    - -EPROTO (a NACK, or another 4-bit value): S unknown, and the call
 *      ends with -EPROTO, no further try. A NACK says the tag holds no more
 *      than 1 KB (T2TOP RQ_T2T_CSE_015) while its CC and areas place a data
 *      byte beyond it, or, when s is 0, that a tag which took packet 1
 *      before now refuses it.
 *    - -ETIMEDOUT: S unknown; the try failed with -ETIMEDOUT.
 *    - 0 with any answer but an ACK, or -EMSGSIZE: S unknown; the try failed
 *      with -EPROTO.
 *    - -EBADMSG: S unknown; the try failed with -EBADMSG. The tag may have
 *      sent its ACK and wait for packet 2: the next try's packet 1 is then
 *      OTHER to it (T2TOP Appendix D, Requirements 3), it falls back to IDLE
 *      or SLEEP_A and is silent, and that try fails with -ETIMEDOUT too.
 *    - Any other code (-EIO, -ECANCELED, -ENOTCONN among them): the call
 *      ends with it at once.
 * 2. Packet 2 for s.
 *    - -ETIMEDOUT: no answer within the timeout of at least
 *      NFCS_T2T_SEL2_TIMEOUT_MS (Exchanges, below), the passive ACK (T2TOP
 *      RQ_T2T_CSE_017; Digital 1.0 Req 9.8.3.3, with the window of that
 *      constant): S = s; the selection is done.
 *    - -EPROTO (an answer in that window: the tag's NACK, for a sector
 *      beyond its memory, or anything else heard there): S unknown; the try
 *      failed with -EPROTO.
 *    - 0 (an answer the exchange function passed up), -EBADMSG or -EMSGSIZE:
 *      S unknown; the try failed with -EPROTO, -EBADMSG or -EPROTO.
 *    - Any other code: the call ends with it at once.
 * When the last try has failed, the call ends with that try's code. A
 * selection is done only by the passive ACK to its packet 2, for sector 0
 * too: no error of a SECTOR SELECT packet is taken to put the tag in any
 * sector. The documents disagree on where the tag is after such an error:
 * Digital 2.3, NOTE under Req 12.6.1.2, has it fall back to IDLE or SLEEP_A
 * (states of the Type 2 Tag Technical Specification that NOTE refers to,
 * not of T2TOP; and T2TOP RQ_T2T_CSE_017 puts it in sector 0 after a
 * protocol infringement, which T2TOP does not define), while T2TOP Appendix D
 * (Requirements 1 to 3) has a tag that answers a valid command stay
 * active in its sector, a NACK included. S unknown is right under both.
 * Since S unknown is not S, the next block the call needs, or the return
 * to sector 0, is preceded by a selection; a failed selection ends the call
 * (with its return to sector 0), so a call never has more selections than
 * the bounds under "Run context" count.
 *
 * Return to sector 0. Before a call returns, unless its result is -EIO,
 * -ECANCELED or -ENOTCONN, it selects sector 0 when S is not 0 (unknown
 * included). CHOSEN: if that selection fails, the call returns the
 * selection's code in place of its own result, 0 included, so that no call
 * reports success while it may have left the tag in another sector. Of its
 * codes, -EBADMSG and -EPROTO can leave the tag listening in another sector
 * without a new activation (include/nfc_stack/rw.h has the caller release
 * the target after either): -EBADMSG from a damaged answer, and -EPROTO
 * when packet 1 was answered on every try with a whole byte or with an
 * answer longer than one byte, which the digital backend passes up without
 * a recovery, so the tag never got packet 2 and is still active in its
 * sector. After -ETIMEDOUT the backend has activated the tag again, or it
 * does not answer until it is.
 * KNOWN LIMIT: the layer takes a newly activated tag to be in sector 0.
 * T2TOP RQ_T2T_CSE_017 gives sector 0 only after power-up and after a
 * protocol infringement, which it does not define. A tag that keeps its
 * sector through SLP_REQ, a fall back to IDLE and a new activation would,
 * after a call that failed to return to sector 0, be read in the wrong
 * sector by the next call. Not verified on hardware.
 *
 * Exchanges. Every command is one struct nfcs_xfer with flags 0 and a
 * timeout of NFCS_T2T_XFER_TIMEOUT_MS, except packet 2. READ: tx is
 * NFCS_T2T_READ and BNo', NFCS_T2T_READ_CMD_LEN bytes; rx_cap is
 * NFCS_T2T_READ_RESP_LEN. An answer is accepted when the exchange returns 0
 * with rx_len NFCS_T2T_READ_RESP_LEN and rx_last_bits 0; any other answer
 * returned with 0 is -EPROTO. WRITE: tx is NFCS_T2T_WRITE, BNo' and the 4
 * bytes of the block, byte 0 first, NFCS_T2T_WRITE_CMD_LEN bytes; rx_cap is
 * 1. It is accepted when the exchange returns 0 with rx_len 1, rx_last_bits
 * NFCS_T2T_ACK_BITS and (rx[0] & 0x0F) equal to NFCS_T2T_ACK; any other
 * answer returned with 0 is -EPROTO. SECTOR SELECT packet 1: tx is
 * NFCS_T2T_SECTOR_SELECT and NFCS_T2T_SECTOR_SELECT_2, NFCS_T2T_SEL1_CMD_LEN
 * bytes; rx_cap is 1. Packet 2: tx is SecNo and three bytes 00h,
 * NFCS_T2T_SEL2_CMD_LEN bytes; rx_cap is 1; its timeout is
 * NFCS_T2T_SEL2_TIMEOUT_MS. Every timeout is K_MSEC() of its constant,
 * which Zephyr rounds up to whole system ticks: NFCS_T2T_XFER_TIMEOUT_MS
 * is whole ticks at 100 Hz, 1 kHz and 10 kHz; NFCS_T2T_SEL2_TIMEOUT_MS is
 * 21 ms at 1 kHz and 10 kHz and 30 ms at 100 Hz. The window after packet 2
 * is so at least NFCS_T2T_SEL2_TIMEOUT_MS, and the exchange function may
 * make it longer still (the digital backend by up to one tick, its
 * digital_t2t.h, step 1). Packet 2 is sent only as the exchange right after
 * a packet 1 whose ACK was accepted (T2TOP RQ_T2T_CSE_015), and with a SecNo
 * of 0 to NFCS_T2T_SECTORS - 1. Every BNo' is 0 to 255 and is sent with S
 * equal to its block's sector.
 *
 * The answer to a WRITE, as it comes out. A NACK is the exchange's -EPROTO
 * (xfer.h: the answer breaks the protocol, or the tag refused) and so
 * -EACCES. An exchange function that, like the digital backend, reports
 * every 4-bit answer other than ACK as -EPROTO makes an undefined 4-bit
 * answer -EACCES too, and returns 0 with a 4-bit answer only for an ACK; the
 * -EPROTO for a 4-bit answer that is not ACK is then never reached. A
 * whole-byte answer of 1 byte is -EPROTO; a longer one is the exchange's
 * -EMSGSIZE, returned unchanged.
 *
 * Errors of the exchange, for READ and WRITE, are returned unchanged, with
 * two exceptions:
 * - -EPROTO from a WRITE (the tag's NACK, or an answer the exchange function
 *   counts as a protocol error) is returned as -EACCES.
 * - -EMSGSIZE from a READ is returned as -EPROTO: a 2-byte command cannot
 *   be too long, so it is an answer longer than the 16 bytes of T2TOP
 *   Table 3, and -EMSGSIZE from nfcs_t2t_read_ndef() means the caller's
 *   buffer is too small.
 * -EPROTO from a READ (the tag's NACK) is among those returned unchanged.
 * The codes of SECTOR SELECT are those of "Selecting sector s". Any of them
 * then passes through the return to sector 0.
 *
 * READs. The order of READs is left to the implementation, within these
 * rules, which tests check:
 * - The first exchange of every call is READ of block NFCS_T2T_CC_BLOCK.
 * - Every READ is sent with S equal to its block's sector, and its four
 *   blocks lie in that sector: BNo' + 3 <= NFCS_T2T_LAST_BLOCK. CHOSEN:
 *   T2TOP section 5.1 does not say what a READ returns past the end of a
 *   sector or of the memory.
 * - Every later READ asks for a block BNo with BNo + 3 <= B, with one
 *   exception: when B lies in the first three blocks of its sector
 *   (B mod 256 < 3), a block of that sector is fetched by the READ of its
 *   block 0, whose blocks past B are not used. A block blk that is needed
 *   and is not in the window is fetched by the READ that starts at
 *   MAX(256 x sec, MIN(blk, B - 3, 256 x sec + 252)), sec = blk / 256.
 * - Of an answer, the layer uses only the blocks at or below B (B as known
 *   when the answer arrives); what a tag returns for blocks past its end is
 *   not given by T2TOP (section 5.1 only defines the 16 bytes from BNo).
 * - No READ is sent only to learn a block whose four bytes the WRITE to it
 *   sets in full.
 * - The number of READs stays within NFCS_T2T_READ_MAX_READS() for a read
 *   and NFCS_T2T_WRITE_MAX_READS() for a write, with B and the area count
 *   of the final layout.
 *
 * Run context. Thread only, never from an interrupt. Each call blocks for
 * its exchanges, one after another, and for nothing else. Its number of
 * exchanges is at most, with B and A (the areas recorded, at most
 * NFCS_T2T_AREAS_MAX) of the final layout:
 * - detect, length, read and range read: NFCS_T2T_READ_MAX_READS(B, A) READs
 *   and NFCS_T2T_READ_MAX_SELECTS(B) selections;
 * - write: NFCS_T2T_WRITE_MAX_READS(B, A) READs, the WRITEs, whose number
 *   is fixed by the write procedure below and is at most B, and
 *   NFCS_T2T_WRITE_MAX_SELECTS(B) selections.
 * A selection is at most NFCS_T2T_SELECT_TRIES tries of 2 exchanges. On a
 * tag with B <= NFCS_T2T_LAST_BLOCK there is no selection: at most 69
 * exchanges for a read, 84 + 255 = 339 for a write. With B at
 * NFCS_T2T_LAST_DATA_BLOCK: at most 201 + 4 x 3 x 2 = 225 for a read and
 * 216 + 769 + 11 x 3 x 2 = 1051 for a write. Each exchange but packet 2 is
 * given a timeout of NFCS_T2T_XFER_TIMEOUT_MS, packet 2 one of
 * NFCS_T2T_SEL2_TIMEOUT_MS, each rounded up to whole system ticks
 * (Exchanges): 30 ms for packet 2 at a 100 Hz tick, 9 ms more per packet 2
 * than the constant. How long an exchange waits for an answer and lasts in
 * all, from that timeout, is bounded by the exchange function, not by this
 * layer (the digital backend: include/nfc_stack/rw.h, "How long an NDEF
 * call takes", which counts that rounding).
 *
 * Memory. The layer has no mutable static state. A call uses one struct
 * nfcs_t2t_tag, one struct nfcs_xfer, S, a 6-byte command (a READ and packet
 * 1 use its first two bytes, packet 2 its first four) and a 1-byte answer on
 * the calling thread's stack, besides what the exchange function uses;
 * struct nfcs_t2t_tag measured 64 bytes on native_sim. The caller's buffers are
 * borrowed for the call. Logging at debug level makes the layer's stack
 * frames larger by about 1 KB: measured on one build (Cortex-M33, -Os), the
 * tag-layer frames of the write chain took 296 bytes with the layer's
 * logging off and 1320 bytes with it at debug level. Both figures were
 * derived before SECTOR SELECT was added, which put the selection's frames
 * below the READ of the write chain; they are lower bounds now.
 *
 * Logging. Log module nfcs_l4_t2t (Kconfig NFC_STACK_TAG_T2T). A debug
 * line gives the cause of every error return and every change of S; every
 * command and answer is dumped at debug level.
 */

#ifndef NFC_STACK_TAG_T2T_H_
#define NFC_STACK_TAG_T2T_H_

#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes per block. T2TOP section 2. */
#define NFCS_T2T_BLOCK_SIZE 4U

/** Blocks per sector. T2TOP section 2. */
#define NFCS_T2T_SECTOR_BLOCKS 256U

/** Bytes per sector, 256 blocks. T2TOP section 2. */
#define NFCS_T2T_SECTOR_SIZE 1024U

/** Last BNo' of a sector; BNo is 00h to FFh. T2TOP section 5.1 Table 3, RQ_T2T_CSE_002. */
#define NFCS_T2T_LAST_BLOCK 255U

/** Block that holds the Capability Container. T2TOP section 2.1.3, Figure 1. */
#define NFCS_T2T_CC_BLOCK 3U

/** ByteAddr of data index 0, byte 0 of block 4. T2TOP RQ_T2T_MEM_003, RQ_T2T_MEM_012. */
#define NFCS_T2T_DATA_START 16U

/** READ: command code. T2TOP section 5.1 Table 3. */
#define NFCS_T2T_READ 0x30U

/** READ: code and BNo. T2TOP section 5.1 Table 3. */
#define NFCS_T2T_READ_CMD_LEN 2U

/** READ answer: 16 bytes, blocks BNo to BNo + 3. T2TOP section 5.1 Table 3. */
#define NFCS_T2T_READ_RESP_LEN 16U

/** WRITE: command code. T2TOP section 5.2 Table 4. */
#define NFCS_T2T_WRITE 0xA2U

/** WRITE: code, BNo and 4 data bytes. T2TOP section 5.2 Table 4. */
#define NFCS_T2T_WRITE_CMD_LEN 6U

/** SECTOR SELECT packet 1: C2h, then FFh. T2TOP section 5.3 Table 5, RQ_T2T_CSE_015. */
#define NFCS_T2T_SECTOR_SELECT   0xC2U
#define NFCS_T2T_SECTOR_SELECT_2 0xFFU

/** SECTOR SELECT packet 1: 2 bytes. T2TOP section 5.3 Table 5, RQ_T2T_CSE_015. */
#define NFCS_T2T_SEL1_CMD_LEN 2U

/**
 * SECTOR SELECT packet 2: SecNo and 3 bytes 00h (RFU), 4 bytes. T2TOP section
 * 5.3 Table 5, RQ_T2T_CSE_017.
 */
#define NFCS_T2T_SEL2_CMD_LEN 4U

/**
 * ACK: Ah, sent as 4 bits. The 4 bits: Digital 2.3 Reqs 12.3.1.1 and
 * 12.4.1.1. The value: Digital 1.0 Table 55, which T2TOP section 5.4 refers
 * to. Later versions of Digital Protocol moved the Type 2 Tag platform to the
 * Type 2 Tag specification, whose version after 1.1 is not on hand, so the
 * ACK value and the Type 2 waits below keep their citation of Digital
 * Protocol 1.0 section 9 and Table 118.
 */
#define NFCS_T2T_ACK      0x0AU
#define NFCS_T2T_ACK_BITS 4U

/** CC0, the magic number. T2TOP section 6.1 item 1. */
#define NFCS_T2T_CC_MAGIC 0xE1U

/**
 * Major mapping version this layer implements; CC1 bits 7..4. The minor
 * version (bits 3..0) is not examined (T2TOP Table 7 cases 1 and 2).
 * T2TOP section 6.1 item 2, section 6.1.1.
 */
#define NFCS_T2T_CC_MAJOR 1U

/** Data area bytes per unit of CC2. T2TOP section 6.1 item 3. */
#define NFCS_T2T_CC_SIZE_UNIT 8U

/** Largest D: CC2 = FFh. T2TOP section 6.1 item 3 (CC2 is one byte). */
#define NFCS_T2T_DATA_SIZE_MAX (0xFFU * NFCS_T2T_CC_SIZE_UNIT)

/**
 * Data area of the static memory structure: 64 bytes less the 16 bytes of
 * block 0 to 3, CC2 = 06h. A tag whose CC2 says more has the dynamic memory
 * structure. T2TOP sections 2.1 and 2.2.
 */
#define NFCS_T2T_STATIC_DATA_SIZE 48U

/** CC3 bits 7..4 when read access is granted. T2TOP section 6.1 item 4. */
#define NFCS_T2T_CC3_READ_FREE 0x0U

/**
 * CC3 of a tag in the INITIALIZED or READ/WRITE state.
 * T2TOP RQ_T2T_NDA_007, RQ_T2T_NDA_008.
 */
#define NFCS_T2T_CC3_RW 0x00U

/** TLV tag field values. T2TOP section 2.3 Table 2. */
#define NFCS_T2T_TLV_NULL       0x00U
#define NFCS_T2T_TLV_LOCK_CTRL  0x01U
#define NFCS_T2T_TLV_MEM_CTRL   0x02U
#define NFCS_T2T_TLV_NDEF       0x03U
#define NFCS_T2T_TLV_TERMINATOR 0xFEU

/** L field of a Lock or Memory Control TLV. T2TOP RQ_T2T_MEM_022, RQ_T2T_MEM_027. */
#define NFCS_T2T_CTRL_LEN 3U

/**
 * First byte of a 3-byte L field; the two bytes after it are the length,
 * most significant byte first (T2TOP section 2: big-endian byte order).
 * T2TOP RQ_T2T_MEM_014, Figure 3.
 */
#define NFCS_T2T_LEN_3BYTE 0xFFU

/** Longest value field a 1-byte L field codes. T2TOP RQ_T2T_MEM_014. */
#define NFCS_T2T_LEN_1BYTE_MAX 254U

/**
 * Longest NDEF message a tag can hold: NFCS_T2T_DATA_SIZE_MAX less the T byte
 * and a 3-byte L field (detection's check t + 1 + Lf + n <= D, with t = 0;
 * T2TOP section 6.1 item 3, RQ_T2T_MEM_014). 2036. Its users are the tests,
 * which check the code and the limit in rw.h against it.
 */
#define NFCS_T2T_MSG_LEN_MAX (NFCS_T2T_DATA_SIZE_MAX - 1U - 3U)

/**
 * Size byte 00h of a Lock Control TLV (bits) or Memory Control TLV
 * (bytes) stands for 256. T2TOP RQ_T2T_MEM_022, RQ_T2T_MEM_027.
 */
#define NFCS_T2T_CTRL_SIZE_ZERO 256U

/**
 * Lock bits per lock byte. A lock area of Size bits takes
 * DIV_ROUND_UP(Size, 8) bytes, the last one filled from its lsb. INFERRED
 * from T2TOP RQ_T2T_MEM_006 and section 2.2.2; RQ_T2T_MEM_022 states the
 * size in bits only.
 */
#define NFCS_T2T_LOCK_BITS_PER_BYTE 8U

/**
 * CHOSEN, not from a document: timeout of every exchange but SECTOR SELECT
 * packet 2, in milliseconds. Longer than the longest wait for an answer to
 * WRITE that Digital 1.0 Req 9.9.1.3 gives the poller, FDT_T2T,WRITE,MAX +
 * Delta T_POLL, with the Poll Mode values of Digital 1.0 Appendix A.5 Table
 * 118: 10 ms + 20 ms.
 */
#define NFCS_T2T_XFER_TIMEOUT_MS 100U

/**
 * CHOSEN, a KNOWN DEPARTURE from Digital 1.0 Req 9.8.3.3: timeout of
 * SECTOR SELECT packet 2, in milliseconds, the window in which an answer to
 * it is looked for; silence through it is the passive ACK. Req 9.8.3.3 has
 * the poller count packet 2 as successful when nothing answers within
 * PAT_T2T,SL,MAX, 1.00 ms in Poll Mode (0.95 ms in Listen Mode, Digital 1.0
 * Appendix A.5 Table 118). This window is longer: as long as the longest
 * wait Digital 1.0 Req 9.9.1.3 gives the poller for an answer to packet 1,
 * FDT_T2T,SL,MAX + Delta T_POLL (1 ms + 20 ms, same Table 118). An answer
 * that comes after PAT_T2T,SL,MAX and within the window is taken as the
 * tag's answer, a refusal (-EPROTO), where the document would already have
 * counted success. A tag that keeps the Listen Mode value never answers
 * there; taking a late refusal as success would have the layer read the
 * wrong sector without noticing. The cost is at least about 20 ms per
 * change of sector; at a 100 Hz tick, where K_MSEC() makes the timeout
 * 30 ms and the digital backend may add up to one tick, about 29 to 39 ms.
 */
#define NFCS_T2T_SEL2_TIMEOUT_MS 21U

/**
 * CHOSEN, not from a document: tries of one selection (Sectors, in the file
 * comment). Three: a damaged ACK to packet 1 costs two tries (its own, and
 * the next, whose packet 1 a tag waiting for packet 2 takes as OTHER and
 * falls back silently), and one is left after the exchange function's
 * recovery (Digital 2.3 Req 12.6.1.2: the reader activates the tag again
 * at least once).
 */
#define NFCS_T2T_SELECT_TRIES 3U

/**
 * CHOSEN, not from a document: most areas a call records; a tag that names
 * more is -ENOTSUP. KNOWN LIMIT: T2TOP sets no number of control TLVs
 * (RQ_T2T_MEM_021, RQ_T2T_MEM_026).
 */
#define NFCS_T2T_AREAS_MAX 4U

/**
 * CHOSEN (file comment, "How large a tag"): every data byte lies below this
 * ByteAddr, NFCS_T2T_DATA_START + NFCS_T2T_DATA_SIZE_MAX + NFCS_T2T_AREAS_MAX
 * x NFCS_T2T_CTRL_SIZE_ZERO = 3080.
 */
#define NFCS_T2T_DATA_END_MAX                                                                      \
	(NFCS_T2T_DATA_START + NFCS_T2T_DATA_SIZE_MAX +                                            \
	 (NFCS_T2T_AREAS_MAX * NFCS_T2T_CTRL_SIZE_ZERO))

/** Largest B: the block of ByteAddr NFCS_T2T_DATA_END_MAX - 1, block 769. */
#define NFCS_T2T_LAST_DATA_BLOCK ((NFCS_T2T_DATA_END_MAX - 1U) / NFCS_T2T_BLOCK_SIZE)

/** Sectors a data byte can lie in: 0 to 3. */
#define NFCS_T2T_SECTORS ((NFCS_T2T_LAST_DATA_BLOCK / NFCS_T2T_SECTOR_BLOCKS) + 1U)

/**
 * Most READs nfcs_t2t_read_ndef() sends, for last known block @p b and
 * @p a areas: the READ of the CC, one READ per 4 further blocks, one READ
 * each time B grows past a READ that was started at B - 3, and one READ
 * for each sector end the data cross, where a READ stops at the end of its
 * sector. 69 for b = 255 and a = 4; 201 for b = 769 and a = 4.
 */
#define NFCS_T2T_READ_MAX_READS(b, a) (2U + (a) + ((b) / 4U) + ((b) / NFCS_T2T_SECTOR_BLOCKS))

/**
 * Most READs nfcs_t2t_write_ndef() sends: those of detection, plus one for
 * each block of the write procedure that is written only in part (the
 * block of t + 1, up to two more blocks of the L field, two per area, the
 * last block) and one for each block of the final WRITEs.
 */
#define NFCS_T2T_WRITE_MAX_READS(b, a) (NFCS_T2T_READ_MAX_READS(b, a) + 7U + 2U * (a))

/**
 * Most selections of nfcs_t2t_detect() and nfcs_t2t_read_ndef() for last
 * known block @p b: none when every block lies in sector 0; otherwise one
 * per sector the data cross, since detection and the message are walked in
 * ascending order, and the return to sector 0. 4 for b = 769.
 */
#define NFCS_T2T_READ_MAX_SELECTS(b)                                                               \
	(((b) < NFCS_T2T_SECTOR_BLOCKS) ? 0U : (((b) / NFCS_T2T_SECTOR_BLOCKS) + 1U))

/**
 * Most selections of nfcs_t2t_write_ndef(): none when every block lies in
 * sector 0; otherwise those of detection (one per sector crossed), one back
 * to the block of t + 1, one per sector crossed by the first pass, up to
 * three in the descending final pass (back to the L field, whose three bytes
 * may lie in three sectors), and the return to sector 0. 11 for b = 769.
 */
#define NFCS_T2T_WRITE_MAX_SELECTS(b)                                                              \
	(((b) < NFCS_T2T_SECTOR_BLOCKS) ? 0U : ((2U * ((b) / NFCS_T2T_SECTOR_BLOCKS)) + 5U))

/** One lock area or reserved area. */
struct nfcs_t2t_area {
	/** ByteAddr of its first byte. */
	uint32_t start;
	/** Its length in bytes: 1 to 32 for a lock area, 1 to 256 for a reserved area. */
	uint16_t len;
};

/**
 * @brief What NDEF detection found on a tag.
 *
 * Lives on the caller's stack for one call. The fields are valid after
 * nfcs_t2t_detect() returned 0; after any other return they are undefined.
 */
struct nfcs_t2t_tag {
	/** The 4 CC bytes, CC0 first, as read. */
	uint8_t cc[4];
	/** D, the data area size in bytes: cc[2] x NFCS_T2T_CC_SIZE_UNIT. */
	uint16_t data_size;
#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
	/** Number of entries in @c area. */
	uint8_t area_count;
	/** The areas, in the order of their TLVs. */
	struct nfcs_t2t_area area[NFCS_T2T_AREAS_MAX];
#endif
	/** t, data index of the T byte of the first NDEF Message TLV. */
	uint16_t tlv;
	/** Bytes of that TLV's L field as found on the tag: 1 or 3. */
	uint8_t len_size;
	/** The message length its L field holds; 0 for an empty TLV. */
	uint16_t msg_len;
	/** @cond INTERNAL_HIDDEN */
	/* The answer of the last accepted READ, and its block number n (not BNo'); -1 for none. */
	uint8_t win[NFCS_T2T_READ_RESP_LEN];
	int16_t win_block;
	/** @endcond */
};

/**
 * @brief Map a data index to its ByteAddr.
 *
 * Pure. phys(i) is the i-th (counting from 0) ByteAddr at or above
 * NFCS_T2T_DATA_START that lies in none of the first @c area_count areas of
 * @p tag (T2TOP RQ_T2T_MEM_012: the data area is written in order from
 * block 4, jumping over lock and reserved bytes). Overlapping areas count
 * once. The result is not limited to sector 0 or to the data area.
 *
 * Example (T2TOP Appendix B.2, Figure 6, areas at 112 and 113 to 127):
 * phys(0) = 16, phys(95) = 111, phys(96) = 128.
 *
 * Thread only; does not block. Only @c area and @c area_count of @p tag are
 * read.
 *
 * @param tag   The areas.
 * @param index The data index.
 *
 * @return The ByteAddr.
 */
uint32_t nfcs_t2t_phys_addr(const struct nfcs_t2t_tag *tag, uint16_t index);

/**
 * @brief Decode the value field of a Lock Control or Memory Control TLV.
 *
 * Pure. With p = v[0] bits 7..4 (PageAddr), o = v[0] bits 3..0
 * (ByteOffset) and e = v[2] bits 3..0 (BytesPerPage exponent):
 * - start = p x 2^e + o (T2TOP RQ_T2T_MEM_023, RQ_T2T_MEM_028);
 * - Lock Control: len = DIV_ROUND_UP(s, NFCS_T2T_LOCK_BITS_PER_BYTE) with s
 *   = v[1] bits, 00h meaning NFCS_T2T_CTRL_SIZE_ZERO (T2TOP RQ_T2T_MEM_022);
 * - Memory Control: len = v[1] bytes, 00h meaning NFCS_T2T_CTRL_SIZE_ZERO
 *   (T2TOP RQ_T2T_MEM_027).
 * v[2] bits 7..4 (BytesLockedPerLockBit, or RFU) are not examined: no read
 * or write needs them.
 *
 * Example (T2TOP Appendix B.2): Lock Control E0h 06h 33h is start 112,
 * len 1; Memory Control E1h 0Fh 03h is start 113, len 15.
 *
 * Thread only (it logs the cause of an error at debug level); does not
 * block.
 *
 * @param type NFCS_T2T_TLV_LOCK_CTRL or NFCS_T2T_TLV_MEM_CTRL.
 * @param v    The 3 bytes of the value field, V0 first.
 * @param area Where to store the area; written only on 0.
 *
 * @retval 0       @p area holds the area.
 * @retval -EINVAL @p type is neither of the two, or a pointer is NULL.
 * @retval -EPROTO e is 0h, which is RFU (T2TOP RQ_T2T_MEM_024,
 *                 RQ_T2T_MEM_029).
 */
int nfcs_t2t_ctl_area(uint8_t type, const uint8_t v[3], struct nfcs_t2t_area *area);

/**
 * @brief Run the NDEF detection procedure.
 *
 * T2TOP RQ_T2T_NDA_011, in this order:
 * 1. READ of block NFCS_T2T_CC_BLOCK. The first 4 bytes of the answer are
 *    the CC.
 * 2. CC0 not NFCS_T2T_CC_MAGIC: -ENOENT. CC1 bits 7..4 not
 *    NFCS_T2T_CC_MAJOR: -ENOTSUP. CC3 bits 7..4 not NFCS_T2T_CC3_READ_FREE:
 *    -ENOENT. CC3 bits 3..0 are not examined here. D = CC2 x 8.
 *    KNOWN DEPARTURE: a tag whose CC3 write-access nibble is neither 0h nor
 *    Fh (RFU 1h to 7h, proprietary 8h to Eh, T2TOP section 6.1 item 4) is
 *    detected and read, as RQ_T2T_NDA_011 step 2 says, although
 *    RQ_T2T_NDA_006 with the state definitions RQ_T2T_NDA_007 to
 *    RQ_T2T_NDA_009 (CC3 00h or 0Fh) would have such a tag ignored. The
 *    document itself defines those nibble values, so such a tag is not
 *    malformed, and reading it changes nothing on it; it is still never
 *    written (nfcs_t2t_write_ndef() step 2).
 * 3. The TLV walk, from data index i = 0, reading each byte at phys(i) with
 *    the areas recorded so far, in its own sector (T2TOP RQ_T2T_NDA_013;
 *    "Sectors" in the file comment). While i < D, by the T byte at i:
 *    - NFCS_T2T_TLV_NULL: i += 1 (T2TOP RQ_T2T_MEM_032).
 *    - NFCS_T2T_TLV_TERMINATOR: -EPROTO; no NDEF Message TLV comes before
 *      it (T2TOP RQ_T2T_NDA_011 step 3, RQ_T2T_MEM_033).
 *    - NFCS_T2T_TLV_LOCK_CTRL, NFCS_T2T_TLV_MEM_CTRL: the byte at i + 1
 *      must be NFCS_T2T_CTRL_LEN (a 3-byte L field is not accepted) and
 *      i + 5 <= D, else -EPROTO. The value field (i + 2 to i + 4) is
 *      decoded by nfcs_t2t_ctl_area() (its -EPROTO is returned). Two rules
 *      on where the area starts, else -EPROTO:
 *      - CHOSEN, not a rule of the document: at or above
 *        NFCS_T2T_DATA_START, after the CC. T2TOP has the reader jump over
 *        the areas the TLVs name without a condition (RQ_T2T_MEM_004,
 *        RQ_T2T_MEM_028, RQ_T2T_NDA_012, RQ_T2T_NDA_017, RQ_T2T_NDA_021);
 *        the reason for this bound is the NOTE under T2TOP section 2.2,
 *        which places dynamic lock bytes and reserved bytes in the data
 *        areas. Its "from block 16" (also in section 2.2.3) is not taken
 *        as a limit: an area from byte address 16 on is jumped over, on
 *        read and on write, as any other.
 *      - CHOSEN, not a rule of the document: at or above phys(i + 4) + 1,
 *        the byte after its own TLV, so that the bytes already walked do
 *        not change their meaning. The TLV lies at NFCS_T2T_DATA_START or
 *        above, so this rule also refuses every area the first refuses,
 *        and one check makes both.
 *      A fifth area is -ENOTSUP, whatever it names. The area is recorded;
 *      i += 5.
 *    - NFCS_T2T_TLV_NDEF: the L field is read: one byte, or, when it is
 *      NFCS_T2T_LEN_3BYTE, that byte and a 16-bit length, most significant
 *      byte first. Any value of the 16-bit length is the length (a value
 *      below FFh is accepted). The L field must end before D, and
 *      i + 1 + Lf + length <= D, else -EPROTO. That check also refuses the
 *      length FFFFh, which is RFU (T2TOP RQ_T2T_MEM_014): D is at most
 *      NFCS_T2T_DATA_SIZE_MAX bytes. t = i, Lf and the
 *      length are recorded and the walk ends with 0. Only this first NDEF
 *      Message TLV is used (T2TOP RQ_T2T_MEM_030).
 *    - Any other value (Proprietary FDh, reserved 04h to FCh and FFh): its
 *      L field is read as for an NDEF Message TLV, with the same checks;
 *      i += 1 + Lf + length. Its value field is not read (T2TOP
 *      RQ_T2T_MEM_020).
 *    Reaching i = D: -EPROTO, no NDEF Message TLV (T2TOP RQ_T2T_NDA_011
 *    step 3). With CC2 = 00h this is the first step of the walk.
 * 4. The return to sector 0 (file comment), on every result but -EIO,
 *    -ECANCELED and -ENOTCONN; a failure of it replaces the result.
 *
 * Detection does not judge the message length beyond the checks above: a
 * length of 0 returns 0 (the tag may be INITIALIZED, T2TOP RQ_T2T_NDA_011
 * step 4).
 *
 * Thread only; blocks for its exchanges (see the file description).
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param tag Where to store what was found. Borrowed for the call; its
 *            fields are valid only on 0.
 *
 * @retval 0         An NDEF Message TLV was found; @p tag describes it, and
 *                   the tag is in sector 0.
 * @retval -EINVAL   @p fn or @p tag is NULL. Nothing was sent.
 * @retval -ENOENT   No NDEF data: CC0 is not E1h, or read access is not
 *                   granted.
 * @retval -ENOTSUP  The major version is not 1, or a fifth area was found.
 * @retval -EPROTO   The structure breaks T2TOP as listed above, a READ was
 *                   answered with NACK, a READ answer was not 16 bytes, or a
 *                   SECTOR SELECT failed so (file comment, "Selecting
 *                   sector s"), the tag's NACK to packet 1 included.
 * @retval <0        Any other error of the exchange, unchanged; from a
 *                   SECTOR SELECT, the code of its last try.
 */
int nfcs_t2t_detect(nfcs_exchange_fn fn, void *ctx, struct nfcs_t2t_tag *tag);

/**
 * @brief Read the NDEF message of a Type 2 tag.
 *
 * T2TOP section 6.4.2, in this order:
 * 1. nfcs_t2t_detect() steps 1 to 3; its errors are returned (after step 4).
 * 2. Length 0: -ENOENT (T2TOP RQ_T2T_NDA_015).
 * 3. n > @p cap: *len = n, -EMSGSIZE. No READ for the message is sent and
 *    @p msg is not written.
 * 4. The message bytes, data index t + 1 + Lf to t + Lf + n, are read with
 *    READ (T2TOP RQ_T2T_NDA_016), each in its own sector (T2TOP
 *    RQ_T2T_NDA_018), jumping over the areas, and copied to @p msg in
 *    order; *len = n.
 * 5. The return to sector 0 (file comment), on every result but -EIO,
 *    -ECANCELED and -ENOTCONN; a failure of it replaces the result, and
 *    *len and @p msg keep what steps 3 and 4 wrote.
 * The message content is not parsed.
 *
 * Thread only; blocks for at most NFCS_T2T_READ_MAX_READS() READs and
 * NFCS_T2T_READ_MAX_SELECTS() selections.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param msg Where to store the message. Borrowed for the call.
 * @param cap Bytes available at @p msg.
 * @param len Where to store the message length; written in steps 3 and 4
 *            only.
 *
 * @retval 0         @p msg holds the message, *len its length; the tag is
 *                   in sector 0.
 * @retval -EINVAL   @p fn, @p msg or @p len is NULL, or @p cap is 0.
 *                   Nothing was sent.
 * @retval -ENOENT   The tag holds no NDEF message: CC0 is not E1h, read
 *                   access is not granted, or the length is 0.
 * @retval -ENOTSUP  The major version is not 1, or a fifth area was found.
 * @retval -EPROTO   The structure breaks T2TOP, a READ was answered with
 *                   NACK, a READ answer was not 16 bytes, or a SECTOR
 *                   SELECT failed so (file comment, "Selecting sector s").
 * @retval -EMSGSIZE The message is longer than @p cap; *len holds its
 *                   length.
 * @retval <0        Any other error of the exchange, unchanged; from a
 *                   SECTOR SELECT, the code of its last try.
 */
int nfcs_t2t_read_ndef(nfcs_exchange_fn fn, void *ctx, uint8_t *msg, size_t cap, size_t *len);

/**
 * @brief Give the length of the NDEF message of a Type 2 tag.
 *
 * T2TOP section 6.4.1 (its NOTE: detection reads the stored length and does
 * not parse the message), in this order:
 * 1. nfcs_t2t_detect() steps 1 to 3; its errors are returned (after step 4).
 * 2. Length 0: -ENOENT (T2TOP RQ_T2T_NDA_011 step 4: no NDEF message).
 *    CHOSEN, as nfcs_t2t_read_ndef() step 2.
 * 3. *len = n.
 * 4. The return to sector 0 (file comment), on every result but -EIO,
 *    -ECANCELED and -ENOTCONN; a failure of it replaces the result, and *len
 *    keeps what step 3 wrote.
 * Every READ is sent for a block that detection needs (the READ rules of the
 * file comment), none for the message bytes, and no WRITE at all. The length
 * is that of nfcs_t2t_read_ndef() on the same tag; it is at most
 * NFCS_T2T_MSG_LEN_MAX.
 *
 * Thread only; blocks for the exchanges of detection, within
 * NFCS_T2T_READ_MAX_READS() READs and NFCS_T2T_READ_MAX_SELECTS() selections.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param len Where to store the message length; written in step 3 only.
 *
 * @retval 0         *len holds the message length, 1 to NFCS_T2T_MSG_LEN_MAX;
 *                   the tag is in sector 0.
 * @retval -EINVAL   @p fn or @p len is NULL. Nothing was sent.
 * @retval -ENOENT   The tag holds no NDEF message: CC0 is not E1h, read
 *                   access is not granted, or the length is 0.
 * @retval -ENOTSUP  The major version is not 1, or a fifth area was found.
 * @retval -EPROTO   As for nfcs_t2t_detect().
 * @retval <0        Any other error of the exchange, unchanged; from a
 *                   SECTOR SELECT, the code of its last try.
 */
int nfcs_t2t_ndef_len(nfcs_exchange_fn fn, void *ctx, size_t *len);

/**
 * @brief Read a byte range of the NDEF message of a Type 2 tag.
 *
 * T2TOP sections 6.4.1 and 6.4.2, over part of the message, in this order:
 * 1. nfcs_t2t_detect() steps 1 to 3; its errors are returned (after step 6).
 * 2. Length 0: -ENOENT, whatever @p offset (T2TOP RQ_T2T_NDA_015).
 * 3. @p offset past n: *msg_len = n when @p msg_len is given, and -EINVAL
 *    (after step 6), with no READ for the message (include/nfc_stack/rw.h,
 *    the edges of nfcs_ndef_payload_copy()). Otherwise m = MIN(@p cap,
 *    n - @p offset), 0 when @p offset is n.
 * 4. The message bytes @p offset to @p offset + m - 1, that is data index
 *    t + 1 + Lf + @p offset to t + Lf + @p offset + m (none when m is 0,
 *    and then no READ for the message), are read with READ
 *    (T2TOP RQ_T2T_NDA_016, here over a part of the message: a CHOSEN
 *    departure, the document speaks of the whole message), each in its own
 *    sector (RQ_T2T_NDA_018), jumping over the areas (RQ_T2T_NDA_017), and
 *    copied to @p buf in order. Every READ is sent for a block that holds a
 *    byte detection needs or a byte of the range (the READ rules of the file
 *    comment).
 * 5. *len = m, *msg_len = n when @p msg_len is given.
 * 6. The return to sector 0 (file comment), on every result but -EIO,
 *    -ECANCELED and -ENOTCONN; a failure of it replaces the result, and
 *    *len, *msg_len and @p buf keep what steps 3 to 5 wrote.
 * CHOSEN: with @p offset 0 and @p cap >= n this sends the commands
 * nfcs_t2t_read_ndef() sends on the same tag and writes the same bytes, so
 * that call can be this one with those arguments (and its -EMSGSIZE check
 * first). The message content is not parsed.
 *
 * Thread only; blocks for at most NFCS_T2T_READ_MAX_READS() READs and
 * NFCS_T2T_READ_MAX_SELECTS() selections.
 *
 * @param fn      The exchange function.
 * @param ctx     Its context, passed unchanged.
 * @param offset  First message byte to read.
 * @param buf     Where to store the bytes. Borrowed for the call. Written only
 *                in step 4, in order; an error in step 4 leaves the bytes
 *                read so far in it.
 * @param cap     Bytes available at @p buf, at least 1.
 * @param len     Where to store m; written in step 5 only.
 * @param msg_len Where to store n, or NULL; written in steps 3 and 5 only.
 *
 * @retval 0         @p buf holds the *len bytes from @p offset, *msg_len the
 *                   message length; *len is 0 when @p offset is n; the tag is
 *                   in sector 0.
 * @retval -EINVAL   @p fn, @p buf or @p len is NULL, or @p cap is 0: nothing
 *                   was sent. Or @p offset is past n (step 3).
 * @retval -ENOENT   The tag holds no NDEF message: CC0 is not E1h, read
 *                   access is not granted, or the length is 0.
 * @retval -ENOTSUP  The major version is not 1, or a fifth area was found.
 * @retval -EPROTO   As for nfcs_t2t_read_ndef().
 * @retval <0        Any other error of the exchange, unchanged; from a
 *                   SECTOR SELECT, the code of its last try.
 */
int nfcs_t2t_read_ndef_range(nfcs_exchange_fn fn, void *ctx, size_t offset, uint8_t *buf,
			     size_t cap, size_t *len, size_t *msg_len);

/**
 * @brief Write an NDEF message to a Type 2 tag.
 *
 * T2TOP section 6.4.3, in this order:
 * 1. nfcs_t2t_detect() steps 1 to 3; its errors are returned (after step 4
 *    of nfcs_t2t_detect()).
 * 2. CC3 not NFCS_T2T_CC3_RW: -EACCES (T2TOP RQ_T2T_NDA_020; the tag is
 *    READ-ONLY or its write access is proprietary or RFU).
 * 3. Lf = 1 for @p len up to NFCS_T2T_LEN_1BYTE_MAX, else 3. Room is
 *    D - t bytes (T2TOP Appendix C.4, C.10); when 1 + Lf + @p len exceeds
 *    it: -ENOSPC. A TLV after the NDEF Message TLV (a Proprietary TLV, say)
 *    does not end the room: the message may be written over it, as the NOTE
 *    at the end of T2TOP section 6.4.3 has it ("overwrites the first NDEF
 *    Message TLV and makes unusable the TLV blocks that were stored after
 *    it"). Type 5 differs: T5T Req 14.4 forbids changing such a TLV.
 * Nothing has been written when any of these returns. Each WRITE below is
 * sent in its block's sector (T2TOP RQ_T2T_NDA_023); a SECTOR SELECT
 * changes nothing in the memory. Last, the return to sector 0 (file
 * comment), on every result but -EIO, -ECANCELED and -ENOTCONN; a failure
 * of it replaces the result, and the tag holds what the WRITEs before left.
 *
 * What the tag holds afterwards, by data index, with e = t + Lf + @p len:
 * - t: NFCS_T2T_TLV_NDEF, as before;
 * - t + 1 to t + Lf: the length, @p len in one byte, or
 *   NFCS_T2T_LEN_3BYTE and @p len most significant byte first;
 * - t + Lf + 1 to e: @p msg;
 * - e + 1, only when e + 1 < D: NFCS_T2T_TLV_TERMINATOR;
 * - every other byte, areas and bytes outside the data area included: as
 *   before the call. The byte after the message is the Terminator when
 *   e + 1 < D; the bytes after that keep their old content.
 *
 * The WRITEs, each to a whole block; every byte of a block that is not
 * being set is sent with the value the tag returned for it during this
 * call (T2TOP RQ_T2T_CSE_007):
 * a. First pass, in ascending block order, once each: every block that
 *    holds data index t + 1 or any of t + Lf + 1 to e, or e + 1 when the
 *    Terminator is written. Data index t + 1 is set to 00h, the message
 *    bytes and the Terminator to their final values. With Lf = 3, data
 *    indexes t + 2 and t + 3 keep the values read.
 * b. Final pass, in descending block order: every block that holds any of
 *    data indexes t + 1 to t + Lf, with the length bytes set to their
 *    final values and all other bytes as after the first pass. The block
 *    holding t + 1 is therefore the last WRITE.
 * The number of WRITEs is the number of blocks of pass a plus the number
 * of blocks of pass b. This follows the two worked examples of T2TOP
 * (Appendix C.4: WRITE 4, 5, 4; Appendix C.10: WRITE 6, 7, 6): the length
 * goes to 00h first, then the message and the Terminator, then the real
 * length. Of Appendix C.10 the command order is followed, on the memory
 * image of Figure 6 and Appendix B.2 (Lock Control TLV E0h 06h 33h, Memory
 * Control TLV E1h 0Fh 03h). The bytes printed in Appendices C.7 to C.10
 * (Lock Control C0h 01h 31h, Memory Control C1h 0Fh 30h) do not describe
 * that image, and detection cannot tell: their Lock Control TLV names a lock
 * area at ByteAddr 24, past its own TLV, so it is recorded and jumped over;
 * it lies on the Memory Control TLV, whose value is then read as C1h 30h 03h
 * (an area of 48 bytes at ByteAddr 97), and the walk goes on at ByteAddr 27.
 * The layout found is not the one the appendix means. RQ_T2T_NDA_022 lists the Terminator (its
 * step 3) after the length update (its step 2c); the examples are followed. Until the last WRITE is
 * acknowledged, the tag reads as holding no message (length 00h); after it,
 * as holding @p msg.
 *
 * Thread only; blocks for at most NFCS_T2T_WRITE_MAX_READS() READs, the
 * WRITEs above and NFCS_T2T_WRITE_MAX_SELECTS() selections.
 *
 * @param fn  The exchange function.
 * @param ctx Its context, passed unchanged.
 * @param msg The message. Borrowed for the call. Its content is not
 *            judged.
 * @param len Its length in bytes, at least 1.
 *
 * @retval 0         The tag holds @p msg as described above, and is in
 *                   sector 0.
 * @retval -EINVAL   @p fn or @p msg is NULL, or @p len is 0. Nothing was
 *                   sent.
 * @retval -ENOENT   The tag holds no NDEF data: CC0 is not E1h, or read
 *                   access is not granted. Nothing was written.
 * @retval -ENOTSUP  The major version is not 1, or a fifth area was found.
 *                   Nothing was written.
 * @retval -EPROTO   The structure breaks T2TOP, a READ was answered with
 *                   NACK, a READ answer was not 16 bytes, a WRITE was
 *                   answered 0 with anything but an ACK: a whole byte, or,
 *                   from an exchange function that passes them up, a 4-bit
 *                   value other than ACK (see the file description), or a
 *                   SECTOR SELECT failed so (file comment, "Selecting
 *                   sector s").
 * @retval -EACCES   CC3 is not 00h (nothing was written), or the exchange
 *                   returned -EPROTO for a WRITE: the tag's NACK, or an
 *                   answer the exchange function counts as a protocol
 *                   error. When that was the first WRITE, nothing was
 *                   written.
 * @retval -ENOSPC   The message does not fit. Nothing was written.
 * @retval <0        Any other error of the exchange, unchanged; from a
 *                   SECTOR SELECT, the code of its last try.
 *
 * After an error before the first WRITE, nothing was written. After the
 * tag's NACK to the first WRITE, nothing was written either (a refused
 * WRITE is taken as not carried out). After an error that follows the first
 * acknowledged WRITE, or any other error of the first WRITE (the tag may
 * have carried it out), the old message may be gone and the tag reads as
 * holding no message (data index t + 1 is 00h), unless the failed exchange
 * was the last WRITE and the tag carried it out without its ACK arriving.
 * A failed return to sector 0 after the last WRITE was acknowledged leaves
 * the tag holding @p msg.
 */
int nfcs_t2t_write_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t *msg, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TAG_T2T_H_ */
