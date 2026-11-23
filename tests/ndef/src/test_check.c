/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.2, 2.3.1, 2.3.3,
 *          2.4.1, 3.2 to 3.2.11, 4.3, Figures 3 and 4, Table 1, Test Requirements 1 and 2;
 *          include/nfc_stack/ndef.h (the contract under test)
 */

/* nfcs_ndef_iter_init(): arguments, every fault, the order of the checks, offsets and indices. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

static uint8_t m[TEST_BUF];
static struct ndef_raw w;

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(m, 0, sizeof(m));
	ndef_raw_init(&w, m, sizeof(m));
}

/* A record of the given flags with no TYPE, ID or payload. */
static size_t bare(uint8_t flags)
{
	return ndef_raw_record(&w, flags, NULL, (flags & F_IL) != 0U ? "" : NULL, NULL, 0U);
}

static void fault_here(enum nfcs_ndef_fault fault, size_t offset, size_t record, const char *what)
{
	zassert_false(w.overflow, "%s: the writer overflowed", what);
	expect_fault(m, w.len, fault, offset, record, what);
}

static void pass_here(size_t records, const char *what)
{
	zassert_false(w.overflow, "%s: the writer overflowed", what);
	expect_pass(m, w.len, records, what);
}

/* --- The parser vectors (common.c). ------------------------------------------------------- */

ZTEST(ndef_check, test_every_parser_vector)
{
	/* common.c cites each vector's section; each fault also has its own test below. */
	for (size_t i = 0U; i < ndef_vec_count; i++) {
		const struct ndef_vec *v = &ndef_vecs[i];

		before(NULL);
		v->build(&w);
		if (v->ret == 0) {
			pass_here(v->record, v->name);
		} else {
			fault_here(v->fault, v->offset, v->record, v->name);
		}
	}
}

/* --- Arguments. ---------------------------------------------------------------------------- */

ZTEST(ndef_check, test_null_iterator_is_einval)
{
	/* ndef.h: -EINVAL when it is NULL. */
	bare(F_MB | F_ME | F_SR);
	zassert_equal(nfcs_ndef_iter_init(NULL, m, w.len, NULL), -EINVAL);
}

ZTEST(ndef_check, test_null_message_is_einval_and_leaves_an_empty_walk)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record rec;
	struct nfcs_ndef_error err;

	/* Set the iterator up on a good message first, so that "empty" is the call's doing. */
	bare(F_MB | F_ME | F_SR);
	zassert_ok(nfcs_ndef_iter_init(&it, m, w.len, NULL));

	/* ndef.h: msg NULL is -EINVAL, it set up as an empty walk, err not written. */
	memset(&err, TEST_SENTINEL, sizeof(err));
	zassert_equal(nfcs_ndef_iter_init(&it, NULL, 3U, &err), -EINVAL);
	zassert_false(nfcs_ndef_next(&it, &rec));
	for (size_t i = 0U; i < sizeof(err); i++) {
		zassert_equal(((uint8_t *)&err)[i], TEST_SENTINEL, "err written at %zu", i);
	}
}

ZTEST(ndef_check, test_null_message_of_length_zero_is_einval_not_truncated)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_error err;

	/* ndef.h: the NULL check is an argument check; -EPROTO is for a message. */
	zassert_equal(nfcs_ndef_iter_init(&it, NULL, 0U, &err), -EINVAL);
}

ZTEST(ndef_check, test_error_may_be_null)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record rec;

	/* ndef.h: err may be NULL; the code is still -EPROTO and the walk empty. */
	bare(F_SR);
	zassert_equal(nfcs_ndef_iter_init(&it, m, w.len, NULL), -EPROTO);
	zassert_false(nfcs_ndef_next(&it, &rec));
}

ZTEST(ndef_check, test_error_is_not_written_when_the_message_passes)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_error err;

	/* ndef.h: err is written on -EPROTO only. */
	bare(F_MB | F_ME | F_SR);
	memset(&err, TEST_SENTINEL, sizeof(err));
	zassert_ok(nfcs_ndef_iter_init(&it, m, w.len, &err));
	for (size_t i = 0U; i < sizeof(err); i++) {
		zassert_equal(((uint8_t *)&err)[i], TEST_SENTINEL, "err written at %zu", i);
	}
}

ZTEST(ndef_check, test_a_refused_message_empties_a_walk_that_was_set_up)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record rec;
	static const uint8_t good[] = {0xD0, 0x00, 0x00};

	/* ndef.h: on -EPROTO it is set up as an empty walk, whatever it held. */
	zassert_ok(nfcs_ndef_iter_init(&it, good, sizeof(good), NULL));
	bare(F_SR);
	zassert_equal(nfcs_ndef_iter_init(&it, m, w.len, NULL), -EPROTO);
	zassert_false(nfcs_ndef_next(&it, &rec));
}

/* --- TRUNCATED (NDEF 3.2, Figures 3 and 4; 2.3.1). ----------------------------------------- */

ZTEST(ndef_check, test_truncated_in_every_field_of_the_header)
{
	/* NDEF Figure 4: flags, TYPE_LENGTH, 1 length octet, ID_LENGTH with IL. */
	static const uint8_t short_il[] = {0xD9, 0x01, 0x00, 0x00, 0x61};
	/* NDEF Figure 3: flags, TYPE_LENGTH, 4 length octets, ID_LENGTH with IL. */
	static const uint8_t normal_il[] = {0xC9, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61};

	/* Every cut: in the header, or right after it with the TYPE missing. */
	for (size_t k = 0U; k < sizeof(short_il); k++) {
		expect_fault(short_il, k, NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "short header cut");
	}
	for (size_t k = 0U; k < sizeof(normal_il); k++) {
		expect_fault(normal_il, k, NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "normal header cut");
	}
	/* The whole of each passes (TNF 1 with TYPE "a"). */
	expect_pass(short_il, sizeof(short_il), 1U, "short with IL");
	expect_pass(normal_il, sizeof(normal_il), 1U, "normal with IL");
}

ZTEST(ndef_check, test_truncated_type)
{
	/* NDEF 3.2.7: TYPE_LENGTH 2, one octet of TYPE. */
	(void)ndef_raw_header(&w, F_MB | F_ME | F_SR | DOC_TNF_WKT, 2U, 0U, 0U);
	ndef_raw_bytes(&w, "a", 1U);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "type");
}

ZTEST(ndef_check, test_truncated_id)
{
	/* NDEF 3.2.8: ID_LENGTH 2, one octet of ID. */
	(void)ndef_raw_header(&w, F_MB | F_ME | F_SR | F_IL | DOC_TNF_WKT, 1U, 0U, 2U);
	ndef_raw_bytes(&w, "ab", 2U);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "id");
}

ZTEST(ndef_check, test_truncated_payload_one_octet_short_and_exact_and_one_over)
{
	/* NDEF 3.2.9: PAYLOAD_LENGTH 300 in the normal layout. */
	(void)ndef_raw_header(&w, F_MB | F_ME | DOC_TNF_UNKNOWN, 0U, 300U, 0U);
	ndef_raw_fill(&w, 0x77, 299U);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "one short");
	ndef_raw_fill(&w, 0x77, 1U);
	pass_here(1U, "exact");
	ndef_raw_fill(&w, 0x77, 1U);
	/* ndef.h, CHOSEN: a byte after the record with ME is TRAILING at the message length. */
	fault_here(NFCS_NDEF_FAULT_TRAILING, DOC_HDR_NORMAL + 300U, 1U, "one over");
}

ZTEST(ndef_check, test_truncated_in_a_later_record_reports_that_record)
{
	/* A good first record, then a second whose payload runs past (NDEF 3.2.9). */
	bare(F_MB | F_SR);
	(void)ndef_raw_header(&w, F_ME | F_SR | DOC_TNF_UNKNOWN, 0U, 5U, 0U);
	ndef_raw_fill(&w, 0x01, 4U);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 3U, 1U, "second record");
}

ZTEST(ndef_check, test_truncated_when_no_record_has_me)
{
	/* NDEF 2.3.1: the last record has ME set. ndef.h: offset is the message length. */
	bare(F_MB | F_SR);
	bare(F_SR);
	bare(F_SR);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 9U, 3U, "three records, no ME");
}

ZTEST(ndef_check, test_truncated_when_a_chunked_payload_is_not_finished)
{
	/* NDEF 2.3.3: the terminating chunk has CF clear; here the message ends before it. */
	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){1}, 1U);
	(void)ndef_raw_record(&w, F_CF | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, (const uint8_t[]){2},
			      1U);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 8U, 2U, "open chunk");
}

ZTEST(ndef_check, test_every_cut_of_a_mixed_message_is_truncated_at_its_record)
{
	static uint8_t payload[300];
	size_t start[6];
	size_t n = 0U;
	size_t i = 0U;

	/*
	 * Records of every layout: normal with IL and an ID; an initial chunk;
	 * a normal middle chunk of 300 octets; a terminating chunk; a record with
	 * IL and ID_LENGTH 0; a normal record with ME. NDEF 3.2, 2.3.3, 3.2.8.
	 */
	memset(payload, 0x3C, sizeof(payload));
	start[n++] = ndef_raw_record(&w, F_MB | F_IL | DOC_TNF_MEDIA, "t/x", "i", payload, 2U);
	start[n++] = ndef_raw_record(&w, F_CF | F_SR | DOC_TNF_EXT, "a.b:c", NULL, payload, 1U);
	start[n++] = ndef_raw_record(&w, F_CF | DOC_TNF_UNCHANGED, NULL, NULL, payload, 300U);
	start[n++] = ndef_raw_record(&w, F_SR | DOC_TNF_UNCHANGED, NULL, NULL, payload, 2U);
	start[n++] = ndef_raw_record(&w, F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "", payload, 1U);
	start[n++] = ndef_raw_record(&w, F_ME | DOC_TNF_WKT, "T", NULL, payload, 3U);
	zassert_false(w.overflow);
	expect_pass(m, w.len, 4U, "whole");

	/* ndef.h: a cut inside record i, or right before it, is TRUNCATED at its start. */
	for (size_t k = 0U; k < w.len; k++) {
		while (i + 1U < n && start[i + 1U] <= k) {
			i++;
		}
		expect_fault(m, k, NFCS_NDEF_FAULT_TRUNCATED, start[i], i, "cut");
	}
}

/*
 * PAYLOAD_LENGTH near 2^32 in a short buffer. mps2/an385 (Cortex-M3) is a 32-bit build, so
 * an implementation that adds lengths to a position wraps around. Each one is
 * TRUNCATED at the record, and nothing after it is read.
 */
ZTEST(ndef_check, test_truncated_with_payload_lengths_that_wrap_32_bits)
{
	static const uint32_t lens[] = {
		0xFFFFFFFFU, 0xFFFFFFFEU, 0xFFFFFFFDU,
		0xFFFFFFFCU, 0xFFFFFFFBU, 0xFFFFFFFAU, /* 6 + n is 2^32 */
		0xFFFFFFF9U, 0xFFFFFFF0U, 0x80000000U,
		0x7FFFFFFFU, 0x00010000U, 0x0000000DU, /* one more than the 12 octets that follow */
	};

	for (size_t i = 0U; i < ARRAY_SIZE(lens); i++) {
		before(NULL);
		(void)ndef_raw_header(&w, F_MB | F_ME | DOC_TNF_UNKNOWN, 0U, lens[i], 0U);
		/* 12 octets that read as records if the position went back or wrapped. */
		bare(F_SR);
		bare(F_SR);
		bare(F_SR);
		bare(F_ME | F_SR);
		zassert_equal(w.len, DOC_HDR_NORMAL + 12U);
		fault_here(NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "first record");
	}
}

ZTEST(ndef_check, test_truncated_with_wrapping_lengths_in_a_later_record)
{
	/* After a 3-octet record, 3 + 6 + n is 2^32 for n = FFFFFFF7h. */
	static const uint32_t lens[] = {0xFFFFFFFFU, 0xFFFFFFF8U, 0xFFFFFFF7U, 0xFFFFFFF6U};

	for (size_t i = 0U; i < ARRAY_SIZE(lens); i++) {
		before(NULL);
		bare(F_MB | F_SR);
		(void)ndef_raw_header(&w, F_ME | DOC_TNF_UNKNOWN, 0U, lens[i], 0U);
		ndef_raw_fill(&w, 0x00, 8U);
		fault_here(NFCS_NDEF_FAULT_TRUNCATED, 3U, 1U, "second record");
	}
}

ZTEST(ndef_check, test_truncated_with_wrapping_lengths_after_a_full_type_and_id)
{
	/* 7 header octets + 255 TYPE + 255 ID + n is 2^32 for n = FFFFFDFBh. NDEF 4.3. */
	static const uint32_t lens[] = {0xFFFFFFFFU, 0xFFFFFDFCU, 0xFFFFFDFBU, 0xFFFFFDFAU};

	for (size_t i = 0U; i < ARRAY_SIZE(lens); i++) {
		before(NULL);
		(void)ndef_raw_header(&w, F_MB | F_ME | F_IL | DOC_TNF_MEDIA, 255U, lens[i], 255U);
		ndef_raw_fill(&w, 'x', 255U);
		ndef_raw_fill(&w, 'y', 255U);
		ndef_raw_fill(&w, 0xD0, 16U);
		fault_here(NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "full type and id");
	}
}

/* --- NO_MB (NDEF 2.3.1, 3.2.1). ------------------------------------------------------------ */

ZTEST(ndef_check, test_no_mb_on_the_first_record)
{
	bare(F_ME | F_SR);
	fault_here(NFCS_NDEF_FAULT_NO_MB, 0U, 0U, "ME only");
	before(NULL);
	(void)ndef_raw_record(&w, F_ME | DOC_TNF_WKT, "T", NULL, (const uint8_t[]){1}, 1U);
	fault_here(NFCS_NDEF_FAULT_NO_MB, 0U, 0U, "normal layout");
}

/* --- MB_INSIDE (NDEF 2.3.1). --------------------------------------------------------------- */

ZTEST(ndef_check, test_mb_inside_on_the_third_record)
{
	bare(F_MB | F_SR);
	bare(F_SR);
	bare(F_MB | F_ME | F_SR);
	fault_here(NFCS_NDEF_FAULT_MB_INSIDE, 6U, 2U, "third");
}

ZTEST(ndef_check, test_mb_inside_on_a_chunk)
{
	/* NDEF 2.3.1: MB on the first record only, so on a later one, chunk or not. */
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	bare(F_MB | F_ME | F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_MB_INSIDE, 3U, 1U, "terminating chunk");
}

/* --- CHUNK_NOT_UNCHANGED (NDEF 2.3.3, 3.2.6). ---------------------------------------------- */

ZTEST(ndef_check, test_chunk_not_unchanged_for_every_other_tnf)
{
	static const uint8_t tnfs[] = {DOC_TNF_EMPTY, DOC_TNF_WKT,     DOC_TNF_MEDIA,   DOC_TNF_URI,
				       DOC_TNF_EXT,   DOC_TNF_UNKNOWN, DOC_TNF_RESERVED};

	for (size_t i = 0U; i < ARRAY_SIZE(tnfs); i++) {
		before(NULL);
		bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
		bare(F_ME | F_SR | tnfs[i]);
		fault_here(NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED, 3U, 1U, "after initial chunk");
	}
}

ZTEST(ndef_check, test_chunk_not_unchanged_after_a_middle_chunk)
{
	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN, NULL, NULL,
			      (const uint8_t[]){1}, 1U);
	(void)ndef_raw_record(&w, F_CF | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, (const uint8_t[]){2},
			      1U);
	bare(F_ME | F_SR | DOC_TNF_UNKNOWN);
	fault_here(NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED, 8U, 2U, "after middle chunk");
}

ZTEST(ndef_check, test_chunk_not_unchanged_for_a_second_initial_chunk)
{
	/*
	 * ndef.h, NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED: in a chunk any TNF but 06h
	 * is the fault, so a second initial chunk cannot start inside the first
	 * (NDEF 2.3.3: a middle chunk has TNF 06h).
	 */
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	bare(F_CF | F_SR | DOC_TNF_UNKNOWN);
	bare(F_ME | F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED, 3U, 1U, "nested initial chunk");
}

/* --- CHUNK_ID (NDEF 2.3.3, 3.2.11). -------------------------------------------------------- */

ZTEST(ndef_check, test_chunk_id_on_a_middle_and_a_terminating_chunk)
{
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	(void)ndef_raw_record(&w, F_CF | F_SR | F_IL | DOC_TNF_UNCHANGED, NULL, "x", NULL, 0U);
	bare(F_ME | F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_CHUNK_ID, 3U, 1U, "middle with an ID");

	before(NULL);
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	bare(F_CF | F_SR | DOC_TNF_UNCHANGED);
	(void)ndef_raw_record(&w, F_ME | F_IL | DOC_TNF_UNCHANGED, NULL, "xy", NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_CHUNK_ID, 6U, 2U, "terminating, normal layout, with an ID");
}

/* --- UNCHANGED_OUTSIDE_CHUNK (NDEF 3.2.6). ------------------------------------------------- */

ZTEST(ndef_check, test_unchanged_after_a_plain_record_and_after_a_finished_chunk)
{
	(void)ndef_raw_record(&w, F_MB | F_SR | DOC_TNF_WKT, "a", NULL, NULL, 0U);
	bare(F_ME | F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK, 4U, 1U, "after a plain record");

	before(NULL);
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	bare(F_SR | DOC_TNF_UNCHANGED);
	bare(F_ME | F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK, 6U, 2U, "after the terminating chunk");
}

/* --- EMPTY_NOT_EMPTY (NDEF 3.2.6, Test Requirements 2). ------------------------------------ */

ZTEST(ndef_check, test_empty_with_a_type_an_id_or_a_payload)
{
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, "a", NULL, NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 0U, 0U, "type");

	before(NULL);
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | F_IL | DOC_TNF_EMPTY, NULL, "a", NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 0U, 0U, "id");

	before(NULL);
	(void)ndef_raw_record(&w, F_MB | F_ME | DOC_TNF_EMPTY, NULL, NULL, (const uint8_t[]){1},
			      1U);
	fault_here(NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 0U, 0U, "payload, normal layout");

	before(NULL);
	bare(F_MB | F_SR | DOC_TNF_WKT);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, (const uint8_t[]){1},
			      1U);
	fault_here(NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 3U, 1U, "second record");
}

ZTEST(ndef_check, test_empty_with_il_and_id_length_zero_passes)
{
	/* ndef.h: IL set with an ID_LENGTH of 0 is accepted (NDEF 3.2.8). */
	bare(F_MB | F_ME | F_SR | F_IL | DOC_TNF_EMPTY);
	pass_here(1U, "D8 00 00 00");
}

ZTEST(ndef_check, test_empty_with_cf_is_chosen_to_be_a_fault)
{
	/* ndef.h, NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, CHOSEN: TNF Empty with CF set, chunks or not. */
	bare(F_MB | F_CF | F_SR | DOC_TNF_EMPTY);
	bare(F_CF | F_SR | DOC_TNF_UNCHANGED);
	bare(F_ME | F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 0U, 0U, "empty initial chunk");
}

/* --- TYPE_NOT_ALLOWED (NDEF 3.2.6). -------------------------------------------------------- */

ZTEST(ndef_check, test_type_on_unknown_and_on_unchanged)
{
	(void)ndef_raw_header(&w, F_MB | F_ME | F_SR | DOC_TNF_UNKNOWN, 255U, 0U, 0U);
	ndef_raw_fill(&w, 'a', 255U);
	fault_here(NFCS_NDEF_FAULT_TYPE_NOT_ALLOWED, 0U, 0U, "unknown, 255");

	before(NULL);
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNCHANGED, "a", NULL, NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_TYPE_NOT_ALLOWED, 3U, 1U, "unchanged");
}

/* --- CHUNK_ME (NDEF 2.3.3). ---------------------------------------------------------------- */

ZTEST(ndef_check, test_cf_and_me_on_a_middle_chunk)
{
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	bare(F_ME | F_CF | F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_CHUNK_ME, 3U, 1U, "middle with ME");
}

/* --- TRAILING (ndef.h, NFCS_NDEF_FAULT_TRAILING, CHOSEN). ---------------------------------- */

ZTEST(ndef_check, test_trailing_a_whole_record_after_me)
{
	/* Bytes after ME are TRAILING, even when they read as a record (not MB_INSIDE). */
	bare(F_MB | F_ME | F_SR);
	bare(F_MB | F_ME | F_SR);
	fault_here(NFCS_NDEF_FAULT_TRAILING, 3U, 1U, "a second message");
}

ZTEST(ndef_check, test_trailing_offset_is_the_length_that_passes)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_error err;

	/* ndef.h, NFCS_NDEF_FAULT_TRAILING: checking again with err.offset as the length passes. */
	(void)ndef_raw_record(&w, F_MB | F_SR | DOC_TNF_WKT, "T", NULL, (const uint8_t[]){1, 2},
			      2U);
	(void)ndef_raw_record(&w, F_ME | DOC_TNF_UNKNOWN, NULL, NULL, (const uint8_t[]){3}, 1U);
	ndef_raw_fill(&w, 0x00, 40U);
	zassert_equal(nfcs_ndef_iter_init(&it, m, w.len, &err), -EPROTO);
	zassert_equal(err.fault, NFCS_NDEF_FAULT_TRAILING);
	zassert_equal(err.offset, 6U + 7U);
	zassert_equal(err.record, 2U);
	expect_pass(m, err.offset, 2U, "again with the offset");
}

/* --- The order of the checks (ndef.h, enum nfcs_ndef_fault). ------------------------------- */

ZTEST(ndef_check, test_a_record_is_read_whole_before_its_fields_are_checked)
{
	/* No MB, and the payload runs past: TRUNCATED first. */
	(void)ndef_raw_header(&w, F_SR | DOC_TNF_UNCHANGED, 0U, 5U, 0U);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "no MB, cut");
	/* Unchanged outside a chunk with a TYPE that runs past: TRUNCATED. */
	before(NULL);
	(void)ndef_raw_header(&w, F_MB | F_ME | F_SR | DOC_TNF_UNCHANGED, 1U, 0U, 0U);
	fault_here(NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U, "unchanged, cut");
}

ZTEST(ndef_check, test_no_mb_comes_before_every_later_fault)
{
	/* TNF Unchanged, a TYPE, CF and ME: NO_MB. */
	(void)ndef_raw_record(&w, F_ME | F_CF | F_SR | DOC_TNF_UNCHANGED, "a", NULL, NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_NO_MB, 0U, 0U, "no MB, unchanged");
	before(NULL);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, (const uint8_t[]){1},
			      1U);
	fault_here(NFCS_NDEF_FAULT_NO_MB, 0U, 0U, "no MB, empty with a payload");
}

ZTEST(ndef_check, test_mb_inside_comes_before_the_chunk_faults)
{
	/* In a chunk, MB, a TNF other than Unchanged and IL: MB_INSIDE. */
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | F_IL | DOC_TNF_WKT, "a", "x", NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_MB_INSIDE, 3U, 1U, "MB in a chunk");
}

ZTEST(ndef_check, test_chunk_not_unchanged_comes_before_chunk_id)
{
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	(void)ndef_raw_record(&w, F_ME | F_SR | F_IL | DOC_TNF_WKT, "a", "x", NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED, 3U, 1U, "WKT with ID in a chunk");
	/* An Empty with a payload in a chunk: not Unchanged first. */
	before(NULL);
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, (const uint8_t[]){1},
			      1U);
	fault_here(NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED, 3U, 1U, "Empty with payload in a chunk");
}

ZTEST(ndef_check, test_chunk_id_comes_before_type_not_allowed_and_chunk_me)
{
	bare(F_MB | F_CF | F_SR | DOC_TNF_UNKNOWN);
	(void)ndef_raw_record(&w, F_ME | F_CF | F_SR | F_IL | DOC_TNF_UNCHANGED, "a", "x", NULL,
			      0U);
	fault_here(NFCS_NDEF_FAULT_CHUNK_ID, 3U, 1U, "unchanged with type, ID, CF and ME");
}

ZTEST(ndef_check, test_unchanged_outside_comes_before_type_not_allowed_and_chunk_me)
{
	(void)ndef_raw_record(&w, F_MB | F_ME | F_CF | F_SR | DOC_TNF_UNCHANGED, "a", NULL, NULL,
			      0U);
	fault_here(NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK, 0U, 0U, "unchanged with type, CF, ME");
}

ZTEST(ndef_check, test_empty_not_empty_comes_before_chunk_me)
{
	bare(F_MB | F_ME | F_CF | F_SR | DOC_TNF_EMPTY);
	fault_here(NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 0U, 0U, "empty with CF and ME");
}

ZTEST(ndef_check, test_type_not_allowed_comes_before_chunk_me)
{
	(void)ndef_raw_record(&w, F_MB | F_ME | F_CF | F_SR | DOC_TNF_UNKNOWN, "a", NULL, NULL, 0U);
	fault_here(NFCS_NDEF_FAULT_TYPE_NOT_ALLOWED, 0U, 0U, "unknown with type, CF and ME");
}

ZTEST(ndef_check, test_chunk_me_comes_before_trailing)
{
	bare(F_MB | F_ME | F_CF | F_SR | DOC_TNF_UNKNOWN);
	ndef_raw_fill(&w, 0x00, 3U);
	fault_here(NFCS_NDEF_FAULT_CHUNK_ME, 0U, 0U, "CF and ME, then bytes");
}

ZTEST(ndef_check, test_the_first_record_at_fault_is_reported)
{
	/* Records are checked from the first byte on: record 1 here, not record 2. */
	bare(F_MB | F_SR);
	bare(F_SR | DOC_TNF_UNCHANGED);
	bare(F_MB | F_ME | F_SR);
	fault_here(NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK, 3U, 1U, "two faults");
}

ZTEST(ndef_check, test_a_fault_of_the_last_record_comes_before_the_missing_me)
{
	/* The message ends after record 1 with ME clear, but record 1 itself is at fault. */
	bare(F_MB | F_SR);
	bare(F_SR | DOC_TNF_UNCHANGED);
	fault_here(NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK, 3U, 1U, "unchanged, then the end");
}

/* --- What passes. -------------------------------------------------------------------------- */

ZTEST(ndef_check, test_mixed_layouts_and_every_tnf_up_to_unknown_pass)
{
	/* NDEF 3.2.4: parsers accept both layouts, mixed in one message. */
	(void)ndef_raw_record(&w, F_MB | F_SR | DOC_TNF_WKT, "T", NULL, (const uint8_t[]){1}, 1U);
	(void)ndef_raw_record(&w, DOC_TNF_MEDIA, "a/b", NULL, (const uint8_t[]){2}, 1U);
	(void)ndef_raw_record(&w, F_SR | F_IL | DOC_TNF_URI, "u:x", "i", NULL, 0U);
	(void)ndef_raw_record(&w, F_IL | DOC_TNF_EXT, "a:b", "j", NULL, 0U);
	(void)ndef_raw_record(&w, F_SR | DOC_TNF_UNKNOWN, NULL, NULL, (const uint8_t[]){3}, 1U);
	bare(F_ME | F_SR | DOC_TNF_EMPTY);
	pass_here(6U, "mixed");
}

ZTEST(ndef_check, test_normal_layout_with_a_short_payload_passes)
{
	/* NDEF 4.3: a message is not refused for its SR flag alone. */
	for (uint32_t n = 0U; n <= 2U; n++) {
		before(NULL);
		(void)ndef_raw_record(&w, F_MB | F_ME | DOC_TNF_UNKNOWN, NULL, NULL,
				      (const uint8_t[]){1, 2}, n);
		pass_here(1U, "normal, short payload");
	}
}

ZTEST(ndef_check, test_fields_at_their_largest_pass)
{
	static uint8_t payload[DOC_FIELD_MAX];

	/* NDEF 4.3: TYPE 255, ID 255 and a short payload of 255 are well formed. */
	memset(payload, 0xEE, sizeof(payload));
	(void)ndef_raw_header(&w, F_MB | F_ME | F_SR | F_IL | DOC_TNF_MEDIA, 255U, 255U, 255U);
	ndef_raw_fill(&w, 'x', 255U);
	ndef_raw_fill(&w, 'y', 255U);
	ndef_raw_bytes(&w, payload, sizeof(payload));
	pass_here(1U, "255, 255, 255");
}

ZTEST(ndef_check, test_reserved_tnf_with_a_type_passes)
{
	/* ndef.h, nfcs_ndef_iter_init(), CHOSEN: TNF 07h passes, with its TYPE (NDEF 3.2.6). */
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | F_IL | DOC_TNF_RESERVED, "zz", "q",
			      (const uint8_t[]){9}, 1U);
	pass_here(1U, "TNF 7 with type, id, payload");
}

ZTEST(ndef_check, test_reserved_and_unknown_initial_chunks_pass)
{
	/*
	 * ndef.h, nfcs_ndef_iter_init(), CHOSEN: an initial chunk of TNF 05h
	 * passes (NDEF 2.3.3, 3.2.6), and so does one of 07h (TNF 07h passes).
	 */
	bare(F_MB | F_CF | F_SR | DOC_TNF_RESERVED);
	bare(F_SR | DOC_TNF_UNCHANGED);
	bare(F_CF | F_SR | DOC_TNF_UNKNOWN);
	bare(F_ME | F_SR | DOC_TNF_UNCHANGED);
	pass_here(2U, "two chunked payloads");
}

ZTEST(ndef_check, test_zero_length_chunks_pass)
{
	/* NDEF 2.4.1: zero is a valid payload length, chunks included. */
	bare(F_MB | F_CF | F_SR | DOC_TNF_MEDIA);
	bare(F_CF | DOC_TNF_UNCHANGED);
	bare(F_CF | F_SR | DOC_TNF_UNCHANGED);
	bare(F_ME | DOC_TNF_UNCHANGED);
	pass_here(1U, "four empty chunks");
}

ZTEST(ndef_check, test_type_contents_are_not_checked)
{
	/* ndef.h, file comment: the check does not look at the bytes of a TYPE (NDEF 2.2). */
	bare(F_MB | F_SR | DOC_TNF_WKT);
	(void)ndef_raw_record(&w, F_SR | DOC_TNF_WKT, "%%", NULL, NULL, 0U);
	(void)ndef_raw_record(&w, F_SR | DOC_TNF_EXT, "nocolon", NULL, NULL, 0U);
	(void)ndef_raw_header(&w, F_ME | F_SR | DOC_TNF_EXT, 3U, 0U, 0U);
	ndef_raw_bytes(&w, (const uint8_t[]){0x00, 0x7F, 0xFF}, 3U);
	pass_here(4U, "names outside RTD 3");
}

ZTEST(ndef_check, test_duplicate_ids_are_not_looked_for)
{
	/* ndef.h, CHOSEN: NDEF 3.2.11 leaves uniqueness to the generator. */
	(void)ndef_raw_record(&w, F_MB | F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "same", NULL, 0U);
	(void)ndef_raw_record(&w, F_ME | F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "same", NULL, 0U);
	pass_here(2U, "two IDs alike");
}

ZTEST(ndef_check, test_a_shorter_length_than_the_buffer_passes)
{
	/* Only len bytes are the message: the bytes after it are not read. */
	bare(F_MB | F_ME | F_SR);
	ndef_raw_fill(&w, 0xFF, 5U);
	expect_pass(m, 3U, 1U, "first 3 of 8");
}

ZTEST_SUITE(ndef_check, NULL, NULL, before, NULL, NULL);
