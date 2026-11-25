/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3 to 6.9, Tables 6, 10, 16,
 *          17, 20 and 21; ISO/IEC 14443-3:2018 Annex B (the CRC_A of 50h 00h)
 */

/* NFC-A on air: detection, collision resolution at each NFCID1 size, SLP_REQ and wake-up. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "air.h"

static uint8_t mem[64];
static struct nfcs_card_model card;

static struct nfcs_card_model_a id(uint8_t len)
{
	struct nfcs_card_model_a a = {.sens_res = {0x44U, 0x00U}, .sel_res = 0x00U};

	for (uint8_t i = 0U; i < len; i++) {
		a.nfcid1[i] = (uint8_t)(0x04U + i * 0x11U);
	}
	a.nfcid1_len = len;
	return a;
}

ZTEST(card_model_nfca, test_crc_of_slp_req)
{
	static const uint8_t slp[2] = {0x50U, 0x00U};
	uint8_t c[2];

	/* ISO/IEC 14443-3 Annex B.3 example: 00h 00h gives 1EA0h, low byte first. */
	air_crc((const uint8_t[]){0x00U, 0x00U}, 2U, c);
	zassert_equal(c[0], 0xA0U);
	zassert_equal(c[1], 0x1EU);
	air_crc(slp, 2U, c);
	zassert_equal(c[0], 0x57U);
	zassert_equal(c[1], 0xCDU);
}

ZTEST(card_model_nfca, test_init_checks_identity)
{
	struct nfcs_card_model_a a = id(5U);

	zassert_equal(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false), -EINVAL);
	a = id(4U);
	a.sel_res = 0x20U;
	zassert_equal(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false), -EINVAL,
		      "a Type 2 tag does not say ISO-DEP");
	a = id(4U);
	zassert_equal(nfcs_card_model_init_t2t(&card, &a, mem, 30U, false), -EINVAL);
	zassert_equal(nfcs_card_model_init_t2t(&card, &a, NULL, 64U, false), -EINVAL);
	zassert_ok(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false));
}

ZTEST(card_model_nfca, test_no_field_no_answer)
{
	const struct nfcs_card_model_a a = id(4U);
	struct air_rx rx;

	zassert_ok(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false));
	air_short(&card, AIR_SENS_REQ, &rx);
	zassert_false(rx.answered);
}

ZTEST(card_model_nfca, test_select_each_size)
{
	static const uint8_t sizes[3] = {4U, 7U, 10U};

	for (size_t i = 0U; i < ARRAY_SIZE(sizes); i++) {
		const struct nfcs_card_model_a a = id(sizes[i]);
		struct nfcs_card_model_stats st;

		zassert_ok(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false));
		nfcs_card_model_field(&card, true);
		zassert_equal(air_select(&card, &a, false), 0x00, "size %u", sizes[i]);
		nfcs_card_model_stats_get(&card, &st);
		zassert_equal(st.activations, 1U);
		zassert_equal(st.field_ons, 1U);
	}
}

ZTEST(card_model_nfca, test_wrong_sel_req_is_ignored)
{
	const struct nfcs_card_model_a a = id(4U);
	uint8_t req[7] = {0x93U, 0x70U, 0x01U, 0x02U, 0x03U, 0x04U, 0x04U};
	struct air_rx rx;

	zassert_ok(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false));
	nfcs_card_model_field(&card, true);
	air_short(&card, AIR_SENS_REQ, &rx);
	zassert_true(rx.answered);
	air_send_crc(&card, req, sizeof(req), &rx);
	zassert_false(rx.answered, "another NFCID1");
	(void)memcpy(&req[2], a.nfcid1, 4);
	req[6] = (uint8_t)(a.nfcid1[0] ^ a.nfcid1[1] ^ a.nfcid1[2] ^ a.nfcid1[3]);
	air_send_bits(&card, req, sizeof(req) * 8U, &rx);
	zassert_false(rx.answered, "no CRC_A");
	air_send_crc(&card, req, sizeof(req), &rx);
	zassert_true(air_is_crc_answer(&rx, 1U));
	zassert_equal(rx.data[0], 0x00U);
}

/*
 * Digital 2.3 Table 12: an SDD_REQ whose NVB says the bits a reader knows. The card answers
 * with the rest of its NFCID1 CL1 and BCC if those bits are its first ones, and says nothing
 * if they are not (several cards on one antenna: the reader resolves the collision).
 */
ZTEST(card_model_nfca, test_split_sdd_req_answers_the_rest)
{
	const struct nfcs_card_model_a a = id(4U);
	const uint8_t bcc = (uint8_t)(a.nfcid1[0] ^ a.nfcid1[1] ^ a.nfcid1[2] ^ a.nfcid1[3]);
	uint8_t whole[5];
	uint8_t tx[AIR_MAX];
	size_t first = 0U;
	size_t end = 0U;
	struct air_rx rx;
	uint8_t req[7];

	(void)memcpy(whole, a.nfcid1, 4);
	whole[4] = bcc;
	zassert_ok(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false));
	nfcs_card_model_field(&card, true);
	air_short(&card, AIR_SENS_REQ, &rx);
	zassert_true(rx.answered);

	/* One whole byte known (NVB 30h): the other three and BCC, 32 bits. */
	req[0] = 0x93U;
	req[1] = 0x30U;
	req[2] = a.nfcid1[0];
	air_send_bits(&card, req, 24U, &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.bits, 32U);
	zassert_mem_equal(rx.data, &whole[1], 4);

	/* Four bits of the next byte known as well (NVB 34h): the rest of that byte on. */
	req[1] = 0x34U;
	req[3] = (uint8_t)(a.nfcid1[1] & 0x0FU);
	air_send_bits(&card, req, 28U, &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.bits, 28U);
	/* Bit 0 of the answer is the bit after the last one the reader sent: bit 12 of the 5 bytes.
	 */
	zassert_equal(rx.data[0] & 0x0FU, a.nfcid1[1] >> 4);
	zassert_equal(rx.data[0] >> 4, a.nfcid1[2] & 0x0FU);
	/* The same, whole: the 5 bytes, and the answer is their bits from 12 on. */
	zassert_true(nfcs_card_model_rf_a_part(&card, req, 28U, tx, sizeof(tx), &first, &end));
	zassert_equal(first, 12U);
	zassert_equal(end, 40U);
	zassert_mem_equal(tx, whole, sizeof(whole));

	/* Bits that are not the card's: no answer, and the card stays in READY_A. */
	req[1] = 0x34U;
	req[3] = (uint8_t)(a.nfcid1[1] & 0x0FU) ^ 0x01U;
	air_send_bits(&card, req, 28U, &rx);
	zassert_false(rx.answered, "another NFCID1");
	req[1] = 0x30U;
	req[2] = (uint8_t)(a.nfcid1[0] ^ 0x80U);
	air_send_bits(&card, req, 24U, &rx);
	zassert_false(rx.answered, "another NFCID1, first bit");
	req[2] = a.nfcid1[0];
	air_send_bits(&card, req, 24U, &rx);
	zassert_true(rx.answered);

	/* NVB 20h as ever: all 5 bytes, from bit 0. */
	req[1] = 0x20U;
	zassert_true(nfcs_card_model_rf_a_part(&card, req, 16U, tx, sizeof(tx), &first, &end));
	zassert_equal(first, 0U);
	zassert_equal(end, 40U);

	/* An NVB that does not say the length of the frame, or says what no SDD_REQ says. */
	req[1] = 0x30U;
	air_send_bits(&card, req, 16U, &rx);
	zassert_false(rx.answered, "NVB 30h, 2 bytes");
	req[1] = 0x38U;
	air_send_bits(&card, req, 24U, &rx);
	zassert_false(rx.answered, "NVB with 8 bits of a byte");
	req[1] = 0x10U;
	air_send_bits(&card, req, 8U, &rx);
	zassert_false(rx.answered, "NVB 10h");
	req[1] = 0x70U;
	air_send_bits(&card, req, 24U, &rx);
	zassert_false(rx.answered, "NVB 70h is SEL_REQ's");

	/* After all that the card is still selected as a reader does. */
	zassert_equal(air_select(&card, &a, false), 0x00);
}

ZTEST(card_model_nfca, test_slp_req_then_only_all_req_wakes)
{
	const struct nfcs_card_model_a a = id(7U);
	static const uint8_t slp[2] = {0x50U, 0x00U};
	struct air_rx rx;

	zassert_ok(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false));
	nfcs_card_model_field(&card, true);
	zassert_equal(air_select(&card, &a, false), 0x00);
	air_send_crc(&card, slp, sizeof(slp), &rx);
	zassert_false(rx.answered);
	air_short(&card, AIR_SENS_REQ, &rx);
	zassert_false(rx.answered, "SLEEP_A ignores SENS_REQ");
	zassert_equal(air_select(&card, &a, true), 0x00, "ALL_REQ wakes it");
}

ZTEST(card_model_nfca, test_field_off_resets)
{
	const struct nfcs_card_model_a a = id(4U);
	struct air_rx rx;

	zassert_ok(nfcs_card_model_init_t2t(&card, &a, mem, sizeof(mem), false));
	nfcs_card_model_field(&card, true);
	zassert_equal(air_select(&card, &a, false), 0x00);
	nfcs_card_model_field(&card, false);
	air_short(&card, AIR_ALL_REQ, &rx);
	zassert_false(rx.answered);
	nfcs_card_model_field(&card, true);
	zassert_equal(air_select(&card, &a, false), 0x00);
}

ZTEST_SUITE(card_model_nfca, NULL, NULL, NULL, NULL, NULL);
