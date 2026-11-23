/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.3.1, 2.3.3, 3.2 to
 *          3.2.11, Figures 3 and 4, Table 1; include/nfc_stack/ndef.h (the contract under test)
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

static const uint8_t a_b[] = {0x61, 0x2F, 0x62}; /* "a/b" */

/*
 * The parser vectors, byte by byte. Flags octet bits from NDEF Figure 3, TNF
 * values from Table 1; the result of each is under enum nfcs_ndef_fault and
 * nfcs_ndef_iter_init() in ndef.h, with the section given at each.
 */
static const uint8_t v_none[1];                      /* NDEF 2.3.1: one record at least */
static const uint8_t v_empty[] = {0xD0, 0x00, 0x00}; /* NDEF 2.3.1, 3.2.6 */
static const uint8_t v_normal[] = {0xC1, 0x01, 0x00, 0x00, 0x00, 0x01, 0x61, 0x00}; /* NDEF 3.2.4 */
/* NDEF 2.3.3: initial chunk "a/b" 11 22, middle chunk 33, terminating chunk 44 55. */
static const uint8_t v_chunked[] = {0xB2, 0x03, 0x02, 0x61, 0x2F, 0x62, 0x11, 0x22, 0x36,
				    0x00, 0x01, 0x33, 0x56, 0x00, 0x02, 0x44, 0x55};
static const uint8_t v_flags_only[] = {0xD0}; /* NDEF 3.2, Figure 4 */
static const uint8_t v_payload_past[] = {0xC1, 0x01, 0x00, 0x00, 0x01, 0x00, 0x61}; /* NDEF 3.2.9 */
static const uint8_t v_no_me[] = {0x90, 0x00, 0x00};                                /* NDEF 2.3.1 */
static const uint8_t v_no_mb[] = {0x10, 0x00, 0x00};                       /* NDEF 2.3.1, 3.2.1 */
static const uint8_t v_mb_inside[] = {0x90, 0x00, 0x00, 0xD0, 0x00, 0x00}; /* NDEF 2.3.1 */
static const uint8_t v_chunk_not_unch[] = {0xB2, 0x03, 0x00, 0x61, 0x2F,   /* NDEF 2.3.3 */
					   0x62, 0x51, 0x01, 0x00, 0x61};
static const uint8_t v_chunk_id[] = {0xB2, 0x03, 0x00, 0x61, 0x2F, /* NDEF 2.3.3, 3.2.11 */
				     0x62, 0x5E, 0x00, 0x00, 0x00};
static const uint8_t v_unch_outside[] = {0xD6, 0x00, 0x00};               /* NDEF 3.2.6 */
static const uint8_t v_empty_payload[] = {0xD0, 0x00, 0x01, 0x00};        /* NDEF 3.2.6 */
static const uint8_t v_empty_cf[] = {0xB0, 0x00, 0x00, 0x56, 0x00, 0x00}; /* ndef.h, CHOSEN */
static const uint8_t v_unknown_type[] = {0xD5, 0x01, 0x00, 0x61};         /* NDEF 3.2.6 */
static const uint8_t v_chunk_me[] = {0xF2, 0x03, 0x00, 0x61, 0x2F, 0x62}; /* NDEF 2.3.3 */
static const uint8_t v_trailing[] = {0xD0, 0x00, 0x00, 0x00};             /* ndef.h, CHOSEN */
static const uint8_t v_reserved[] = {0xD7, 0x00, 0x00}; /* ndef.h, CHOSEN: TNF 07h passes */

static void b_none(struct ndef_raw *w)
{
	ARG_UNUSED(w);
}

static void b_empty(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
}

static void b_normal(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_ME | DOC_TNF_WKT, "a", NULL, (const uint8_t[]){0x00}, 1U);
}

static void b_chunked(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL,
			      (const uint8_t[]){0x11, 0x22}, 2U);
	(void)ndef_raw_record(w, F_CF | F_SR | DOC_TNF_UNCHANGED, NULL, NULL,
			      (const uint8_t[]){0x33}, 1U);
	(void)ndef_raw_record(w, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL,
			      (const uint8_t[]){0x44, 0x55}, 2U);
}

static void b_flags_only(struct ndef_raw *w)
{
	const uint8_t flags = F_MB | F_ME | F_SR | DOC_TNF_EMPTY;

	ndef_raw_bytes(w, &flags, 1U);
}

static void b_payload_past(struct ndef_raw *w)
{
	(void)ndef_raw_header(w, F_MB | F_ME | DOC_TNF_WKT, 1U, 256U, 0U);
	ndef_raw_bytes(w, "a", 1U);
}

static void b_no_me(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
}

static void b_no_mb(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
}

static void b_mb_inside(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
}

static void b_chunk_not_unch(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL, NULL, 0U);
	(void)ndef_raw_record(w, F_ME | F_SR | DOC_TNF_WKT, "a", NULL, NULL, 0U);
}

static void b_chunk_id(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_CF | F_SR | DOC_TNF_MEDIA, "a/b", NULL, NULL, 0U);
	(void)ndef_raw_record(w, F_ME | F_SR | F_IL | DOC_TNF_UNCHANGED, NULL, "", NULL, 0U);
}

static void b_unch_outside(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
}

static void b_empty_payload(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL,
			      (const uint8_t[]){0x00}, 1U);
}

static void b_empty_cf(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_CF | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(w, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, NULL, 0U);
}

static void b_unknown_type(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_ME | F_SR | DOC_TNF_UNKNOWN, "a", NULL, NULL, 0U);
}

static void b_chunk_me(struct ndef_raw *w)
{
	(void)ndef_raw_header(w, F_MB | F_ME | F_CF | F_SR | DOC_TNF_MEDIA, 3U, 0U, 0U);
	ndef_raw_bytes(w, a_b, sizeof(a_b));
}

static void b_trailing(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	ndef_raw_fill(w, 0x00, 1U);
}

static void b_reserved(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_ME | F_SR | DOC_TNF_RESERVED, NULL, NULL, NULL, 0U);
}

#define VEC(n, b, f, r, flt, off, idx)                                                             \
	{.name = (n),                                                                              \
	 .bytes = (b),                                                                             \
	 .len = sizeof(b),                                                                         \
	 .build = (f),                                                                             \
	 .ret = (r),                                                                               \
	 .fault = (flt),                                                                           \
	 .offset = (off),                                                                          \
	 .record = (idx)}

/* Passing vectors carry their record count in .record; .fault and .offset are unused. */
const struct ndef_vec ndef_vecs[] = {
	{.name = "no bytes",
	 .bytes = v_none,
	 .len = 0U,
	 .build = b_none,
	 .ret = -EPROTO,
	 .fault = NFCS_NDEF_FAULT_TRUNCATED,
	 .offset = 0U,
	 .record = 0U},
	VEC("D0 00 00", v_empty, b_empty, 0, 0, 0U, 1U),
	VEC("normal layout", v_normal, b_normal, 0, 0, 0U, 1U),
	VEC("chunked", v_chunked, b_chunked, 0, 0, 0U, 1U),
	VEC("D0", v_flags_only, b_flags_only, -EPROTO, NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U),
	VEC("payload 256 runs past", v_payload_past, b_payload_past, -EPROTO,
	    NFCS_NDEF_FAULT_TRUNCATED, 0U, 0U),
	VEC("90 00 00", v_no_me, b_no_me, -EPROTO, NFCS_NDEF_FAULT_TRUNCATED, 3U, 1U),
	VEC("10 00 00", v_no_mb, b_no_mb, -EPROTO, NFCS_NDEF_FAULT_NO_MB, 0U, 0U),
	VEC("MB inside", v_mb_inside, b_mb_inside, -EPROTO, NFCS_NDEF_FAULT_MB_INSIDE, 3U, 1U),
	VEC("chunk not unchanged", v_chunk_not_unch, b_chunk_not_unch, -EPROTO,
	    NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED, 6U, 1U),
	VEC("chunk with IL", v_chunk_id, b_chunk_id, -EPROTO, NFCS_NDEF_FAULT_CHUNK_ID, 6U, 1U),
	VEC("D6 00 00", v_unch_outside, b_unch_outside, -EPROTO,
	    NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK, 0U, 0U),
	VEC("empty with payload", v_empty_payload, b_empty_payload, -EPROTO,
	    NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 0U, 0U),
	VEC("empty with CF", v_empty_cf, b_empty_cf, -EPROTO, NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY, 0U,
	    0U),
	VEC("unknown with type", v_unknown_type, b_unknown_type, -EPROTO,
	    NFCS_NDEF_FAULT_TYPE_NOT_ALLOWED, 0U, 0U),
	VEC("CF and ME", v_chunk_me, b_chunk_me, -EPROTO, NFCS_NDEF_FAULT_CHUNK_ME, 0U, 0U),
	VEC("trailing", v_trailing, b_trailing, -EPROTO, NFCS_NDEF_FAULT_TRAILING, 3U, 1U),
	VEC("D7 00 00", v_reserved, b_reserved, 0, 0, 0U, 1U),
};
const size_t ndef_vec_count = ARRAY_SIZE(ndef_vecs);

/*
 * The builder vectors: the bytes ndef.h says nfcs_ndef_append() writes (flags
 * of NDEF 2.3.1 and 3.2, SR and IL as ndef.h chooses them, fields in the order
 * of NDEF Figure 4).
 */
const uint8_t two_text[16] = {'z', 'e', 'p', 'h', 'y', 'r', '-', 'n',
			      'f', 'c', '-', 's', 't', 'a', 'c', 'k'};
const uint8_t two_blob[3] = {0x01, 0x02, 0x03};

static const uint8_t v_two_empty[] = {0x90, 0x00, 0x00, 0x50, 0x00, 0x00};
static const uint8_t v_two[50] = {
	0x92, 0x0A, 0x10, 't', 'e', 'x', 't', '/', 'p', 'l', 'a', 'i', 'n',  'z',  'e',  'p',  'h',
	'y',  'r',  '-',  'n', 'f', 'c', '-', 's', 't', 'a', 'c', 'k', 0x5C, 0x0D, 0x03, 0x01, 'e',
	'x',  'a',  'm',  'p', 'l', 'e', '.', 'c', 'o', 'm', ':', 'f', 'b',  0x01, 0x02, 0x03,
};

static void b_two_empty(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
	(void)ndef_raw_record(w, F_ME | F_SR | DOC_TNF_EMPTY, NULL, NULL, NULL, 0U);
}

static void b_two(struct ndef_raw *w)
{
	(void)ndef_raw_record(w, F_MB | F_SR | DOC_TNF_MEDIA, "text/plain", NULL, two_text,
			      sizeof(two_text));
	(void)ndef_raw_record(w, F_ME | F_SR | F_IL | DOC_TNF_EXT, "example.com:f", "b", two_blob,
			      sizeof(two_blob));
}

const struct ndef_vec ndef_build_vecs[] = {
	VEC("one Empty", v_empty, b_empty, 0, 0, 0U, 1U),
	VEC("two Empty", v_two_empty, b_two_empty, 0, 0, 0U, 2U),
	VEC("media and external", v_two, b_two, 0, 0, 0U, 2U),
};
const size_t ndef_build_vec_count = ARRAY_SIZE(ndef_build_vecs);

void expect_fault(const uint8_t *msg, size_t len, enum nfcs_ndef_fault fault, size_t offset,
		  size_t record, const char *what)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record rec;
	struct nfcs_ndef_error err;
	int ret;

	memset(&err, TEST_SENTINEL, sizeof(err));
	ret = nfcs_ndef_iter_init(&it, msg, len, &err);
	zassert_equal(ret, -EPROTO, "%s: returned %d", what, ret);
	zassert_equal(err.fault, fault, "%s: fault %d, not %d", what, err.fault, fault);
	zassert_equal(err.offset, offset, "%s: offset %zu, not %zu", what, err.offset, offset);
	zassert_equal(err.record, record, "%s: record %zu, not %zu", what, err.record, record);
	/* ndef.h, nfcs_ndef_iter_init(): on -EPROTO the walk is empty. */
	zassert_false(nfcs_ndef_next(&it, &rec), "%s: the walk is not empty", what);
}

void expect_pass(const uint8_t *msg, size_t len, size_t records, const char *what)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record rec;
	struct nfcs_ndef_error err;
	size_t n = 0U;
	int ret;

	memset(&err, TEST_SENTINEL, sizeof(err));
	ret = nfcs_ndef_iter_init(&it, msg, len, &err);
	zassert_equal(ret, 0, "%s: returned %d (fault %d at %zu, record %zu)", what, ret, err.fault,
		      err.offset, err.record);
	while (nfcs_ndef_next(&it, &rec)) {
		n++;
		zassert_true(n <= records, "%s: more than %zu records", what, records);
	}
	zassert_equal(n, records, "%s: %zu records, not %zu", what, n, records);
}

size_t walk(const uint8_t *msg, size_t len, struct nfcs_ndef_record *recs, size_t max)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_error err;
	size_t n = 0U;
	int ret;

	ret = nfcs_ndef_iter_init(&it, msg, len, &err);
	zassert_equal(ret, 0, "init returned %d (fault %d at %zu, record %zu)", ret, err.fault,
		      err.offset, err.record);
	while (n < max && nfcs_ndef_next(&it, &recs[n])) {
		n++;
	}
	return n;
}

void one_record(uint8_t *buf, size_t cap, uint8_t tnf, const void *type, size_t type_len,
		struct nfcs_ndef_record *rec)
{
	struct ndef_raw w;

	zassert_true(type_len <= DOC_FIELD_MAX);
	ndef_raw_init(&w, buf, cap);
	(void)ndef_raw_header(&w, F_MB | F_ME | F_SR | tnf, (uint8_t)type_len, 0U, 0U);
	ndef_raw_bytes(&w, type, type_len);
	zassert_false(w.overflow);
	zassert_equal(walk(buf, w.len, rec, 1U), 1U, "the record was not given");
	zassert_equal(rec->type_len, type_len);
}
