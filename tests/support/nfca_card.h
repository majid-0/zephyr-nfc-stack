/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 4.1 and 6.1 to 6.7 and 6.10;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.2 to 6.10, 12.3, 12.4 and 12.6;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK);
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5 and Appendix D
 */

/**
 * @file
 * @brief A model of one NFC-A listener at 106 kbit/s, for tests.
 *
 * Written from the listen side of the documents: the NFC-A part of the
 * listener state machine of Activity 2.3 section 6 (IDLE, READY_A, READY_A',
 * READY_A'', ACTIVE_A, SLEEP_A and the starred sub-states; Requirements 6 to
 * 12), the listen-mode requirements of Digital 2.3 section 6 for SENS_REQ,
 * ALL_REQ, SDD_REQ, SEL_REQ and SLP_REQ, and for the Type 2 READ, WRITE and
 * SECTOR SELECT commands Type 2 Tag Operation 1.1 section 5 (command codes)
 * and Digital 2.3 sections 12.3 and 12.4 (frames). The ACK and NACK values
 * are those of Digital Protocol 1.0 Tables 53 and 55: later versions of
 * Digital Protocol moved the Type 2 Tag platform to the Type 2 Tag
 * specification, whose version after 1.1 is not on hand.
 *
 * The model knows frames, not readers: it takes the data bits of one poll
 * frame and gives back the bit periods of its answer, parity bits included,
 * with the time the answer starts. Field on and off reach it as events. It
 * keeps one state machine (Activity 2.3 Req 4.1.1.2).
 *
 * Interpretations where the documents leave a choice, each marked in the
 * code as well:
 * - The listener in IDLE answers SENS_REQ and ALL_REQ although it sets
 *   neither CON_LISTEN_DEP_A nor CON_LISTEN_T4ATP (Activity 2.3 Reqs 6.2.1.3
 *   and 6.2.1.4 name only those; a Type 2 platform has no parameter).
 * - An SDD_REQ whose data bits do not match is ignored and the sub-state
 *   kept (Digital 2.3 Req 6.7.2.13, "ignore"), not treated as OTHER.
 * - An SDD_REQ is taken with 16 to 48 data bits, SEL_PAR 20h to 60h (Digital
 *   2.3 Req 6.3.4.2); one of byte count 6 and a bit count other than 0 is a
 *   Syntax Error and so OTHER, which Req 6.7.1.6 allows a listener (MAY).
 * - A SEL_REQ that does not match, or whose BCC is wrong, is OTHER.
 * - An SDD_REQ or SEL_REQ of another cascade level than the sub-state's is
 *   OTHER.
 * - A frame with a parity error or a wrong CRC_A where one is due is OTHER
 *   (a Transmission Error).
 * - ACTIVE_A* takes Type 2 commands as ACTIVE_A does (Activity 2.3
 *   Req 6.6.1.4 names both states).
 * - After a Type 2 command the card stays in ACTIVE_A (ACTIVE_A*), also after
 *   a NACK, no answer or an answer to SECTOR SELECT packet 2, unless
 *   @c t2t_error_idle is set: then it follows the NOTE to Digital 2.3
 *   Req 12.6.1.2 (nfca_card_config).
 * - With its own memory, the card takes every Valid SECTOR SELECT packet 1
 *   into the SECTOR_SELECT sub-state, the one it NACKs (a memory of 1 KiB or
 *   less) as well as the one it ACKs (T2TOP 1.1 Appendix D, Requirements 1
 *   and 2: the sub-state follows the command, whatever the response). With
 *   @c t2t_error_idle the NACK then makes it fall back to IDLE (SLEEP_A), as
 *   the NOTE to Digital 2.3 Req 12.6.1.2 has a tag do after a Protocol
 *   Error; without it the card waits for packet 2. While packet 2 is due, a
 *   READ, a WRITE or a packet 1 is OTHER: no answer, back to IDLE (SLEEP_A)
 *   (Appendix D, Requirements 3).
 * - Packet 2 is a 4-byte command whose last three bytes are 00h. INFERRED:
 *   T2TOP 1.1 RQ_T2T_CSE_017 has the sender set them to 00h and says nothing
 *   of a tag that gets other values; the model takes such a 4-byte command
 *   while packet 2 is due as no Valid packet 2 (a Syntax Error in the sense
 *   of Digital 1.0 section 1) and so OTHER, with or without a hook.
 * - With a Type 2 hook, a command other than packet 2 right after an ACK to
 *   packet 1 that the hook does not answer is OTHER (T2TOP 1.1 Appendix D,
 *   Requirements 3), with or without @c t2t_error_idle. The hook may answer
 *   it, against Requirements 3. CHOSEN: with a hook only its ACK to packet 1
 *   makes the card wait for packet 2, while the card's own memory waits after
 *   its NACK too (Appendix D, Requirements 1 and 2). The hook stands for the
 *   tag and decides; the tag model behind t2t_card ends its own wait on a
 *   NACK, and the card follows it so that the two stay in step.
 * - Whether a fall-back, an OTHER or a SLP_REQ resets the sector is
 *   @c t2t_sector_kept.
 * - The first parity bit of a split SDD_RES is the odd parity of the whole
 *   byte (Digital 2.3 Req 6.3.4.5: undefined).
 * - FDT_A,LISTEN uses the last bit the poller put on air before EoF
 *   (Digital 2.3 Figure 8; Table 22 says "last data bit"): the parity bit
 *   when the frame ends on a whole byte with parity, else the last data bit
 *   (a short frame, or an SDD_REQ split inside a byte, section 6.3.4).
 * - The listener modelled is configured for the Type 2 Tag platform only:
 *   no NFC-DEP, no Type 4A, no Type 1 commands, whatever its SEL_RES says
 *   (a SEL_RES of another platform only makes it ignore Type 2 commands),
 *   unless an ISO-DEP hook (nfca_card_isodep_fn) takes its frames after
 *   selection.
 * - A configured NFCID1 is used as it is, also one that breaks Digital 2.3
 *   Req 6.7.2.5 (a single-size NFCID1 starting with 88h, the cascade tag, so
 *   that its last level starts with CT), for tests of a reader's checks.
 * - READ of a block inside the memory returns 00h for bytes past its end;
 *   a block outside it, a WRITE outside it, and SECTOR SELECT on a memory of
 *   1 KiB or less get NACK 0h. A random NFCID1's three bytes come from a
 *   seeded generator and differ from the previous ones at each regeneration.
 *
 * - A card made to miss field-on periods (nfca_card_miss_fields()) is out of
 *   the field for each of them as a whole, from its field-on edge to its
 *   field-off: a test's stand-in for a card that drops out of the field, or
 *   couples too weakly to answer, for that long. No document describes it.
 * - A card made to ignore SLP_REQ (nfca_card_ignore_slp_req()) stays in
 *   ACTIVE_A (ACTIVE_A*) on a Valid SLP_REQ, as if the frame had not reached
 *   it: a test's stand-in for an SLP_REQ lost on air, which the poller cannot
 *   see (Digital 2.3 Req 6.9.2.1), or for a card that breaks Activity 2.3
 *   Req 6.6.1.1.
 *
 * Not thread-safe: the caller serialises the calls (the emulator calls it
 * with its lock held).
 */

#ifndef NFC_STACK_TESTS_SUPPORT_NFCA_CARD_H_
#define NFC_STACK_TESTS_SUPPORT_NFCA_CARD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Longest NFCID1: 10 bytes. Digital 2.3 Req 6.6.3.3, Table 10. */
#define NFCA_CARD_NFCID1_MAX 10

/** Most bytes NFCA_CARD_FAULT_EXTRA adds. */
#define NFCA_CARD_EXTRA_MAX 4

/**
 * Bit periods of the longest answer: 16 bytes of READ data, extra bytes and
 * CRC_A, each with parity.
 */
#define NFCA_CARD_SLOTS_MAX ((16 + NFCA_CARD_EXTRA_MAX + 2) * 9)

/** SEL_RES platform bits b7 b6 at the last cascade level. Digital 2.3 Table 20. */
#define NFCA_CARD_SEL_RES_T2T     0x00U
#define NFCA_CARD_SEL_RES_T4A     0x20U
#define NFCA_CARD_SEL_RES_NFC_DEP 0x40U

/** One bit period of carrier time: 128/fc. Digital 2.3 section 3.1 (bd at 106 kbit/s). */
#define NFCA_CARD_BD_FC 128U

/**
 * FDT_A,LISTEN,MIN for n = n_A,MIN = 9: 9 bd + 84/fc after a last data bit 1,
 * 9 bd + 20/fc after a 0. Digital 2.3 Tables 22 and 23; n_A,MIN in Table 109.
 */
#define NFCA_CARD_FDT_N_MIN    9U
#define NFCA_CARD_FDT_ADD_1_FC 84U
#define NFCA_CARD_FDT_ADD_0_FC 20U

/** States of the NFC-A listener. Activity 2.3 section 6, Requirements 6 to 12. */
enum nfca_card_state {
	/** No field, or not in it: NO_REMOTE_FIELD (Activity 2.3 Req 4.1.1.5). */
	NFCA_CARD_OFF,
	NFCA_CARD_IDLE,
	/** READY_A, READY_A' and READY_A'': cascade level 1, 2, 3 expected. */
	NFCA_CARD_READY_1,
	NFCA_CARD_READY_2,
	NFCA_CARD_READY_3,
	NFCA_CARD_ACTIVE,
	NFCA_CARD_SLEEP,
};

/** Longest answer an nfca_card_t2t_fn gives in whole bytes: a READ's 16. T2TOP 1.1 Table 3. */
#define NFCA_CARD_T2T_ANSWER_MAX 16U

/**
 * @brief Answers the Type 2 commands of a card in place of its memory.
 *
 * Called with every frame the card receives in ACTIVE_A (ACTIVE_A*) that
 * is a standard frame with a correct CRC_A, other than SLP_REQ: READ, WRITE,
 * both SECTOR SELECT packets and any other command. A 4-byte command with
 * three bytes 00h right after a packet 1 the hook answered with ACK is
 * packet 2, as for the card's own memory. The card's state does not change,
 * except that a command other than those four, or any command but packet 2
 * while packet 2 is due, is OTHER when the hook gives it no answer, as
 * without the hook, and that @c t2t_error_idle applies to its answers as to the card's own. The
 * answer starts as the card's own Type 2 answers do (t2t_delay_fc), and faults on NFCA_CARD_ON_T2T
 * apply to it.
 *
 * @param ctx The config's @c t2t_ctx.
 * @param cmd The command, CRC_A removed.
 * @param len Its bytes, at least 1.
 * @param ans Out: the answer, NFCA_CARD_T2T_ANSWER_MAX bytes of room.
 *
 * @return Its length in bits: 0 for no answer; 1 to 7 for a short frame of
 *         that many bits from bit 0 of ans[0] (an ACK or NACK is 4); a
 *         multiple of 8, up to 8 x NFCA_CARD_T2T_ANSWER_MAX, for that many
 *         whole bytes, to which the card adds CRC_A. Other values are no
 *         answer.
 */
typedef uint16_t (*nfca_card_t2t_fn)(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans);

struct nfca_card_rx;

/** What an nfca_card_isodep_fn did with a frame. */
enum nfca_card_isodep {
	/** Not taken: the card handles the frame as it would without the hook. */
	NFCA_CARD_ISODEP_PASS,
	/** Taken; the card stays in ACTIVE_A (ACTIVE_A*), which stands for CARD_EMULATOR_4A. */
	NFCA_CARD_ISODEP_STAY,
	/** Taken; the card goes to SLEEP_A (S(DESELECT), Activity 2.3 Req 6.10.1.2). */
	NFCA_CARD_ISODEP_SLEEP,
};

/**
 * @brief Takes the frames of a card whose SEL_RES says ISO-DEP once it is
 *        selected: the ISO-DEP layer above the card (isodep_card.h).
 *
 * Called with every frame the card receives in ACTIVE_A (ACTIVE_A*) when its
 * SEL_RES has b6 set (Digital 2.3 Table 20: Type 4A, or NFC-DEP and Type 4A),
 * before the card looks at the frame itself, SLP_REQ included. The hook gives
 * no answer through the card: it keeps its own, for the listener that
 * registered the card with the emulator (isodep_card_emul.h). One-shot
 * faults of the card do not apply to frames it takes.
 *
 * @param ctx The config's @c isodep_ctx.
 * @param rx  The frame as the card received it, CRC_A bytes included.
 *
 * @return What the card does next.
 */
typedef enum nfca_card_isodep (*nfca_card_isodep_fn)(void *ctx, const struct nfca_card_rx *rx);

/** What a card is. Constant; borrowed by the card for its life. */
struct nfca_card_config {
	/** NFCID1, nfcid1_0 first. Ignored with @c random_nfcid1. */
	uint8_t nfcid1[NFCA_CARD_NFCID1_MAX];
	/** 4, 7 or 10. Must be 4 with @c random_nfcid1. */
	uint8_t nfcid1_len;
	/**
	 * Single-size NFCID1 with nfcid1_0 = 08h, the other three bytes made
	 * anew at each entry to IDLE from NO_REMOTE_FIELD (Digital 2.3 Table 17,
	 * Reqs 6.7.2.2, 6.7.2.3).
	 */
	bool random_nfcid1;
	/** Seed of the generator for @c random_nfcid1; any value. */
	uint32_t seed;
	/** SENS_RES, byte 1 first, any value. Digital 2.3 Tables 10 and 11. */
	uint8_t sens_res[2];
	/** SEL_RES at the last cascade level; the platform bits. Digital 2.3 Table 20. */
	uint8_t sel_res;
	/**
	 * Type 2 memory, block 0 first, a multiple of 4 bytes; NULL for none.
	 * Read and written by READ and WRITE. Borrowed.
	 */
	uint8_t *memory;
	size_t memory_size;
	/**
	 * Earliest start of a Type 2 answer, in carrier periods: the answer
	 * starts at the first FDT_A,LISTEN grid point (n >= 9) not before it.
	 * 0 for n = 9.
	 */
	uint32_t t2t_delay_fc;
	/** Answers Type 2 commands in place of @c memory when not NULL; @c memory is not used. */
	nfca_card_t2t_fn t2t_fn;
	/** Passed to @c t2t_fn. */
	void *t2t_ctx;
	/** Takes the frames after selection when not NULL and the SEL_RES says ISO-DEP. */
	nfca_card_isodep_fn isodep_fn;
	/** Passed to @c isodep_fn. */
	void *isodep_ctx;
	/**
	 * Fall back after a Type 2 error, as the NOTE to Digital 2.3
	 * Req 12.6.1.2 has a Type 2 tag do. The errors: no answer to READ, WRITE
	 * or SECTOR SELECT packet 1 (a NFCA_CARD_FAULT_SILENT included); an
	 * answer to one of them that is a Protocol Error (a 4-bit answer other
	 * than ACK; to a READ any 4-bit answer, and whole bytes other than 16,
	 * NFCA_CARD_FAULT_EXTRA included); any answer to SECTOR SELECT packet 2,
	 * whose silence alone is its acknowledgement (Digital 1.0 Req 9.8.3.3).
	 * The card then goes from ACTIVE_A to IDLE and from ACTIVE_A* to SLEEP_A,
	 * in sector 0 (T2TOP 1.1 RQ_T2T_CSE_017). A good answer to READ, WRITE or
	 * packet 1 that a fault damages on air (CRC_A, parity, cut) makes no
	 * fall. Other commands are not affected. false: the card stays in ACTIVE_A (ACTIVE_A*), as
	 * before this field existed.
	 */
	bool t2t_error_idle;
	/**
	 * The selected sector of @c memory survives every fall-back, OTHER,
	 * SLP_REQ and a new activation; only power-up resets it to 0. The
	 * reading of T2TOP 1.1 Appendix D in which a fall to IDLE is no protocol
	 * infringement (RQ_T2T_CSE_017 does not define one). It keeps the sector
	 * also when a READ, WRITE or packet 1 comes while packet 2 is due, the
	 * likeliest protocol infringement of RQ_T2T_CSE_017, which would reset
	 * it; the switch stands for a tag that departs from that reading too.
	 * false: sector 0 after each of them, as before this field existed.
	 */
	bool t2t_sector_kept;
};

/** @name Faults for the next answers that match; see struct nfca_card_fault. @{ */
/** No answer. The state machine moves as if it had answered. */
#define NFCA_CARD_FAULT_SILENT  BIT(0)
/** SDD_RES: BCC inverted. */
#define NFCA_CARD_FAULT_BCC     BIT(1)
/** An answer with CRC_A: CRC_A2 inverted. */
#define NFCA_CARD_FAULT_CRC     BIT(2)
/** The first parity bit of the answer inverted. */
#define NFCA_CARD_FAULT_PARITY  BIT(3)
/** The answer starts late_fc later than it should. */
#define NFCA_CARD_FAULT_LATE    BIT(4)
/** The answer is cut after @c cut_slots bit periods. */
#define NFCA_CARD_FAULT_CUT     BIT(5)
/**
 * SEL_RES: b3, the cascade bit, inverted, with a correct CRC_A: "complete"
 * on a level that starts with the cascade tag, "not complete" on the last
 * level. The card itself goes on by its true NFCID1. Against Digital 2.3
 * Table 20 and Req 6.7.2.9 on purpose.
 */
#define NFCA_CARD_FAULT_CASCADE BIT(6)
/**
 * The answer starts early_fc earlier than it should, off the FDT_A,LISTEN
 * grid (against Digital 2.3 Req 6.10.1.4 on purpose).
 */
#define NFCA_CARD_FAULT_EARLY   BIT(7)
/**
 * The answer carries extra_bytes more bytes (5Ah) after its own, before its
 * CRC_A if it has one, which is then computed over them: an answer longer
 * than the command allows (against Digital 2.3 Tables 9, 16, 20 on purpose).
 */
#define NFCA_CARD_FAULT_EXTRA   BIT(8)
/** SEL_RES: XORed with sel_xor, CRC_A correct (any bits, at the level aimed at). */
#define NFCA_CARD_FAULT_SEL_XOR BIT(9)
/** @} */

/** @name Answers a fault can be aimed at @{ */
#define NFCA_CARD_ON_SENS_RES BIT(0)
#define NFCA_CARD_ON_SDD_RES  BIT(1)
#define NFCA_CARD_ON_SEL_RES  BIT(2)
/** READ data, ACK or NACK. */
#define NFCA_CARD_ON_T2T      BIT(3)
#define NFCA_CARD_ON_ANY      (BIT(4) - 1)
/** @} */

/**
 * A fault: applied to the first answer of a kind in @c on (after @c skip),
 * and to the @c repeat answers of that kind that follow, then dropped.
 */
struct nfca_card_fault {
	/** NFCA_CARD_FAULT_ flags; 0 for none. */
	uint32_t flags;
	/** NFCA_CARD_ON_ mask. */
	uint8_t on;
	/** For SDD_RES and SEL_RES: only at this cascade level, 1 to 3; 0 for any. */
	uint8_t level;
	/** Further answers of a matching kind to let through first. */
	uint8_t skip;
	/** With NFCA_CARD_FAULT_LATE. */
	uint32_t late_fc;
	/** With NFCA_CARD_FAULT_EARLY. */
	uint32_t early_fc;
	/** With NFCA_CARD_FAULT_EXTRA, 1 to NFCA_CARD_EXTRA_MAX. */
	uint8_t extra_bytes;
	/** With NFCA_CARD_FAULT_SEL_XOR. */
	uint8_t sel_xor;
	/** With NFCA_CARD_FAULT_CUT. */
	uint16_t cut_slots;
	/** Further matching answers, right after the first, that get the fault too; 0 for one. */
	uint8_t repeat;
};

/** A poll frame as the listener receives it. */
struct nfca_card_rx {
	/** Data bits, bit 0 of data[0] first; CRC_A bytes as they came. */
	const uint8_t *data;
	/** Number of data bits; fewer than 8 is a short frame. */
	uint16_t bits;
	/** Every whole byte came with a correct parity bit. */
	bool parity_ok;
};

/** The listener's answer. */
struct nfca_card_tx {
	/** From the end of the poll frame to the start of the answer, in carrier periods. */
	uint32_t delay_fc;
	/** Bit periods, data and parity bits in the order they go on air. */
	uint16_t slots;
	/** Bit period i is bit (i % 8) of sym[i / 8]. */
	uint8_t sym[DIV_ROUND_UP(NFCA_CARD_SLOTS_MAX, 8)];
};

/** Counts of what the card received and did; cleared by nfca_card_init() only. */
struct nfca_card_stats {
	uint32_t frames;
	uint32_t answers;
	uint32_t sens_req;
	uint32_t all_req;
	uint32_t sdd_req;
	uint32_t sel_req;
	uint32_t slp_req;
	/** READ, WRITE and both SECTOR SELECT packets. */
	uint32_t t2t;
	/** Entries into ACTIVE_A or ACTIVE_A*. */
	uint32_t activated;
	/** Entries into SLEEP_A. */
	uint32_t slept;
	/** Frames taken as OTHER. */
	uint32_t other;
	/** Power-off to IDLE transitions. */
	uint32_t powered;
	/** Field-on edges the card saw, in the field or not. */
	uint32_t field_ons;
	/** Field-on periods it missed through nfca_card_miss_fields(). */
	uint32_t missed;
	/** Valid SLP_REQ it ignored through nfca_card_ignore_slp_req(). */
	uint32_t slp_ignored;
};

/** One card. Fields are private; use the functions below. */
struct nfca_card {
	const struct nfca_card_config *cfg;
	uint8_t nfcid1[NFCA_CARD_NFCID1_MAX];
	uint32_t rng;
	enum nfca_card_state state;
	bool starred;
	bool present;
	bool field;
	bool sector_select_pending;
	uint8_t sector;
	uint32_t miss_after;
	uint32_t miss_count;
	bool missing;
	uint32_t slp_ignore;
	struct nfca_card_fault fault;
	struct nfca_card_stats stats;
};

/**
 * @brief Set a card up: in the field, field off, so in NFCA_CARD_OFF.
 *
 * @param card The card.
 * @param cfg  What it is; borrowed for the card's life.
 */
void nfca_card_init(struct nfca_card *card, const struct nfca_card_config *cfg);

/**
 * @brief The reader's field went on or off.
 *
 * Off: every state ends in NFCA_CARD_OFF (Activity 2.3 Req 4.1.1.5). On, for
 * a card in the field: IDLE (Reqs 6.1.1.1, 6.2.1.1), with a new random NFCID1
 * (Digital 2.3 Req 6.7.2.3).
 *
 * @param card The card.
 * @param on   The field is on.
 */
void nfca_card_field(struct nfca_card *card, bool on);

/**
 * @brief The card enters (@p present true) or leaves the field.
 *
 * Leaving is NFCA_CARD_OFF. Entering a field that is on is IDLE, with a new
 * random NFCID1.
 *
 * @param card    The card.
 * @param present In the field.
 */
void nfca_card_set_present(struct nfca_card *card, bool present);

/**
 * @brief Miss some coming field-on periods, as a card that drops out of the
 *        field for that long.
 *
 * Counted by field-on edges, so a test can drop a card for exactly one poll
 * of a reader that switches the field on once per poll, without racing the
 * reader. Of the field-on periods that start after this call, the card takes
 * part in the first @p after as usual, stays in NFCA_CARD_OFF through the
 * @p count after them (as if out of the field: it answers nothing), and is
 * in the field again from the next one. Replaces an earlier call's periods
 * still to come; @p count 0 cancels. Not a behaviour of the documents: a
 * test's choice.
 *
 * @param card  The card.
 * @param after Field-on periods to take part in first.
 * @param count Field-on periods to miss.
 */
void nfca_card_miss_fields(struct nfca_card *card, uint32_t after, uint32_t count);

/** nfca_card_ignore_slp_req() @p count: every SLP_REQ from then on. */
#define NFCA_CARD_SLP_IGNORE_ALL UINT32_MAX

/**
 * @brief Ignore the next Valid SLP_REQ received in ACTIVE_A (ACTIVE_A*).
 *
 * Each one ignored leaves the card in its state, with no answer, as if the
 * frame had not reached it; stats.slp_ignored counts them. SLP_REQ in any
 * other state is not affected (OTHER there, as without this call). Against
 * Activity 2.3 Req 6.6.1.1 on purpose: a test's choice, standing for an
 * SLP_REQ lost on air. Replaces an earlier call's count; 0 cancels.
 *
 * @param card  The card.
 * @param count SLP_REQ to ignore, or NFCA_CARD_SLP_IGNORE_ALL for every one.
 */
void nfca_card_ignore_slp_req(struct nfca_card *card, uint32_t count);

/**
 * @brief Arm a fault; replaces one not yet applied in full.
 *
 * @param card  The card.
 * @param fault The fault; copied.
 */
void nfca_card_set_fault(struct nfca_card *card, const struct nfca_card_fault *fault);

/**
 * @brief One poll frame.
 *
 * @param card The card.
 * @param rx   The frame.
 * @param tx   Out: the answer, if there is one.
 *
 * @return true if the card answers.
 */
bool nfca_card_frame(struct nfca_card *card, const struct nfca_card_rx *rx,
		     struct nfca_card_tx *tx);

/** @brief The card's state. */
enum nfca_card_state nfca_card_state(const struct nfca_card *card);

/** @brief Whether the card is in a starred sub-state (it was asleep). */
bool nfca_card_starred(const struct nfca_card *card);

/**
 * @brief The card's NFCID1 now.
 *
 * @param card The card.
 * @param buf  NFCA_CARD_NFCID1_MAX bytes; nfcid1_0 first.
 *
 * @return Its length, 4, 7 or 10.
 */
uint8_t nfca_card_nfcid1(const struct nfca_card *card, uint8_t *buf);

/** @brief The counts. */
const struct nfca_card_stats *nfca_card_stats(const struct nfca_card *card);

/**
 * @brief CRC_A as the card computes it.
 *
 * Preset 6363h, no final inversion, low byte sent first (Digital 2.3
 * Req 6.4.1.3), over the polynomial x^16 + x^12 + x^5 + 1 with the register
 * shifted right, least significant bit first. The polynomial is that of
 * ISO/IEC 13239 as Zephyr's include/zephyr/sys/crc.h documents
 * crc16_ccitt(); ISO/IEC 13239 itself is not on hand, so this is an
 * assumption, the same one the reader side makes.
 *
 * @param data Payload.
 * @param len  Its bytes.
 *
 * @return The CRC_A; its low byte goes first.
 */
uint16_t nfca_card_crc_a(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_NFCA_CARD_H_ */
