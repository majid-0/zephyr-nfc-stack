/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 to 7.8 (Tables 25 to 28, 37
 *          to 40), 9.5 and 9.6 (Tables 50 to 52), 15.6 (Tables 65 to 73) and 16.1 (Tables 74 to
 *          77); NFC Forum Activity 2.3 (2023-02-03) sections 6.11 to 6.14; ISO/IEC 15693-3:2019
 *          clause 8 (anticollision, slots)
 */

/* The NFC-B and NFC-V cards of the model, from a poller's side: frames without their CRC. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <nfc_stack/test/card_model.h>

#define BV_MAX ((size_t)CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX)

struct bv_rx {
	bool answered;
	bool bad;
	uint8_t data[CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX];
	size_t len;
};

static const struct nfcs_card_model_b b_id = {
	.nfcid0 = {0x08U, 0x01U, 0x02U, 0x03U},
	.app = {0xA0U, 0xA1U, 0xA2U, 0xA3U},
	.afi = 0x11U,
	.slot = 3U,
	.fsci = 5U,
	.fwi = 4U,
};

/*
 * Its SENSB_RES: Protocol Info 00h, FSCI 5 (FSC 64, which the smallest buffers hold) with
 * Protocol_Type 1, FWI 4. Tables 28 to 35.
 */
static const uint8_t sensb_iso[] = {0x50U, 0x08U, 0x01U, 0x02U, 0x03U, 0xA0U,
				    0xA1U, 0xA2U, 0xA3U, 0x00U, 0x51U, 0x40U};
static const uint8_t slpb_req[] = {0x50U, 0x08U, 0x01U, 0x02U, 0x03U};
static const uint8_t attrib_req[] = {0x1DU, 0x08U, 0x01U, 0x02U, 0x03U, 0x00U, 0x08U, 0x01U, 0x00U};

static const struct nfcs_card_model_v v_id = {
	.uid = {0x13U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U, 0x04U, 0xE0U},
	.dsfid = 0x05U,
};

static struct nfcs_card_model card;

static enum nfcs_card_model_action echo(void *user, const uint8_t *cmd, size_t n, uint8_t *rsp,
					size_t cap, size_t *bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cap);
	rsp[0] = (uint8_t)~cmd[0];
	rsp[1] = cmd[n - 1U];
	*bits = 16U;
	return NFCS_CARD_MODEL_SEND;
}

static enum nfcs_card_model_action apdu_bb(void *user, const uint8_t *cmd, size_t n, uint8_t *rsp,
					   size_t cap, size_t *len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(n);
	ARG_UNUSED(cap);
	rsp[0] = 0xBBU;
	*len = 1U;
	return NFCS_CARD_MODEL_SEND;
}

static void b_air(const uint8_t *d, size_t n, struct bv_rx *rx)
{
	(void)memset(rx, 0, sizeof(*rx));
	rx->answered =
		nfcs_card_model_rf_b(&card, d, n, rx->data, sizeof(rx->data), &rx->len, &rx->bad);
}

static void v_air(const uint8_t *d, size_t n, struct bv_rx *rx)
{
	(void)memset(rx, 0, sizeof(*rx));
	rx->answered = nfcs_card_model_rf_v(&card, d, n, false, false, rx->data, sizeof(rx->data),
					    &rx->len, &rx->bad);
}

static void v_eof(struct bv_rx *rx)
{
	(void)memset(rx, 0, sizeof(*rx));
	rx->answered = nfcs_card_model_rf_v(&card, NULL, 0U, true, false, rx->data,
					    sizeof(rx->data), &rx->len, &rx->bad);
}

static void expect_answer(const struct bv_rx *rx, const uint8_t *want, size_t n)
{
	zassert_true(rx->answered);
	zassert_false(rx->bad);
	zassert_equal(rx->len, n);
	zassert_mem_equal(rx->data, want, n);
}

static void b_iso_up(void)
{
	zassert_ok(nfcs_card_model_init_b_apdu(&card, &b_id, apdu_bb, NULL));
	nfcs_card_model_field(&card, true);
}

/* SENSB_REQ with N = 1: SENSB_RES at once; the extended byte only when PARAM b5 asks. */
ZTEST(card_model_bv, test_b_answers_sensb_req)
{
	static const uint8_t req[] = {0x05U, 0x00U, 0x00U};
	static const uint8_t req_ext[] = {0x05U, 0x00U, 0x10U};
	struct bv_rx rx;

	b_iso_up();
	b_air(req, sizeof(req), &rx);
	expect_answer(&rx, sensb_iso, sizeof(sensb_iso));
	b_air(req_ext, sizeof(req_ext), &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.len, sizeof(sensb_iso) + 1U);
	zassert_mem_equal(rx.data, sensb_iso, sizeof(sensb_iso));
	zassert_equal(rx.data[sizeof(sensb_iso)], 0x00U, "SFGI 0");
}

/* The AFI of the request is 00h or the card's own; another one sends it to IDLE. */
ZTEST(card_model_bv, test_b_afi)
{
	static const uint8_t own[] = {0x05U, 0x11U, 0x00U};
	static const uint8_t other[] = {0x05U, 0x22U, 0x00U};
	struct bv_rx rx;

	b_iso_up();
	b_air(own, sizeof(own), &rx);
	zassert_true(rx.answered);
	b_air(other, sizeof(other), &rx);
	zassert_false(rx.answered);
	b_air(slpb_req, sizeof(slpb_req), &rx);
	zassert_false(rx.answered, "IDLE again: no SLPB_RES");
}

/* The card takes slot 3: of 4 slots it answers the third SLOT_MARKER (Apn 25h); of 1, at once. */
ZTEST(card_model_bv, test_b_slots)
{
	static const uint8_t four[] = {0x05U, 0x00U, 0x02U};
	static const uint8_t one[] = {0x05U, 0x00U, 0x00U};
	static const uint8_t marker2 = 0x15U;
	static const uint8_t marker3 = 0x25U;
	struct bv_rx rx;

	b_iso_up();
	b_air(four, sizeof(four), &rx);
	zassert_false(rx.answered);
	b_air(&marker2, 1U, &rx);
	zassert_false(rx.answered);
	b_air(&marker3, 1U, &rx);
	expect_answer(&rx, sensb_iso, sizeof(sensb_iso));
	b_air(one, sizeof(one), &rx);
	zassert_true(rx.answered, "N = 1: slot 1");
}

/* SLPB_REQ: SLPB_RES, then only ALLB_REQ wakes the card (Activity 2.3 sections 6.12, 6.13). */
ZTEST(card_model_bv, test_b_sleep_and_wake)
{
	static const uint8_t sensb[] = {0x05U, 0x00U, 0x00U};
	static const uint8_t allb[] = {0x05U, 0x00U, 0x08U};
	static const uint8_t slpb_res[] = {0x00U};
	struct bv_rx rx;

	b_iso_up();
	b_air(sensb, sizeof(sensb), &rx);
	b_air(slpb_req, sizeof(slpb_req), &rx);
	expect_answer(&rx, slpb_res, sizeof(slpb_res));
	b_air(sensb, sizeof(sensb), &rx);
	zassert_false(rx.answered);
	b_air(allb, sizeof(allb), &rx);
	expect_answer(&rx, sensb_iso, sizeof(sensb_iso));
}

/* ATTRIB, an I-block to the APDU function, S(DESELECT) back to SLEEP_B (Table 73, 6.14). */
ZTEST(card_model_bv, test_b_iso_dep_session)
{
	static const uint8_t sensb[] = {0x05U, 0x00U, 0x00U};
	static const uint8_t allb[] = {0x05U, 0x00U, 0x08U};
	static const uint8_t i_block[] = {0x02U, 0xAAU};
	static const uint8_t deselect[] = {0xC2U};
	static const uint8_t wrong_id[] = {0x1DU, 0x09U, 0x01U, 0x02U, 0x03U,
					   0x00U, 0x08U, 0x01U, 0x00U};
	static const uint8_t attrib_res[] = {0x00U};
	static const uint8_t i_res[] = {0x02U, 0xBBU};
	struct nfcs_card_model_stats st;
	struct bv_rx rx;

	b_iso_up();
	b_air(sensb, sizeof(sensb), &rx);
	b_air(wrong_id, sizeof(wrong_id), &rx);
	zassert_false(rx.answered, "another NFCID0");
	b_air(attrib_req, sizeof(attrib_req), &rx);
	expect_answer(&rx, attrib_res, sizeof(attrib_res));
	b_air(sensb, sizeof(sensb), &rx);
	zassert_false(rx.answered, "CARD_EMULATOR_4B ignores a request");
	b_air(i_block, sizeof(i_block), &rx);
	expect_answer(&rx, i_res, sizeof(i_res));
	b_air(deselect, sizeof(deselect), &rx);
	expect_answer(&rx, deselect, sizeof(deselect));
	b_air(sensb, sizeof(sensb), &rx);
	zassert_false(rx.answered, "SLEEP_B");
	b_air(allb, sizeof(allb), &rx);
	zassert_true(rx.answered);
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.activations, 1U);
}

/* The DID of ATTRIB comes back in the response (Digital 2.3 Req 15.6.2.5). */
ZTEST(card_model_bv, test_b_attrib_response_carries_the_did)
{
	static const uint8_t sensb[] = {0x05U, 0x00U, 0x00U};
	uint8_t attrib[sizeof(attrib_req)];
	struct bv_rx rx;

	b_iso_up();
	b_air(sensb, sizeof(sensb), &rx);
	(void)memcpy(attrib, attrib_req, sizeof(attrib));
	attrib[8] = 0x02U;
	b_air(attrib, sizeof(attrib), &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.len, 1U);
	zassert_equal(rx.data[0], 0x02U);
}

/* Without ISO-DEP: Protocol_Type 0, no ATTRIB response, the frames go to the function. */
ZTEST(card_model_bv, test_b_without_iso_dep)
{
	static const uint8_t sensb[] = {0x05U, 0x00U, 0x00U};
	static const uint8_t frame[] = {0x3AU, 0x01U};
	static const uint8_t frame_res[] = {0xC5U, 0x01U};
	struct nfcs_card_model_stats st;
	struct bv_rx rx;

	zassert_ok(nfcs_card_model_init_b_frame(&card, &b_id, echo, NULL));
	nfcs_card_model_field(&card, true);
	b_air(frame, sizeof(frame), &rx);
	zassert_false(rx.answered, "not selected by a SENSB_RES yet");
	b_air(sensb, sizeof(sensb), &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.data[10], 0x50U, "FSCI 5, Protocol_Type 0");
	b_air(attrib_req, sizeof(attrib_req), &rx);
	zassert_false(rx.answered);
	b_air(frame, sizeof(frame), &rx);
	expect_answer(&rx, frame_res, sizeof(frame_res));
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.activations, 1U);
	zassert_true(st.commands >= 1U);
	b_air(slpb_req, sizeof(slpb_req), &rx);
	zassert_true(rx.answered, "SLPB_RES");
	b_air(frame, sizeof(frame), &rx);
	zassert_false(rx.answered);
}

/* A damaged answer is the card's fault kind: the chip is told to put a wrong EoD on it. */
ZTEST(card_model_bv, test_b_corrupt_answer_is_bad_eod)
{
	static const uint8_t sensb[] = {0x05U, 0x00U, 0x00U};
	static const uint8_t frame[] = {0x3AU, 0x01U};
	struct bv_rx rx;

	zassert_ok(nfcs_card_model_init_b_frame(&card, &b_id, echo, NULL));
	nfcs_card_model_field(&card, true);
	b_air(sensb, sizeof(sensb), &rx);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_CORRUPT, 0U, 1U);
	b_air(frame, sizeof(frame), &rx);
	zassert_true(rx.answered);
	zassert_true(rx.bad);
	b_air(frame, sizeof(frame), &rx);
	zassert_true(rx.answered);
	zassert_false(rx.bad);
}

ZTEST(card_model_bv, test_b_field_off_and_refusals)
{
	static const uint8_t sensb[] = {0x05U, 0x00U, 0x00U};
	struct nfcs_card_model_b bad = b_id;
	struct bv_rx rx;

	b_iso_up();
	nfcs_card_model_field(&card, false);
	b_air(sensb, sizeof(sensb), &rx);
	zassert_false(rx.answered, "no field, no answer");

	zassert_equal(nfcs_card_model_init_b_apdu(&card, NULL, apdu_bb, NULL), -EINVAL);
	zassert_equal(nfcs_card_model_init_b_apdu(&card, &b_id, NULL, NULL), -EINVAL);
	zassert_equal(nfcs_card_model_init_b_frame(&card, &b_id, NULL, NULL), -EINVAL);
	bad.slot = 0U;
	zassert_equal(nfcs_card_model_init_b_frame(&card, &bad, echo, NULL), -EINVAL);
	bad.slot = 17U;
	zassert_equal(nfcs_card_model_init_b_frame(&card, &bad, echo, NULL), -EINVAL);
	bad = b_id;
	bad.fsci = 9U;
	zassert_equal(nfcs_card_model_init_b_frame(&card, &bad, echo, NULL), -EINVAL);
	bad = b_id;
	bad.fwi = 15U;
	zassert_equal(nfcs_card_model_init_b_apdu(&card, &bad, apdu_bb, NULL), -EINVAL);
}

static void v_up(void)
{
	zassert_ok(nfcs_card_model_init_v_frame(&card, &v_id, echo, NULL));
	nfcs_card_model_field(&card, true);
}

/* INVENTORY_RES: RES_FLAG 00h, DSFID, the UID (Table 52). */
static void expect_inventory_res(const struct bv_rx *rx)
{
	uint8_t want[10] = {0x00U, 0x05U};

	(void)memcpy(&want[2], v_id.uid, sizeof(v_id.uid));
	expect_answer(rx, want, sizeof(want));
}

/* 1 slot mode answers at once; a mask that is not the UID's low bits keeps the card silent. */
ZTEST(card_model_bv, test_v_inventory_one_slot)
{
	static const uint8_t req[] = {0x26U, 0x01U, 0x00U};
	static const uint8_t mask_yes[] = {0x26U, 0x01U, 0x04U, 0x03U};
	static const uint8_t mask_no[] = {0x26U, 0x01U, 0x04U, 0x0FU};
	struct bv_rx rx;

	v_up();
	v_air(req, sizeof(req), &rx);
	expect_inventory_res(&rx);
	v_air(mask_yes, sizeof(mask_yes), &rx);
	expect_inventory_res(&rx);
	v_air(mask_no, sizeof(mask_no), &rx);
	zassert_false(rx.answered);
}

/* 16 slot mode: the UID's low nibble 3 is the slot; the third Isolated EoF Frame brings it. */
ZTEST(card_model_bv, test_v_inventory_sixteen_slots)
{
	static const uint8_t req[] = {0x06U, 0x01U, 0x00U};
	struct bv_rx rx;

	v_up();
	v_air(req, sizeof(req), &rx);
	zassert_false(rx.answered, "slot 0");
	v_eof(&rx);
	zassert_false(rx.answered, "slot 1");
	v_eof(&rx);
	zassert_false(rx.answered, "slot 2");
	v_eof(&rx);
	expect_inventory_res(&rx);
	v_eof(&rx);
	zassert_false(rx.answered, "slot 4");
}

/* An Isolated EoF Frame outside a round is nothing. */
ZTEST(card_model_bv, test_v_eof_outside_a_round)
{
	struct bv_rx rx;

	v_up();
	v_eof(&rx);
	zassert_false(rx.answered);
}

/* A command with the address flag goes to the function only for the card's UID. */
ZTEST(card_model_bv, test_v_commands)
{
	uint8_t addressed[12] = {0x22U, 0x20U};
	uint8_t other[12] = {0x22U, 0x20U, 0x14U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U, 0x04U, 0xE0U};
	static const uint8_t plain[] = {0x02U, 0x20U, 0x07U};
	static const uint8_t res_addr[] = {0xDDU, 0x09U};
	static const uint8_t res_plain[] = {0xFDU, 0x07U};
	struct nfcs_card_model_stats st;
	struct bv_rx rx;

	v_up();
	(void)memcpy(&addressed[2], v_id.uid, sizeof(v_id.uid));
	addressed[10] = 0x09U;
	v_air(addressed, 11U, &rx);
	expect_answer(&rx, res_addr, sizeof(res_addr));
	v_air(other, 11U, &rx);
	zassert_false(rx.answered, "another UID");
	v_air(plain, sizeof(plain), &rx);
	expect_answer(&rx, res_plain, sizeof(res_plain));
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.activations, 1U);
}

ZTEST(card_model_bv, test_v_refusals)
{
	struct nfcs_card_model_v bad = v_id;

	zassert_equal(nfcs_card_model_init_v_frame(&card, NULL, echo, NULL), -EINVAL);
	zassert_equal(nfcs_card_model_init_v_frame(&card, &v_id, NULL, NULL), -EINVAL);
	bad.uid[7] = 0xE1U;
	zassert_equal(nfcs_card_model_init_v_frame(&card, &bad, echo, NULL), -EINVAL);
}

ZTEST_SUITE(card_model_bv, NULL, NULL, NULL, NULL, NULL);
