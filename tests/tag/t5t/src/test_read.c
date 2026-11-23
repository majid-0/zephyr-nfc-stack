/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.2, 4.4.1, 4.4.3, 5.1.2, 5.5, 5.6, 5.9, 7.5.2, Tables 9, 11, 16 to 18, Reqs 9.8,
 *          12.20, 41 and Appendix B; Digital Protocol 2.3 Reqs 9.3.1.5; ISO/IEC 15693-3:2019
 *          clauses 10.4.4, 10.4.15, 10.4.18; subsys/nfc_stack/tag/t5t.h
 */

/* nfcs_t5t_read_ndef(): T5T section 7.5.2, Req 41. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

#define MSG_BUF 4096U

static struct oracle o;
static uint8_t msg[MSG_BUF];
static uint8_t want[MSG_BUF];

/* Read @ref tag (restored) into a buffer of @p cap bytes; check against the oracle. */
static int read_checked(size_t cap, size_t *len)
{
	int exp;
	int ret;

	restore();
	exp = oracle_read(&tag, cap, &o);
	memset(msg, 0x5A, sizeof(msg));
	*len = 0xDEADU;
	ret = nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, msg, cap, len);
	zassert_equal(ret, exp, "read returned %d, expected %d", ret, exp);
	check_xfers(&tag);
	check_reads_exact(&tag, &o);
	zassert_equal(tag.writes, 0U, "a read sent a WRITE");
	if (o.e > 0U) {
		check_reads_in_area(&tag, o.e, o.blen);
		zassert_true(log_reads(&tag) <= NFCS_T5T_READ_MAX_READS(blocks_b(o.e, o.blen)),
			     "%u READs, bound %u", log_reads(&tag),
			     NFCS_T5T_READ_MAX_READS(blocks_b(o.e, o.blen)));
	}
	if (ret == 0) {
		zassert_equal(*len, o.n);
		zassert_mem_equal(msg, &tag.mem[o.t + 1U + o.lf], o.n, "message bytes");
		zassert_equal(msg[o.n], 0x5AU, "written past the message");
	} else if (ret == -EMSGSIZE) {
		zassert_equal(*len, o.n);
		zassert_equal(msg[0], 0x5AU, "msg written on -EMSGSIZE");
	} else {
		zassert_equal(*len, 0xDEADU, "*len written on %d", ret);
	}

	return ret;
}

/* Load @p f with an NDEF TLV of @p n pattern bytes at byte address @p at (padding before). */
static void load_msg_at(const struct fx *f, uint32_t at, uint16_t n, uint8_t lf)
{
	uint32_t start = fx_cc_len(f);

	t5t_tlvs_reset(&tlvs);
	if (at > start) {
		uint32_t pad = at - start;

		/* A proprietary TLV of the right size in front (T5T Req 14.3). */
		if (pad - 2U <= 254U) {
			t5t_tlvs_tlv(&tlvs, 0xFDU, (uint16_t)(pad - 2U), 1U, NULL, 0U);
		} else {
			t5t_tlvs_tlv(&tlvs, 0xFDU, (uint16_t)(pad - 4U), 3U, NULL, 0U);
		}
		while (tlvs.len < pad) {
			t5t_tlvs_byte(&tlvs, t5t_pattern((uint32_t)tlvs.len));
		}
	}
	t5t_tlvs_tlv(&tlvs, 0x03U, n, lf, NULL, 0U);
	for (size_t k = 0U; k < n; k++) {
		t5t_tlvs_byte(&tlvs, msg_pattern(k));
	}
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(f, &tlvs);
}

ZTEST(t5t_read, test_single_block_reads_across_blocks)
{
	size_t len;

	/* T5T Req 41 symbol 5: READ_SINGLE_BLOCK without MBREAD. */
	load_msg_at(&fx_t64, 4U, 37U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 37U);
	msg_fill(want, 37U, 0U);
	zassert_mem_equal(msg, want, 37U);
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		zassert_equal(tag.log[k].count, 1U, "READ %u of %u blocks", k, tag.log[k].count);
	}
	/* Blocks 0 to 10, each once: bytes 4 to 42. */
	zassert_equal(tag.exchanges, 11U);

	/* The longest that fits the area: 246 bytes, to byte 251 = E - 1. */
	load_msg_at(&fx_t64, 4U, 246U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 246U);
}

ZTEST(t5t_read, test_read_multiple_16_blocks_stops_at_area_end)
{
	size_t len;

	/* T5T Req 12.20: MBREAD set; k = MIN(64 / 4, to the block of E - 1, to block 255). */
	load_msg_at(&fx_t64_mb, 4U, 240U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 240U);
	/* Block 0 alone, then 1 to 16, 17 to 32, 33 to 48, 49 to 62 (E = 252: block 62). */
	zassert_equal(tag.exchanges, 5U);
	zassert_equal(tag.log[1].code, T5T_TAG_READ_MULTI);
	zassert_mem_equal(&tag.log[1].tx[10], ((uint8_t[]){0x01, 0x0F}), 2);
	zassert_equal(tag.log[4].block, 49U);
	zassert_equal(tag.log[4].count, 14U);
	zassert_equal(tag.log[4].rx_cap, 1U + 14U * 4U);

	/* A message inside the window: no READ after the first multiple one. */
	load_msg_at(&fx_t64_mb, 4U, 20U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(tag.exchanges, 2U);
}

ZTEST(t5t_read, test_read_multiple_other_block_sizes)
{
	size_t len;

	/* BLEN 8: k = 8 (Table 8 form CC, E1h, area to block 255). */
	load_msg_at(&fx_t256x8, 1990U, 50U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 50U);
	for (unsigned int k = 1U; k < tag.exchanges; k++) {
		zassert_true(tag.log[k].count <= 8U);
		zassert_true(tag.log[k].block + tag.log[k].count <= 256U);
		zassert_true(tag.log[k].code < 0x30U, "2-byte command to an E1h tag");
	}

	/*
	 * BLEN 32, 4-byte CC: E = 2044 is not block aligned; the message ends
	 * at E - 1, in block 63 (bytes 2016 to 2047), which must be read.
	 */
	load_msg_at(&fx_t32, 1500U, 2043U - 1500U - 3U, 3U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(o.t + o.lf + o.n, 2043U);
	zassert_equal(tag.log[tag.exchanges - 1U].block + tag.log[tag.exchanges - 1U].count - 1U,
		      63U);
}

ZTEST(t5t_read, test_extended_reads_above_block_255)
{
	size_t len;

	/* T512 (E2h): a message at byte 1036 (block 259) on: 30h, BNo LSB first. */
	load_msg_at(&fx_t512, 1036U, 40U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 40U);
	zassert_equal(tag.log[tag.exchanges - 1U].code, T5T_TAG_EXT_READ_SINGLE);

	/* With MBREAD: 23h up to block 255, 33h from 256, never spanning (ISO clause 10.4.4). */
	load_msg_at(&fx_t512_mb, 988U, 100U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 100U);
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		const struct t5t_log_entry *e = &tag.log[k];

		zassert_false((e->block < 256U) && (e->block + e->count > 256U),
			      "READ %u spans blocks 255 and 256", k);
	}
	/* Blocks 247 to 255 (k = 9), then 256 to 271 with NB 000Fh, LSB first. */
	zassert_equal(tag.log[3].block, 247U);
	zassert_equal(tag.log[3].count, 9U);
	zassert_equal(tag.log[4].code, T5T_TAG_EXT_READ_MULTI);
	zassert_equal(tag.log[4].tx_len, 14U);
	zassert_mem_equal(&tag.log[4].tx[10], ((uint8_t[]){0x00, 0x01, 0x0F, 0x00}), 4);

	/* Below block 256 an E2h tag is read with the 1-byte form (check_xfers). */
	load_msg_at(&fx_t512, 8U, 30U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
}

ZTEST(t5t_read, test_e1h_area_capped_at_block_255)
{
	size_t len;

	/* fx_over: E1h, area 2040 bytes, E capped at 1024 (t5t.h "Terms"; T5T Req 9.8). */
	load_msg_at(&fx_over, 900U, 119U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(o.e, 1024U);
	zassert_equal(o.t + o.lf + o.n, 1020U);

	/* A message ending at byte 1023, the last byte of block 255. */
	load_msg_at(&fx_over, 900U, 122U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 122U);

	/* One byte longer: the TLV runs past E. */
	load_msg_at(&fx_over, 900U, 123U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), -EPROTO);

	/* The first TLV ends at E: no NDEF TLV in the area, although one lies beyond. */
	load_msg_at(&fx_over, 1024U, 10U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), -EPROTO);
	zassert_equal(tag.bad_cmds, 0U, "no 2-byte command, no READ past block 255");
}

ZTEST(t5t_read, test_3_byte_l_message)
{
	size_t len;

	/* T5T Table 11: FFh then the length, most significant byte first. */
	load_msg_at(&fx_t512, 8U, 1500U, 3U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 1500U);
	msg_fill(want, 1500U, 0U);
	zassert_mem_equal(msg, want, 1500U);

	load_msg_at(&fx_t512_mb, 8U, 2000U, 3U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 2000U);
}

ZTEST(t5t_read, test_buffer_too_small)
{
	size_t len;

	/* t5t.h step 3: *len = n, -EMSGSIZE, no READ for the message (oracle: none). */
	load_msg_at(&fx_t64, 4U, 100U, 1U);
	zassert_equal(read_checked(99U, &len), -EMSGSIZE);
	zassert_equal(len, 100U);
	zassert_equal(tag.exchanges, 2U, "only block 0 and the block of the L field");
	/* Exactly the size: read. */
	zassert_equal(read_checked(100U, &len), 0);
}

ZTEST(t5t_read, test_short_lengths_are_an_empty_message)
{
	size_t len;

	/*
	 * T5T Req 41 symbols 3 and 4: a length below 04h is an empty NDEF
	 * message; symbol 5 reads only a longer one. The TLV at byte 6 (block
	 * 1, after FDh 00h) puts the message from byte 8 on, in block 2, so a
	 * READ of it shows: detection reads blocks 0 and 1, nothing more.
	 */
	for (uint16_t n = 0U; n < 4U; n++) {
		load_msg_at(&fx_t64, 6U, n, 1U);
		zassert_equal(read_checked(sizeof(msg), &len), -ENOENT, "length %u", n);
		zassert_equal(tag.exchanges, 2U, "length %u: a READ for the message", n);
		zassert_equal(msg[0], 0x5AU, "length %u: msg written", n);
	}

	/* The empty NDEF message D0h 00h 00h of T5T Appendix B. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_raw(&tlvs, (uint8_t[]){0xFD, 0x00}, 2U);
	t5t_tlvs_tlv(&tlvs, 0x03U, 3U, 1U, (uint8_t[]){0xD0, 0x00, 0x00}, 3U);
	t5t_tlvs_byte(&tlvs, 0xFEU);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(read_checked(sizeof(msg), &len), -ENOENT);
	zassert_equal(tag.exchanges, 2U);

	/* The check comes before the buffer's: -ENOENT, not -EMSGSIZE, with a 1-byte buffer. */
	load_msg_at(&fx_t64, 6U, 2U, 1U);
	zassert_equal(read_checked(1U, &len), -ENOENT);
	zassert_equal(len, 0xDEADU);

	/* The same length in a 3-byte L field (FFh 00h 03h, T5T Table 11). */
	load_msg_at(&fx_t64, 4U, 3U, 3U);
	zassert_equal(read_checked(sizeof(msg), &len), -ENOENT);
	zassert_equal(tag.exchanges, 2U, "blocks 0 and 1 hold the L field");

	/* 04h, the shortest length that is read (symbol 5): block 2 too. */
	load_msg_at(&fx_t64, 6U, 4U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 4U);
	zassert_equal(tag.exchanges, 3U);
	msg_fill(want, 4U, 0U);
	zassert_mem_equal(msg, want, 4U);
	zassert_equal(read_checked(3U, &len), -EMSGSIZE);
	zassert_equal(len, 4U);
}

ZTEST(t5t_read, test_empty_tlv_and_refusals)
{
	struct fx f = fx_t64;
	size_t len;

	/* Step 2: an empty NDEF Message TLV, T5T Req 41 symbol 3. */
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_raw(&tlvs, (uint8_t[]){0x03, 0x00, 0xFE}, 3U);
	fx_load(&fx_t64, &tlvs);
	zassert_equal(read_checked(sizeof(msg), &len), -ENOENT);

	/* Detection's errors are returned. */
	load_msg_at(&fx_t64, 4U, 10U, 1U);
	tag.mem[1] = 0x44U;
	pristine = tag;
	zassert_equal(read_checked(sizeof(msg), &len), -ENOENT);
	tag.mem[1] = 0x00U;
	pristine = tag;
	zassert_equal(read_checked(sizeof(msg), &len), -ENOTSUP);

	/* A READ-ONLY tag (write access 11b) is read (T5T Req 39). */
	f.access = 0x43U;
	load_msg_at(&f, 4U, 10U, 1U);
	for (uint32_t b = 1U; b < 64U; b++) {
		t5t_tag_lock(&tag, b);
	}
	pristine = tag;
	zassert_equal(read_checked(sizeof(msg), &len), 0);
	zassert_equal(len, 10U);

	/* A tag that needs the Special Frame for writes is read (t5t.h "Scope"). */
	f = fx_t64;
	f.features = 0x10U;
	load_msg_at(&f, 4U, 10U, 1U);
	zassert_equal(read_checked(sizeof(msg), &len), 0);
}

ZTEST(t5t_read, test_arguments)
{
	uint8_t rev[8];
	size_t len = 0xDEADU;

	load_msg_at(&fx_t64, 4U, 10U, 1U);
	restore();
	for (int k = 0; k < 8; k++) {
		rev[k] = test_uid[7 - k];
	}
	zassert_equal(nfcs_t5t_read_ndef(NULL, &tag, test_uid, msg, 10U, &len), -EINVAL);
	zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, NULL, msg, 10U, &len), -EINVAL);
	zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, NULL, 10U, &len),
		      -EINVAL);
	zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, msg, 0U, &len), -EINVAL);
	zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, msg, 10U, NULL),
		      -EINVAL);
	zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, rev, msg, 10U, &len), -EINVAL);
	zassert_equal(tag.exchanges, 0U, "nothing sent");
	zassert_equal(len, 0xDEADU);
}

ZTEST(t5t_read, test_refused_read_multiple_has_no_fallback)
{
	size_t len;

	/* MBREAD set but the tag refuses 23h with error 01h: -EPROTO, no other READ. */
	load_msg_at(&fx_t64_mb, 4U, 100U, 1U);
	tag.multi = false;
	pristine = tag;
	restore();
	zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, msg, sizeof(msg), &len),
		      -EPROTO);
	zassert_equal(tag.exchanges, 2U);
	zassert_equal(tag.bad_cmds, 1U);
}

/*
 * Play @p f at every exchange of a clean read of @ref pristine in turn: the
 * call returns @p want and sends nothing after the faulty exchange (t5t.h:
 * the first failing exchange ends the call; the layer sends each command
 * once).
 */
static void sweep(struct t5t_fault f, int want)
{
	unsigned int clean;
	size_t len;

	restore();
	zassert_equal(nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, msg, sizeof(msg), &len),
		      0);
	clean = tag.exchanges;
	zassert_true(clean >= 3U);

	for (unsigned int at = 1U; at <= clean; at++) {
		int ret;

		restore();
		f.at = at;
		f.on = T5T_ON_ANY;
		tag.fault = f;
		len = 0xDEADU;
		ret = nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, msg, sizeof(msg), &len);
		zassert_equal(ret, want, "fault at exchange %u: %d, expected %d", at, ret, want);
		zassert_equal(tag.exchanges, at, "fault at %u: %u exchanges", at, tag.exchanges);
		zassert_equal(len, 0xDEADU, "fault at %u: *len written", at);
		check_xfers(&tag);
	}
}

ZTEST(t5t_read, test_error_flag_answers_are_eproto)
{
	static const uint8_t codes[] = {0x01, 0x0F, 0x10, 0x12, 0x04, 0xA7};

	/* T5T Table 18: a refused READ is -EPROTO, whatever the code. */
	load_msg_at(&fx_t64, 4U, 40U, 1U);
	for (size_t k = 0U; k < ARRAY_SIZE(codes); k++) {
		sweep((struct t5t_fault){.kind = T5T_FAULT_ERROR, .code = codes[k]}, -EPROTO);
	}
	load_msg_at(&fx_t512_mb, 988U, 100U, 1U);
	sweep((struct t5t_fault){.kind = T5T_FAULT_ERROR, .code = 0x10U}, -EPROTO);
}

ZTEST(t5t_read, test_malformed_answers_are_eproto)
{
	load_msg_at(&fx_t64_mb, 4U, 200U, 1U);
	/* RFU bits of RES_FLAG (T5T Table 17; t5t.h step 4, CHOSEN). */
	sweep((struct t5t_fault){.kind = T5T_FAULT_FLAGS, .rx0 = 0x02U}, -EPROTO);
	sweep((struct t5t_fault){.kind = T5T_FAULT_FLAGS, .rx0 = 0x80U}, -EPROTO);
	/* Wrong lengths. */
	sweep((struct t5t_fault){.kind = T5T_FAULT_SHORT}, -EPROTO);
	sweep((struct t5t_fault){.kind = T5T_FAULT_LONG, .rx0 = 0x00U}, -EPROTO);
	/* A partial last byte (Digital 2.3 Req 9.3.1.5). */
	sweep((struct t5t_fault){.kind = T5T_FAULT_LAST_BITS, .last_bits = 4U}, -EPROTO);
	/* Error answers of 1 and 3 bytes (T5T Table 16: exactly one code byte). */
	sweep((struct t5t_fault){.kind = T5T_FAULT_RAW, .raw = {0x01}, .raw_len = 1U}, -EPROTO);
	sweep((struct t5t_fault){.kind = T5T_FAULT_RAW, .raw = {0x01, 0x10, 0x00}, .raw_len = 3U},
	      -EPROTO);
	/* An empty answer. */
	sweep((struct t5t_fault){.kind = T5T_FAULT_RAW, .raw_len = 0U}, -EPROTO);
	/* A 5-byte answer to the READ of block 0 is BLEN 4 again; 3 bytes is no BLEN. */
	sweep((struct t5t_fault){.kind = T5T_FAULT_RAW, .raw = {0x00, 1, 2}, .raw_len = 3U},
	      -EPROTO);
}

ZTEST(t5t_read, test_exchange_errors_pass_through)
{
	static const int codes[] = {-ETIMEDOUT, -EBADMSG, -EIO, -ECANCELED, -ENOTCONN, -EBUSY};

	/* t5t.h, nfcs_t5t_resp_check() step 1. */
	load_msg_at(&fx_t512, 1036U, 60U, 1U);
	for (size_t k = 0U; k < ARRAY_SIZE(codes); k++) {
		sweep((struct t5t_fault){.kind = T5T_FAULT_ERRNO, .ret = codes[k]}, codes[k]);
	}
	/* -EMSGSIZE of an exchange is -EPROTO. */
	sweep((struct t5t_fault){.kind = T5T_FAULT_ERRNO, .ret = -EMSGSIZE}, -EPROTO);
}

ZTEST_SUITE(t5t_read, NULL, NULL, NULL, NULL, NULL);
