/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 6.3, 6.10, 14.6, 14.8,
 *          16.1, 16.2 and B.7, B.9 (Figure 38; Tables 22, 23, 54 to 63, 74 to 80, 114, 116);
 *          NFC Forum Activity 2.3 (2023-02-03) sections 6.6 and 6.10
 */

/**
 * @file
 * @brief A model of the ISO-DEP layer of a Type 4A card at 106 kbit/s, from
 *        the listener's side of the documents, for tests.
 *
 * The model starts where nfca_card.h ends: the card is selected (ACTIVE_A or
 * ACTIVE_A*). It takes one poll frame (data bits, CRC_A included, and
 * whether the parity bits were right) and gives the frame it answers with,
 * as bytes, CRC_A included, and the time the answer starts. It knows
 * nothing of readers or chips; isodep_card_emul.h puts it on the emulated
 * antenna behind an nfca_card. Written to Digital Protocol 2.3 ("Digital
 * 2.3"); the Activity citations are those of Activity 2.3.
 *
 * What it does, with the rules it follows:
 * - RATS (E0h, PARAM, CRC_A; Digital 2.3 Table 54) in ACTIVE_A: the ATS, and
 *   the card is in CARD_EMULATOR_4A (Activity 2.3 Req 6.6.1.3). A RATS with
 *   DID 15 (Digital 2.3 Req 14.6.1.13) or anything else that is not a Valid
 *   RATS is not taken (ISODEP_CARD_PASS): the NFC-A model treats it as OTHER
 *   (Activity 2.3 Req 6.6.1.5). FSD from FSDI by Table 56, an RFU FSDI read
 *   as Ch (Req 14.6.1.9).
 * - Block numbers: initialised to 1 (Req 16.2.4.2), toggled on every valid
 *   I-block (Req 16.2.4.4; the model answers every one it takes) and on an
 *   R(ACK) whose number differs (Req 16.2.4.5), before the card answers.
 * - An I-block with chaining is answered with R(ACK) (Req 16.2.3.1); one
 *   without chaining ends the command, which goes to the application
 *   function; its answer goes back as I-blocks (Req 16.2.5.8), chained when
 *   it does not fit one block, each sent after an R(ACK) whose number differs
 *   from the card's (Req 16.2.5.11).
 * - R(ACK) or R(NAK) with the card's number: the last block again (Req
 *   16.2.5.9, first case: the card's last block is not acknowledged). While
 *   an S(WTX) request is pending, that last block is the request, so the
 *   card sends the same S(WTX) request again, which is what Req 16.2.6.5
 *   expects after the reader's R(NAK); with @c wtx_rblock_next it sends the
 *   block the request stood for instead (the reading of the first version of
 *   this model). R(NAK) with another number: R(ACK) (Req 16.2.5.10), also
 *   while an S(WTX) request is pending unless @c wtx_wait_nak_quiet.
 * - S(WTX) requests in place of an I-block or R(ACK) (Req 16.2.5.7), never in
 *   place of a retransmission unless @c wtx_resend; the block follows the
 *   reader's S(WTX) response, which must carry the same WTXM and power bits
 *   00b (Reqs 16.2.2.7, 16.2.2.13).
 * - S(DESELECT) request: the response, then SLEEP_A (Digital 2.3 Req
 *   16.2.7.2; Activity 2.3 Req 6.10.1.2).
 * - A Transmission Error or a Protocol Error: no answer, the state kept
 *   (Digital 2.3 Reqs 16.2.6.1, 16.2.6.2; Activity 2.3 Req 6.10.1.4). A
 *   reader block with a wrong Fixed Value in its PCB (Tables 75 to 77) is a
 *   Syntax Error (Req 1.9.3.4), so a Protocol Error. The card never sends
 *   R(NAK) (note to Req 16.2.6.2) unless a fault makes it.
 * - Every answer starts on the FDT_A,LISTEN grid, n >= 9 (Digital 2.3 Tables
 *   22 and 23), at the first grid point not before the delay configured.
 *
 * Assumptions, where the documents leave the card a choice or say nothing
 * (each a switch, a configured value, or a fixed behaviour stated here):
 * - Block numbers the card writes (Digital 2.3 section 16.2.4 does not say
 *   which number a block carries; the reading of digital_isodep.h, Block
 *   numbers): every I-block and R(ACK) the card sends carries its current
 *   number, after the toggle.
 * - @c check_bn: an I-block whose number equals the card's (so not the
 *   reader's next one) is ignored, without a toggle. Digital 2.3 section
 *   16.2.4 neither allows nor forbids it: a card that does it.
 * - @c empty_last_pe: an empty I-block without chaining after a chaining one
 *   is a Protocol Error. A fault switch: Req 16.2.3.5 has the card accept it.
 * - Req 16.2.5.11 NOTE: an R(ACK) with another number when the card's last
 *   I-block did not chain is a Protocol Error (no answer), always.
 * - A reader block longer than FSC is a Protocol Error (Req 14.6.2.10 MAY)
 *   unless @c no_fsc_check. A chaining reader I-block whose length is not FSC
 *   (Req 16.2.3.2) is counted in the stats and taken.
 * - FSC and FSD are held to 256 bytes, the size of the model's frames: FSCI
 *   and FSDI 9h and above count as 256 (Tables 56 and 60 give them 512 to
 *   4096). The reader holds FSC to 256 too (digital_isodep.h, CHOSEN).
 * - The ATS is what the test configures, so the card may announce an FSC
 *   below FSC_T4AT,MIN of Listen Mode, 32 (Req 14.6.2.13, Table 114): a card
 *   with FSCI 0h or 1h is no conforming Digital 2.3 listener, but the reader
 *   must still send by it (Req 14.6.2.11 with the Poll Mode value 16), which
 *   is why the suites use it.
 * - A reader block with PCB b4 (DID following) is ignored (Req 16.1.2.10:
 *   the default ATS says no DID support, TC(1) 00h); one with b3 (NAD) is a
 *   Protocol Error. Both are counted.
 * - A reader I-block that arrives while the card's own chain is not finished
 *   is a Protocol Error (no rule).
 * - Outside a pending S(WTX), an R(ACK) or R(NAK) with the card's number
 *   always gets the last block again (Req 16.2.5.9, first case). The second
 *   case of that requirement (the card's last block already acknowledged, so
 *   the next block is due) is not modelled: the model answers every reader
 *   block that acknowledges its last block with a new block at once, which
 *   then is its last block, so it never holds an acknowledged block without
 *   a successor. A card that does (one that counts an I-block it ignored by
 *   @c check_bn as an acknowledgement, say) is not modelled.
 * - While an S(WTX) request is pending, an R(NAK) with the other number gets
 *   R(ACK) with the card's number (Req 16.2.5.10), the request stays pending
 *   and the R(ACK) is not kept as the last block. With
 *   @c wtx_wait_nak_quiet it gets silence instead (a Protocol Error), the
 *   behaviour of the first version of this model.
 * - @c wtx_resend, an S(WTX) request in place of a retransmitted I-block or
 *   R(ACK), goes against Req 16.2.5.7. It is a fault switch: it reaches the
 *   rows of the reader's decision table (digital_isodep.h) where Timeout
 *   Errors after S(WTX) responses come with retransmitted blocks between.
 * - A second RATS in CARD_EMULATOR_4A is a Protocol Error (section 14.6 has
 *   no rule for a RATS after the ATS; read as a block, its PCB E0h is an
 *   S-block with b6 b5 = 10b, Not Allowed in Table 77): no answer.
 * - The card's chained answer: blocks of @c chunk INF bytes (FSD - 3 when 0:
 *   FSD counts PCB and CRC_A, digital_isodep.h, Block lengths), the last one
 *   shorter or equal. With @c empty_first_chain the first block of a chained
 *   answer is an empty I-block with chaining, a fault switch: Req 16.2.3.3
 *   has a chaining block carry INF.
 * - The application's answer is cut to ISODEP_CARD_MSG_MAX bytes; a command
 *   longer than that is still acknowledged, its end dropped, @c cmd_overflow
 *   counted.
 * - The card answers the first frame after the ATS whatever its time: the
 *   Req 14.8.2.2 MAY (a frame before SFGT as a Transmission Error) is not
 *   modelled, since the model has no clock; the tests measure SFGT on the
 *   air log.
 *
 * Not thread-safe: the caller serialises the calls.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_ISODEP_CARD_H_
#define NFC_STACK_TESTS_SUPPORT_ISODEP_CARD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/** RATS start byte. Digital 2.3 Table 54. */
#define ISODEP_CARD_RATS 0xE0U

/** T0 flags: TA(1), TB(1), TC(1) transmitted (b5, b6, b7). Digital 2.3 Table 59. */
#define ISODEP_CARD_T0_TA BIT(4)
#define ISODEP_CARD_T0_TB BIT(5)
#define ISODEP_CARD_T0_TC BIT(6)

/** PCB block type, b8 b7. Digital 2.3 Tables 74 to 77. */
#define ISODEP_CARD_PCB_TYPE   0xC0U
#define ISODEP_CARD_PCB_I      0x00U
#define ISODEP_CARD_PCB_R      0x80U
#define ISODEP_CARD_PCB_S      0xC0U
/** I-block b5 chaining; R-block b5 NAK. Digital 2.3 Tables 75, 76. */
#define ISODEP_CARD_PCB_CHAIN  BIT(4)
#define ISODEP_CARD_PCB_NAK    BIT(4)
/**
 * b4 DID following; b3 NAD following (I) or Fixed 0 (R, S); b2 Fixed 1; b1
 * block number (I, R) or Fixed 0 (S). Digital 2.3 Tables 75 to 77.
 */
#define ISODEP_CARD_PCB_DID    BIT(3)
#define ISODEP_CARD_PCB_NAD    BIT(2)
#define ISODEP_CARD_PCB_B2     BIT(1)
#define ISODEP_CARD_PCB_BN     BIT(0)
/** I-block b6, Fixed 0; R-block b6, Fixed 1. Digital 2.3 Tables 75, 76. */
#define ISODEP_CARD_PCB_B6     BIT(5)
#define ISODEP_CARD_PCB_R_B6   ISODEP_CARD_PCB_B6
/** S-block b6 b5: 00b DESELECT, 11b WTX. Digital 2.3 Table 77. */
#define ISODEP_CARD_PCB_S_KIND 0x30U
#define ISODEP_CARD_DESELECT   0xC2U
#define ISODEP_CARD_WTX        0xF2U
/** S(WTX) INF: power level b8 b7, WTXM b6 to b1. Digital 2.3 Tables 79, 80. */
#define ISODEP_CARD_WTXM_MASK  0x3FU

/** The longest frame the model sends or logs, CRC_A included: FSD 256 and 8 bytes more. */
#define ISODEP_CARD_FRAME_MAX 264U

/** Longest command the card assembles and longest answer it sends. */
#define ISODEP_CARD_MSG_MAX 1024U

/** Historical bytes the ATS builder holds. */
#define ISODEP_CARD_HIST_MAX 32U

/** WTXM values of one run of S(WTX) requests; the last one repeats. */
#define ISODEP_CARD_WTXM_RUN 8U

/** Frames the card logs, both ways; older ones are dropped. */
#define ISODEP_CARD_LOG_DEPTH 96U

/** The ATS the card sends. Digital 2.3 Tables 58 to 63. */
struct isodep_card_ats {
	/** Send @c raw instead of the bytes built from the fields below. */
	bool use_raw;
	/** The whole ATS, TL first, without CRC_A. */
	uint8_t raw[ISODEP_CARD_FRAME_MAX - 2U];
	/** Bytes of @c raw. */
	uint16_t raw_len;
	/** T0 sent; without it nothing but TL is sent (TL = 1). */
	bool t0;
	/** TA(1), TB(1), TC(1) sent; T0 flags them. */
	bool ta;
	bool tb;
	bool tc;
	/** FSCI, T0 b4 to b1, 0 to 15. */
	uint8_t fsci;
	/** T0 b8, RFU. */
	bool t0_b8;
	/** TA(1). */
	uint8_t ta1;
	/** FWI and SFGI of TB(1), 0 to 15 each. */
	uint8_t fwi;
	uint8_t sfgi;
	/** TC(1). */
	uint8_t tc1;
	/** Historical bytes after the interface bytes. */
	uint8_t hist[ISODEP_CARD_HIST_MAX];
	uint8_t hist_len;
	/** Added to the true length in TL, to send a wrong TL. */
	int8_t tl_delta;
};

/**
 * @brief The application above the card: one command message in, one answer
 *        message out.
 *
 * @param ctx The config's @c app_ctx.
 * @param cmd The command, all its blocks joined.
 * @param len Its bytes, 0 or more.
 * @param ans Out: the answer.
 * @param cap Bytes of room at @p ans: ISODEP_CARD_MSG_MAX.
 *
 * @return Bytes of the answer, 0 to @p cap.
 */
typedef size_t (*isodep_card_app_fn)(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans,
				     size_t cap);

/** What a card is. Borrowed for its life; the tests may change it between frames. */
struct isodep_card_config {
	/** The ATS. */
	struct isodep_card_ats ats;
	/**
	 * Earliest start of the ATS, of a block answer, of the block after an
	 * S(WTX) response, of the S(DESELECT) response, in fc after the end of
	 * the reader's frame; the answer starts at the first grid point (n >= 9)
	 * not before it. 0 for n = 9. @c wtx_delay_fc 0 means @c delay_fc.
	 */
	uint32_t ats_delay_fc;
	uint32_t delay_fc;
	uint32_t wtx_delay_fc;
	uint32_t deselect_delay_fc;
	/** INF bytes of each I-block of a chained answer; 0 for FSD - 3. */
	uint16_t chunk;
	/** The first block of a chained answer is an empty I-block with chaining. */
	bool empty_first_chain;
	/**
	 * S(WTX) requests sent in a row in place of: the first block of each
	 * answer (@c wtx_answer), each R(ACK) to a chaining reader block
	 * (@c wtx_rack), each further block of a chained answer (@c wtx_next).
	 */
	uint8_t wtx_answer;
	uint8_t wtx_rack;
	uint8_t wtx_next;
	/** WTXM of the requests of one run, first to last; the last repeats. 1 if empty. */
	uint8_t wtxm[ISODEP_CARD_WTXM_RUN];
	uint8_t wtxm_len;
	/**
	 * S(WTX) requests sent in place of each retransmission: a fault switch,
	 * against Req 16.2.5.7 (see the file comment).
	 */
	uint8_t wtx_resend;
	/**
	 * While an S(WTX) request is pending, an R-block with the card's number
	 * gets the block the request stood for, not the request again (Req
	 * 16.2.5.9 read as its second case; see the file comment).
	 */
	bool wtx_rblock_next;
	/**
	 * While an S(WTX) request is pending, an R(NAK) with the other number
	 * gets silence, not the R(ACK) of Req 16.2.5.10 (see the file comment).
	 */
	bool wtx_wait_nak_quiet;
	/** Power level indication sent in b8 b7 of S(WTX) INF; 0 (Req 16.2.2.4). */
	uint8_t wtx_power;
	/** Ignore an I-block with the card's number; see the file comment. */
	bool check_bn;
	/** An empty last I-block of a chain is a Protocol Error, against Req 16.2.3.5. */
	bool empty_last_pe;
	/** Take reader blocks longer than FSC. */
	bool no_fsc_check;
	/** The application; NULL for an echo of the command. */
	isodep_card_app_fn app;
	void *app_ctx;
};

/** @name Faults; see struct isodep_card_fault. @{ */
/** No answer. The state moves as if it had answered. */
#define ISODEP_CARD_F_SILENT    BIT(0)
/** CRC_A2 inverted. */
#define ISODEP_CARD_F_CRC       BIT(1)
/** The first parity bit inverted. */
#define ISODEP_CARD_F_PARITY    BIT(2)
/** PCB b1, the block number, inverted (CRC_A computed after). */
#define ISODEP_CARD_F_BN        BIT(3)
/** PCB replaced by @c pcb (CRC_A computed after): another kind, DID or NAD bit, Fixed Values. */
#define ISODEP_CARD_F_PCB       BIT(4)
/** The frame cut to @c cut_bytes whole bytes and @c cut_bits bits of the next, CRC as it was. */
#define ISODEP_CARD_F_SHORT     BIT(5)
/** @c extra bytes (5Ah) before CRC_A, which covers them: a longer frame, an R-block with INF. */
#define ISODEP_CARD_F_LONG      BIT(6)
/** R(NAK) with the card's number instead. */
#define ISODEP_CARD_F_RNAK      BIT(7)
/** R(ACK) with number @c bn instead. */
#define ISODEP_CARD_F_RACK      BIT(8)
/** S(DESELECT) instead. */
#define ISODEP_CARD_F_DESELECT  BIT(9)
/** An S(WTX) request with WTXM @c wtxm first; the block follows the response. */
#define ISODEP_CARD_F_WTX       BIT(10)
/** The answer starts @c late_fc later. */
#define ISODEP_CARD_F_LATE      BIT(11)
/** The answer starts @c early_fc earlier, off the grid. */
#define ISODEP_CARD_F_EARLY     BIT(12)
/** An I-block with chaining goes out without it: the answer ends there, cut off. */
#define ISODEP_CARD_F_CHAIN_END BIT(13)
/** The card leaves the field instead of answering (isodep_card_emul.h does it). */
#define ISODEP_CARD_F_LEAVE     BIT(14)
/** An I-block (no chaining, the card's number, INF 5Ah) instead: out of its turn. */
#define ISODEP_CARD_F_I_BLOCK   BIT(15)
/**
 * With ISODEP_CARD_ON_RX or ISODEP_CARD_ON_RX_I: the reader's block is lost
 * on the way, the card neither sees nor answers it.
 */
#define ISODEP_CARD_F_DEAF      BIT(16)
/**
 * PCB b4 set and the byte @c did after the PCB: a DID field (Digital 2.3
 * Figure 38, Table 78). CRC_A computed after.
 */
#define ISODEP_CARD_F_DID       BIT(17)
/**
 * PCB b3 set and the byte @c nad after the PCB (and after a DID field): a
 * NAD field (Figure 38). CRC_A computed after. Meant for I-blocks; on an
 * R-block or S-block b3 is a Fixed Value 0, so this makes a wrong one.
 */
#define ISODEP_CARD_F_NAD       BIT(18)
/** @} */

/** @name Answers a fault can be aimed at @{ */
#define ISODEP_CARD_ON_ATS      BIT(0)
/** I-blocks, R-blocks and S(WTX) requests. */
#define ISODEP_CARD_ON_BLOCK    BIT(1)
#define ISODEP_CARD_ON_DESELECT BIT(2)
#define ISODEP_CARD_ON_ANY      (BIT(3) - 1)
/** Valid reader blocks received in CARD_EMULATOR_4A (for ISODEP_CARD_F_DEAF). */
#define ISODEP_CARD_ON_RX       BIT(3)
/** Valid reader I-blocks only (for ISODEP_CARD_F_DEAF). */
#define ISODEP_CARD_ON_RX_I     BIT(4)
/** @} */

/** Fault slots: two faults can be armed at once, each counting its own matches. */
#define ISODEP_CARD_FAULTS 2U

/**
 * A fault on @c count answers in a row after @c skip of them, or, with
 * @c pattern, on match k (counted from 0 after @c skip) when bit k is set,
 * for k up to 31.
 */
struct isodep_card_fault {
	/** ISODEP_CARD_F_ flags; 0 for none. */
	uint32_t flags;
	/** ISODEP_CARD_ON_ mask. */
	uint8_t on;
	/** Matching answers to let through first. */
	uint16_t skip;
	/** Matching answers that get the fault; 0 counts as 1. Not used with @c pattern. */
	uint16_t count;
	/** Matches that get the fault, bit k for match k; 0 to use @c count. */
	uint32_t pattern;
	uint8_t pcb;
	uint8_t bn;
	uint8_t wtxm;
	uint8_t extra;
	uint8_t did;
	uint8_t nad;
	uint16_t cut_bytes;
	uint8_t cut_bits;
	uint32_t late_fc;
	uint32_t early_fc;
};

/** The card's answer. */
struct isodep_card_tx {
	/** From the end of the reader's frame to the start of the answer, in fc. */
	uint32_t delay_fc;
	/** Whole bytes, CRC_A included. */
	uint16_t len;
	/** Bits of one more partial byte, 0 to 7, sent without parity. */
	uint8_t bits;
	/** The first parity bit is inverted. */
	bool bad_parity;
	uint8_t bytes[ISODEP_CARD_FRAME_MAX + 1U];
};

/** What isodep_card_frame() did. */
enum isodep_card_result {
	/** Not taken: the card is not in CARD_EMULATOR_4A and this is not a Valid RATS. */
	ISODEP_CARD_PASS,
	/** Taken, no answer. */
	ISODEP_CARD_QUIET,
	/** Taken, @p tx is the answer. */
	ISODEP_CARD_ANSWER,
	/** S(DESELECT) taken: @p tx is the response (unless a fault silenced it); SLEEP_A. */
	ISODEP_CARD_ANSWER_SLEEP,
	ISODEP_CARD_QUIET_SLEEP,
	/** ISODEP_CARD_F_LEAVE: the card leaves the field, no answer. */
	ISODEP_CARD_LEAVE,
};

/** One frame of the log. */
struct isodep_card_log_entry {
	/** The card sent it (false: received). */
	bool tx;
	/** Received: CRC_A and parity were right. Sent: no fault damaged it. */
	bool ok;
	/** Whole bytes, CRC_A included, as on air (bits of a partial byte not counted). */
	uint16_t len;
	uint8_t bytes[ISODEP_CARD_FRAME_MAX];
};

/** Counts; cleared by isodep_card_init() and isodep_card_stats_clear(). */
struct isodep_card_stats {
	uint32_t rats;
	/** FSDI and DID of the last RATS taken. */
	uint8_t fsdi;
	uint8_t did;
	uint32_t i_blocks;
	uint32_t r_ack;
	uint32_t r_nak;
	uint32_t wtx_responses;
	uint32_t deselects;
	/** Frames with a Transmission Error, ignored. */
	uint32_t tx_errors;
	/** Blocks with a Protocol Error, ignored. */
	uint32_t proto_errors;
	/** Commands handed to the application. */
	uint32_t commands;
	/** Blocks sent again on an R-block (Req 16.2.5.9), S(WTX) requests included. */
	uint32_t retransmits;
	uint32_t wtx_requests;
	/** Answers sent, faults included, silenced ones not. */
	uint32_t answers;
	/** Reader blocks longer than FSC (Req 14.6.2.9 for the reader). */
	uint32_t fsc_over;
	/** Chaining reader I-blocks whose length is not FSC (Req 16.2.3.2). */
	uint32_t chain_len_bad;
	/** Empty last reader I-blocks after chaining (Req 16.2.3.4 SHOULD NOT). */
	uint32_t empty_last;
	/** Reader blocks with DID or NAD bit set. */
	uint32_t did_nad;
	/** Blocks ignored by the check_bn switch. */
	uint32_t bn_noncompliant;
	/** Commands longer than ISODEP_CARD_MSG_MAX. */
	uint32_t cmd_overflow;
	/** Reader blocks lost by ISODEP_CARD_F_DEAF. */
	uint32_t deaf;
	/** Length of the longest reader frame, CRC_A included. */
	uint16_t longest_rx;
};

/** One card. Fields are private but for @c stats, @c log and @c log_count; use the functions. */
struct isodep_card {
	const struct isodep_card_config *cfg;
	bool active;
	uint8_t c;
	uint16_t fsd;
	uint16_t fsc;
	bool in_chain;
	bool sending;
	bool last_i_chain;
	bool last_is_i;
	uint8_t last[ISODEP_CARD_FRAME_MAX];
	uint16_t last_len;
	bool wtx_wait;
	uint8_t wtx_m;
	uint8_t wtx_left;
	uint8_t wtx_index;
	uint8_t pending[ISODEP_CARD_FRAME_MAX];
	uint16_t pending_len;
	bool pending_i_chain;
	bool pending_is_i;
	size_t cmd_len;
	size_t ans_len;
	size_t ans_off;
	bool empty_sent;
	uint8_t cmd[ISODEP_CARD_MSG_MAX];
	uint8_t ans[ISODEP_CARD_MSG_MAX];
	struct isodep_card_fault fault[ISODEP_CARD_FAULTS];
	uint16_t fault_left[ISODEP_CARD_FAULTS];
	uint8_t fault_index[ISODEP_CARD_FAULTS];
	uint8_t fault_param;
	struct isodep_card_stats stats;
	uint32_t log_count;
	struct isodep_card_log_entry log[ISODEP_CARD_LOG_DEPTH];
};

/**
 * @brief The ATS of every test that does not choose one: T0, TA(1) 00h,
 *        TB(1) FWI 4 SFGI 0, TC(1) 00h, FSCI 8, no historical bytes.
 */
void isodep_card_ats_default(struct isodep_card_ats *ats);

/** @brief Set a card up, not in CARD_EMULATOR_4A. @p cfg is borrowed for the card's life. */
void isodep_card_init(struct isodep_card *card, const struct isodep_card_config *cfg);

/** @brief Leave CARD_EMULATOR_4A (field off, card out, a new selection). Stats and log stay. */
void isodep_card_reset(struct isodep_card *card);

/** @brief Arm a fault in slot 0 and clear slot 1; replaces faults not yet used up. */
void isodep_card_set_fault(struct isodep_card *card, const struct isodep_card_fault *fault);

/** @brief Arm a second fault, in slot 1, beside the one of isodep_card_set_fault(). */
void isodep_card_set_fault2(struct isodep_card *card, const struct isodep_card_fault *fault);

/** @brief Clear the stats and the log. */
void isodep_card_stats_clear(struct isodep_card *card);

/**
 * @brief One poll frame to a selected card.
 *
 * @param card      The card.
 * @param data      Data bits, bit 0 of data[0] first, CRC_A included.
 * @param bits      Number of data bits.
 * @param parity_ok Every whole byte came with a correct parity bit.
 * @param tx        Out: the answer, for ISODEP_CARD_ANSWER and ISODEP_CARD_ANSWER_SLEEP.
 *
 * @return What the card did.
 */
enum isodep_card_result isodep_card_frame(struct isodep_card *card, const uint8_t *data,
					  uint16_t bits, bool parity_ok, struct isodep_card_tx *tx);

/** @brief Whether the card is in CARD_EMULATOR_4A. */
bool isodep_card_active(const struct isodep_card *card);

/** @brief The card's block number now. */
uint8_t isodep_card_bn(const struct isodep_card *card);

/** @brief FSD from the last RATS, in bytes. */
uint16_t isodep_card_fsd(const struct isodep_card *card);

/**
 * @brief Log entry @p back frames ago (0 for the last), or NULL.
 */
const struct isodep_card_log_entry *isodep_card_log(const struct isodep_card *card, uint32_t back);

/**
 * @brief The bit periods of an answer: per whole byte its 8 data bits, b1
 *        first, and its odd parity bit (Digital 2.3 Req 6.3.3.1), then the
 *        bits of a partial byte without parity.
 *
 * @param tx   The answer.
 * @param sym  Out: bit period i is bit (i % 8) of sym[i / 8]; zeroed first.
 * @param size Bytes at @p sym.
 *
 * @return Bit periods, cut to what @p sym holds.
 */
uint16_t isodep_card_slots(const struct isodep_card_tx *tx, uint8_t *sym, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_ISODEP_CARD_H_ */
