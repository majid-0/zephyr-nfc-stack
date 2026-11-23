/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: RFC 3629 (UTF-8, November 2003) section 4; NFC Forum URI RTD 1.0
 *          (NFCForum-TS-RTD_URI_1.0, 2006-07-24) sections 3.2.2, 3.2.3, Tables 2 and 3;
 *          include/nfc_stack/ndef_wkt.h (the contract under test)
 */

/*
 * The UTF-8 rule of the URI field (URI 3.2.3, with RFC 3629 section 4 as the
 * definition) on nfcs_ndef_uri_parse() and nfcs_ndef_uri_build(). For every
 * range of the section 4 syntax, at every octet position, each boundary is
 * tried with the value, one below and one above, the other octets held at a
 * value the syntax allows. The expected result of each vector is written by
 * hand from the syntax.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ndef_wkt.h>

#include "common.h"

/* Expected result: the field passes. */
#define OK -1

/** One octet sequence for the URI field, and where section 4 stops matching it. */
struct u8vec {
	/** The octets (no 00 to 1F among them). */
	uint8_t b[5];
	/** How many. */
	uint8_t n;
	/** OK, or the offset in the field of the lead octet of the first UTF8-char that fails. */
	int8_t bad;
};

#define V1(a, r)                                                                                   \
	{                                                                                          \
		{a}, 1, r                                                                          \
	}
#define V2(a, b, r)                                                                                \
	{                                                                                          \
		{a, b}, 2, r                                                                       \
	}
#define V3(a, b, c, r)                                                                             \
	{                                                                                          \
		{a, b, c}, 3, r                                                                    \
	}
#define V4(a, b, c, d, r)                                                                          \
	{                                                                                          \
		{a, b, c, d}, 4, r                                                                 \
	}

/* RFC 3629 section 4. Every row: octets, then OK or the offset of the failing lead octet. */
static const struct u8vec vecs[] = {
	/* Valid 2-, 3- and 4-octet characters, and the byte order mark EF BB BF. */
	V3('a', 0xC3, 0xA9, OK),
	V3(0xE2, 0x82, 0xAC, OK),
	V4(0xF0, 0x9F, 0x98, 0x80, OK),
	V3(0xEF, 0xBB, 0xBF, OK),

	/* UTF8-1 = %x00-7F, upper end (the lower end is the control rule, test_uri.c). */
	V1(0x7F, OK),
	V1(0x80, 0),

	/* UTF8-2 = %xC2-DF UTF8-tail. Lead, with tail 80 and with tail BF. */
	V2(0xC1, 0x80, 0),
	V2(0xC2, 0x80, OK),
	V2(0xC3, 0x80, OK),
	V2(0xDE, 0x80, OK),
	V2(0xDF, 0x80, OK),
	V2(0xE0, 0x80, 0), /* E0 needs A0-BF, then a tail */
	V2(0xC0, 0x80, 0),
	V2(0xC1, 0xBF, 0),
	V2(0xDF, 0xBF, OK),
	V2(0xE0, 0xBF, 0), /* cut: E0 BF needs a third octet */
	/* UTF8-2 tail = %x80-BF, after C2 and after DF. */
	V2(0xC2, 0x7F, 0),
	V2(0xC2, 0x81, OK),
	V2(0xC2, 0xBE, OK),
	V2(0xC2, 0xBF, OK),
	V2(0xC2, 0xC0, 0),
	V2(0xDF, 0x7F, 0),
	V2(0xDF, 0xC0, 0),
	V2(0xC3, 0x41, 0),
	V2(0xC3, 0xC0, 0),

	/* UTF8-3 = %xE0 %xA0-BF UTF8-tail. Lead E0 against DF and E1. */
	V3(0xDF, 0xA0, 0x80, 2), /* DF A0 is a UTF8-2, then 80 cannot lead */
	V3(0xE0, 0xA0, 0x80, OK),
	V3(0xE1, 0xA0, 0x80, OK),
	/* Second octet A0-BF. */
	V3(0xE0, 0x9F, 0x80, 0),
	V3(0xE0, 0xA1, 0x80, OK),
	V3(0xE0, 0xBE, 0x80, OK),
	V3(0xE0, 0xBF, 0x80, OK),
	V3(0xE0, 0xC0, 0x80, 0),
	V3(0xE0, 0x80, 0x80, 0),
	V3(0xE0, 0x9F, 0xBF, 0),
	/* Third octet, UTF8-tail. */
	V3(0xE0, 0xA0, 0x7F, 0),
	V3(0xE0, 0xA0, 0x81, OK),
	V3(0xE0, 0xA0, 0xBE, OK),
	V3(0xE0, 0xA0, 0xBF, OK),
	V3(0xE0, 0xA0, 0xC0, 0),

	/* UTF8-3 = %xE1-EC 2( UTF8-tail ). Lead, with tails 80 80 and with BF BF. */
	V3(0xE0, 0x80, 0x80, 0),
	V3(0xE1, 0x80, 0x80, OK),
	V3(0xE2, 0x80, 0x80, OK),
	V3(0xEB, 0x80, 0x80, OK),
	V3(0xEC, 0x80, 0x80, OK),
	V3(0xED, 0x80, 0x80, OK), /* ED 80 is inside ED's own range */
	V3(0xE0, 0xBF, 0xBF, OK), /* inside E0's own range */
	V3(0xE1, 0xBF, 0xBF, OK),
	V3(0xE2, 0xBF, 0xBF, OK),
	V3(0xEB, 0xBF, 0xBF, OK),
	V3(0xEC, 0xBF, 0xBF, OK),
	V3(0xED, 0xBF, 0xBF, 0), /* surrogate */
	/* Second octet, after E1 and EC. */
	V3(0xE1, 0x7F, 0x80, 0),
	V3(0xE1, 0x81, 0x80, OK),
	V3(0xE1, 0xBE, 0x80, OK),
	V3(0xE1, 0xBF, 0x80, OK),
	V3(0xE1, 0xC0, 0x80, 0),
	V3(0xEC, 0x7F, 0x80, 0),
	V3(0xEC, 0xC0, 0x80, 0),
	/* Third octet. */
	V3(0xE1, 0x80, 0x7F, 0),
	V3(0xE1, 0x80, 0x81, OK),
	V3(0xE1, 0x80, 0xBE, OK),
	V3(0xE1, 0x80, 0xBF, OK),
	V3(0xE1, 0x80, 0xC0, 0),
	V3(0xEC, 0xBF, 0x7F, 0),
	V3(0xEC, 0xBF, 0xC0, 0),

	/* UTF8-3 = %xED %x80-9F UTF8-tail. Lead ED against EC and EE, second octet A0. */
	V3(0xEC, 0xA0, 0x80, OK),
	V3(0xED, 0xA0, 0x80, 0), /* surrogate */
	V3(0xEE, 0xA0, 0x80, OK),
	V3(0xEE, 0x80, 0x80, OK),
	/* Second octet 80-9F. */
	V3(0xED, 0x7F, 0x80, 0),
	V3(0xED, 0x81, 0x80, OK),
	V3(0xED, 0x9E, 0x80, OK),
	V3(0xED, 0x9F, 0x80, OK),
	V3(0xED, 0x9F, 0xBF, OK),
	V3(0xED, 0xA0, 0xBF, 0),
	/* Third octet. */
	V3(0xED, 0x80, 0x7F, 0),
	V3(0xED, 0x80, 0x81, OK),
	V3(0xED, 0x80, 0xBE, OK),
	V3(0xED, 0x80, 0xBF, OK),
	V3(0xED, 0x80, 0xC0, 0),
	V3(0xED, 0x9F, 0xC0, 0),

	/* UTF8-3 = %xEE-EF 2( UTF8-tail ). Lead against ED (above) and F0 (below). */
	V3(0xEE, 0xBF, 0xBF, OK),
	V3(0xEF, 0x80, 0x80, OK),
	V3(0xEF, 0xBF, 0xBF, OK),
	V3(0xF0, 0xBF, 0xBF, 0), /* cut: F0 BF BF needs a fourth octet */
	V3(0xF0, 0x80, 0x80, 0),
	/* Second octet, after EE and EF. */
	V3(0xEE, 0x7F, 0x80, 0),
	V3(0xEE, 0x81, 0x80, OK),
	V3(0xEE, 0xBE, 0x80, OK),
	V3(0xEE, 0xBF, 0x80, OK),
	V3(0xEE, 0xC0, 0x80, 0),
	V3(0xEF, 0x7F, 0x80, 0),
	V3(0xEF, 0xC0, 0x80, 0),
	/* Third octet. */
	V3(0xEF, 0xBF, 0x7F, 0),
	V3(0xEF, 0xBF, 0x81, OK),
	V3(0xEF, 0xBF, 0xBE, OK),
	V3(0xEF, 0xBF, 0xC0, 0),
	V3(0xEE, 0x80, 0x7F, 0),
	V3(0xEE, 0x80, 0xC0, 0),

	/* UTF8-4 = %xF0 %x90-BF 2( UTF8-tail ). Lead F0 against EF and F1. */
	V4(0xEF, 0x90, 0x80, 0x80, 3), /* EF 90 80 is a UTF8-3, then 80 cannot lead */
	V4(0xF0, 0x90, 0x80, 0x80, OK),
	V4(0xF1, 0x90, 0x80, 0x80, OK),
	/* Second octet 90-BF. */
	V4(0xF0, 0x8F, 0x80, 0x80, 0),
	V4(0xF0, 0x91, 0x80, 0x80, OK),
	V4(0xF0, 0xBE, 0x80, 0x80, OK),
	V4(0xF0, 0xBF, 0x80, 0x80, OK),
	V4(0xF0, 0xC0, 0x80, 0x80, 0),
	V4(0xF0, 0x80, 0x80, 0x80, 0),
	V4(0xF0, 0x8F, 0xBF, 0xBF, 0),
	/* Third octet. */
	V4(0xF0, 0x90, 0x7F, 0x80, 0),
	V4(0xF0, 0x90, 0x81, 0x80, OK),
	V4(0xF0, 0x90, 0xBE, 0x80, OK),
	V4(0xF0, 0x90, 0xBF, 0x80, OK),
	V4(0xF0, 0x90, 0xC0, 0x80, 0),
	/* Fourth octet. */
	V4(0xF0, 0x90, 0x80, 0x7F, 0),
	V4(0xF0, 0x90, 0x80, 0x81, OK),
	V4(0xF0, 0x90, 0x80, 0xBE, OK),
	V4(0xF0, 0x90, 0x80, 0xBF, OK),
	V4(0xF0, 0x90, 0x80, 0xC0, 0),

	/* UTF8-4 = %xF1-F3 3( UTF8-tail ). Lead, with tails 80 80 80 and with BF BF BF. */
	V4(0xF0, 0x80, 0x80, 0x80, 0),
	V4(0xF1, 0x80, 0x80, 0x80, OK),
	V4(0xF2, 0x80, 0x80, 0x80, OK),
	V4(0xF3, 0x80, 0x80, 0x80, OK),
	V4(0xF4, 0x80, 0x80, 0x80, OK), /* inside F4's own range */
	V4(0xF0, 0xBF, 0xBF, 0xBF, OK), /* inside F0's own range */
	V4(0xF1, 0xBF, 0xBF, 0xBF, OK),
	V4(0xF2, 0xBF, 0xBF, 0xBF, OK),
	V4(0xF3, 0xBF, 0xBF, 0xBF, OK),
	V4(0xF4, 0xBF, 0xBF, 0xBF, 0), /* above U+10FFFF */
	/* Second octet, after F1 and F3. */
	V4(0xF1, 0x7F, 0x80, 0x80, 0),
	V4(0xF1, 0x81, 0x80, 0x80, OK),
	V4(0xF1, 0xBE, 0x80, 0x80, OK),
	V4(0xF1, 0xBF, 0x80, 0x80, OK),
	V4(0xF1, 0xC0, 0x80, 0x80, 0),
	V4(0xF3, 0x7F, 0x80, 0x80, 0),
	V4(0xF3, 0xC0, 0x80, 0x80, 0),
	/* Third octet. */
	V4(0xF1, 0x80, 0x7F, 0x80, 0),
	V4(0xF1, 0x80, 0x81, 0x80, OK),
	V4(0xF1, 0x80, 0xBE, 0x80, OK),
	V4(0xF1, 0x80, 0xBF, 0x80, OK),
	V4(0xF1, 0x80, 0xC0, 0x80, 0),
	/* Fourth octet. */
	V4(0xF1, 0x80, 0x80, 0x7F, 0),
	V4(0xF1, 0x80, 0x80, 0x81, OK),
	V4(0xF1, 0x80, 0x80, 0xBE, OK),
	V4(0xF1, 0x80, 0x80, 0xBF, OK),
	V4(0xF1, 0x80, 0x80, 0xC0, 0),
	V4(0xF3, 0xBF, 0xBF, 0x7F, 0),
	V4(0xF3, 0xBF, 0xBF, 0xC0, 0),

	/* UTF8-4 = %xF4 %x80-8F 2( UTF8-tail ). Lead F4 against F3 and F5, second octet 90. */
	V4(0xF3, 0x90, 0x80, 0x80, OK),
	V4(0xF4, 0x90, 0x80, 0x80, 0), /* above U+10FFFF */
	V4(0xF5, 0x90, 0x80, 0x80, 0),
	V4(0xF5, 0x80, 0x80, 0x80, 0), /* F5 never leads */
	/* Second octet 80-8F. */
	V4(0xF4, 0x7F, 0x80, 0x80, 0),
	V4(0xF4, 0x81, 0x80, 0x80, OK),
	V4(0xF4, 0x8E, 0x80, 0x80, OK),
	V4(0xF4, 0x8F, 0x80, 0x80, OK),
	V4(0xF4, 0x8F, 0xBF, 0xBF, OK),
	V4(0xF4, 0x90, 0xBF, 0xBF, 0),
	/* Third octet. */
	V4(0xF4, 0x80, 0x7F, 0x80, 0),
	V4(0xF4, 0x80, 0x81, 0x80, OK),
	V4(0xF4, 0x80, 0xBE, 0x80, OK),
	V4(0xF4, 0x80, 0xBF, 0x80, OK),
	V4(0xF4, 0x80, 0xC0, 0x80, 0),
	/* Fourth octet. */
	V4(0xF4, 0x80, 0x80, 0x7F, 0),
	V4(0xF4, 0x80, 0x80, 0x81, OK),
	V4(0xF4, 0x80, 0x80, 0xBE, OK),
	V4(0xF4, 0x80, 0x80, 0xBF, OK),
	V4(0xF4, 0x80, 0x80, 0xC0, 0),

	/* Octets that no rule starts with, followed by tails: C0, C1, F5 to FF. */
	V2(0xC0, 0xBF, 0),
	V4(0xF7, 0xBF, 0xBF, 0xBF, 0),
	V4(0xF8, 0x88, 0x80, 0x80, 0),
	V4(0xFC, 0x84, 0x80, 0x80, 0),
	V2(0xFE, 0x80, 0),
	V2(0xFF, 0x80, 0),
	/* A tail octet where a lead is due, after a whole character. */
	V3(0xC3, 0xA9, 0x80, 2),
	V4('a', 0xC3, 0xA9, 0xBF, 3),

	/* Cut by the end of the field: every shorter form of every multi-octet rule. */
	V1(0xC2, 0),
	V1(0xDF, 0),
	V1(0xE0, 0),
	V2(0xE0, 0xA0, 0),
	V1(0xE1, 0),
	V2(0xE1, 0x80, 0),
	V2(0xEC, 0xBF, 0),
	V1(0xED, 0),
	V2(0xED, 0x80, 0),
	V1(0xEE, 0),
	V2(0xEF, 0xBF, 0),
	V1(0xF0, 0),
	V2(0xF0, 0x90, 0),
	V3(0xF0, 0x90, 0x80, 0),
	V3(0xF0, 0x9F, 0x98, 0),
	V1(0xF1, 0),
	V2(0xF1, 0x80, 0),
	V3(0xF1, 0x80, 0x80, 0),
	V3(0xF3, 0xBF, 0xBF, 0),
	V1(0xF4, 0),
	V2(0xF4, 0x8F, 0),
	V3(0xF4, 0x8F, 0xBF, 0),
	V4('a', 'b', 0xE2, 0x82, 2),
};

/* A character placed before a vector in the second run: 'a' and U+00E9 (3 octets). */
static const uint8_t lead_in[] = {'a', 0xC3, 0xA9};

static uint8_t buf[TEST_BUF];
static uint8_t snap[TEST_BUF];

static void vec_name(char *s, size_t cap, const char *tag, const struct u8vec *v)
{
	int at = snprintk(s, cap, "%s", tag);

	for (size_t i = 0U; i < v->n && at > 0 && (size_t)at < cap; i++) {
		at += snprintk(&s[at], cap - (size_t)at, " %02X", v->b[i]);
	}
}

/* Parse code 0x00, @p pre, the vector, @p post; check the result the vector states. */
static void parse_vec(const struct u8vec *v, const uint8_t *pre, size_t pre_n, const uint8_t *post,
		      size_t post_n, const char *tag)
{
	struct raw_pl p;
	struct nfcs_ndef_uri u;
	struct nfcs_ndef_uri u0;
	struct nfcs_ndef_wkt_error err;
	char what[48];
	int ret;

	raw_init(&p);
	raw_byte(&p, 0x00);
	raw_bytes(&p, pre, pre_n);
	raw_bytes(&p, v->b, v->n);
	raw_bytes(&p, post, post_n);
	vec_name(what, sizeof(what), tag, v);

	memset(&u, TEST_SENTINEL, sizeof(u));
	memcpy(&u0, &u, sizeof(u));
	memset(&err, TEST_SENTINEL, sizeof(err));
	ret = nfcs_ndef_uri_parse(p.b, p.n, &u, &err);
	if (v->bad == OK) {
		zassert_equal(ret, 0, "%s: returned %d", what, ret);
		zassert_equal(u.field_len, p.n - 1U, "%s: field_len %zu", what, u.field_len);
		zassert_equal_ptr(u.field, &p.b[1], "%s: field", what);
	} else {
		/* Offset in the payload: code octet, then pre, then the failing lead octet. */
		size_t off = 1U + pre_n + (size_t)v->bad;

		zassert_equal(ret, -EPROTO, "%s: returned %d", what, ret);
		zassert_equal(err.fault, NFCS_NDEF_WKT_FAULT_URI_UTF8, "%s: fault %d", what,
			      (int)err.fault);
		zassert_equal(err.offset, off, "%s: offset %zu, not %zu", what, err.offset, off);
		zassert_mem_equal(&u, &u0, sizeof(u), "%s: uri written on error", what);
	}
}

/* Build "x", @p pre, the vector; check the result the vector states. */
static void build_vec(const struct u8vec *v, const uint8_t *pre, size_t pre_n, const char *tag)
{
	char uri[16];
	struct raw_pl want;
	size_t n = 0U;
	size_t len = 0x5A5AU;
	char what[48];
	int ret;

	uri[n++] = 'x';
	memcpy(&uri[n], pre, pre_n);
	n += pre_n;
	memcpy(&uri[n], v->b, v->n);
	n += v->n;
	uri[n] = '\0';
	vec_name(what, sizeof(what), tag, v);

	memset(buf, TEST_SENTINEL, sizeof(buf));
	memcpy(snap, buf, sizeof(buf));
	ret = nfcs_ndef_uri_build(buf, sizeof(buf), &len, uri);
	if (v->bad == OK) {
		/* "x" starts no string of URI Table 3: code 0x00 and the whole URI. */
		raw_init(&want);
		raw_byte(&want, 0x00);
		raw_bytes(&want, uri, n);
		zassert_equal(ret, 0, "%s: returned %d", what, ret);
		zassert_equal(len, want.n, "%s: %zu octets", what, len);
		zassert_mem_equal(buf, want.b, want.n, "%s: bytes differ", what);
	} else {
		/* ndef_wkt.h check 3. */
		zassert_equal(ret, -EINVAL, "%s: returned %d", what, ret);
		zassert_equal(len, 0x5A5AU, "%s: *len written", what);
		zassert_mem_equal(buf, snap, sizeof(buf), "%s: buf changed", what);
	}
}

ZTEST(ndef_wkt_utf8, test_parse_section_4_boundaries)
{
	/* URI 3.2.3, RFC 3629 section 4; offset of the lead octet (ndef_wkt.h, CHOSEN). */
	for (size_t i = 0U; i < ARRAY_SIZE(vecs); i++) {
		parse_vec(&vecs[i], NULL, 0U, NULL, 0U, "alone:");
	}
}

ZTEST(ndef_wkt_utf8, test_parse_section_4_boundaries_after_a_character)
{
	/* The same vectors after 'a' U+00E9: the offset moves by 3 (ndef_wkt.h). */
	for (size_t i = 0U; i < ARRAY_SIZE(vecs); i++) {
		parse_vec(&vecs[i], lead_in, sizeof(lead_in), NULL, 0U, "after a e9:");
	}
}

ZTEST(ndef_wkt_utf8, test_parse_section_4_boundaries_before_a_character)
{
	/*
	 * The same vectors followed by 'z' (7A, never a UTF8-tail): a vector that
	 * passes still passes, one cut at the end now fails on 'z' at the same
	 * lead octet, so every expected result holds.
	 */
	static const uint8_t z[] = {'z'};

	for (size_t i = 0U; i < ARRAY_SIZE(vecs); i++) {
		parse_vec(&vecs[i], NULL, 0U, z, sizeof(z), "before z:");
	}
}

ZTEST(ndef_wkt_utf8, test_parse_every_single_octet)
{
	/*
	 * A field of one octet: 00 to 1F a control fault (URI 3.2.3), 20 to 7F
	 * UTF8-1, 80 to FF no UTF8-char (a tail, C0, C1, F5 to FF never lead,
	 * C2 to F4 are cut) (RFC 3629 section 4).
	 */
	for (unsigned int v = 0U; v <= 0xFFU; v++) {
		const uint8_t p[] = {0x00, (uint8_t)v};
		struct nfcs_ndef_uri u;
		struct nfcs_ndef_wkt_error err = {0};
		int ret = nfcs_ndef_uri_parse(p, sizeof(p), &u, &err);

		if (v <= DOC_URI_CTRL_MAX) {
			zassert_equal(ret, -EPROTO, "%02X: returned %d", v, ret);
			zassert_equal(err.fault, NFCS_NDEF_WKT_FAULT_URI_CONTROL, "%02X", v);
			zassert_equal(err.offset, 1U, "%02X", v);
		} else if (v <= 0x7FU) {
			zassert_equal(ret, 0, "%02X: returned %d", v, ret);
			zassert_equal(u.field_len, 1U, "%02X", v);
		} else {
			zassert_equal(ret, -EPROTO, "%02X: returned %d", v, ret);
			zassert_equal(err.fault, NFCS_NDEF_WKT_FAULT_URI_UTF8, "%02X", v);
			zassert_equal(err.offset, 1U, "%02X", v);
		}
	}
}

ZTEST(ndef_wkt_utf8, test_parse_cut_by_len_with_the_tail_in_memory_after_it)
{
	/*
	 * RFC 3629 section 4: a sequence cut by the end of the field fails even
	 * when the octet that would complete it lies in memory just past @p len;
	 * nothing past the payload is read as part of it.
	 */
	static const uint8_t two[] = {0x00, 0xC3, 0xA9};
	static const uint8_t three[] = {0x00, 0xE2, 0x82, 0xAC};
	static const uint8_t four[] = {0x00, 0xF0, 0x9F, 0x98, 0x80};
	static const uint8_t *const p[] = {two, three, four};
	static const size_t n[] = {sizeof(two), sizeof(three), sizeof(four)};

	for (size_t i = 0U; i < ARRAY_SIZE(p); i++) {
		struct nfcs_ndef_uri u;
		struct nfcs_ndef_wkt_error err = {0};

		zassert_ok(nfcs_ndef_uri_parse(p[i], n[i], &u, NULL), "%zu octets whole", n[i]);
		zassert_equal(nfcs_ndef_uri_parse(p[i], n[i] - 1U, &u, &err), -EPROTO,
			      "%zu octets cut", n[i]);
		zassert_equal(err.fault, NFCS_NDEF_WKT_FAULT_URI_UTF8);
		zassert_equal(err.offset, 1U);
	}
}

ZTEST(ndef_wkt_utf8, test_parse_byte_order_mark_passes)
{
	/* ndef_wkt.h: EF BB BF is valid UTF-8 (RFC 3629 section 4, UTF8-3) and passes. */
	static const uint8_t p[] = {0x00, 0xEF, 0xBB, 0xBF, 'a'};
	struct nfcs_ndef_uri u;

	zassert_ok(nfcs_ndef_uri_parse(p, sizeof(p), &u, NULL));
	zassert_equal(u.field_len, 4U);
}

ZTEST(ndef_wkt_utf8, test_parse_after_a_prefix_code)
{
	/* The field of any code is checked, not only of 0x00 (URI 3.2.3). */
	static const uint8_t p[] = {0x01, 'h', 0xC3, 0xA4, 0xC3};
	struct nfcs_ndef_uri u;
	struct nfcs_ndef_wkt_error err;

	zassert_equal(nfcs_ndef_uri_parse(p, sizeof(p), &u, &err), -EPROTO);
	zassert_equal(err.fault, NFCS_NDEF_WKT_FAULT_URI_UTF8);
	zassert_equal(err.offset, 4U);
}

/* Parse @p p and check -EPROTO, the UTF-8 fault, offset @p off, and *uri unchanged. */
static void parse_utf8_fault(const uint8_t *p, size_t n, size_t off, const char *what)
{
	struct nfcs_ndef_uri u;
	struct nfcs_ndef_uri u0;
	struct nfcs_ndef_wkt_error err;
	int ret;

	memset(&u, TEST_SENTINEL, sizeof(u));
	memcpy(&u0, &u, sizeof(u));
	memset(&err, TEST_SENTINEL, sizeof(err));
	ret = nfcs_ndef_uri_parse(p, n, &u, &err);
	zassert_equal(ret, -EPROTO, "%s: returned %d", what, ret);
	zassert_equal(err.fault, NFCS_NDEF_WKT_FAULT_URI_UTF8, "%s: fault %d", what,
		      (int)err.fault);
	zassert_equal(err.offset, off, "%s: offset %zu, not %zu", what, err.offset, off);
	zassert_mem_equal(&u, &u0, sizeof(u), "%s: uri written on error", what);

	/* ndef_wkt.h: err may be NULL; the result is still -EPROTO. */
	ret = nfcs_ndef_uri_parse(p, n, &u, NULL);
	zassert_equal(ret, -EPROTO, "%s, err NULL: returned %d", what, ret);
}

ZTEST(ndef_wkt_utf8, test_parse_rfu_codes)
{
	/*
	 * URI 3.2.2: an RFU code, 0x24 to 0xFF, is read as 0x00, so its field is
	 * under the UTF-8 rule of 3.2.3 like any other (RFC 3629 section 4). The
	 * offset is that of the lead octet (ndef_wkt.h). Tried with the lowest
	 * and the highest RFU code.
	 */
	static const uint8_t codes[] = {DOC_URI_RFU_LOW, 0xFFU};

	for (size_t i = 0U; i < ARRAY_SIZE(codes); i++) {
		const uint8_t c = codes[i];
		/* C0 starts no UTF8-char. */
		const uint8_t c0[] = {c, 'a', 0xC0, 0x80};
		/* ED A0 80: ED takes 80-9F only, a surrogate. */
		const uint8_t sur[] = {c, 0xED, 0xA0, 0x80};
		/* E2 82: a UTF8-3 cut by the end of the field. */
		const uint8_t cut[] = {c, 0xE2, 0x82};
		/* A tail octet where a lead is due, after U+00E9. */
		const uint8_t tail[] = {c, 'a', 0xC3, 0xA9, 0x80};
		/* U+00E9 alone is valid and passes, with the prefix "". */
		const uint8_t ok[] = {c, 0xC3, 0xA9};
		struct nfcs_ndef_uri u;
		char what[24];

		snprintk(what, sizeof(what), "%02X a C0 80", c);
		parse_utf8_fault(c0, sizeof(c0), 2U, what);
		snprintk(what, sizeof(what), "%02X ED A0 80", c);
		parse_utf8_fault(sur, sizeof(sur), 1U, what);
		snprintk(what, sizeof(what), "%02X E2 82", c);
		parse_utf8_fault(cut, sizeof(cut), 1U, what);
		snprintk(what, sizeof(what), "%02X a C3 A9 80", c);
		parse_utf8_fault(tail, sizeof(tail), 4U, what);

		zassert_ok(nfcs_ndef_uri_parse(ok, sizeof(ok), &u, NULL), "%02X C3 A9", c);
		zassert_equal(u.code, c, "%02X C3 A9: code %02X", c, u.code);
		zassert_str_equal(u.prefix, "", "%02X C3 A9: prefix", c);
		zassert_equal(u.field_len, 2U, "%02X C3 A9: field_len %zu", c, u.field_len);
	}
}

ZTEST(ndef_wkt_utf8, test_build_section_4_boundaries)
{
	/* ndef_wkt.h check 3: a URI that is not valid UTF-8 is refused (URI 3.2.3). */
	for (size_t i = 0U; i < ARRAY_SIZE(vecs); i++) {
		build_vec(&vecs[i], NULL, 0U, "x then");
	}
}

ZTEST(ndef_wkt_utf8, test_build_section_4_boundaries_after_a_character)
{
	for (size_t i = 0U; i < ARRAY_SIZE(vecs); i++) {
		build_vec(&vecs[i], lead_in, sizeof(lead_in), "x a e9 then");
	}
}

ZTEST(ndef_wkt_utf8, test_build_every_single_octet)
{
	/* "x" and one octet: 01 to 1F check 2, 20 to 7F pass, 80 to FF check 3. */
	for (unsigned int v = 0x01U; v <= 0xFFU; v++) {
		const char uri[] = {'x', (char)v, '\0'};
		size_t len = 0x5A5AU;
		int ret;

		memset(buf, TEST_SENTINEL, sizeof(buf));
		ret = nfcs_ndef_uri_build(buf, sizeof(buf), &len, uri);
		if (v >= 0x20U && v <= 0x7FU) {
			zassert_equal(ret, 0, "%02X: returned %d", v, ret);
			zassert_equal(len, 3U, "%02X", v);
			zassert_equal(buf[0], 0x00, "%02X", v);
			zassert_equal(buf[1], 'x', "%02X", v);
			zassert_equal(buf[2], v, "%02X", v);
		} else {
			zassert_equal(ret, -EINVAL, "%02X: returned %d", v, ret);
			zassert_equal(len, 0x5A5AU, "%02X", v);
			zassert_equal(buf[0], TEST_SENTINEL, "%02X", v);
		}
	}
}

ZTEST(ndef_wkt_utf8, test_build_byte_order_mark_and_prefix)
{
	/* A valid multi-octet field after a Table 3 string (URI 3.2.2, 3.2.3). */
	static const uint8_t want[] = {0x05, 0xEF, 0xBB, 0xBF, 'z'};
	size_t len = 0U;

	zassert_ok(nfcs_ndef_uri_build(buf, sizeof(buf), &len, "tel:\xEF\xBB\xBFz"));
	zassert_equal(len, sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
}

ZTEST_SUITE(ndef_wkt_utf8, NULL, NULL, NULL, NULL, NULL);
