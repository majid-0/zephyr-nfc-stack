/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum RTD 1.0 (NFCForum-TS-RTD_1.0, 2006-07-24) sections 2.1, 2.1.1, 2.1.2, 2.2,
 *          3, 3.1, 3.3, 4.1, Test Requirements 1 and 2, Appendix B; NFC Forum NDEF 1.0
 *          (NFCForum-TS-NDEF_1.0, 2006-07-24) Table 1; include/nfc_stack/ndef.h (the contract
 *          under test)
 */

/* nfcs_ndef_is_wkt() and nfcs_ndef_is_ext(): the comparison rules and the name grammar. */

#include <stdbool.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

static uint8_t m[TEST_BUF];
static char name[DOC_FIELD_MAX + 2U];

/* The character sets of RTD 3: upper, lower, number, other, WKT-char, DNS-char. */
static bool doc_upper(unsigned int c)
{
	return c >= 'A' && c <= 'Z';
}

static bool doc_lower(unsigned int c)
{
	return c >= 'a' && c <= 'z';
}

static bool doc_number(unsigned int c)
{
	return c >= '0' && c <= '9';
}

static bool doc_other(unsigned int c)
{
	static const char other[] = "()+,-:=@;$_!*'.";

	return c != 0U && strchr(other, (int)c) != NULL;
}

static bool doc_wkt_char(unsigned int c)
{
	return doc_upper(c) || doc_lower(c) || doc_number(c) || doc_other(c);
}

static bool doc_dns_char(unsigned int c)
{
	return doc_upper(c) || doc_lower(c) || doc_number(c) || c == '.' || c == '-';
}

static bool doc_letter(unsigned int c)
{
	return doc_upper(c) || doc_lower(c);
}

static bool wkt(uint8_t tnf, const void *type, size_t type_len, const char *n)
{
	struct nfcs_ndef_record r;

	one_record(m, sizeof(m), tnf, type, type_len, &r);
	return nfcs_ndef_is_wkt(&r, n);
}

static bool ext(uint8_t tnf, const void *type, size_t type_len, const char *n)
{
	struct nfcs_ndef_record r;

	one_record(m, sizeof(m), tnf, type, type_len, &r);
	return nfcs_ndef_is_ext(&r, n);
}

/* The record holds the name's own octets. */
static bool wkt_self(const char *n)
{
	return wkt(DOC_TNF_WKT, n, strlen(n), n);
}

static bool ext_self(const char *n)
{
	return ext(DOC_TNF_EXT, n, strlen(n), n);
}

/* --- nfcs_ndef_is_wkt(). ------------------------------------------------------------------- */

ZTEST(ndef_names, test_wkt_matches_the_binary_form_of_the_name)
{
	/* RTD Appendix B, Table 4: "Sms" is 53 6D 73; RTD 3.1: no urn:nfc:wkt: prefix. */
	zassert_true(wkt(DOC_TNF_WKT, (const uint8_t[]){0x53, 0x6D, 0x73}, 3U, "Sms"));
	zassert_false(wkt(DOC_TNF_WKT, (const uint8_t[]){0x73, 0x6D, 0x73}, 3U, "Sms"));
	zassert_false(wkt(DOC_TNF_WKT, "Sms", 3U, "urn:nfc:wkt:Sms"));
	zassert_false(wkt(DOC_TNF_WKT, "urn:nfc:wkt:Sms", 15U, "Sms"));
}

ZTEST(ndef_names, test_wkt_examples_of_rtd_2_1_match_themselves)
{
	/* RTD 2.1, 2.1.1, 2.1.2: global and local examples. */
	static const char *const names[] = {
		"a", "Very-complicated-type", "U", "Cfq", "Trip-to-Texas", "0", "foo", "u"};

	for (size_t i = 0U; i < ARRAY_SIZE(names); i++) {
		zassert_true(wkt_self(names[i]), "%s", names[i]);
	}
	/* Global "U" and local "u" are different names (RTD 3.3). */
	zassert_false(wkt(DOC_TNF_WKT, "U", 1U, "u"));
	zassert_false(wkt(DOC_TNF_WKT, "u", 1U, "U"));
}

ZTEST(ndef_names, test_wkt_compares_with_case)
{
	/* RTD 3.3: the four are different well-known names. */
	static const char *const names[] = {"Foobar", "fooBar", "fOoBaR", "foobar"};

	for (size_t i = 0U; i < ARRAY_SIZE(names); i++) {
		for (size_t j = 0U; j < ARRAY_SIZE(names); j++) {
			zassert_equal(wkt(DOC_TNF_WKT, names[i], 6U, names[j]), i == j,
				      "record %s, name %s", names[i], names[j]);
		}
	}
	/* Every letter, in a place where either case is allowed. */
	for (char c = 'a'; c <= 'z'; c++) {
		char lower[3] = {'a', c, '\0'};
		char upper[3] = {'a', (char)(c - 'a' + 'A'), '\0'};

		zassert_false(wkt(DOC_TNF_WKT, lower, 2U, upper), "%s", upper);
		zassert_false(wkt(DOC_TNF_WKT, upper, 2U, lower), "%s", lower);
	}
}

ZTEST(ndef_names, test_wkt_needs_tnf_well_known)
{
	/* ndef.h: true only with TNF 01h. NDEF Table 1. */
	static const uint8_t tnfs[] = {DOC_TNF_MEDIA, DOC_TNF_URI, DOC_TNF_EXT, DOC_TNF_RESERVED};

	for (size_t i = 0U; i < ARRAY_SIZE(tnfs); i++) {
		zassert_false(wkt(tnfs[i], "Sms", 3U, "Sms"), "tnf %u", tnfs[i]);
	}
}

ZTEST(ndef_names, test_wkt_compares_the_whole_type)
{
	zassert_false(wkt(DOC_TNF_WKT, "Sms", 3U, "Sm"));
	zassert_false(wkt(DOC_TNF_WKT, "Sms", 3U, "Smss"));
	zassert_false(wkt(DOC_TNF_WKT, "Sm", 2U, "Sms"));
	/* A TYPE with a 00h octet after the name. */
	zassert_false(wkt(DOC_TNF_WKT, (const uint8_t[]){'S', 'm', 's', 0x00}, 4U, "Sms"));
	/* A TYPE with an octet outside ASCII. */
	zassert_false(wkt(DOC_TNF_WKT, (const uint8_t[]){'S', 'm', 's', 0x80}, 4U, "Sms"));
}

ZTEST(ndef_names, test_wkt_first_character_is_a_letter_or_a_digit)
{
	/* RTD 3: local = (lower / number) *WKT-char; global = upper *WKT-char. */
	for (unsigned int c = 1U; c <= 0xFFU; c++) {
		char one[2] = {(char)c, '\0'};
		char two[3] = {(char)c, 'a', '\0'};
		bool ok = doc_upper(c) || doc_lower(c) || doc_number(c);

		zassert_equal(wkt_self(one), ok, "first %02x alone", c);
		zassert_equal(wkt_self(two), ok, "first %02x", c);
	}
}

ZTEST(ndef_names, test_wkt_other_characters_are_wkt_chars)
{
	/* RTD 3: WKT-char = upper / lower / number / other; "%" and the rest are refused. */
	for (unsigned int c = 1U; c <= 0xFFU; c++) {
		char n[3] = {'a', (char)c, '\0'};

		zassert_equal(wkt_self(n), doc_wkt_char(c), "second %02x", c);
	}
	/* RTD 3: "%" is no WKT-char; RTD 3.2, Test Requirements 2: no percent encoding. */
	zassert_false(wkt_self("a%"));
	zassert_false(wkt_self("a%20"));
	/* ":" is a WKT-char: "a:b" is a well-known name. */
	zassert_true(wkt_self("a:b"));
}

ZTEST(ndef_names, test_wkt_refuses_the_empty_name_and_one_starting_with_a_hyphen)
{
	/* ndef.h: "" and "-a" match nothing (RTD 3: 1 character or more, letter or digit first). */
	zassert_false(wkt(DOC_TNF_WKT, NULL, 0U, ""));
	zassert_false(wkt_self("-a"));
}

ZTEST(ndef_names, test_wkt_name_of_255_characters_and_of_256)
{
	struct nfcs_ndef_record r;

	/* ndef.h: 1 to 255 characters (NDEF 4.3: TYPE at most 255 octets). */
	memset(name, 'a', sizeof(name));
	name[DOC_FIELD_MAX] = '\0';
	zassert_true(wkt_self(name));
	one_record(m, sizeof(m), DOC_TNF_WKT, name, DOC_FIELD_MAX, &r);
	name[DOC_FIELD_MAX] = 'a';
	name[DOC_FIELD_MAX + 1U] = '\0';
	zassert_false(nfcs_ndef_is_wkt(&r, name), "256 characters");
	name[DOC_FIELD_MAX - 1U] = '\0';
	zassert_false(nfcs_ndef_is_wkt(&r, name), "254 characters");
}

ZTEST(ndef_names, test_wkt_null_arguments_are_false)
{
	struct nfcs_ndef_record r;

	one_record(m, sizeof(m), DOC_TNF_WKT, "T", 1U, &r);
	zassert_true(nfcs_ndef_is_wkt(&r, "T"));
	zassert_false(nfcs_ndef_is_wkt(NULL, "T"));
	zassert_false(nfcs_ndef_is_wkt(&r, NULL));
	zassert_false(nfcs_ndef_is_wkt(NULL, NULL));
}

ZTEST(ndef_names, test_wkt_on_the_records_of_a_chunked_payload)
{
	struct nfcs_ndef_record r;
	struct ndef_raw w;

	/* ndef.h: a chunked payload is one record with the TYPE of its initial chunk. */
	ndef_raw_init(&w, m, sizeof(m));
	(void)ndef_raw_record(&w, F_MB | F_CF | F_SR | DOC_TNF_WKT, "T", NULL, (const uint8_t[]){1},
			      1U);
	(void)ndef_raw_record(&w, F_ME | F_SR | DOC_TNF_UNCHANGED, NULL, NULL, (const uint8_t[]){2},
			      1U);
	zassert_equal(walk(m, w.len, &r, 1U), 1U);
	zassert_true(nfcs_ndef_is_wkt(&r, "T"));
}

/* --- nfcs_ndef_is_ext(). ------------------------------------------------------------------- */

ZTEST(ndef_names, test_ext_compares_without_case)
{
	/* RTD 3.3: the four are the same external name. */
	static const char *const names[] = {"example.com:foobar", "Example.com:foobar",
					    "Example.COM:Foobar", "eXaMpLe.CoM:fOoBaR"};

	for (size_t i = 0U; i < ARRAY_SIZE(names); i++) {
		for (size_t j = 0U; j < ARRAY_SIZE(names); j++) {
			zassert_true(ext(DOC_TNF_EXT, names[i], strlen(names[i]), names[j]),
				     "record %s, name %s", names[i], names[j]);
		}
	}
}

ZTEST(ndef_names, test_ext_folds_every_letter_in_both_parts)
{
	/* RTD 3.3, Test Requirements 2: case-insensitive, character by character. */
	for (unsigned int c = 'a'; c <= 'z'; c++) {
		char lo[4] = {(char)c, ':', (char)c, '\0'};
		char up[4] = {(char)(c - 'a' + 'A'), ':', (char)(c - 'a' + 'A'), '\0'};

		zassert_true(ext(DOC_TNF_EXT, lo, 3U, up), "%s", up);
		zassert_true(ext(DOC_TNF_EXT, up, 3U, lo), "%s", lo);
	}
}

ZTEST(ndef_names, test_ext_folds_letters_only)
{
	/*
	 * ndef.h, CHOSEN: only A to Z and a to z have a case. Each character of the
	 * name against the octet 20h or 80h away from it in the record.
	 */
	for (unsigned int c = 1U; c <= 0x7FU; c++) {
		const unsigned int partners[] = {c ^ 0x20U, c ^ 0x80U};

		if (!doc_wkt_char(c)) {
			continue;
		}
		for (size_t k = 0U; k < ARRAY_SIZE(partners); k++) {
			char n[4] = {'x', ':', (char)c, '\0'};
			uint8_t t[3] = {'x', ':', (uint8_t)partners[k]};
			bool same = (k == 0U) && doc_letter(c);

			if (partners[k] == 0U) {
				continue;
			}
			zassert_equal(ext(DOC_TNF_EXT, t, 3U, n), same, "%02x against %02x", c,
				      partners[k]);
		}
	}
}

ZTEST(ndef_names, test_ext_needs_tnf_external)
{
	/* ndef.h: true only with TNF 04h. NDEF Table 1. */
	static const uint8_t tnfs[] = {DOC_TNF_WKT, DOC_TNF_MEDIA, DOC_TNF_URI, DOC_TNF_RESERVED};

	for (size_t i = 0U; i < ARRAY_SIZE(tnfs); i++) {
		zassert_false(ext(tnfs[i], "example.com:f", 13U, "example.com:f"), "tnf %u",
			      tnfs[i]);
	}
	/* RTD 2.2: the example, without urn:nfc:ext:. */
	zassert_true(ext_self("example.com:f"));
	zassert_false(ext(DOC_TNF_EXT, "example.com:f", 13U, "urn:nfc:ext:example.com:f"));
}

ZTEST(ndef_names, test_ext_compares_the_whole_name)
{
	zassert_false(ext(DOC_TNF_EXT, "a:bc", 4U, "a:b"));
	zassert_false(ext(DOC_TNF_EXT, "a:b", 3U, "a:bc"));
	zassert_false(ext(DOC_TNF_EXT, "ab:c", 4U, "a:c"));
	zassert_false(ext(DOC_TNF_EXT, (const uint8_t[]){'a', ':', 'b', 0x00}, 4U, "a:b"));
}

ZTEST(ndef_names, test_ext_refuses_names_outside_the_grammar)
{
	/* RTD 3: dns-part 1*DNS-char, ":", name-part 1*WKT-char; RTD TR1: a colon. */
	static const char *const names[] = {"a", ":b", "a:", "a_b:c", "", ":", "a%:b", "a:%"};

	for (size_t i = 0U; i < ARRAY_SIZE(names); i++) {
		size_t n = strlen(names[i]);

		zassert_false(ext(DOC_TNF_EXT, n > 0U ? names[i] : NULL, n, names[i]), "%s",
			      names[i]);
	}
}

ZTEST(ndef_names, test_ext_dns_part_characters)
{
	/* RTD 3: DNS-char = upper / lower / number / "." / "-"; ":" ends the dns-part. */
	for (unsigned int c = 1U; c <= 0xFFU; c++) {
		char first[4] = {(char)c, ':', 'y', '\0'};
		char inner[5] = {'x', (char)c, ':', 'y', '\0'};

		zassert_equal(ext_self(first), doc_dns_char(c), "first %02x", c);
		/* "x::y": dns-part "x", name-part ":y". */
		zassert_equal(ext_self(inner), doc_dns_char(c) || c == ':', "inner %02x", c);
	}
	/* ndef.h: a domain part is one or more of letters, digits, "." and "-" (RTD 3 dns-part). */
	zassert_true(ext_self(".-.:y"));
	zassert_true(ext_self("a.b-c.0:d"));
}

ZTEST(ndef_names, test_ext_name_part_characters)
{
	/* RTD 3: name-part = 1*WKT-char, any one first, colons included. */
	for (unsigned int c = 1U; c <= 0xFFU; c++) {
		char first[4] = {'x', ':', (char)c, '\0'};
		char inner[5] = {'x', ':', 'y', (char)c, '\0'};

		zassert_equal(ext_self(first), doc_wkt_char(c), "first %02x", c);
		zassert_equal(ext_self(inner), doc_wkt_char(c), "inner %02x", c);
	}
	/* ndef.h: the first colon ends the domain part. */
	zassert_true(ext_self("a:b:c"));
	zassert_true(ext_self("a::"));
	zassert_true(ext(DOC_TNF_EXT, "A:B:C", 5U, "a:b:c"));
}

ZTEST(ndef_names, test_ext_name_of_255_characters_and_of_256)
{
	struct nfcs_ndef_record r;

	/* ndef.h: at most 255 characters (NDEF 4.3). */
	memset(name, 'b', sizeof(name));
	name[0] = 'a';
	name[1] = ':';
	name[DOC_FIELD_MAX] = '\0';
	zassert_true(ext_self(name));
	one_record(m, sizeof(m), DOC_TNF_EXT, name, DOC_FIELD_MAX, &r);
	name[DOC_FIELD_MAX] = 'b';
	name[DOC_FIELD_MAX + 1U] = '\0';
	zassert_false(nfcs_ndef_is_ext(&r, name), "256 characters");
}

ZTEST(ndef_names, test_ext_null_arguments_are_false)
{
	struct nfcs_ndef_record r;

	one_record(m, sizeof(m), DOC_TNF_EXT, "a:b", 3U, &r);
	zassert_true(nfcs_ndef_is_ext(&r, "a:b"));
	zassert_false(nfcs_ndef_is_ext(NULL, "a:b"));
	zassert_false(nfcs_ndef_is_ext(&r, NULL));
	zassert_false(nfcs_ndef_is_ext(NULL, NULL));
}

ZTEST_SUITE(ndef_names, NULL, NULL, NULL, NULL, NULL);
