/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Text RTD 1.0 (NFCForum-TS-RTD_Text_1.0, 2006-07-24) sections 3.2.1, 3.3, 3.4,
 *          Tables 2 and 3; NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0, 2006-07-24) sections
 *          3.2.2, 3.2.3, Tables 2 and 3; include/nfc_stack/ndef_wkt.h (the contract under test);
 *          include/nfc_stack/errors.h
 */

/* Mutated Text and URI payloads into their parsers (fixed seed). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <nfc_stack/ndef_wkt.h>

#include "mutate.h"

/* The payload sits at the end of its buffer, so a read past it lands on the guard bytes. */
#define BODY 64U

static uint8_t gpay[MUTATE_GUARD + BODY + MUTATE_GUARD];
#define PAY (&gpay[MUTATE_GUARD])

static uint8_t variant[BODY];

/* Status byte 05h (UTF-8, language code of 5), "en-US", then text. TEXT Table 2. */
static const uint8_t text_seed[] = {0x05, 'e', 'n', '-', 'U', 'S', 'h', 'e',
				    'l',  'l', 'o', ' ', 'n', 'f', 'c'};
/* The same in UTF-16 with a byte order mark: status byte 85h. TEXT Table 3, 3.4. */
static const uint8_t text16_seed[] = {0x85, 'e',  'n',  '-', 'U',  'S',
				      0xFE, 0xFF, 0x00, 'h', 0x00, 'i'};
/* Code 04h, "https://www.", then a field with a 2-byte and a 3-byte UTF-8 sequence. URI Table 3. */
static const uint8_t uri_seed[] = {0x04, 'e', 'x', 'a',  'm',  'p', 'l',  'e',  '.', 'c',
				   'o',  'm', '/', 0xC3, 0xA9, '/', 0xE2, 0x82, 0xAC};
/* Code 00h and a whole URI. */
static const uint8_t uri_whole_seed[] = {0x00, 'm', 'a', 'i', 'l', 't', 'o', ':', 'a', '@', 'b'};

struct seed {
	const uint8_t *b;
	size_t len;
};

#define SEED(a) {.b = (a), .len = sizeof(a)}

static const struct seed text_seeds[] = {SEED(text_seed), SEED(text16_seed)};
static const struct seed uri_seeds[] = {SEED(uri_seed), SEED(uri_whole_seed)};

static const uint8_t *make(struct mutate *m, const struct seed *s, uint32_t n, size_t len_at,
			   size_t *len)
{
	*len = mutate_variant(m, s->b, s->len, len_at, variant, n);
	memset(PAY, MUTATE_GUARD_BYTE, BODY);
	memcpy(&PAY[BODY - *len], variant, *len);
	return &PAY[BODY - *len];
}

ZTEST(ndef_wkt_mutate, test_text_parse_gives_fields_inside_the_payload)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const struct seed *s = &text_seeds[n % ARRAY_SIZE(text_seeds)];
		struct nfcs_ndef_text t;
		struct nfcs_ndef_wkt_error err;
		size_t len;
		/* The status byte, at 0, holds the language code length. */
		const uint8_t *p = make(&m, s, n, 0U, &len);
		int ret;

		memset(&t, 0xA5, sizeof(t));
		memset(&err, 0xA5, sizeof(err));
		ret = nfcs_ndef_text_parse(p, len, &t, &err);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == -EPROTO) {
			zassert_true((err.fault == NFCS_NDEF_WKT_FAULT_EMPTY) ||
					     (err.fault == NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED),
				     "variant %u: fault %d", n, err.fault);
			continue;
		}
		passed++;
		zassert_true(len > 0U, "variant %u: empty payload passed", n);
		zassert_equal(t.lang_len, p[0] & 0x3FU, "variant %u", n);
		zassert_equal(t.text_len, len - 1U - t.lang_len, "variant %u: text_len", n);
		zassert_true((t.lang_len == 0U) ? (t.lang == NULL) : (t.lang == &p[1]),
			     "variant %u: lang", n);
		zassert_true((t.text_len == 0U) ||
				     ((t.text >= p) && (t.text + t.text_len <= p + len)),
			     "variant %u: text outside", n);
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(ndef_wkt_mutate, test_uri_parse_gives_fields_inside_the_payload)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const struct seed *s = &uri_seeds[n % ARRAY_SIZE(uri_seeds)];
		struct nfcs_ndef_uri u;
		struct nfcs_ndef_wkt_error err;
		size_t len;
		const uint8_t *p = make(&m, s, n, 0U, &len);
		int ret;

		memset(&u, 0xA5, sizeof(u));
		memset(&err, 0xA5, sizeof(err));
		ret = nfcs_ndef_uri_parse(p, len, &u, &err);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == -EPROTO) {
			zassert_true(err.offset <= len, "variant %u: offset %zu", n, err.offset);
			continue;
		}
		passed++;
		zassert_true(len > 0U, "variant %u: empty payload passed", n);
		zassert_equal(u.code, p[0], "variant %u", n);
		zassert_not_null(u.prefix, "variant %u: prefix", n);
		zassert_equal(u.field_len, len - 1U, "variant %u: field_len", n);
		zassert_true((u.field_len == 0U) ? (u.field == NULL) : (u.field == &p[1]),
			     "variant %u: field", n);
		for (size_t i = 0U; i < u.field_len; i++) {
			zassert_true(u.field[i] >= 0x20U, "variant %u: control octet passed", n);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST_SUITE(ndef_wkt_mutate, NULL, NULL, NULL, NULL, NULL);
