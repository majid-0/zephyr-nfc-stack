/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 3.1, 3.2 to 3.2.9,
 *          Figures 3 and 4
 */

/*
 * The raw writer the other suites make their inputs with, checked against
 * the vectors of common.c written out by hand, so that a fault of the writer
 * cannot hide a fault of the codec. Nothing of the codec is called here.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static uint8_t buf[TEST_BUF];

static void check_vec(const struct ndef_vec *v)
{
	struct ndef_raw w;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	ndef_raw_init(&w, buf, sizeof(buf));
	v->build(&w);
	zassert_false(w.overflow, "%s: overflow", v->name);
	zassert_equal(w.len, v->len, "%s: %zu bytes, not %zu", v->name, w.len, v->len);
	zassert_mem_equal(buf, v->bytes, v->len, "%s: bytes differ", v->name);
	zassert_equal(buf[v->len], TEST_SENTINEL, "%s: wrote past its end", v->name);
}

ZTEST(ndef_raw, test_writer_gives_every_parser_vector)
{
	for (size_t i = 0U; i < ndef_vec_count; i++) {
		check_vec(&ndef_vecs[i]);
	}
}

ZTEST(ndef_raw, test_writer_gives_every_builder_vector)
{
	for (size_t i = 0U; i < ndef_build_vec_count; i++) {
		check_vec(&ndef_build_vecs[i]);
	}
}

ZTEST(ndef_raw, test_writer_gives_the_normal_layout_of_a_256_octet_payload)
{
	/* NDEF 3.2.9, 3.1: a payload of 256 octets in the normal layout has length 00 00 01 00. */
	static const uint8_t head[] = {0xC2, 0x01, 0x00, 0x00, 0x01, 0x00, 'x'};
	static uint8_t payload[256];
	struct ndef_raw w;

	memset(payload, 0x5A, sizeof(payload));
	ndef_raw_init(&w, buf, sizeof(buf));
	zassert_equal(ndef_raw_record(&w, NDEF_RAW_MB | NDEF_RAW_ME | DOC_TNF_MEDIA, "x", NULL,
				      payload, sizeof(payload)),
		      0U);
	zassert_false(w.overflow);
	zassert_equal(w.len, sizeof(head) + sizeof(payload));
	zassert_mem_equal(buf, head, sizeof(head));
	zassert_mem_equal(&buf[sizeof(head)], payload, sizeof(payload));
}

ZTEST(ndef_raw, test_writer_puts_payload_length_most_significant_octet_first)
{
	/* NDEF 3.1, 3.2.9: four octets, MSB first, when SR is clear. */
	static const uint8_t want[] = {0x05, 0x00, 0xFF, 0xFE, 0xFD, 0xFC};
	struct ndef_raw w;

	ndef_raw_init(&w, buf, sizeof(buf));
	zassert_equal(ndef_raw_header(&w, 0x05, 0U, 0xFFFEFDFCU, 0U), 0U);
	zassert_equal(w.len, sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
}

ZTEST(ndef_raw, test_writer_writes_id_length_only_with_il_and_a_short_length_with_sr)
{
	/* NDEF 3.2.5: ID_LENGTH with IL; Figure 4: one length octet with SR. */
	static const uint8_t want[] = {0x1D, 0x02, 0x34, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
	struct ndef_raw w;

	ndef_raw_init(&w, buf, sizeof(buf));
	zassert_equal(ndef_raw_header(&w, 0x1D, 2U, 0x1234U, 7U), 0U);
	zassert_equal(ndef_raw_header(&w, 0x00, 0U, 0U, 9U), 4U);
	zassert_false(w.overflow);
	zassert_equal(w.len, sizeof(want));
	zassert_mem_equal(buf, want, sizeof(want));
}

ZTEST(ndef_raw, test_writer_records_an_overflow_and_stops)
{
	struct ndef_raw w;

	memset(buf, TEST_SENTINEL, sizeof(buf));
	ndef_raw_init(&w, buf, 2U);
	(void)ndef_raw_header(&w, 0xD0, 0U, 0U, 0U);
	zassert_true(w.overflow);
	zassert_equal(w.len, 2U);
	ndef_raw_fill(&w, 0x00, 0U);
	zassert_equal(w.len, 2U);
	zassert_equal(buf[2], TEST_SENTINEL);
}

ZTEST_SUITE(ndef_raw, NULL, NULL, NULL, NULL, NULL);
