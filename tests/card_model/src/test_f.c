/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.4 (LEN, Req 8.4.1.2) and 8.6
 *          (SENSF_REQ and SENSF_RES: Tables 42 to 46, Reqs 8.6.1.6, 8.6.1.14, 8.6.2.15,
 *          8.6.2.17, 8.6.2.19); NFC Forum Activity 2.3 (2023-02-03) sections 6.2, 6.15 and 6.18
 *          (IDLE, READY_F, CARD_EMULATOR_3)
 */

/* The NFC-F card of the model, from a poller's side: frames LEN first, without their CRC_F. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <nfc_stack/test/card_model.h>

struct f_rx {
	bool answered;
	bool bad;
	uint8_t slot;
	uint8_t data[CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX];
	size_t len;
};

/* A Type 3 Tag Platform identity: NFCID2 02FEh and six bytes (Table 46), system code 12FCh. */
static const struct nfcs_card_model_f f_id = {
	.system_code = {0x12U, 0xFCU},
	.nfcid2 = {0x02U, 0xFEU, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U},
	.pad = {0xC0U, 0xC1U, 0xC2U, 0xC3U, 0xC4U, 0xC5U, 0xC6U, 0xC7U},
	.slot = 2U,
};

/* SENSF_RES, LEN first: LEN 18, 01h, NFCID2, PAD0 to PAD2 (Table 45). */
static const uint8_t sensf_res[] = {18U,   0x01U, 0x02U, 0xFEU, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U,
				    0x06U, 0xC0U, 0xC1U, 0xC2U, 0xC3U, 0xC4U, 0xC5U, 0xC6U, 0xC7U};

static struct nfcs_card_model card;

/* A command of the card's own: LEN, its code, then data; the answer is LEN, code + 1, last byte. */
static enum nfcs_card_model_action echo_f(void *user, const uint8_t *cmd, size_t n, uint8_t *rsp,
					  size_t cap, size_t *bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cap);
	rsp[0] = 3U;
	rsp[1] = (uint8_t)(cmd[1] + 1U);
	rsp[2] = cmd[n - 1U];
	*bits = 24U;
	return NFCS_CARD_MODEL_SEND;
}

static void f_air(const uint8_t *d, size_t n, struct f_rx *rx)
{
	(void)memset(rx, 0, sizeof(*rx));
	rx->answered = nfcs_card_model_rf_f(&card, d, n, rx->data, sizeof(rx->data), &rx->len,
					    &rx->slot, &rx->bad);
}

static void f_up(void)
{
	zassert_ok(nfcs_card_model_init_f_frame(&card, &f_id, echo_f, NULL));
	nfcs_card_model_field(&card, true);
}

/* SENSF_REQ with SC FFFFh, RC 00h and one slot: the SENSF_RES without RD, in slot 0. */
ZTEST(card_model_f, test_f_answers_sensf_req)
{
	static const uint8_t req[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x00U};
	struct f_rx rx;

	f_up();
	f_air(req, sizeof(req), &rx);
	zassert_true(rx.answered);
	zassert_false(rx.bad);
	zassert_equal(rx.slot, 0U);
	zassert_equal(rx.len, sizeof(sensf_res));
	zassert_mem_equal(rx.data, sensf_res, sizeof(sensf_res));
}

/* The card's own system code is answered, another one is not (Req 8.6.1.6). */
ZTEST(card_model_f, test_f_system_code)
{
	static const uint8_t own[] = {6U, 0x00U, 0x12U, 0xFCU, 0x00U, 0x00U};
	static const uint8_t other[] = {6U, 0x00U, 0x88U, 0xB4U, 0x00U, 0x00U};
	struct f_rx rx;

	f_up();
	f_air(own, sizeof(own), &rx);
	zassert_true(rx.answered);
	f_air(other, sizeof(other), &rx);
	zassert_false(rx.answered);
}

/* RC 01h: RD, the system code MSB first (Req 8.6.2.17); RC 02h and RFU: no RD (chosen). */
ZTEST(card_model_f, test_f_request_code)
{
	static const uint8_t rc1[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x01U, 0x00U};
	static const uint8_t rc2[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x02U, 0x00U};
	static const uint8_t rc_rfu[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x07U, 0x00U};
	struct f_rx rx;

	f_up();
	f_air(rc1, sizeof(rc1), &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.len, sizeof(sensf_res) + 2U);
	zassert_equal(rx.data[0], 20U, "LEN %u", rx.data[0]);
	zassert_mem_equal(&rx.data[1], &sensf_res[1], sizeof(sensf_res) - 1U);
	zassert_equal(rx.data[18], 0x12U);
	zassert_equal(rx.data[19], 0xFCU);
	f_air(rc2, sizeof(rc2), &rx);
	zassert_equal(rx.len, sizeof(sensf_res));
	f_air(rc_rfu, sizeof(rc_rfu), &rx);
	zassert_equal(rx.len, sizeof(sensf_res));
}

/* The card takes slot 2: of 4 slots slot 2, of 2 slots slot 0, of 16 slot 2 (Table 44). */
ZTEST(card_model_f, test_f_time_slot)
{
	static const uint8_t four[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x03U};
	static const uint8_t two[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x01U};
	static const uint8_t sixteen[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x0FU};
	struct f_rx rx;

	f_up();
	f_air(four, sizeof(four), &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.slot, 2U);
	f_air(two, sizeof(two), &rx);
	zassert_equal(rx.slot, 0U);
	f_air(sixteen, sizeof(sixteen), &rx);
	zassert_equal(rx.slot, 2U);
}

/*
 * Every other frame goes to the frame function, LEN first, and its answer comes back LEN first;
 * a SENSF_REQ in CARD_EMULATOR_3 is answered and the card stays there (Activity 6.18.1.2).
 */
ZTEST(card_model_f, test_f_commands_go_to_the_function)
{
	static const uint8_t req[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x00U};
	static const uint8_t cmd[] = {4U, 0x06U, 0x01U, 0x09U};
	static const uint8_t res[] = {3U, 0x07U, 0x09U};
	struct nfcs_card_model_stats st;
	struct f_rx rx;

	f_up();
	f_air(req, sizeof(req), &rx);
	f_air(cmd, sizeof(cmd), &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.slot, 0U);
	zassert_equal(rx.len, sizeof(res));
	zassert_mem_equal(rx.data, res, sizeof(res));
	f_air(req, sizeof(req), &rx);
	zassert_true(rx.answered);
	f_air(cmd, sizeof(cmd), &rx);
	zassert_true(rx.answered);
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.activations, 1U);
	zassert_equal(st.commands, 2U);
}

/* A LEN that is not the frame's length is a Transmission Error: no answer (Req 8.4.1.2). */
ZTEST(card_model_f, test_f_wrong_len_ignored)
{
	static const uint8_t req[] = {7U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x00U};
	static const uint8_t cmd[] = {9U, 0x06U, 0x01U, 0x09U};
	struct f_rx rx;

	f_up();
	f_air(req, sizeof(req), &rx);
	zassert_false(rx.answered);
	f_air(cmd, sizeof(cmd), &rx);
	zassert_false(rx.answered);
}

/* A damaged answer is the card's fault kind: the chip puts a wrong EoD on it. */
ZTEST(card_model_f, test_f_corrupt_answer_is_bad_eod)
{
	static const uint8_t cmd[] = {4U, 0x06U, 0x01U, 0x09U};
	struct f_rx rx;

	f_up();
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_CORRUPT, 0U, 1U);
	f_air(cmd, sizeof(cmd), &rx);
	zassert_true(rx.answered);
	zassert_true(rx.bad);
	f_air(cmd, sizeof(cmd), &rx);
	zassert_true(rx.answered);
	zassert_false(rx.bad);
}

ZTEST(card_model_f, test_f_field_off_and_refusals)
{
	static const uint8_t req[] = {6U, 0x00U, 0xFFU, 0xFFU, 0x00U, 0x00U};
	struct nfcs_card_model_f bad = f_id;
	struct f_rx rx;

	f_up();
	nfcs_card_model_field(&card, false);
	f_air(req, sizeof(req), &rx);
	zassert_false(rx.answered, "no field, no answer");

	zassert_equal(nfcs_card_model_init_f_frame(&card, NULL, echo_f, NULL), -EINVAL);
	zassert_equal(nfcs_card_model_init_f_frame(&card, &f_id, NULL, NULL), -EINVAL);
	bad.slot = 16U;
	zassert_equal(nfcs_card_model_init_f_frame(&card, &bad, echo_f, NULL), -EINVAL);
}

ZTEST_SUITE(card_model_f, NULL, NULL, NULL, NULL, NULL);
