/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.3, 5.1, 6.4.1,
 *          6.4.2 and Appendices B.2, C.3, C.9; subsys/nfc_stack/tag/t2t.h
 */

/* nfcs_t2t_read_ndef(). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

#define CANARY 0xA5U

static struct img im;
static uint8_t buf[1100];
static struct t2t_tag detect_only;

/* The image of most read tests: an NDEF Message TLV of @p n bytes, areas inside it or not. */
static void build(uint16_t n, bool areas, uint8_t cc2)
{
	uint8_t lf = (n <= 254U) ? 1U : 3U;

	if (cc2 == 0U) {
		/* Room for the TLVs, the message and a Terminator. */
		size_t need = (areas ? 10U : 1U) + 1U + lf + n + 1U;

		/* At least 02h: with 01h READ 03h passes the last block (see test_detect.c). */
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

/* Read the message under every past-end behaviour with a buffer of @p cap bytes. */
static void read_all(size_t cap)
{
	for (size_t m = 0U; m < ARRAY_SIZE(past_modes); m++) {
		size_t len = 0x1234U;
		int ret;

		restore(past_modes[m].mode, past_modes[m].fill);
		memset(buf, CANARY, sizeof(buf));
		ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, cap, &len);
		check_xfers(&tag);
		check_read_rules(&tag, &im, false);
		check_sectors(&tag, &im, ret, false);
		zassert_equal(log_writes(&tag), 0U);

		if (cap >= im.n) {
			uint8_t need[T2T_TAG_BLOCKS_MAX / 8U] = {0};

			need_blocks(&im, 0U, img_l_end(&im) + im.n, need);
			check_tail_reads(&tag, &im, need);
			/* t2t.h read step 5: the message in order, *len = n. */
			zassert_ok(ret, "%s: n %u: %d", past_modes[m].name, im.n, ret);
			zassert_equal(len, im.n, "%s", past_modes[m].name);
			for (size_t k = 0U; k < im.n; k++) {
				zassert_equal(buf[k], msg_pattern(k), "%s: n %u, byte %zu",
					      past_modes[m].name, im.n, k);
			}
		} else {
			/* t2t.h read step 4: *len = n, -EMSGSIZE, msg not written. */
			zassert_equal(ret, -EMSGSIZE, "%s: %d", past_modes[m].name, ret);
			zassert_equal(len, im.n);
			for (size_t k = 0U; k < sizeof(buf); k++) {
				zassert_equal(buf[k], CANARY, "byte %zu written", k);
			}
		}
	}
}

ZTEST(t2t_read, test_lengths_without_areas)
{
	/* 1 and 254: 1-byte L; 255 and 256: 3-byte L (T2TOP RQ_T2T_MEM_014). */
	static const uint16_t lens[] = {1U, 2U, 12U, 254U, 255U, 256U, 700U};

	for (size_t k = 0U; k < ARRAY_SIZE(lens); k++) {
		build(lens[k], false, 0U);
		zassert_equal(im.lf, (lens[k] <= 254U) ? 1U : 3U);
		read_all(lens[k]);
	}
}

ZTEST(t2t_read, test_lengths_with_areas_inside_the_message)
{
	static const uint16_t lens[] = {1U, 60U, 254U, 255U, 256U, 700U};

	for (size_t k = 0U; k < ARRAY_SIZE(lens); k++) {
		build(lens[k], true, 0U);
		read_all(lens[k]);
	}
}

ZTEST(t2t_read, test_the_largest_message_in_the_first_sector)
{
	/*
	 * No area: D = 1008 (CC2 7Eh), t = 0, Lf = 3, so the message is data
	 * indexes 4 to 1007, ByteAddr 20 to 1023: 1004 bytes.
	 */
	img_start(&im, 0x7E);
	img_ndef(&im, 3U, 1004U, NULL);
	img_commit(&im);
	zassert_equal(img_phys(&im, 0U, 1007U), 1023U);
	read_all(1004U);

	/*
	 * With the areas at 64 (8 bytes) and 200 (2 bytes): 1008 - 10 = 998
	 * data indexes in sector 0; the TLVs take 10 + 4, so 984 bytes.
	 */
	img_start(&im, 0x7D);
	img_ctrl(&im, 0x02, 0x80, 0x08, 0x03, 64U, 8U);
	img_ctrl(&im, 0x01, 0xC8, 0x10, 0x44, 200U, 2U);
	img_ndef(&im, 3U, 984U, NULL);
	im.blocks = 256U;
	img_commit(&im);
	zassert_equal(img_phys(&im, 2U, 997U), 1023U);
	read_all(984U);
}

ZTEST(t2t_read, test_a_message_beyond_the_first_sector)
{
	size_t len = 0x1234U;

	/*
	 * One byte more than above: the last message byte at ByteAddr 1024, in
	 * sector 1. t2t.h read step 4: read in its own sector (T2TOP
	 * RQ_T2T_NDA_018), and step 5 returns to sector 0. No -ENOTSUP for it.
	 */
	img_start(&im, 0xFF);
	img_ndef(&im, 3U, 1005U, NULL);
	img_commit(&im);
	zassert_true(tag.blocks > 256U, "the model holds sector 1");
	read_all(1005U);
	zassert_equal(log_sel2s(&tag), 2U, "sector 1 and the return");
	zassert_equal(tag.sector, 0U);

	/* A buffer too small: step 3, *len = n, and no READ for the message, so no selection. */
	restore(T2T_PAST_FILL, 0x00U);
	zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, 10U, &len), -EMSGSIZE);
	zassert_equal(len, 1005U);
	zassert_equal(log_sel1s(&tag), 0U);

	/* With areas: 985 bytes reach ByteAddr 1024. */
	img_start(&im, 0x7D);
	img_ctrl(&im, 0x02, 0x80, 0x08, 0x03, 64U, 8U);
	img_ctrl(&im, 0x01, 0xC8, 0x10, 0x44, 200U, 2U);
	img_ndef(&im, 3U, 985U, NULL);
	/* B = 1025 / 4 = 256: READ 256 to 259 (t2t.h "READs"), which the memory holds. */
	im.blocks = 260U;
	img_commit(&im);
	read_all(985U);
	zassert_equal(log_sel2s(&tag), 2U);
}

ZTEST(t2t_read, test_a_buffer_one_byte_short)
{
	static const uint16_t lens[] = {1U, 254U, 255U, 256U, 700U};

	for (size_t k = 0U; k < ARRAY_SIZE(lens); k++) {
		for (int areas = 0; areas <= 1; areas++) {
			build(lens[k], areas != 0, 0U);
			if (lens[k] > 1U) {
				read_all(lens[k] - 1U);
			}

			/*
			 * t2t.h step 4: no READ for the message is sent, so the
			 * exchanges are those of detection alone.
			 */
			restore(T2T_PAST_FILL, 0x00U);
			zassert_ok(
				nfcs_t2t_detect(t2t_tag_exchange, &tag, &(struct nfcs_t2t_tag){0}));
			detect_only = tag;

			if (lens[k] > 1U) {
				size_t len = 0U;

				restore(T2T_PAST_FILL, 0x00U);
				zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf,
								 lens[k] - 1U, &len),
					      -EMSGSIZE);
				zassert_equal(tag.exchanges, detect_only.exchanges,
					      "n %u: %u exchanges, detection alone %u", lens[k],
					      tag.exchanges, detect_only.exchanges);
				zassert_mem_equal(tag.log, detect_only.log,
						  tag.exchanges * sizeof(tag.log[0]));
				/* And none starts past the block of the last L byte. */
				for (unsigned int e = 0U; e < tag.exchanges; e++) {
					zassert_true(t2t_log_bno(&tag.log[e]) <=
							     img_phys(&im, 2U, img_l_end(&im)) / 4U,
						     "READ of block %u", t2t_log_bno(&tag.log[e]));
				}
			}
		}
	}
}

ZTEST(t2t_read, test_an_empty_tlv_has_no_message)
{
	size_t len = 0x1234U;

	/* T2TOP RQ_T2T_NDA_015 and Appendix C.2.2; t2t.h read step 2: -ENOENT. */
	t2t_tag_load_b1(&tag);
	zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len), -ENOENT);
	zassert_equal(len, 0x1234U);
	check_xfers(&tag);

	t2t_tag_load_b2(&tag, NULL);
	zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len), -ENOENT);
	zassert_equal(len, 0x1234U);
}

ZTEST(t2t_read, test_appendix_c9_dynamic_read)
{
	static const uint8_t empty_msg[3] = {0xD0, 0x00, 0x00};
	size_t len = 0U;

	/* Figure 6 with an NDEF Message TLV of 3 bytes D0h 00h 00h (Appendix C.9, Appendix A). */
	t2t_tag_load_b2(&tag, NULL);
	/* Block 6 byte 2 is T (ByteAddr 26), byte 3 is L; V in block 7. */
	tag.mem[27] = 0x03;
	memcpy(&tag.mem[28], empty_msg, 3);
	tag.mem[31] = 0xFE;

	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, 3U, &len));
	zassert_equal(len, 3U);
	zassert_mem_equal(buf, empty_msg, 3);
	check_xfers(&tag);
}

ZTEST(t2t_read, test_detection_codes_come_through_and_len_is_kept)
{
	static const struct {
		uint8_t cc[4];
		int want;
	} cases[] = {
		{{0xE2, 0x10, 0x06, 0x00}, -ENOENT},
		{{0xE1, 0x20, 0x06, 0x00}, -ENOTSUP},
		{{0xE1, 0x10, 0x06, 0x80}, -ENOENT},
	};

	build(10U, false, 0U);
	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		size_t len = 0x1234U;

		restore(T2T_PAST_FILL, 0x00U);
		memcpy(&tag.mem[12], cases[k].cc, 4);
		zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len),
			      cases[k].want);
		zassert_equal(len, 0x1234U, "t2t.h: *len written on 0 and -EMSGSIZE only");
		zassert_equal(tag.exchanges, 1U);
	}

	/* A structure error: Terminator first. */
	img_start(&im, 0x06);
	t2t_tlvs_raw(&im.s, (uint8_t[]){0xFE, 0x03, 0x01, 0x00}, 4U);
	img_commit(&im);
	{
		size_t len = 0x1234U;

		restore(T2T_PAST_FILL, 0x00U);
		zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len),
			      -EPROTO);
		zassert_equal(len, 0x1234U);
	}
}

ZTEST(t2t_read, test_an_error_at_every_read)
{
	static const struct {
		enum t2t_fault_kind kind;
		int ret;
		int want;
	} faults[] = {
		/* t2t.h "Errors of the exchange". */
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
	unsigned int reads;
	size_t len;

	unsigned int detect_reads;

	build(300U, true, 0U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &(struct nfcs_t2t_tag){0}));
	detect_reads = tag.reads;
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
	reads = tag.reads;
	zassert_true(reads > detect_reads);

	for (unsigned int at = 1U; at <= reads; at++) {
		for (size_t f = 0U; f < ARRAY_SIZE(faults); f++) {
			int ret;

			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = at,
						       .on = T2T_ON_READ,
						       .kind = faults[f].kind,
						       .ret = faults[f].ret};
			len = 0x1234U;
			memset(buf, CANARY, sizeof(buf));
			ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len);
			/*
			 * t2t.h step 5 copies only once the length is known and
			 * fits: a failed detection READ leaves msg as it was; a
			 * failed message READ writes nothing beyond the message.
			 */
			for (size_t k = (at <= detect_reads) ? 0U : im.n; k < sizeof(buf); k++) {
				zassert_equal(buf[k], CANARY, "READ %u, fault %zu: byte %zu", at, f,
					      k);
			}
			zassert_equal(ret, faults[f].want, "READ %u of %u, fault %zu: %d", at,
				      reads, f, ret);
			zassert_equal(len, 0x1234U, "READ %u, fault %zu: *len written", at, f);
			zassert_equal(tag.exchanges, at, "READ %u, fault %zu: %u exchanges", at, f,
				      tag.exchanges);
		}
	}
}

ZTEST(t2t_read, test_the_answer_to_every_read_is_checked_whole)
{
	/* t2t.h "Exchanges": a READ answer is accepted with rx_len 16, rx_last_bits 0 only. */
	static const struct {
		size_t rx_len;
		uint8_t bits;
	} bad[] = {{15U, 0U}, {17U, 0U}, {16U, 1U}, {16U, 4U}, {16U, 7U}, {0U, 0U}, {1U, 4U}};
	unsigned int reads;
	size_t len;

	build(100U, true, 0U);
	restore(T2T_PAST_FILL, 0x00U);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
	reads = tag.reads;

	for (unsigned int at = 1U; at <= reads; at++) {
		for (size_t f = 0U; f < ARRAY_SIZE(bad); f++) {
			restore(T2T_PAST_FILL, 0x00U);
			tag.fault = (struct t2t_fault){.at = at,
						       .on = T2T_ON_READ,
						       .kind = T2T_FAULT_ANSWER,
						       .rx_len = bad[f].rx_len,
						       .rx_last_bits = bad[f].bits,
						       .rx0 = 0x03U};
			zassert_equal(
				nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len),
				-EPROTO, "READ %u, rx_len %zu bits %u", at, bad[f].rx_len,
				bad[f].bits);
			zassert_equal(tag.exchanges, at);
		}
	}
}

ZTEST(t2t_read, test_the_last_blocks_come_from_a_read_of_b_minus_3)
{
	/*
	 * t2t.h "READs": a needed block within 3 blocks of B comes from a READ
	 * of block B - 3 (checked by read_all()). Messages that fill the data
	 * area to its end, for D = 16 to 160 and T at data index 0 to 3, put
	 * the last needed block at every distance from the blocks read before.
	 */
	for (uint8_t cc2 = 2U; cc2 <= 20U; cc2++) {
		for (size_t pad = 0U; pad < 4U; pad++) {
			uint16_t n = (uint16_t)(cc2 * 8U - pad - 2U);

			if (n > 254U) {
				continue;
			}
			img_start(&im, cc2);
			while (im.s.len < pad) {
				t2t_tlvs_byte(&im.s, 0x00);
			}
			img_ndef(&im, 1U, n, NULL);
			img_commit(&im);
			read_all(n);
		}
	}
}

ZTEST(t2t_read, test_the_bound_macros_state_the_header_worst_case)
{
	/* t2t.h "Run context": at most 69 READs for a read, 84 for a write's READs. */
	zassert_equal(NFCS_T2T_READ_MAX_READS(255U, 4U), 69U);
	zassert_equal(NFCS_T2T_WRITE_MAX_READS(255U, 4U), 84U);
}

ZTEST_SUITE(t2t_read, NULL, NULL, NULL, NULL, NULL);
