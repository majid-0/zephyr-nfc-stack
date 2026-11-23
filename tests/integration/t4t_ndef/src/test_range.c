/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.2, 5.5.1, 5.5.6,
 *          Tables 8, 16, 17, 29; NFC Forum Digital Protocol 2.3 (2021-08-03) Req 16.2.6.5;
 *          include/nfc_stack/rw.h ("The length of the message, and a part of it", "A failed
 *          NDEF call on a Type 4 tag")
 */

/*
 * nfcs_rw_ndef_len() and nfcs_rw_read_ndef_range() from the application
 * down to the Type 4 tag model behind the ISO-DEP card.
 */

#include <string.h>

#include "itest.h"

#define UNTOUCHED    0xEEU
#define CHUNK        64U
#define SILENT_COUNT 1000U

static uint8_t msg[1100];
static uint8_t streamed[1100];
static uint8_t chunk[CHUNK];

/* The usage of rw.h: the length, then chunks up to it, each checked against it. */
static size_t stream_by_length(void)
{
	size_t total = 0U;
	size_t offset = 0U;

	zassert_ok(nfcs_rw_ndef_len(&it_stack, &total));
	while (offset < total) {
		size_t got = 0U;
		size_t now = 0U;
		int ret = nfcs_rw_read_ndef_range(&it_stack, offset, chunk, sizeof(chunk), &got,
						  &now);

		zassert_ok(ret, "offset %zu: %d", offset, ret);
		zassert_equal(now, total);
		zassert_equal(got, MIN(sizeof(chunk), total - offset));
		memcpy(&streamed[offset], chunk, got);
		offset += got;
	}

	return offset;
}

/*
 * rw.h "Edges": no length first; stop on *len < cap, which at offset n is a
 * read of 0 bytes with *msg_len n.
 */
static size_t stream_until_short(void)
{
	size_t offset = 0U;

	for (;;) {
		size_t got = 0U;
		size_t now = 0U;
		int ret = nfcs_rw_read_ndef_range(&it_stack, offset, chunk, sizeof(chunk), &got,
						  &now);

		zassert_ok(ret, "offset %zu: %d", offset, ret);
		if (got == 0U) {
			zassert_equal(now, offset, "0 bytes at %zu, *msg_len %zu", offset, now);
		}
		memcpy(&streamed[offset], chunk, got);
		offset += got;
		if (got < sizeof(chunk)) {
			break;
		}
	}

	return offset;
}

/*
 * A 1000-byte message on the Appendix C tag (MLe 59, Table
 * 29) with a file of 1024 bytes, streamed in chunks of 64: equal to the
 * message nfcs_rw_read_ndef() reads; nothing written; the air clean.
 */
ZTEST(it_range, test_stream_a_message)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);

	it_msg_fill(30, msg, 1000U);
	it_tag_setup(&spec, msg, 1000U);
	it_card_add();
	it_start();
	(void)it_find();

	it_air_begin();
	memset(streamed, UNTOUCHED, sizeof(streamed));
	zassert_equal(stream_by_length(), 1000U);
	zassert_mem_equal(streamed, msg, 1000U);
	(void)it_check_air();

	memset(streamed, UNTOUCHED, sizeof(streamed));
	zassert_equal(stream_until_short(), 1000U);
	zassert_mem_equal(streamed, msg, 1000U);
	it_read_expect(msg, 1000U);
	zassert_equal(it_tag.updates, 0U);
	it_expect_unchanged();
	it_stop_idle();
}

/* rw.h "Edges": on 15 whole chunks the walk ends on the read of 0 bytes at offset 960. */
ZTEST(it_range, test_stream_a_whole_number_of_chunks)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);

	it_msg_fill(31, msg, 960U);
	it_tag_setup(&spec, msg, 960U);
	it_card_add();
	it_start();
	(void)it_find();
	memset(streamed, UNTOUCHED, sizeof(streamed));
	zassert_equal(stream_until_short(), 960U);
	zassert_mem_equal(streamed, msg, 960U);
	it_stop_idle();
}

/*
 * rw.h "CHOSEN: nothing is kept between calls": the NDEF file changed
 * between range calls. A new NLEN shows in *msg_len; a range now past the
 * end is -EINVAL with *msg_len (rw.h "Edges"); NLEN 0 is -ENOENT; a change
 * that keeps NLEN is not seen.
 */
ZTEST(it_range, test_the_message_changes_between_calls)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	size_t got = 0U;
	size_t now = 0U;

	it_msg_fill(32, msg, 300U);
	it_tag_setup(&spec, msg, 300U);
	it_card_add();
	it_start();
	(void)it_find();

	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 0U, chunk, sizeof(chunk), &got, &now));
	zassert_equal(now, 300U);

	/* NLEN 500 (Table 8). */
	t4t_tag_set_nlen(&it_tag, 500U);
	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 290U, chunk, sizeof(chunk), &got, &now));
	zassert_equal(now, 500U);
	zassert_equal(got, CHUNK);
	zassert_mem_equal(chunk, &it_tag.ndef[2U + 290U], CHUNK);

	/* The same NLEN, another byte: read as it is now. */
	it_tag.ndef[2U + 100U] ^= 0xFFU;
	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 100U, chunk, 1U, &got, &now));
	zassert_equal(now, 500U);
	zassert_equal(chunk[0], (uint8_t)(msg[100] ^ 0xFFU));

	/* NLEN 50, below the offset 128. */
	t4t_tag_set_nlen(&it_tag, 50U);
	memset(chunk, UNTOUCHED, sizeof(chunk));
	now = 0U;
	zassert_equal(nfcs_rw_read_ndef_range(&it_stack, 128U, chunk, sizeof(chunk), &got, &now),
		      -EINVAL);
	zassert_equal(now, 50U);
	zassert_equal(chunk[0], UNTOUCHED);

	/* NLEN 0. */
	t4t_tag_set_nlen(&it_tag, 0U);
	zassert_equal(nfcs_rw_read_ndef_range(&it_stack, 0U, chunk, sizeof(chunk), &got, &now),
		      -ENOENT);
	zassert_equal(nfcs_rw_ndef_len(&it_stack, &got), -ENOENT);
	zassert_equal(it_tag.updates, 0U);
	it_stop_idle();
}

/*
 * The card goes silent after the first message ReadBinary of
 * a range (Digital 2.3 Req 16.2.6.5): -ETIMEDOUT. rw.h "A failed NDEF call
 * on a Type 4 tag": every later NDEF call on the target, the two new ones
 * included, is -EPROTO with nothing sent, until it is released; found again,
 * the range is read.
 */
ZTEST(it_range, test_after_a_timeout_the_session_is_over)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	/* Five detection answers and the first message ReadBinary pass. */
	const struct isodep_card_fault silent = {
		.flags = ISODEP_CARD_F_SILENT,
		.on = ISODEP_CARD_ON_BLOCK,
		.skip = 6,
		.count = SILENT_COUNT,
	};
	const struct isodep_card_fault none = {0};
	uint8_t buf[200];
	size_t got = 0x1234U;
	size_t now = 0x1234U;
	size_t k = 0U;
	uint32_t card_frames;
	unsigned int tag_xchg;

	it_msg_fill(33, msg, 400U);
	it_tag_setup(&spec, msg, 400U);
	it_card_add();
	it_start();
	(void)it_find();

	isodep_card_emul_set_fault(it_emul, &it_card, &silent);
	memset(buf, UNTOUCHED, sizeof(buf));
	zassert_equal(nfcs_rw_read_ndef_range(&it_stack, 10U, buf, 150U, &got, &now), -ETIMEDOUT);
	zassert_equal(got, 0x1234U, "*len written on 0 only");
	zassert_equal(now, 0x1234U, "*msg_len written on 0 only");
	while ((k < 150U) && (buf[k] == msg[10U + k])) {
		k++;
	}
	zassert_true((k >= 1U) && (k < 150U), "%zu bytes read before the silence", k);
	for (size_t i = k; i < sizeof(buf); i++) {
		zassert_equal(buf[i], UNTOUCHED, "byte %zu written out of order", i);
	}

	st25r3916_emul_air_clear(it_emul);
	card_frames = it_card.iso.log_count;
	tag_xchg = it_tag.exchanges;
	zassert_equal(nfcs_rw_ndef_len(&it_stack, &got), -EPROTO);
	zassert_equal(nfcs_rw_read_ndef_range(&it_stack, 0U, buf, 10U, &got, &now), -EPROTO);
	zassert_equal(nfcs_rw_read_ndef_range(&it_stack, 0U, buf, 10U, &got, NULL), -EPROTO);
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &got), -EPROTO);
	zassert_equal(it_air_frames(), 0, "%u frames sent on an ended session", it_air_frames());
	zassert_equal(it_card.iso.log_count, card_frames);
	zassert_equal(it_tag.exchanges, tag_xchg);

	isodep_card_emul_set_fault(it_emul, &it_card, &none);
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	(void)it_find();
	memset(buf, UNTOUCHED, sizeof(buf));
	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 10U, buf, 150U, &got, &now));
	zassert_equal(got, 150U);
	zassert_equal(now, 400U);
	zassert_mem_equal(buf, &msg[10], 150U);
	zassert_ok(nfcs_rw_ndef_len(&it_stack, &got));
	zassert_equal(got, 400U);
	it_expect_unchanged();
	it_stop_idle();
}

ZTEST_SUITE(it_range, NULL, NULL, it_before, it_after, NULL);
