/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 5.1 to 5.4; NFC Forum
 *          Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK); NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) Req 12.6.1.2 and its NOTE
 */

/* The Type 2 memory: READ, WRITE, refusals, the fall back after a NACK, faults. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "air.h"

#define ACK  0x0AU
#define NACK 0x00U

static uint8_t mem[64];
static struct nfcs_card_model card;
static const struct nfcs_card_model_a tag_id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x00U,
	.nfcid1 = {0x04U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U},
	.nfcid1_len = 7U,
};

static void setup(bool ro)
{
	for (size_t i = 0U; i < sizeof(mem); i++) {
		mem[i] = (uint8_t)i;
	}
	zassert_ok(nfcs_card_model_init_t2t(&card, &tag_id, mem, sizeof(mem), ro));
	nfcs_card_model_field(&card, true);
	zassert_equal(air_select(&card, &tag_id, false), 0x00);
}

static void read_block(uint8_t bno, struct air_rx *rx)
{
	const uint8_t cmd[2] = {0x30U, bno};

	air_send_crc(&card, cmd, sizeof(cmd), rx);
}

static void write_block(uint8_t bno, const uint8_t d[4], struct air_rx *rx)
{
	const uint8_t cmd[6] = {0xA2U, bno, d[0], d[1], d[2], d[3]};

	air_send_crc(&card, cmd, sizeof(cmd), rx);
}

ZTEST(card_model_t2t, test_read_rolls_over)
{
	struct air_rx rx;

	setup(false);
	read_block(4U, &rx);
	zassert_true(air_is_crc_answer(&rx, 16U));
	zassert_mem_equal(rx.data, &mem[16], 16);
	read_block(14U, &rx);
	zassert_true(air_is_crc_answer(&rx, 16U));
	zassert_mem_equal(rx.data, &mem[56], 8);
	zassert_mem_equal(&rx.data[8], &mem[0], 8, "rolls over to block 0");
}

ZTEST(card_model_t2t, test_read_past_end_is_nack_and_falls_back)
{
	struct air_rx rx;

	setup(false);
	read_block(16U, &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.bits, 4U);
	zassert_equal(rx.data[0] & 0x0FU, NACK);
	read_block(0U, &rx);
	zassert_false(rx.answered, "IDLE after a NACK");
	zassert_equal(air_select(&card, &tag_id, false), 0x00);
}

ZTEST(card_model_t2t, test_write_rules)
{
	static const uint8_t d[4] = {0xF0U, 0xF1U, 0xF2U, 0xF3U};
	struct air_rx rx;

	setup(false);
	write_block(5U, d, &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.bits, 4U);
	zassert_equal(rx.data[0] & 0x0FU, ACK);
	zassert_mem_equal(&mem[20], d, 4);

	write_block(2U, d, &rx);
	zassert_equal(rx.data[0] & 0x0FU, ACK);
	zassert_equal(mem[8], 8U, "byte 0 of block 2 kept");
	zassert_equal(mem[9], 9U, "byte 1 of block 2 kept");
	zassert_equal(mem[10], (uint8_t)(10U | 0xF2U), "lock bits ORed");

	write_block(3U, d, &rx);
	zassert_equal(rx.data[0] & 0x0FU, ACK);
	zassert_equal(mem[12], (uint8_t)(12U | 0xF0U), "CC ORed");

	write_block(1U, d, &rx);
	zassert_equal(rx.bits, 4U);
	zassert_equal(rx.data[0] & 0x0FU, NACK, "block 1 is the NFCID1");
}

ZTEST(card_model_t2t, test_read_only_refuses_write)
{
	static const uint8_t d[4] = {1U, 2U, 3U, 4U};
	struct air_rx rx;

	setup(true);
	write_block(5U, d, &rx);
	zassert_equal(rx.bits, 4U);
	zassert_equal(rx.data[0] & 0x0FU, NACK);
	zassert_equal(mem[20], 20U);
}

ZTEST(card_model_t2t, test_sector_select_is_nack)
{
	static const uint8_t ss[2] = {0xC2U, 0xFFU};
	struct air_rx rx;

	setup(false);
	air_send_crc(&card, ss, sizeof(ss), &rx);
	zassert_equal(rx.bits, 4U);
	zassert_equal(rx.data[0] & 0x0FU, NACK);
}

ZTEST(card_model_t2t, test_fault_silent_then_corrupt)
{
	struct nfcs_card_model_stats st;
	struct air_rx rx;

	setup(false);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_SILENT, 1U, 1U);
	read_block(0U, &rx);
	zassert_true(air_is_crc_answer(&rx, 16U), "skipped");
	read_block(0U, &rx);
	zassert_false(rx.answered, "silent");
	zassert_equal(air_select(&card, &tag_id, false), 0x00, "silence is an error: IDLE");
	read_block(0U, &rx);
	zassert_true(air_is_crc_answer(&rx, 16U), "the fault is used up");

	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_CORRUPT, 0U, 1U);
	read_block(0U, &rx);
	zassert_true(rx.answered);
	zassert_equal(rx.bits, 18U * 8U);
	zassert_false(air_crc_ok(rx.data, 18U), "CRC_A damaged");
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.commands, 4U);
	zassert_equal(st.faulted, 2U);
	nfcs_card_model_stats_clear(&card);
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.commands, 0U);
}

ZTEST(card_model_t2t, test_fault_every_command)
{
	struct air_rx rx;

	setup(false);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_SILENT, 0U, 0U);
	for (int i = 0; i < 3; i++) {
		zassert_equal(air_select(&card, &tag_id, false), 0x00);
		read_block(0U, &rx);
		zassert_false(rx.answered);
	}
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_NONE, 0U, 0U);
	zassert_equal(air_select(&card, &tag_id, false), 0x00);
	read_block(0U, &rx);
	zassert_true(air_is_crc_answer(&rx, 16U));
}

ZTEST_SUITE(card_model_t2t, NULL, NULL, NULL, NULL, NULL);
