/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0, 2006-07-24) sections 3.2.1, 3.2.2,
 *          3.2.3, Tables 2 to 6; NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections
 *          3.2, 3.2.6, Figures 3 and 4, Table 1; include/nfc_stack/ndef_wkt.h (the contract under
 *          test)
 */

/* nfcs_ndef_uri_parse() and nfcs_ndef_uri_build(): every code of URI Table 3 both ways, RFU codes,
 * control octets, the longest prefix, every return code and the order of the checks. The UTF-8
 * rule is in test_uri_utf8.c.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ndef.h>
#include <nfc_stack/ndef_wkt.h>

#include "common.h"

static uint8_t buf[TEST_BUF];
static uint8_t snap[TEST_BUF];
static struct raw_pl pl;

/* URI Table 4: "http://www.nfc.com", 12 octets as a record (A.1). */
static const uint8_t t4_record[] = {0xD1, 0x01, 0x08, 0x55, 0x01, 0x6E,
				    0x66, 0x63, 0x2E, 0x63, 0x6F, 0x6D};
/* URI Table 5: "tel:+35891234567" (A.2): code 0x05 and 12 octets. */
static const uint8_t t5_payload[] = {0x05, 0x2B, 0x33, 0x35, 0x38, 0x39, 0x31,
				     0x32, 0x33, 0x34, 0x35, 0x36, 0x37};
/* URI Table 6: "mms://example.com/download.wmv" (A.3): code 0x00 and 30 octets. */
static const uint8_t t6_payload[] = {0x00, 0x6D, 0x6D, 0x73, 0x3A, 0x2F, 0x2F, 0x65,
				     0x78, 0x61, 0x6D, 0x70, 0x6C, 0x65, 0x2E, 0x63,
				     0x6F, 0x6D, 0x2F, 0x64, 0x6F, 0x77, 0x6E, 0x6C,
				     0x6F, 0x61, 0x64, 0x2E, 0x77, 0x6D, 0x76};

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(buf, TEST_SENTINEL, sizeof(buf));
	raw_init(&pl);
}

/* --- Parse helpers. ------------------------------------------------------------------------ */

/* Parse and check it passes: code @p p[0], prefix @p prefix, field the rest of @p p. */
static void parse_ok(const uint8_t *p, size_t n, const char *prefix, const char *what)
{
	struct nfcs_ndef_uri u;
	struct nfcs_ndef_wkt_error err;
	struct nfcs_ndef_wkt_error err0;
	int ret;

	memset(&u, TEST_SENTINEL, sizeof(u));
	memset(&err, TEST_SENTINEL, sizeof(err));
	memcpy(&err0, &err, sizeof(err));
	ret = nfcs_ndef_uri_parse(p, n, &u, &err);
	zassert_equal(ret, 0, "%s: returned %d", what, ret);
	zassert_mem_equal(&err, &err0, sizeof(err), "%s: err written on success", what);
	zassert_equal(u.code, p[0], "%s: code %02X", what, u.code);
	zassert_not_null(u.prefix, "%s: prefix NULL", what);
	zassert_str_equal(u.prefix, prefix, "%s: prefix \"%s\", not \"%s\"", what, u.prefix,
			  prefix);
	zassert_equal(u.field_len, n - 1U, "%s: field_len %zu", what, u.field_len);
	if (n == 1U) {
		zassert_is_null(u.field, "%s: empty field not NULL", what);
	} else {
		zassert_equal_ptr(u.field, &p[1], "%s: field does not point at offset 1", what);
	}
}

/* Parse and check -EPROTO with @p fault at @p offset; *uri must stay as it was. */
static void parse_fault(const uint8_t *p, size_t n, enum nfcs_ndef_wkt_fault fault, size_t offset,
			const char *what)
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
	zassert_equal(err.fault, fault, "%s: fault %d, not %d", what, (int)err.fault, (int)fault);
	zassert_equal(err.offset, offset, "%s: offset %zu, not %zu", what, err.offset, offset);
	zassert_mem_equal(&u, &u0, sizeof(u), "%s: uri written on error", what);

	ret = nfcs_ndef_uri_parse(p, n, &u, NULL);
	zassert_equal(ret, -EPROTO, "%s, err NULL: returned %d", what, ret);
}

/* --- nfcs_ndef_uri_parse(). ---------------------------------------------------------------- */

ZTEST(ndef_wkt_uri, test_parse_examples_of_appendix_a)
{
	/* URI Tables 4 to 6: the payloads of A.1 to A.3. */
	parse_ok(&t4_record[4], sizeof(t4_record) - 4U, "http://www.", "Table 4");
	parse_ok(t5_payload, sizeof(t5_payload), "tel:", "Table 5");
	parse_ok(t6_payload, sizeof(t6_payload), "", "Table 6");
}

ZTEST(ndef_wkt_uri, test_parse_example_of_3_2_2)
{
	/* URI 3.2.2: code 0x02 and "nfc-forum.org" is "https://www.nfc-forum.org". */
	raw_byte(&pl, 0x02);
	raw_str(&pl, "nfc-forum.org");
	parse_ok(pl.b, pl.n, "https://www.", "3.2.2 example");
}

ZTEST(ndef_wkt_uri, test_parse_every_code_of_table_3)
{
	/* URI 3.2.2, Table 3: each of the 36 codes gives its string, with a field and without. */
	for (unsigned int c = 0U; c < DOC_URI_CODES; c++) {
		char what[24];

		raw_init(&pl);
		raw_byte(&pl, (uint8_t)c);
		snprintk(what, sizeof(what), "code %02X alone", c);
		parse_ok(pl.b, pl.n, doc_uri_prefix[c], what);
		raw_str(&pl, "a/b");
		snprintk(what, sizeof(what), "code %02X a/b", c);
		parse_ok(pl.b, pl.n, doc_uri_prefix[c], what);
	}
}

ZTEST(ndef_wkt_uri, test_parse_rfu_codes_read_as_no_prefix)
{
	/* URI 3.2.2: 0x24 to 0xFF are RFU and treated as 0x00; the code is kept (ndef_wkt.h). */
	for (unsigned int c = DOC_URI_RFU_LOW; c <= 0xFFU; c++) {
		char what[24];

		raw_init(&pl);
		raw_byte(&pl, (uint8_t)c);
		snprintk(what, sizeof(what), "code %02X alone", c);
		parse_ok(pl.b, pl.n, "", what);
		raw_str(&pl, "abc");
		snprintk(what, sizeof(what), "code %02X abc", c);
		parse_ok(pl.b, pl.n, "", what);
	}
}

ZTEST(ndef_wkt_uri, test_parse_prefix_does_not_point_into_the_payload)
{
	/* ndef_wkt.h: the prefix is a constant string, valid after the payload changes. */
	struct nfcs_ndef_uri u;
	uint8_t p[] = {0x06, 'a', '@', 'b'};

	zassert_ok(nfcs_ndef_uri_parse(p, sizeof(p), &u, NULL));
	memset(p, 0, sizeof(p));
	zassert_str_equal(u.prefix, "mailto:");
}

ZTEST(ndef_wkt_uri, test_parse_empty_field_passes)
{
	/* ndef_wkt.h, CHOSEN: an empty URI field passes, field NULL. */
	static const uint8_t p[] = {0x23};

	parse_ok(p, sizeof(p), "urn:nfc:", "23");
}

ZTEST(ndef_wkt_uri, test_parse_octets_0x20_and_0x7f_pass)
{
	/* URI 3.2.3: the discard rule covers 0 to 31 only, so 32 and 127 pass. */
	static const uint8_t a[] = {0x00, 0x7F};
	static const uint8_t b[] = {0x00, 0x20};

	parse_ok(a, sizeof(a), "", "00 7F");
	parse_ok(b, sizeof(b), "", "00 20");
}

ZTEST(ndef_wkt_uri, test_parse_field_with_its_own_scheme)
{
	/* ndef_wkt.h: a scheme after a code that is not 0x00 is given as it is. */
	raw_byte(&pl, 0x01);
	raw_str(&pl, "http://x");
	parse_ok(pl.b, pl.n, "http://www.", "01 http://x");
}

ZTEST(ndef_wkt_uri, test_parse_control_octets)
{
	/* ndef_wkt.h check 3, URI 3.2.3: each octet 0 to 31 is a fault at its offset. */
	static const uint8_t tel[] = {0x05, '+', '3', 0x0A, '5'};
	static const uint8_t nul[] = {0x03, 0x00};

	parse_fault(tel, sizeof(tel), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 3U, "05 +3 0A 5");
	parse_fault(nul, sizeof(nul), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 1U, "03 00");

	for (unsigned int v = 0U; v <= DOC_URI_CTRL_MAX; v++) {
		char what[16];

		raw_init(&pl);
		raw_byte(&pl, 0x00);
		raw_str(&pl, "ab");
		raw_byte(&pl, (uint8_t)v);
		raw_str(&pl, "c");
		snprintk(what, sizeof(what), "ab %02X c", v);
		parse_fault(pl.b, pl.n, NFCS_NDEF_WKT_FAULT_URI_CONTROL, 3U, what);
	}
}

ZTEST(ndef_wkt_uri, test_parse_control_octet_first_and_last)
{
	/* ndef_wkt.h: the offset is that of the first such octet, at least 1. */
	static const uint8_t first[] = {0x00, 0x1F, 'a'};
	static const uint8_t last[] = {0x00, 'a', 'b', 0x01};
	static const uint8_t two[] = {0x00, 'a', 0x1F, 0x01};

	parse_fault(first, sizeof(first), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 1U, "first");
	parse_fault(last, sizeof(last), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 3U, "last");
	parse_fault(two, sizeof(two), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 2U, "two");
}

ZTEST(ndef_wkt_uri, test_parse_control_checked_before_utf8)
{
	/* ndef_wkt.h check 3 before 4, CHOSEN: the whole field for 0 to 31 first. */
	static const uint8_t a[] = {0x00, 0xC0, 0x80, 'x', 0x0A};
	static const uint8_t b[] = {0x00, 0x80, 0x01};

	parse_fault(a, sizeof(a), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 4U, "C0 80 x 0A");
	parse_fault(b, sizeof(b), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 2U, "80 01");
}

ZTEST(ndef_wkt_uri, test_parse_rfu_codes_control_octets)
{
	/*
	 * URI 3.2.2: an RFU code, 0x24 to 0xFF, is read as 0x00, which leaves the
	 * field to the rules of 3.2.3. ndef_wkt.h check 3: a control octet in the
	 * field of an RFU code is a fault at its offset, and comes before check 4.
	 * Tried with the lowest and the highest RFU code.
	 */
	static const uint8_t codes[] = {DOC_URI_RFU_LOW, 0xFFU};

	for (size_t i = 0U; i < ARRAY_SIZE(codes); i++) {
		const uint8_t c = codes[i];
		const uint8_t nul[] = {c, 0x00};
		const uint8_t last[] = {c, 'a', 'b', 0x1F};
		const uint8_t mid[] = {c, 'x', 0x0D, 'y'};
		const uint8_t both[] = {c, 0x80, 0x01};
		char what[24];

		snprintk(what, sizeof(what), "%02X 00", c);
		parse_fault(nul, sizeof(nul), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 1U, what);
		snprintk(what, sizeof(what), "%02X a b 1F", c);
		parse_fault(last, sizeof(last), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 3U, what);
		snprintk(what, sizeof(what), "%02X x 0D y", c);
		parse_fault(mid, sizeof(mid), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 2U, what);
		snprintk(what, sizeof(what), "%02X 80 01", c);
		parse_fault(both, sizeof(both), NFCS_NDEF_WKT_FAULT_URI_CONTROL, 2U, what);
	}
}

ZTEST(ndef_wkt_uri, test_parse_empty_payload)
{
	/* ndef_wkt.h check 2: no identifier code (URI Table 2). */
	static const uint8_t p[1] = {0x01};

	parse_fault(NULL, 0U, NFCS_NDEF_WKT_FAULT_EMPTY, 0U, "(NULL, 0)");
	parse_fault(p, 0U, NFCS_NDEF_WKT_FAULT_EMPTY, 0U, "(p, 0)");
}

ZTEST(ndef_wkt_uri, test_parse_wrong_arguments)
{
	/* ndef_wkt.h check 1, before checks 2 to 4; err is not written. */
	static const uint8_t p[] = {0x01, 'x'};
	static const uint8_t bad[] = {0x00, 0x0A};
	struct nfcs_ndef_uri u;
	struct nfcs_ndef_wkt_error err;
	struct nfcs_ndef_wkt_error err0;

	memset(&err, TEST_SENTINEL, sizeof(err));
	memcpy(&err0, &err, sizeof(err));
	zassert_equal(nfcs_ndef_uri_parse(NULL, 1U, &u, &err), -EINVAL);
	zassert_equal(nfcs_ndef_uri_parse(p, sizeof(p), NULL, &err), -EINVAL);
	zassert_equal(nfcs_ndef_uri_parse(NULL, 0U, NULL, &err), -EINVAL);
	zassert_equal(nfcs_ndef_uri_parse(bad, sizeof(bad), NULL, &err), -EINVAL);
	zassert_mem_equal(&err, &err0, sizeof(err), "err written on -EINVAL");
}

/* --- Build helpers. ------------------------------------------------------------------------ */

/* Build @p uri and check it gives exactly @p want; nothing after it in buf may change. */
static void build_ok(size_t cap, const char *uri, const uint8_t *want, size_t want_len,
		     const char *what)
{
	size_t len = 0x5A5AU;
	int ret;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	ret = nfcs_ndef_uri_build(buf, cap, &len, uri);
	zassert_equal(ret, 0, "%s: returned %d", what, ret);
	zassert_equal(len, want_len, "%s: %zu octets, not %zu", what, len, want_len);
	zassert_mem_equal(buf, want, want_len, "%s: bytes differ (code %02X)", what, buf[0]);
	/* URI 3.2.2: an RFU code is never written. */
	zassert_true(buf[0] < DOC_URI_RFU_LOW, "%s: RFU code %02X", what, buf[0]);
	for (size_t i = want_len; i < sizeof(buf); i++) {
		zassert_equal(buf[i], TEST_SENTINEL, "%s: wrote at %zu", what, i);
	}
}

/* Build @p uri and check it gives code @p code and then the octets of @p rest. */
static void build_code(const char *uri, uint8_t code, const char *rest, const char *what)
{
	struct raw_pl want;

	raw_init(&want);
	raw_byte(&want, code);
	raw_str(&want, rest);
	build_ok(sizeof(buf), uri, want.b, want.n, what);
}

/* Build and check -EINVAL: neither buf nor *len changes. */
static void build_einval(uint8_t *b, size_t cap, bool with_len, const char *uri, const char *what)
{
	size_t len = 0x5A5AU;
	int ret;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	memcpy(snap, buf, sizeof(buf));
	ret = nfcs_ndef_uri_build(b, cap, with_len ? &len : NULL, uri);
	zassert_equal(ret, -EINVAL, "%s: returned %d", what, ret);
	zassert_equal(len, 0x5A5AU, "%s: *len written on -EINVAL", what);
	zassert_mem_equal(buf, snap, sizeof(buf), "%s: buf changed", what);
}

/* Build and check -EMSGSIZE with *len @p need; buf does not change. */
static void build_emsgsize(size_t cap, const char *uri, size_t need, const char *what)
{
	size_t len = 0x5A5AU;
	int ret;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	memcpy(snap, buf, sizeof(buf));
	ret = nfcs_ndef_uri_build(buf, cap, &len, uri);
	zassert_equal(ret, -EMSGSIZE, "%s: returned %d", what, ret);
	zassert_equal(len, need, "%s: *len %zu, not %zu", what, len, need);
	zassert_mem_equal(buf, snap, sizeof(buf), "%s: buf changed", what);
}

/* --- nfcs_ndef_uri_build(). ---------------------------------------------------------------- */

ZTEST(ndef_wkt_uri, test_build_examples_of_appendix_a)
{
	/* URI Tables 4 to 6 and the 3.2.2 example, byte for byte. */
	build_ok(sizeof(buf), "http://www.nfc.com", &t4_record[4], sizeof(t4_record) - 4U,
		 "Table 4");
	build_ok(sizeof(buf), "tel:+35891234567", t5_payload, sizeof(t5_payload), "Table 5");
	build_ok(sizeof(buf), "mms://example.com/download.wmv", t6_payload, sizeof(t6_payload),
		 "Table 6");
	build_code("https://www.nfc-forum.org", 0x02, "nfc-forum.org", "3.2.2 example");
}

ZTEST(ndef_wkt_uri, test_build_table4_as_a_record)
{
	/*
	 * URI Table 4 whole: the payload built here, appended with TNF 0x01 and
	 * TYPE "U" (ndef_wkt.h), gives the 12 octets of A.1 (NDEF 3.2, Figures 3
	 * and 4, Table 1; URI 3.2.1 for the name).
	 */
	static uint8_t msg[32];
	size_t plen = 0U;
	size_t mlen = 0U;
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
					   .type = NFCS_NDEF_WKT_URI};

	zassert_ok(nfcs_ndef_uri_build(buf, sizeof(buf), &plen, "http://www.nfc.com"));
	rec.payload = buf;
	rec.payload_len = (uint32_t)plen;
	zassert_ok(nfcs_ndef_append(msg, sizeof(msg), &mlen, &rec));
	zassert_equal(mlen, sizeof(t4_record), "%zu octets", mlen);
	zassert_mem_equal(msg, t4_record, sizeof(t4_record));
}

ZTEST(ndef_wkt_uri, test_build_every_code_of_table_3)
{
	/*
	 * URI 3.2.2: Table 3 is used to encode. Each string 0x01 to 0x23, with
	 * "z" after it, gives its own code (no other string starts the result);
	 * the string alone gives a payload of the code alone (ndef_wkt.h).
	 */
	for (unsigned int c = 1U; c < DOC_URI_CODES; c++) {
		char uri[40];
		char what[24];

		snprintk(uri, sizeof(uri), "%sz", doc_uri_prefix[c]);
		snprintk(what, sizeof(what), "code %02X + z", c);
		build_code(uri, (uint8_t)c, "z", what);
		snprintk(what, sizeof(what), "code %02X alone", c);
		build_code(doc_uri_prefix[c], (uint8_t)c, "", what);
	}
}

ZTEST(ndef_wkt_uri, test_build_code_0x00_when_no_string_matches)
{
	/* URI 3.2.2, ndef_wkt.h: no string of Table 3 starts the URI, so 0x00 and all of it. */
	build_code("x", 0x00, "x", "x");
	build_code("mms://example.com", 0x00, "mms://example.com", "mms");
	build_code("http:/", 0x00, "http:/", "http:/ (short of 0x03)");
	build_code("te", 0x00, "te", "te");
	build_code("urn", 0x00, "urn", "urn");
}

ZTEST(ndef_wkt_uri, test_build_match_is_case_sensitive)
{
	/* ndef_wkt.h, CHOSEN: octet for octet with case. */
	build_code("HTTP://www.x", 0x00, "HTTP://www.x", "HTTP://www.x");
	build_code("Tel:1", 0x00, "Tel:1", "Tel:1");
	build_code("http://WWW.x", 0x03, "WWW.x", "http://WWW.x");
	build_code("URN:nfc:x", 0x00, "URN:nfc:x", "URN:nfc:x");
}

ZTEST(ndef_wkt_uri, test_build_longest_string_wins)
{
	/* ndef_wkt.h, CHOSEN: the longest Table 3 string that starts the URI (URI 3.2.2). */
	build_code("urn:nfc:wkt:T", 0x23, "wkt:T", "urn:nfc: over urn:");
	build_code("urn:epc:id:x", 0x1E, "x", "urn:epc:id: over urn:epc: and urn:");
	build_code("urn:epc:tag:x", 0x1F, "x", "urn:epc:tag:");
	build_code("urn:epc:pat:x", 0x20, "x", "urn:epc:pat:");
	build_code("urn:epc:raw:x", 0x21, "x", "urn:epc:raw:");
	build_code("urn:epc:id", 0x22, "id", "urn:epc:id short of 0x1E");
	build_code("urn:epc:x", 0x22, "x", "urn:epc:");
	build_code("urn:nfc", 0x13, "nfc", "urn:nfc short of 0x23");
	build_code("urn:x", 0x13, "x", "urn:");
	build_code("ftp://ftp.x", 0x08, "x", "ftp://ftp. over ftp://");
	build_code("ftp://anonymous:anonymous@h", 0x07, "h", "anonymous over ftp://");
	build_code("ftp://anonymous:anonymous", 0x0D, "anonymous:anonymous", "short of 0x07");
	build_code("ftp://h", 0x0D, "h", "ftp://");
	build_code("http://www.x", 0x01, "x", "http://www. over http://");
	build_code("http://www", 0x03, "www", "http://www short of 0x01");
	build_code("https://www.x", 0x02, "x", "https://www. over https://");
	build_code("https://ww", 0x04, "ww", "https://ww short of 0x02");
	build_code("sips:x", 0x16, "x", "sips: (sip: does not start it)");
	build_code("sip:x", 0x15, "x", "sip:");
	build_code("tftp:x", 0x17, "x", "tftp:");
	build_code("ftps://x", 0x09, "x", "ftps://");
}

ZTEST(ndef_wkt_uri, test_build_uri_3_2_3_example)
{
	/* URI 3.2.3: "http://www.hääyö.com/" in UTF-8, prefix 0x01, written with no conversion. */
	static const uint8_t want[] = {0x01, 'h',  0xC3, 0xA4, 0xC3, 0xA4, 'y',
				       0xC3, 0xB6, '.',  'c',  'o',  'm',  '/'};

	build_ok(sizeof(buf), "http://www.h\xC3\xA4\xC3\xA4y\xC3\xB6.com/", want, sizeof(want),
		 "haayo");
}

ZTEST(ndef_wkt_uri, test_build_octets_0x20_and_0x7f_pass)
{
	/* URI 3.2.3: 0 to 31 only. */
	build_code("a\x7Fz", 0x00, "a\x7Fz", "7F");
	build_code("a b", 0x00, "a b", "20");
}

ZTEST(ndef_wkt_uri, test_build_control_octets)
{
	/* ndef_wkt.h check 2: any octet 0x01 to 0x1F (URI 3.2.3), wherever it is. */
	for (unsigned int v = 0x01U; v <= DOC_URI_CTRL_MAX; v++) {
		char mid[4] = {'a', (char)v, 'b', '\0'};
		char last[3] = {'a', (char)v, '\0'};
		char after[16];
		char what[24];

		snprintk(what, sizeof(what), "a %02X b", v);
		build_einval(buf, sizeof(buf), true, mid, what);
		snprintk(what, sizeof(what), "a %02X", v);
		build_einval(buf, sizeof(buf), true, last, what);
		/* After a Table 3 string, so in what becomes the field. */
		snprintk(after, sizeof(after), "tel:%c", (char)v);
		snprintk(what, sizeof(what), "tel: %02X", v);
		build_einval(buf, sizeof(buf), true, after, what);
	}
	build_einval(buf, sizeof(buf), true, "a\tb", "a TAB b");
	build_einval(buf, sizeof(buf), true, "\x1f", "1F alone");
}

ZTEST(ndef_wkt_uri, test_build_wrong_arguments)
{
	/* ndef_wkt.h check 1. */
	build_einval(NULL, sizeof(buf), true, "x", "buf NULL");
	build_einval(buf, sizeof(buf), false, "x", "len NULL");
	build_einval(buf, sizeof(buf), true, NULL, "uri NULL");
	build_einval(buf, sizeof(buf), true, "", "uri \"\"");
}

ZTEST(ndef_wkt_uri, test_build_buffer_too_small)
{
	/* ndef_wkt.h check 4: "http://www.nfc.com" needs 8 octets (URI Table 4). */
	static const uint8_t tel_alone[] = {0x05};

	build_emsgsize(7U, "http://www.nfc.com", 8U, "cap 7");
	build_emsgsize(0U, "http://www.nfc.com", 8U, "cap 0");
	build_ok(8U, "http://www.nfc.com", &t4_record[4], 8U, "cap 8");
	build_ok(9U, "http://www.nfc.com", &t4_record[4], 8U, "cap 9");
	/* A payload of the code alone needs 1 (URI Table 3: "tel:" is 0x05). */
	build_emsgsize(0U, "tel:", 1U, "tel: cap 0");
	build_ok(1U, "tel:", tel_alone, sizeof(tel_alone), "tel: cap 1");
}

ZTEST(ndef_wkt_uri, test_build_checks_arguments_before_space)
{
	/* ndef_wkt.h: checks 1 to 3 come before check 4, so cap 0 still gives -EINVAL. */
	build_einval(buf, 0U, true, "", "\"\", cap 0");
	build_einval(buf, 0U, true, "a\nb", "control, cap 0");
	build_einval(buf, 0U, true, "a\x80", "bad UTF-8, cap 0");
	build_einval(buf, 0U, true, "x\xC0\x80\x0A", "both, cap 0");
	build_einval(buf, sizeof(buf), true, "x\xC0\x80\x0A", "both");
}

ZTEST_SUITE(ndef_wkt_uri, NULL, NULL, before, NULL, NULL);
