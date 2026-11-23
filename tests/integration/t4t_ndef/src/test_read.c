/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.4, 5.5.1 and
 *          5.5.6, Tables 4, 16, 17, 29 and 30 and Appendices B, C and E.2;
 *          include/nfc_stack/rw.h (nfcs_rw_read_ndef())
 */

/* nfcs_rw_read_ndef() from the application through ISO-DEP to the tag's files. */

#include <string.h>

#include "itest.h"

/* rw.h "How long an NDEF call takes, on a Type 4 tag": a read makes at most 5 + ceil(n / p). */
static void expect_read_exchanges(size_t n, uint16_t mle)
{
	size_t p = MIN((size_t)mle, (size_t)DOC_PIECE_MAX);

	zassert_true(it_tag.exchanges <= 5U + DIV_ROUND_UP(n, p), "%u exchanges for %zu bytes",
		     it_tag.exchanges, n);
}

/*
 * The tag of T4TOP Appendix C (CC of Table 29, NDEF file of Table 30): the
 * empty NDEF record D0 00 00 (Appendix B), read in one ReadBinary as in
 * Appendix E.2.
 */
ZTEST(it_read, test_read_appendix_c)
{
	static const uint8_t msg[] = {0xD0, 0x00, 0x00};

	t4t_tag_load_b(&it_tag);
	it_pristine = it_tag;
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air();
	zassert_equal(it_check_reads(sizeof(msg), t4t_spec_b.mle), 1U);
	expect_read_exchanges(sizeof(msg), t4t_spec_b.mle);
	zassert_equal(it_tag.updates, 0, "a read sent an UpdateBinary");
	it_expect_unchanged();
	it_stop_idle();
}

/* A 40-byte message, under MLe 59: one ReadBinary for the message (T4TOP section 5.5.6). */
ZTEST(it_read, test_read_one_piece)
{
	uint8_t msg[40];

	it_msg_fill(0, msg, sizeof(msg));
	it_tag_setup(&t4t_spec_b, msg, sizeof(msg));
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air();
	zassert_equal(it_check_reads(sizeof(msg), t4t_spec_b.mle), 1U);
	expect_read_exchanges(sizeof(msg), t4t_spec_b.mle);
	it_expect_unchanged();
	it_stop_idle();
}

/*
 * A 150-byte message on a tag of MLe 59: more than one ReadBinary may
 * return (T4TOP Table 4, Table 17), so the message is read in several, which
 * together cover it once and in order (section 5.5.6, read procedure item 2).
 */
ZTEST(it_read, test_read_several_pieces)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	uint8_t msg[150];

	it_msg_fill(1, msg, sizeof(msg));
	it_tag_setup(&spec, msg, sizeof(msg));
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air();
	zassert_true(it_check_reads(sizeof(msg), spec.mle) >= DIV_ROUND_UP(sizeof(msg), spec.mle));
	expect_read_exchanges(sizeof(msg), spec.mle);
	it_expect_unchanged();

	/* A second read of the same target works the same: nothing is kept between calls. */
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air();
	it_stop_idle();
}

/*
 * An empty tag, NLEN 0000h (INITIALIZED, T4TOP RQ_T4T_NDA_011): rw.h,
 * -ENOENT, "Type 4: ... NLEN 0"; the buffer and the tag unchanged.
 */
ZTEST(it_read, test_read_empty_tag)
{
	uint8_t buf[16];
	size_t len = 0;

	it_tag_setup(&t4t_spec_b, NULL, 0);
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	memset(buf, 0xEE, sizeof(buf));
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
	(void)it_check_air();
	for (size_t i = 0; i < sizeof(buf); i++) {
		zassert_equal(buf[i], 0xEE, "byte %zu written", i);
	}
	zassert_equal(it_tag.updates, 0);
	it_expect_unchanged();
	it_stop_idle();
}

/*
 * A buffer one byte too small: rw.h, -EMSGSIZE with *len the message length
 * and the buffer unchanged. -EMSGSIZE does not end the ISO-DEP session
 * (xfer.h, stack.h), so the next read with room works without a release.
 */
ZTEST(it_read, test_read_buffer_too_small)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	uint8_t msg[150];
	uint8_t buf[sizeof(msg) - 1];
	size_t len = 0;

	it_msg_fill(2, msg, sizeof(msg));
	it_tag_setup(&spec, msg, sizeof(msg));
	it_card_add();

	it_start();
	(void)it_find();
	memset(buf, 0xEE, sizeof(buf));
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -EMSGSIZE);
	zassert_equal(len, sizeof(msg));
	for (size_t i = 0; i < sizeof(buf); i++) {
		zassert_equal(buf[i], 0xEE, "byte %zu written", i);
	}
	it_read_expect(msg, sizeof(msg));
	it_stop_idle();
}

ZTEST_SUITE(it_read, NULL, NULL, it_before, it_after, NULL);
