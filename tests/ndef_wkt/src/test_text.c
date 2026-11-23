/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Text RTD 1.0 (NFCForum-TS-RTD_Text_1.0, 2006-07-24) sections 3.2.1, 3.3,
 *          3.4, Tables 2, 3 and 4; NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24)
 *          sections 3.2, 3.2.6, 3.2.9, Figures 3 and 4, Table 1; include/nfc_stack/ndef_wkt.h
 *          (the contract under test)
 */

/* nfcs_ndef_text_parse() and nfcs_ndef_text_build(): every return code, the order of the checks,
 * the boundaries of the language code length, and the bytes of TEXT Table 4.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ndef.h>
#include <nfc_stack/ndef_wkt.h>

#include "common.h"

/* The payload of TEXT Table 4: status 0x02, "en", "Hello, world!" (16 octets). */
static const uint8_t table4_payload[] = {0x02, 'e', 'n', 'H', 'e', 'l', 'l', 'o',
					 ',',  ' ', 'w', 'o', 'r', 'l', 'd', '!'};

/* TEXT Table 4 as a whole record: flags MB ME SR and TNF 0x01 (NDEF 3.2, Figure 4, Table 1),
 * TYPE_LENGTH 0x01, PAYLOAD_LENGTH 0x10, TYPE "T" 0x54 (TEXT 3.2.1), then the payload.
 */
static const uint8_t table4_record[] = {0xD1, 0x01, 0x10, 0x54, 0x02, 'e', 'n', 'H', 'e', 'l',
					'l',  'o',  ',',  ' ',  'w',  'o', 'r', 'l', 'd', '!'};

static uint8_t buf[TEST_BUF];
static uint8_t snap[TEST_BUF];
static struct raw_pl pl;

static void before(void *f)
{
	ARG_UNUSED(f);
	memset(buf, TEST_SENTINEL, sizeof(buf));
	raw_init(&pl);
}

/* --- Parse helpers. ------------------------------------------------------------------------ */

/* Parse and check that it passes with the given fields; err must stay as it was. */
static void parse_ok(const uint8_t *p, size_t n, enum nfcs_ndef_text_enc enc, size_t lang_off,
		     uint8_t lang_len, const char *what)
{
	struct nfcs_ndef_text t;
	struct nfcs_ndef_wkt_error err;
	struct nfcs_ndef_wkt_error err0;
	size_t text_len = n - lang_len - 1U; /* m, TEXT 3.2.1 */
	int ret;

	memset(&t, TEST_SENTINEL, sizeof(t));
	memset(&err, TEST_SENTINEL, sizeof(err));
	memcpy(&err0, &err, sizeof(err));
	ret = nfcs_ndef_text_parse(p, n, &t, &err);
	zassert_equal(ret, 0, "%s: returned %d", what, ret);
	zassert_mem_equal(&err, &err0, sizeof(err), "%s: err written on success", what);
	zassert_equal(t.enc, enc, "%s: enc %d", what, (int)t.enc);
	zassert_equal(t.lang_len, lang_len, "%s: lang_len %u", what, t.lang_len);
	if (lang_len == 0U) {
		zassert_is_null(t.lang, "%s: lang not NULL", what);
	} else {
		zassert_equal_ptr(t.lang, &p[lang_off], "%s: lang does not point at offset 1",
				  what);
	}
	zassert_equal(t.text_len, text_len, "%s: text_len %zu, not %zu", what, t.text_len,
		      text_len);
	if (text_len == 0U) {
		zassert_is_null(t.text, "%s: text not NULL", what);
	} else {
		zassert_equal_ptr(t.text, &p[1U + lang_len], "%s: text does not follow lang", what);
	}
}

/* Parse and check -EPROTO with @p fault at offset 0; *text must stay as it was. */
static void parse_fault(const uint8_t *p, size_t n, enum nfcs_ndef_wkt_fault fault,
			const char *what)
{
	struct nfcs_ndef_text t;
	struct nfcs_ndef_text t0;
	struct nfcs_ndef_wkt_error err;
	int ret;

	memset(&t, TEST_SENTINEL, sizeof(t));
	memcpy(&t0, &t, sizeof(t));
	memset(&err, TEST_SENTINEL, sizeof(err));
	ret = nfcs_ndef_text_parse(p, n, &t, &err);
	zassert_equal(ret, -EPROTO, "%s: returned %d", what, ret);
	zassert_equal(err.fault, fault, "%s: fault %d, not %d", what, (int)err.fault, (int)fault);
	zassert_equal(err.offset, 0U, "%s: offset %zu", what, err.offset);
	zassert_mem_equal(&t, &t0, sizeof(t), "%s: text written on error", what);

	/* err may be NULL (ndef_wkt.h). */
	ret = nfcs_ndef_text_parse(p, n, &t, NULL);
	zassert_equal(ret, -EPROTO, "%s, err NULL: returned %d", what, ret);
}

/* --- nfcs_ndef_text_parse(). --------------------------------------------------------------- */

ZTEST(ndef_wkt_text, test_parse_table4_example)
{
	/* TEXT Table 4: UTF-8, "en", 13 octets of text. */
	parse_ok(table4_payload, sizeof(table4_payload), NFCS_NDEF_TEXT_UTF8, 1U, 2U, "Table 4");
}

ZTEST(ndef_wkt_text, test_parse_utf16_with_bom_kept)
{
	/* TEXT Table 3 bit 7 set: UTF-16. TEXT 3.4: the BOM is tolerated, so it stays in text. */
	static const uint8_t p[] = {0x82, 'e', 'n', 0xFE, 0xFF, 0x00, 0x48};
	struct nfcs_ndef_text t;

	parse_ok(p, sizeof(p), NFCS_NDEF_TEXT_UTF16, 1U, 2U, "UTF-16 BOM");
	zassert_ok(nfcs_ndef_text_parse(p, sizeof(p), &t, NULL));
	zassert_equal(t.text_len, 4U);
	zassert_mem_equal(t.text, &p[3], 4U);
}

ZTEST(ndef_wkt_text, test_parse_utf16_little_endian_bom_kept)
{
	/* TEXT 3.4: a BOM is not an error, whatever it says; ndef_wkt.h: nothing is transcoded. */
	static const uint8_t p[] = {0x82, 'e', 'n', 0xFF, 0xFE, 0x48, 0x00};

	parse_ok(p, sizeof(p), NFCS_NDEF_TEXT_UTF16, 1U, 2U, "UTF-16 LE BOM");
}

ZTEST(ndef_wkt_text, test_parse_rfu_bit6_is_ignored)
{
	/* TEXT 3.2.1: an RFU bit is ignored, so bit 6 set changes nothing. */
	static const uint8_t a[] = {0x42, 'e', 'n', 'a'};
	static const uint8_t b[] = {0xC2, 'e', 'n'};

	parse_ok(a, sizeof(a), NFCS_NDEF_TEXT_UTF8, 1U, 2U, "42 en a");
	parse_ok(b, sizeof(b), NFCS_NDEF_TEXT_UTF16, 1U, 2U, "C2 en");
}

ZTEST(ndef_wkt_text, test_parse_every_status_byte)
{
	/*
	 * TEXT Table 3: encoding from bit 7, bit 6 ignored (3.2.1), language
	 * length from the mask 0x3F (3.3); text length m from 3.2.1. A payload
	 * of 66 octets holds every length 0 to 63 with text left over.
	 */
	for (unsigned int s = 0U; s <= 0xFFU; s++) {
		uint8_t n = (uint8_t)(s & DOC_TEXT_LANG_MASK);
		enum nfcs_ndef_text_enc enc =
			((s & DOC_TEXT_UTF16) != 0U) ? NFCS_NDEF_TEXT_UTF16 : NFCS_NDEF_TEXT_UTF8;
		char what[24];

		raw_init(&pl);
		raw_byte(&pl, (uint8_t)s);
		for (size_t i = 0U; i < 65U; i++) {
			raw_byte(&pl, (uint8_t)('A' + (i % 26U)));
		}
		snprintk(what, sizeof(what), "status %02X", s);
		parse_ok(pl.b, pl.n, enc, 1U, n, what);
	}
}

ZTEST(ndef_wkt_text, test_parse_language_length_zero_passes)
{
	/* ndef_wkt.h, CHOSEN: length 0 is given as it is, lang NULL, the text still found. */
	static const uint8_t only[] = {0x00};
	static const uint8_t with_text[] = {0x00, 'a', 'b', 'c'};
	static const uint8_t utf16[] = {0x80, 0x00, 0x41};

	parse_ok(only, sizeof(only), NFCS_NDEF_TEXT_UTF8, 1U, 0U, "00");
	parse_ok(with_text, sizeof(with_text), NFCS_NDEF_TEXT_UTF8, 1U, 0U, "00 abc");
	parse_ok(utf16, sizeof(utf16), NFCS_NDEF_TEXT_UTF16, 1U, 0U, "80 00 41");
}

ZTEST(ndef_wkt_text, test_parse_language_that_fills_the_payload)
{
	/* TEXT 3.2.1: m = len - n - 1 = 0, an empty text (passes, ndef_wkt.h). */
	static const uint8_t en[] = {0x02, 'e', 'n'};

	parse_ok(en, sizeof(en), NFCS_NDEF_TEXT_UTF8, 1U, 2U, "02 en");

	/* 63, the largest length (TEXT 3.3, 6 bits), with exactly 63 octets after. */
	raw_byte(&pl, 0x3F);
	raw_fill(&pl, 'a', 63U);
	parse_ok(pl.b, pl.n, NFCS_NDEF_TEXT_UTF8, 1U, 63U, "3F + 63");

	/* One octet more: one octet of text. */
	raw_byte(&pl, 'z');
	parse_ok(pl.b, pl.n, NFCS_NDEF_TEXT_UTF8, 1U, 63U, "3F + 64");
}

ZTEST(ndef_wkt_text, test_parse_language_past_the_payload)
{
	/* ndef_wkt.h check 3: the length of bits 5..0 is above len - 1 (TEXT Table 2, 3.3). */
	static const uint8_t one[] = {0x01};
	static const uint8_t three_en[] = {0x03, 'e', 'n'};

	parse_fault(one, sizeof(one), NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED, "01");
	parse_fault(three_en, sizeof(three_en), NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED, "03 en");

	raw_byte(&pl, 0x3F);
	raw_fill(&pl, 'a', 62U);
	parse_fault(pl.b, pl.n, NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED, "3F + 62");

	/* The same with bit 7 and bit 6 set: the length is still bits 5..0 only (TEXT 3.3). */
	pl.b[0] = 0xFF;
	parse_fault(pl.b, pl.n, NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED, "FF + 62");
}

ZTEST(ndef_wkt_text, test_parse_empty_payload)
{
	/* ndef_wkt.h check 2: no status byte (TEXT Table 2). */
	static const uint8_t p[1] = {0x02};

	parse_fault(NULL, 0U, NFCS_NDEF_WKT_FAULT_EMPTY, "(NULL, 0)");
	parse_fault(p, 0U, NFCS_NDEF_WKT_FAULT_EMPTY, "(p, 0)");
}

ZTEST(ndef_wkt_text, test_parse_wrong_arguments)
{
	/* ndef_wkt.h check 1, before checks 2 and 3. err is not written. */
	static const uint8_t p[] = {0x02, 'e', 'n'};
	static const uint8_t bad[] = {0x05};
	struct nfcs_ndef_text t;
	struct nfcs_ndef_wkt_error err;
	struct nfcs_ndef_wkt_error err0;

	memset(&err, TEST_SENTINEL, sizeof(err));
	memcpy(&err0, &err, sizeof(err));
	zassert_equal(nfcs_ndef_text_parse(NULL, 1U, &t, &err), -EINVAL);
	zassert_equal(nfcs_ndef_text_parse(p, sizeof(p), NULL, &err), -EINVAL);
	/* Check 1 before check 2: text NULL with len 0 is -EINVAL, not EMPTY. */
	zassert_equal(nfcs_ndef_text_parse(NULL, 0U, NULL, &err), -EINVAL);
	/* Check 1 before check 3. */
	zassert_equal(nfcs_ndef_text_parse(bad, sizeof(bad), NULL, &err), -EINVAL);
	zassert_mem_equal(&err, &err0, sizeof(err), "err written on -EINVAL");
}

ZTEST(ndef_wkt_text, test_parse_does_not_check_content)
{
	/*
	 * ndef_wkt.h: neither the language code nor the text is checked. TEXT
	 * 3.2.1 leaves control characters to the display, and names no reader
	 * action for markup or for bad UTF-8; a non-ASCII language octet is
	 * not checked when reading.
	 */
	static const uint8_t p[] = {0x02, 0x80, 0xFF, 0x00, 0x09, 0x0D, 0x0A, 0xC0,
				    0x80, '<',  'b',  '>',  0xED, 0xA0, 0x80};

	parse_ok(p, sizeof(p), NFCS_NDEF_TEXT_UTF8, 1U, 2U, "content");
}

/* --- Build helpers. ------------------------------------------------------------------------ */

/* Build and check that it gives exactly @p want; nothing after it in buf may change. */
static void build_ok(size_t cap, const struct nfcs_ndef_new_text *nt, const uint8_t *want,
		     size_t want_len, const char *what)
{
	size_t len = 0x5A5AU;
	int ret;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	ret = nfcs_ndef_text_build(buf, cap, &len, nt);
	zassert_equal(ret, 0, "%s: returned %d", what, ret);
	zassert_equal(len, want_len, "%s: %zu octets, not %zu", what, len, want_len);
	zassert_mem_equal(buf, want, want_len, "%s: bytes differ", what);
	for (size_t i = want_len; i < sizeof(buf); i++) {
		zassert_equal(buf[i], TEST_SENTINEL, "%s: wrote at %zu", what, i);
	}
}

/* Build and check -EINVAL: neither buf nor *len changes. */
static void build_einval(uint8_t *b, size_t cap, size_t *lenp, const struct nfcs_ndef_new_text *nt,
			 const char *what)
{
	size_t len = 0x5A5AU;
	int ret;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	memcpy(snap, buf, sizeof(buf));
	if (lenp != NULL) {
		lenp = &len;
	}
	ret = nfcs_ndef_text_build(b, cap, lenp, nt);
	zassert_equal(ret, -EINVAL, "%s: returned %d", what, ret);
	zassert_equal(len, 0x5A5AU, "%s: *len written on -EINVAL", what);
	zassert_mem_equal(buf, snap, sizeof(buf), "%s: buf changed", what);
}

/* Build and check -EMSGSIZE with *len @p need; buf does not change. */
static void build_emsgsize(size_t cap, const struct nfcs_ndef_new_text *nt, size_t need,
			   const char *what)
{
	size_t len = 0x5A5AU;
	int ret;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	memcpy(snap, buf, sizeof(buf));
	ret = nfcs_ndef_text_build(buf, cap, &len, nt);
	zassert_equal(ret, -EMSGSIZE, "%s: returned %d", what, ret);
	zassert_equal(len, need, "%s: *len %zu, not %zu", what, len, need);
	zassert_mem_equal(buf, snap, sizeof(buf), "%s: buf changed", what);
}

static const uint8_t hello[] = {'H', 'e', 'l', 'l', 'o', ',', ' ', 'w', 'o', 'r', 'l', 'd', '!'};

/* --- nfcs_ndef_text_build(). --------------------------------------------------------------- */

ZTEST(ndef_wkt_text, test_build_table4_example)
{
	/* TEXT Table 4: 02 "en" "Hello, world!", 16 octets; bit 6 written 0 (TEXT 3.2.1). */
	const struct nfcs_ndef_new_text nt = {
		.enc = NFCS_NDEF_TEXT_UTF8, .lang = "en", .text = hello, .text_len = sizeof(hello)};

	build_ok(sizeof(buf), &nt, table4_payload, sizeof(table4_payload), "Table 4");
}

ZTEST(ndef_wkt_text, test_build_table4_as_a_record)
{
	/*
	 * TEXT Table 4 whole: the payload built here, appended with TNF 0x01 and
	 * TYPE "T" (ndef_wkt.h), gives D1 01 10 54 and the payload (NDEF 3.2,
	 * Figures 3 and 4, Table 1; TEXT 3.2.1 for the name).
	 */
	const struct nfcs_ndef_new_text nt = {
		.enc = NFCS_NDEF_TEXT_UTF8, .lang = "en", .text = hello, .text_len = sizeof(hello)};
	static uint8_t msg[64];
	size_t plen = 0U;
	size_t mlen = 0U;
	struct nfcs_ndef_new_record rec = {.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
					   .type = NFCS_NDEF_WKT_TEXT};

	zassert_ok(nfcs_ndef_text_build(buf, sizeof(buf), &plen, &nt));
	rec.payload = buf;
	rec.payload_len = (uint32_t)plen;
	zassert_ok(nfcs_ndef_append(msg, sizeof(msg), &mlen, &rec));
	zassert_equal(mlen, sizeof(table4_record), "%zu octets", mlen);
	zassert_mem_equal(msg, table4_record, sizeof(table4_record));
}

ZTEST(ndef_wkt_text, test_build_utf16)
{
	/* TEXT Table 3: bit 7 set for UTF-16; the text is written as it is (ndef_wkt.h). */
	static const uint8_t t16[] = {0x00, 0x41};
	static const uint8_t want[] = {0x82, 'e', 'n', 0x00, 0x41};
	const struct nfcs_ndef_new_text nt = {
		.enc = NFCS_NDEF_TEXT_UTF16, .lang = "en", .text = t16, .text_len = sizeof(t16)};

	build_ok(sizeof(buf), &nt, want, sizeof(want), "UTF-16");
}

ZTEST(ndef_wkt_text, test_build_every_language_length)
{
	/*
	 * TEXT Table 3: status = bit 7 for the encoding, bit 6 zero (3.2.1),
	 * bits 5..0 the length, 1 to 63 (3.3); then the code and the text
	 * (Table 2).
	 */
	static char lang[DOC_TEXT_LANG_MAX + 1U];
	static uint8_t want[TEST_BUF];

	for (unsigned int e = 0U; e < 2U; e++) {
		for (size_t n = 1U; n <= DOC_TEXT_LANG_MAX; n++) {
			const struct nfcs_ndef_new_text nt = {
				.enc = (e == 0U) ? NFCS_NDEF_TEXT_UTF8 : NFCS_NDEF_TEXT_UTF16,
				.lang = lang,
				.text = (const uint8_t *)"xy",
				.text_len = 2U};
			char what[24];

			for (size_t i = 0U; i < n; i++) {
				lang[i] = (char)('a' + (i % 26U));
			}
			lang[n] = '\0';
			want[0] = (uint8_t)(((e == 0U) ? 0U : DOC_TEXT_UTF16) | n);
			memcpy(&want[1], lang, n);
			want[1U + n] = 'x';
			want[2U + n] = 'y';
			snprintk(what, sizeof(what), "enc %u lang %zu", e, n);
			build_ok(sizeof(buf), &nt, want, n + 3U, what);
			zassert_equal(buf[0] & DOC_TEXT_RFU, 0U, "%s: bit 6 set", what);
		}
	}
}

ZTEST(ndef_wkt_text, test_build_language_of_0_or_64_octets)
{
	/* ndef_wkt.h check 2: 1 to 63 octets (TEXT 3.3: present, 6 bits). */
	static char lang64[65];
	struct nfcs_ndef_new_text nt = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = ""};
	size_t len;

	build_einval(buf, sizeof(buf), &len, &nt, "lang \"\"");
	memset(lang64, 'a', 64U);
	lang64[64] = '\0';
	nt.lang = lang64;
	build_einval(buf, sizeof(buf), &len, &nt, "lang of 64");
}

ZTEST(ndef_wkt_text, test_build_language_octets)
{
	/* ndef_wkt.h check 2: each octet US-ASCII, 0x01 to 0x7F (TEXT Table 2). */
	for (unsigned int v = 0x01U; v <= 0xFFU; v++) {
		char lang[2] = {(char)v, '\0'};
		const struct nfcs_ndef_new_text nt = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = lang};
		const uint8_t want[] = {0x01, (uint8_t)v};
		char what[16];
		size_t len;

		snprintk(what, sizeof(what), "lang %02X", v);
		if (v <= 0x7FU) {
			build_ok(sizeof(buf), &nt, want, sizeof(want), what);
		} else {
			build_einval(buf, sizeof(buf), &len, &nt, what);
		}
	}
}

ZTEST(ndef_wkt_text, test_build_language_with_a_non_ascii_octet_inside)
{
	/* ndef_wkt.h check 2: every octet is checked, not the first only (TEXT Table 2). */
	const struct nfcs_ndef_new_text a = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = "\xC3\xA9"};
	const struct nfcs_ndef_new_text b = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = "en-\x80"};
	size_t len;

	build_einval(buf, sizeof(buf), &len, &a, "lang C3 A9");
	build_einval(buf, sizeof(buf), &len, &b, "lang en-80");
}

ZTEST(ndef_wkt_text, test_build_language_not_checked_against_rfc_3066)
{
	/* ndef_wkt.h: the RFC 3066 form is the caller's; TEXT 3.3 names "jp" and "en-UK". */
	static const uint8_t want_jp[] = {0x02, 'j', 'p'};
	static const uint8_t want_odd[] = {0x03, '?', ' ', '1'};
	const struct nfcs_ndef_new_text jp = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = "jp"};
	const struct nfcs_ndef_new_text odd = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = "? 1"};

	build_ok(sizeof(buf), &jp, want_jp, sizeof(want_jp), "jp");
	build_ok(sizeof(buf), &odd, want_odd, sizeof(want_odd), "? 1");
}

ZTEST(ndef_wkt_text, test_build_text_written_as_it_is)
{
	/*
	 * ndef_wkt.h: the text is not checked: a NUL, a lone LF, control
	 * octets, bad UTF-8, markup and a little-endian BOM are the caller's
	 * (TEXT 3.2.1, 3.4).
	 */
	static const uint8_t t[] = {0x00, 0x0A, 0x01, 0xC0, 0x80, '<', 'b', '>'};
	static const uint8_t want[] = {0x02, 'e', 'n', 0x00, 0x0A, 0x01, 0xC0, 0x80, '<', 'b', '>'};
	static const uint8_t le[] = {0xFF, 0xFE, 0x41, 0x00};
	static const uint8_t want_le[] = {0x82, 'e', 'n', 0xFF, 0xFE, 0x41, 0x00};
	const struct nfcs_ndef_new_text nt = {
		.enc = NFCS_NDEF_TEXT_UTF8, .lang = "en", .text = t, .text_len = sizeof(t)};
	const struct nfcs_ndef_new_text nt_le = {
		.enc = NFCS_NDEF_TEXT_UTF16, .lang = "en", .text = le, .text_len = sizeof(le)};

	build_ok(sizeof(buf), &nt, want, sizeof(want), "raw text");
	build_ok(sizeof(buf), &nt_le, want_le, sizeof(want_le), "UTF-16 LE BOM");
}

ZTEST(ndef_wkt_text, test_build_empty_text)
{
	/* ndef_wkt.h: text_len may be 0, text NULL or not. */
	static const uint8_t want[] = {0x02, 'e', 'n'};
	struct nfcs_ndef_new_text nt = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = "en"};

	build_ok(sizeof(buf), &nt, want, sizeof(want), "text NULL");
	nt.text = hello;
	build_ok(sizeof(buf), &nt, want, sizeof(want), "text not NULL, 0");
}

ZTEST(ndef_wkt_text, test_build_wrong_arguments)
{
	/* ndef_wkt.h check 1. */
	struct nfcs_ndef_new_text nt = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = "en"};
	size_t len;

	build_einval(NULL, sizeof(buf), &len, &nt, "buf NULL");
	build_einval(buf, sizeof(buf), NULL, &nt, "len NULL");
	build_einval(buf, sizeof(buf), &len, NULL, "text NULL");

	nt.lang = NULL;
	build_einval(buf, sizeof(buf), &len, &nt, "lang NULL");

	nt.lang = "en";
	nt.text = NULL;
	nt.text_len = 1U;
	build_einval(buf, sizeof(buf), &len, &nt, "text->text NULL, len 1");

	nt.text_len = 0U;
	nt.enc = (enum nfcs_ndef_text_enc)2;
	build_einval(buf, sizeof(buf), &len, &nt, "enc 2");
	nt.enc = (enum nfcs_ndef_text_enc)0x80;
	build_einval(buf, sizeof(buf), &len, &nt, "enc 0x80");
}

ZTEST(ndef_wkt_text, test_build_payload_length_limit)
{
	/*
	 * ndef_wkt.h check 3: 1 + language + text above 0xFFFFFFFF, the range of
	 * PAYLOAD_LENGTH (NDEF 3.2.9). With "en", text_len 0xFFFFFFFC gives
	 * exactly 0xFFFFFFFF, which passes check 3 and fails check 4; one more is
	 * refused. On a 32-bit build the sum wraps there. The text pointer is
	 * never read: neither case writes.
	 */
	static const uint8_t t[1];
	struct nfcs_ndef_new_text nt = {.enc = NFCS_NDEF_TEXT_UTF8, .lang = "en", .text = t};
	size_t len;

	nt.text_len = (size_t)(DOC_PAYLOAD_MAX - 3U);
	build_emsgsize(sizeof(buf), &nt, (size_t)DOC_PAYLOAD_MAX, "payload 0xFFFFFFFF");

	nt.text_len = (size_t)(DOC_PAYLOAD_MAX - 2U);
	build_einval(buf, sizeof(buf), &len, &nt, "payload 0x100000000");
	nt.text_len = SIZE_MAX;
	build_einval(buf, sizeof(buf), &len, &nt, "text_len SIZE_MAX");
	nt.text_len = SIZE_MAX - 2U;
	build_einval(buf, sizeof(buf), &len, &nt, "text_len SIZE_MAX - 2 (sum wraps to 0)");
}

ZTEST(ndef_wkt_text, test_build_payload_length_limit_with_63_octet_language)
{
	/* ndef_wkt.h check 3 counts the language: 1 + 63 + text, NDEF 3.2.9. */
	static const uint8_t t[1];
	static char lang[64];
	struct nfcs_ndef_new_text nt = {.enc = NFCS_NDEF_TEXT_UTF16, .lang = lang, .text = t};
	size_t len;

	memset(lang, 'a', 63U);
	lang[63] = '\0';
	nt.text_len = (size_t)(DOC_PAYLOAD_MAX - 64U);
	build_emsgsize(sizeof(buf), &nt, (size_t)DOC_PAYLOAD_MAX, "lang 63, payload 0xFFFFFFFF");
	nt.text_len = (size_t)(DOC_PAYLOAD_MAX - 63U);
	build_einval(buf, sizeof(buf), &len, &nt, "lang 63, payload 0x100000000");
}

ZTEST(ndef_wkt_text, test_build_buffer_too_small)
{
	/* ndef_wkt.h check 4: "en" "abc" needs 6 octets; *len holds it, buf unchanged. */
	static const uint8_t want[] = {0x02, 'e', 'n', 'a', 'b', 'c'};
	const struct nfcs_ndef_new_text nt = {.enc = NFCS_NDEF_TEXT_UTF8,
					      .lang = "en",
					      .text = (const uint8_t *)"abc",
					      .text_len = 3U};

	build_emsgsize(5U, &nt, 6U, "cap 5");
	build_emsgsize(0U, &nt, 6U, "cap 0");
	build_ok(6U, &nt, want, sizeof(want), "cap 6");
	build_ok(7U, &nt, want, sizeof(want), "cap 7");
}

ZTEST(ndef_wkt_text, test_build_checks_arguments_before_space)
{
	/* ndef_wkt.h: checks 1 to 3 come before check 4, so cap 0 still gives -EINVAL. */
	struct nfcs_ndef_new_text nt = {.enc = (enum nfcs_ndef_text_enc)2, .lang = "en"};
	size_t len;

	build_einval(buf, 0U, &len, &nt, "enc 2, cap 0");
	nt.enc = NFCS_NDEF_TEXT_UTF8;
	nt.lang = "";
	build_einval(buf, 0U, &len, &nt, "lang \"\", cap 0");
	nt.lang = "\x80";
	build_einval(buf, 0U, &len, &nt, "lang 80, cap 0");
	nt.lang = "en";
	nt.text = hello;
	nt.text_len = SIZE_MAX;
	build_einval(buf, 0U, &len, &nt, "text_len SIZE_MAX, cap 0");
}

ZTEST(ndef_wkt_text, test_encoding_values_are_bit_7)
{
	/*
	 * TEXT Table 3: bit 7 of the status byte is 0 for UTF-8 and 1 for UTF-16,
	 * and ndef_wkt.h gives the encoding the value of that bit. Written with
	 * the numbers, not the enumerator names, so that swapped values fail.
	 */
	static const uint8_t p8[] = {0x02, 'e', 'n', 'H', 'i'};
	static const uint8_t p16[] = {0x82, 'e', 'n', 0x00, 'H'};
	static const uint8_t want8[] = {0x02, 'e', 'n', 'H', 'i'};
	static const uint8_t want16[] = {0x82, 'e', 'n', 'H', 'i'};
	static const uint8_t hi[] = {'H', 'i'};
	struct nfcs_ndef_text t;
	struct nfcs_ndef_new_text nt = {.lang = "en", .text = hi, .text_len = sizeof(hi)};
	size_t len = 0U;

	zassert_ok(nfcs_ndef_text_parse(p8, sizeof(p8), &t, NULL));
	zassert_equal((int)t.enc, 0, "status 02: enc %d", (int)t.enc);
	zassert_ok(nfcs_ndef_text_parse(p16, sizeof(p16), &t, NULL));
	zassert_equal((int)t.enc, 1, "status 82: enc %d", (int)t.enc);

	nt.enc = (enum nfcs_ndef_text_enc)0;
	zassert_ok(nfcs_ndef_text_build(buf, sizeof(buf), &len, &nt));
	zassert_equal(len, sizeof(want8));
	zassert_mem_equal(buf, want8, sizeof(want8), "enc 0: status %02X", buf[0]);

	nt.enc = (enum nfcs_ndef_text_enc)1;
	zassert_ok(nfcs_ndef_text_build(buf, sizeof(buf), &len, &nt));
	zassert_equal(len, sizeof(want16));
	zassert_mem_equal(buf, want16, sizeof(want16), "enc 1: status %02X", buf[0]);
}

ZTEST_SUITE(ndef_wkt_text, NULL, NULL, before, NULL, NULL);
