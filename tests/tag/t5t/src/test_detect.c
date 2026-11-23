/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.3, 4.4.1 to 4.4.4, 7.5.1, Tables 3 to 6, 10 to 12, Reqs 6, 8, 14, 16, 17.5, 40
 *          and its NOTEs; Digital Protocol 2.3 section 9.5.2; subsys/nfc_stack/tag/t5t.h
 */

/* nfcs_t5t_detect(): T5T section 7.5.1, Req 40. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static struct oracle o;
static struct nfcs_t5t_tag found;

/* Run detection on @ref tag (restored from pristine) and check it against the oracle. */
static int detect_checked(void)
{
	int ret;

	restore();
	oracle_detect(&tag, &o);
	memset(&found, 0xA5, sizeof(found));
	ret = nfcs_t5t_detect(t5t_tag_exchange, &tag, test_uid, &found);
	zassert_equal(ret, o.ret, "detect returned %d, expected %d", ret, o.ret);
	check_xfers(&tag);
	check_reads_exact(&tag, &o);
	zassert_equal(tag.writes, 0U, "detection sent a WRITE");
	if (o.e > 0U) {
		/* t5t.h "READs" and run context: inside the area, at most b READs. */
		check_reads_in_area(&tag, o.e, o.blen);
		zassert_true(log_reads(&tag) <= NFCS_T5T_READ_MAX_READS(blocks_b(o.e, o.blen)),
			     "%u READs", log_reads(&tag));
	}
	if (ret == 0) {
		zassert_equal(found.blen, o.blen);
		zassert_equal(found.cc.magic, o.magic);
		zassert_equal(found.cc.access, o.access);
		zassert_equal(found.cc.features, o.features);
		zassert_equal(found.cc.len, o.cc_len);
		zassert_equal(found.cc.area_size, o.area_size);
		zassert_equal(found.area_end, o.e);
		zassert_equal(found.tlv, o.t);
		zassert_equal(found.len_size, o.lf);
		zassert_equal(found.msg_len, o.n);
	}

	return ret;
}

ZTEST(t5t_detect, test_first_exchange_reads_block_0_addressed)
{
	tlvs_ndef_term(10U, 1U);
	fx_load(&fx_t64, &tlvs);

	/* T5T Req 8.1, Req 40 symbol 1; Req 17.5: 22h, the UID (check_xfers). */
	zassert_equal(detect_checked(), 0);
	zassert_equal(tag.log[0].tx_len, 11U);
	zassert_mem_equal(tag.log[0].tx, ((uint8_t[]){0x22, 0x20}), 2);
	zassert_equal(tag.log[0].tx[10], 0x00U);
	zassert_equal(found.tlv, 4U);
	zassert_equal(found.msg_len, 10U);
	zassert_equal(found.len_size, 1U);
	zassert_equal(found.area_end, 252U);
}

ZTEST(t5t_detect, test_every_call_starts_at_block_0)
{
	static struct oracle o2;

	tlvs_ndef_term(30U, 1U);
	fx_load(&fx_t64, &tlvs);

	zassert_equal(detect_checked(), 0);
	zassert_equal(found.msg_len, 30U);

	/*
	 * t5t.h: nothing is kept between calls, not even in the struct the
	 * caller passes again. The tag changes in between (another CC, MBREAD
	 * set; a TLV in front and another length); a second call with the same
	 * struct reads block 0 again and finds what the tag now holds.
	 */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_raw(&tlvs, (uint8_t[]){0xFD, 0x01, 0x77}, 3U);
	t5t_tlvs_tlv(&tlvs, 0x03U, 12U, 1U, NULL, 0U);
	t5t_tag_put(&tag, 4U, tlvs.b, tlvs.len);
	tag.mem[3] = 0x01U;
	tag.multi = true;
	t5t_tag_clear_log(&tag);
	oracle_detect(&tag, &o2);
	zassert_equal(nfcs_t5t_detect(t5t_tag_exchange, &tag, test_uid, &found), 0);
	check_xfers(&tag);
	check_reads_exact(&tag, &o2);
	zassert_equal(tag.log[0].block, 0U);
	zassert_equal(found.cc.features, 0x01U);
	zassert_equal(found.tlv, 7U);
	zassert_equal(found.msg_len, 12U);
}

ZTEST(t5t_detect, test_blen_learned_from_the_answer)
{
	static const uint8_t blens[] = {4U, 8U, 16U, 32U};

	/* T5T Req 6.1, 6.3: BLEN is the data length of the answer to READ of block 0. */
	for (size_t k = 0U; k < ARRAY_SIZE(blens); k++) {
		struct fx f = fx_t64;

		f.blen = blens[k];
		tlvs_ndef_term(20U, 1U);
		fx_load(&f, &tlvs);
		zassert_equal(detect_checked(), 0, "BLEN %u", blens[k]);
		zassert_equal(found.blen, blens[k]);
	}
}

ZTEST(t5t_detect, test_blen_not_allowed_is_eproto)
{
	static const uint8_t blens[] = {1U, 2U, 3U, 5U, 12U, 31U};

	/* T5T Req 6.2: a tag with another block length breaks T5T. */
	for (size_t k = 0U; k < ARRAY_SIZE(blens); k++) {
		struct fx f = fx_t64;

		f.blen = blens[k];
		f.blocks = 32U;
		tlvs_ndef_term(4U, 1U);
		fx_load(&f, &tlvs);
		zassert_equal(detect_checked(), -EPROTO, "BLEN %u", blens[k]);
		zassert_equal(tag.exchanges, 1U, "BLEN %u", blens[k]);
	}
}

ZTEST(t5t_detect, test_8_byte_cc_with_blen_4_reads_block_1)
{
	struct fx f = fx_t512;

	/* T5T NOTE under Req 40: the second half of the CC is in block 1. */
	tlvs_ndef_term(12U, 1U);
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(tag.log[1].code, T5T_TAG_READ_SINGLE);
	zassert_equal(tag.log[1].block, 1U);
	zassert_equal(found.cc.len, 8U);
	zassert_equal(found.tlv, 8U);

	/* With BLEN 16 the 8-byte CC and a short TLV are all in block 0: one READ. */
	f = fx_t256x8;
	f.blen = 16U;
	f.blocks = 128U;
	f.features = 0x00U;
	tlvs_ndef_term(4U, 1U);
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(tag.exchanges, 1U);
	zassert_equal(found.tlv, 8U);
	zassert_equal(found.area_end, 2048U);
}

ZTEST(t5t_detect, test_walk_starts_after_the_cc)
{
	struct fx f = fx_t512;

	/* T5T Req 40 symbol 3: byte 8 with CC byte 2 00h; byte 4 otherwise (Req 13.1). */
	tlvs_ndef_term(5U, 1U);
	fx_load(&f, &tlvs);
	/* CC bytes 4 and 5 (RFU) hold 03h 01h: a walk from byte 4 would take them for a TLV. */
	tag.mem[4] = 0x03U;
	tag.mem[5] = 0x01U;
	pristine = tag;
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.tlv, 8U);
	zassert_equal(found.msg_len, 5U);

	tlvs_ndef_term(5U, 1U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.tlv, 4U);
}

ZTEST(t5t_detect, test_rfu_tlvs_are_skipped_unread)
{
	static const uint8_t types[] = {0x00, 0x01, 0x02, 0x04, 0x80, 0xFC, 0xFF};

	/*
	 * T5T Table 10, Req 14.1: an RFU TLV has an L field (NOTE under Req 14:
	 * 00h is no NULL TLV); its value is not interpreted (it holds 03h 02h
	 * here) and the walk goes on. Req 40 symbol 3: blocks wholly inside its
	 * value are not fetched (the exact READ list of the oracle).
	 */
	for (size_t k = 0U; k < ARRAY_SIZE(types); k++) {
		uint8_t v[14];

		memset(v, 0x03U, sizeof(v));
		v[1] = 0x02U;
		t5t_tlvs_reset(&tlvs);
		t5t_tlvs_tlv(&tlvs, types[k], sizeof(v), 1U, v, sizeof(v));
		t5t_tlvs_tlv(&tlvs, 0x03U, 6U, 1U, (uint8_t[]){1, 2, 3, 4, 5, 6}, 6U);
		t5t_tlvs_byte(&tlvs, 0xFEU);
		fx_load(&fx_t64, &tlvs);
		zassert_equal(detect_checked(), 0, "type %02x", types[k]);
		zassert_equal(found.tlv, 4U + 2U + sizeof(v), "type %02x", types[k]);
		zassert_equal(found.msg_len, 6U);
	}
}

ZTEST(t5t_detect, test_proprietary_tlv_3_byte_l_skipped)
{
	/* T5T Req 14.3, Req 40 symbol 3: FDh with a 3-byte L of 64 bytes, then the NDEF TLV. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 64U, 3U, NULL, 0U);
	for (int k = 0; k < 64; k++) {
		t5t_tlvs_byte(&tlvs, 0x03U);
	}
	t5t_tlvs_tlv(&tlvs, 0x03U, 3U, 1U, (uint8_t[]){0xD0, 0x00, 0x00}, 3U);
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.tlv, 4U + 4U + 64U);
	/* Value bytes 8 to 71 (blocks 2 to 17); blocks 3 to 16 hold nothing the walk needs. */
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		zassert_false((tag.log[k].block >= 3U) && (tag.log[k].block <= 16U),
			      "block %u of the proprietary value fetched", tag.log[k].block);
	}

	/* The same with MBREAD. */
	fx_load(&fx_t64_mb, &tlvs);
	zassert_equal(detect_checked(), 0);
}

ZTEST(t5t_detect, test_3_byte_l_below_ffh_accepted)
{
	/* t5t.h: any 16-bit length below FFFFh is accepted, a value below FFh too. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 5U, 3U, (uint8_t[]){9, 9, 9, 9, 9}, 5U);
	t5t_tlvs_tlv(&tlvs, 0x03U, 7U, 3U, (uint8_t[]){1, 2, 3, 4, 5, 6, 7}, 7U);
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.tlv, 4U + 9U);
	zassert_equal(found.len_size, 3U);
	zassert_equal(found.msg_len, 7U);
}

ZTEST(t5t_detect, test_terminator_before_ndef_is_eproto)
{
	/* T5T Req 40 symbol 4, Req 16.3: bytes after the Terminator are ignored. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_byte(&tlvs, 0xFEU);
	t5t_tlvs_tlv(&tlvs, 0x03U, 3U, 1U, (uint8_t[]){0xD0, 0x00, 0x00}, 3U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);

	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 2U, 1U, (uint8_t[]){1, 2}, 2U);
	t5t_tlvs_byte(&tlvs, 0xFEU);
	t5t_tlvs_tlv(&tlvs, 0x03U, 3U, 1U, (uint8_t[]){0xD0, 0x00, 0x00}, 3U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);
}

ZTEST(t5t_detect, test_no_ndef_tlv_up_to_the_area_end)
{
	struct fx f = fx_t64;

	/* A proprietary TLV fills the area of 248 bytes exactly: i reaches E (Req 40 symbol 4). */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 244U, 1U, NULL, 0U);
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);

	/* An area of 0 bytes: nothing to walk, nothing read past the CC. */
	f.mlen = 0x00U;
	f.cc8 = true;
	tlvs_ndef_term(4U, 1U);
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);
	zassert_equal(tag.exchanges, 2U, "READs of blocks 0 and 1 only");
}

ZTEST(t5t_detect, test_broken_tlvs_are_eproto)
{
	/* T5T section 4.4.1: L FFh FFFFh is RFU. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0x03U, 0xFFFFU, 3U, NULL, 0U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 0xFFFFU, 3U, NULL, 0U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);

	/* An NDEF TLV running past E (248-byte area: 2 + 247 > 248). */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0x03U, 247U, 1U, NULL, 0U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);
	/* One that ends exactly at E is found (2 + 246 = 248). */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0x03U, 246U, 1U, NULL, 0U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.msg_len, 246U);
	/* A proprietary TLV running past E. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 300U, 3U, NULL, 0U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), -EPROTO);
}

ZTEST(t5t_detect, test_l_field_past_e_is_eproto)
{
	struct fx f = fx_t64;

	/* E = 252. */
	/* T at 251 = E - 1, its L would be at 252 = E. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 245U, 1U, NULL, 0U);
	fx_load(&f, &tlvs);
	tag.mem[251] = 0x03U;
	tag.mem[252] = 0x00U;
	pristine = tag;
	zassert_equal(detect_checked(), -EPROTO);

	/* A 3-byte L that would end at E: T at 249, FFh at 250, its length bytes at 251, 252. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 243U, 1U, NULL, 0U);
	fx_load(&f, &tlvs);
	tag.mem[249] = 0x03U;
	tag.mem[250] = 0xFFU;
	tag.mem[251] = 0x00U;
	tag.mem[252] = 0x00U;
	pristine = tag;
	zassert_equal(detect_checked(), -EPROTO);
}

ZTEST(t5t_detect, test_only_the_first_ndef_tlv_is_used)
{
	/* T5T Req 15.1; t5t.h "Scope": the walk ends at the first NDEF Message TLV. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0x03U, 5U, 1U, (uint8_t[]){1, 2, 3, 4, 5}, 5U);
	t5t_tlvs_tlv(&tlvs, 0x03U, 9U, 1U, (uint8_t[]){1, 2, 3, 4, 5, 6, 7, 8, 9}, 9U);
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.tlv, 4U);
	zassert_equal(found.msg_len, 5U);
}

ZTEST(t5t_detect, test_empty_ndef_tlv_detected)
{
	/* T5T Req 40 symbol 6: L 00h, INITIALIZED (Req 37). */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_raw(&tlvs, (uint8_t[]){0x03, 0x00, 0xFE}, 3U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.msg_len, 0U);
	zassert_equal(found.len_size, 1U);
}

ZTEST(t5t_detect, test_cc_refusals)
{
	struct fx f = fx_t64;

	tlvs_ndef_term(10U, 1U);
	/* Req 40 symbol 2: magic, major version, read access. */
	f.magic = 0x00U;
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), -ENOENT);
	f.magic = 0xE1U;
	f.access = 0x80U;
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), -ENOTSUP);
	f.access = 0x48U;
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), -ENOENT);
	/* A factory-fresh tag (no CC, the pattern): no NDEF data. */
	t5t_tag_init(&tag, 64U, 4U, test_uid);
	pristine = tag;
	zassert_equal(detect_checked(), -ENOENT);
	/* Write access is not examined by detection. */
	f.access = 0x43U;
	fx_load(&f, &tlvs);
	zassert_equal(detect_checked(), 0);
}

ZTEST(t5t_detect, test_uid_checked_before_anything_is_sent)
{
	uint8_t rev[T5T_TAG_UID_LEN];

	tlvs_ndef_term(10U, 1U);
	fx_load(&fx_t64, &tlvs);

	/* Digital 2.3 section 9.5.2: byte 8, E0h, is sent last; another byte there is -EINVAL. */
	for (int k = 0; k < 8; k++) {
		rev[k] = test_uid[7 - k];
	}
	restore();
	zassert_equal(nfcs_t5t_detect(t5t_tag_exchange, &tag, rev, &found), -EINVAL);
	zassert_equal(tag.exchanges, 0U);
	rev[0] = 0xE0U;
	rev[7] = 0xE1U;
	zassert_equal(nfcs_t5t_detect(t5t_tag_exchange, &tag, rev, &found), -EINVAL);
	zassert_equal(nfcs_t5t_detect(NULL, &tag, test_uid, &found), -EINVAL);
	zassert_equal(nfcs_t5t_detect(t5t_tag_exchange, &tag, NULL, &found), -EINVAL);
	zassert_equal(nfcs_t5t_detect(t5t_tag_exchange, &tag, test_uid, NULL), -EINVAL);
	zassert_equal(tag.exchanges, 0U);

	/* Only byte 8 is checked: any other UID ending in E0h is sent (and here not answered). */
	memcpy(rev, test_uid, sizeof(rev));
	rev[0] ^= 0xFFU;
	zassert_equal(nfcs_t5t_detect(t5t_tag_exchange, &tag, rev, &found), -ETIMEDOUT);
	zassert_equal(tag.exchanges, 1U);
	zassert_equal(tag.uid_mismatch, 1U);
	zassert_mem_equal(&tag.log[0].tx[2], rev, 8, "the UID copied unchanged");
}

ZTEST(t5t_detect, test_detection_bound_is_reached_on_a_long_walk)
{
	/*
	 * t5t.h, run context: at most NFCS_T5T_READ_MAX_READS(b) READs. A walk
	 * of 123 small TLVs puts the empty NDEF Message TLV at bytes 250 and
	 * 251, the last two before E = 252, so every one of the b = 63 blocks
	 * is read once: the bound is met exactly, 63 READs, no more and no less.
	 */
	t5t_tlvs_reset(&tlvs);
	for (int k = 0; k < 123; k++) {
		t5t_tlvs_raw(&tlvs, (uint8_t[]){0xFD, 0x00}, 2U);
	}
	t5t_tlvs_raw(&tlvs, (uint8_t[]){0x03, 0x00}, 2U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(detect_checked(), 0);
	zassert_equal(found.tlv, 250U);
	zassert_equal(found.msg_len, 0U);
	zassert_equal(blocks_b(found.area_end, found.blen), 63U);
	zassert_equal(log_reads(&tag), 63U);
	zassert_equal(log_reads(&tag), NFCS_T5T_READ_MAX_READS(63U), "the bound is not tight");
}

ZTEST_SUITE(t5t_detect, NULL, NULL, NULL, NULL, NULL);
