/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.2, 2.3, 6.1,
 *          6.4.1 and Appendices B and C.2, C.7, C.8; subsys/nfc_stack/tag/t2t.h
 */

/* nfcs_t2t_detect(): the CC checks and the TLV walk. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static struct img im;
static struct nfcs_t2t_tag info;

static void expect_info(const struct img *e)
{
	size_t areas = MIN(e->areas.count, TEST_AREAS_MAX);

	zassert_mem_equal(info.cc, &pristine.mem[12], 4, "cc as read");
	zassert_equal(info.data_size, e->d, "D %u", info.data_size);
	zassert_equal(info.area_count, areas, "%u areas", info.area_count);
	for (size_t k = 0U; k < areas; k++) {
		zassert_equal(info.area[k].start, e->areas.area[k].start, "area %zu start %u", k,
			      info.area[k].start);
		zassert_equal(info.area[k].len, e->areas.area[k].len, "area %zu len %u", k,
			      info.area[k].len);
	}
	zassert_equal(info.tlv, e->t, "t %u", info.tlv);
	zassert_equal(info.len_size, e->lf, "Lf %u", info.len_size);
	zassert_equal(info.msg_len, e->n, "length %u", info.msg_len);
}

/* Run detection under every past-end behaviour; each must return @p want. */
static void detect_all(const struct img *e, int want)
{
	for (size_t m = 0U; m < ARRAY_SIZE(past_modes); m++) {
		int ret;

		restore(past_modes[m].mode, past_modes[m].fill);
		ret = nfcs_t2t_detect(t2t_tag_exchange, &tag, &info);
		zassert_equal(ret, want, "%s: %d, expected %d", past_modes[m].name, ret, want);
		check_xfers(&tag);
		check_read_rules(&tag, e, false);
		check_sectors(&tag, e, ret, false);
		zassert_equal(log_writes(&tag), 0U, "detection writes nothing");
		if (want == 0) {
			uint8_t need[T2T_TAG_BLOCKS_MAX / 8U] = {0};

			expect_info(e);
			need_blocks(e, 0U, img_l_end(e), need);
			check_tail_reads(&tag, e, need);
		}
	}
}

/* Pad the TLV sequence with NULL TLVs up to data index @p index. */
static void pad_to(struct img *e, size_t index)
{
	while (e->s.len < index) {
		t2t_tlvs_byte(&e->s, 0x00U);
	}
}

ZTEST(t2t_detect, test_appendix_b1_static_initialized)
{
	/* T2TOP Appendix B.1, Figure 5, as the model loads it. */
	t2t_tag_load_b1(&tag);
	pristine = tag;
	img_start(&im, 0x06);
	im.t = 0U;
	im.lf = 1U;
	im.n = 0U;

	/* Appendix C.2.2: NDEF Message TLV found, L = 00h; t2t.h: length 0 returns 0. */
	detect_all(&im, 0);
	zassert_mem_equal(info.cc, ((uint8_t[]){0xE1, 0x10, 0x06, 0x00}), 4);
	zassert_equal(info.data_size, 48U, "CC2 06h = 48 bytes (s6.1)");
}

ZTEST(t2t_detect, test_appendix_b2_dynamic_initialized)
{
	struct t2t_layout l;

	/* T2TOP Appendix B.2, Figure 6. */
	t2t_tag_load_b2(&tag, &l);
	pristine = tag;
	img_start(&im, 0x0C);
	im.areas = l;
	im.ctl_index[0] = 0U;
	im.ctl_index[1] = 5U;
	/* NDEF Message TLV at block 6 byte 2: data index 10 (Appendix C.10). */
	im.t = 10U;
	im.lf = 1U;
	im.n = 0U;

	detect_all(&im, 0);
	zassert_equal(info.data_size, 96U, "CC2 0Ch = 96 bytes (Appendix B.2)");
	zassert_equal(info.area[0].start, 112U);
	zassert_equal(info.area[0].len, 1U);
	zassert_equal(info.area[1].start, 113U);
	zassert_equal(info.area[1].len, 15U);
}

ZTEST(t2t_detect, test_positive_detection_static_and_dynamic)
{
	static const uint8_t empty_msg[3] = {0xD0, 0x00, 0x00};

	/* Appendix C.2.1: 03 03 D0 00 00 FE after the CC. */
	img_start(&im, 0x06);
	img_ndef(&im, 1U, 3U, empty_msg);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	detect_all(&im, 0);

	/* Figure 6 control TLVs (the C.7 text prints other bytes), then 03 03. */
	img_start(&im, 0x0C);
	img_ctrl(&im, 0x01, 0xE0, 0x06, 0x33, 112U, 1U);
	img_ctrl(&im, 0x02, 0xE1, 0x0F, 0x03, 113U, 15U);
	img_ndef(&im, 1U, 3U, empty_msg);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_cc_rejections)
{
	static const struct {
		uint8_t cc[4];
		int want;
		const char *why;
	} cases[] = {
		/* t2t.h detect step 2; T2TOP RQ_T2T_NDA_011 step 2, s6.1, Table 7. */
		{{0xE2, 0x10, 0x06, 0x00}, -ENOENT, "CC0 not E1h"},
		{{0x00, 0x10, 0x06, 0x00}, -ENOENT, "CC0 00h"},
		{{0xE1, 0x00, 0x06, 0x00}, -ENOTSUP, "major 0 (Table 7 case 4)"},
		{{0xE1, 0x0F, 0x06, 0x00}, -ENOTSUP, "major 0, minor F"},
		{{0xE1, 0x20, 0x06, 0x00}, -ENOTSUP, "major 2 (Table 7 case 3)"},
		{{0xE1, 0xF0, 0x06, 0x00}, -ENOTSUP, "major F"},
		{{0xE1, 0x10, 0x06, 0x10}, -ENOENT, "read access 1h, RFU"},
		{{0xE1, 0x10, 0x06, 0x70}, -ENOENT, "read access 7h, RFU"},
		{{0xE1, 0x10, 0x06, 0x80}, -ENOENT, "read access 8h, proprietary"},
		{{0xE1, 0x10, 0x06, 0xE0}, -ENOENT, "read access Eh, proprietary"},
		{{0xE1, 0x10, 0x06, 0xF0}, -ENOENT, "read access Fh, RFU"},
		/* Order when several apply: magic, then major, then read access. */
		{{0xE2, 0x20, 0x06, 0x00}, -ENOENT, "magic before major"},
		{{0xE2, 0x10, 0x06, 0xF0}, -ENOENT, "magic before read access"},
		{{0xE1, 0x20, 0x06, 0xF0}, -ENOTSUP, "major before read access"},
		{{0x00, 0x00, 0x00, 0xFF}, -ENOENT, "all wrong"},
	};

	img_start(&im, 0x06);
	img_ndef(&im, 1U, 0U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		restore(T2T_PAST_FILL, 0x00U);
		memcpy(&tag.mem[12], cases[k].cc, 4);
		zassert_equal(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info), cases[k].want, "%s",
			      cases[k].why);
		/* The CC is judged on the answer of the first READ, before the walk. */
		zassert_equal(tag.exchanges, 1U, "%s: %u exchanges", cases[k].why, tag.exchanges);
		check_xfers(&tag);
	}
}

ZTEST(t2t_detect, test_every_value_of_the_cc_bytes)
{
	/*
	 * t2t.h detect step 2, over all 256 values of one byte, the other CC
	 * bytes valid (E1h 10h 06h 00h): CC0 other than E1h is -ENOENT; CC1
	 * with bits 7..4 other than 1h is -ENOTSUP, for majors 8h to Fh too
	 * (a mask that drops bit 7 would turn 9xh into 1xh), any minor passes;
	 * CC3 with bits 7..4 other than 0h is -ENOENT, any write nibble passes.
	 */
	img_start(&im, 0x06);
	img_ndef(&im, 1U, 2U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);

	for (unsigned int v = 0U; v <= 0xFFU; v++) {
		int want;

		restore(T2T_PAST_FILL, 0x00U);
		tag.mem[12] = (uint8_t)v;
		want = (v == 0xE1U) ? 0 : -ENOENT;
		zassert_equal(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info), want, "CC0 %02x", v);

		restore(T2T_PAST_FILL, 0x00U);
		tag.mem[13] = (uint8_t)v;
		want = ((v >> 4) == 0x1U) ? 0 : -ENOTSUP;
		zassert_equal(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info), want, "CC1 %02x", v);
		if (want != 0) {
			zassert_equal(tag.exchanges, 1U, "CC1 %02x", v);
		}

		restore(T2T_PAST_FILL, 0x00U);
		tag.mem[15] = (uint8_t)v;
		want = ((v >> 4) == 0x0U) ? 0 : -ENOENT;
		zassert_equal(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info), want, "CC3 %02x", v);
		if (want != 0) {
			zassert_equal(tag.exchanges, 1U, "CC3 %02x", v);
		}
	}
}

ZTEST(t2t_detect, test_control_tlv_fields_of_8_and_above)
{
	/*
	 * Page address, byte offset and page exponent of 8 and above, recorded
	 * as start = p x 2^e + o (T2TOP RQ_T2T_MEM_023, RQ_T2T_MEM_028):
	 * 8 x 8 + 9 = 73; 9 x 16 + 15 = 159; 15 x 8 + 8 = 128; 1 x 2^8 + 8 = 264;
	 * 8 x 2^9 + 12 = 4108 (beyond sector 0, recorded all the same).
	 */
	img_start(&im, 0x30);
	img_ctrl(&im, 0x02, 0x89, 0x02, 0x03, 73U, 2U);
	img_ctrl(&im, 0x01, 0x9F, 0x09, 0x34, 159U, 2U);
	img_ctrl(&im, 0x02, 0xF8, 0x04, 0x83, 128U, 4U);
	img_ctrl(&im, 0x02, 0x18, 0x01, 0xF8, 264U, 1U);
	img_ndef(&im, 1U, 30U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	img_start(&im, 0x30);
	img_ctrl(&im, 0x02, 0x8C, 0x10, 0x09, 4108U, 16U);
	img_ndef(&im, 1U, 30U, NULL);
	img_commit(&im);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_cc_values_that_pass)
{
	static const uint8_t cc1[] = {0x10, 0x11, 0x1F};
	static const uint8_t cc3[] = {0x00, 0x0F, 0x01, 0x08, 0x0E};

	img_start(&im, 0x06);
	img_ndef(&im, 1U, 2U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);

	/* Minor version not examined (Table 7 cases 1 and 2); CC3 bits 3..0 not here. */
	for (size_t a = 0U; a < ARRAY_SIZE(cc1); a++) {
		for (size_t b = 0U; b < ARRAY_SIZE(cc3); b++) {
			restore(T2T_PAST_FILL, 0x00U);
			tag.mem[13] = cc1[a];
			tag.mem[15] = cc3[b];
			zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info),
				   "CC1 %02x CC3 %02x", cc1[a], cc3[b]);
			zassert_equal(info.cc[1], cc1[a]);
			zassert_equal(info.cc[3], cc3[b]);
			zassert_equal(info.msg_len, 2U);
		}
	}
}

ZTEST(t2t_detect, test_null_tlvs_are_skipped)
{
	/* T2TOP RQ_T2T_MEM_032: NULL TLV is one byte, skipped. */
	img_start(&im, 0x06);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x00, 0x00, 0x00}, 3U);
	img_ndef(&im, 1U, 4U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	detect_all(&im, 0);

	/* NULLs between and after control TLVs. */
	img_start(&im, 0x10);
	t2t_tlvs_byte(&im.s, 0x00);
	img_ctrl(&im, 0x02, 0x80, 0x08, 0x03, 64U, 8U);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x00, 0x00}, 2U);
	img_ctrl(&im, 0x01, 0xC8, 0x10, 0x44, 200U, 2U);
	t2t_tlvs_byte(&im.s, 0x00);
	img_ndef(&im, 1U, 1U, NULL);
	img_commit(&im);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_unknown_and_proprietary_tlvs_are_skipped_by_their_length)
{
	static const uint8_t types[] = {0x04, 0x7F, 0xFC, 0xFD, 0xFF};

	/* T2TOP RQ_T2T_MEM_020: read L, jump over V. 1-byte L. */
	for (size_t k = 0U; k < ARRAY_SIZE(types); k++) {
		img_start(&im, 0x06);
		t2t_tlvs_tlv(&im.s, types[k], 0U, 1U, NULL, 0U);
		t2t_tlvs_tlv(&im.s, types[k], 5U, 1U, (uint8_t[]){0x03, 0x03, 0xFE, 0x01, 0x02},
			     5U);
		img_ndef(&im, 1U, 2U, NULL);
		t2t_tlvs_byte(&im.s, 0xFE);
		img_commit(&im);
		detect_all(&im, 0);
		zassert_equal(info.tlv, 9U, "T %02x", types[k]);
	}

	/* 3-byte L of 256 (FFh 01h 00h), V holds bytes that look like TLVs. D = 640. */
	img_start(&im, 0x50);
	t2t_tlvs_tlv(&im.s, 0xFD, 256U, 3U, NULL, 0U);
	for (size_t k = 0U; k < 256U; k++) {
		t2t_tlvs_byte(&im.s, (k % 2U) ? 0xFE : 0x03);
	}
	img_ndef(&im, 3U, 300U, NULL);
	img_commit(&im);
	detect_all(&im, 0);
	zassert_equal(info.tlv, 260U);

	/* A 3-byte L whose word is below 00FFh: t2t.h, any value is the length. */
	img_start(&im, 0x06);
	t2t_tlvs_tlv(&im.s, 0x04, 5U, 3U, (uint8_t[]){0xFE, 0xFE, 0xFE, 0xFE, 0xFE}, 5U);
	img_ndef(&im, 3U, 2U, NULL);
	img_commit(&im);
	detect_all(&im, 0);
	zassert_equal(info.tlv, 9U);
	zassert_equal(info.len_size, 3U);
	zassert_equal(info.msg_len, 2U);
}

ZTEST(t2t_detect, test_control_tlvs_before_the_ndef_tlv)
{
	/*
	 * Memory Control V = 80h 08h 03h: 8 x 2^3 = 64, 8 bytes. Lock Control
	 * V = C8h 10h 44h: 12 x 2^4 + 8 = 200, 16 bits = 2 bytes.
	 * RQ_T2T_MEM_022, 023, 027, 028.
	 */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x80, 0x08, 0x03, 64U, 8U);
	img_ctrl(&im, 0x01, 0xC8, 0x10, 0x44, 200U, 2U);
	img_ndef(&im, 1U, 60U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	detect_all(&im, 0);

	/* An area inside the data area makes B grow: 16 + 127 + 32 = 175, B = 43. */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x40, 0x20, 0x04, 64U, 32U);
	pad_to(&im, 100U);
	img_ndef(&im, 1U, 20U, NULL);
	img_commit(&im);
	zassert_equal(img_b(&im, 0U), 35U);
	zassert_equal(img_b(&im, 1U), 43U);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_tlvs_straddling_a_read_window)
{
	/* READ 03h returns data indexes 0 to 11 (T2TOP s5.1); index 12 needs another READ. */
	img_start(&im, 0x10);
	pad_to(&im, 11U);
	img_ndef(&im, 1U, 5U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	/* A 3-byte L field over indexes 11 to 13. */
	img_start(&im, 0x40);
	pad_to(&im, 10U);
	img_ndef(&im, 3U, 0x0123U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	/* A control TLV over indexes 9 to 13. */
	img_start(&im, 0x10);
	pad_to(&im, 9U);
	img_ctrl(&im, 0x02, 0x80, 0x08, 0x03, 64U, 8U);
	img_ndef(&im, 1U, 3U, NULL);
	img_commit(&im);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_tlvs_straddling_an_area)
{
	/* Area 64..67 (Memory Control 80h 04h 03h). Index 47 is ByteAddr 63, index 48 is 68. */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	pad_to(&im, 47U);
	img_ndef(&im, 1U, 6U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 1U, 47U), 63U);
	zassert_equal(img_phys(&im, 1U, 48U), 68U);
	detect_all(&im, 0);

	/* A 3-byte L field split by the area: FFh at 63, the word at 68 and 69. */
	img_start(&im, 0x40);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	pad_to(&im, 46U);
	img_ndef(&im, 3U, 0x0105U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	/* A Proprietary TLV whose V spans the area: the skip counts data bytes. */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	pad_to(&im, 40U);
	t2t_tlvs_tlv(&im.s, 0xFD, 10U, 1U, (uint8_t[]){3, 3, 3, 3, 3, 3, 3, 3, 3, 3}, 10U);
	img_ndef(&im, 1U, 2U, NULL);
	img_commit(&im);
	zassert_equal(im.t, 52U);
	detect_all(&im, 0);

	/* A control TLV split by an area named by an earlier one. */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	pad_to(&im, 45U);
	/* Indexes 45 to 49 are ByteAddr 61 to 63, 68, 69. 98h 08h 03h: 9 x 8 + 8 = 80, 1 byte. */
	img_ctrl(&im, 0x01, 0x98, 0x08, 0x03, 80U, 1U);
	img_ndef(&im, 1U, 2U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 1U, 49U), 69U);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_no_ndef_tlv_before_the_terminator_or_the_end)
{
	/* RQ_T2T_NDA_011 step 3; t2t.h: Terminator first is -EPROTO. */
	img_start(&im, 0x06);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x00, 0xFE, 0x03, 0x00}, 4U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* Only NULL TLVs up to D: i reaches D. */
	img_start(&im, 0x06);
	pad_to(&im, 48U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* An NDEF Message TLV right after D is not in the data area. */
	img_start(&im, 0x02);
	pad_to(&im, 16U);
	img_ndef(&im, 1U, 0U, NULL);
	im.has_ndef = false;
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* CC2 = 00h: D = 0, the walk ends at once, no READ past the CC. */
	img_start(&im, 0x00);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info), -EPROTO);
	zassert_equal(tag.exchanges, 1U);
	check_read_rules(&tag, &im, false);
}

ZTEST(t2t_detect, test_lengths_against_the_end_of_the_data_area)
{
	/* D = 48. NDEF at 0 with 46 bytes ends exactly at index 47: accepted. */
	img_start(&im, 0x06);
	img_ndef(&im, 1U, 46U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	/* 47 bytes: i + 1 + Lf + length = 49 > D. t2t.h: -EPROTO. */
	img_start(&im, 0x06);
	img_ndef(&im, 1U, 47U, NULL);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* T at D - 1: the L field is at D. */
	img_start(&im, 0x06);
	pad_to(&im, 47U);
	t2t_tlvs_byte(&im.s, 0x03);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* 3-byte L ending at D - 1 with length 0: accepted. */
	img_start(&im, 0x06);
	pad_to(&im, 44U);
	img_ndef(&im, 3U, 0U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	/* 3-byte L whose last byte would be at D. */
	img_start(&im, 0x06);
	pad_to(&im, 45U);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x03, 0xFF, 0x00}, 3U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* An unknown TLV whose V runs past D. */
	img_start(&im, 0x06);
	t2t_tlvs_tlv(&im.s, 0xFD, 47U, 1U, NULL, 0U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* An unknown TLV whose L field runs past D (T at D - 2, FFh at D - 1). */
	img_start(&im, 0x06);
	pad_to(&im, 46U);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0xFD, 0xFF}, 2U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* An unknown TLV ending at D - 1: then i = D, no NDEF Message TLV. */
	img_start(&im, 0x06);
	t2t_tlvs_tlv(&im.s, 0xFD, 46U, 1U, NULL, 0U);
	img_commit(&im);
	detect_all(&im, -EPROTO);
}

ZTEST(t2t_detect, test_length_ffffh_is_rfu)
{
	/* T2TOP RQ_T2T_MEM_014: FFFFh is RFU. t2t.h: -EPROTO. */
	img_start(&im, 0x40);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x03, 0xFF, 0xFF, 0xFF}, 4U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	img_start(&im, 0x40);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0xFD, 0xFF, 0xFF, 0xFF}, 4U);
	img_ndef(&im, 1U, 0U, NULL);
	im.has_ndef = false;
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* FFFEh is a length; on a 512-byte area it runs past D. */
	img_start(&im, 0x40);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x03, 0xFF, 0xFF, 0xFE}, 4U);
	img_commit(&im);
	detect_all(&im, -EPROTO);
}

ZTEST(t2t_detect, test_malformed_control_tlvs)
{
	/* L other than 03h. RQ_T2T_MEM_022, MEM_027; t2t.h: -EPROTO. */
	static const uint8_t bad_l[][6] = {
		{0x01, 0x02, 0xE0, 0x06, 0x33, 0x03},
		{0x02, 0x04, 0xE1, 0x0F, 0x03, 0x00},
		{0x01, 0x00, 0x03, 0x00, 0xFE, 0x00},
		{0x02, 0xFF, 0x00, 0x03, 0xE1, 0x0F},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(bad_l); k++) {
		img_start(&im, 0x10);
		t2t_tlvs_raw(&im.s, bad_l[k], 6U);
		t2t_tlvs_raw(&im.s, (uint8_t[]){0x03, 0x00, 0xFE}, 3U);
		img_commit(&im);
		detect_all(&im, -EPROTO);
	}

	/* i + 5 > D: the value field runs past D = 16. */
	img_start(&im, 0x02);
	pad_to(&im, 12U);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x02, 0x03, 0x80, 0x08}, 4U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* Page exponent 0h: RFU (RQ_T2T_MEM_024, MEM_029). */
	img_start(&im, 0x10);
	t2t_tlvs_ctrl(&im.s, 0x02, 0x80, 0x08, 0x30);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x03, 0x00, 0xFE}, 3U);
	img_commit(&im);
	detect_all(&im, -EPROTO);
}

/*
 * A Memory Control TLV at data index 0, ByteAddr 16 to 20, naming a 4-byte
 * area at @p v0 (page 8 bytes, RQ_T2T_MEM_027, MEM_028). ByteAddr 21 to 40
 * hold 03h 00h 03h 00h ..., so the walk finds an empty NDEF Message TLV
 * whether or not the area is recorded: only a rule on where the area starts
 * can refuse it.
 */
static void build_at_start(uint8_t v0)
{
	img_start(&im, 0x10);
	t2t_tlvs_ctrl(&im.s, 0x02, v0, 0x04, 0x03);
	img_commit(&im);
	for (uint32_t a = 21U; a <= 40U; a++) {
		tag.mem[a] = ((a - 21U) % 2U == 0U) ? 0x03U : 0x00U;
	}
	pristine = tag;
}

ZTEST(t2t_detect, test_where_an_area_may_start)
{
	/*
	 * RQ_T2T_MEM_004, MEM_028, NDA_012: the areas the TLVs name are jumped
	 * over, wherever they lie; "from block 16" is only in the NOTE under
	 * T2TOP s2.2 and in s2.2.3. t2t.h step 3 keeps two CHOSEN rules: at or
	 * above ByteAddr 16, and past the area's own TLV. With the TLV at
	 * ByteAddr 16 to 20: 0 (block 0), 12 (the CC), 15 (the byte before the
	 * data area), 16 (the TLV's first byte) and 20 (its last) are refused.
	 */
	static const uint8_t refused[] = {0x00, 0x14, 0x17, 0x20, 0x24};

	for (size_t k = 0U; k < ARRAY_SIZE(refused); k++) {
		build_at_start(refused[k]);
		detect_all(&im, -EPROTO);
	}

	/*
	 * Accepted below block 16: 21 (2 x 8 + 5, the first byte after the
	 * TLV), 40 (5 x 8), 56 (7 x 8) and 63 (7 x 8 + 7, the last byte of block
	 * 15, the area running into block 16). Each is jumped over: the NDEF
	 * Message TLV at data index 5 and its 30 bytes are found around it.
	 */
	static const struct {
		uint8_t v0;
		uint32_t start;
	} accepted[] = {{0x25, 21U}, {0x50, 40U}, {0x70, 56U}, {0x77, 63U}};

	for (size_t k = 0U; k < ARRAY_SIZE(accepted); k++) {
		img_start(&im, 0x10);
		img_ctrl(&im, 0x02, accepted[k].v0, 0x04, 0x03, accepted[k].start, 4U);
		img_ndef(&im, 1U, 30U, NULL);
		img_commit(&im);
		detect_all(&im, 0);
		zassert_equal(info.area[0].start, accepted[k].start);
	}

	/* The two of Appendix B.2's kind together below block 16: lock at 44, reserved 48..50. */
	img_start(&im, 0x06);
	img_ctrl(&im, 0x01, 0x54, 0x08, 0x33, 44U, 1U);
	img_ctrl(&im, 0x02, 0x60, 0x03, 0x03, 48U, 3U);
	img_ndef(&im, 1U, 25U, NULL);
	img_commit(&im);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_appendix_c7_bytes)
{
	/*
	 * The 16 bytes T2TOP Appendix C.7 prints for READ 03h. Its Lock Control
	 * TLV 01h 03h C0h 01h 31h names 12 x 2^1 + 0 = 24, one bit, so one byte
	 * (RQ_T2T_MEM_022, MEM_023), past its TLV (16 to 20): recorded and
	 * jumped over (t2t.h detect step 3, nfcs_t2t_write_ndef()). It lies on
	 * the bytes the appendix means as the Memory Control TLV, which the walk
	 * therefore reads at 21, 22, 23, 25, 26 as 02h 03h C1h 30h 03h: 12 x 2^3 +
	 * 1 = 97, 48 bytes, inside the data area. The walk goes on at 27 (03h,
	 * the NDEF Message TLV) and takes the L field at 28, which the appendix
	 * does not print; here 03h and three bytes.
	 */
	static const uint8_t c7[16] = {0xE1, 0x10, 0x0C, 0x00, 0x01, 0x03, 0xC0, 0x01,
				       0x31, 0x02, 0x03, 0xC1, 0x0F, 0x30, 0x03, 0x03};
	static uint8_t buf[16];
	size_t len = 0U;

	img_start(&im, 0x0C);
	img_ctrl(&im, 0x01, 0xC0, 0x01, 0x31, 24U, 1U);
	img_ctrl(&im, 0x02, 0xC1, 0x30, 0x03, 97U, 48U);
	img_ndef(&im, 1U, 3U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	tag.mem[24] = 0x0FU;
	pristine = tag;
	zassert_mem_equal(&pristine.mem[12], c7, sizeof(c7), "not the bytes of Appendix C.7");
	zassert_equal(img_phys(&im, 2U, 10U), 27U);

	detect_all(&im, 0);
	zassert_equal(info.area[0].start, 24U);
	zassert_equal(info.area[1].start, 97U);
	zassert_equal(info.area[1].len, 48U);
	zassert_equal(info.tlv, 10U);

	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
	zassert_equal(len, 3U);
	for (size_t k = 0U; k < 3U; k++) {
		zassert_equal(buf[k], msg_pattern(k));
	}
}

/*
 * A Memory Control TLV at data indexes 50 to 54, ByteAddr 66 to 70, naming a
 * 4-byte area at @p v0 (page 8 bytes). After it, ByteAddr 71 to 90 hold
 * 03h 00h 03h 00h ..., so the walk finds an empty NDEF Message TLV whether
 * or not the area is recorded: only the rule itself can refuse the area.
 */
static void build_self_covering(uint8_t v0)
{
	img_start(&im, 0x10);
	pad_to(&im, 50U);
	t2t_tlvs_ctrl(&im.s, 0x02, v0, 0x04, 0x03);
	img_commit(&im);
	for (uint32_t a = 71U; a <= 90U; a++) {
		tag.mem[a] = ((a - 71U) % 2U == 0U) ? 0x03U : 0x00U;
	}
	pristine = tag;
}

ZTEST(t2t_detect, test_an_area_may_not_cover_bytes_already_walked)
{
	/*
	 * t2t.h detect step 3, CHOSEN rule: an area starts at or above
	 * phys(i + 4) + 1 = 71, else -EPROTO. 64 (8 x 8) and 66 (8 x 8 + 2, the
	 * TLV's first byte) lie before; 70 (8 x 8 + 6) is the TLV's own last
	 * byte. Each is at or above NFCS_T2T_DATA_START, so only this rule refuses it.
	 */
	static const uint8_t refused[] = {0x80, 0x82, 0x86};

	for (size_t k = 0U; k < ARRAY_SIZE(refused); k++) {
		build_self_covering(refused[k]);
		detect_all(&im, -EPROTO);
	}

	/* 71 = 8 x 8 + 7, the first byte after the TLV: accepted; the walk goes on at 75. */
	build_self_covering(0x87);
	img_start(&im, 0x10);
	t2t_layout_add(&im.areas, 71U, 4U);
	im.ctl_index[0] = 50U;
	im.t = 55U;
	im.lf = 1U;
	im.n = 0U;
	zassert_equal(img_phys(&im, 1U, 55U), 75U);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_a_control_tlv_may_end_on_the_last_data_byte)
{
	/*
	 * t2t.h detect step 3: a control TLV needs i + 5 <= D; a fifth area is
	 * -ENOTSUP, checked after that. D = 32: four Memory Control TLVs at 0
	 * to 19, NULLs, a fifth at 27 to 31, ending on data index D - 1.
	 * Accepted for its length, it is refused as the fifth area.
	 */
	img_start(&im, 0x04);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_ctrl(&im, 0x02, 0x90, 0x04, 0x03, 72U, 4U);
	img_ctrl(&im, 0x02, 0xA0, 0x04, 0x03, 80U, 4U);
	img_ctrl(&im, 0x02, 0xB0, 0x04, 0x03, 88U, 4U);
	pad_to(&im, 27U);
	img_ctrl(&im, 0x02, 0xC0, 0x04, 0x03, 96U, 4U);
	img_commit(&im);
	zassert_equal(im.s.len, 32U);
	detect_all(&im, -ENOTSUP);

	/* One byte later it runs past D: -EPROTO, before the area count is looked at. */
	img_start(&im, 0x04);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_ctrl(&im, 0x02, 0x90, 0x04, 0x03, 72U, 4U);
	img_ctrl(&im, 0x02, 0xA0, 0x04, 0x03, 80U, 4U);
	img_ctrl(&im, 0x02, 0xB0, 0x04, 0x03, 88U, 4U);
	pad_to(&im, 28U);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0x02, 0x03, 0xC0, 0x04}, 4U);
	img_commit(&im);
	detect_all(&im, -EPROTO);

	/* As the only area: accepted, then i = D, no NDEF Message TLV: -EPROTO. */
	img_start(&im, 0x01);
	pad_to(&im, 3U);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_commit(&im);
	detect_all(&im, -EPROTO);
}

ZTEST(t2t_detect, test_four_areas_and_a_fifth)
{
	/* Four areas, each named by a Memory Control TLV (t2t.h: at most 4). */
	img_start(&im, 0x20);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_ctrl(&im, 0x02, 0x90, 0x04, 0x03, 72U, 4U);
	img_ctrl(&im, 0x02, 0xA0, 0x04, 0x03, 80U, 4U);
	img_ctrl(&im, 0x01, 0xB0, 0x08, 0x33, 88U, 1U);
	img_ndef(&im, 1U, 30U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	/* A fifth: -ENOTSUP, whatever it names (t2t.h detect step 3, NFCS_T2T_AREAS_MAX). */
	img_start(&im, 0x20);
	img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
	img_ctrl(&im, 0x02, 0x90, 0x04, 0x03, 72U, 4U);
	img_ctrl(&im, 0x02, 0xA0, 0x04, 0x03, 80U, 4U);
	img_ctrl(&im, 0x01, 0xB0, 0x08, 0x33, 88U, 1U);
	img_ctrl(&im, 0x02, 0xC0, 0x04, 0x03, 96U, 4U);
	img_ndef(&im, 1U, 30U, NULL);
	img_commit(&im);
	detect_all(&im, -ENOTSUP);
}

ZTEST(t2t_detect, test_beyond_the_first_sector)
{
	/*
	 * D = 2040 (CC2 FFh, s6.1). A Proprietary TLV of 1008 bytes: the next T
	 * is at 1028, in sector 1. t2t.h detect step 3: read in its own sector
	 * (T2TOP RQ_T2T_NDA_013), so found, and step 4 returns to sector 0.
	 */
	img_start(&im, 0xFF);
	t2t_tlvs_tlv(&im.s, 0xFD, 1008U, 3U, NULL, 0U);
	for (size_t k = 0U; k < 1008U; k++) {
		t2t_tlvs_byte(&im.s, 0x03);
	}
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 0U, 1012U), 1028U);
	detect_all(&im, 0);
	zassert_equal(info.tlv, 1012U);
	zassert_equal(tag.sector, 0U);

	/* 1000 bytes: the NDEF Message TLV at index 1004, its L at ByteAddr 1021. */
	img_start(&im, 0xFF);
	t2t_tlvs_tlv(&im.s, 0xFD, 1000U, 3U, NULL, 0U);
	for (size_t k = 0U; k < 1000U; k++) {
		t2t_tlvs_byte(&im.s, 0xFE);
	}
	img_ndef(&im, 1U, 2U, NULL);
	im.blocks = 256U;
	img_commit(&im);
	detect_all(&im, 0);

	/* The L field's word at 1024 and 1025: needed by the walk, read in sector 1. */
	img_start(&im, 0xFF);
	t2t_tlvs_tlv(&im.s, 0xFD, 1000U, 3U, NULL, 0U);
	for (size_t k = 0U; k < 1000U; k++) {
		t2t_tlvs_byte(&im.s, 0xFE);
	}
	pad_to(&im, 1006U);
	img_ndef(&im, 3U, 5U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 0U, 1008U), 1024U);
	detect_all(&im, 0);
	zassert_equal(info.msg_len, 5U);

	/* An area beyond sector 0 is recorded: 1 x 2^11 = 2048. */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x10, 0x10, 0x0B, 2048U, 16U);
	img_ndef(&im, 1U, 5U, NULL);
	img_commit(&im);
	detect_all(&im, 0);

	/* Areas beyond sector 0 count toward the four (t2t.h, NFCS_T2T_AREAS_MAX). */
	img_start(&im, 0x10);
	img_ctrl(&im, 0x02, 0x10, 0x10, 0x0B, 2048U, 16U);
	img_ctrl(&im, 0x02, 0x20, 0x10, 0x0B, 4096U, 16U);
	img_ctrl(&im, 0x02, 0x30, 0x10, 0x0B, 6144U, 16U);
	img_ctrl(&im, 0x02, 0x40, 0x10, 0x0B, 8192U, 16U);
	img_ctrl(&im, 0x02, 0x50, 0x10, 0x0B, 10240U, 16U);
	img_ndef(&im, 1U, 5U, NULL);
	img_commit(&im);
	detect_all(&im, -ENOTSUP);
}

ZTEST(t2t_detect, test_an_answer_is_used_only_up_to_b)
{
	/*
	 * t2t.h "READs": of an answer only the blocks at or below B as known
	 * when it arrived are used. D = 8: B = 5 when READ 03h (blocks 3 to 6)
	 * arrives. Its Memory Control TLV (16 to 20) names 21 to 24, so data
	 * indexes 5 to 7 lie at 25 to 27 in block 6 and B becomes 6. The first
	 * answer's block 6 is replaced by FEh bytes (a Terminator where the
	 * NDEF Message TLV is): the layer must fetch block 6 anew.
	 */
	img_start(&im, 0x01);
	img_ctrl(&im, 0x02, 0x25, 0x04, 0x03, 21U, 4U);
	img_ndef(&im, 1U, 1U, NULL);
	img_commit(&im);
	zassert_equal(img_b(&im, 0U), 5U);
	zassert_equal(img_b(&im, 1U), 6U);
	detect_all(&im, 0);

	restore(T2T_PAST_FILL, 0x00U);
	tag.fault = (struct t2t_fault){
		.at = 1U, .on = T2T_ON_READ, .kind = T2T_FAULT_TAIL, .rx_len = 12U, .rx0 = 0xFEU};
	zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info), "block 6 of READ 03h used");
	check_read_rules(&tag, &im, false);
	expect_info(&im);
}

/* READs of a clean detection of the image, under the default past-end mode. */
static unsigned int reads_of_detection(void)
{
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info));

	return log_reads(&tag);
}

ZTEST(t2t_detect, test_a_window_is_kept_while_b_holds_it)
{
	/*
	 * t2t.h "READs": of an answer the blocks at or below B as known when it
	 * arrived are used, and only those blocks past it are to be fetched
	 * again. D = 8, B = 5. The Memory Control TLV (16 to 20) names 100 to
	 * 103, past the data area, so B stays 5; the NDEF Message TLV at 21 to
	 * 23 lies in block 5 of READ 03h (T2TOP s5.1: blocks 3 to 6). One READ.
	 * Catches a window dropped although B did not grow.
	 */
	img_start(&im, 0x01);
	img_ctrl(&im, 0x02, 0xC4, 0x04, 0x03, 100U, 4U);
	img_ndef(&im, 1U, 1U, NULL);
	img_commit(&im);
	zassert_equal(img_b(&im, 1U), 5U);
	detect_all(&im, 0);
	zassert_equal(reads_of_detection(), 1U, "a READ after READ 03h");

	/*
	 * D = 48, B = 15. NULLs to data index 39, a Memory Control TLV at 40 to
	 * 44 (ByteAddr 56 to 60) naming 63, one byte: B grows to 16. Then the
	 * NDEF Message TLV, 03h 00h, at 61 and 62. Byte 60 comes in the READ
	 * of block 12 (B - 3), which ends on block 15, the old B: all its
	 * blocks were data when it arrived, so 61 and 62 are taken from it.
	 * Blocks 3 to 15 are 13 blocks, so 4 READs at the least, and 4 in all.
	 * Catches a window dropped when it ends exactly on the old B.
	 */
	img_start(&im, 0x06);
	pad_to(&im, 40U);
	img_ctrl(&im, 0x02, 0x77, 0x01, 0x03, 63U, 1U);
	img_ndef(&im, 1U, 0U, NULL);
	img_commit(&im);
	zassert_equal(img_b(&im, 0U), 15U);
	zassert_equal(img_b(&im, 1U), 16U);
	zassert_equal(img_phys(&im, 1U, 46U), 62U);
	detect_all(&im, 0);
	zassert_equal(reads_of_detection(), 4U, "%u READs", log_reads(&tag));
}

ZTEST(t2t_detect, test_only_the_first_ndef_tlv_counts)
{
	/* RQ_T2T_MEM_030: the first NDEF Message TLV; the walk ends there. */
	img_start(&im, 0x10);
	img_ndef(&im, 1U, 2U, NULL);
	img_ndef(&im, 1U, 9U, NULL);
	/* A control TLV after the NDEF TLV is not walked, so not recorded. */
	t2t_tlvs_ctrl(&im.s, 0x02, 0x80, 0x08, 0x03);
	img_commit(&im);
	detect_all(&im, 0);
	zassert_equal(info.area_count, 0U);
	zassert_equal(info.msg_len, 2U);
}

ZTEST(t2t_detect, test_small_tags_and_the_first_read)
{
	/* CC2 = 01h, D = 8: data in blocks 4 and 5, B = 5; READ 03h passes block 5. */
	img_start(&im, 0x01);
	img_ndef(&im, 1U, 3U, NULL);
	t2t_tlvs_byte(&im.s, 0xFE);
	img_commit(&im);
	zassert_equal(tag.blocks, 6U);

	for (size_t m = 0U; m < ARRAY_SIZE(past_modes); m++) {
		int ret;

		restore(past_modes[m].mode, past_modes[m].fill);
		ret = nfcs_t2t_detect(t2t_tag_exchange, &tag, &info);
		/* A tag that NACKs READ 03h is lost; any other past-the-end behaviour finds it. */
		zassert_equal(ret, (past_modes[m].mode == T2T_PAST_NACK) ? -EPROTO : 0, "%s: %d",
			      past_modes[m].name, ret);
		check_xfers(&tag);
		check_read_rules(&tag, &im, false);
		if (ret == 0) {
			expect_info(&im);
		}
	}

	/* CC2 = 02h, D = 16, B = 7: the walk reaches block 7 with READ 04h at most. */
	img_start(&im, 0x02);
	pad_to(&im, 13U);
	img_ndef(&im, 1U, 1U, NULL);
	img_commit(&im);
	detect_all(&im, 0);
}

ZTEST(t2t_detect, test_exchange_errors_are_mapped)
{
	static const struct {
		enum t2t_fault_kind kind;
		int ret;
		int want;
	} faults[] = {
		/* t2t.h "Errors of the exchange": unchanged, except the two READ cases. */
		{T2T_FAULT_ERRNO, -ETIMEDOUT, -ETIMEDOUT},
		{T2T_FAULT_ERRNO, -EBADMSG, -EBADMSG},
		{T2T_FAULT_ERRNO, -EIO, -EIO},
		{T2T_FAULT_ERRNO, -ECANCELED, -ECANCELED},
		{T2T_FAULT_ERRNO, -ENOTCONN, -ENOTCONN},
		{T2T_FAULT_ERRNO, -EMSGSIZE, -EPROTO},
		{T2T_FAULT_ERRNO, -EPROTO, -EPROTO},
		{T2T_FAULT_SHORT, 0, -EPROTO},
		{T2T_FAULT_FULL_BYTE, 0, -EPROTO},
		{T2T_FAULT_PARTIAL, 0, -EPROTO},
		{T2T_FAULT_FOUR_BITS, 0, -EPROTO},
	};
	unsigned int reads;

	/* A walk that needs three READs: the NDEF L field at data index 40. */
	img_start(&im, 0x10);
	pad_to(&im, 40U);
	img_ndef(&im, 1U, 4U, NULL);
	img_commit(&im);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info));
	reads = tag.reads;
	zassert_true(reads >= 2U);

	for (unsigned int at = 1U; at <= reads; at++) {
		for (size_t f = 0U; f < ARRAY_SIZE(faults); f++) {
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = at,
						       .on = T2T_ON_READ,
						       .kind = faults[f].kind,
						       .ret = faults[f].ret};
			ret = nfcs_t2t_detect(t2t_tag_exchange, &tag, &info);
			zassert_equal(ret, faults[f].want, "READ %u, fault %zu: %d", at, f, ret);
			/* The call ends at the failed exchange. */
			zassert_equal(tag.exchanges, at, "READ %u, fault %zu: %u exchanges", at, f,
				      tag.exchanges);
		}
	}
}

/*
 * Fail the READ that first brings the block of data index @p index, a block
 * no earlier READ covered, with every exchange error, in detection, read and
 * write; the call must return the mapped code (t2t.h "Errors of the
 * exchange") and send nothing after that READ.
 */
static void fail_the_read_of(uint32_t index, const char *what)
{
	static const struct {
		enum t2t_fault_kind kind;
		int ret;
		int want;
	} faults[] = {
		{T2T_FAULT_ERRNO, -ETIMEDOUT, -ETIMEDOUT},
		{T2T_FAULT_ERRNO, -EBADMSG, -EBADMSG},
		{T2T_FAULT_ERRNO, -EIO, -EIO},
		{T2T_FAULT_ERRNO, -ECANCELED, -ECANCELED},
		{T2T_FAULT_ERRNO, -ENOTCONN, -ENOTCONN},
		{T2T_FAULT_ERRNO, -EMSGSIZE, -EPROTO},
		{T2T_FAULT_ERRNO, -EPROTO, -EPROTO},
		{T2T_FAULT_SHORT, 0, -EPROTO},
		{T2T_FAULT_PARTIAL, 0, -EPROTO},
	};
	static uint8_t rbuf[64];
	uint32_t blk = img_phys(&im, im.areas.count, index) / 4U;
	unsigned int nread = 0U;
	unsigned int pos = 0U;
	size_t len;

	/* The clean run: which READ brings the block. */
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info), "%s", what);
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		uint32_t bno = t2t_log_bno(&tag.log[k]);

		nread++;
		if ((bno <= blk) && (blk <= bno + 3U)) {
			pos = k + 1U;
			break;
		}
	}
	zassert_true(pos >= 2U, "%s: block %u is not fetched by a later READ", what, blk);
	/* The byte is the first byte of its block, and that block is new. */
	zassert_equal(img_phys(&im, im.areas.count, index) % 4U, 0U, "%s", what);

	for (size_t f = 0U; f < ARRAY_SIZE(faults); f++) {
		for (int call = 0; call < 3; call++) {
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = nread,
						       .on = T2T_ON_READ,
						       .kind = faults[f].kind,
						       .ret = faults[f].ret};
			if (call == 0) {
				ret = nfcs_t2t_detect(t2t_tag_exchange, &tag, &info);
			} else if (call == 1) {
				ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, rbuf, sizeof(rbuf),
							 &len);
			} else {
				ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag,
							  (uint8_t[]){1, 2, 3}, 3U);
			}
			zassert_equal(ret, faults[f].want, "%s, call %d, fault %zu: %d", what, call,
				      f, ret);
			zassert_equal(tag.exchanges, pos, "%s, call %d, fault %zu: %u exchanges",
				      what, call, f, tag.exchanges);
			zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
		}
	}
}

ZTEST(t2t_detect, test_an_error_while_fetching_a_length_or_value_byte)
{
	/* READ 03h brings data indexes 0 to 11 (T2TOP s5.1); index 12 starts block 7. */
	static const uint32_t starts[] = {12U, 28U, 44U};

	for (size_t k = 0U; k < ARRAY_SIZE(starts); k++) {
		uint32_t x = starts[k];

		/* (a) The 1-byte L field of the NDEF Message TLV. */
		img_start(&im, 0x10);
		pad_to(&im, x - 1U);
		img_ndef(&im, 1U, 3U, NULL);
		img_commit(&im);
		fail_the_read_of(x, "NDEF L");

		/* (b) The L byte of a Memory Control TLV. */
		img_start(&im, 0x10);
		pad_to(&im, x - 1U);
		img_ctrl(&im, 0x02, 0x80, 0x04, 0x03, 64U, 4U);
		img_ndef(&im, 1U, 3U, NULL);
		img_commit(&im);
		fail_the_read_of(x, "control L");

		/* (c) Each value byte of a Lock Control TLV: V0, V1, V2. */
		for (uint32_t v = 0U; v < 3U; v++) {
			img_start(&im, 0x10);
			pad_to(&im, x - 2U - v);
			img_ctrl(&im, 0x01, 0x80, 0x08, 0x03, 64U, 1U);
			img_ndef(&im, 1U, 3U, NULL);
			img_commit(&im);
			fail_the_read_of(x, "control V");
		}
	}
}

ZTEST_SUITE(t2t_detect, NULL, NULL, NULL, NULL, NULL);
