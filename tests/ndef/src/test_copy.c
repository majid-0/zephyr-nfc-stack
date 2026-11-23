/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.3.3, 3.1, 3.2,
 *          3.2.9, Figures 3 and 4; include/nfc_stack/ndef.h (the contract under test)
 */

/* nfcs_ndef_payload_copy() on plain and chunked payloads, at every offset and capacity. */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

/* Canary bytes on each side of what a copy may write. */
#define GUARD 8U

static uint8_t m[TEST_BUF];
static struct ndef_raw w;
static uint8_t out[GUARD + 64U + GUARD];

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(m, 0, sizeof(m));
	ndef_raw_init(&w, m, sizeof(m));
}

/*
 * Copy at every offset from 0 to payload_len + 1 and every capacity from 0 to
 * payload_len + 2, and compare with @p want. ndef.h: *len is
 * MIN(cap, payload_len - offset); nothing is written past it; an offset above
 * the payload length is -EINVAL with *len not written.
 */
static void copy_everywhere(const struct nfcs_ndef_record *r, const uint8_t *want, size_t n)
{
	zassert_equal(r->payload_len, n);
	zassert_true(n + 2U <= 64U);

	for (size_t off = 0U; off <= n + 1U; off++) {
		for (size_t cap = 0U; cap <= n + 2U; cap++) {
			size_t len = SIZE_MAX;
			size_t expect = MIN(cap, n - MIN(off, n));
			int ret;

			memset(out, TEST_SENTINEL, sizeof(out));
			ret = nfcs_ndef_payload_copy(r, off, &out[GUARD], cap, &len);
			if (off > n) {
				zassert_equal(ret, -EINVAL, "off %zu cap %zu: %d", off, cap, ret);
				zassert_equal(len, SIZE_MAX, "off %zu: len written", off);
			} else {
				zassert_equal(ret, 0, "off %zu cap %zu: %d", off, cap, ret);
				zassert_equal(len, expect, "off %zu cap %zu: len %zu", off, cap,
					      len);
				zassert_mem_equal(&out[GUARD], &want[off], expect,
						  "off %zu cap %zu", off, cap);
			}
			for (size_t i = 0U; i < sizeof(out); i++) {
				if (ret == 0 && i >= GUARD && i < GUARD + len) {
					continue;
				}
				zassert_equal(out[i], TEST_SENTINEL, "off %zu cap %zu: byte %zu",
					      off, cap, i);
			}
		}
	}
}

ZTEST(ndef_copy, test_the_chunked_vector)
{
	static const uint8_t want[] = {0x11, 0x22, 0x33, 0x44, 0x55};
	struct nfcs_ndef_record r;
	size_t len = 0U;

	/* NDEF 2.3.3: the chunks' payloads one after another, 11 22 33 44 55; from 4 on, 55. */
	ndef_vecs[3].build(&w);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	zassert_ok(nfcs_ndef_payload_copy(&r, 0U, out, sizeof(out), &len));
	zassert_equal(len, 5U);
	zassert_mem_equal(out, want, 5U);
	zassert_ok(nfcs_ndef_payload_copy(&r, 4U, out, 8U, &len));
	zassert_equal(len, 1U);
	zassert_equal(out[0], 0x55);
	copy_everywhere(&r, want, sizeof(want));
}

ZTEST(ndef_copy, test_a_plain_payload_everywhere)
{
	static const uint8_t want[] = {1, 2, 3, 4, 5, 6, 7};
	struct nfcs_ndef_record r[2];

	/* Followed by a record, so that a copy running past would read its octets. */
	(void)ndef_raw_record(&w, F_MB | F_SR | F_IL | DOC_TNF_MEDIA, "a/b", "i", want,
			      sizeof(want));
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){0xEE, 0xEE}, 2U);
	zassert_equal(walk(m, w.len, r, 2U), 2U);
	copy_everywhere(&r[0], want, sizeof(want));
}

ZTEST(ndef_copy, test_a_plain_payload_in_the_normal_layout)
{
	static const uint8_t want[] = {9, 8, 7};
	struct nfcs_ndef_record r;

	(void)ndef_raw_record(&w, F_MB | F_ME | DOC_TNF_WKT, "T", NULL, want, sizeof(want));
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	copy_everywhere(&r, want, sizeof(want));
}

ZTEST(ndef_copy, test_a_chunked_payload_of_mixed_layouts_and_empty_chunks_everywhere)
{
	static const uint8_t want[] = {0xA0, 0xA1, 0xB0, 0xC0, 0xC1, 0xC2, 0xD0};
	struct nfcs_ndef_record r[3];

	/*
	 * A record before and after; chunks of 2 (with TYPE and ID), 0, 1 in the
	 * normal layout, 3, 0 in the normal layout, 1. NDEF 2.3.3: the payload is
	 * the chunks' payloads one after another.
	 */
	(void)ndef_raw_record(&w, F_MB | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){0xEE}, 1U);
	(void)ndef_raw_record(&w, F_CF | F_SR | F_IL | DOC_TNF_EXT, "a:b", "k", &want[0], 2U);
	(void)ndef_raw_record(&w, F_CF | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_CF | DOC_TNF_UNCHANGED, NULL, NULL, &want[2], 1U);
	(void)ndef_raw_record(&w, F_CF | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, &want[3], 3U);
	(void)ndef_raw_record(&w, F_CF | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_SR | DOC_TNF_UNCHANGED, NULL, NULL, &want[6], 1U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){0xEE}, 1U);
	zassert_false(w.overflow);
	zassert_equal(walk(m, w.len, r, 3U), 3U);
	zassert_equal(r[1].chunks, 6U);
	copy_everywhere(&r[1], want, sizeof(want));
}

ZTEST(ndef_copy, test_a_payload_of_two_chunks_everywhere)
{
	static const uint8_t want[] = {0x61, 0x62, 0x63};
	struct nfcs_ndef_record r[2];

	/*
	 * NDEF 2.3.3: the fewest chunks a chunked payload has, an initial and a
	 * terminating one, then a record whose octets a copy must not take.
	 */
	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL, &want[0], 2U);
	(void)ndef_raw_record(&w, F_SR | DOC_TNF_UNCHANGED, NULL, NULL, &want[2], 1U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){0xEE, 0xEE}, 2U);
	zassert_equal(walk(m, w.len, r, 2U), 2U);
	zassert_equal(r[0].chunks, 2U);
	copy_everywhere(&r[0], want, sizeof(want));
}

ZTEST(ndef_copy, test_a_chunked_payload_whose_first_and_last_chunks_are_empty)
{
	static const uint8_t want[] = {0x31, 0x32};
	struct nfcs_ndef_record r;

	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_CF | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, want, 2U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	copy_everywhere(&r, want, sizeof(want));
}

ZTEST(ndef_copy, test_an_empty_payload)
{
	static const uint8_t none[1];
	struct nfcs_ndef_record r;
	size_t len = SIZE_MAX;

	/* ndef.h: offset equal to the payload length copies 0 bytes; above it is -EINVAL. */
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	copy_everywhere(&r, none, 0U);
	zassert_ok(nfcs_ndef_payload_copy(&r, 0U, out, sizeof(out), &len));
	zassert_equal(len, 0U);
}

ZTEST(ndef_copy, test_offsets_and_capacities_near_size_max)
{
	static const uint8_t want[] = {1, 2, 3, 4};
	struct nfcs_ndef_record r;
	size_t len = 7U;

	/* An offset near SIZE_MAX is above the payload length, not a wrap to a small one. */
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL, want,
			      sizeof(want));
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	for (size_t k = 0U; k < 8U; k++) {
		zassert_equal(nfcs_ndef_payload_copy(&r, SIZE_MAX - k, out, 4U, &len), -EINVAL);
		zassert_equal(len, 7U);
	}
	/* A capacity of SIZE_MAX copies what is left, and writes no further. */
	memset(out, TEST_SENTINEL, sizeof(out));
	zassert_ok(nfcs_ndef_payload_copy(&r, 1U, out, SIZE_MAX, &len));
	zassert_equal(len, 3U);
	zassert_mem_equal(out, &want[1], 3U);
	zassert_equal(out[3], TEST_SENTINEL);
}

ZTEST(ndef_copy, test_null_arguments_are_einval_with_len_not_written)
{
	static const uint8_t want[] = {1, 2};
	struct nfcs_ndef_record r;
	size_t len = 7U;

	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL, want,
			      sizeof(want));
	zassert_equal(walk(m, w.len, &r, 1U), 1U);

	/* ndef.h: rec, buf or len NULL is -EINVAL, buf NULL even with cap 0. */
	zassert_equal(nfcs_ndef_payload_copy(NULL, 0U, out, 2U, &len), -EINVAL);
	zassert_equal(len, 7U);
	zassert_equal(nfcs_ndef_payload_copy(&r, 0U, NULL, 2U, &len), -EINVAL);
	zassert_equal(len, 7U);
	zassert_equal(nfcs_ndef_payload_copy(&r, 0U, NULL, 0U, &len), -EINVAL);
	zassert_equal(len, 7U);
	zassert_equal(nfcs_ndef_payload_copy(&r, 0U, out, 2U, NULL), -EINVAL);
}

/* --- A buffer changed after the walk (ndef.h, nfcs_ndef_payload_copy()). ------------------ */

/* The message, with guard bytes before and after it. */
static uint8_t g[GUARD + 64U + GUARD];
#define GMSG (&g[GUARD])

/* Where the fields of the message guarded_chunked() writes are. NDEF Figures 3 and 4. */
#define AT_MIDDLE       14U /* the middle chunk, normal layout: PAYLOAD_LENGTH at 16 to 19 */
#define AT_MIDDLE_PLEN  16U
#define AT_MIDDLE_DATA  20U
#define AT_TERM         21U /* the terminating chunk, short layout: PAYLOAD_LENGTH at 23 */
#define AT_TERM_PLEN    23U
#define AT_TERM_DATA    24U
#define GUARDED_MSG_LEN 26U

/*
 * Write, between guard bytes, a record of 6 octets, then a chunked payload of
 * TNF media "a/b": an initial chunk 11 22 at 6, a middle chunk 33 in the
 * normal layout at 14, a terminating chunk 44 55 at 21 (NDEF 2.3.3). Walk it,
 * and give the chunked payload as @p r.
 */
static void guarded_chunked(struct nfcs_ndef_record *r)
{
	struct ndef_raw gw;
	struct nfcs_ndef_record recs[2];

	memset(g, TEST_GUARD_BYTE, sizeof(g));
	ndef_raw_init(&gw, GMSG, 64U);
	(void)ndef_raw_record(&gw, F_MB | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){0x10, 0x20, 0x30}, 3U);
	(void)ndef_raw_record(&gw, F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL,
			      (const uint8_t[]){0x11, 0x22}, 2U);
	zassert_equal(ndef_raw_record(&gw, F_CF | DOC_TNF_UNCHANGED, NULL, NULL,
				      (const uint8_t[]){0x33}, 1U),
		      AT_MIDDLE);
	zassert_equal(ndef_raw_record(&gw, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL,
				      (const uint8_t[]){0x44, 0x55}, 2U),
		      AT_TERM);
	zassert_false(gw.overflow);
	zassert_equal(gw.len, GUARDED_MSG_LEN);
	zassert_equal(walk(GMSG, gw.len, recs, 2U), 2U);
	zassert_equal(recs[1].chunks, 3U);
	zassert_equal(recs[1].payload_len, 5U);
	*r = recs[1];
}

/*
 * Copy from @p off with all of out[] between its guards as room, and check
 * what ndef.h promises on a changed buffer whatever the bytes copied: the
 * result is 0 or -EINVAL; on 0, *len is MIN(cap, payload_len - off), on
 * -EINVAL it is not written; nothing is written outside the room or into the
 * guard bytes of g[] around the message of @p msg_len bytes; nothing is read
 * outside the message (no guard byte in out[]). Returns the result.
 */
static int copy_guarded(const struct nfcs_ndef_record *r, size_t msg_len, size_t off)
{
	const size_t cap = sizeof(out) - 2U * GUARD;
	size_t len = SIZE_MAX;
	int ret;

	memset(out, TEST_SENTINEL, sizeof(out));
	ret = nfcs_ndef_payload_copy(r, off, &out[GUARD], cap, &len);
	zassert_true(ret == 0 || ret == -EINVAL, "off %zu: %d", off, ret);
	if (ret == 0) {
		zassert_equal(len, MIN(cap, r->payload_len - off), "off %zu: len %zu", off, len);
	} else {
		zassert_equal(len, SIZE_MAX, "off %zu: len written on %d", off, ret);
	}
	for (size_t i = 0U; i < GUARD; i++) {
		zassert_equal(out[i], TEST_SENTINEL, "wrote before buf at %zu", i);
		zassert_equal(out[GUARD + cap + i], TEST_SENTINEL, "wrote after buf at %zu", i);
	}
	for (size_t i = 0U; i < cap; i++) {
		zassert_not_equal(out[GUARD + i], TEST_GUARD_BYTE, "read outside the message: %zu",
				  i);
	}
	for (size_t i = 0U; i < GUARD; i++) {
		zassert_equal(g[i], TEST_GUARD_BYTE, "wrote before the message at %zu", i);
	}
	for (size_t i = GUARD + msg_len; i < sizeof(g); i++) {
		zassert_equal(g[i], TEST_GUARD_BYTE, "wrote after the message at %zu", i);
	}
	return ret;
}

ZTEST(ndef_copy, test_a_chunk_made_longer_than_the_message_stays_inside_both_buffers)
{
	/*
	 * ndef.h: a chunk that now runs past the end of the message is not read
	 * past it. The middle chunk's PAYLOAD_LENGTH (4 octets at 16, NDEF 3.2.9,
	 * 3.1) made 2 (the terminating chunk is then read from 22, and runs
	 * past), 7 (one octet past the end), 255, 2^31, and values for which its
	 * position 20 plus the length is 2^32 or near it; the terminating chunk's
	 * (1 octet at 23) made 3 and 255.
	 */
	static const uint32_t middle[] = {2U,          7U,          255U,        0x80000000U,
					  0xFFFFFFFFU, 0xFFFFFFF0U, 0xFFFFFFECU, 0xFFFFFFEBU};
	static const uint8_t term[] = {3U, 255U};
	struct nfcs_ndef_record r;

	for (size_t i = 0U; i < ARRAY_SIZE(middle); i++) {
		for (size_t off = 0U; off <= 2U; off++) {
			guarded_chunked(&r);
			sys_put_be32(middle[i], &GMSG[AT_MIDDLE_PLEN]);
			(void)copy_guarded(&r, GUARDED_MSG_LEN, off);
		}
	}
	for (size_t i = 0U; i < ARRAY_SIZE(term); i++) {
		guarded_chunked(&r);
		GMSG[AT_TERM_PLEN] = term[i];
		(void)copy_guarded(&r, GUARDED_MSG_LEN, 0U);
	}
}

/* The message of guarded_chunked() with ME moved to a TNF Unknown record of 66 77 at 26. */
#define AT_AFTER          26U
#define GUARDED_AFTER_LEN 31U

static void guarded_chunked_then_a_record(struct nfcs_ndef_record *r)
{
	struct ndef_raw gw;
	struct nfcs_ndef_record recs[3];

	memset(g, TEST_GUARD_BYTE, sizeof(g));
	ndef_raw_init(&gw, GMSG, 64U);
	(void)ndef_raw_record(&gw, F_MB | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){0x10, 0x20, 0x30}, 3U);
	(void)ndef_raw_record(&gw, F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL,
			      (const uint8_t[]){0x11, 0x22}, 2U);
	(void)ndef_raw_record(&gw, F_CF | DOC_TNF_UNCHANGED, NULL, NULL, (const uint8_t[]){0x33},
			      1U);
	zassert_equal(ndef_raw_record(&gw, F_SR | DOC_TNF_UNCHANGED, NULL, NULL,
				      (const uint8_t[]){0x44, 0x55}, 2U),
		      AT_TERM);
	zassert_equal(ndef_raw_record(&gw, F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
				      (const uint8_t[]){0x66, 0x77}, 2U),
		      AT_AFTER);
	zassert_false(gw.overflow);
	zassert_equal(gw.len, GUARDED_AFTER_LEN);
	zassert_equal(walk(GMSG, gw.len, recs, 3U), 3U);
	zassert_equal(recs[1].chunks, 3U);
	zassert_equal(recs[1].payload_len, 5U);
	*r = recs[1];
}

ZTEST(ndef_copy, test_a_record_after_the_chunk_run_with_the_last_chunk_made_shorter)
{
	struct nfcs_ndef_record r;

	/*
	 * ndef.h: on a changed buffer the copy reads the records as the buffer
	 * now holds them. The terminating chunk's PAYLOAD_LENGTH (at 23, NDEF
	 * Figure 4) made 1 and 0, so that the copy runs on into what follows
	 * the run, at every offset.
	 */
	for (uint8_t plen = 0U; plen <= 1U; plen++) {
		for (size_t off = 0U; off <= 5U; off++) {
			guarded_chunked_then_a_record(&r);
			GMSG[AT_TERM_PLEN] = plen;
			(void)copy_guarded(&r, GUARDED_AFTER_LEN, off);
		}
	}

	/*
	 * Made 1, and the two octets after the chunk changed so that a TNF
	 * Unknown record of 3 octets, 02 66 77, follows it from 25 to the end:
	 * the copy may give bytes that are no payload.
	 */
	guarded_chunked_then_a_record(&r);
	GMSG[AT_TERM_PLEN] = 1U;
	GMSG[AT_AFTER] = 0x00U;
	GMSG[AT_AFTER + 1U] = 0x03U;
	(void)copy_guarded(&r, GUARDED_AFTER_LEN, 0U);

	/*
	 * Made 0, and a record of TNF Unknown with a TYPE of 4 octets and a
	 * PAYLOAD_LENGTH of 2 put at 24: its TYPE ends at the end of the message
	 * and its payload would be the two guard bytes after it.
	 */
	guarded_chunked_then_a_record(&r);
	GMSG[AT_TERM_PLEN] = 0U;
	GMSG[AT_TERM_DATA] = F_ME | F_SR | DOC_TNF_UNKNOWN;
	GMSG[AT_TERM_DATA + 1U] = 4U;
	GMSG[AT_AFTER] = 2U;
	(void)copy_guarded(&r, GUARDED_AFTER_LEN, 0U);
}

ZTEST(ndef_copy, test_any_change_to_a_chunked_message_stays_inside_both_buffers)
{
	/*
	 * ndef.h: on a changed buffer the copy reads only inside the message and
	 * writes only inside buf, and returns 0 or -EINVAL. Every octet of the
	 * message, set to each of a few values and to itself with each flag bit
	 * flipped (NDEF Figure 3), at offsets 0, 2 and 5.
	 */
	static const uint8_t values[] = {0x00, 0x01, 0x02, 0x06, 0x7F, 0x80, 0xFE, 0xFF};
	static const uint8_t flips[] = {F_MB, F_ME, F_CF, F_SR, F_IL, 0x07};
	struct nfcs_ndef_record r;

	for (size_t at = 0U; at < GUARDED_MSG_LEN; at++) {
		for (size_t k = 0U; k < ARRAY_SIZE(values) + ARRAY_SIZE(flips); k++) {
			for (size_t off = 0U; off <= 5U; off += (off == 0U) ? 2U : 3U) {
				guarded_chunked(&r);
				GMSG[at] = k < ARRAY_SIZE(values)
						   ? values[k]
						   : (uint8_t)(GMSG[at] ^
							       flips[k - ARRAY_SIZE(values)]);
				(void)copy_guarded(&r, GUARDED_MSG_LEN, off);
			}
		}
	}
}

ZTEST(ndef_copy, test_a_plain_payload_on_a_changed_buffer_stays_inside_both_buffers)
{
	struct nfcs_ndef_record r;

	/*
	 * ndef.h: the same for a payload in one piece, with its PAYLOAD_LENGTH
	 * (at 2, NDEF Figure 4) made larger than the message and a payload octet
	 * changed, at every offset.
	 */
	for (size_t off = 0U; off <= 3U; off++) {
		memset(g, TEST_GUARD_BYTE, sizeof(g));
		ndef_raw_init(&w, GMSG, 64U);
		(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
				      (const uint8_t[]){1, 2, 3}, 3U);
		zassert_equal(w.len, 6U);
		zassert_equal(walk(GMSG, w.len, &r, 1U), 1U);
		GMSG[2] = 0xFF;
		GMSG[4] = 0x22;
		(void)copy_guarded(&r, 6U, off);
	}
}

ZTEST_SUITE(ndef_copy, NULL, NULL, before, NULL, NULL);
