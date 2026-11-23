/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.3.1, 2.3.3, 3.1,
 *          3.2 to 3.2.11, Figures 3 and 4; include/nfc_stack/ndef.h (the contract under test)
 */

/* nfcs_ndef_next(): the records of a message that passed, field by field. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

/* Large enough for a payload with all four PAYLOAD_LENGTH octets not 0 above the lowest. */
#define BIG_PAYLOAD 0x00010203U

static uint8_t m[BIG_PAYLOAD + 64U];
static struct ndef_raw w;

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(m, 0, 4096U);
	ndef_raw_init(&w, m, sizeof(m));
}

static void check_rec(const struct nfcs_ndef_record *r, uint8_t tnf, size_t type_at,
		      size_t type_len, size_t id_at, size_t id_len, size_t payload_at,
		      size_t payload_len, size_t chunks, size_t offset)
{
	zassert_equal(r->tnf, tnf, "tnf %d", r->tnf);
	zassert_equal(r->type_len, type_len, "type_len %u", r->type_len);
	zassert_equal_ptr(r->type, type_len > 0U ? &m[type_at] : NULL, "type");
	zassert_equal(r->id_len, id_len, "id_len %u", r->id_len);
	zassert_equal_ptr(r->id, id_len > 0U ? &m[id_at] : NULL, "id");
	zassert_equal(r->payload_len, payload_len, "payload_len %zu", r->payload_len);
	zassert_equal_ptr(r->payload, (payload_len > 0U && chunks == 1U) ? &m[payload_at] : NULL,
			  "payload");
	zassert_equal(r->chunks, chunks, "chunks %zu", r->chunks);
	zassert_equal(r->offset, offset, "offset %zu", r->offset);
}

ZTEST(ndef_walk, test_the_empty_record_has_null_pointers_and_zero_lengths)
{
	struct nfcs_ndef_record r;

	/* ndef.h: D0 00 00 gives TNF 0, all pointers NULL, lengths 0, chunks 1, offset 0. */
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_EMPTY, 0U, 0U, 0U, 0U, 0U, 0U, 1U, 0U);
}

ZTEST(ndef_walk, test_the_normal_layout_vector)
{
	struct nfcs_ndef_record r;

	/* C1 01 00 00 00 01 61 00. NDEF Figure 3: TYPE at 6, PAYLOAD at 7. */
	(void)ndef_raw_record(&w, F_MB | F_ME | DOC_TNF_WKT, "a", NULL, (const uint8_t[]){0x00},
			      1U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_WKT, 6U, 1U, 0U, 0U, 7U, 1U, 1U, 0U);
}

ZTEST(ndef_walk, test_fields_are_found_in_the_order_of_figure_3)
{
	struct nfcs_ndef_record r[2];

	/* NDEF Figure 4 then Figure 3, each with IL: TYPE, ID, PAYLOAD after ID_LENGTH. */
	(void)ndef_raw_record(&w, F_MB | F_SR | F_IL | DOC_TNF_MEDIA, "a/b", "id",
			      (const uint8_t[]){1, 2, 3}, 3U);
	(void)ndef_raw_record(&w, F_ME | F_IL | DOC_TNF_URI, "u:v", "xyz", (const uint8_t[]){4, 5},
			      2U);
	zassert_equal(walk(m, w.len, r, 2U), 2U);
	/* Record 0: 4 header octets, TYPE at 4, ID at 7, PAYLOAD at 9; 12 octets. */
	check_rec(&r[0], DOC_TNF_MEDIA, 4U, 3U, 7U, 2U, 9U, 3U, 1U, 0U);
	/* Record 1 at 12: 7 header octets, TYPE at 19, ID at 22, PAYLOAD at 25. */
	check_rec(&r[1], DOC_TNF_URI, 19U, 3U, 22U, 3U, 25U, 2U, 1U, 12U);
}

ZTEST(ndef_walk, test_il_with_id_length_zero_gives_a_null_id)
{
	struct nfcs_ndef_record r;

	/* ndef.h: id is NULL also when IL is set with an ID_LENGTH of 0. */
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "",
			      (const uint8_t[]){7}, 1U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_UNKNOWN, 0U, 0U, 0U, 0U, 4U, 1U, 1U, 0U);
}

ZTEST(ndef_walk, test_the_chunked_vector_is_one_record)
{
	struct nfcs_ndef_record r;

	/* ndef.h, NDEF 2.3.3: TNF 2 "a/b", payload_len 5, chunks 3, payload NULL. */
	ndef_vecs[3].build(&w);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_MEDIA, 3U, 3U, 0U, 0U, 0U, 5U, 3U, 0U);
}

ZTEST(ndef_walk, test_a_chunked_payload_keeps_type_and_id_of_the_initial_chunk)
{
	struct nfcs_ndef_record r[3];

	/* A record, then a chunked payload with an ID, then a record. NDEF 2.3.3. */
	(void)ndef_raw_record(&w, F_MB | F_SR | DOC_TNF_WKT, "T", NULL, (const uint8_t[]){1}, 1U);
	(void)ndef_raw_record(&w, F_CF | F_IL | DOC_TNF_EXT, "a:b", "k", (const uint8_t[]){2, 3},
			      2U);
	(void)ndef_raw_record(&w, F_CF | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(&w, DOC_TNF_UNCHANGED, NULL, NULL, (const uint8_t[]){4, 5, 6}, 3U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNKNOWN, NULL, NULL, (const uint8_t[]){8},
			      1U);
	zassert_false(w.overflow);
	zassert_equal(walk(m, w.len, r, 3U), 3U);
	/* Record 0: 5 octets. */
	check_rec(&r[0], DOC_TNF_WKT, 3U, 1U, 0U, 0U, 4U, 1U, 1U, 0U);
	/* Chunks at 5 (7 + 3 + 1 + 2 = 13 octets), 18 (3), 21 (6 + 3): one record of 5 octets. */
	check_rec(&r[1], DOC_TNF_EXT, 12U, 3U, 15U, 1U, 0U, 5U, 3U, 5U);
	/* The record after the terminating chunk, at 30. */
	check_rec(&r[2], DOC_TNF_UNKNOWN, 0U, 0U, 0U, 0U, 33U, 1U, 1U, 30U);
}

ZTEST(ndef_walk, test_a_chunked_payload_with_one_non_empty_chunk_has_a_null_payload)
{
	struct nfcs_ndef_record r;

	/* ndef.h: payload is NULL whenever chunks is above 1. */
	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL,
			      (const uint8_t[]){1, 2}, 2U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_UNKNOWN, 0U, 0U, 0U, 0U, 0U, 2U, 2U, 0U);
}

ZTEST(ndef_walk, test_zero_length_chunks_give_length_zero_and_their_count)
{
	struct nfcs_ndef_record r;

	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_CF | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_MEDIA, 3U, 3U, 0U, 0U, 0U, 0U, 3U, 0U);
}

ZTEST(ndef_walk, test_reserved_tnf_is_given_as_it_is)
{
	struct nfcs_ndef_record r;

	/* ndef.h, struct nfcs_ndef_record, CHOSEN: TNF 07h is given with its TYPE as it is. */
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_RESERVED, "zz", NULL, NULL, 0U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_RESERVED, 3U, 2U, 0U, 0U, 0U, 0U, 1U, 0U);
}

ZTEST(ndef_walk, test_all_four_payload_length_octets_are_read)
{
	struct nfcs_ndef_record r;

	/* NDEF 3.2.9, 3.1: 32 bits, most significant octet first: 00 01 02 03. */
	(void)ndef_raw_header(&w, F_MB | F_ME | DOC_TNF_UNKNOWN, 0U, BIG_PAYLOAD, 0U);
	ndef_raw_fill(&w, 0x42, BIG_PAYLOAD);
	zassert_false(w.overflow);
	zassert_mem_equal(&m[2], ((const uint8_t[]){0x00, 0x01, 0x02, 0x03}), 4U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	check_rec(&r, DOC_TNF_UNKNOWN, 0U, 0U, 0U, 0U, 6U, BIG_PAYLOAD, 1U, 0U);
}

ZTEST(ndef_walk, test_the_short_layout_with_255_and_the_normal_with_256)
{
	struct nfcs_ndef_record r[2];

	/* NDEF 3.2.4, 4.3: SR with 255 octets; normal layout with 256. */
	(void)ndef_raw_header(&w, F_MB | F_SR | DOC_TNF_UNKNOWN, 0U, 255U, 0U);
	ndef_raw_fill(&w, 1, 255U);
	(void)ndef_raw_header(&w, F_ME | DOC_TNF_UNKNOWN, 0U, 256U, 0U);
	ndef_raw_fill(&w, 2, 256U);
	zassert_equal(walk(m, w.len, r, 2U), 2U);
	check_rec(&r[0], DOC_TNF_UNKNOWN, 0U, 0U, 0U, 0U, 3U, 255U, 1U, 0U);
	check_rec(&r[1], DOC_TNF_UNKNOWN, 0U, 0U, 0U, 0U, 264U, 256U, 1U, 258U);
}

ZTEST(ndef_walk, test_false_at_the_end_and_after_it_with_the_record_unchanged)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record r;
	struct nfcs_ndef_record sentinel;

	(void)ndef_raw_record(&w, F_MB | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	zassert_ok(nfcs_ndef_iter_init(&it, m, w.len, NULL));
	zassert_true(nfcs_ndef_next(&it, &r));
	zassert_equal(r.offset, 0U);
	zassert_true(nfcs_ndef_next(&it, &r));
	zassert_equal(r.offset, 3U);

	/* ndef.h: rec unchanged when false is returned; false again after the end. */
	memset(&r, TEST_SENTINEL, sizeof(r));
	memcpy(&sentinel, &r, sizeof(r));
	for (int i = 0; i < 3; i++) {
		zassert_false(nfcs_ndef_next(&it, &r));
		zassert_mem_equal(&r, &sentinel, sizeof(r));
	}
}

ZTEST(ndef_walk, test_null_arguments_give_false)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record r;

	/* ndef.h: false when it or rec is NULL. */
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	zassert_ok(nfcs_ndef_iter_init(&it, m, w.len, NULL));
	zassert_false(nfcs_ndef_next(NULL, &r));
	zassert_false(nfcs_ndef_next(&it, NULL));
}

ZTEST(ndef_walk, test_an_iterator_left_by_einval_is_empty)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record r;

	/* ndef.h: -EINVAL with it not NULL leaves an empty walk. */
	memset(&it, TEST_SENTINEL, sizeof(it));
	zassert_equal(nfcs_ndef_iter_init(&it, NULL, 0U, NULL), -EINVAL);
	zassert_false(nfcs_ndef_next(&it, &r));
}

ZTEST(ndef_walk, test_two_walks_over_one_message_are_independent)
{
	struct nfcs_ndef_iter a;
	struct nfcs_ndef_iter b;
	struct nfcs_ndef_record ra;
	struct nfcs_ndef_record rb;

	/* ndef.h: the codec keeps no state; each walk is its iterator. */
	for (int i = 0; i < 3; i++) {
		(void)ndef_raw_record(
			&w, (i == 0 ? F_MB : 0U) | (i == 2 ? F_ME : 0U) | F_SR | DOC_TNF_EMPTY,
			NULL, NULL, NULL, 0U);
	}
	zassert_ok(nfcs_ndef_iter_init(&a, m, w.len, NULL));
	zassert_true(nfcs_ndef_next(&a, &ra));
	zassert_true(nfcs_ndef_next(&a, &ra));
	zassert_ok(nfcs_ndef_iter_init(&b, m, w.len, NULL));
	zassert_true(nfcs_ndef_next(&b, &rb));
	zassert_equal(rb.offset, 0U);
	zassert_true(nfcs_ndef_next(&a, &ra));
	zassert_equal(ra.offset, 6U);
	zassert_false(nfcs_ndef_next(&a, &ra));
	zassert_true(nfcs_ndef_next(&b, &rb));
	zassert_equal(rb.offset, 3U);
}

ZTEST(ndef_walk, test_records_of_the_third_builder_vector)
{
	struct nfcs_ndef_record r[2];

	/* NDEF Figure 4: record 1 at 29 with TYPE at 33, ID at 46, PAYLOAD at 47. */
	ndef_build_vecs[2].build(&w);
	zassert_equal(walk(m, w.len, r, 2U), 2U);
	check_rec(&r[0], DOC_TNF_MEDIA, 3U, 10U, 0U, 0U, 13U, 16U, 1U, 0U);
	check_rec(&r[1], DOC_TNF_EXT, 33U, 13U, 46U, 1U, 47U, 3U, 1U, 29U);
}

/* --- A buffer changed after the check (ndef.h, nfcs_ndef_next()). --------------------------- */

#define GUARD 8U

/* The message, with guard bytes before and after it. */
static uint8_t g[GUARD + 64U + GUARD];
#define GMSG (&g[GUARD])

static struct nfcs_ndef_iter git;

/*
 * Write @p build's message between guard bytes, set a walk up on it, and
 * return its length. The guard bytes read as a record (D0 is TNF Empty with
 * MB, ME and SR) or a payload if the walk ran past the message.
 */
static size_t guarded(void (*build)(struct ndef_raw *gw))
{
	struct ndef_raw gw;

	memset(g, TEST_GUARD_BYTE, sizeof(g));
	ndef_raw_init(&gw, GMSG, 64U);
	build(&gw);
	zassert_false(gw.overflow);
	zassert_ok(nfcs_ndef_iter_init(&git, GMSG, gw.len, NULL));
	return gw.len;
}

/* Two plain records: 95 00 02 01 02 at 0, then 41 01 00 00 00 01 54 03 at 5 (normal layout). */
static void two_plain(struct ndef_raw *gw)
{
	(void)ndef_raw_record(gw, F_MB | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){0x01, 0x02}, 2U);
	(void)ndef_raw_record(gw, F_ME | DOC_TNF_WKT, "T", NULL, (const uint8_t[]){0x03}, 1U);
}

/*
 * A chunked payload of 21 octets: the initial chunk at 0 (4 + 3 + 1 + 1), the
 * middle chunk at 9 in the normal layout (6 + 1, PAYLOAD_LENGTH at 11 to 14),
 * the terminating chunk at 16 (3 + 2, PAYLOAD_LENGTH at 18).
 */
static void chunked(struct ndef_raw *gw)
{
	(void)ndef_raw_record(gw, F_MB | F_CF | F_SR | F_IL | DOC_TNF_MEDIA, "a/b", "k",
			      (const uint8_t[]){0x11}, 1U);
	(void)ndef_raw_record(gw, F_CF | DOC_TNF_UNCHANGED, NULL, NULL, (const uint8_t[]){0x22},
			      1U);
	(void)ndef_raw_record(gw, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL,
			      (const uint8_t[]){0x33, 0x44}, 2U);
}

/* The chunked payload, then the two plain records with MB and ME cleared and set again. */
static void chunked_then_plain(struct ndef_raw *gw)
{
	(void)ndef_raw_record(gw, F_MB | F_CF | F_SR | F_IL | DOC_TNF_MEDIA, "a/b", "k",
			      (const uint8_t[]){0x11}, 1U);
	(void)ndef_raw_record(gw, F_CF | DOC_TNF_UNCHANGED, NULL, NULL, (const uint8_t[]){0x22},
			      1U);
	(void)ndef_raw_record(gw, F_SR | DOC_TNF_UNCHANGED, NULL, NULL,
			      (const uint8_t[]){0x33, 0x44}, 2U);
	(void)ndef_raw_record(gw, F_SR | DOC_TNF_UNKNOWN, NULL, NULL, (const uint8_t[]){0x01, 0x02},
			      2U);
	(void)ndef_raw_record(gw, F_ME | DOC_TNF_WKT, "T", NULL, (const uint8_t[]){0x03}, 1U);
}

/* Check that next gives false and leaves @p what's record untouched. */
static void next_is_false(const char *what)
{
	struct nfcs_ndef_record r;
	struct nfcs_ndef_record sentinel;

	memset(&r, TEST_SENTINEL, sizeof(r));
	memcpy(&sentinel, &r, sizeof(r));
	zassert_false(nfcs_ndef_next(&git, &r), "%s: a record was given", what);
	zassert_mem_equal(&r, &sentinel, sizeof(r), "%s: rec changed", what);
}

ZTEST(ndef_walk, test_a_record_made_longer_than_the_message_ends_the_walk)
{
	/*
	 * ndef.h, nfcs_ndef_next(): false when the next record runs past the end
	 * of the message (13 octets). The short PAYLOAD_LENGTH of the first
	 * record (at 2, NDEF Figure 4) made 11 (one past the end) and 255; the 4
	 * octets of the second (at 7, NDEF 3.2.9, 3.1) made 2 (one past) and
	 * values for which its payload position 12 plus the length is 2^32 or
	 * near it.
	 */
	static const uint8_t first[] = {11U, 255U};
	static const uint32_t second[] = {2U,          0x80000000U, 0xFFFFFFF3U,
					  0xFFFFFFF4U, 0xFFFFFFF5U, 0xFFFFFFFFU};
	struct nfcs_ndef_record r;

	for (size_t i = 0U; i < ARRAY_SIZE(first); i++) {
		zassert_equal(guarded(two_plain), 13U);
		GMSG[2] = first[i];
		next_is_false("first record");
	}
	for (size_t i = 0U; i < ARRAY_SIZE(second); i++) {
		(void)guarded(two_plain);
		zassert_true(nfcs_ndef_next(&git, &r));
		zassert_equal(r.offset, 0U);
		sys_put_be32(second[i], &GMSG[7]);
		next_is_false("second record");
	}
}

ZTEST(ndef_walk, test_a_chunk_made_longer_or_a_chunk_run_left_open_ends_the_walk)
{
	/*
	 * ndef.h, nfcs_ndef_next(): false when a chunk of the next record runs
	 * past the end of the message. The middle chunk's PAYLOAD_LENGTH (at 11)
	 * made 2 (a chunk is then read from 17, and runs past), 10000h and
	 * FFFFFFFFh; the terminating chunk's (at 18) made 3 (one past); or CF set
	 * and ME cleared on the terminating chunk (at 16), so that a chunk would
	 * follow the end (NDEF 2.3.3, 3.2.2, 3.2.3).
	 */
	static const uint32_t middle[] = {2U, 0x00010000U, 0xFFFFFFFFU};

	for (size_t i = 0U; i < ARRAY_SIZE(middle); i++) {
		zassert_equal(guarded(chunked), 21U);
		sys_put_be32(middle[i], &GMSG[11]);
		next_is_false("middle chunk");
	}
	(void)guarded(chunked);
	GMSG[18] = 3U;
	next_is_false("terminating chunk");
	(void)guarded(chunked);
	GMSG[16] = (uint8_t)((GMSG[16] | F_CF) & ~F_ME);
	next_is_false("CF on the terminating chunk");
}

/* What ndef.h promises of a record given on a changed buffer: all of it lies in the message. */
static void inside(const struct nfcs_ndef_record *r, size_t len, size_t at, uint8_t v)
{
	const uint8_t *end = GMSG + len;

	zassert_true(r->offset < len, "at %zu = %02x: offset %zu", at, v, r->offset);
	zassert_true(r->type == NULL || (r->type >= GMSG && r->type_len <= (size_t)(end - r->type)),
		     "at %zu = %02x: type outside", at, v);
	zassert_true(r->id == NULL || (r->id >= GMSG && r->id_len <= (size_t)(end - r->id)),
		     "at %zu = %02x: id outside", at, v);
	zassert_true(r->payload == NULL ||
			     (r->payload >= GMSG && r->payload_len <= (size_t)(end - r->payload)),
		     "at %zu = %02x: payload outside", at, v);
}

ZTEST(ndef_walk, test_any_change_to_a_message_keeps_the_walk_inside_it)
{
	/*
	 * ndef.h, nfcs_ndef_next(): on a changed buffer the walk reads only
	 * inside the message. Each octet of a chunked payload followed by two
	 * plain records, set to each of a few values and to itself with each flag
	 * bit flipped (NDEF Figure 3), after the check: every record given lies
	 * in the message, at a rising offset, and the walk ends in at most one
	 * record per 3 octets (the smallest record, NDEF Figure 4).
	 */
	static const uint8_t values[] = {0x00, 0x01, 0x02, 0x06, 0x7F, 0x80, 0xFE, 0xFF};
	static const uint8_t flips[] = {F_MB, F_ME, F_CF, F_SR, F_IL, 0x07};
	const size_t len = guarded(chunked_then_plain);

	zassert_equal(len, 34U);
	for (size_t at = 0U; at < len; at++) {
		for (size_t k = 0U; k < ARRAY_SIZE(values) + ARRAY_SIZE(flips); k++) {
			struct nfcs_ndef_record r;
			size_t n = 0U;
			size_t last = 0U;
			uint8_t v;

			(void)guarded(chunked_then_plain);
			v = k < ARRAY_SIZE(values)
				    ? values[k]
				    : (uint8_t)(GMSG[at] ^ flips[k - ARRAY_SIZE(values)]);
			GMSG[at] = v;
			while (nfcs_ndef_next(&git, &r)) {
				inside(&r, len, at, v);
				zassert_true(n == 0U || r.offset > last, "at %zu = %02x: offset",
					     at, v);
				last = r.offset;
				n++;
				zassert_true(n <= len / 3U, "at %zu = %02x: %zu records", at, v, n);
			}
		}
	}
}

ZTEST_SUITE(ndef_walk, NULL, NULL, before, NULL, NULL);
