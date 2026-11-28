/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1.2, 2.2.2, 5.1 to 5.4,
 *          6.1 and Appendix D; NFC Forum Digital Protocol 2.3 (2021-08-03) Reqs 12.3.1.1,
 *          12.4.1.1 and 12.6.1.2; NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55
 */

/**
 * @file
 * @brief The Type 2 tag of card emulation: one command in, one answer out.
 *
 * Internal to the stack. Knows no radio: the listen engine (ce/ce_engine.c)
 * hands it the payload of each frame after activation and sends what it
 * returns. The rules it applies are those of ce.h, "Type 2 tag".
 */

#ifndef NFC_STACK_CE_T2T_H_
#define NFC_STACK_CE_T2T_H_

#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/ce.h>

/** ACK, 4 bits. Digital 1.0 Table 55. */
#define NFCS_CE_T2T_ACK      0x0AU
/** NACK, 4 bits: 0h, one of the values of Digital 1.0 Table 53 (chosen). */
#define NFCS_CE_T2T_NACK     0x00U
/** Bits of an ACK or NACK: a 4-bit short frame. Digital 2.3 Reqs 12.3.1.1, 12.4.1.1. */
#define NFCS_CE_T2T_ACK_BITS 4U

/** What the engine does with the answer. */
enum nfcs_ce_t2t_result {
	/** Send the answer; the tag stays activated. */
	NFCS_CE_T2T_ANSWER,
	/**
	 * Send the answer (a NACK), then leave the activated state: to idle,
	 * or to sleep when woken from it. NOTE of Digital 2.3 Req 12.6.1.2.
	 */
	NFCS_CE_T2T_ANSWER_LEAVE,
	/** OTHER: send nothing and leave the activated state. T2TOP Appendix D. */
	NFCS_CE_T2T_OTHER,
	/**
	 * Send the answer (the ACK of a WRITE); the tag stays activated. Only once
	 * it is sent does nfcs_ce_t2t_write() carry out the WRITE: a WRITE whose
	 * ACK a radio cannot send leaves the image as it was (a chosen behaviour).
	 */
	NFCS_CE_T2T_ANSWER_WRITE,
};

/**
 * @brief Read the dynamic lock layout from the image (ce.h, "Type 2 tag").
 *
 * Called by nfcs_start() before the first command, and again for each start.
 * The layout stays as read until nfcs_ce_t2t_stop(), whatever a reader writes
 * to the CC. Before it, no dynamic lock bit locks anything.
 *
 * @param p A profile of kind @ref NFCS_CE_T2T.
 */
void nfcs_ce_t2t_start(const struct nfcs_ce_profile *p);

/** Forget the layout; called by nfcs_stop(). @param p A profile of kind @ref NFCS_CE_T2T. */
void nfcs_ce_t2t_stop(const struct nfcs_ce_profile *p);

/**
 * @brief Answer one command of a reader.
 *
 * @param p        A profile of kind @ref NFCS_CE_T2T.
 * @param cmd      The payload, CRC_A removed.
 * @param cmd_bits Bits at @p cmd.
 * @param rsp      Where to write the answer, at least 16 bytes.
 * @param rsp_bits Out: bits of the answer; 4 for an ACK or NACK, 128 for a
 *                 READ Response. Not written for @ref NFCS_CE_T2T_OTHER.
 *
 * @return What to do with the answer.
 */
enum nfcs_ce_t2t_result nfcs_ce_t2t_command(const struct nfcs_ce_profile *p, const uint8_t *cmd,
					    size_t cmd_bits, uint8_t *rsp, size_t *rsp_bits);

/**
 * @brief Carry out the WRITE of @ref NFCS_CE_T2T_ANSWER_WRITE, once its ACK is sent.
 *
 * @param p   The profile of that call.
 * @param cmd The payload of that call, unchanged.
 */
void nfcs_ce_t2t_write(const struct nfcs_ce_profile *p, const uint8_t *cmd);

#endif /* NFC_STACK_CE_T2T_H_ */
