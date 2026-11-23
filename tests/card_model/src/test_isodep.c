/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 14.6 and 16, Tables 54 to 63
 *          and 74 to 77; ISO/IEC 14443-4:2018 sections 5 (PPS), 7.6.4 and 7.6.5 (Rules C to E,
 *          9 to 13)
 */

/* ISO-DEP on air: RATS and ATS, I-blocks, chaining both ways, R-blocks, S(DESELECT), DID, PPS. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "air.h"

static struct nfcs_card_model card;
static struct nfcs_card_model_a iso_id = {
	.sens_res = {0x44U, 0x03U},
	.sel_res = 0x20U,
	.nfcid1 = {0x04U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U},
	.nfcid1_len = 7U,
	.fsci = 8U,
	.fwi = 7U,
	.hist = {0x80U, 0x77U},
	.hist_len = 2U,
};

/* The application: an echo with 90 00 after it; 0xEE first asks for a long answer. */
static uint32_t calls;
static size_t last_len;
static size_t long_len;

static enum nfcs_card_model_action echo(void *user, const uint8_t *cmd, size_t cmd_len,
					uint8_t *rsp, size_t rsp_cap, size_t *rsp_len)
{
	ARG_UNUSED(user);
	calls++;
	last_len = cmd_len;
	if ((cmd[0] == 0xEEU) && (long_len + 2U <= rsp_cap)) {
		for (size_t i = 0U; i < long_len; i++) {
			rsp[i] = (uint8_t)i;
		}
		rsp[long_len] = 0x90U;
		rsp[long_len + 1U] = 0x00U;
		*rsp_len = long_len + 2U;
		return NFCS_CARD_MODEL_SEND;
	}
	if (cmd[0] == 0xDDU) {
		return NFCS_CARD_MODEL_SILENT;
	}
	if (cmd_len + 2U > rsp_cap) {
		return NFCS_CARD_MODEL_SILENT;
	}
	(void)memcpy(rsp, cmd, cmd_len);
	rsp[cmd_len] = 0x90U;
	rsp[cmd_len + 1U] = 0x00U;
	*rsp_len = cmd_len + 2U;
	return NFCS_CARD_MODEL_SEND;
}

static void activate(uint8_t param, struct air_rx *ats)
{
	const uint8_t rats[2] = {0xE0U, param};

	calls = 0U;
	zassert_ok(nfcs_card_model_init_apdu(&card, &iso_id, echo, NULL));
	nfcs_card_model_field(&card, true);
	zassert_equal(air_select(&card, &iso_id, false), 0x20);
	air_send_crc(&card, rats, sizeof(rats), ats);
}

/* An I-block, its answer, and its PCB. */
static void iblock(uint8_t pcb, const uint8_t *inf, size_t n, struct air_rx *rx)
{
	uint8_t f[AIR_MAX];

	f[0] = pcb;
	(void)memcpy(&f[1], inf, n);
	air_send_crc(&card, f, n + 1U, rx);
}

ZTEST(card_model_isodep, test_init_checks)
{
	struct nfcs_card_model_a a = iso_id;

	a.sel_res = 0x00U;
	zassert_equal(nfcs_card_model_init_apdu(&card, &a, echo, NULL), -EINVAL);
	a = iso_id;
	a.fsci = 9U;
	zassert_equal(nfcs_card_model_init_apdu(&card, &a, echo, NULL), -EINVAL);
	a = iso_id;
	a.fwi = 15U;
	zassert_equal(nfcs_card_model_init_apdu(&card, &a, echo, NULL), -EINVAL);
	zassert_equal(nfcs_card_model_init_apdu(&card, &iso_id, NULL, NULL), -EINVAL);
}

ZTEST(card_model_isodep, test_ats)
{
	struct air_rx rx;
	uint8_t ats[NFCS_CARD_MODEL_ATS_MAX];
	const uint8_t want[] = {0x07U, 0x70U | 8U, 0x00U, 0x70U, 0x00U, 0x80U, 0x77U};
	size_t n;

	activate(0x80U, &rx);
	if (IS_ENABLED(CONFIG_TEST_SMALL_BUFFERS)) {
		/* FSC 64 with CRC_A: FSCI 5, the largest a 64-byte frame buffer holds. */
		zassert_true(air_is_crc_answer(&rx, 7U));
		zassert_equal(rx.data[1], 0x75U);
		ztest_test_skip();
	}
	zassert_true(air_is_crc_answer(&rx, sizeof(want)));
	zassert_mem_equal(rx.data, want, sizeof(want));
	n = nfcs_card_model_ats(&card, ats, sizeof(ats));
	zassert_equal(n, sizeof(want) - 1U, "from T0");
	zassert_mem_equal(ats, &want[1], n);
}

ZTEST(card_model_isodep, test_one_apdu)
{
	static const uint8_t apdu[4] = {0x00U, 0xA4U, 0x04U, 0x00U};
	struct air_rx rx;
	struct nfcs_card_model_stats st;

	activate(0x80U, &rx);
	iblock(0x02U, apdu, sizeof(apdu), &rx);
	zassert_true(air_is_crc_answer(&rx, 1U + sizeof(apdu) + 2U));
	zassert_equal(rx.data[0], 0x02U, "I-block: its number 1 toggled to 0 (Rules C, D)");
	zassert_mem_equal(&rx.data[1], apdu, sizeof(apdu));
	iblock(0x03U, apdu, sizeof(apdu), &rx);
	zassert_equal(rx.data[0], 0x03U, "block number toggled");
	zassert_equal(calls, 2U);
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.commands, 2U);
	zassert_equal(st.activations, 1U, "ISO-DEP entered once");
}

ZTEST(card_model_isodep, test_r_nak_gets_last_block_again)
{
	static const uint8_t apdu[2] = {0x11U, 0x22U};
	struct air_rx rx;
	struct air_rx again;
	const uint8_t nak_same[1] = {0xB2U};
	const uint8_t nak_other[1] = {0xB3U};

	activate(0x80U, &rx);
	iblock(0x02U, apdu, sizeof(apdu), &rx);
	zassert_equal(rx.data[0], 0x02U);
	air_send_crc(&card, nak_same, 1U, &again);
	zassert_equal(again.bits, rx.bits, "Rule 11");
	zassert_mem_equal(again.data, rx.data, rx.bits / 8U);
	air_send_crc(&card, nak_other, 1U, &again);
	zassert_true(air_is_crc_answer(&again, 1U));
	zassert_equal(again.data[0], 0xA2U, "Rule 12: R(ACK)");
	zassert_equal(calls, 1U);
}

ZTEST(card_model_isodep, test_reader_chaining)
{
	static const uint8_t part1[3] = {0x01U, 0x02U, 0x03U};
	static const uint8_t part2[2] = {0x04U, 0x05U};
	struct air_rx rx;

	activate(0x80U, &rx);
	iblock(0x12U, part1, sizeof(part1), &rx);
	zassert_true(air_is_crc_answer(&rx, 1U));
	zassert_equal(rx.data[0], 0xA2U, "Rule 2: R(ACK)");
	zassert_equal(calls, 0U);
	iblock(0x03U, part2, sizeof(part2), &rx);
	zassert_equal(calls, 1U);
	zassert_equal(last_len, 5U);
	zassert_true(air_is_crc_answer(&rx, 1U + 5U + 2U));
	zassert_equal(rx.data[0], 0x03U);
}

ZTEST(card_model_isodep, test_card_chaining_to_fsd)
{
	static const uint8_t cmd[1] = {0xEEU};
	const uint8_t ack_next[1] = {0xA3U};
	struct air_rx rx;
	size_t got = 0U;
	uint8_t pcb;

	/* FSDI 0: FSD 16, so 13 bytes of INF per block. Digital 2.3 Table 56. */
	long_len = 30U;
	activate(0x00U, &rx);
	iblock(0x02U, cmd, sizeof(cmd), &rx);
	zassert_true(air_is_crc_answer(&rx, 14U));
	zassert_equal(rx.data[0], 0x12U, "chaining, block number 0");
	got += 13U;
	air_send_crc(&card, ack_next, 1U, &rx);
	zassert_true(air_is_crc_answer(&rx, 14U));
	zassert_equal(rx.data[0], 0x13U, "Rules E, 13: next block, number toggled");
	got += 13U;
	air_send_crc(&card, (const uint8_t[]){0xA2U}, 1U, &rx);
	pcb = rx.data[0];
	zassert_equal(pcb, 0x02U, "last block");
	zassert_true(air_is_crc_answer(&rx, 1U + (32U - got)));
	zassert_equal(rx.data[1 + (32U - got) - 2U], 0x90U);
	zassert_equal(calls, 1U);
}

ZTEST(card_model_isodep, test_deselect_and_reactivation)
{
	static const uint8_t des[1] = {0xC2U};
	static const uint8_t apdu[1] = {0x01U};
	struct air_rx rx;
	const uint8_t rats[2] = {0xE0U, 0x80U};

	activate(0x80U, &rx);
	air_send_crc(&card, des, 1U, &rx);
	zassert_true(air_is_crc_answer(&rx, 1U));
	zassert_equal(rx.data[0], 0xC2U);
	iblock(0x02U, apdu, 1U, &rx);
	zassert_false(rx.answered, "SLEEP_A");
	zassert_equal(air_select(&card, &iso_id, true), 0x20);
	air_send_crc(&card, rats, sizeof(rats), &rx);
	zassert_true(rx.answered);
	iblock(0x02U, apdu, 1U, &rx);
	zassert_equal(rx.data[0], 0x02U, "block number 1 again (Rule C), toggled");
}

ZTEST(card_model_isodep, test_did_echoed)
{
	static const uint8_t apdu[1] = {0x42U};
	struct air_rx rx;
	uint8_t f[3] = {0x0AU, 0x00U, 0x42U};

	activate(0x80U, &rx);
	air_send_crc(&card, f, sizeof(f), &rx);
	zassert_true(air_is_crc_answer(&rx, 2U + 1U + 2U));
	zassert_equal(rx.data[0], 0x0AU, "DID following");
	zassert_equal(rx.data[1], 0x00U);
	zassert_equal(rx.data[2], apdu[0]);
}

ZTEST(card_model_isodep, test_pps)
{
	static const uint8_t pps[3] = {0xD0U, 0x11U, 0x00U};
	struct air_rx rx;

	activate(0x80U, &rx);
	air_send_crc(&card, pps, sizeof(pps), &rx);
	zassert_true(air_is_crc_answer(&rx, 1U));
	zassert_equal(rx.data[0], 0xD0U);
}

ZTEST(card_model_isodep, test_frame_before_rats_is_other)
{
	static const uint8_t apdu[1] = {0x01U};
	struct air_rx rx;

	zassert_ok(nfcs_card_model_init_apdu(&card, &iso_id, echo, NULL));
	nfcs_card_model_field(&card, true);
	zassert_equal(air_select(&card, &iso_id, false), 0x20);
	iblock(0x02U, apdu, 1U, &rx);
	zassert_false(rx.answered);
	air_send_crc(&card, (const uint8_t[]){0xE0U, 0x80U}, 2U, &rx);
	zassert_false(rx.answered, "IDLE: not selected any more");
}

ZTEST(card_model_isodep, test_silent_app_and_silent_fault)
{
	static const uint8_t mute[1] = {0xDDU};
	static const uint8_t apdu[1] = {0x01U};
	struct air_rx rx;
	struct nfcs_card_model_stats st;

	activate(0x80U, &rx);
	iblock(0x02U, mute, 1U, &rx);
	zassert_false(rx.answered);

	activate(0x80U, &rx);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_SILENT, 1U, 0U);
	iblock(0x02U, apdu, 1U, &rx);
	zassert_true(rx.answered);
	iblock(0x03U, apdu, 1U, &rx);
	zassert_false(rx.answered);
	air_send_crc(&card, (const uint8_t[]){0xB2U}, 1U, &rx);
	zassert_false(rx.answered, "the reader's R(NAK) is not answered either");
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.commands, 2U);
	zassert_equal(st.faulted, 1U);
	zassert_equal(calls, 1U);
}

ZTEST(card_model_isodep, test_corrupt_fault_then_retry_is_clean)
{
	static const uint8_t apdu[1] = {0x01U};
	struct air_rx rx;

	activate(0x80U, &rx);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_CORRUPT, 0U, 1U);
	iblock(0x02U, apdu, 1U, &rx);
	zassert_true(rx.answered);
	zassert_false(air_crc_ok(rx.data, rx.bits / 8U));
	air_send_crc(&card, (const uint8_t[]){0xB2U}, 1U, &rx);
	zassert_true(air_is_crc_answer(&rx, 1U + 1U + 2U), "Rule 11, undamaged");
}

ZTEST_SUITE(card_model_isodep, NULL, NULL, NULL, NULL, NULL);
