/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.2,
 *          4.4, 5.3, 5.7, 7.4, 7.5.3, 7.6.3, Tables 5, 6, 11, 18, 21, 29, 45 to 53, Reqs 4,
 *          12.24, 14.4, 16, 20.5, 37 to 39, 42, 44 and Appendix C.3; ISO/IEC 15693-3:2019
 *          clause 9.6; subsys/nfc_stack/tag/t5t.h
 */

/* nfcs_t5t_write_ndef(): T5T section 7.5.3, Req 42. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "common.h"

#define MSG_MAX 2100U

static struct exp_wr x;
static uint8_t msg[MSG_MAX];
static uint8_t back[MSG_MAX];
static uint8_t big[0x10000];

/*
 * Write @p len bytes of @p m to @ref tag (restored from pristine) and check
 * the result against the oracle: the WRITEs, the image, the bounds and the
 * prefixes on success; on an error before any WRITE, no WRITE and an
 * unchanged image.
 */
static int write_checked(const uint8_t *m, size_t len)
{
	int ret;

	restore();
	oracle_write(&pristine, m, len, &x);
	ret = nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, m, len);
	zassert_equal(ret, x.ret, "write returned %d, expected %d", ret, x.ret);
	if (ret == 0) {
		check_exp_wr(&tag, &pristine, &x);
	} else {
		check_xfers(&tag);
		zassert_equal(tag.writes, 0U, "%u WRITEs before %d", tag.writes, ret);
		zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "image changed");
	}

	return ret;
}

/* Read the tag back with the layer; it must hold @p len bytes of @p m. */
static void expect_tag_holds(const uint8_t *m, size_t len)
{
	size_t got = 0U;

	t5t_tag_clear_log(&tag);
	zassert_equal(
		nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, back, sizeof(back), &got), 0);
	zassert_equal(got, len);
	zassert_mem_equal(back, m, len);
}

/* An image with an optional proprietary TLV of @p pad bytes in front of the NDEF TLV. */
static void load_old(const struct fx *f, uint32_t pad, uint16_t n_old, uint8_t lf_old)
{
	t5t_tlvs_reset(&tlvs);
	if (pad >= 2U) {
		t5t_tlvs_tlv(&tlvs, 0xFDU, (uint16_t)(pad - 2U), 1U, NULL, 0U);
		while (tlvs.len < pad) {
			t5t_tlvs_byte(&tlvs, t5t_pattern((uint32_t)tlvs.len));
		}
	}
	t5t_tlvs_tlv(&tlvs, 0x03U, n_old, lf_old, NULL, 0U);
	for (size_t k = 0U; k < n_old; k++) {
		t5t_tlvs_byte(&tlvs, (uint8_t)(0x11U + k));
	}
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(f, &tlvs);
}

ZTEST(t5t_write, test_appendix_c3_byte_for_byte)
{
	/* T5T Table 45: the NDEF message with the NFC Forum URL, 28h bytes. */
	static const uint8_t url[40] = {0xD1, 0x02, 0x23, 0x53, 0x70, 0x91, 0x01, 0x0F, 0x55, 0x03,
					0x6E, 0x66, 0x63, 0x2D, 0x66, 0x6F, 0x72, 0x75, 0x6D, 0x2E,
					0x6F, 0x72, 0x67, 0x2F, 0x51, 0x01, 0x0C, 0x54, 0x02, 0x65,
					0x6E, 0x4E, 0x46, 0x43, 0x20, 0x46, 0x6F, 0x72, 0x75, 0x6D};
	/* Tables 46, 49 and 51: BNo and DATA of every WRITE_SINGLE_BLOCK_REQ, in order. */
	static const uint8_t writes[12][5] = {
		{0x01, 0x03, 0x00, 0xD1, 0x02}, {0x02, 0x23, 0x53, 0x70, 0x91},
		{0x03, 0x01, 0x0F, 0x55, 0x03}, {0x04, 0x6E, 0x66, 0x63, 0x2D},
		{0x05, 0x66, 0x6F, 0x72, 0x75}, {0x06, 0x6D, 0x2E, 0x6F, 0x72},
		{0x07, 0x67, 0x2F, 0x51, 0x01}, {0x08, 0x0C, 0x54, 0x02, 0x65},
		{0x09, 0x6E, 0x4E, 0x46, 0x43}, {0x0A, 0x20, 0x46, 0x6F, 0x72},
		{0x0B, 0x75, 0x6D, 0xFE, 0x00}, {0x01, 0x03, 0x28, 0xD1, 0x02},
	};
	size_t j = 0U;

	/* Appendix C.1: CC E1h 40h 06h 00h, block 1 03h 03h D0h 00h, then 00h and FEh. */
	t5t_tag_init(&tag, 16U, 4U, test_uid);
	t5t_tag_cc4(&tag, 0xE1U, 0x40U, 0x06U, 0x00U);
	t5t_tag_put(&tag, 4U, (uint8_t[]){0x03, 0x03, 0xD0, 0x00, 0x00, 0xFE}, 6U);
	/* The example's block 0Bh ends with 00h, the byte the write leaves as it was. */
	tag.mem[47] = 0x00U;
	tag.multi = false;
	tag.ext = false;
	pristine = tag;

	zassert_equal(write_checked(url, sizeof(url)), 0);
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		const struct t5t_log_entry *e = &tag.log[k];

		if (!t5t_log_is_write(e)) {
			continue;
		}
		zassert_true(j < ARRAY_SIZE(writes));
		/* The addressed form of the example: 22h 21h UID BNo DATA. */
		zassert_equal(e->tx_len, 15U);
		zassert_equal(e->tx[0], 0x22U);
		zassert_equal(e->tx[1], 0x21U);
		zassert_mem_equal(&e->tx[2], test_uid, 8);
		zassert_mem_equal(&e->tx[10], writes[j], 5, "WRITE %zu of Tables 46, 49, 51", j);
		j++;
	}
	zassert_equal(j, ARRAY_SIZE(writes));
	expect_tag_holds(url, sizeof(url));
}

ZTEST(t5t_write, test_terminator_rules)
{
	/* e + 1 < R: Terminator at e + 1 (T5T Req 42 symbol 7, Req 16.2). */
	load_old(&fx_t64, 0U, 10U, 1U);
	msg_fill(msg, 100U, 0U);
	zassert_equal(write_checked(msg, 100U), 0);
	zassert_true(x.term);
	zassert_equal(tag.mem[4U + 2U + 100U], 0xFEU);

	/* The TLV ends at the area end (e = E - 1 = 251): no Terminator, nothing past E. */
	zassert_equal(write_checked(msg, 246U), 0);
	zassert_false(x.term);
	zassert_equal(x.e, 251U);
	zassert_equal(tag.mem[252], pristine.mem[252]);
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		zassert_true(tag.log[k].block <= 62U, "block %u written or read past E",
			     tag.log[k].block);
	}
	/* e = E - 2: the Terminator takes the last byte. */
	zassert_equal(write_checked(msg, 245U), 0);
	zassert_true(x.term);
	zassert_equal(tag.mem[251], 0xFEU);
	/* One byte too many. */
	zassert_equal(write_checked(msg, 247U), -ENOSPC);
}

ZTEST(t5t_write, test_offsets_lengths_and_block_sizes)
{
	static const uint8_t blens[] = {4U, 8U, 16U, 32U};
	static const uint16_t lens[] = {1U, 2U, 3U, 5U, 13U, 30U, 61U};
	static const uint32_t pads[] = {0U, 2U, 3U, 5U, 9U, 14U};

	/*
	 * Every t position within a block and every message end: whole-block
	 * WRITEs with the untouched bytes resent as read (T5T Req 20.5), passes
	 * a and b, the bounds (check_exp_wr).
	 */
	for (size_t bi = 0U; bi < ARRAY_SIZE(blens); bi++) {
		struct fx f = fx_t64;

		f.blen = blens[bi];
		f.blocks = 2048U / blens[bi];
		f.mlen = 0x14U;
		for (size_t pi = 0U; pi < ARRAY_SIZE(pads); pi++) {
			for (size_t li = 0U; li < ARRAY_SIZE(lens); li++) {
				load_old(&f, pads[pi], 4U, 1U);
				msg_fill(msg, lens[li], li);
				zassert_equal(write_checked(msg, lens[li]), 0,
					      "BLEN %u pad %u len %u", blens[bi], pads[pi],
					      lens[li]);
			}
		}
		/* The same with MBREAD. */
		f.features = 0x01U;
		load_old(&f, 5U, 7U, 1U);
		msg_fill(msg, 50U, 3U);
		zassert_equal(write_checked(msg, 50U), 0, "BLEN %u MBREAD", blens[bi]);
		expect_tag_holds(msg, 50U);
	}
}

ZTEST(t5t_write, test_no_read_for_blocks_set_in_full)
{
	struct fx f = fx_t64;

	/* BLEN 16, a 150-byte message: blocks 1 to 8 are set in full, never fetched. */
	f.blen = 16U;
	f.blocks = 64U;
	f.mlen = 0x40U;
	load_old(&f, 0U, 2U, 1U);
	msg_fill(msg, 150U, 0U);
	zassert_equal(write_checked(msg, 150U), 0);
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		const struct t5t_log_entry *e = &tag.log[k];

		if (t5t_log_is_read(e)) {
			zassert_false((e->block >= 1U) && (e->block <= 8U),
				      "READ of block %u, which the write sets in full", e->block);
		}
	}
}

ZTEST(t5t_write, test_3_byte_l_across_a_block_boundary)
{
	/* T512: CC 8 bytes; FDh 00h at 8 and 9, t = 10: L at 11 (block 2), 12, 13 (block 3). */
	load_old(&fx_t512, 2U, 0U, 1U);
	msg_fill(msg, 300U, 0U);
	zassert_equal(write_checked(msg, 300U), 0);
	zassert_equal(x.o.t, 10U);
	/* t5t.h: t + 2, t + 3 in pass a, so the final pass is the one WRITE of block 2. */
	zassert_equal(x.w[0].block, 2U);
	zassert_equal(x.w[1].block, 3U);
	zassert_mem_equal(x.w[1].data, ((uint8_t[]){0x01, 0x2C}), 2);
	zassert_equal(x.w[x.count - 1U].block, 2U);
	zassert_equal(x.w[x.count - 1U].data[3], 0xFFU);
	expect_tag_holds(msg, 300U);

	/* From a 3-byte L to a 1-byte L, and back. */
	load_old(&fx_t512, 2U, 400U, 3U);
	msg_fill(msg, 20U, 9U);
	zassert_equal(write_checked(msg, 20U), 0);
	expect_tag_holds(msg, 20U);
	load_old(&fx_t512, 0U, 20U, 1U);
	msg_fill(msg, 255U, 1U);
	zassert_equal(write_checked(msg, 255U), 0);
	zassert_equal(tag.mem[9], 0xFFU);
	zassert_mem_equal(&tag.mem[10], ((uint8_t[]){0x00, 0xFF}), 2);
	expect_tag_holds(msg, 255U);
	/* 254 bytes still take a 1-byte L (T5T Req 42 symbol 5). */
	msg_fill(msg, 254U, 1U);
	zassert_equal(write_checked(msg, 254U), 0);
	zassert_equal(tag.mem[9], 0xFEU);
}

ZTEST(t5t_write, test_extended_writes_above_block_255)
{
	/* T5T Table 29: EXTENDED_WRITE_SINGLE_BLOCK at and above 256, 21h below (check_xfers). */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0xFDU, 980U, 3U, NULL, 0U);
	while (tlvs.len < 984U) {
		t5t_tlvs_byte(&tlvs, t5t_pattern((uint32_t)tlvs.len));
	}
	t5t_tlvs_raw(&tlvs, (uint8_t[]){0x03, 0x00, 0xFE}, 3U);
	fx_load(&fx_t512, &tlvs);
	msg_fill(msg, 200U, 4U);
	zassert_equal(write_checked(msg, 200U), 0);
	zassert_equal(x.o.t, 992U);
	zassert_equal(x.w[0].block, 248U);
	{
		bool low = false;
		bool high = false;

		for (unsigned int k = 0U; k < tag.exchanges; k++) {
			const struct t5t_log_entry *e = &tag.log[k];

			if (t5t_log_is_write(e)) {
				low |= (e->code == T5T_TAG_WRITE_SINGLE);
				high |= (e->code == T5T_TAG_EXT_WRITE);
				if (e->code == T5T_TAG_EXT_WRITE) {
					zassert_equal(e->tx_len, 16U);
					zassert_equal(sys_get_le16(&e->tx[10]), e->block);
				}
			}
		}
		zassert_true(low && high);
	}
	expect_tag_holds(msg, 200U);

	/* With MBREAD. */
	pristine.mem[3] = 0x01U;
	pristine.multi = true;
	zassert_equal(write_checked(msg, 200U), 0);
}

ZTEST(t5t_write, test_e1h_area_capped_at_block_255)
{
	/*
	 * fx_over: E1h, area 2040 bytes, E capped at 1024 (t5t.h "Terms";
	 * T5T Req 9.8). A message to byte 1023 fits with no Terminator and no
	 * 2-byte command (check_xfers); one byte more does not fit.
	 */
	load_old(&fx_over, 0U, 10U, 1U);
	msg_fill(msg, 1023U - 4U - 3U, 6U);
	zassert_equal(write_checked(msg, 1023U - 4U - 3U), 0);
	zassert_equal(x.o.e, 1024U);
	zassert_false(x.term);
	zassert_equal(x.w[x.count - 2U].block, 255U);
	zassert_equal(tag.mem[1024], pristine.mem[1024], "byte past E changed");
	zassert_equal(write_checked(msg, 1023U - 4U - 3U + 1U), -ENOSPC);
}

ZTEST(t5t_write, test_blen_32_rewrites_the_cc_block_unchanged)
{
	/* fx_t32: the 4-byte CC and t = 4 share block 0; every CC byte is resent as read. */
	load_old(&fx_t32, 0U, 3U, 1U);
	msg_fill(msg, 100U, 2U);
	zassert_equal(write_checked(msg, 100U), 0);
	zassert_equal(x.w[0].block, 0U);
	zassert_equal(x.w[x.count - 1U].block, 0U);
	zassert_mem_equal(tag.mem, ((uint8_t[]){0xE1, 0x40, 0xFF, 0x01}), 4);
	expect_tag_holds(msg, 100U);

	/* A message to the last byte of the area, E - 1 = 2043, in block 63. */
	msg_fill(msg, 2043U - 4U - 3U, 5U);
	zassert_equal(write_checked(msg, 2043U - 4U - 3U), 0);
	zassert_false(x.term);
	zassert_equal(x.w[x.count - 2U].block, 63U);
}

ZTEST(t5t_write, test_write_access_refused)
{
	static const uint8_t access[] = {0x41, 0x42, 0x43};
	struct fx f = fx_t64;

	/* T5T Req 42 symbol 3 (Reqs 37 to 39): write access 01b, 10b, 11b: -EACCES. */
	msg_fill(msg, 10U, 0U);
	for (size_t k = 0U; k < ARRAY_SIZE(access); k++) {
		f.access = access[k];
		load_old(&f, 0U, 10U, 1U);
		zassert_equal(write_checked(msg, 10U), -EACCES, "access %02x", access[k]);
	}
	/* The order of the steps: write access before the Special Frame and the room. */
	f.features = 0x10U;
	load_old(&f, 0U, 10U, 1U);
	zassert_equal(write_checked(msg, 10U), -EACCES);
	zassert_equal(write_checked(big, 0xFFFFU), -EACCES);
}

ZTEST(t5t_write, test_locked_tag_refuses_the_first_write)
{
	/* Write access 00b but every area block locked: 01h 12h (T5T Table 18), -EACCES. */
	load_old(&fx_t64, 0U, 10U, 1U);
	for (uint32_t b = 0U; b < 64U; b++) {
		t5t_tag_lock(&tag, b);
	}
	pristine = tag;
	restore();
	msg_fill(msg, 30U, 0U);
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, msg, 30U), -EACCES);
	check_xfers(&tag);
	zassert_equal(log_writes(&tag), 1U, "the first refused WRITE ends the call");
	zassert_equal(tag.writes_done, 0U);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	/* The old message is still there. */
	t5t_tag_clear_log(&tag);
	{
		size_t got;

		zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, back,
						 sizeof(back), &got),
			      0);
		zassert_equal(got, 10U);
	}
}

ZTEST(t5t_write, test_refusal_of_a_later_write_leaves_an_empty_tlv)
{
	size_t got;

	/* Block 5 locked: pass a stops there with 01h 12h; byte t + 1 is already 00h. */
	load_old(&fx_t64, 0U, 10U, 1U);
	t5t_tag_lock(&tag, 5U);
	pristine = tag;
	restore();
	msg_fill(msg, 60U, 0U);
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, msg, 60U), -EACCES);
	check_xfers(&tag);
	zassert_equal(tag.log[tag.exchanges - 1U].block, 5U, "nothing sent after the refusal");
	zassert_equal(tag.mem[5], 0x00U);
	t5t_tag_clear_log(&tag);
	zassert_equal(
		nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, back, sizeof(back), &got),
		-ENOENT, "the tag reads as holding no message");
}

ZTEST(t5t_write, test_special_frame_tag_not_written)
{
	struct fx f = fx_t64;

	/* T5T Req 12.24, t5t.h "Scope": -ENOTSUP, nothing written. */
	f.features = 0x10U;
	load_old(&f, 0U, 10U, 1U);
	msg_fill(msg, 10U, 0U);
	zassert_equal(write_checked(msg, 10U), -ENOTSUP);
	/* Before the length checks. */
	zassert_equal(write_checked(big, 0xFFFFU), -ENOTSUP);
	f.features = 0x11U;
	load_old(&f, 0U, 10U, 1U);
	zassert_equal(write_checked(msg, 10U), -ENOTSUP);
}

ZTEST(t5t_write, test_tag_needing_the_option_flag_refuses)
{
	/*
	 * ISO/IEC 15693-3 clause 9.6: a tag that does not support the Option
	 * flag clear on writes, without the Special Frame bit in its CC,
	 * answers the first WRITE with an error: -EACCES, nothing written.
	 */
	load_old(&fx_t64, 0U, 10U, 1U);
	tag.write_needs_option = true;
	pristine = tag;
	restore();
	msg_fill(msg, 20U, 0U);
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, msg, 20U), -EACCES);
	check_xfers(&tag);
	zassert_equal(log_writes(&tag), 1U);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	/* Every WRITE the layer sent had the Option flag clear (T5T Req 4.3). */
	zassert_equal(tag.log[tag.exchanges - 1U].tx[0] & 0x40U, 0U);
}

ZTEST(t5t_write, test_no_room)
{
	/* t5t.h steps 4 and 6: -ENOSPC, nothing written. */
	load_old(&fx_t64, 0U, 10U, 1U);
	/*
	 * Step 4 comes before step 5: FFFFh is refused after detection's READs
	 * of blocks 0 and 1 (TLV at 4, L at 5), without the READ of byte o =
	 * 16 (block 4) that step 5 sends. FFFEh passes step 4, so that READ is
	 * sent and step 6 refuses it.
	 */
	zassert_equal(write_checked(big, 0xFFFFU), -ENOSPC);
	zassert_equal(tag.exchanges, 2U, "FFFFh: a READ after detection");
	zassert_equal(write_checked(big, 0xFFFEU), -ENOSPC);
	zassert_equal(tag.exchanges, 3U, "FFFEh: no READ of byte o");
	zassert_equal(tag.log[2].block, 4U);
	zassert_equal(write_checked(big, 300U), -ENOSPC);
	zassert_equal(write_checked(big, 247U), -ENOSPC);
	zassert_equal(tag.exchanges, 3U, "only the READs of detection and room");
	/* The same on a larger area (2040 bytes, still short of FFFEh). */
	load_old(&fx_t512, 0U, 10U, 1U);
	zassert_equal(write_checked(big, 0xFFFFU), -ENOSPC);
	zassert_equal(tag.exchanges, 3U, "FFFFh: blocks 0, 1 and 2 of detection only");
	zassert_equal(write_checked(big, 0xFFFEU), -ENOSPC);
	zassert_equal(tag.exchanges, 4U, "FFFEh: and the READ of byte o");
}

ZTEST(t5t_write, test_tlv_after_the_ndef_tlv_is_kept)
{
	uint8_t prop[8];

	/* T5T Req 14.4: NDEF TLV of 10 bytes at 4, then a proprietary TLV at 16, Terminator. */
	msg_fill(prop, sizeof(prop), 40U);
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0x03U, 10U, 1U, NULL, 0U);
	for (int k = 0; k < 10; k++) {
		t5t_tlvs_byte(&tlvs, 0x22U);
	}
	t5t_tlvs_tlv(&tlvs, 0xFDU, sizeof(prop), 1U, prop, sizeof(prop));
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(&fx_t64, &tlvs);

	/* R = o = 16: a longer message does not fit. */
	msg_fill(msg, 40U, 0U);
	zassert_equal(write_checked(msg, 11U), -ENOSPC);
	/* Exactly up to R - 1 = 15: no Terminator; the TLV at 16 unchanged. */
	zassert_equal(write_checked(msg, 10U), 0);
	zassert_equal(x.r, 16U);
	zassert_false(x.term);
	zassert_mem_equal(&tag.mem[16], ((uint8_t[]){0xFD, 0x08}), 2);
	zassert_mem_equal(&tag.mem[18], prop, sizeof(prop));
	/* KNOWN LIMIT of t5t.h: a shorter one ends with a Terminator, the TLV bytes unchanged. */
	zassert_equal(write_checked(msg, 5U), 0);
	zassert_true(x.term);
	zassert_equal(tag.mem[11], 0xFEU);
	zassert_mem_equal(&tag.mem[16], ((uint8_t[]){0xFD, 0x08}), 2);
	zassert_mem_equal(&tag.mem[18], prop, sizeof(prop));

	/* The byte after the old TLV is a Terminator: the room ends at E. */
	load_old(&fx_t64, 0U, 10U, 1U);
	zassert_equal(write_checked(msg, 40U), 0);
	zassert_equal(x.r, 252U);
	/* The old TLV ends at E: the room ends at E too. */
	load_old(&fx_t64, 0U, 246U, 1U);
	zassert_equal(write_checked(msg, 40U), 0);
	zassert_equal(x.r, 252U);
}

ZTEST(t5t_write, test_short_message_written_reads_as_empty)
{
	size_t got = 0xDEADU;

	/*
	 * t5t.h KNOWN LIMIT: 1 to 3 bytes are written as given; the layer's read
	 * then takes the length below 04h as an empty NDEF message (T5T Req 41
	 * symbols 3 and 4).
	 */
	load_old(&fx_t64, 0U, 10U, 1U);
	for (size_t n = 1U; n < 4U; n++) {
		msg_fill(msg, n, 0U);
		zassert_equal(write_checked(msg, n), 0, "%zu bytes", n);
		zassert_equal(tag.mem[5], n);
		zassert_mem_equal(&tag.mem[6], msg, n);
		t5t_tag_clear_log(&tag);
		zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, back,
						 sizeof(back), &got),
			      -ENOENT, "%zu bytes", n);
		zassert_equal(got, 0xDEADU);
	}
	msg_fill(msg, 4U, 0U);
	zassert_equal(write_checked(msg, 4U), 0);
	expect_tag_holds(msg, 4U);
}

ZTEST(t5t_write, test_initialized_tag_written)
{
	/* T5T Req 44: INITIALIZED (03h 00h FEh) to READ/WRITE. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_raw(&tlvs, (uint8_t[]){0x03, 0x00, 0xFE}, 3U);
	fx_load(&fx_t64, &tlvs);
	msg_fill(msg, 33U, 0U);
	zassert_equal(write_checked(msg, 33U), 0);
	expect_tag_holds(msg, 33U);

	/* T5T Table 8 form tag, BLEN 8, MBREAD. */
	fx_load(&fx_t256x8, &tlvs);
	msg_fill(msg, 1000U, 0U);
	zassert_equal(write_checked(msg, 1000U), 0);
	expect_tag_holds(msg, 1000U);
}

ZTEST(t5t_write, test_arguments_and_detection_errors)
{
	uint8_t rev[8];
	struct fx f = fx_t64;

	load_old(&fx_t64, 0U, 10U, 1U);
	restore();
	for (int k = 0; k < 8; k++) {
		rev[k] = test_uid[7 - k];
	}
	msg_fill(msg, 10U, 0U);
	zassert_equal(nfcs_t5t_write_ndef(NULL, &tag, test_uid, msg, 10U), -EINVAL);
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, NULL, msg, 10U), -EINVAL);
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, NULL, 10U), -EINVAL);
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, msg, 0U), -EINVAL);
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, rev, msg, 10U), -EINVAL);
	zassert_equal(tag.exchanges, 0U, "nothing sent");

	/* Detection's errors, nothing written. */
	f.magic = 0xE3U;
	load_old(&f, 0U, 10U, 1U);
	zassert_equal(write_checked(msg, 10U), -ENOENT);
	f = fx_t64;
	f.access = 0x44U;
	load_old(&f, 0U, 10U, 1U);
	zassert_equal(write_checked(msg, 10U), -ENOENT);
	f.access = 0x80U;
	load_old(&f, 0U, 10U, 1U);
	zassert_equal(write_checked(msg, 10U), -ENOTSUP);
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(write_checked(msg, 10U), -EPROTO);
}

/* Index (1-based, over all exchanges) of the first WRITE of a clean run, and their count. */
static void clean_run(const uint8_t *m, size_t len, unsigned int *first_write, unsigned int *total)
{
	restore();
	zassert_equal(nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, m, len), 0);
	*total = tag.exchanges;
	*first_write = 0U;
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		if (t5t_log_is_write(&tag.log[k])) {
			*first_write = k + 1U;
			break;
		}
	}
}

/*
 * True when t5t.h promises that the tag's refusal of a WRITE with fault
 * @p f changed nothing: error codes 01h, 02h, 03h, 10h, 12h and 15h (T5T
 * Table 18). Any other fault is not a refusal and is judged by the sweep.
 */
static bool refusal_wrote_nothing(const struct t5t_fault *f)
{
	static const uint8_t codes[] = {0x01, 0x02, 0x03, 0x10, 0x12, 0x15};

	if (f->kind != T5T_FAULT_ERROR) {
		return true;
	}
	for (size_t k = 0U; k < ARRAY_SIZE(codes); k++) {
		if (f->code == codes[k]) {
			return true;
		}
	}

	return false;
}

/*
 * t5t.h, last paragraph of nfcs_t5t_write_ndef(): after a failed exchange,
 * nothing was written when it came before the first WRITE or was the
 * first WRITE not carried out; otherwise the tag reads as holding no
 * message, unless it was the last WRITE and the tag carried it out. After
 * a refusal with another error code (13h, 0Fh) the block of the first or
 * the last WRITE may hold anything, so the image is not judged there.
 */
static void sweep(struct t5t_fault f, int want_read, int want_write)
{
	static struct oracle od;
	unsigned int first;
	unsigned int total;
	uint32_t t;

	oracle_detect(&pristine, &od);
	t = od.t;
	clean_run(msg, 90U, &first, &total);
	zassert_true(first > 0U);

	for (unsigned int at = 1U; at <= total; at++) {
		bool is_write;
		int ret;

		restore();
		f.at = at;
		f.on = T5T_ON_ANY;
		tag.fault = f;
		ret = nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, msg, 90U);
		is_write = t5t_log_is_write(&tag.log[at - 1U]);
		zassert_equal(ret, is_write ? want_write : want_read,
			      "fault at exchange %u (%s): %d", at, is_write ? "WRITE" : "READ",
			      ret);
		zassert_equal(tag.exchanges, at, "fault at %u: %u exchanges", at, tag.exchanges);
		check_xfers(&tag);

		if (is_write && ((at == first) || (at == total)) && !refusal_wrote_nothing(&f)) {
			continue;
		}
		if ((at < first) || ((at == first) && !f.performed)) {
			zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem),
					  "fault at %u: image changed", at);
		} else if ((at == total) && f.performed) {
			zassert_equal(tag.mem[t + 1U], 90U, "fault at %u: last WRITE carried out",
				      at);
		} else {
			zassert_equal(tag.mem[t], 0x03U);
			zassert_equal(tag.mem[t + 1U], 0x00U, "fault at %u: L not 00h", at);
		}
	}
}

ZTEST(t5t_write, test_faults_at_every_exchange)
{
	static const int codes[] = {-ETIMEDOUT, -EBADMSG, -EIO, -ECANCELED, -ENOTCONN};

	load_old(&fx_t64, 0U, 10U, 1U);
	msg_fill(msg, 90U, 0U);
	for (size_t k = 0U; k < ARRAY_SIZE(codes); k++) {
		sweep((struct t5t_fault){.kind = T5T_FAULT_ERRNO, .ret = codes[k]}, codes[k],
		      codes[k]);
		sweep((struct t5t_fault){.kind = T5T_FAULT_ERRNO,
					 .ret = codes[k],
					 .performed = true},
		      codes[k], codes[k]);
	}
	/* -EMSGSIZE is -EPROTO for READ and WRITE alike. */
	sweep((struct t5t_fault){.kind = T5T_FAULT_ERRNO, .ret = -EMSGSIZE}, -EPROTO, -EPROTO);
}

ZTEST(t5t_write, test_bad_answers_at_every_exchange)
{
	load_old(&fx_t64_mb, 3U, 10U, 1U);
	msg_fill(msg, 90U, 0U);
	/* Error flag: a refused READ is -EPROTO, a refused WRITE -EACCES (T5T Table 18). */
	sweep((struct t5t_fault){.kind = T5T_FAULT_ERROR, .code = 0x12U}, -EPROTO, -EACCES);
	sweep((struct t5t_fault){.kind = T5T_FAULT_ERROR, .code = 0x10U}, -EPROTO, -EACCES);
	sweep((struct t5t_fault){.kind = T5T_FAULT_ERROR, .code = 0x13U}, -EPROTO, -EACCES);
	sweep((struct t5t_fault){.kind = T5T_FAULT_ERROR, .code = 0x0FU}, -EPROTO, -EACCES);
	/* Malformed answers: -EPROTO for both. */
	sweep((struct t5t_fault){.kind = T5T_FAULT_FLAGS, .rx0 = 0x10U}, -EPROTO, -EPROTO);
	sweep((struct t5t_fault){.kind = T5T_FAULT_SHORT}, -EPROTO, -EPROTO);
	sweep((struct t5t_fault){.kind = T5T_FAULT_LONG, .rx0 = 0x00U}, -EPROTO, -EPROTO);
	sweep((struct t5t_fault){.kind = T5T_FAULT_LAST_BITS, .last_bits = 1U}, -EPROTO, -EPROTO);
	sweep((struct t5t_fault){.kind = T5T_FAULT_RAW, .raw = {0x01}, .raw_len = 1U}, -EPROTO,
	      -EPROTO);
}

ZTEST_SUITE(t5t_write, NULL, NULL, NULL, NULL, NULL);
