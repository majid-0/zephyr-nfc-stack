/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) Tables 2 and 24 (the INS
 *          byte of UpdateBinary); NFC Forum Digital Protocol 2.3 (2021-08-03) section 16.2.2
 *          (S(WTX) requests)
 */

/**
 * @file
 * @brief The Type 4 tag model (t4t_tag.h) as the application of the ISO-DEP
 *        card model (isodep_card.h), for tests that run both together.
 *
 * The ISO-DEP model joins a command's I-blocks and hands the whole command
 * to its application function; the tag model takes one whole command APDU
 * as an nfcs_xfer. t4t_isodep_app() is the application function that turns
 * the one into the other: the command becomes @c tx, the card's answer
 * buffer becomes @c rx, and the answer is the bytes the tag model wrote.
 *
 * What cannot cross the join, and what the function does with it:
 * - An error code of t4t_tag_exchange() (a fault of kind T4T_FAULT_ERRNO,
 *   -EINVAL for an empty command, -EMSGSIZE, -EFAULT): an ISO-DEP answer
 *   carries bytes only, so the answer is empty, 0 bytes; the code is kept in
 *   @c last_ret and counted in @c errors. A test that wants a card that
 *   does not answer uses the ISO-DEP model's faults instead.
 * - rx_last_bits: an ISO-DEP answer is whole bytes; a tag model answer with
 *   a partial last byte is counted in @c partial and sent with the byte
 *   whole.
 *
 * One more thing the join adds: S(WTX) requests (Digital 2.3 section 16.2.2)
 * aimed at one command kind. Before the model answers, the function sets the
 * card config's @c wtx_answer to @c wtx_update for an UpdateBinary (INS
 * D6h, T4TOP Table 24, the second byte of the command, Table 2) and to
 * @c wtx_other for every other command. The ISO-DEP model reads
 * @c wtx_answer after its application has answered. With @c cfg NULL the
 * card config is left alone.
 *
 * Runs with the emulator's lock held, from the card model; not thread-safe
 * by itself.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_T4T_ISODEP_APP_H_
#define NFC_STACK_TESTS_SUPPORT_T4T_ISODEP_APP_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include "isodep_card.h"
#include "t4t_tag.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The join of one card and one tag model. */
struct t4t_isodep_app {
	/** The tag model that answers. */
	struct t4t_tag *tag;
	/** The card config whose @c wtx_answer is set per command; NULL to leave it. */
	struct isodep_card_config *cfg;
	/** S(WTX) requests before the answer to an UpdateBinary. */
	uint8_t wtx_update;
	/** S(WTX) requests before the answer to any other command. */
	uint8_t wtx_other;
	/** Timeout put in each nfcs_xfer; the tag model logs it and has no clock. */
	k_timeout_t timeout;
	/** Commands handed over. */
	uint32_t calls;
	/** Exchanges that returned an error; the answer was empty. */
	uint32_t errors;
	/** Answers with a partial last byte, sent whole. */
	uint32_t partial;
	/** What the last t4t_tag_exchange() returned. */
	int last_ret;
};

/**
 * @brief Set up a join: @p tag answers, @p cfg (may be NULL) gets its
 *        @c wtx_answer per command, no S(WTX), counters cleared.
 *
 * Does not touch @p cfg's application fields; the caller sets
 * @c cfg->app = t4t_isodep_app and @c cfg->app_ctx = @p app.
 *
 * @param app The join.
 * @param tag The tag model; borrowed for the join's life.
 * @param cfg The ISO-DEP card's config, or NULL.
 */
void t4t_isodep_app_init(struct t4t_isodep_app *app, struct t4t_tag *tag,
			 struct isodep_card_config *cfg);

/**
 * @brief The application function of an ISO-DEP card, of type
 *        isodep_card_app_fn: one command APDU in, the tag model's answer out.
 *
 * @param ctx A struct t4t_isodep_app.
 * @param cmd The command, all its I-blocks joined.
 * @param len Its bytes.
 * @param ans Out: the answer.
 * @param cap Bytes of room at @p ans.
 *
 * @return Bytes of the answer: the tag model's rx_len, or 0 when the
 *         exchange returned an error.
 */
size_t t4t_isodep_app(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_T4T_ISODEP_APP_H_ */
