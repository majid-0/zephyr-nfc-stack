/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.3, 5.2, 6.1,
 *          6.3, 6.4.3 and Appendices B, C.4, C.10; subsys/nfc_stack/tag/t2t.h
 */

/* nfcs_t2t_write_ndef(). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static struct img im;
static struct exp_writes xw;
static struct t2t_tag clean;
/* Large enough for the lengths no 16-bit word holds; only the first bytes are set. */
static uint8_t wmsg[70000];

/* The bytes the tests write; unlike msg_pattern(), so an old message differs. */
static void make_msg(size_t n)
{
	for (size_t k = 0U; k < MIN(n, 2048U); k++) {
		wmsg[k] = (uint8_t)(0x40U + k * 3U + (k >> 8));
	}
}

/* Write @p n bytes under every past-end behaviour and check everything t2t.h fixes. */
static void write_case(size_t n)
{
	make_msg(n);
	oracle_write(&pristine, &im, wmsg, n, &xw);

	for (size_t m = 0U; m < ARRAY_SIZE(past_modes); m++) {
		int ret;

		restore(past_modes[m].mode, past_modes[m].fill);
		ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n);
		zassert_ok(ret, "%s: n %zu: %d", past_modes[m].name, n, ret);
		check_xfers(&tag);
		check_read_rules(&tag, &im, true);
		check_sectors(&tag, &im, ret, true);
		check_write_log(&tag, &xw);
		check_no_useless_read(&tag, &im, &xw);
		{
			uint8_t need[T2T_TAG_BLOCKS_MAX / 8U];

			memcpy(need, xw.partial, sizeof(need));
			need_blocks(&im, 0U, img_l_end(&im), need);
			check_tail_reads(&tag, &im, need);
		}
		/* t2t.h "Run context": at most B WRITEs. */
		zassert_true(log_writes(&tag) <= img_b(&im, im.areas.count));
	}

	check_prefixes(&pristine, &im, &xw, wmsg, n);
}

/* Expect @p want from a write of @p n bytes, with nothing written. */
static void write_refused(size_t n, int want)
{
	make_msg(n);
	for (size_t m = 0U; m < ARRAY_SIZE(past_modes); m++) {
		int ret;

		restore(past_modes[m].mode, past_modes[m].fill);
		ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n);
		zassert_equal(ret, want, "%s: n %zu: %d, expected %d", past_modes[m].name, n, ret,
			      want);
		check_xfers(&tag);
		check_sectors(&tag, &im, ret, true);
		zassert_equal(log_writes(&tag), 0U, "n %zu: a WRITE was sent", n);
		zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	}
}

static void expect_write(size_t k, uint8_t bno, const uint8_t d[4])
{
	zassert_true(k < xw.count);
	zassert_equal(xw.bno[k], bno, "oracle WRITE %zu: block %u", k, xw.bno[k]);
	zassert_mem_equal(xw.data[k], d, 4, "oracle WRITE %zu", k);
}

ZTEST(t2t_write, test_appendix_c4_static)
{
	static const uint8_t empty_msg[3] = {0xD0, 0x00, 0x00};

	/* T2TOP Appendix C.4 on Figure 5: WRITE 4, 5, 4. */
	t2t_tag_load_b1(&tag);
	pristine = tag;
	img_start(&im, 0x06);
	im.t = 0U;
	im.lf = 1U;
	im.has_ndef = true;

	memcpy(wmsg, empty_msg, 3);
	oracle_write(&pristine, &im, wmsg, 3U, &xw);
	zassert_equal(xw.count, 3U);
	/* A2 04 03 00 D0 00 */
	expect_write(0U, 4U, (uint8_t[]){0x03, 0x00, 0xD0, 0x00});
	/* A2 05 00 FE Data6 Data7: Data6, Data7 are ByteAddr 22, 23 as read. */
	expect_write(1U, 5U, (uint8_t[]){0x00, 0xFE, pristine.mem[22], pristine.mem[23]});
	/* A2 04 03 03 D0 00 */
	expect_write(2U, 4U, (uint8_t[]){0x03, 0x03, 0xD0, 0x00});

	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, empty_msg, 3U));
	check_xfers(&tag);
	check_read_rules(&tag, &im, true);
	check_write_log(&tag, &xw);
	check_no_useless_read(&tag, &im, &xw);
	check_prefixes(&pristine, &im, &xw, empty_msg, 3U);
}

ZTEST(t2t_write, test_appendix_c10_dynamic)
{
	static const uint8_t empty_msg[3] = {0xD0, 0x00, 0x00};
	struct t2t_layout l;

	/* T2TOP Appendix C.10 on Figure 6: WRITE 6, 7, 6 (bytes from Figure 6, not C.10's 30h). */
	t2t_tag_load_b2(&tag, &l);
	pristine = tag;
	img_start(&im, 0x0C);
	im.areas = l;
	im.ctl_index[0] = 0U;
	im.ctl_index[1] = 5U;
	im.t = 10U;
	im.lf = 1U;
	im.has_ndef = true;

	memcpy(wmsg, empty_msg, 3);
	oracle_write(&pristine, &im, wmsg, 3U, &xw);
	zassert_equal(xw.count, 3U);
	expect_write(0U, 6U, (uint8_t[]){0x0F, 0x03, 0x03, 0x00});
	expect_write(1U, 7U, (uint8_t[]){0xD0, 0x00, 0x00, 0xFE});
	expect_write(2U, 6U, (uint8_t[]){0x0F, 0x03, 0x03, 0x03});

	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, empty_msg, 3U));
	check_xfers(&tag);
	check_read_rules(&tag, &im, true);
	check_write_log(&tag, &xw);
	check_no_useless_read(&tag, &im, &xw);
	check_prefixes(&pristine, &im, &xw, empty_msg, 3U);
	/* Lock2 and the reserved bytes are as before. */
	zassert_mem_equal(&tag.mem[112], &pristine.mem[112], 16);
}

ZTEST(t2t_write, test_one_byte_lengths_on_the_static_tag)
{
	static const size_t lens[] = {1U, 2U, 3U, 10U, 44U, 45U, 46U};

	/* Figure 5: D = 48, t = 0; room 48 (Appendix C.4). */
	for (size_t k = 0U; k < ARRAY_SIZE(lens); k++) {
		t2t_tag_load_b1(&tag);
		pristine = tag;
		img_start(&im, 0x06);
		im.lf = 1U;
		im.has_ndef = true;
		write_case(lens[k]);
	}
}

ZTEST(t2t_write, test_three_byte_length_across_two_blocks)
{
	make_msg(300U);

	/* t = 2: t + 1 at block 4 byte 3, t + 2 and t + 3 at block 5 bytes 0 and 1. */
	img_start(&im, 0x40);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x00, 0x00}, 2U);
	img_ndef(&im, 1U, 0U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);

	oracle_write(&pristine, &im, wmsg, 300U, &xw);
	/* Pass a first: block 4 with the length 00h, block 5 with t + 2, t + 3 as read. */
	expect_write(0U, 4U, (uint8_t[]){0x00, 0x00, 0x03, 0x00});
	expect_write(1U, 5U, (uint8_t[]){0xFE, pristine.mem[21], wmsg[0], wmsg[1]});
	/* Pass b, descending: block 5 with 01h 2Ch, then block 4 with FFh: the last WRITE. */
	expect_write(xw.count - 2U, 5U, (uint8_t[]){0x01, 0x2C, wmsg[0], wmsg[1]});
	expect_write(xw.count - 1U, 4U, (uint8_t[]){0x00, 0x00, 0x03, 0xFF});

	write_case(300U);
	write_case(255U);
	write_case(256U);
	write_case(254U);
}

ZTEST(t2t_write, test_message_across_areas)
{
	static const size_t lens[] = {1U, 60U, 254U, 255U, 400U};

	/* Areas at 64 (8 bytes) and 200 (2 bytes, lock), D = 640. */
	for (size_t k = 0U; k < ARRAY_SIZE(lens); k++) {
		img_start(&im, 0x50);
		img_ctrl(&im, 0x02, 0x80, 0x08, 0x03, 64U, 8U);
		img_ctrl(&im, 0x01, 0xC8, 0x10, 0x44, 200U, 2U);
		img_ndef(&im, 1U, 0U, NULL);
		t2t_tlvs_byte(&im.s, 0xFE);
		img_commit(&im);
		write_case(lens[k]);
		/* The area bytes are as before. */
		zassert_mem_equal(&tag.mem[64], &pristine.mem[64], 8);
		zassert_mem_equal(&tag.mem[200], &pristine.mem[200], 2);
	}
}

ZTEST(t2t_write, test_length_field_split_by_an_area)
{
	/* Area 64..67. T at index 46 (ByteAddr 62); L bytes at 63, 68, 69. */
	img_start(&im, 0x40);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	while (im.s.len < 46U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	write_case(300U);
	/* Pass b ends with block 15, the block of t + 1, after block 17. */
	zassert_equal(xw.bno[xw.count - 1U], 15U);
	zassert_equal(xw.bno[xw.count - 2U], 17U);

	/* T at index 47 (ByteAddr 63), L at 68: T and L in two blocks across the area. */
	img_start(&im, 0x40);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	while (im.s.len < 47U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	write_case(10U);
	write_case(300U);
}

ZTEST(t2t_write, test_old_length_three_bytes_new_one_and_the_reverse)
{
	/* An old 3-byte L field: its last two bytes become message bytes. */
	img_start(&im, 0x40);
	t2t_tlvs_byte(&im.s, 0x00);
	img_ndef(&im, 3U, 300U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	write_case(20U);
	write_case(254U);

	/* An old 1-byte L field: t + 2 and t + 3 keep their values in pass a. */
	img_start(&im, 0x40);
	t2t_tlvs_byte(&im.s, 0x00);
	img_ndef(&im, 1U, 20U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	write_case(300U);
	write_case(255U);
}

ZTEST(t2t_write, test_bytes_that_are_not_message_bytes_are_kept)
{
	/*
	 * Lock area 66 (82h 08h 33h: 8 x 8 + 2, 8 bits) holding 5Ch, reserved
	 * area 69..70 (85h 02h 03h). The message crosses blocks 16 and 17.
	 */
	img_start(&im, 0x20);
	img_ctrl(&im, 0x01, 0x82, 0x08, 0x33, 66U, 1U);
	img_ctrl(&im, 0x02, 0x85, 0x02, 0x03, 69U, 2U);
	img_ndef(&im, 1U, 120U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	tag.mem[66] = 0x5CU;
	pristine = tag;

	/* A shorter message: the old bytes after the new Terminator stay. */
	write_case(30U);
	zassert_equal(tag.mem[66], 0x5CU);
	write_case(100U);
	write_case(130U);
	zassert_equal(tag.mem[66], 0x5CU);
}

ZTEST(t2t_write, test_terminator_only_when_a_data_byte_is_left)
{
	/* D = 48, t = 0. 46 bytes end at index 47 = D - 1: no Terminator (RQ_T2T_NDA_022 3). */
	t2t_tag_load_b1(&tag);
	pristine = tag;
	img_start(&im, 0x06);
	im.lf = 1U;
	im.has_ndef = true;
	write_case(46U);
	zassert_equal(xw.final[63], wmsg[45]);

	/* 45 bytes: the Terminator is the last data byte. */
	write_case(45U);
	zassert_equal(tag.mem[63], 0xFE);

	/* Lf = 3, room exactly 1 + 3 + n: D - t = 260, n = 256. */
	img_start(&im, 0x21);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x00, 0x00, 0x00, 0x00}, 4U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	zassert_equal(im.d - im.t, 260U);
	write_case(256U);
	write_case(255U);
}

ZTEST(t2t_write, test_room_exactly_and_one_byte_short)
{
	/* D = 48, t = 0: room 48 = 1 + 1 + 46 (Appendix C.4 counts it so). */
	t2t_tag_load_b1(&tag);
	pristine = tag;
	write_refused(47U, -ENOSPC);

	/* D - t = 256: 254 bytes fit (1 + 1 + 254), 255 need 1 + 3 + 255 = 259. */
	img_start(&im, 0x20);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	write_case(254U);
	img_commit(&im);
	write_refused(255U, -ENOSPC);
	write_refused(256U, -ENOSPC);

	/* Room counts data bytes only: areas inside the data area do not reduce it. */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x80, 0x20, 0x03, 64U, 32U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	/* D - t = 128 - 5 = 123 = 1 + 1 + 121. */
	write_case(121U);
	img_commit(&im);
	write_refused(122U, -ENOSPC);

	/* D = 2040, t = 0: 2036 bytes would fit, 2037 do not; nor do lengths past FFFEh. */
	img_start(&im, 0xFF);
	img_ndef(&im, 1U, 0U, NULL);
	im.blocks = 256U;
	img_commit(&im);
	write_refused(2037U, -ENOSPC);
	write_refused(65535U, -ENOSPC);
	write_refused(70000U, -ENOSPC);
}

ZTEST(t2t_write, test_the_largest_writes_in_the_first_sector)
{
	/* D = 1008, t = 0, n = 1004: ends at ByteAddr 1023, no Terminator. */
	img_start(&im, 0x7E);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	write_case(1004U);

	/* D = 2040: n = 1003 puts the Terminator at 1023, in sector 0: no selection. */
	img_start(&im, 0xFF);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	write_case(1003U);
	zassert_equal(log_sel1s(&tag), 0U, "a selection for sector 0 alone");
	/*
	 * n = 1004 puts the Terminator at 1024, in sector 1: written there
	 * (T2TOP RQ_T2T_NDA_023), no -ENOTSUP (t2t.h "How large a tag").
	 */
	img_commit(&im);
	write_case(1004U);
	zassert_equal(tag.mem[1024], 0xFEU);
	zassert_true(log_sel2s(&tag) >= 2U);
	/* 3000 bytes do not fit 2040: -ENOSPC, nothing written, no selection. */
	img_commit(&im);
	write_refused(3000U, -ENOSPC);
}

ZTEST(t2t_write, test_state_codes)
{
	static const struct {
		uint8_t cc3;
		int want;
	} cases[] = {
		/* t2t.h write step 2 (RQ_T2T_NDA_020): only CC3 00h is written. */
		{0x0F, -EACCES}, /* READ-ONLY, RQ_T2T_NDA_009 */
		{0x01, -EACCES}, /* write access RFU */
		{0x07, -EACCES},
		{0x08, -EACCES}, /* proprietary */
		{0x0E, -EACCES},
		/* Read access not granted: detection first (step 1), -ENOENT. */
		{0x10, -ENOENT},
		{0x80, -ENOENT},
		{0xF0, -ENOENT},
		{0x8F, -ENOENT},
		{0xFF, -ENOENT},
	};

	img_start(&im, 0x06);
	img_ndef(&im, 1U, 0U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		pristine.mem[15] = cases[k].cc3;
		write_refused(3U, cases[k].want);
	}

	/* -EACCES (step 2) before -ENOSPC (step 3). */
	pristine.mem[15] = 0x0FU;
	write_refused(200U, -EACCES);

	/* Detection (step 1) before CC3 (step 2): a broken structure on a read-only tag. */
	img_start(&im, 0x06);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0xFE, 0x03, 0x00}, 3U);
	img_commit(&im);
	pristine.mem[15] = 0x0FU;
	write_refused(3U, -EPROTO);

	img_start(&im, 0x06);
	img_ndef(&im, 1U, 0U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);

	/* CC3 00h with read access granted: written. */
	pristine.mem[15] = 0x00U;
	write_case(3U);
}

ZTEST(t2t_write, test_detection_errors_come_through)
{
	/* No magic number. */
	img_start(&im, 0x06);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	pristine.mem[12] = 0xE2U;
	write_refused(3U, -ENOENT);

	/* Major version 2. */
	pristine.mem[12] = 0xE1U;
	pristine.mem[13] = 0x20U;
	write_refused(3U, -ENOTSUP);

	/* No NDEF Message TLV before the Terminator (RQ_T2T_NDA_022: nothing written). */
	img_start(&im, 0x06);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x00, 0xFE, 0x03, 0x00}, 4U);
	img_commit(&im);
	write_refused(3U, -EPROTO);

	/* A fifth area. */
	img_start(&im, 0x20);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_ctrl(&im, 0x02, 0x90, 0x04, 0x03, 72U, 4U);
	img_ctrl(&im, 0x02, 0xA0, 0x04, 0x03, 80U, 4U);
	img_ctrl(&im, 0x02, 0xB0, 0x04, 0x03, 88U, 4U);
	img_ctrl(&im, 0x02, 0xC0, 0x04, 0x03, 96U, 4U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	write_refused(3U, -ENOTSUP);
}

ZTEST(t2t_write, test_around_areas_below_block_16)
{
	/*
	 * T2TOP RQ_T2T_NDA_021, NDA_017: the write and the read jump over every
	 * area a TLV names, below block 16 too (t2t.h detect step 3). Inside the
	 * static data area (D = 48): a reserved area at 40 to 43 (5 x 8), the
	 * message from data index 7 (ByteAddr 23) across it.
	 */
	static const size_t lens_a[] = {1U, 16U, 17U, 41U};
	static const size_t lens_c[] = {13U, 30U, 36U};

	for (size_t k = 0U; k < ARRAY_SIZE(lens_a); k++) {
		img_start(&im, 0x06);
		img_ctrl(&im, 0x02, 0x50, 0x04, 0x03, 40U, 4U);
		img_ndef(&im, 1U, 0U, NULL);
		img_commit(&im);
		write_case(lens_a[k]);
		zassert_mem_equal(&tag.mem[40], &pristine.mem[40], 4);
	}

	/* The first area that can be: 21 to 24, right after its TLV and inside READ 03h. */
	img_start(&im, 0x06);
	img_ctrl(&im, 0x02, 0x25, 0x04, 0x03, 21U, 4U);
	img_ndef(&im, 1U, 5U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	zassert_equal(img_phys(&im, 1U, 5U), 25U);
	write_case(10U);
	zassert_mem_equal(&tag.mem[21], &pristine.mem[21], 4);
	write_case(41U);

	/* A lock byte at 56 (7 x 8) and reserved bytes at 63 and 64, across blocks 15 and 16. */
	for (size_t k = 0U; k < ARRAY_SIZE(lens_c); k++) {
		img_start(&im, 0x06);
		img_ctrl(&im, 0x01, 0x70, 0x08, 0x33, 56U, 1U);
		img_ctrl(&im, 0x02, 0x77, 0x02, 0x03, 63U, 2U);
		img_ndef(&im, 1U, 0U, NULL);
		img_commit(&im);
		write_case(lens_c[k]);
		zassert_equal(tag.mem[56], pristine.mem[56]);
		zassert_mem_equal(&tag.mem[63], &pristine.mem[63], 2);
	}
}

/* The faults played at every exchange of a write, and the code t2t.h promises for each. */
struct wfault {
	enum t2t_fault_kind kind;
	int ret;
	bool performed;
	int want_read;
	int want_write;
};

static const struct wfault wfaults[] = {
	/* t2t.h "Errors of the exchange". -EPROTO from a WRITE is a NACK: -EACCES. */
	{T2T_FAULT_ERRNO, -ETIMEDOUT, false, -ETIMEDOUT, -ETIMEDOUT},
	{T2T_FAULT_ERRNO, -ETIMEDOUT, true, -ETIMEDOUT, -ETIMEDOUT},
	{T2T_FAULT_ERRNO, -EBADMSG, false, -EBADMSG, -EBADMSG},
	{T2T_FAULT_ERRNO, -EIO, false, -EIO, -EIO},
	{T2T_FAULT_ERRNO, -ECANCELED, false, -ECANCELED, -ECANCELED},
	{T2T_FAULT_ERRNO, -EMSGSIZE, false, -EPROTO, -EMSGSIZE},
	{T2T_FAULT_ERRNO, -EPROTO, false, -EPROTO, -EACCES},
	/* Answers returned with 0 that are not ACK: -EPROTO. */
	{T2T_FAULT_FULL_BYTE, 0, false, -EPROTO, -EPROTO},
	{T2T_FAULT_SHORT, 0, false, -EPROTO, -EPROTO},
	{T2T_FAULT_PARTIAL, 0, false, -EPROTO, -EPROTO},
};

static void faults_at_every_exchange(size_t n)
{
	unsigned int total;
	unsigned int last_write = 0U;

	make_msg(n);
	oracle_write(&pristine, &im, wmsg, n, &xw);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n));
	clean = tag;
	total = clean.exchanges;
	for (unsigned int p = 1U; p <= total; p++) {
		if (t2t_log_is_write(&clean.log[p - 1U])) {
			last_write = p;
		}
	}

	for (unsigned int p = 1U; p <= total; p++) {
		bool is_write = t2t_log_is_write(&clean.log[p - 1U]);
		unsigned int acked = 0U;

		for (unsigned int j = 0U; j + 1U < p; j++) {
			acked += t2t_log_is_write(&clean.log[j]) ? 1U : 0U;
		}

		for (size_t f = 0U; f < ARRAY_SIZE(wfaults); f++) {
			const struct wfault *wf = &wfaults[f];
			bool done;
			uint8_t l;
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = p,
						       .on = T2T_ON_ANY,
						       .kind = wf->kind,
						       .ret = wf->ret,
						       .performed = wf->performed};
			ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n);
			zassert_equal(ret, is_write ? wf->want_write : wf->want_read,
				      "exchange %u of %u (%s), fault %zu: %d", p, total,
				      is_write ? "WRITE" : "READ", f, ret);
			zassert_equal(tag.exchanges, p, "exchange %u, fault %zu: %u exchanges", p,
				      f, tag.exchanges);

			done = is_write && wf->performed;
			if ((acked == 0U) && !done) {
				/* t2t.h: nothing written yet. */
				zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem),
						  "exchange %u, fault %zu", p, f);
			} else if (done && (p == last_write)) {
				/* The last WRITE carried out without its ACK: the new message. */
				zassert_mem_equal(tag.mem, xw.final, tag.blocks * 4U);
			} else {
				/* t2t.h: the old message is gone, data index t + 1 is 00h. */
				t2t_tag_get(&tag, &im.areas, im.t + 1U, &l, 1U);
				zassert_equal(l, 0x00U, "exchange %u, fault %zu: L %02x", p, f, l);
			}
		}

		/* A WRITE answered with an ACK whose high nibble is set is an ACK (t2t.h). */
		if (is_write) {
			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = p,
						       .on = T2T_ON_ANY,
						       .kind = T2T_FAULT_ACK_HIGH,
						       .performed = true};
			zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, n),
				   "exchange %u: ACK with high bits", p);
			check_write_log(&tag, &xw);
		}
	}
}

ZTEST(t2t_write, test_an_error_at_every_exchange_static)
{
	t2t_tag_load_b1(&tag);
	pristine = tag;
	img_start(&im, 0x06);
	im.lf = 1U;
	im.has_ndef = true;
	faults_at_every_exchange(3U);
	faults_at_every_exchange(30U);
}

ZTEST(t2t_write, test_an_error_at_every_exchange_three_byte_length)
{
	img_start(&im, 0x50);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	t2t_tlvs_byte(&im.s, 0x00);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	/* t = 6: t + 1 at block 5 byte 3, t + 2 and t + 3 in block 6. */
	faults_at_every_exchange(260U);
}

ZTEST(t2t_write, test_a_refused_block_at_every_position)
{
	make_msg(100U);
	img_start(&im, 0x20);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x00, 0x00}, 2U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	oracle_write(&pristine, &im, wmsg, 100U, &xw);

	/* Every block of the WRITE list in turn refuses: NACK, -EACCES (t2t.h). */
	for (size_t k = 0U; k < xw.pass_a; k++) {
		uint8_t l;

		restore(T2T_PAST_FILL, 0x00U);
		t2t_tag_refuse(&tag, xw.bno[k]);
		zassert_equal(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, 100U), -EACCES,
			      "block %u", xw.bno[k]);
		zassert_equal(log_writes(&tag), k + 1U, "block %u: %u WRITEs", xw.bno[k],
			      log_writes(&tag));
		if (k == 0U) {
			zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
		} else {
			t2t_tag_get(&tag, &im.areas, im.t + 1U, &l, 1U);
			zassert_equal(l, 0x00U);
		}
	}
}

/* Build an image: @p pad NULL TLVs, then an NDEF Message TLV of @p old_n bytes with @p old_lf. */
static void build_at(uint8_t cc2, bool area, size_t pad, uint8_t old_lf, uint16_t old_n)
{
	img_start(&im, cc2);
	if (area) {
		/* Memory Control 80h 02h 03h: ByteAddr 64 and 65. */
		img_ctrl(&im, 0x02, 0x80, 0x02, 0x03, 64U, 2U);
	}
	while (im.s.len < pad) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, old_lf, old_n, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
}

ZTEST(t2t_write, test_blocks_written_twice_carry_the_first_write)
{
	/*
	 * t2t.h write, pass b: "all other bytes as after the first pass". Every
	 * position of T in blocks 4 to 10 (so inside and outside the first READ
	 * window, at each byte of a block), old L fields of 1 and 3 bytes, and
	 * new messages that end in the block of the L field (1, 2, 3 bytes) or
	 * use a 3-byte L field split over two blocks (255, 260). A block of
	 * pass b that pass a wrote must be sent with pass a's bytes, not with
	 * those read before it.
	 */
	static const size_t lens[] = {1U, 2U, 3U, 6U, 255U, 260U};

	for (size_t pad = 0U; pad < 28U; pad++) {
		for (uint8_t old = 0U; old < 2U; old++) {
			for (size_t k = 0U; k < ARRAY_SIZE(lens); k++) {
				build_at(0x40, false, pad, old ? 3U : 1U, old ? 300U : 5U);
				write_case(lens[k]);
			}
		}
	}
}

ZTEST(t2t_write, test_blocks_written_twice_with_an_area_inside)
{
	/*
	 * As above with a reserved area at ByteAddr 64 and 65 (block 16): T at
	 * data indexes 42 to 52, so the L field and the first message bytes
	 * share block 15, 16 or 17 with the area or cross it.
	 */
	static const size_t lens[] = {1U, 2U, 3U, 255U, 260U};

	for (size_t pad = 42U; pad <= 52U; pad++) {
		for (uint8_t old = 0U; old < 2U; old++) {
			for (size_t k = 0U; k < ARRAY_SIZE(lens); k++) {
				build_at(0x40, true, pad, old ? 3U : 1U, old ? 300U : 5U);
				write_case(lens[k]);
				zassert_mem_equal(&tag.mem[64], &pristine.mem[64], 2);
			}
		}
	}
}

ZTEST(t2t_write, test_no_terminator_when_the_message_ends_mid_block)
{
	/*
	 * t2t.h write: the Terminator at e + 1 only when e + 1 < D. With a
	 * 1-byte area at 64, data index 63 is ByteAddr 80, byte 0 of block 20;
	 * bytes 81 to 83 of that block are not data. D = 64.
	 */
	img_start(&im, 0x08);
	img_ctrl(&im, 0x02, 0x80, 0x01, 0x03, 64U, 1U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 1U, 63U), 80U);
	/* e = 5 + 1 + 57 = 63 = D - 1: no Terminator, 81 to 83 unchanged. */
	write_case(57U);
	zassert_mem_equal(&tag.mem[81], &pristine.mem[81], 3);
	/* e = 62: the Terminator is data index 63, ByteAddr 80. */
	write_case(56U);
	zassert_equal(tag.mem[80], 0xFE);

	/* A lock area at 81 and 82 after the last data byte, in the same block. */
	img_start(&im, 0x08);
	img_ctrl(&im, 0x02, 0x80, 0x01, 0x03, 64U, 1U);
	img_ctrl(&im, 0x01, 0xA1, 0x10, 0x33, 81U, 2U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	/* e = 10 + 1 + 52 = 63. */
	write_case(52U);
	zassert_mem_equal(&tag.mem[81], &pristine.mem[81], 3);

	/* The same with a 3-byte L field: D = 264, data index 263 at ByteAddr 280. */
	img_start(&im, 0x21);
	img_ctrl(&im, 0x02, 0x80, 0x01, 0x03, 64U, 1U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 1U, 263U), 280U);
	write_case(255U);
	zassert_mem_equal(&tag.mem[281], &pristine.mem[281], 3);
	write_case(254U);
}

ZTEST(t2t_write, test_rooms_smaller_than_t_and_l)
{
	/*
	 * t2t.h write step 3: room is D - t; 1 + Lf + len must fit. D = 48, T
	 * at D - k for k = 2 to 7 (with L = 00h, or a 3-byte L of 0 when it
	 * fits). Room left after T and a 1-byte L: k - 2; after a 3-byte L:
	 * k - 4.
	 */
	static const size_t lens[] = {1U, 2U, 3U, 254U, 255U, 256U};

	for (size_t k = 2U; k <= 7U; k++) {
		for (uint8_t old = 0U; old < 2U; old++) {
			if ((old == 1U) && (k < 4U)) {
				continue;
			}
			img_start(&im, 0x06);
			while (im.s.len < 48U - k) {
				t2t_tlvs_byte(&im.s, 0x00);
			}
			img_ndef(&im, old ? 3U : 1U, 0U, NULL);
			img_commit(&im);

			for (size_t j = 0U; j < ARRAY_SIZE(lens); j++) {
				size_t lf = (lens[j] <= 254U) ? 1U : 3U;

				if (1U + lf + lens[j] <= k) {
					write_case(lens[j]);
					img_commit(&im);
				} else {
					write_refused(lens[j], -ENOSPC);
				}
			}
		}
	}

	/*
	 * A small data area: CC2 = 01h (D = 8) with 03h 00h at data index 6,
	 * room 2, and lengths of 255 and 256 (3-byte L): -ENOSPC and no WRITE,
	 * though the tag has memory past the data area (16 blocks here).
	 */
	img_start(&im, 0x01);
	while (im.s.len < 6U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	img_ndef(&im, 1U, 0U, NULL);
	im.blocks = 16U;
	img_commit(&im);
	zassert_equal(im.d - im.t, 2U);
	write_refused(255U, -ENOSPC);
	write_refused(256U, -ENOSPC);
	write_refused(1U, -ENOSPC);

	/* T on the last data byte: no L field, detection refuses the tag (t2t.h detect). */
	img_start(&im, 0x06);
	while (im.s.len < 47U) {
		t2t_tlvs_byte(&im.s, 0x00);
	}
	t2t_tlvs_byte(&im.s, 0x03);
	img_commit(&im);
	write_refused(1U, -EPROTO);
}

/* What a WRITE's answer returned with 0 becomes (t2t.h "Exchanges"). */
static const struct {
	size_t rx_len;
	uint8_t bits;
	uint8_t rx0;
	int want;
} wanswers[] = {
	{1U, 4U, 0x0AU, 0},                                 /* ACK */
	{1U, 4U, 0xFAU, 0},                                 /* ACK: only rx[0] & 0Fh is compared */
	{1U, 0U, 0x0AU, -EPROTO},                           /* one whole byte */
	{2U, 0U, 0x0AU, -EPROTO},                           /* two whole bytes */
	{2U, 4U, 0x0AU, -EPROTO},                           /* a 4-bit last byte, but rx_len 2 */
	{0U, 4U, 0x0AU, -EPROTO},                           /* rx_len 0 */
	{0U, 0U, 0x0AU, -EPROTO}, {1U, 3U, 0x0AU, -EPROTO}, /* 3 bits */
	{1U, 5U, 0x0AU, -EPROTO},                           /* 5 bits */
	{1U, 7U, 0x0AU, -EPROTO}, {1U, 4U, 0x0BU, -EPROTO}, /* 4 bits, not Ah */
	{1U, 4U, 0x00U, -EPROTO}, /* 4 bits 0h, a NACK value returned with 0 */
};

ZTEST(t2t_write, test_the_answer_to_every_write_is_checked_whole)
{
	t2t_tag_load_b1(&tag);
	pristine = tag;
	img_start(&im, 0x06);
	im.lf = 1U;
	im.has_ndef = true;
	make_msg(30U);
	oracle_write(&pristine, &im, wmsg, 30U, &xw);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, 30U));
	clean = tag;

	for (unsigned int w = 1U; w <= xw.count; w++) {
		unsigned int at = 0U;
		unsigned int seen = 0U;

		/* Exchange number of WRITE w in the clean run. */
		for (unsigned int k = 0U; k < clean.exchanges; k++) {
			if (t2t_log_is_write(&clean.log[k]) && (++seen == w)) {
				at = k + 1U;
				break;
			}
		}

		for (size_t a = 0U; a < ARRAY_SIZE(wanswers); a++) {
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = w,
						       .on = T2T_ON_WRITE,
						       .kind = T2T_FAULT_ANSWER,
						       .performed = true,
						       .rx_len = wanswers[a].rx_len,
						       .rx_last_bits = wanswers[a].bits,
						       .rx0 = wanswers[a].rx0};
			ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, wmsg, 30U);
			zassert_equal(ret, wanswers[a].want,
				      "WRITE %u, answer rx_len %zu bits %u rx0 %02x: %d", w,
				      wanswers[a].rx_len, wanswers[a].bits, wanswers[a].rx0, ret);
			if (wanswers[a].want == 0) {
				check_write_log(&tag, &xw);
			} else {
				zassert_equal(tag.exchanges, at,
					      "WRITE %u, answer %zu: %u exchanges", w, a,
					      tag.exchanges);
			}
		}
	}
}

ZTEST_SUITE(t2t_write, NULL, NULL, NULL, NULL, NULL);
