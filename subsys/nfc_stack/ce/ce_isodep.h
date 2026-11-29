/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 6.8.2, 6.9, 14.6, 14.8 and
 *          16 and Appendix B.7, B.9 (Tables 20, 54 to 63, 74 to 78, 114, 116);
 *          NFC Forum Activity 2.3 sections 6.6 and 6.10; ISO/IEC 14443-4:2018 sections 5.4,
 *          5.5, 5.6, 5.7, 7.2.2, 7.6 and 8.1
 */

/**
 * @file
 * @brief Listen-side ISO-DEP on NFC-A: RATS, PPS, blocks, S(DESELECT).
 *
 * Internal to the stack. Knows no radio: the listen engine (ce/ce_engine.c)
 * hands it each frame after activation and does what it returns. The
 * command it assembles goes to the Type 4 tag application (ce_t4t.h) of a
 * Type 4 profile, or to the handler of an APDU profile; the rules it applies
 * are those of ce.h, "Type 4 tag, activation and ISO-DEP" and "APDU
 * handler".
 */

#ifndef NFC_STACK_CE_ISODEP_H_
#define NFC_STACK_CE_ISODEP_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/ce.h>

/** FSC_T4AT,MIN of a listener, 32 bytes with CRC_A. Digital 2.3 Table 114. */
#define NFCS_CE_ISODEP_FSC_MIN   32U
/** CRC_A bytes, counted in FSC and FSD but not in a frame of rf.h. Digital 2.3 section 6.4. */
#define NFCS_CE_ISODEP_CRC_LEN   2U
/** Smallest frame, CRC_A not counted, that holds a block of FSC_T4AT,MIN. */
#define NFCS_CE_ISODEP_FRAME_MIN (NFCS_CE_ISODEP_FSC_MIN - NFCS_CE_ISODEP_CRC_LEN)

/** What the engine does with a frame. */
enum nfcs_ce_isodep_result {
	/** Send the answer; stay activated. */
	NFCS_CE_ISODEP_SEND,
	/** Send the answer (S(DESELECT)), then the sleep state. Activity Req 6.10.1.2. */
	NFCS_CE_ISODEP_SEND_SLEEP,
	/** No answer; stay in CARD_EMULATOR_4A. Activity Req 6.10.1.4. */
	NFCS_CE_ISODEP_IGNORE,
	/** No answer; the sleep state (SLP_REQ before RATS). Activity Req 6.6.1.1. */
	NFCS_CE_ISODEP_SLEEP,
	/** OTHER before RATS: no answer; idle, or sleep when woken from it. Activity Req 6.6.1.5.
	 */
	NFCS_CE_ISODEP_OTHER,
	/** No answer; the idle state (an APDU handler's NFCS_CE_GO_IDLE). */
	NFCS_CE_ISODEP_IDLE,
};

/** The answer to one frame. */
struct nfcs_ce_isodep_out {
	/** Bytes of the answer at the tx buffer, CRC_A not counted. */
	size_t len;
	/** Latest start of the answer after the frame, in microseconds. */
	uint32_t fdt_us;
	/**
	 * The answer is that of an UpdateBinary that wrote NLEN and left it above 0, and it
	 * has not gone out yet: the command's own answer, or its block sent again on R(NAK).
	 */
	bool written;
};

/**
 * @brief Fix the parameters of the ATS for a stack, and set the profile up.
 *
 * Pump thread, at nfcs_start().
 *
 * @param p         A profile of kind @ref NFCS_CE_T4T or @ref NFCS_CE_APDU on
 *                  NFC-A, with its data.
 * @param frame_max The largest frame, CRC_A not counted, that both the radio
 *                  and the stack's buffers carry.
 * @param reply_us  The radio's @ref NFCS_RF_LIMIT_REPLY_US; 0 for none.
 *
 * @retval 0        Set up.
 * @retval -ENOTSUP @p frame_max is below NFCS_CE_ISODEP_FRAME_MIN.
 * @retval -EINVAL  The message length at a Type 4 profile is above its
 *                  buffer, or an APDU profile has an ATS ce.h refuses
 *                  (nfcs_ce_ats_of(): TA(1) b4 set, historical bytes at NULL
 *                  or more than 15, FSCI or TB(1) out of range, no ATS given).
 */
int nfcs_ce_isodep_start(const struct nfcs_ce_profile *p, size_t frame_max, uint32_t reply_us);

/**
 * @brief The radio reported an activation: wait for RATS, nothing selected.
 *
 * @param p A profile given to nfcs_ce_isodep_start().
 */
void nfcs_ce_isodep_activated(const struct nfcs_ce_profile *p);

/**
 * @brief The answer of the last nfcs_ce_isodep_frame() went out.
 *
 * After it, a block sent again on R(NAK) no longer has @c written set.
 *
 * @param p A profile given to nfcs_ce_isodep_start().
 */
void nfcs_ce_isodep_sent(const struct nfcs_ce_profile *p);

/**
 * @brief Take one frame of the reader and say what to answer.
 *
 * @param p       A profile given to nfcs_ce_isodep_start().
 * @param rx      The frame, CRC_A removed.
 * @param rx_bits Bits at @p rx.
 * @param tx      The stack's answer buffer, of at least the @p frame_max
 *                given to nfcs_ce_isodep_start(). It must hold, between
 *                calls, the last block this function wrote, since a block
 *                sent again is taken from it unchanged.
 * @param out     Out: the answer, with @ref NFCS_CE_ISODEP_SEND and
 *                @ref NFCS_CE_ISODEP_SEND_SLEEP; @c written in every case.
 *
 * @return What to do.
 */
enum nfcs_ce_isodep_result nfcs_ce_isodep_frame(const struct nfcs_ce_profile *p, const uint8_t *rx,
						size_t rx_bits, uint8_t *tx,
						struct nfcs_ce_isodep_out *out);

#endif /* NFC_STACK_CE_ISODEP_H_ */
