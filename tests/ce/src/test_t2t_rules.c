/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1.2, 2.2.2, 5.1 to 5.4,
 *          6.1 and Appendix D; NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55
 */

/* The Type 2 tag of card emulation, command by command, without a radio (ce.h rules). */

#include <string.h>

#include <zephyr/ztest.h>

#include "ce_t2t.h"
#include "common.h"

/* ACK Ah (Digital 1.0 Table 55); NACK one of 0h, 1h, 4h, 5h (Table 53). */
#define ACK 0x0AU

static uint8_t mem64[64];
static uint8_t mem128[128];
static uint8_t mem_ro[64];

NFCS_CE_T2T_DEFINE(tag64, &ce_id_t2t, mem64, sizeof(mem64), false);
NFCS_CE_T2T_DEFINE(tag128, &ce_id_t2t, mem128, sizeof(mem128), false);
NFCS_CE_T2T_DEFINE(tag_ro, &ce_id_t2t, mem_ro, sizeof(mem_ro), true);

static uint8_t rsp[16];
static size_t rsp_bits;

static enum nfcs_ce_t2t_result cmd(const struct nfcs_ce_profile *p, const uint8_t *c, size_t len)
{
	memset(rsp, 0xEE, sizeof(rsp));
	rsp_bits = 0U;
	return nfcs_ce_t2t_command(p, c, len * 8U, rsp, &rsp_bits);
}

static void expect_ack(enum nfcs_ce_t2t_result r)
{
	zassert_equal(r, NFCS_CE_T2T_ANSWER_WRITE);
	zassert_equal(rsp_bits, 4U);
	zassert_equal(rsp[0] & 0x0FU, ACK);
}

static void expect_nack(enum nfcs_ce_t2t_result r)
{
	uint8_t v = rsp[0] & 0x0FU;

	zassert_equal(r, NFCS_CE_T2T_ANSWER_LEAVE, "a NACK leaves the activated state");
	zassert_equal(rsp_bits, 4U);
	zassert_true((v == 0x0U) || (v == 0x1U) || (v == 0x4U) || (v == 0x5U), "NACK %x", v);
}

static void write_blk(const struct nfcs_ce_profile *p, uint8_t bno, const uint8_t d[4], bool ok)
{
	const uint8_t c[6] = {0xA2, bno, d[0], d[1], d[2], d[3]};
	enum nfcs_ce_t2t_result r = cmd(p, c, sizeof(c));

	if (ok) {
		expect_ack(r);
		/* As the engine does once the ACK is sent. */
		nfcs_ce_t2t_write(p, c);
	} else {
		expect_nack(r);
	}
}

static void write4(const struct nfcs_ce_profile *p, uint8_t bno, uint8_t d0, uint8_t d1, uint8_t d2,
		   uint8_t d3, bool ok)
{
	const uint8_t d[4] = {d0, d1, d2, d3};

	write_blk(p, bno, d, ok);
}

static void start_all(void)
{
	nfcs_ce_t2t_start(&tag64);
	nfcs_ce_t2t_start(&tag128);
	nfcs_ce_t2t_start(&tag_ro);
}

static void before(void *f)
{
	ARG_UNUSED(f);
	for (size_t i = 0; i < sizeof(mem64); i++) {
		mem64[i] = (uint8_t)i;
		mem_ro[i] = (uint8_t)i;
	}
	mem64[10] = 0U;
	mem64[11] = 0U;
	memset(mem128, 0, sizeof(mem128));
	/* CC: E1h, 1.0, data area 96 bytes (CC2 0Ch), read and write. T2TOP 6.1. */
	mem128[12] = 0xE1;
	mem128[13] = 0x10;
	mem128[14] = 0x0C;
	/* The stack reads the lock layout from the image at its start (ce.h). */
	start_all();
}

ZTEST(ce_t2t_rules, test_read_returns_16_bytes_from_the_block)
{
	const uint8_t c[2] = {0x30, 0x04};

	zassert_equal(cmd(&tag64, c, sizeof(c)), NFCS_CE_T2T_ANSWER);
	zassert_equal(rsp_bits, 128U);
	zassert_mem_equal(rsp, &mem64[16], 16);
}

ZTEST(ce_t2t_rules, test_read_past_the_end_wraps_to_block_0)
{
	const uint8_t c[2] = {0x30, 0x0E};

	zassert_equal(cmd(&tag64, c, sizeof(c)), NFCS_CE_T2T_ANSWER);
	zassert_mem_equal(rsp, &mem64[56], 8);
	zassert_mem_equal(&rsp[8], &mem64[0], 8);
}

ZTEST(ce_t2t_rules, test_read_of_a_block_past_the_last_is_nack)
{
	const uint8_t c[2] = {0x30, 0x10};

	expect_nack(cmd(&tag64, c, sizeof(c)));
}

ZTEST(ce_t2t_rules, test_write_stores_the_block_and_acks)
{
	const uint8_t d[4] = {0xA1, 0xA2, 0xA3, 0xA4};

	write_blk(&tag64, 5U, d, true);
	zassert_mem_equal(&mem64[20], d, 4);
}

ZTEST(ce_t2t_rules, test_a_write_changes_nothing_before_its_ack_is_sent)
{
	const uint8_t c[6] = {0xA2, 0x05, 0xA1, 0xA2, 0xA3, 0xA4};
	uint8_t img[sizeof(mem64)];

	memcpy(img, mem64, sizeof(img));
	expect_ack(cmd(&tag64, c, sizeof(c)));
	zassert_mem_equal(mem64, img, sizeof(img), "written before the ACK was sent");
	nfcs_ce_t2t_write(&tag64, c);
	zassert_mem_equal(&mem64[20], &c[2], 4);
}

ZTEST(ce_t2t_rules, test_write_of_blocks_0_and_1_and_past_the_end_is_nack)
{
	const uint8_t d[4] = {0xFF, 0xFF, 0xFF, 0xFF};

	write_blk(&tag64, 0U, d, false);
	write_blk(&tag64, 1U, d, false);
	write_blk(&tag64, 16U, d, false);
	zassert_equal(mem64[0], 0U);
	zassert_equal(mem64[4], 4U);
}

ZTEST(ce_t2t_rules, test_cc_is_ored)
{
	const uint8_t d[4] = {0x01, 0x00, 0x00, 0x0F};

	mem64[12] = 0xE0;
	mem64[13] = 0x10;
	mem64[14] = 0x06;
	mem64[15] = 0x00;
	write_blk(&tag64, 3U, d, true);
	zassert_equal(mem64[12], 0xE1);
	zassert_equal(mem64[15], 0x0F);
	/* A bit once set stays set (T2TOP 6.1). */
	write4(&tag64, 3U, 0, 0, 0, 0, true);
	zassert_equal(mem64[12], 0xE1);
}

ZTEST(ce_t2t_rules, test_static_lock_bytes_are_ored_and_internal_bytes_kept)
{
	const uint8_t d[4] = {0x55, 0x66, 0x01, 0x00};

	write_blk(&tag64, 2U, d, true);
	zassert_equal(mem64[8], 8U, "internal byte changed");
	zassert_equal(mem64[9], 9U, "internal byte changed");
	zassert_equal(mem64[10], 0x01);
	write4(&tag64, 2U, 0, 0, 0x00, 0x80, true);
	zassert_equal(mem64[10], 0x01, "a lock bit was cleared");
	zassert_equal(mem64[11], 0x80);
}

ZTEST(ce_t2t_rules, test_static_lock_makes_the_cc_and_blocks_4_to_15_read_only)
{
	const uint8_t d[4] = {1, 2, 3, 4};

	write4(&tag64, 2U, 0, 0, 0xFF, 0xFF, true);
	write_blk(&tag64, 3U, d, false);
	write_blk(&tag64, 4U, d, false);
	write_blk(&tag64, 15U, d, false);
	zassert_equal(mem64[16], 16U);
}

ZTEST(ce_t2t_rules, test_some_static_lock_bits_lock_as_all)
{
	write4(&tag64, 2U, 0, 0, 0x08, 0x00, true);
	write4(&tag64, 9U, 1, 2, 3, 4, false);
}

ZTEST(ce_t2t_rules, test_dynamic_lock_bits_lock_8_bytes_each)
{
	const uint8_t d[4] = {9, 9, 9, 9};

	/* Data area 96 bytes: lock bytes from byte 112, 6 bits (T2TOP 2.2.2). */
	write_blk(&tag128, 16U, d, true);
	write4(&tag128, 28U, 0x02, 0, 0, 0, true);
	zassert_equal(mem128[112], 0x02);
	/* Bit 1 covers bytes 72 to 79: blocks 18 and 19. */
	write_blk(&tag128, 18U, d, false);
	write_blk(&tag128, 19U, d, false);
	write_blk(&tag128, 17U, d, true);
	write_blk(&tag128, 20U, d, true);
	/* Lock bits are OR-ed. */
	write4(&tag128, 28U, 0x01, 0, 0, 0, true);
	zassert_equal(mem128[112], 0x03);
	write_blk(&tag128, 16U, d, false);
	/* The static lock does not cover blocks past 15. */
	write4(&tag128, 2U, 0, 0, 0xFF, 0xFF, true);
	write_blk(&tag128, 20U, d, true);
	write_blk(&tag128, 4U, d, false);
}

ZTEST(ce_t2t_rules, test_dynamic_lock_survives_a_write_to_cc0)
{
	const uint8_t d[4] = {9, 9, 9, 9};

	/* Lock bit 1 set: bytes 72 to 79, blocks 18 and 19. T2TOP 2.2.2. */
	write4(&tag128, 28U, 0x02, 0, 0, 0, true);
	write_blk(&tag128, 18U, d, false);
	/* The CC is OR-ed (T2TOP 6.1): E1h with 1Eh is FFh. The lock bytes stay where they were. */
	write4(&tag128, 3U, 0x1E, 0, 0, 0, true);
	zassert_equal(mem128[12], 0xFF);
	write_blk(&tag128, 18U, d, false);
	write_blk(&tag128, 19U, d, false);
	write_blk(&tag128, 17U, d, true);
	/* So does CC2: 0Ch with F0h is FCh; the lock bytes do not move past the image. */
	write4(&tag128, 3U, 0, 0, 0xF0, 0, true);
	zassert_equal(mem128[14], 0xFC);
	write_blk(&tag128, 18U, d, false);
	/* Lock bits once set stay set. */
	write4(&tag128, 28U, 0x01, 0, 0, 0, true);
	zassert_equal(mem128[112], 0x03);
	write_blk(&tag128, 16U, d, false);
}

ZTEST(ce_t2t_rules, test_without_the_cc_magic_there_are_no_dynamic_lock_bits)
{
	mem128[12] = 0x00;
	mem128[112] = 0xFF;
	start_all();
	write4(&tag128, 16U, 1, 2, 3, 4, true);
}

ZTEST(ce_t2t_rules, test_a_cc_written_after_the_start_gives_no_dynamic_lock_bits)
{
	const uint8_t d[4] = {9, 9, 9, 9};

	/* A blank image at the start: the layout read then is none, a CC written later adds none.
	 */
	memset(mem128, 0, sizeof(mem128));
	start_all();
	write4(&tag128, 3U, 0xE1, 0x10, 0x0C, 0x00, true);
	write4(&tag128, 28U, 0x02, 0, 0, 0, true);
	write_blk(&tag128, 18U, d, true);
	/* After a stop and a start the image is read again. */
	nfcs_ce_t2t_stop(&tag128);
	write_blk(&tag128, 18U, d, true);
	nfcs_ce_t2t_start(&tag128);
	write_blk(&tag128, 18U, d, false);
}

ZTEST(ce_t2t_rules, test_dynamic_lock_bits_need_a_data_area_past_48_bytes_and_room)
{
	/* CC2 06h: 48 bytes, no dynamic lock bits; a set byte at 64 locks nothing. */
	mem128[14] = 0x06;
	mem128[64] = 0xFF;
	start_all();
	write4(&tag128, 16U, 1, 2, 3, 4, true);
	/* CC2 FFh: the lock bytes would lie past the image; nothing is locked. */
	mem128[14] = 0xFF;
	start_all();
	write4(&tag128, 16U, 1, 2, 3, 4, true);
	write4(&tag128, 31U, 1, 2, 3, 4, true);
}

ZTEST(ce_t2t_rules, test_a_read_only_profile_naks_every_write)
{
	write4(&tag_ro, 4U, 0, 0, 0, 0, false);
	write4(&tag_ro, 2U, 0, 0, 0xFF, 0xFF, false);
	zassert_equal(mem_ro[16], 16U);
	zassert_equal(mem_ro[10], 10U);
}

ZTEST(ce_t2t_rules, test_sector_select_on_one_sector_is_nack)
{
	const uint8_t c[2] = {0xC2, 0xFF};

	expect_nack(cmd(&tag64, c, sizeof(c)));
}

ZTEST(ce_t2t_rules, test_anything_else_is_other)
{
	const uint8_t read3[3] = {0x30, 0x04, 0x00};
	const uint8_t write5[5] = {0xA2, 0x04, 1, 2, 3};
	const uint8_t unknown[2] = {0x60, 0x04};
	const uint8_t sel_bad[2] = {0xC2, 0x00};

	zassert_equal(cmd(&tag64, read3, sizeof(read3)), NFCS_CE_T2T_OTHER);
	zassert_equal(cmd(&tag64, write5, sizeof(write5)), NFCS_CE_T2T_OTHER);
	zassert_equal(cmd(&tag64, unknown, sizeof(unknown)), NFCS_CE_T2T_OTHER);
	zassert_equal(cmd(&tag64, sel_bad, sizeof(sel_bad)), NFCS_CE_T2T_OTHER);
	zassert_equal(nfcs_ce_t2t_command(&tag64, unknown, 7U, rsp, &rsp_bits), NFCS_CE_T2T_OTHER);
	zassert_equal(mem64[16], 16U);
}

ZTEST_SUITE(ce_t2t_rules, NULL, NULL, before, NULL, NULL);
