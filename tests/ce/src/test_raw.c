/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3.2 and 6.3.3 (Short and
 *          Standard Frames, odd parity), 6.6.2 (ALL_REQ, Table 7) and 6.9 (SLP_REQ, Table 21)
 */

/* The raw kind: frames with their parity bits to the handler and back, through the engine. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static struct {
	enum nfcs_ce_action action;
	uint8_t rsp[CONFIG_NFC_STACK_CE_FRAME_MAX];
	uint8_t rsp_par[(CONFIG_NFC_STACK_CE_FRAME_MAX + 7) / 8];
	size_t rsp_bits;
	unsigned int calls;
	uint8_t cmd[CONFIG_NFC_STACK_CE_FRAME_MAX];
	uint8_t cmd_par[(CONFIG_NFC_STACK_CE_FRAME_MAX + 7) / 8];
	size_t cmd_bits;
	size_t rsp_cap;
	bool rsp_par_clear;
	void *user;
} h;

static int user_token;

static enum nfcs_ce_action handler(void *user, const uint8_t *cmd, const uint8_t *cmd_par,
				   size_t cmd_bits, uint8_t *rsp, uint8_t *rsp_par, size_t rsp_cap,
				   size_t *rsp_bits)
{
	h.calls++;
	h.user = user;
	h.cmd_bits = cmd_bits;
	h.rsp_cap = rsp_cap;
	memcpy(h.cmd, cmd, DIV_ROUND_UP(cmd_bits, 8U));
	memcpy(h.cmd_par, cmd_par, sizeof(h.cmd_par));
	h.rsp_par_clear = true;
	for (size_t i = 0; i < sizeof(h.rsp_par); i++) {
		h.rsp_par_clear = h.rsp_par_clear && (rsp_par[i] == 0U);
	}
	memcpy(rsp, h.rsp, MIN(rsp_cap, sizeof(h.rsp)));
	memcpy(rsp_par, h.rsp_par, sizeof(h.rsp_par));
	*rsp_bits = h.rsp_bits;
	return h.action;
}

NFCS_CE_RAW_A_DEFINE(raw_card, &ce_id_t2t, handler, &user_token);
NFCS_CE_RAW_A_DEFINE(raw_card_no_fn, &ce_id_t2t, NULL, NULL);

static const struct nfcs_discovery_cfg cfg = {.listen = &raw_card};
/* Three bytes and their parity bits: 1, 0, 1 (the test's own choice, any value does). */
static const uint8_t cmd3[3] = {0x60, 0x08, 0x3B};
static const uint8_t cmd3_par = 0x05;
/* SLP_REQ (Digital 2.3 Table 21) and ALL_REQ 52h, a 7-bit short frame (section 6.6.2). */
static const uint8_t slp_req[2] = {0x50, 0x00};
static const uint8_t wupa[1] = {0x52};

static void before(void *f)
{
	ce_before(f);
	memset(&h, 0, sizeof(h));
	h.action = NFCS_CE_SEND;
	h.rsp[0] = 0xA2;
	h.rsp[1] = 0x5C;
	h.rsp_par[0] = 0x02;
	h.rsp_bits = 16U;
}

static void start_active(void)
{
	zassert_equal(nfcs_start(&ce_raw_stack, &cfg), 0);
	zassert_equal(ce_fake.listen_flags, NFCS_RF_CALLER_PARITY, "listening without it");
	ce_activate(&ce_raw_stack);
}

/* The reader sends @p bits of @p data with parity bits @p par; returns what was sent back. */
static const struct fake_rf_sent *raw_frame(const uint8_t *data, size_t bits, uint8_t par,
					    bool *left)
{
	struct fake_rf_step s = {.kind = FAKE_RF_STEP_FRAME, .bits = bits};
	struct nfcs_event evt;
	size_t before_n = ce_fake.sent_total;
	int ret;

	memcpy(s.data, data, DIV_ROUND_UP(bits, 8U));
	s.par[0] = par;
	fake_rf_push_step(&ce_fake, &s);
	ret = nfcs_process(&ce_raw_stack, &evt, K_NO_WAIT);
	*left = false;
	if (ret == 0) {
		zassert_equal(evt.type, NFCS_EVT_CE_DEACTIVATED, "event %d", evt.type);
		*left = true;
	} else {
		zassert_equal(ret, -EAGAIN, "process: %d", ret);
	}
	if (ce_fake.sent_total == before_n) {
		return NULL;
	}
	zassert_equal(ce_fake.sent_total, before_n + 1U, "more than one answer");
	return fake_rf_sent_frame(&ce_fake, before_n);
}

ZTEST(ce_raw, test_a_handler_and_the_radio_feature_are_required)
{
	const struct nfcs_discovery_cfg c = {.listen = &raw_card_no_fn};

	zassert_equal(nfcs_start(&ce_raw_stack, &c), -EINVAL);
	/* Collision resolution and the RF tier, but no caller parity. */
	zassert_equal(nfcs_start(&ce_stack, &cfg), -ENOTSUP);
	/* The frame tier only. */
	zassert_equal(nfcs_start(&ce_frame_stack, &cfg), -ENOTSUP);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

ZTEST(ce_raw, test_the_handler_gets_bits_and_parity_and_its_answer_is_sent)
{
	const struct fake_rf_sent *s;
	bool left;

	start_active();
	s = raw_frame(cmd3, 24U, cmd3_par, &left);
	zassert_equal(h.calls, 1U);
	zassert_equal_ptr(h.user, &user_token);
	zassert_equal(h.cmd_bits, 24U);
	zassert_mem_equal(h.cmd, cmd3, sizeof(cmd3));
	zassert_equal(h.cmd_par[0] & 0x07U, cmd3_par);
	zassert_equal(h.rsp_cap, CONFIG_NFC_STACK_CE_FRAME_MAX);
	zassert_true(h.rsp_par_clear, "parity buffer not cleared before the call");
	zassert_not_null(s);
	zassert_false(left);
	/* The handler's parity bits, no CRC_A added. */
	zassert_equal(s->flags, NFCS_RF_CALLER_PARITY);
	zassert_equal(s->tx_bits, 16U);
	zassert_mem_equal(s->tx, h.rsp, 2);
	zassert_equal(s->tx_par[0] & 0x03U, 0x02U);
}

ZTEST(ce_raw, test_a_four_bit_answer_is_a_short_frame)
{
	const struct fake_rf_sent *s;
	bool left;

	h.rsp[0] = 0x0A;
	h.rsp_bits = 4U;
	start_active();
	s = raw_frame(cmd3, 24U, cmd3_par, &left);
	zassert_not_null(s);
	zassert_equal(s->flags, NFCS_RF_SHORT_FRAME);
	zassert_equal(s->tx_bits, 4U);
	zassert_equal(s->tx[0] & 0x0FU, 0x0AU);
}

ZTEST(ce_raw, test_every_frame_reaches_the_handler)
{
	const struct fake_rf_sent *s;
	bool left;

	h.action = NFCS_CE_SILENT;
	start_active();
	/* A short frame: no OTHER rule, the handler decides. */
	s = raw_frame(wupa, 7U, 0U, &left);
	zassert_is_null(s);
	zassert_false(left);
	zassert_equal(h.calls, 1U);
	zassert_equal(h.cmd_bits, 7U);
	zassert_equal(h.cmd[0] & 0x7FU, 0x52U);
	/* SLP_REQ as the radio delivers it (no auto sleep): the handler's too. */
	s = raw_frame(slp_req, 16U, 0x03U, &left);
	zassert_is_null(s);
	zassert_false(left);
	zassert_equal(h.calls, 2U);
	zassert_equal(h.cmd_bits, 16U);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_ACTIVE);
}

ZTEST(ce_raw, test_the_actions_move_the_card)
{
	const struct fake_rf_sent *s;
	bool left;

	start_active();
	h.action = NFCS_CE_GO_SLEEP;
	s = raw_frame(cmd3, 24U, cmd3_par, &left);
	zassert_is_null(s);
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP);

	ce_activate(&ce_raw_stack);
	h.action = NFCS_CE_GO_IDLE;
	s = raw_frame(cmd3, 24U, cmd3_par, &left);
	zassert_is_null(s);
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE);

	ce_activate(&ce_raw_stack);
	/* An answer of a bit count that is no frame: nothing sent, still active. */
	h.action = NFCS_CE_SEND;
	h.rsp_bits = 12U;
	s = raw_frame(cmd3, 24U, cmd3_par, &left);
	zassert_is_null(s);
	zassert_false(left);
	/* Longer than the buffer: likewise. */
	h.rsp_bits = 8U * (CONFIG_NFC_STACK_CE_FRAME_MAX + 1U);
	s = raw_frame(cmd3, 24U, cmd3_par, &left);
	zassert_is_null(s);
	h.action = (enum nfcs_ce_action)99;
	h.rsp_bits = 16U;
	s = raw_frame(cmd3, 24U, cmd3_par, &left);
	zassert_is_null(s);
	zassert_false(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_ACTIVE);
	zassert_equal(h.calls, 5U);
}

ZTEST_SUITE(ce_raw, NULL, NULL, before, ce_after, NULL);
