/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 2.3 (RQ_T2T_MEM_014),
 *          2.3.4 (RQ_T2T_MEM_031), 5.1, 5.3, 6.1 item 3, 6.4.1 (RQ_T2T_NDA_011 to _013), 6.4.2
 *          (RQ_T2T_NDA_014 to _018); subsys/nfc_stack/tag/t2t.h (the contract under test);
 *          include/nfc_stack/rw.h "The length of the message, and a part of it"
 */

/* nfcs_t2t_ndef_len() and nfcs_t2t_read_ndef_range(). */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

#define CANARY    0xA5U
#define LEN_UNSET ((size_t)0x1234U)

/* T2TOP section 6.1 item 3: D <= 255 x 8; less the T byte and a 3-byte L field (2.3). */
#define DOC_MSG_LEN_MAX (255U * 8U - 1U - 3U)

static struct img im;
static uint8_t buf[2100];
/* The log of a reference call on the same image. */
static struct t2t_tag ref;

static const enum t2t_after afters[] = {T2T_AFTER_FALLS_BACK, T2T_AFTER_STAYS};

/* As tests/tag/t2t/src/test_read.c builds its images: @p n bytes, areas inside it or not. */
static void build(uint16_t n, bool areas, uint8_t cc2)
{
	uint8_t lf = (n <= 254U) ? 1U : 3U;

	if (cc2 == 0U) {
		size_t need = (areas ? 10U : 1U) + 1U + lf + n + 1U;

		cc2 = (uint8_t)MAX(DIV_ROUND_UP(need, 8U), 2U);
	}
	img_start(&im, cc2);
	if (areas) {
		/* Memory Control 80h 08h 03h: 64, 8 bytes. Lock Control C8h 10h 44h: 200, 2. */
		img_ctrl(&im, 0x02, 0x80, 0x08, 0x03, 64U, 8U);
		img_ctrl(&im, 0x01, 0xC8, 0x10, 0x44, 200U, 2U);
	} else {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, lf, n, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
}

/* t2t.h "How large a tag": CC2 FFh and four areas of 256 bytes at 512 to 2048; B = 769. */
static void build_max(uint16_t n)
{
	img_start(&im, 0xFF);
	for (uint8_t p = 1U; p <= 4U; p++) {
		/* Memory Control V0 = p 0h, V1 = 00h (256 bytes, RQ_T2T_MEM_027), V2 = 9. */
		img_ctrl(&im, 0x02, (uint8_t)(p << 4), 0x00, 0x09, (uint32_t)p * 512U, 256U);
	}
	img_ndef(&im, 3U, n, NULL);
	if (im.t + 4U + n < im.d) {
		t2t_tlvs_byte(&im.s, 0xFE);
	}
	/* B = 769 comes from the READ of block 768 (t2t.h "READs"): the memory holds it. */
	im.blocks = 772U;
	img_commit(&im);
}

/* The longest message: CC2 FFh, no area, the TLV at data index 0 with L FFh 07h F4h. */
static void build_longest(void)
{
	img_start(&im, 0xFF);
	img_ndef(&im, 3U, (uint16_t)DOC_MSG_LEN_MAX, NULL);
	/* Data index 2039 at ByteAddr 2055, block 513 = B; the READ of block 512 is held. */
	im.blocks = 516U;
	img_commit(&im);
}

/* An NDEF Message TLV of @p n bytes at data index 1006: its L field in sector 1. */
static void build_tlv_in_sector_1(uint16_t n)
{
	img_start(&im, 0xFF);
	while (im.s.len < 1006U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 3U, n, NULL);
	img_commit(&im);
}

static bool same_log(const struct t2t_tag *a, const struct t2t_tag *b)
{
	if (a->exchanges != b->exchanges) {
		return false;
	}
	for (unsigned int k = 0U; k < MIN(a->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *x = &a->log[k];
		const struct t2t_log_entry *y = &b->log[k];

		if ((x->tx_len != y->tx_len) || (memcmp(x->tx, y->tx, x->tx_len) != 0) ||
		    (x->sector != y->sector) || (x->ret != y->ret) || (x->kind != y->kind)) {
			return false;
		}
	}

	return true;
}

static int len_call(size_t *len)
{
	*len = LEN_UNSET;

	return nfcs_t2t_ndef_len(t2t_tag_exchange, &tag, len);
}

static int range_call(size_t offset, size_t cap, size_t *len, size_t *msg_len)
{
	memset(buf, CANARY, sizeof(buf));
	*len = LEN_UNSET;
	*msg_len = LEN_UNSET;

	return nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, offset, buf, cap, len, msg_len);
}

/* The checks of common.h for a call that never writes. */
static void check_call(int ret)
{
	check_xfers(&tag);
	check_read_rules(&tag, &im, false);
	check_sectors(&tag, &im, ret, false);
	zassert_equal(log_writes(&tag), 0U, "t2t.h: no WRITE at all");
}

/*
 * Every READ after the first covers a block that detection needs (data
 * indexes 0 to t + Lf) or one of the range (t2t.h nfcs_t2t_read_ndef_range()
 * step 4: "Every READ is sent for a block that holds a byte detection needs
 * or a byte of the range"); and the blocks of the last three of B or of a
 * sector come from the READ read_start() gives.
 */
static void check_useful_reads(size_t offset, size_t m)
{
	uint8_t need[T2T_TAG_BLOCKS_MAX / 8U] = {0};
	uint32_t b = img_b(&im, MIN(im.areas.count, TEST_AREAS_MAX));

	need_blocks(&im, 0U, img_l_end(&im), need);
	if (m > 0U) {
		need_blocks(&im, img_l_end(&im) + 1U + (uint32_t)offset,
			    img_l_end(&im) + (uint32_t)(offset + m), need);
	}
	check_tail_reads(&tag, &im, need);

	for (unsigned int k = 1U; k < MIN(tag.exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tag.log[k];
		bool useful = false;

		if (!t2t_log_is_read(e)) {
			continue;
		}
		for (uint32_t blk = t2t_log_block(e); (blk <= t2t_log_block(e) + 3U) && (blk <= b);
		     blk++) {
			useful = useful || ((need[blk / 8U] & BIT(blk % 8U)) != 0U);
		}
		zassert_true(useful, "READ %u of block %u: no byte of detection or of [%zu, +%zu)",
			     k, t2t_log_block(e), offset, m);
	}
}

/* buf holds message bytes @p offset to @p offset + m - 1, and nothing after them. */
static void check_bytes(size_t offset, size_t m)
{
	for (size_t k = 0U; k < m; k++) {
		zassert_equal(buf[k], msg_pattern(offset + k), "offset %zu: byte %zu", offset, k);
	}
	for (size_t k = m; k < sizeof(buf); k++) {
		zassert_equal(buf[k], CANARY, "offset %zu: byte %zu written past m %zu", offset, k,
			      m);
	}
}

static void check_untouched(void)
{
	for (size_t k = 0U; k < sizeof(buf); k++) {
		zassert_equal(buf[k], CANARY, "byte %zu written", k);
	}
}

/* Run a range that must succeed, under every past-end mode, with every check. */
static void range_ok(size_t offset, size_t cap)
{
	size_t m = MIN(cap, (size_t)im.n - offset);

	for (size_t p = 0U; p < ARRAY_SIZE(past_modes); p++) {
		size_t len;
		size_t msg_len;
		int ret;

		restore(past_modes[p].mode, past_modes[p].fill);
		ret = range_call(offset, cap, &len, &msg_len);
		zassert_ok(ret, "%s: n %u offset %zu cap %zu: %d", past_modes[p].name, im.n, offset,
			   cap, ret);
		check_call(ret);
		check_useful_reads(offset, m);
		/* t2t.h step 5: *len = m, *msg_len = n. */
		zassert_equal(len, m, "%s: offset %zu cap %zu: *len %zu", past_modes[p].name,
			      offset, cap, len);
		zassert_equal(msg_len, im.n);
		check_bytes(offset, m);
	}
}

/* The log of nfcs_t2t_detect() alone on the image, into ref. */
static void detect_ref(void)
{
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &(struct nfcs_t2t_tag){0}));
	ref = tag;
}

/* nfcs_t2t_ndef_len() gives n with the exchanges of detection alone, under every past-end mode. */
static void len_is(size_t want)
{
	detect_ref();
	for (size_t p = 0U; p < ARRAY_SIZE(past_modes); p++) {
		size_t len;
		int ret;

		restore(past_modes[p].mode, past_modes[p].fill);
		ret = len_call(&len);
		zassert_ok(ret, "%s: %d", past_modes[p].name, ret);
		zassert_equal(len, want, "%s: *len %zu, expected %zu", past_modes[p].name, len,
			      want);
		check_call(ret);
		check_useful_reads(0U, 0U);
		if (p == 1U) {
			/* t2t.h ndef_len: detection's READs and none for the message. */
			zassert_true(same_log(&tag, &ref), "not the exchanges of detection");
		}
	}
}

ZTEST(t2t_range, test_the_message_length_limit)
{
	/* t2t.h NFCS_T2T_MSG_LEN_MAX; rw.h "Type 2: a message is at most 2036 bytes". */
	zassert_equal(NFCS_T2T_MSG_LEN_MAX, DOC_MSG_LEN_MAX);
	zassert_equal(DOC_MSG_LEN_MAX, 2036U);
}

ZTEST(t2t_range, test_len_one_byte_l_field)
{
	size_t len;

	/* T2TOP 2.3, 6.4.1: Figure 5 holding 03 03 D0 00 00 FE. */
	t2t_tag_load_b1(&tag);
	memcpy(&tag.mem[16], ((uint8_t[]){0x03, 0x03, 0xD0, 0x00, 0x00, 0xFE}), 6);
	zassert_ok(len_call(&len));
	zassert_equal(len, 3U);
	zassert_equal(tag.exchanges, 1U, "the CC and the L field are in READ 03h");
	zassert_mem_equal(tag.log[0].tx, ((uint8_t[]){0x30, 0x03}), 2);
	zassert_equal(log_writes(&tag), 0U);

	/* An image of the tests: 1, 12 and 254 bytes, with and without areas. */
	static const uint16_t ns[] = {1U, 3U, 12U, 254U};

	for (size_t k = 0U; k < ARRAY_SIZE(ns); k++) {
		build(ns[k], false, 0U);
		len_is(ns[k]);
		build(ns[k], true, 0U);
		len_is(ns[k]);
	}
}

ZTEST(t2t_range, test_len_three_byte_l_field)
{
	/* RQ_T2T_MEM_014: FFh 00h FFh is 255. */
	img_start(&im, 0x40);
	img_ndef(&im, 3U, 255U, NULL);
	img_commit(&im);
	zassert_mem_equal(&tag.mem[16], ((uint8_t[]){0x03, 0xFF, 0x00, 0xFF}), 4);
	len_is(255U);

	/* A 3-byte L field holding 5 (below FFh): accepted, t2t.h detection. */
	img_start(&im, 0x40);
	img_ndef(&im, 3U, 5U, NULL);
	img_commit(&im);
	zassert_mem_equal(&tag.mem[16], ((uint8_t[]){0x03, 0xFF, 0x00, 0x05}), 4);
	len_is(5U);
	range_ok(0U, 5U);
	range_ok(4U, 1U);
}

ZTEST(t2t_range, test_len_of_an_empty_tlv_is_enoent)
{
	size_t len;

	/* RQ_T2T_MEM_031, RQ_T2T_NDA_011 step 4; t2t.h ndef_len step 2. */
	t2t_tag_load_b1(&tag);
	zassert_equal(len_call(&len), -ENOENT);
	zassert_equal(len, LEN_UNSET, "t2t.h: *len written in step 3 only");
	check_xfers(&tag);

	t2t_tag_load_b2(&tag, NULL);
	zassert_equal(len_call(&len), -ENOENT);
	zassert_equal(len, LEN_UNSET);

	img_start(&im, 0x06);
	img_ndef(&im, 3U, 0U, NULL);
	img_commit(&im);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(len_call(&len), -ENOENT, "a 3-byte L field of 0");
	zassert_equal(len, LEN_UNSET);
}

ZTEST(t2t_range, test_cc_rejections)
{
	static const struct {
		uint8_t cc[4];
		int want;
	} cases[] = {
		/* T2TOP 6.4.1 step 2, 6.1.1. */
		{{0xE2, 0x10, 0x06, 0x00}, -ENOENT},  {{0xE1, 0x10, 0x06, 0x80}, -ENOENT},
		{{0xE1, 0x10, 0x06, 0x10}, -ENOENT},  {{0xE1, 0x20, 0x06, 0x00}, -ENOTSUP},
		{{0xE1, 0x00, 0x06, 0x00}, -ENOTSUP},
	};

	build(10U, false, 0U);
	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		size_t len;
		size_t msg_len;

		restore(T2T_PAST_FILL, 0x00U);
		memcpy(&tag.mem[12], cases[k].cc, 4);
		zassert_equal(len_call(&len), cases[k].want, "case %zu", k);
		zassert_equal(len, LEN_UNSET);
		zassert_equal(tag.exchanges, 1U);

		restore(T2T_PAST_FILL, 0x00U);
		memcpy(&tag.mem[12], cases[k].cc, 4);
		zassert_equal(range_call(0U, sizeof(buf), &len, &msg_len), cases[k].want,
			      "case %zu", k);
		zassert_equal(len, LEN_UNSET);
		zassert_equal(msg_len, LEN_UNSET);
		zassert_equal(tag.exchanges, 1U);
		check_untouched();
	}
}

ZTEST(t2t_range, test_four_areas_and_a_fifth)
{
	size_t len;
	size_t msg_len;

	/* t2t.h ndef_len and range -ENOTSUP: "a fifth area was found" (NFCS_T2T_AREAS_MAX). */
	img_start(&im, 0x20);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_ctrl(&im, 0x02, 0x90, 0x04, 0x03, 72U, 4U);
	img_ctrl(&im, 0x02, 0xA0, 0x04, 0x03, 80U, 4U);
	img_ctrl(&im, 0x01, 0xB0, 0x08, 0x33, 88U, 1U);
	img_ndef(&im, 1U, 30U, NULL);
	img_commit(&im);
	len_is(30U);
	range_ok(10U, 10U);

	img_start(&im, 0x20);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_ctrl(&im, 0x02, 0x90, 0x04, 0x03, 72U, 4U);
	img_ctrl(&im, 0x02, 0xA0, 0x04, 0x03, 80U, 4U);
	img_ctrl(&im, 0x01, 0xB0, 0x08, 0x33, 88U, 1U);
	img_ctrl(&im, 0x02, 0xC0, 0x04, 0x03, 96U, 4U);
	img_ndef(&im, 1U, 30U, NULL);
	img_commit(&im);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(len_call(&len), -ENOTSUP);
	zassert_equal(len, LEN_UNSET);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(range_call(0U, 30U, &len, &msg_len), -ENOTSUP);
	zassert_equal(msg_len, LEN_UNSET);
	check_untouched();
}

ZTEST(t2t_range, test_the_longest_message)
{
	size_t len;
	size_t msg_len;

	/* T2TOP 6.1 item 3: CC2 FFh, t = 0, L FFh 07h F4h: 2036. */
	build_longest();
	zassert_mem_equal(&tag.mem[16], ((uint8_t[]){0x03, 0xFF, 0x07, 0xF4}), 4);
	len_is(DOC_MSG_LEN_MAX);

	/* rw.h: "every byte of it can be read by either call". */
	range_ok(0U, DOC_MSG_LEN_MAX);
	range_ok(DOC_MSG_LEN_MAX - 1U, 1U);
	range_ok(DOC_MSG_LEN_MAX - 1U, SIZE_MAX);
	range_ok(1000U, 1036U);

	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
	zassert_equal(len, DOC_MSG_LEN_MAX);

	/* One byte more no longer fits D (t2t.h detection: -EPROTO). */
	img_start(&im, 0xFF);
	img_ndef(&im, 3U, (uint16_t)(DOC_MSG_LEN_MAX + 1U), NULL);
	im.blocks = 516U;
	img_commit(&im);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(len_call(&len), -EPROTO);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(range_call(0U, sizeof(buf), &len, &msg_len), -EPROTO);
	check_untouched();
}

ZTEST(t2t_range, test_a_length_past_the_data_area)
{
	size_t len;
	size_t msg_len;

	/* RQ_T2T_NDA_011 step 3, T2TOP 2.3: D = 48, 47 bytes at t = 0 is -EPROTO. */
	img_start(&im, 0x06);
	img_ndef(&im, 1U, 47U, NULL);
	img_commit(&im);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(len_call(&len), -EPROTO);
	zassert_equal(len, LEN_UNSET);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(range_call(0U, 10U, &len, &msg_len), -EPROTO);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(msg_len, LEN_UNSET);
	check_untouched();

	/* 46 bytes end at index 47: accepted. */
	img_start(&im, 0x06);
	img_ndef(&im, 1U, 46U, NULL);
	img_commit(&im);
	len_is(46U);
	range_ok(40U, 10U);
}

ZTEST(t2t_range, test_areas_before_the_tlv_are_jumped_over)
{
	/*
	 * RQ_T2T_NDA_012: a Memory Control area of 8 bytes at
	 * ByteAddr 32 (V0 40h: PageAddr 4, offset 0; V2 03h: pages of 8 bytes;
	 * RQ_T2T_MEM_027), data indexes 16 to 23 jumped over, before the NDEF
	 * Message TLV at data index 20.
	 */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x40, 0x08, 0x03, 32U, 8U);
	while (im.s.len < 20U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 1U, 60U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	zassert_equal(img_phys(&im, 1U, im.t), 44U, "the TLV after the area");
	len_is(60U);
	range_ok(0U, 60U);
	range_ok(17U, 9U);
}

ZTEST(t2t_range, test_len_of_a_tlv_beyond_the_first_sector)
{
	/*
	 * RQ_T2T_NDA_013, T2TOP 5.3: the L field at data index
	 * 1007 to 1009, ByteAddr 1023 to 1025: SECTOR SELECT 1, and sector 0
	 * again before the call returns (t2t.h ndef_len step 4).
	 */
	build_tlv_in_sector_1(5U);
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		size_t len;
		int ret;

		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		ret = len_call(&len);
		zassert_ok(ret, "%d", ret);
		zassert_equal(len, 5U);
		check_call(ret);
		zassert_equal(tag.sector, 0U);
		zassert_true(log_sel2s(&tag) >= 2U, "sector 1 and the return");
	}
	len_is(5U);
	range_ok(0U, 5U);
	range_ok(3U, 2U);
}

ZTEST(t2t_range, test_offset_0_and_room_for_all_is_the_full_read)
{
	static const size_t extra[] = {0U, 1U, 1000U};

	/* t2t.h range "CHOSEN: with offset 0 and cap >= n ... the commands". */
	for (int img = 0; img < 6; img++) {
		switch (img) {
		case 0:
			build(3U, false, 0U);
			break;
		case 1:
			build(254U, true, 0U);
			break;
		case 2:
			build(700U, true, 0U);
			break;
		case 3:
			build_max(2016U);
			break;
		case 4:
			build_longest();
			break;
		default:
			build_tlv_in_sector_1(5U);
			break;
		}

		for (size_t p = 0U; p < ARRAY_SIZE(past_modes); p++) {
			size_t len;
			size_t msg_len;

			restore(past_modes[p].mode, past_modes[p].fill);
			zassert_ok(
				nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
			ref = tag;

			for (size_t x = 0U; x <= ARRAY_SIZE(extra); x++) {
				size_t cap = (x < ARRAY_SIZE(extra)) ? im.n + extra[x] : SIZE_MAX;
				int ret;

				restore(past_modes[p].mode, past_modes[p].fill);
				ret = range_call(0U, cap, &len, &msg_len);
				zassert_ok(ret, "image %d %s cap %zu: %d", img, past_modes[p].name,
					   cap, ret);
				zassert_true(same_log(&tag, &ref),
					     "image %d %s cap %zu: %u exchanges, read %u", img,
					     past_modes[p].name, cap, tag.exchanges, ref.exchanges);
				zassert_equal(len, im.n);
				zassert_equal(msg_len, im.n);
				check_bytes(0U, im.n);
			}
		}
	}
}

ZTEST(t2t_range, test_a_buffer_smaller_than_the_message)
{
	/* rw.h: the full read is -EMSGSIZE; the range reads the first cap bytes. */
	build(300U, true, 0U);
	range_ok(0U, 1U);
	range_ok(0U, 16U);
	range_ok(0U, 299U);

	build_max(1300U);
	range_ok(0U, 1299U);
	range_ok(0U, 700U);
}

ZTEST(t2t_range, test_middle_ranges_jump_over_the_areas)
{
	/*
	 * RQ_T2T_NDA_017: the message of build(300, true) has
	 * the area at ByteAddr 64 (8 bytes) and the one at 200 (2 bytes) inside
	 * it. Every range across them, and ranges either side of them.
	 */
	build(300U, true, 0U);
	for (size_t offset = 0U; offset < 300U; offset += 7U) {
		range_ok(offset, 13U);
	}
	range_ok(299U, 1U);
	range_ok(150U, 150U);
	range_ok(150U, SIZE_MAX);
	range_ok(250U, 49U);
}

ZTEST(t2t_range, test_a_range_across_the_sector_boundary)
{
	uint8_t secs[8];

	/*
	 * RQ_T2T_NDA_018, T2TOP 5.3: no area, t = 0, so message
	 * byte j at ByteAddr 20 + j; bytes 1000 to 1099 at 1020 to 1119.
	 */
	build_longest();
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		size_t len;
		size_t msg_len;
		size_t n = 0U;

		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		zassert_ok(range_call(1000U, 100U, &len, &msg_len));
		check_call(0);
		check_useful_reads(1000U, 100U);
		zassert_equal(len, 100U);
		check_bytes(1000U, 100U);
		for (unsigned int k = 0U; k < tag.exchanges; k++) {
			if ((tag.log[k].kind == T2T_LOG_SEL2) && (tag.log[k].ret == -ETIMEDOUT) &&
			    (n < sizeof(secs))) {
				secs[n++] = tag.log[k].tx[0];
			}
		}
		zassert_equal(n, 2U, "%zu selections", n);
		zassert_mem_equal(secs, ((uint8_t[]){1, 0}), 2);
		zassert_equal(tag.sector, 0U);
	}

	range_ok(1003U, 2U);
	range_ok(1004U, 1U);
	/* The last bytes, in sector 2; sector 1 is not needed. */
	range_ok(2030U, 6U);
	build_max(2016U);
	range_ok(700U, 100U);
	range_ok(1990U, 26U);
}

/* Three images: a message of 40 bytes with areas, one in sector 1, one into sector 1. */
static void build_edge_image(int img)
{
	if (img == 0) {
		build(40U, true, 0U);
	} else if (img == 1) {
		build_tlv_in_sector_1(5U);
	} else {
		build_max(1300U);
	}
}

ZTEST(t2t_range, test_an_offset_at_the_end_reads_0_bytes)
{
	/*
	 * t2t.h range step 3 and include/nfc_stack/rw.h "Edges" (those of
	 * nfcs_ndef_payload_copy()): an offset equal to n gives 0 with *len 0
	 * and *msg_len n; no READ for the message (the exchanges of detection,
	 * and its return to sector 0); buf unchanged.
	 */
	for (int img = 0; img < 3; img++) {
		static const size_t caps[] = {1U, 8U, SIZE_MAX};

		build_edge_image(img);
		detect_ref();
		for (size_t c = 0U; c < ARRAY_SIZE(caps); c++) {
			size_t len;
			size_t msg_len;
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			ret = range_call(im.n, caps[c], &len, &msg_len);
			zassert_ok(ret, "image %d cap %zu: %d", img, caps[c], ret);
			zassert_equal(len, 0U, "image %d: *len %zu", img, len);
			zassert_equal(msg_len, im.n, "rw.h: *msg_len written at the end");
			check_untouched();
			check_call(ret);
			zassert_true(same_log(&tag, &ref), "image %d: not detection alone", img);
		}
	}
}

ZTEST(t2t_range, test_an_offset_past_the_end_is_einval)
{
	/*
	 * t2t.h range step 3 and include/nfc_stack/rw.h "Edges": an offset
	 * past n is -EINVAL with *msg_len still written; no READ for the
	 * message (the exchanges of detection, and its return to sector 0);
	 * buf unchanged. *len: written on 0 only (t2t.h @param len), so
	 * unchanged.
	 */
	for (int img = 0; img < 3; img++) {
		const size_t offsets[] = {1U, 2U, 255U, 4096U, SIZE_MAX - 1U, SIZE_MAX};

		build_edge_image(img);
		detect_ref();

		for (size_t k = 0U; k < ARRAY_SIZE(offsets); k++) {
			size_t offset = (offsets[k] <= 255U) ? im.n + offsets[k] : offsets[k];
			size_t len;
			size_t msg_len;
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			ret = range_call(offset, 8U, &len, &msg_len);
			zassert_equal(ret, -EINVAL, "image %d offset %zu: %d", img, offset, ret);
			zassert_equal(msg_len, im.n, "rw.h: *msg_len written past the end");
			zassert_equal(len, LEN_UNSET, "t2t.h: *len written in step 5 only");
			check_untouched();
			check_call(ret);
			zassert_true(same_log(&tag, &ref),
				     "image %d offset %zu: not detection alone", img, offset);
		}
	}
}

ZTEST(t2t_range, test_a_walk_until_a_read_of_0_bytes)
{
	size_t offset = 0U;
	size_t calls = 0U;

	/*
	 * include/nfc_stack/rw.h "Edges": a caller that adds *len to its offset
	 * may go on until a read gives *len 0. 300 bytes in chunks of 100: the
	 * fourth call, at offset 300, is that read.
	 */
	build(300U, true, 0U);
	for (;;) {
		size_t len;
		size_t msg_len;

		restore(T2T_PAST_FILL, 0x00U);
		zassert_ok(range_call(offset, 100U, &len, &msg_len), "offset %zu", offset);
		zassert_equal(msg_len, 300U);
		calls++;
		if (len == 0U) {
			break;
		}
		check_bytes(offset, len);
		offset += len;
		zassert_true(calls <= 4U, "no read of 0 bytes");
	}
	zassert_equal(offset, 300U);
	zassert_equal(calls, 4U);
}

ZTEST(t2t_range, test_length_0_is_enoent_whatever_the_offset)
{
	static const size_t offsets[] = {0U, 1U, 5U, SIZE_MAX};

	/* RQ_T2T_NDA_015; t2t.h range step 2, before step 3: no offset is looked at. */
	for (int img = 0; img < 2; img++) {
		if (img == 0) {
			t2t_tag_load_b2(&tag, NULL);
		} else {
			t2t_tag_load_b1(&tag);
		}
		pristine = tag;
		for (size_t k = 0U; k < ARRAY_SIZE(offsets); k++) {
			size_t len;
			size_t msg_len;

			tag = pristine;
			t2t_tag_clear_log(&tag);
			zassert_equal(range_call(offsets[k], 8U, &len, &msg_len), -ENOENT,
				      "offset %zu", offsets[k]);
			zassert_equal(len, LEN_UNSET);
			zassert_equal(msg_len, LEN_UNSET, "t2t.h: *msg_len written in step 5 only");
			check_untouched();
			check_xfers(&tag);
		}
	}
}

ZTEST(t2t_range, test_an_error_at_every_read)
{
	static const struct {
		enum t2t_fault_kind kind;
		int ret;
		int want;
	} faults[] = {
		/* t2t.h "Errors of the exchange": NACK and short answers too. */
		{T2T_FAULT_ERRNO, -ETIMEDOUT, -ETIMEDOUT},
		{T2T_FAULT_ERRNO, -EBADMSG, -EBADMSG},
		{T2T_FAULT_ERRNO, -EIO, -EIO},
		{T2T_FAULT_ERRNO, -ECANCELED, -ECANCELED},
		{T2T_FAULT_ERRNO, -EMSGSIZE, -EPROTO},
		{T2T_FAULT_ERRNO, -EPROTO, -EPROTO},
		{T2T_FAULT_SHORT, 0, -EPROTO},
		{T2T_FAULT_FULL_BYTE, 0, -EPROTO},
		{T2T_FAULT_PARTIAL, 0, -EPROTO},
		{T2T_FAULT_FOUR_BITS, 0, -EPROTO},
	};
	const size_t offset = 50U;
	const size_t cap = 200U;
	unsigned int detect_reads;
	unsigned int reads;
	size_t len;
	size_t msg_len;

	build(300U, true, 0U);
	detect_ref();
	detect_reads = ref.reads;
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(range_call(offset, cap, &len, &msg_len));
	reads = tag.reads;
	zassert_true(reads > detect_reads + 1U, "the range takes several READs");

	for (unsigned int at = 1U; at <= reads; at++) {
		for (size_t f = 0U; f < ARRAY_SIZE(faults); f++) {
			size_t got = 0U;
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = at,
						       .on = T2T_ON_READ,
						       .kind = faults[f].kind,
						       .ret = faults[f].ret};
			ret = range_call(offset, cap, &len, &msg_len);
			zassert_equal(ret, faults[f].want, "READ %u of %u, fault %zu: %d", at,
				      reads, f, ret);
			zassert_equal(tag.exchanges, at, "READ %u, fault %zu", at, f);
			zassert_equal(len, LEN_UNSET, "READ %u, fault %zu: *len written", at, f);
			zassert_equal(msg_len, LEN_UNSET, "READ %u, fault %zu", at, f);

			/* t2t.h @param buf: the bytes read so far, in order; none on detection. */
			while ((got < cap) && (buf[got] == msg_pattern(offset + got))) {
				got++;
			}
			if (at <= detect_reads) {
				check_untouched();
				continue;
			}
			for (size_t k = got; k < sizeof(buf); k++) {
				zassert_equal(buf[k], CANARY, "READ %u, fault %zu: byte %zu", at, f,
					      k);
			}
		}
	}

	/* nfcs_t2t_ndef_len(): the same codes at every READ of detection. */
	for (unsigned int at = 1U; at <= detect_reads; at++) {
		for (size_t f = 0U; f < ARRAY_SIZE(faults); f++) {
			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = at,
						       .on = T2T_ON_READ,
						       .kind = faults[f].kind,
						       .ret = faults[f].ret};
			zassert_equal(len_call(&len), faults[f].want, "len, READ %u, fault %zu", at,
				      f);
			zassert_equal(len, LEN_UNSET);
			zassert_equal(tag.exchanges, at);
		}
	}
}

ZTEST(t2t_range, test_bad_arguments_send_nothing)
{
	size_t len = LEN_UNSET;
	size_t msg_len = LEN_UNSET;

	/* t2t.h: -EINVAL, nothing sent, nothing written. */
	build(10U, false, 0U);
	restore(T2T_PAST_FILL, 0x00U);
	memset(buf, CANARY, sizeof(buf));
	zassert_equal(nfcs_t2t_ndef_len(NULL, &tag, &len), -EINVAL);
	zassert_equal(nfcs_t2t_ndef_len(t2t_tag_exchange, &tag, NULL), -EINVAL);
	zassert_equal(nfcs_t2t_read_ndef_range(NULL, &tag, 0U, buf, 8U, &len, &msg_len), -EINVAL);
	zassert_equal(
		nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, 0U, NULL, 8U, &len, &msg_len),
		-EINVAL);
	zassert_equal(nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, 0U, buf, 8U, NULL, &msg_len),
		      -EINVAL);
	zassert_equal(nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, 0U, buf, 0U, &len, &msg_len),
		      -EINVAL);
	/* cap 0 with an offset past the end: still the argument check, nothing sent. */
	zassert_equal(
		nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, 100U, buf, 0U, &len, &msg_len),
		-EINVAL);
	zassert_equal(tag.exchanges, 0U);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(msg_len, LEN_UNSET);
	check_untouched();
}

ZTEST(t2t_range, test_a_null_msg_len_is_accepted)
{
	size_t len;
	size_t msg_len;

	/*
	 * t2t.h @param msg_len "or NULL": the same exchanges and bytes as with
	 * it, on 0 (at the end too) and on the -EINVAL past the end.
	 */
	build(300U, true, 0U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(range_call(20U, 100U, &len, &msg_len));
	ref = tag;
	restore(T2T_PAST_FILL, 0x00U);
	memset(buf, CANARY, sizeof(buf));
	len = LEN_UNSET;
	zassert_ok(nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, 20U, buf, 100U, &len, NULL));
	zassert_true(same_log(&tag, &ref));
	zassert_equal(len, 100U);
	check_bytes(20U, 100U);

	detect_ref();
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, 301U, buf, 8U, &len, NULL),
		      -EINVAL);
	zassert_true(same_log(&tag, &ref));

	restore(T2T_PAST_FILL, 0x00U);
	len = LEN_UNSET;
	zassert_ok(nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, 300U, buf, 8U, &len, NULL));
	zassert_equal(len, 0U);
	zassert_true(same_log(&tag, &ref));
}

ZTEST(t2t_range, test_reads_within_the_bounds)
{
	/*
	 * t2t.h "Run context": detect, length, read and range read
	 * within NFCS_T2T_READ_MAX_READS(B, A) and _SELECTS(B), checked by
	 * check_read_rules() and check_sectors(). B = 255 (CC2 7Eh, no area:
	 * D = 1008, data index 1007 at ByteAddr 1023, as test_read.c) and B = 769.
	 */
	img_start(&im, 0x7E);
	img_ndef(&im, 3U, 1004U, NULL);
	img_commit(&im);
	zassert_equal(img_b(&im, 0U), 255U);
	len_is(1004U);
	range_ok(0U, 1004U);
	range_ok(1003U, 1U);
	range_ok(500U, 300U);

	build_max(2016U);
	zassert_equal(img_b(&im, 4U), 769U);
	len_is(2016U);
	range_ok(0U, 2016U);
	range_ok(2015U, 1U);
	range_ok(1U, 2014U);
	zassert_true(tag.exchanges <= 225U, "%u exchanges", tag.exchanges);
}

ZTEST(t2t_range, test_a_failed_return_to_sector_0_replaces_the_result)
{
	unsigned int sel2s;
	size_t len;
	size_t msg_len;
	int ret;

	/*
	 * t2t.h range step 6 and ndef_len step 4 (T2TOP 5.3,
	 * RQ_T2T_CSE_017): the return's packet 2 refused on every try replaces
	 * 0 with -EPROTO; *len, *msg_len and buf keep what was written.
	 */
	build_max(1300U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(range_call(700U, 100U, &len, &msg_len));
	sel2s = log_sel2s(&tag);
	zassert_true(sel2s >= 2U, "the range reaches sector 1");
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		tag.fault = (struct t2t_fault){.at = sel2s,
					       .on = T2T_ON_SEL2,
					       .kind = T2T_FAULT_ERRNO,
					       .ret = -EPROTO,
					       .count = TEST_SELECT_TRIES};
		ret = range_call(700U, 100U, &len, &msg_len);
		zassert_equal(ret, -EPROTO, "%d", ret);
		check_call(ret);
		zassert_equal(len, 100U);
		zassert_equal(msg_len, 1300U);
		check_bytes(700U, 100U);
	}

	build_tlv_in_sector_1(5U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(len_call(&len));
	sel2s = log_sel2s(&tag);
	for (size_t a = 0U; a < ARRAY_SIZE(afters); a++) {
		restore(T2T_PAST_FILL, 0x00U);
		tag.after = afters[a];
		tag.fault = (struct t2t_fault){.at = sel2s,
					       .on = T2T_ON_SEL2,
					       .kind = T2T_FAULT_ERRNO,
					       .ret = -EPROTO,
					       .count = TEST_SELECT_TRIES};
		ret = len_call(&len);
		zassert_equal(ret, -EPROTO, "%d", ret);
		check_call(ret);
		zassert_equal(len, 5U, "t2t.h ndef_len step 4: *len keeps what step 3 wrote");
	}

	/* -EIO ends the call at once: no return to sector 0 (t2t.h). */
	build_max(1300U);
	restore(T2T_PAST_FILL, 0x00U);
	tag.fault = (struct t2t_fault){
		.at = 1U, .on = T2T_ON_SEL1, .kind = T2T_FAULT_ERRNO, .ret = -EIO};
	ret = range_call(700U, 100U, &len, &msg_len);
	zassert_equal(ret, -EIO);
	check_call(ret);
	zassert_true(t2t_log_is_sel1(&tag.log[tag.exchanges - 1U]), "sent after -EIO");
}

ZTEST(t2t_range, test_nothing_is_kept_between_calls)
{
	size_t len;
	size_t msg_len;

	/* t2t.h: detection at the start of every call; the tag changed between two calls. */
	build(100U, false, 0U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(range_call(10U, 10U, &len, &msg_len));
	zassert_equal(msg_len, 100U);

	/* L 100 -> 50 (data index 2: the null TLV, T, L). */
	tag.mem[18] = 50U;
	t2t_tag_clear_log(&tag);
	zassert_ok(range_call(10U, 100U, &len, &msg_len));
	zassert_equal(msg_len, 50U);
	zassert_equal(len, 40U);
	zassert_equal(t2t_log_block(&tag.log[0]), 3U, "READ 03h first again");
	t2t_tag_clear_log(&tag);
	zassert_ok(len_call(&len));
	zassert_equal(len, 50U);
	zassert_equal(t2t_log_block(&tag.log[0]), 3U);

	/* Shrunk below the offset: -EINVAL with the new length (t2t.h range step 3). */
	t2t_tag_clear_log(&tag);
	zassert_equal(range_call(60U, 10U, &len, &msg_len), -EINVAL);
	zassert_equal(msg_len, 50U);
	/* Emptied: -ENOENT. */
	tag.mem[18] = 0U;
	t2t_tag_clear_log(&tag);
	zassert_equal(range_call(10U, 10U, &len, &msg_len), -ENOENT);
	zassert_equal(len_call(&len), -ENOENT);
}

ZTEST_SUITE(t2t_range, NULL, NULL, NULL, NULL, NULL);
