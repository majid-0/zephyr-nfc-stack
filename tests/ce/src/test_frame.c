/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.1 (ALL_REQ, Table 7) and 6.9
 *          (SLP_REQ, Table 21)
 */

/* The frame handler kind: what reaches the handler, and every action it can return. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static struct {
	enum nfcs_ce_action action;
	uint8_t rsp[CONFIG_NFC_STACK_CE_FRAME_MAX];
	size_t rsp_bits;
	uint32_t advance_us;
	uint32_t busy_us;
	unsigned int calls;
	uint8_t cmd[CONFIG_NFC_STACK_CE_FRAME_MAX];
	size_t cmd_len;
	size_t rsp_cap;
	void *user;
} h;

static int user_token;

static enum nfcs_ce_action handler(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_bits)
{
	h.calls++;
	h.user = user;
	h.cmd_len = cmd_len;
	h.rsp_cap = rsp_cap;
	memcpy(h.cmd, cmd, MIN(cmd_len, sizeof(h.cmd)));
	memcpy(rsp, h.rsp, MIN(rsp_cap, sizeof(h.rsp)));
	*rsp_bits = h.rsp_bits;
	if (h.advance_us != 0U) {
		fake_rf_advance_us(&ce_fake, h.advance_us);
	}
	if (h.busy_us != 0U) {
		k_busy_wait(h.busy_us);
	}
	return h.action;
}

NFCS_CE_FRAME_A_DEFINE(card, &ce_id_t2t, handler, &user_token);
NFCS_CE_FRAME_A_DEFINE(card_no_fn, &ce_id_t2t, NULL, NULL);
NFCS_CE_FRAME_A_DEFINE(card_no_id, NULL, handler, NULL);

static const struct nfcs_discovery_cfg cfg = {.listen = &card};
/* Four bytes of payload; any value does (the test's own choice). */
static const uint8_t apdu[4] = {0x00, 0xA4, 0x04, 0x00};
/* SLP_REQ (Digital 2.3 Table 21) and ALL_REQ 52h, a 7-bit short frame (section 6.6.1, Table 7). */
static const uint8_t slp_req[2] = {0x50, 0x00};
static const uint8_t wupa[1] = {0x52};

static void before(void *f)
{
	ce_before(f);
	memset(&h, 0, sizeof(h));
	h.action = NFCS_CE_SEND;
	h.rsp[0] = 0x90;
	h.rsp[1] = 0x00;
	h.rsp_bits = 16U;
}

static void start_active(struct nfcs_stack *stack)
{
	zassert_equal(nfcs_start(stack, &cfg), 0);
	ce_activate(stack);
}

ZTEST(ce_frame, test_a_handler_and_an_identity_are_required)
{
	const struct nfcs_discovery_cfg c = {.listen = &card_no_fn};

	const struct nfcs_discovery_cfg c2 = {.listen = &card_no_id};

	zassert_equal(nfcs_start(&ce_stack, &c), -EINVAL);
	zassert_equal(nfcs_start(&ce_stack, &c2), -EINVAL, "an identity is required too");
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

ZTEST(ce_frame, test_the_handler_gets_the_payload_and_its_answer_is_sent)
{
	const struct fake_rf_sent *s;
	bool left;

	start_active(&ce_stack);
	s = ce_frame(&ce_stack, apdu, 32U, &left);
	zassert_equal(h.calls, 1U);
	zassert_equal_ptr(h.user, &user_token);
	zassert_equal(h.cmd_len, 4U);
	zassert_mem_equal(h.cmd, apdu, 4);
	zassert_equal(h.rsp_cap, CONFIG_NFC_STACK_CE_FRAME_MAX);
	zassert_not_null(s);
	zassert_false(left);
	zassert_equal(s->flags, NFCS_RF_TX_CRC);
	zassert_equal(s->tx_bits, 16U);
	zassert_mem_equal(s->tx, h.rsp, 2);
}

ZTEST(ce_frame, test_a_short_answer_is_a_short_frame)
{
	const struct fake_rf_sent *s;
	bool left;

	h.rsp[0] = 0x0A;
	h.rsp_bits = 4U;
	start_active(&ce_stack);
	s = ce_frame(&ce_stack, apdu, 32U, &left);
	zassert_not_null(s);
	zassert_equal(s->flags, NFCS_RF_SHORT_FRAME);
	zassert_equal(s->tx_bits, 4U);
}

ZTEST(ce_frame, test_a_short_answer_needs_the_rf_tier)
{
	bool left;

	h.rsp_bits = 4U;
	start_active(&ce_frame_stack);
	zassert_is_null(ce_frame(&ce_frame_stack, apdu, 32U, &left));
	zassert_false(left);
	h.rsp_bits = 16U;
	zassert_not_null(ce_frame(&ce_frame_stack, apdu, 32U, &left), "whole bytes go");
}

ZTEST(ce_frame, test_an_answer_of_a_bad_length_is_not_sent)
{
	bool left;

	start_active(&ce_stack);
	h.rsp_bits = 12U;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	h.rsp_bits = 0U;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	h.rsp_bits = (CONFIG_NFC_STACK_CE_FRAME_MAX + 1U) * 8U;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	zassert_false(left);
	zassert_equal(ce_fake.calls[FAKE_RF_OP_LISTEN_SKIP], 3U, "each frame left unanswered");
}

ZTEST(ce_frame, test_silent_and_unknown_actions_send_nothing_and_stay)
{
	bool left;

	start_active(&ce_stack);
	h.action = NFCS_CE_SILENT;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	zassert_false(left);
	h.action = (enum nfcs_ce_action)42;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	zassert_false(left);
	h.action = NFCS_CE_SEND;
	zassert_not_null(ce_frame(&ce_stack, apdu, 32U, &left));
}

ZTEST(ce_frame, test_go_idle_and_go_sleep)
{
	bool left;

	start_active(&ce_stack);
	h.action = NFCS_CE_GO_IDLE;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE);
	ce_activate(&ce_stack);
	h.action = NFCS_CE_GO_SLEEP;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP);
}

ZTEST(ce_frame, test_slp_req_and_short_frames_never_reach_the_handler)
{
	bool left;

	start_active(&ce_stack);
	zassert_is_null(ce_frame(&ce_stack, slp_req, 16U, &left));
	zassert_true(left);
	ce_activate(&ce_stack);
	zassert_is_null(ce_frame(&ce_stack, wupa, 7U, &left));
	zassert_true(left);
	zassert_equal(h.calls, 0U);
}

ZTEST(ce_frame, test_an_answer_after_the_reply_time_is_not_sent)
{
	bool left;

	start_active(&ce_stack);
	/* Past the radio's reply time by its own clock: the radio refuses (-ETIMEDOUT). */
	h.advance_us = CE_REPLY_US + 1U;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	zassert_false(left);
	zassert_equal(ce_fake.calls[FAKE_RF_OP_LISTEN_SEND], 1U);
	/* Past it by the host's clock: the stack does not even try. */
	h.advance_us = 0U;
	h.busy_us = CE_REPLY_US + 1000U;
	zassert_is_null(ce_frame(&ce_stack, apdu, 32U, &left));
	zassert_false(left);
	zassert_equal(ce_fake.calls[FAKE_RF_OP_LISTEN_SEND], 1U, "a late answer was tried");
	h.busy_us = 0U;
	zassert_not_null(ce_frame(&ce_stack, apdu, 32U, &left), "the session goes on");
}

ZTEST_SUITE(ce_frame, NULL, NULL, before, ce_after, NULL);
