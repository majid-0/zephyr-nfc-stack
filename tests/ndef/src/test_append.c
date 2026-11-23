/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.2, 2.3.1, 2.3.3,
 *          3.1, 3.2 to 3.2.11, 4.3, Figures 3 and 4, Table 1, Test Requirements 1 and 2; NFC Forum
 *          RTD 1.0 (NFCForum-TS-RTD_1.0, 2006-07-24) sections 2.1, 2.2, 3, 3.1;
 *          include/nfc_stack/ndef.h (the contract under test)
 */

/* nfcs_ndef_append(): every return code, the order of its checks, and the bytes it writes. */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

static uint8_t buf[TEST_BUF];
static uint8_t want[TEST_BUF];
static uint8_t snap[TEST_BUF];
static uint8_t payload[300];
static char longer[DOC_FIELD_MAX + 2U];

static const struct nfcs_ndef_new_record empty_rec = {.tnf = NFCS_NDEF_TNF_EMPTY};

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(buf, TEST_SENTINEL, sizeof(buf));
	memset(want, TEST_SENTINEL, sizeof(want));
	for (size_t i = 0U; i < sizeof(payload); i++) {
		payload[i] = (uint8_t)(i * 7U + 1U);
	}
}

static bool has_id(const struct nfcs_ndef_new_record *r)
{
	return r->id != NULL && r->id[0] != '\0';
}

/*
 * The message ndef.h says nfcs_ndef_append() gives for recs[0..n-1], written
 * with the raw writer: MB on the first, ME on the last, CF clear, SR when the
 * payload has at most 255 octets, IL when there is an ID. Returns its length;
 * the offset of each record goes to starts[] when it is not NULL.
 */
static size_t expected(uint8_t *out, const struct nfcs_ndef_new_record *recs, size_t n,
		       size_t *starts)
{
	struct ndef_raw w;

	ndef_raw_init(&w, out, TEST_BUF);
	for (size_t i = 0U; i < n; i++) {
		const struct nfcs_ndef_new_record *r = &recs[i];
		uint8_t flags = (uint8_t)r->tnf;
		size_t at;

		flags |= (i == 0U) ? F_MB : 0U;
		flags |= (i + 1U == n) ? F_ME : 0U;
		flags |= (r->payload_len <= DOC_FIELD_MAX) ? F_SR : 0U;
		flags |= has_id(r) ? F_IL : 0U;
		at = ndef_raw_record(&w, flags, r->type, r->id, r->payload, r->payload_len);
		if (starts != NULL) {
			starts[i] = at;
		}
	}
	zassert_false(w.overflow);
	return w.len;
}

/* Call append and check that it failed with @p ret and changed neither buf nor *len. */
static void refused(int ret, size_t cap, size_t len0, const struct nfcs_ndef_new_record *rec,
		    const char *what)
{
	size_t len = len0;
	int got;

	memcpy(snap, buf, sizeof(buf));
	got = nfcs_ndef_append(buf, cap, &len, rec);
	zassert_equal(got, ret, "%s: returned %d, not %d", what, got, ret);
	zassert_equal(len, len0, "%s: *len changed to %zu", what, len);
	zassert_mem_equal(buf, snap, sizeof(buf), "%s: buf changed", what);
}

/* Append to an empty buffer of @p cap bytes and compare with what expected() gives. */
static void appended_alone(const struct nfcs_ndef_new_record *rec, size_t cap, const char *what)
{
	size_t len = 0U;
	size_t n = expected(want, rec, 1U, NULL);
	int ret = nfcs_ndef_append(buf, cap, &len, rec);

	zassert_equal(ret, 0, "%s: returned %d", what, ret);
	zassert_equal(len, n, "%s: %zu octets, not %zu", what, len, n);
	zassert_mem_equal(buf, want, n, "%s: bytes differ", what);
	if (cap < sizeof(buf)) {
		zassert_equal(buf[cap], TEST_SENTINEL, "%s: wrote past cap", what);
	}
}

/* --- The builder vectors (common.c). ------------------------------------------------------ */

ZTEST(ndef_append, test_one_empty_record)
{
	size_t len = 0U;

	/* ndef.h: MB, ME and SR set, TNF Empty (NDEF 2.3.1, 3.2.6): D0 00 00. */
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &empty_rec));
	zassert_equal(len, ndef_build_vecs[0].len);
	zassert_mem_equal(buf, ndef_build_vecs[0].bytes, len);
	zassert_equal(buf[len], TEST_SENTINEL);
}

ZTEST(ndef_append, test_two_empty_records)
{
	size_t len = 0U;

	/* ndef.h: a second Empty gives 90 00 00 50 00 00 (ME moves, NDEF 2.3.1). */
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &empty_rec));
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &empty_rec));
	zassert_equal(len, ndef_build_vecs[1].len);
	zassert_mem_equal(buf, ndef_build_vecs[1].bytes, len);
	zassert_equal(buf[len], TEST_SENTINEL);
}

ZTEST(ndef_append, test_a_media_record_and_an_external_record_with_an_id)
{
	const struct nfcs_ndef_new_record recs[] = {
		{.tnf = NFCS_NDEF_TNF_MEDIA,
		 .type = "text/plain",
		 .payload = two_text,
		 .payload_len = sizeof(two_text)},
		{.tnf = NFCS_NDEF_TNF_EXTERNAL,
		 .type = "example.com:f",
		 .id = "b",
		 .payload = two_blob,
		 .payload_len = sizeof(two_blob)},
	};
	static uint8_t out[64];
	size_t len = 0U;

	/* ndef.h: the 50 bytes of the third builder vector, in a buffer of 64. */
	for (size_t i = 0U; i < ARRAY_SIZE(recs); i++) {
		zassert_ok(nfcs_ndef_append(out, sizeof(out), &len, &recs[i]));
	}
	zassert_equal(len, 50U);
	zassert_mem_equal(out, ndef_build_vecs[2].bytes, 50U);
}

/* --- Layout of what is written (NDEF 3.2, Figures 3 and 4; ndef.h). ------------------------ */

ZTEST(ndef_append, test_payload_of_255_uses_the_short_layout_and_256_the_normal)
{
	static const uint8_t head255[] = {0xD5, 0x00, 0xFF};
	static const uint8_t head256[] = {0xC5, 0x00, 0x00, 0x00, 0x01, 0x00};
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .payload = payload};
	size_t len = 0U;

	/* ndef.h, CHOSEN: SR when the payload has at most 255 octets. NDEF 3.2.9: MSB first. */
	rec.payload_len = 255U;
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &rec));
	zassert_equal(len, sizeof(head255) + 255U);
	zassert_mem_equal(buf, head255, sizeof(head255));
	zassert_mem_equal(&buf[sizeof(head255)], payload, 255U);

	before(NULL);
	len = 0U;
	rec.payload_len = 256U;
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &rec));
	zassert_equal(len, sizeof(head256) + 256U);
	zassert_mem_equal(buf, head256, sizeof(head256));
	zassert_mem_equal(&buf[sizeof(head256)], payload, 256U);
	zassert_equal(buf[len], TEST_SENTINEL);
}

ZTEST(ndef_append, test_payload_lengths_around_the_layout_boundary_with_type_and_id)
{
	static const size_t lens[] = {0U, 1U, 254U, 255U, 256U, 257U, 300U};
	struct nfcs_ndef_new_record rec = {
		.tnf = NFCS_NDEF_TNF_MEDIA, .type = "a/b", .id = "i", .payload = payload};

	for (size_t i = 0U; i < ARRAY_SIZE(lens); i++) {
		before(NULL);
		rec.payload_len = lens[i];
		appended_alone(&rec, sizeof(buf), "length");
		/* Flags: MB, ME, SR or not, IL, TNF 2; nothing else. */
		zassert_equal(buf[0],
			      F_MB | F_ME | F_IL | DOC_TNF_MEDIA | (lens[i] <= 255U ? F_SR : 0U),
			      "payload %zu: flags %02x", lens[i], buf[0]);
	}
}

ZTEST(ndef_append, test_il_only_with_an_id_of_one_octet_or_more)
{
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_UNKNOWN};
	size_t len;

	/* ndef.h, CHOSEN: IL only with an ID; NULL and "" mean none. */
	len = 0U;
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &rec));
	zassert_equal(len, 3U);
	zassert_mem_equal(buf, ((const uint8_t[]){0xD5, 0x00, 0x00}), 3U);

	rec.id = "";
	len = 0U;
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &rec));
	zassert_equal(len, 3U);
	zassert_mem_equal(buf, ((const uint8_t[]){0xD5, 0x00, 0x00}), 3U);

	rec.id = "x";
	len = 0U;
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &rec));
	zassert_equal(len, 5U);
	zassert_mem_equal(buf, ((const uint8_t[]){0xDD, 0x00, 0x00, 0x01, 0x78}), 5U);
}

ZTEST(ndef_append, test_type_and_id_of_255_octets)
{
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_MEDIA, .type = longer};

	/* NDEF 4.3: TYPE and ID of 255 octets are well formed. */
	memset(longer, 't', sizeof(longer));
	longer[DOC_FIELD_MAX] = '\0';
	appended_alone(&rec, sizeof(buf), "type 255");
	zassert_equal(buf[1], 255U);

	before(NULL);
	rec.type = "a/b";
	rec.id = longer;
	appended_alone(&rec, sizeof(buf), "id 255");
	zassert_equal(buf[3], 255U);
}

ZTEST(ndef_append, test_flags_of_first_middle_and_last_after_each_call)
{
	const struct nfcs_ndef_new_record recs[] = {
		{.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
		 .type = "T",
		 .payload = payload,
		 .payload_len = 3},
		{.tnf = NFCS_NDEF_TNF_MEDIA, .type = "a/b", .payload = payload, .payload_len = 256},
		{.tnf = NFCS_NDEF_TNF_EXTERNAL, .type = "a:b", .id = "c"},
		{.tnf = NFCS_NDEF_TNF_EMPTY},
	};
	size_t starts[ARRAY_SIZE(recs)];
	size_t len = 0U;

	/* NDEF 2.3.1: MB on the first, ME on the last; ndef.h: CF clear, ME moves. */
	for (size_t k = 0U; k < ARRAY_SIZE(recs); k++) {
		size_t n;

		zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &recs[k]), "call %zu", k);
		n = expected(want, recs, k + 1U, starts);
		zassert_equal(len, n, "call %zu: %zu octets, not %zu", k, len, n);
		zassert_mem_equal(buf, want, n, "call %zu", k);
		for (size_t i = 0U; i <= k; i++) {
			uint8_t f = buf[starts[i]];

			zassert_equal((f & F_MB) != 0U, i == 0U, "call %zu, record %zu: MB", k, i);
			zassert_equal((f & F_ME) != 0U, i == k, "call %zu, record %zu: ME", k, i);
			zassert_equal(f & F_CF, 0U, "call %zu, record %zu: CF", k, i);
		}
		zassert_equal(buf[len], TEST_SENTINEL, "call %zu: wrote past the message", k);
	}
}

ZTEST(ndef_append, test_a_built_message_reads_back_through_the_walk)
{
	const struct nfcs_ndef_new_record recs[] = {
		{.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
		 .type = "T",
		 .id = "t1",
		 .payload = payload,
		 .payload_len = 3},
		{.tnf = NFCS_NDEF_TNF_MEDIA,
		 .type = "text/plain",
		 .payload = &payload[3],
		 .payload_len = 256},
		{.tnf = NFCS_NDEF_TNF_EXTERNAL, .type = "example.com:f"},
		{.tnf = NFCS_NDEF_TNF_ABSOLUTE_URI,
		 .type = "u:v",
		 .payload = payload,
		 .payload_len = 1},
		{.tnf = NFCS_NDEF_TNF_UNKNOWN,
		 .id = "u",
		 .payload = &payload[9],
		 .payload_len = 255},
		{.tnf = NFCS_NDEF_TNF_EMPTY},
	};
	struct nfcs_ndef_record r[ARRAY_SIZE(recs) + 1U];
	static uint8_t got[300];
	size_t len = 0U;

	for (size_t i = 0U; i < ARRAY_SIZE(recs); i++) {
		zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &recs[i]), "record %zu", i);
	}
	zassert_equal(walk(buf, len, r, ARRAY_SIZE(r)), ARRAY_SIZE(recs));
	for (size_t i = 0U; i < ARRAY_SIZE(recs); i++) {
		const struct nfcs_ndef_new_record *e = &recs[i];
		size_t tl = e->type != NULL ? strlen(e->type) : 0U;
		size_t il = e->id != NULL ? strlen(e->id) : 0U;
		size_t n = SIZE_MAX;

		zassert_equal(r[i].tnf, e->tnf, "record %zu", i);
		zassert_equal(r[i].type_len, tl, "record %zu", i);
		zassert_true(tl == 0U || memcmp(r[i].type, e->type, tl) == 0, "record %zu", i);
		zassert_equal(r[i].id_len, il, "record %zu", i);
		zassert_true(il == 0U || memcmp(r[i].id, e->id, il) == 0, "record %zu", i);
		zassert_equal(r[i].payload_len, e->payload_len, "record %zu", i);
		zassert_equal(r[i].chunks, 1U, "record %zu", i);
		zassert_ok(nfcs_ndef_payload_copy(&r[i], 0U, got, sizeof(got), &n));
		zassert_equal(n, e->payload_len, "record %zu", i);
		zassert_true(n == 0U || memcmp(got, e->payload, n) == 0, "record %zu", i);
	}
}

ZTEST(ndef_append, test_a_message_with_a_chunked_payload_gets_me_moved)
{
	struct ndef_raw w;
	size_t len;
	size_t last;

	/* ndef.h: an existing message may hold chunks; ME is cleared where it was. */
	ndef_raw_init(&w, buf, sizeof(buf));
	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | F_IL | DOC_TNF_MEDIA, "a/b", "k", payload,
			      1U);
	last = ndef_raw_record(&w, F_ME | DOC_TNF_UNCHANGED, NULL, NULL, payload, 2U);
	len = w.len;
	memcpy(want, buf, len);
	want[last] &= (uint8_t)~F_ME;
	memcpy(&want[len], ((const uint8_t[]){0x50, 0x00, 0x00}), 3U);

	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &empty_rec));
	zassert_equal(len, w.len + 3U);
	zassert_mem_equal(buf, want, len);
}

ZTEST(ndef_append, test_a_message_ending_in_tnf_7_gets_me_moved)
{
	struct ndef_raw w;
	size_t len;

	/*
	 * ndef.h, nfcs_ndef_iter_init(): TNF 07h passes the check, so a message
	 * ending in it can be added to; nfcs_ndef_append(): the record is kept as
	 * it is, only its ME is cleared.
	 */
	ndef_raw_init(&w, buf, sizeof(buf));
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | DOC_TNF_RESERVED, "z", NULL, NULL, 0U);
	len = w.len;
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &empty_rec));
	zassert_equal(len, 7U);
	zassert_mem_equal(buf, ((const uint8_t[]){0x97, 0x01, 0x00, 'z', 0x50, 0x00, 0x00}), 7U);
}

ZTEST(ndef_append, test_records_already_in_the_message_are_kept_as_they_are)
{
	const struct nfcs_ndef_new_record add = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = "new"};
	struct ndef_raw w;
	size_t len;
	size_t last;

	/*
	 * ndef.h, nfcs_ndef_append(): a duplicate ID or a TYPE that is not a name
	 * of RTD 3 already in the message stays; the record is added after it and
	 * only the ME of the last record changes. Both pass the check (ndef.h:
	 * duplicate IDs are not looked for; NDEF 2.2: TYPE is not looked into).
	 */
	ndef_raw_init(&w, buf, sizeof(buf));
	(void)ndef_raw_record(&w, F_MB | F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "d", NULL, 0U);
	(void)ndef_raw_record(&w, F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "d", NULL, 0U);
	(void)ndef_raw_record(&w, F_SR | DOC_TNF_WKT, "-a%", NULL, NULL, 0U);
	last = ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_EXT, "urn:nfc:ext:nocolon", NULL, NULL,
			       0U);
	zassert_false(w.overflow);
	len = w.len;
	memcpy(want, buf, len);
	want[last] &= (uint8_t)~F_ME;
	memcpy(&want[len], ((const uint8_t[]){0x5D, 0x00, 0x00, 0x03, 'n', 'e', 'w'}), 7U);

	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &add));
	zassert_equal(len, w.len + 7U);
	zassert_mem_equal(buf, want, len);
	zassert_equal(buf[len], TEST_SENTINEL);
}

ZTEST(ndef_append, test_len_says_where_the_message_ends)
{
	size_t len = 3U;

	/* ndef.h: the record goes after buf[0 .. *len - 1], over whatever follows. */
	memcpy(buf, ((const uint8_t[]){0xD0, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}), 7U);
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &empty_rec));
	zassert_equal(len, 6U);
	zassert_mem_equal(buf, ndef_build_vecs[1].bytes, 6U);
	zassert_equal(buf[6], 0xFF);
}

ZTEST(ndef_append, test_payload_may_be_null_with_length_zero)
{
	const struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_WELL_KNOWN, .type = "T"};

	appended_alone(&rec, sizeof(buf), "no payload");
	zassert_equal(buf[0], F_MB | F_ME | F_SR | DOC_TNF_WKT);
}

/* --- Check 1: -EINVAL for the arguments. --------------------------------------------------- */

ZTEST(ndef_append, test_null_buffer_length_or_record)
{
	size_t len = 0U;

	zassert_equal(nfcs_ndef_append(NULL, 16U, &len, &empty_rec), -EINVAL);
	zassert_equal(len, 0U);
	refused(-EINVAL, 16U, 0U, NULL, "rec NULL");
	memcpy(snap, buf, sizeof(buf));
	zassert_equal(nfcs_ndef_append(buf, 16U, NULL, &empty_rec), -EINVAL);
	zassert_mem_equal(buf, snap, sizeof(buf));
}

ZTEST(ndef_append, test_len_above_cap)
{
	memcpy(buf, ndef_build_vecs[0].bytes, 3U);
	refused(-EINVAL, 2U, 3U, &empty_rec, "3 in 2");
	refused(-EINVAL, 0U, 1U, &empty_rec, "1 in 0");
}

ZTEST(ndef_append, test_null_payload_with_a_length)
{
	const struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .payload_len = 1U};

	refused(-EINVAL, sizeof(buf), 0U, &rec, "NULL payload of 1");
}

ZTEST(ndef_append, test_payload_length_of_2_32_minus_1_is_no_argument_fault)
{
	const uint8_t tiny[1] = {0};
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .payload = tiny};

	/*
	 * ndef.h: payload_len has 32 bits, the range of PAYLOAD_LENGTH (NDEF
	 * 3.2.9), so no length breaks check 1. 2^32 - 1 does not fit: -EMSGSIZE.
	 */
	rec.payload_len = UINT32_MAX;
	refused(-EMSGSIZE, sizeof(buf), 0U, &rec, "2^32 - 1");
}

ZTEST(ndef_append, test_type_and_id_of_256_octets)
{
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_MEDIA, .type = longer};

	/* NDEF 4.3: at most 255. TNF 2 so that the length is the only rule broken. */
	memset(longer, 't', sizeof(longer));
	longer[DOC_FIELD_MAX + 1U] = '\0';
	refused(-EINVAL, sizeof(buf), 0U, &rec, "type 256");
	rec.type = "a/b";
	rec.id = longer;
	refused(-EINVAL, sizeof(buf), 0U, &rec, "id 256");
}

/* --- Check 2: -EINVAL for a rule of the TNF (NDEF 3.2.6, RTD 3). --------------------------- */

ZTEST(ndef_append, test_tnf_unchanged_and_reserved_are_refused)
{
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_UNCHANGED};

	refused(-EINVAL, sizeof(buf), 0U, &rec, "TNF 6");
	rec.tnf = NFCS_NDEF_TNF_RESERVED;
	refused(-EINVAL, sizeof(buf), 0U, &rec, "TNF 7");
	rec.type = "a";
	refused(-EINVAL, sizeof(buf), 0U, &rec, "TNF 7 with a type");
}

ZTEST(ndef_append, test_tnf_above_7_is_refused)
{
	/*
	 * ndef.h, check 2: TNF 0x07 "or above". The TNF field has 3 bits (NDEF
	 * 3.2.6): masked to them, 8 and 16 would pass as Empty and 9 as
	 * well-known; put into the flags octet as they are, 8 would set IL, 16 SR
	 * and 0x80 MB (NDEF Figure 3).
	 */
	static const unsigned int tnfs[] = {8U, 9U, 15U, 16U, 0x80U, 0xFFU};
	struct nfcs_ndef_new_record rec = {0};

	for (size_t i = 0U; i < ARRAY_SIZE(tnfs); i++) {
		rec.tnf = (enum nfcs_ndef_tnf)tnfs[i];
		rec.type = NULL;
		refused(-EINVAL, sizeof(buf), 0U, &rec, "TNF above 7");
		rec.type = "T";
		refused(-EINVAL, sizeof(buf), 0U, &rec, "TNF above 7 with a type");
	}
}

ZTEST(ndef_append, test_empty_with_a_type_an_id_or_a_payload_is_refused)
{
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_EMPTY, .type = "a"};

	refused(-EINVAL, sizeof(buf), 0U, &rec, "type");
	rec.type = NULL;
	rec.id = "a";
	refused(-EINVAL, sizeof(buf), 0U, &rec, "id");
	rec.id = NULL;
	rec.payload = payload;
	rec.payload_len = 1U;
	refused(-EINVAL, sizeof(buf), 0U, &rec, "payload");
	/* "" means none (ndef.h): an Empty record with "" for both is written. */
	rec.type = "";
	rec.id = "";
	rec.payload_len = 0U;
	appended_alone(&rec, sizeof(buf), "empty strings");
	zassert_mem_equal(buf, ndef_build_vecs[0].bytes, 3U);
}

ZTEST(ndef_append, test_unknown_with_a_type_is_refused)
{
	struct nfcs_ndef_new_record rec = {
		.tnf = NFCS_NDEF_TNF_UNKNOWN, .type = "a", .payload = payload, .payload_len = 2U};

	refused(-EINVAL, sizeof(buf), 0U, &rec, "unknown with type");
	rec.type = "";
	rec.id = "x";
	appended_alone(&rec, sizeof(buf), "unknown with ID and payload");
}

ZTEST(ndef_append, test_well_known_type_must_be_an_rtd_name)
{
	/* ndef.h, check 2: a name of RTD 3 (local or global, 1 or more characters); NULL is none.
	 */
	static const char *const bad[] = {NULL, "", "-a", "a%", "a b", ".a", "a/b"};
	static const char *const good[] = {"T", "Sms", "0", "u", "a:b", "Trip-to-Texas"};
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_WELL_KNOWN};

	for (size_t i = 0U; i < ARRAY_SIZE(bad); i++) {
		rec.type = bad[i];
		refused(-EINVAL, sizeof(buf), 0U, &rec, bad[i] != NULL ? bad[i] : "NULL");
	}
	for (size_t i = 0U; i < ARRAY_SIZE(good); i++) {
		before(NULL);
		rec.type = good[i];
		appended_alone(&rec, sizeof(buf), good[i]);
	}
}

ZTEST(ndef_append, test_external_type_must_be_an_rtd_name)
{
	/* ndef.h, check 2: RTD 3 external-type, dns-part ":" name-part; NULL is none. */
	static const char *const bad[] = {NULL, "", "a", ":b", "a:", "a_b:c", "a:b%", "a b:c"};
	static const char *const good[] = {"example.com:f", "a:b", "a::", "A.b-C:d:e"};
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_EXTERNAL};

	for (size_t i = 0U; i < ARRAY_SIZE(bad); i++) {
		rec.type = bad[i];
		refused(-EINVAL, sizeof(buf), 0U, &rec, bad[i] != NULL ? bad[i] : "NULL");
	}
	for (size_t i = 0U; i < ARRAY_SIZE(good); i++) {
		before(NULL);
		rec.type = good[i];
		appended_alone(&rec, sizeof(buf), good[i]);
	}
}

ZTEST(ndef_append, test_names_with_the_urn_prefix_are_refused)
{
	/*
	 * ndef.h, check 2: a TYPE beginning with "urn:nfc:" in any letter case is
	 * refused (RTD 2.1, 2.2, 3.1: the prefix is never in a record). Each of
	 * these is otherwise a name of RTD 3 of its kind ("urn" is a dns-part, ":"
	 * a WKT-char), so only the prefix rule refuses it.
	 */
	static const char *const wkt[] = {"urn:nfc:wkt:T", "URN:NFC:wkt:T", "uRn:nFc:WKT:Sms",
					  "urn:nfc:", "urn:nfc:x"};
	static const char *const ext[] = {"urn:nfc:ext:example.com:f", "URN:NFC:ext:example.com:f",
					  "Urn:Nfc:EXT:a:b", "urn:nfc:"};
	/* Near misses: the prefix is all of "urn:nfc:". */
	static const char *const wkt_ok[] = {"urn:nfc", "urn:nfcx:T", "urn:nf:wkt:T", "urnx:nfc:T",
					     "aurn:nfc:T"};
	static const char *const ext_ok[] = {"urn:nfc", "urn:nfcx:f", "urn.nfc:ext:f",
					     "a.urn:nfc:f"};
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_WELL_KNOWN};

	for (size_t i = 0U; i < ARRAY_SIZE(wkt); i++) {
		rec.type = wkt[i];
		refused(-EINVAL, sizeof(buf), 0U, &rec, wkt[i]);
	}
	for (size_t i = 0U; i < ARRAY_SIZE(wkt_ok); i++) {
		before(NULL);
		rec.type = wkt_ok[i];
		appended_alone(&rec, sizeof(buf), wkt_ok[i]);
	}
	rec.tnf = NFCS_NDEF_TNF_EXTERNAL;
	for (size_t i = 0U; i < ARRAY_SIZE(ext); i++) {
		rec.type = ext[i];
		refused(-EINVAL, sizeof(buf), 0U, &rec, ext[i]);
	}
	for (size_t i = 0U; i < ARRAY_SIZE(ext_ok); i++) {
		before(NULL);
		rec.type = ext_ok[i];
		appended_alone(&rec, sizeof(buf), ext_ok[i]);
	}
	/* The prefix rule is for TNF 01h and 04h: a media type or URI may begin so. */
	rec.tnf = NFCS_NDEF_TNF_ABSOLUTE_URI;
	rec.type = "urn:nfc:wkt:T";
	before(NULL);
	appended_alone(&rec, sizeof(buf), "absolute URI");
	rec.tnf = NFCS_NDEF_TNF_MEDIA;
	before(NULL);
	appended_alone(&rec, sizeof(buf), "media type");
}

ZTEST(ndef_append, test_media_and_uri_need_a_type)
{
	/* ndef.h, check 2: TNF media or absolute URI with no TYPE (NDEF 3.2.6, 3.2.10). */
	static const char *const none[] = {NULL, ""};
	struct nfcs_ndef_new_record rec = {.payload = payload, .payload_len = 1U};

	for (size_t i = 0U; i < ARRAY_SIZE(none); i++) {
		rec.type = none[i];
		rec.tnf = NFCS_NDEF_TNF_MEDIA;
		refused(-EINVAL, sizeof(buf), 0U, &rec, "media, no type");
		rec.tnf = NFCS_NDEF_TNF_ABSOLUTE_URI;
		refused(-EINVAL, sizeof(buf), 0U, &rec, "uri, no type");
	}
}

ZTEST(ndef_append, test_media_and_uri_types_are_not_checked)
{
	/* ndef.h: the contents of a TYPE for TNF 2 and 3 are not checked (RFC 2046, 3986). */
	static const char *const types[] = {"%", "a b", "-"};
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_MEDIA};

	for (size_t i = 0U; i < ARRAY_SIZE(types); i++) {
		before(NULL);
		rec.tnf = NFCS_NDEF_TNF_MEDIA;
		rec.type = types[i];
		appended_alone(&rec, sizeof(buf), "media");
		before(NULL);
		rec.tnf = NFCS_NDEF_TNF_ABSOLUTE_URI;
		appended_alone(&rec, sizeof(buf), "uri");
	}
}

/* --- Check 3: -EPROTO for the message already there. --------------------------------------- */

ZTEST(ndef_append, test_every_refused_vector_as_existing_message)
{
	/* ndef.h: *len above 0 and buf[0 .. *len - 1] does not pass nfcs_ndef_iter_init(). */
	for (size_t i = 0U; i < ndef_vec_count; i++) {
		const struct ndef_vec *v = &ndef_vecs[i];

		if (v->ret == 0 || v->len == 0U) {
			continue;
		}
		before(NULL);
		memcpy(buf, v->bytes, v->len);
		refused(-EPROTO, sizeof(buf), v->len, &empty_rec, v->name);
	}
}

ZTEST(ndef_append, test_a_len_that_cuts_a_message_is_eproto)
{
	/* Every cut of the third builder vector, its first record alone (29 octets, ME clear) too.
	 */
	memcpy(buf, ndef_build_vecs[2].bytes, 50U);
	for (size_t k = 1U; k < 50U; k++) {
		refused(-EPROTO, sizeof(buf), k, &empty_rec, "cut");
	}
}

/* --- Check 4: -EINVAL for an ID already in the message (NDEF 3.2.11). --------------------- */

ZTEST(ndef_append, test_an_id_already_in_the_message)
{
	struct nfcs_ndef_new_record a = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = "a"};
	struct nfcs_ndef_new_record b = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = "b"};
	struct nfcs_ndef_new_record c = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = "a"};
	size_t len = 0U;

	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &a));
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &b));
	/* Equal to the first record's, not the last's. */
	refused(-EINVAL, sizeof(buf), len, &c, "id a again");
	c.id = "b";
	refused(-EINVAL, sizeof(buf), len, &c, "id b again");
	/*
	 * Octet for octet: other case, a longer one that starts with an ID
	 * already there, and one that is the start of a longer ID already
	 * there ("xy" and "x" after "xyz") are different IDs.
	 */
	c.id = "A";
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
	c.id = "ab";
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
	c.id = "bb";
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
	c.id = "xyz";
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
	c.id = "xy";
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
	c.id = "x";
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
	/* No ID never clashes. */
	c.id = NULL;
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
}

ZTEST(ndef_append, test_an_id_of_a_chunked_payload_or_of_a_raw_message)
{
	struct nfcs_ndef_new_record c = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = "k"};
	struct ndef_raw w;
	size_t len;

	/* The initial chunk carries the ID of the whole payload (NDEF 2.3.3). */
	ndef_raw_init(&w, buf, sizeof(buf));
	(void)ndef_raw_record(&w, F_MB | F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "", NULL, 0U);
	(void)ndef_raw_record(&w, F_CF | F_SR | F_IL | DOC_TNF_MEDIA, "a/b", "k", payload, 1U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, payload, 1U);
	len = w.len;
	refused(-EINVAL, sizeof(buf), len, &c, "id of the chunked payload");
	/* An ID_LENGTH of 0 with IL is no ID: a record without one is added. */
	c.id = "";
	zassert_ok(nfcs_ndef_append(buf, sizeof(buf), &len, &c));
}

/* --- Check 5: -EMSGSIZE. ------------------------------------------------------------------- */

ZTEST(ndef_append, test_exact_fit_and_one_octet_short)
{
	const struct nfcs_ndef_new_record recs[] = {
		{.tnf = NFCS_NDEF_TNF_EMPTY},
		{.tnf = NFCS_NDEF_TNF_MEDIA,
		 .type = "a/b",
		 .id = "i",
		 .payload = payload,
		 .payload_len = 255},
		{.tnf = NFCS_NDEF_TNF_MEDIA,
		 .type = "a/b",
		 .id = "i",
		 .payload = payload,
		 .payload_len = 256},
	};

	for (size_t i = 0U; i < ARRAY_SIZE(recs); i++) {
		size_t n = expected(want, &recs[i], 1U, NULL);

		before(NULL);
		refused(-EMSGSIZE, n - 1U, 0U, &recs[i], "one short");
		refused(-EMSGSIZE, 0U, 0U, &recs[i], "cap 0");
		appended_alone(&recs[i], n, "exact");
	}
}

ZTEST(ndef_append, test_room_after_an_existing_message)
{
	size_t len = 0U;

	/* 3 + 3 octets in 5 and in 6; a full buffer. */
	zassert_ok(nfcs_ndef_append(buf, 3U, &len, &empty_rec));
	refused(-EMSGSIZE, 3U, 3U, &empty_rec, "full buffer");
	refused(-EMSGSIZE, 5U, 3U, &empty_rec, "two short");
	zassert_ok(nfcs_ndef_append(buf, 6U, &len, &empty_rec));
	zassert_equal(len, 6U);
	zassert_mem_equal(buf, ndef_build_vecs[1].bytes, 6U);
}

ZTEST(ndef_append, test_payload_lengths_that_wrap_32_bits_do_not_fit)
{
	const uint8_t tiny[1] = {0};
	struct nfcs_ndef_new_record rec = {
		.tnf = NFCS_NDEF_TNF_MEDIA, .type = "a/b", .payload = tiny};
	size_t len = 0U;

	/*
	 * mps2/an385 (Cortex-M3) is a 32-bit build: 6 + 3 + n wraps at n = 2^32 - 9, and with
	 * an existing message of 3 octets at n = 2^32 - 12. None of these fits.
	 */
	for (uint32_t k = 0U; k < 16U; k++) {
		before(NULL);
		rec.payload_len = UINT32_MAX - k;
		refused(-EMSGSIZE, 64U, 0U, &rec, "alone");
	}
	before(NULL);
	zassert_ok(nfcs_ndef_append(buf, 64U, &len, &empty_rec));
	for (uint32_t k = 0U; k < 16U; k++) {
		rec.payload_len = UINT32_MAX - k;
		refused(-EMSGSIZE, 64U, 3U, &rec, "after a record");
	}
}

/* --- The order of the checks (ndef.h, nfcs_ndef_append()). --------------------------------- */

ZTEST(ndef_append, test_argument_checks_come_before_the_message_check)
{
	const struct nfcs_ndef_new_record null_payload = {.tnf = NFCS_NDEF_TNF_UNKNOWN,
							  .payload_len = 1U};
	struct nfcs_ndef_new_record long_type = {.tnf = NFCS_NDEF_TNF_MEDIA, .type = longer};

	memset(longer, 't', sizeof(longer));
	longer[DOC_FIELD_MAX + 1U] = '\0';
	/* A message that does not pass (TRAILING), then a check-1 fault: -EINVAL. */
	memcpy(buf, ((const uint8_t[]){0xD0, 0x00, 0x00, 0x00}), 4U);
	refused(-EINVAL, 3U, 4U, &empty_rec, "len above cap");
	refused(-EINVAL, sizeof(buf), 4U, &null_payload, "NULL payload");
	refused(-EINVAL, sizeof(buf), 4U, &long_type, "type 256");
}

ZTEST(ndef_append, test_tnf_rules_come_before_the_message_check)
{
	const struct nfcs_ndef_new_record unchanged = {.tnf = NFCS_NDEF_TNF_UNCHANGED};
	const struct nfcs_ndef_new_record bad_wkt = {.tnf = NFCS_NDEF_TNF_WELL_KNOWN, .type = "-"};
	const struct nfcs_ndef_new_record bad_empty = {.tnf = NFCS_NDEF_TNF_EMPTY, .id = "x"};
	const struct nfcs_ndef_new_record prefixed = {.tnf = NFCS_NDEF_TNF_EXTERNAL,
						      .type = "urn:nfc:ext:a:b"};
	const struct nfcs_ndef_new_record no_type = {.tnf = NFCS_NDEF_TNF_MEDIA};
	const struct nfcs_ndef_new_record above = {.tnf = (enum nfcs_ndef_tnf)8U};

	memcpy(buf, ((const uint8_t[]){0x10, 0x00, 0x00}), 3U);
	refused(-EINVAL, sizeof(buf), 3U, &unchanged, "TNF 6, NO_MB message");
	refused(-EINVAL, sizeof(buf), 3U, &bad_wkt, "bad name, NO_MB message");
	refused(-EINVAL, sizeof(buf), 3U, &bad_empty, "Empty with ID, NO_MB message");
	refused(-EINVAL, sizeof(buf), 3U, &prefixed, "urn:nfc: prefix, NO_MB message");
	refused(-EINVAL, sizeof(buf), 3U, &no_type, "media without type, NO_MB message");
	refused(-EINVAL, sizeof(buf), 3U, &above, "TNF 8, NO_MB message");
}

ZTEST(ndef_append, test_message_check_comes_before_ids_and_room)
{
	const struct nfcs_ndef_new_record dup = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = "a"};
	struct ndef_raw w;

	/* A message with ID "a" and a byte after ME: -EPROTO, not -EINVAL or -EMSGSIZE. */
	ndef_raw_init(&w, buf, sizeof(buf));
	(void)ndef_raw_record(&w, F_MB | F_ME | F_SR | F_IL | DOC_TNF_UNKNOWN, NULL, "a", NULL, 0U);
	ndef_raw_fill(&w, 0x00, 1U);
	refused(-EPROTO, sizeof(buf), w.len, &dup, "trailing, duplicate ID");
	refused(-EPROTO, w.len, w.len, &empty_rec, "trailing, no room");
}

ZTEST(ndef_append, test_duplicate_id_comes_before_room)
{
	const struct nfcs_ndef_new_record dup = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = "a"};
	size_t len = 0U;

	zassert_ok(nfcs_ndef_append(buf, 5U, &len, &dup));
	refused(-EINVAL, 5U, len, &dup, "duplicate ID in a full buffer");
}

ZTEST(ndef_append, test_tnf_rules_and_lengths_come_before_room)
{
	const struct nfcs_ndef_new_record bad_empty = {
		.tnf = NFCS_NDEF_TNF_EMPTY, .payload = payload, .payload_len = 1U};
	const struct nfcs_ndef_new_record bad_ext = {.tnf = NFCS_NDEF_TNF_EXTERNAL, .type = "a"};
	struct nfcs_ndef_new_record long_id = {.tnf = NFCS_NDEF_TNF_UNKNOWN, .id = longer};

	memset(longer, 'i', sizeof(longer));
	longer[DOC_FIELD_MAX + 1U] = '\0';
	refused(-EINVAL, 0U, 0U, &bad_empty, "Empty with payload, cap 0");
	refused(-EINVAL, 2U, 0U, &bad_ext, "bad external name, cap 2");
	refused(-EINVAL, 2U, 0U, &long_id, "ID 256, cap 2");
}

ZTEST_SUITE(ndef_append, NULL, NULL, before, NULL, NULL);
