/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.4 (CRC_A) and 6.9, Table 21
 */

/* The frame kind: the application's function after selection, its answers and its moves. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "air.h"

static struct nfcs_card_model card;
static const struct nfcs_card_model_a fr_id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x00U,
	.nfcid1 = {0x04U, 0x51U, 0x52U, 0x53U, 0x54U, 0x55U, 0x56U},
	.nfcid1_len = 7U,
};

static uint32_t calls;
static uint32_t events[4];

/* 0x01: 4-bit 0xA; 0x02: 32 bytes; 0x03: silent; 0x04: idle; 0x05: sleep; 0x06: 9 bits;
 * 0x07: 4-bit 0x0, then idle.
 */
static enum nfcs_card_model_action fr(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				      size_t rsp_cap, size_t *rsp_bits)
{
	zassert_equal(user, &calls);
	ARG_UNUSED(cmd_len);
	calls++;
	switch (cmd[0]) {
	case 0x01U:
		rsp[0] = 0x0AU;
		*rsp_bits = 4U;
		return NFCS_CARD_MODEL_SEND;
	case 0x02U:
		zassert_true(rsp_cap >= 32U);
		for (uint8_t i = 0U; i < 32U; i++) {
			rsp[i] = i;
		}
		*rsp_bits = 32U * 8U;
		return NFCS_CARD_MODEL_SEND;
	case 0x04U:
		return NFCS_CARD_MODEL_GO_IDLE;
	case 0x05U:
		return NFCS_CARD_MODEL_GO_SLEEP;
	case 0x06U:
		*rsp_bits = 9U;
		return NFCS_CARD_MODEL_SEND;
	case 0x07U:
		rsp[0] = 0x00U;
		*rsp_bits = 4U;
		return NFCS_CARD_MODEL_SEND_GO_IDLE;
	default:
		return NFCS_CARD_MODEL_SILENT;
	}
}

static void ev(void *user, enum nfcs_card_model_event e)
{
	ARG_UNUSED(user);
	events[e]++;
}

static void setup(void)
{
	calls = 0U;
	(void)memset(events, 0, sizeof(events));
	zassert_ok(nfcs_card_model_init_frame(&card, &fr_id, fr, &calls));
	nfcs_card_model_set_event_fn(&card, ev);
	nfcs_card_model_field(&card, true);
	zassert_equal(air_select(&card, &fr_id, false), 0x00);
}

static void cmd1(uint8_t c, struct air_rx *rx)
{
	air_send_crc(&card, &c, 1U, rx);
}

ZTEST(card_model_frame, test_init_checks)
{
	struct nfcs_card_model_a a = fr_id;

	zassert_equal(nfcs_card_model_init_frame(&card, &a, NULL, NULL), -EINVAL);
	a.sel_res = 0x20U;
	zassert_equal(nfcs_card_model_init_frame(&card, &a, fr, NULL), -EINVAL);
}

ZTEST(card_model_frame, test_answers)
{
	struct air_rx rx;

	setup();
	cmd1(0x01U, &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.bits, 4U);
	zassert_equal(rx.data[0] & 0x0FU, 0x0AU);
	cmd1(0x02U, &rx);
	if (!IS_ENABLED(CONFIG_TEST_SMALL_BUFFERS)) {
		zassert_true(air_is_crc_answer(&rx, 32U));
		zassert_equal(rx.data[31], 31U);
	}
	cmd1(0x06U, &rx);
	zassert_false(rx.answered, "9 bits is no answer");
	cmd1(0x03U, &rx);
	zassert_false(rx.answered);
	cmd1(0x01U, &rx);
	zassert_true(rx.answered, "silent keeps it selected");
	zassert_equal(calls, 5U);
	zassert_equal(events[NFCS_CARD_MODEL_EV_FIELD_ON], 1U);
	zassert_equal(events[NFCS_CARD_MODEL_EV_ACTIVATED], 1U);
}

ZTEST(card_model_frame, test_slp_req_not_handed_over)
{
	static const uint8_t slp[2] = {0x50U, 0x00U};
	struct air_rx rx;

	setup();
	air_send_crc(&card, slp, sizeof(slp), &rx);
	zassert_false(rx.answered);
	zassert_equal(calls, 0U);
	zassert_equal(events[NFCS_CARD_MODEL_EV_DEACTIVATED], 1U);
	cmd1(0x01U, &rx);
	zassert_false(rx.answered, "asleep");
}

ZTEST(card_model_frame, test_go_idle_and_go_sleep)
{
	struct air_rx rx;

	setup();
	cmd1(0x04U, &rx);
	zassert_false(rx.answered);
	air_short(&card, AIR_SENS_REQ, &rx);
	zassert_true(rx.answered, "IDLE answers SENS_REQ");
	zassert_equal(air_select(&card, &fr_id, false), 0x00);
	cmd1(0x05U, &rx);
	air_short(&card, AIR_SENS_REQ, &rx);
	zassert_false(rx.answered, "SLEEP does not");
	zassert_equal(events[NFCS_CARD_MODEL_EV_DEACTIVATED], 2U);
}

ZTEST(card_model_frame, test_send_then_idle)
{
	struct air_rx rx;

	setup();
	cmd1(0x07U, &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.bits, 4U);
	cmd1(0x01U, &rx);
	zassert_false(rx.answered, "IDLE after the answer");
	zassert_equal(events[NFCS_CARD_MODEL_EV_DEACTIVATED], 1U);
	zassert_equal(air_select(&card, &fr_id, false), 0x00);
	cmd1(0x01U, &rx);
	zassert_true(rx.answered);
}

ZTEST(card_model_frame, test_short_frame_after_selection_ignored)
{
	struct air_rx rx;
	const uint8_t f = 0x0FU;

	setup();
	air_send_bits(&card, &f, 4U, &rx);
	zassert_false(rx.answered);
	zassert_equal(calls, 0U);
	cmd1(0x01U, &rx);
	zassert_true(rx.answered);
}

ZTEST(card_model_frame, test_field_off_event)
{
	setup();
	nfcs_card_model_field(&card, false);
	zassert_equal(events[NFCS_CARD_MODEL_EV_FIELD_OFF], 1U);
}

ZTEST_SUITE(card_model_frame, NULL, NULL, NULL, NULL, NULL);
