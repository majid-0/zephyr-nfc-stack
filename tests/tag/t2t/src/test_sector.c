/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5.1 to 5.3, 6.1,
 *          6.4.1 to 6.4.3 and Appendix D; NFC Forum Digital Protocol 2.3 (2021-08-03) Req
 *          12.6.1.2 and its NOTE; subsys/nfc_stack/tag/t2t.h (the contract under test)
 */

/*
 * Tags whose data go beyond the first 1024 bytes: SECTOR SELECT in the tag
 * layer (t2t.h "Sectors", "Selecting sector s", "Return to sector 0").
 * Every case that has a SECTOR SELECT error runs under both readings of
 * where the tag is after it (t2t_tag.h assumption 13, enum t2t_after).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static struct img im;
static struct exp_writes xw;
static uint8_t rbuf[2100];
static uint8_t wmsg[2100];
static struct t2t_tag clean;

static const enum t2t_after afters[] = {T2T_AFTER_FALLS_BACK, T2T_AFTER_STAYS};

/* What a READ past a sector end gives (t2t_tag.h assumption 12), paired with past_modes. */
static const enum t2t_sector_end sec_modes[4] = {T2T_SECEND_NEXT, T2T_SECEND_WRAP, T2T_SECEND_FILL,
						 T2T_SECEND_NACK};

/* Memory Control TLV of 256 bytes at p x 2^e + o: V0 = p o, V1 = 00h (256), V2 = e. RQ_T2T_MEM_027.
 */
static void area256(struct img *e, uint8_t p, uint8_t o, uint8_t exp)
{
	img_ctrl(e, 0x02, (uint8_t)((p << 4) | o), 0x00, exp, ((uint32_t)p << exp) + o, 256U);
}

/*
 * The largest layout t2t.h covers: CC2 FFh (D = 2040, T2TOP s6.1) and four
 * reserved areas of 256 bytes at 512, 1024, 1536 and 2048, so the last data
 * byte is ByteAddr 3079 and B = 769. The NDEF Message TLV at data index 20.
 */
static void build_max(uint16_t n, uint8_t lf)
{
	img_start(&im, 0xFF);
	area256(&im, 1U, 0U, 9U);
	area256(&im, 2U, 0U, 9U);
	area256(&im, 3U, 0U, 9U);
	area256(&im, 4U, 0U, 9U);
	img_ndef(&im, lf, n, NULL);
	if (im.t + 1U + lf + n < im.d) {
		t2t_tlvs_byte(&im.s, 0xFE);
	}
	/*
	 * B = 769 is block 1 of sector 3: its blocks come from the READ of block
	 * 768 (t2t.h "READs"), which the memory must hold for the past-end modes
	 * that NACK.
	 */
	im.blocks = 772U;
	img_commit(&im);
}

/* The bytes the tests write, unlike msg_pattern(). */
static void make_msg(size_t n)
{
	for (size_t k = 0U; k < n; k++) {
		wmsg[k] = (uint8_t)(0x3BU + k * 7U + (k >> 8));
	}
}

/* The SecNo of every selection that succeeded, in order; returns their number. */
static size_t selections(const struct t2t_tag *tg, uint8_t *out, size_t cap)
{
	size_t n = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tg->log[k];

		if ((e->kind == T2T_LOG_SEL2) && (e->ret == -ETIMEDOUT) && (n < cap)) {
			out[n++] = e->tx[0];
		}
	}

	return n;
}

/* True when a READ of block @p blk (from block 0 of sector 0) is in the log. */
static bool read_of(const struct t2t_tag *tg, uint32_t blk)
{
	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		if (t2t_log_is_read(&tg->log[k]) && (t2t_log_block(&tg->log[k]) == blk)) {
			return true;
		}
	}

	return false;
}

/* The checks every call gets. */
static void check_call(const struct t2t_tag *tg, int ret, bool write)
{
	check_xfers(tg);
	check_read_rules(tg, &im, write);
	check_sectors(tg, &im, ret, write);
}

/* Read the image's message under every past-end and sector-end mode and reading; all must give it.
 */
static void read_case(void)
{
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		for (size_t m = 0U; m < ARRAY_SIZE(past_modes); m++) {
			uint8_t need[T2T_TAG_BLOCKS_MAX / 8U] = {0};
			size_t len = 0U;
			int ret;

			restore(past_modes[m].mode, past_modes[m].fill);
			tag.sector_end = sec_modes[m];
			tag.after = afters[a];
			memset(rbuf, 0xA5, sizeof(rbuf));
			ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len);
			zassert_ok(ret, "%s: n %u: %d", past_modes[m].name, im.n, ret);
			check_call(&tag, ret, false);
			need_blocks(&im, 0U, img_l_end(&im) + im.n, need);
			check_tail_reads(&tag, &im, need);
			zassert_equal(log_writes(&tag), 0U);
			zassert_equal(len, im.n);
			for (size_t k = 0U; k < im.n; k++) {
				zassert_equal(rbuf[k], msg_pattern(k), "n %u, byte %zu", im.n, k);
			}
			zassert_equal(tag.exchanges,
				      log_reads(&tag) + log_sel1s(&tag) + log_sel2s(&tag));
		}
	}
}

/* Write @p n bytes under every mode and reading, against the procedure t2t.h gives. */
static void write_case(size_t n, bool prefixes)
{
	make_msg(n);
	oracle_write(&pristine, &im, wmsg, n, &xw);

	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		for (size_t m = 0U; m < ARRAY_SIZE(past_modes); m++) {
			uint8_t need[T2T_TAG_BLOCKS_MAX / 8U];
			int ret;

			restore(past_modes[m].mode, past_modes[m].fill);
			tag.sector_end = sec_modes[m];
			tag.after = afters[a];
			ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n);
			zassert_ok(ret, "%s: n %zu: %d", past_modes[m].name, n, ret);
			check_call(&tag, ret, true);
			check_write_log(&tag, &xw);
			check_no_useless_read(&tag, &im, &xw);
			memcpy(need, xw.partial, sizeof(need));
			need_blocks(&im, 0U, img_l_end(&im), need);
			check_tail_reads(&tag, &im, need);
		}
	}
	if (prefixes) {
		check_prefixes(&pristine, &im, &xw, wmsg, n);
	}
}

ZTEST(t2t_sector, test_the_bounds_the_header_states)
{
	/* t2t.h "How large a tag", CHOSEN: 16 + 2040 + 4 x 256 = 3080, B at most 769. */
	zassert_equal(NFCS_T2T_DATA_END_MAX, TEST_DATA_END_MAX);
	zassert_equal(NFCS_T2T_LAST_DATA_BLOCK, (TEST_DATA_END_MAX - 1U) / 4U);
	zassert_equal(NFCS_T2T_SECTORS, TEST_SECTORS);
	zassert_equal(NFCS_T2T_SEL2_TIMEOUT_MS, TEST_SEL2_TIMEOUT_MS);
	zassert_equal(NFCS_T2T_SELECT_TRIES, TEST_SELECT_TRIES);
	/* T2TOP section 5.3, Table 5. */
	zassert_equal(NFCS_T2T_SECTOR_SELECT, 0xC2U);
	zassert_equal(NFCS_T2T_SECTOR_SELECT_2, 0xFFU);
	zassert_equal(NFCS_T2T_SEL1_CMD_LEN, 2U);
	zassert_equal(NFCS_T2T_SEL2_CMD_LEN, 4U);
	zassert_equal(NFCS_T2T_SECTOR_BLOCKS, 256U);
	zassert_equal(NFCS_T2T_SECTOR_SIZE, 1024U);
	/*
	 * t2t.h "Run context": with B <= 255 at most 69 exchanges for a read and
	 * 84 + 255 = 339 for a write; with B = 769, 201 + 4 x 3 x 2 = 225 and
	 * 216 + 769 + 11 x 3 x 2 = 1051, a selection being at most
	 * NFCS_T2T_SELECT_TRIES tries of 2 exchanges. The numbers the header
	 * states, against its macros.
	 */
	zassert_equal(NFCS_T2T_READ_MAX_READS(255U, 4U), 69U);
	zassert_equal(NFCS_T2T_WRITE_MAX_READS(255U, 4U), 84U);
	zassert_equal(NFCS_T2T_READ_MAX_READS(769U, 4U), 201U);
	zassert_equal(NFCS_T2T_WRITE_MAX_READS(769U, 4U), 216U);
	zassert_equal(NFCS_T2T_READ_MAX_SELECTS(769U), 4U);
	zassert_equal(NFCS_T2T_WRITE_MAX_SELECTS(769U), 11U);
	zassert_equal(NFCS_T2T_READ_MAX_SELECTS(255U), 0U);
	zassert_equal(NFCS_T2T_WRITE_MAX_SELECTS(255U), 0U);
	zassert_equal(NFCS_T2T_READ_MAX_SELECTS(256U), 2U);
	zassert_equal(NFCS_T2T_READ_MAX_READS(769U, 4U) +
			      NFCS_T2T_READ_MAX_SELECTS(769U) * NFCS_T2T_SELECT_TRIES * 2U,
		      225U);
	zassert_equal(NFCS_T2T_WRITE_MAX_READS(769U, 4U) + 769U +
			      NFCS_T2T_WRITE_MAX_SELECTS(769U) * NFCS_T2T_SELECT_TRIES * 2U,
		      1051U);
}

ZTEST(t2t_sector, test_the_largest_tag_read_end_to_end)
{
	uint8_t secs[16];

	/* t2t.h: every data byte below 3080, sectors 0 to 3; the message to data index 2039. */
	build_max(2016U, 3U);
	zassert_equal(img_b(&im, 4U), 769U);
	zassert_equal(img_phys(&im, 4U, 2039U), 3079U);
	read_case();

	/* Ascending, each sector once, and the return to sector 0 (t2t.h "Run context"). */
	zassert_equal(selections(&tag, secs, sizeof(secs)), 4U);
	zassert_mem_equal(secs, ((uint8_t[]){1, 2, 3, 0}), 4);
	zassert_true(tag.exchanges <= 225U, "%u exchanges", tag.exchanges);
	zassert_equal(tag.sector, 0U);

	/* Nothing is kept between calls: a second read starts again with READ 03h in sector 0. */
	t2t_tag_clear_log(&tag);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &(size_t){0}));
	check_call(&tag, 0, false);

	/* Shorter messages that end in sectors 0, 1 and 2. */
	build_max(600U, 3U);
	read_case();
	build_max(1300U, 3U);
	read_case();
	build_max(1800U, 3U);
	read_case();
}

ZTEST(t2t_sector, test_the_largest_tag_written_end_to_end)
{
	uint8_t secs[16];

	build_max(0U, 1U);
	write_case(2016U, true);
	/* t2t.h "Run context": at most 1051 exchanges, 769 WRITEs. */
	zassert_true(tag.exchanges <= 1051U, "%u exchanges", tag.exchanges);
	zassert_true(log_writes(&tag) <= 769U);
	/* Pass a up through sectors 1 to 3, pass b back to the L field in sector 0. */
	zassert_equal(selections(&tag, secs, sizeof(secs)), 4U);
	zassert_mem_equal(secs, ((uint8_t[]){1, 2, 3, 0}), 4);
	/* Every other sector's bytes, the areas included, are as before (t2t.h write). */
	zassert_mem_equal(&tag.mem[512], &pristine.mem[512], 256);
	zassert_mem_equal(&tag.mem[2048], &pristine.mem[2048], 256);

	build_max(0U, 1U);
	write_case(300U, false);
	write_case(1000U, false);
	write_case(254U, false);
}

ZTEST(t2t_sector, test_an_l_field_across_sectors_0_and_1)
{
	uint8_t secs[16];
	size_t ns;

	/*
	 * No area, CC2 FFh. T at data index 1006 (ByteAddr 1022), its 3-byte L
	 * field at 1023 (sector 0) and 1024, 1025 (sector 1): detection selects
	 * sector 1 for the length; the write goes back to block 255 for t + 1
	 * (pass a), up into sector 1, and back again for the last WRITE (pass b).
	 */
	img_start(&im, 0xFF);
	while (im.s.len < 1006U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 3U, 0U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 0U, 1007U), 1023U);
	write_case(300U, true);
	ns = selections(&tag, secs, sizeof(secs));
	zassert_equal(ns, 4U, "%zu selections", ns);
	zassert_mem_equal(secs, ((uint8_t[]){1, 0, 1, 0}), 4);
	zassert_equal(xw.bno[xw.count - 1U], 255U, "the last WRITE, block %u",
		      xw.bno[xw.count - 1U]);
	write_case(200U, false);
	write_case(1U, false);

	/* The same image holding a message of 300 bytes, read. */
	img_start(&im, 0xFF);
	while (im.s.len < 1006U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 3U, 300U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	read_case();
}

ZTEST(t2t_sector, test_a_message_split_by_an_area_across_a_sector_end)
{
	/*
	 * A reserved area of 256 bytes at 783 to 1038 (3 x 2^8 + 15), across
	 * the end of sector 0: data index 766 is ByteAddr 782, 767 is 1039.
	 * T2TOP RQ_T2T_NDA_017, RQ_T2T_NDA_021: the area is skipped.
	 */
	img_start(&im, 0x80);
	area256(&im, 3U, 15U, 8U);
	img_ndef(&im, 3U, 1000U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	zassert_equal(img_phys(&im, 1U, 766U), 782U);
	zassert_equal(img_phys(&im, 1U, 767U), 1039U);
	read_case();

	img_start(&im, 0x80);
	area256(&im, 3U, 15U, 8U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	write_case(1000U, true);
	write_case(760U, false);
	zassert_mem_equal(&tag.mem[783], &pristine.mem[783], 256, "the area was written");
}

ZTEST(t2t_sector, test_b_in_the_first_three_blocks_of_a_sector)
{
	/*
	 * t2t.h "READs": B mod 256 < 3, the blocks of B's sector come from the
	 * READ of its block 0. CC2 7Fh: D = 1016, B = 1031 / 4 = 257.
	 */
	img_start(&im, 0x7F);
	img_ndef(&im, 3U, 1012U, NULL);
	im.blocks = 260U;
	img_commit(&im);
	zassert_equal(img_b(&im, 0U), 257U);
	read_case();
	zassert_true(read_of(&tag, 256U), "no READ of block 256");

	/*
	 * A consequence of that rule: a memory that ends at B (258 blocks) and
	 * NACKs a READ past its end (t2t_tag.h assumption 1) refuses READ 256,
	 * as READ 03h on a tag of 6 blocks (test_small_tags_and_the_first_read).
	 */
	im.blocks = 258U;
	img_commit(&im);
	restore(T2T_PAST_NACK, 0x00U);
	zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &(size_t){0}),
		      -EPROTO);
	check_call(&tag, -EPROTO, false);

	/* CC2 FFh, no area: B = 2055 / 4 = 513, block 1 of sector 2. */
	img_start(&im, 0xFF);
	img_ndef(&im, 3U, 2036U, NULL);
	im.blocks = 516U;
	img_commit(&im);
	zassert_equal(img_b(&im, 0U), 513U);
	read_case();
	zassert_true(read_of(&tag, 512U), "no READ of block 512");
	zassert_true(read_of(&tag, 508U), "the end of sector 1 not from READ of block 508");

	img_start(&im, 0xFF);
	img_ndef(&im, 1U, 0U, NULL);
	im.blocks = 516U;
	img_commit(&im);
	write_case(2036U, false);
}

ZTEST(t2t_sector, test_a_needed_block_in_the_last_three_of_a_sector)
{
	/*
	 * t2t.h "READs": a needed block of 253 to 255 of its sector comes from
	 * the READ of block 252 of that sector. A Proprietary TLV of 996 bytes
	 * puts the next T at data index 1000, ByteAddr 1016, block 254.
	 */
	img_start(&im, 0xFF);
	t2t_tlvs_tlv(&im.s, 0xFD, 996U, 3U, NULL, 0U);
	while (im.s.len < 1000U) {
		t2t_tlvs_byte(&im.s, 0x11);
	}
	img_ndef(&im, 1U, 5U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	zassert_equal(img_phys(&im, 0U, 1000U) / 4U, 254U);
	read_case();
	zassert_equal(t2t_log_block(&tag.log[1]), 252U, "second READ of block %u",
		      t2t_log_block(&tag.log[1]));

	/* The same in sector 1: T at data index 2024, ByteAddr 2040, block 510: READ of 508. */
	img_start(&im, 0xFF);
	t2t_tlvs_tlv(&im.s, 0xFD, 2020U, 3U, NULL, 0U);
	while (im.s.len < 2024U) {
		t2t_tlvs_byte(&im.s, 0x22);
	}
	img_ndef(&im, 1U, 5U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 0U, 2024U) / 4U, 510U);
	read_case();
	zassert_true(read_of(&tag, 508U), "no READ of block 508");
}

/* A tag of @p blocks blocks whose CC and TLVs place the message beyond ByteAddr 1023. */
static void build_beyond(size_t blocks)
{
	img_start(&im, 0xFF);
	img_ndef(&im, 3U, 1100U, NULL);
	im.blocks = blocks;
	img_commit(&im);
}

ZTEST(t2t_sector, test_packet_1_refused_by_a_tag_of_1_kb)
{
	/*
	 * T2TOP RQ_T2T_CSE_015: a tag of 1 KB or less NACKs packet 1. t2t.h:
	 * -EPROTO, no further try; S unknown, so the return to sector 0 sends
	 * packet 1 again, which is NACKed too and ends it. Two packets 1, no
	 * packet 2. Memories of 200 blocks and of 256 (exactly 1 KB, NACK by
	 * t2t_tag.h assumption 11).
	 */
	static const size_t sizes[] = {256U, 200U};

	for (size_t z = 0U; z < ARRAY_SIZE(sizes); z++) {
		build_beyond(sizes[z]);
		for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			tag.after = afters[a];
			ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf),
						 &(size_t){0});
			zassert_equal(ret, -EPROTO, "%zu blocks: %d", sizes[z], ret);
			check_call(&tag, ret, false);
			zassert_equal(log_sel1s(&tag), 2U, "%u packets 1", log_sel1s(&tag));
			zassert_equal(log_sel2s(&tag), 0U);
			zassert_true(t2t_log_is_sel1(&tag.log[tag.exchanges - 1U]));
			zassert_true(t2t_log_is_sel1(&tag.log[tag.exchanges - 2U]));
		}
	}

	/*
	 * Exactly 1 KB with an ACK (the other choice of assumption 11): packet 2
	 * for sector 1 lies past the memory and is NACKed (RQ_T2T_CSE_017), three
	 * tries, -EPROTO; the return to sector 0 succeeds.
	 */
	build_beyond(256U);
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		uint8_t secs[4];
		int ret;

		restore(T2T_PAST_FILL, 0x00U);
		tag.ack_at_1k = true;
		tag.after = afters[a];
		ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &(size_t){0});
		zassert_equal(ret, -EPROTO, "%d", ret);
		check_call(&tag, ret, false);
		zassert_equal(log_sel1s(&tag), TEST_SELECT_TRIES + 1U);
		zassert_equal(log_sel2s(&tag), TEST_SELECT_TRIES + 1U);
		zassert_equal(selections(&tag, secs, sizeof(secs)), 1U);
		zassert_equal(secs[0], 0U);
		zassert_equal(tag.sector, 0U);
	}
}

/*
 * Run a read of @p n bytes of build_max() with @p f on @p on, under both
 * readings; expect @p want and @p extra exchanges more than the clean run
 * (UINT32_MAX: not checked), and S = 0 at the end.
 */
static void sel_fault_read(enum t2t_fault_on on, struct t2t_fault f, int want, unsigned int extra)
{
	unsigned int base;

	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &(size_t){0}));
	base = tag.exchanges;

	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		size_t len = 0U;
		int ret;

		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		f.on = on;
		tag.fault = f;
		ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len);
		zassert_equal(ret, want, "reading %zu: %d, expected %d", a, ret, want);
		check_call(&tag, ret, false);
		if (extra != UINT32_MAX) {
			zassert_equal(tag.exchanges, base + extra,
				      "reading %zu: %u exchanges, %u + %u", a, tag.exchanges, base,
				      extra);
		}
		zassert_equal(tag.sector, 0U, "reading %zu: left in sector %u", a, tag.sector);
		if (ret == 0) {
			zassert_equal(len, im.n);
			for (size_t k = 0U; k < im.n; k++) {
				zassert_equal(rbuf[k], msg_pattern(k), "byte %zu", k);
			}
		}
	}
}

ZTEST(t2t_sector, test_packet_1_unanswered)
{
	build_max(1300U, 3U);
	/* t2t.h step 1, -ETIMEDOUT: the try failed; the second succeeds (one exchange more). */
	sel_fault_read(T2T_ON_SEL1,
		       (struct t2t_fault){.at = 1U, .kind = T2T_FAULT_ERRNO, .ret = -ETIMEDOUT}, 0,
		       1U);
	/* Three times: -ETIMEDOUT; the return to sector 0 then selects sector 0. */
	restore(T2T_PAST_FILL, 0x00U);
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		uint8_t secs[4];
		int ret;

		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		tag.fault = (struct t2t_fault){.at = 1U,
					       .on = T2T_ON_SEL1,
					       .kind = T2T_FAULT_ERRNO,
					       .ret = -ETIMEDOUT,
					       .count = TEST_SELECT_TRIES};
		ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &(size_t){0});
		zassert_equal(ret, -ETIMEDOUT, "%d", ret);
		check_call(&tag, ret, false);
		zassert_equal(log_sel1s(&tag), TEST_SELECT_TRIES + 1U);
		zassert_equal(selections(&tag, secs, sizeof(secs)), 1U);
		zassert_equal(secs[0], 0U, "the return selects sector %u", secs[0]);
		/* The call ended at the failed selection: no READ after it. */
		zassert_false(t2t_log_is_read(&tag.log[tag.exchanges - 1U]));
	}
}

ZTEST(t2t_sector, test_packet_1_ack_damaged)
{
	build_max(1300U, 3U);
	/*
	 * t2t.h step 1, -EBADMSG: the tag sent its ACK and waits for packet 2.
	 * The next try's packet 1 is OTHER to it (T2TOP Appendix D,
	 * Requirements 3): no answer, -ETIMEDOUT; the third try succeeds. The
	 * reason for three tries: two exchanges more than the clean run.
	 */
	sel_fault_read(
		T2T_ON_SEL1,
		(struct t2t_fault){
			.at = 1U, .kind = T2T_FAULT_ERRNO, .ret = -EBADMSG, .performed = true},
		0, 2U);
	/* A packet 1 that never reached the tag: the second try succeeds. */
	sel_fault_read(T2T_ON_SEL1,
		       (struct t2t_fault){.at = 1U, .kind = T2T_FAULT_ERRNO, .ret = -EBADMSG}, 0,
		       1U);
	/* An ACK with its high nibble set is an ACK (t2t.h: accepted as for WRITE). */
	sel_fault_read(T2T_ON_SEL1, (struct t2t_fault){.at = 1U, .kind = T2T_FAULT_ACK_HIGH}, 0,
		       0U);
	/* A whole byte Ah is not: -EPROTO, the try failed. */
	sel_fault_read(T2T_ON_SEL1, (struct t2t_fault){.at = 1U, .kind = T2T_FAULT_FULL_BYTE}, 0,
		       1U);
}

ZTEST(t2t_sector, test_packet_2_refused)
{
	build_max(1300U, 3U);
	/* t2t.h step 2, -EPROTO (an answer in the window): the try failed; once: success. */
	sel_fault_read(T2T_ON_SEL2,
		       (struct t2t_fault){.at = 1U, .kind = T2T_FAULT_ERRNO, .ret = -EPROTO}, 0,
		       2U);
	/* An answer after the tag changed sector (performed), under both readings. */
	sel_fault_read(
		T2T_ON_SEL2,
		(struct t2t_fault){
			.at = 1U, .kind = T2T_FAULT_ERRNO, .ret = -EPROTO, .performed = true},
		0, 2U);
	/*
	 * On all three tries: -EPROTO, then the return to sector 0. Three tries
	 * of 2 exchanges plus the return's 2, in place of the clean run's READs
	 * past sector 0.
	 */
	sel_fault_read(T2T_ON_SEL2,
		       (struct t2t_fault){.at = 1U,
					  .kind = T2T_FAULT_ERRNO,
					  .ret = -EPROTO,
					  .count = TEST_SELECT_TRIES},
		       -EPROTO, UINT32_MAX);
	zassert_equal(log_sel2s(&tag), TEST_SELECT_TRIES + 1U);
}

/* The outcome of one fault on one SECTOR SELECT packet, by t2t.h "Selecting sector s". */
struct sfault {
	enum t2t_fault_kind kind;
	int ret;
	bool performed;
	/* For packet 1 and packet 2: the call's code (0: recovered by another try). */
	int want1;
	int want2;
	/* Exchanges more than the clean run when recovered, on packet 1 and on packet 2. */
	unsigned int extra1;
	unsigned int extra2;
};

static const struct sfault sfaults[] = {
	/* On packet 2 this is the passive ACK itself, the tag selecting (performed). */
	{T2T_FAULT_ERRNO, -ETIMEDOUT, true, 0, 0, 1U, 0U},
	{T2T_FAULT_ERRNO, -EBADMSG, false, 0, 0, 1U, 2U},
	{T2T_FAULT_ERRNO, -EBADMSG, true, 0, 0, 2U, 2U},
	{T2T_FAULT_ERRNO, -EMSGSIZE, false, 0, 0, 1U, 2U},
	{T2T_FAULT_ERRNO, -EPROTO, false, -EPROTO, 0, 0U, 2U},
	{T2T_FAULT_ERRNO, -EPROTO, true, -EPROTO, 0, 0U, 2U},
	{T2T_FAULT_ERRNO, -EIO, false, -EIO, -EIO, 0U, 0U},
	{T2T_FAULT_ERRNO, -ECANCELED, false, -ECANCELED, -ECANCELED, 0U, 0U},
	{T2T_FAULT_ERRNO, -ENOTCONN, false, -ENOTCONN, -ENOTCONN, 0U, 0U},
	{T2T_FAULT_FULL_BYTE, 0, false, 0, 0, 1U, 2U},
	{T2T_FAULT_SHORT, 0, false, 0, 0, 1U, 2U},
};

/*
 * One run of the clean call with fault @p sf at exchange @p p, a packet 1
 * when @p p1, under reading @p after, and its checks; @p total is the clean
 * run's exchanges, @p last_sel whether @p p is in its last selection.
 */
static void sel_fault_run(bool write, size_t n, unsigned int p, bool p1, bool last_sel,
			  unsigned int total, const struct sfault *sf, enum t2t_after after)
{
	int want = p1 ? sf->want1 : sf->want2;
	size_t len = 0U;
	int ret;

	restore(T2T_PAST_FILL, 0x00U);
	tag.after = after;
	tag.fault = (struct t2t_fault){.at = p,
				       .on = T2T_ON_ANY,
				       .kind = sf->kind,
				       .ret = sf->ret,
				       .performed = sf->performed};
	ret = write ? nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n)
		    : nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len);
	zassert_equal(ret, want, "%s, exchange %u of %u, fault %d/%d, after %d: %d",
		      write ? "write" : "read", p, total, sf->kind, sf->ret, after, ret);
	check_call(&tag, ret, write);
	if ((want == -EIO) || (want == -ECANCELED) || (want == -ENOTCONN)) {
		zassert_equal(tag.exchanges, p);
		return;
	}
	if (!last_sel || (want == 0)) {
		zassert_equal(tag.sector, 0U, "exchange %u, fault %d/%d, after %d", p, sf->kind,
			      sf->ret, after);
	}
	if (want != 0) {
		/*
		 * The call ended, then the return to sector 0 (2 exchanges),
		 * or the return itself failed: its code, nothing more sent.
		 */
		zassert_equal(tag.exchanges, last_sel ? p : p + 2U, "exchange %u, fault %d/%d", p,
			      sf->kind, sf->ret);
		return;
	}
	zassert_equal(tag.exchanges, total + (p1 ? sf->extra1 : sf->extra2),
		      "exchange %u, fault %d/%d, after %d: %u", p, sf->kind, sf->ret, after,
		      tag.exchanges);
	if (write) {
		check_write_log(&tag, &xw);
		return;
	}
	zassert_equal(len, n);
	for (size_t k = 0U; k < n; k++) {
		zassert_equal(rbuf[k], msg_pattern(k));
	}
}

/*
 * Every fault of sfaults[] at every SECTOR SELECT packet of a clean call,
 * under both readings. A recovered fault: the call's own result, the data
 * right, S = 0 at the end (no READ or WRITE in a wrong sector: under
 * T2T_AFTER_STAYS a layer that took the tag to be in sector 0 after an
 * error would send one, which check_read_rules() fails). -EPROTO on packet
 * 1: the call ends, then the return to sector 0 (t2t.h). -EIO, -ECANCELED,
 * -ENOTCONN: at once.
 */
static void sel_faults_everywhere(bool write, size_t n)
{
	unsigned int total;

	make_msg(n);
	if (write) {
		oracle_write(&pristine, &im, wmsg, n, &xw);
	}
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(write ? nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n)
			 : nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf),
					      &(size_t){0}));
	clean = tag;
	total = clean.exchanges;
	zassert_true(log_sel1s(&clean) > 0U);

	for (unsigned int p = 1U; p <= total; p++) {
		const struct t2t_log_entry *ce = &clean.log[p - 1U];
		bool p1 = t2t_log_is_sel1(ce);
		bool last_sel = true;

		if (!p1 && (ce->kind != T2T_LOG_SEL2)) {
			continue;
		}
		/* Whether this packet belongs to the last selection, the return to sector 0. */
		for (unsigned int j = p; j < total; j++) {
			last_sel = last_sel && !t2t_log_is_read(&clean.log[j]) &&
				   !t2t_log_is_write(&clean.log[j]);
		}
		for (size_t f = 0U; f < ARRAY_SIZE(sfaults); f++) {
			for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
				sel_fault_run(write, n, p, p1, last_sel, total, &sfaults[f],
					      afters[a]);
			}
		}
	}
}

ZTEST(t2t_sector, test_a_fault_at_every_sector_select_of_a_read)
{
	build_max(1300U, 3U);
	sel_faults_everywhere(false, 1300U);
}

ZTEST(t2t_sector, test_a_fault_at_every_sector_select_of_a_write)
{
	build_max(0U, 1U);
	sel_faults_everywhere(true, 1300U);

	/* With detection selecting sector 1 (the L field across 1023/1024). */
	img_start(&im, 0xFF);
	while (im.s.len < 1006U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 3U, 0U, NULL);
	img_commit(&im);
	sel_faults_everywhere(true, 300U);
}

/* The sector the tag was in for the last READ of the log. */
static uint8_t last_read_sector(const struct t2t_tag *tg)
{
	uint8_t sec = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		if (t2t_log_is_read(&tg->log[k])) {
			sec = tg->log[k].sector;
		}
	}

	return sec;
}

ZTEST(t2t_sector, test_the_return_to_sector_0_and_its_failure)
{
	unsigned int sel1s;
	unsigned int sel2s;
	size_t len;
	int ret;

	build_max(1300U, 3U);
	/* t2t.h "Return to sector 0": a failure of the last selection replaces 0. */
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len));
	sel2s = log_sel2s(&tag);
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		tag.fault = (struct t2t_fault){.at = sel2s,
					       .on = T2T_ON_SEL2,
					       .kind = T2T_FAULT_ERRNO,
					       .ret = -EPROTO,
					       .count = TEST_SELECT_TRIES};
		len = 0U;
		memset(rbuf, 0xA5, sizeof(rbuf));
		ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len);
		zassert_equal(ret, -EPROTO, "%d", ret);
		check_call(&tag, ret, false);
		/* t2t.h read step 5: *len and msg keep what step 4 wrote. */
		zassert_equal(len, 1300U);
		for (size_t k = 0U; k < 1300U; k++) {
			zassert_equal(rbuf[k], msg_pattern(k));
		}
	}

	/*
	 * A write whose last WRITE (the block of t + 1) lies in sector 1: T at
	 * data index 1010, ByteAddr 1026. Its return to sector 0 failing three
	 * times: -EPROTO, and the tag holds the new message (t2t.h, the last
	 * paragraph of nfcs_t2t_write_ndef()).
	 */
	img_start(&im, 0xFF);
	while (im.s.len < 1010U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	make_msg(50U);
	oracle_write(&pristine, &im, wmsg, 50U, &xw);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, 50U));
	check_call(&tag, 0, true);
	zassert_equal(tag.log[tag.exchanges - 1U].kind, T2T_LOG_SEL2, "no return to sector 0");
	sel2s = log_sel2s(&tag);
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		tag.fault = (struct t2t_fault){.at = sel2s,
					       .on = T2T_ON_SEL2,
					       .kind = T2T_FAULT_ERRNO,
					       .ret = -EPROTO,
					       .count = TEST_SELECT_TRIES};
		ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, 50U);
		zassert_equal(ret, -EPROTO, "%d", ret);
		check_call(&tag, ret, true);
		check_write_log(&tag, &xw);
	}

	/*
	 * t2t.h "Return to sector 0": its packet 1 answered with a whole byte Ah
	 * on all three tries, which the exchange passes up as 0 and the layer
	 * takes as -EPROTO ("Selecting sector s", step 1), so the tag never got
	 * a packet 2: the call returns -EPROTO, one of the two codes after
	 * which the header has the caller release the target, and the tag is
	 * still in the sector of the last READ, not sector 0. The return's three
	 * packets 1 are the call's last exchanges. One reading only: an answer
	 * to packet 1 that the layer refuses is no error of the tag, so the
	 * model's switch for where the tag is after one is never consulted.
	 */
	build_max(1300U, 3U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len));
	sel1s = log_sel1s(&tag);
	restore(T2T_PAST_FILL, 0x00U);
	tag.fault = (struct t2t_fault){.at = sel1s,
				       .on = T2T_ON_SEL1,
				       .kind = T2T_FAULT_FULL_BYTE,
				       .count = TEST_SELECT_TRIES};
	ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len);
	zassert_equal(ret, -EPROTO, "%d", ret);
	check_call(&tag, ret, false);
	zassert_equal(log_sel1s(&tag), sel1s + TEST_SELECT_TRIES - 1U);
	for (unsigned int k = tag.exchanges - TEST_SELECT_TRIES; k < tag.exchanges; k++) {
		zassert_true(t2t_log_is_sel1(&tag.log[k]), "exchange %u", k);
	}
	zassert_not_equal(last_read_sector(&tag), 0U);
	zassert_equal(tag.sector, last_read_sector(&tag), "the tag in sector %u", tag.sector);

	/* After an error of a READ in sector 2, the return; after -EIO, none. */
	build_max(1800U, 3U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len));
	clean = tag;
	for (unsigned int k = 0U; k < clean.exchanges; k++) {
		static const int codes[] = {-EPROTO, -ETIMEDOUT, -EBADMSG, -EIO, -ECANCELED};

		if (!t2t_log_is_read(&clean.log[k]) || (clean.log[k].sector != 2U)) {
			continue;
		}
		for (size_t c = 0U; c < ARRAY_SIZE(codes); c++) {
			bool at_once = (codes[c] == -EIO) || (codes[c] == -ECANCELED);

			for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
				restore(T2T_PAST_FILL, 0x00U);
				tag.after = afters[a];
				tag.fault = (struct t2t_fault){.at = k + 1U,
							       .on = T2T_ON_ANY,
							       .kind = T2T_FAULT_ERRNO,
							       .ret = codes[c]};
				ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf),
							 &len);
				zassert_equal(ret, codes[c], "READ %u: %d", k + 1U, ret);
				check_call(&tag, ret, false);
				/* t2t.h: a READ error leaves S; the return selects sector 0. */
				zassert_equal(tag.exchanges, at_once ? k + 1U : k + 3U, "READ %u",
					      k + 1U);
				zassert_equal(tag.sector, at_once ? 2U : 0U);
			}
		}
		break;
	}
}

ZTEST(t2t_sector, test_detection_returns_to_sector_0)
{
	static struct nfcs_t2t_tag info;

	/* nfcs_t2t_detect() step 4: the walk selected sector 1; on 0 the tag is in sector 0. */
	img_start(&im, 0xFF);
	while (im.s.len < 1006U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 3U, 5U, NULL);
	img_commit(&im);
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		uint8_t secs[4];
		int ret;

		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		ret = nfcs_t2t_detect(t2t_tag_exchange, &tag, &info);
		zassert_ok(ret, "%d", ret);
		check_call(&tag, ret, false);
		zassert_equal(info.tlv, 1006U);
		zassert_equal(info.len_size, 3U);
		zassert_equal(info.msg_len, 5U);
		zassert_equal(selections(&tag, secs, sizeof(secs)), 2U);
		zassert_mem_equal(secs, ((uint8_t[]){1, 0}), 2);
		zassert_equal(tag.sector, 0U);
	}
}

ZTEST(t2t_sector, test_the_exchanges_of_a_selection)
{
	/* Data index 1123, the message's last, at ByteAddr 1651: sector 1. */
	build_max(1100U, 3U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf), &(size_t){0}));
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		const struct t2t_log_entry *e = &tag.log[k];

		if (t2t_log_is_sel1(e)) {
			/* t2t.h "Exchanges": C2h FFh, timeout 100 ms. T2TOP Table 5. */
			zassert_mem_equal(e->tx, ((uint8_t[]){0xC2, 0xFF}), 2);
			zassert_true(K_TIMEOUT_EQ(e->timeout, K_MSEC(TEST_XFER_TIMEOUT_MS)));
			zassert_equal(e->rx_cap, 1U);
		} else if (e->kind == T2T_LOG_SEL2) {
			/*
			 * SecNo, 00h 00h 00h; a timeout of K_MSEC() of 21 ms (t2t.h,
			 * CHOSEN departure from Req 9.8.3.3). The window on air, at
			 * least that once rounded to ticks, is checked where the
			 * backend builds it (integration test_sectors.c).
			 */
			zassert_equal(e->tx_len, 4U);
			zassert_mem_equal(&e->tx[1], ((uint8_t[]){0x00, 0x00, 0x00}), 3);
			zassert_true(K_TIMEOUT_EQ(e->timeout, K_MSEC(TEST_SEL2_TIMEOUT_MS)));
			zassert_equal(e->rx_cap, 1U);
			zassert_equal(e->ret, -ETIMEDOUT, "the passive ACK");
		}
	}
	zassert_equal(log_sel1s(&tag), 2U);
	zassert_equal(log_sel2s(&tag), 2U);
}

ZTEST_SUITE(t2t_sector, NULL, NULL, NULL, NULL, NULL);
