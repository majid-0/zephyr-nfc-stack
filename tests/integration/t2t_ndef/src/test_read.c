/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Appendices B.1 and B.2;
 *          NFC Forum Type 2 Tag Operation 1.1 Table 3; include/nfc_stack/rw.h
 */

/* nfcs_rw_read_ndef() from the application down to the tag's memory. */

#include <string.h>

#include "itest.h"

/* A static tag of T2TOP Appendix B.1 holding a short message, read in one call. */
ZTEST(it_read, test_read_static)
{
	static struct img im;
	uint8_t msg[20];
	uint32_t frames;

	it_msg_fill(0, msg, sizeof(msg));
	it_img_b1(&im, msg, sizeof(msg));
	it_card_add(0, it_id0, sizeof(it_id0), &tag);

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	it_read_expect(msg, sizeof(msg));

	frames = it_check_air(0, false);
	zassert_true(frames >= 1, "no READ on air");
	zassert_equal(tag.writes, 0, "a WRITE reached the tag");
	zassert_equal(tag.bad_cmds, 0, "a command that is neither READ nor WRITE");
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "a read changed the tag");
	it_stop_idle();
}

/*
 * A dynamic tag of T2TOP Appendix B.2 (lock and reserved areas) holding an
 * 80-byte message: data indexes 12 to 91, ByteAddr 28 to 107, blocks 7 to 26,
 * which no single READ of 16 bytes covers (T2TOP section 5.1).
 */
ZTEST(it_read, test_read_dynamic)
{
	static struct img im;
	uint8_t msg[80];
	uint32_t frames;

	it_msg_fill(1, msg, sizeof(msg));
	it_img_b2(&im, 0x0CU, msg, sizeof(msg));
	it_card_add(0, it_id1, sizeof(it_id1), &tag);

	it_start();
	(void)it_find(it_id1, sizeof(it_id1));
	it_air_begin();
	it_read_expect(msg, sizeof(msg));

	frames = it_check_air(0, false);
	/* 20 blocks hold the message; a READ returns 4. T2TOP section 5.1. */
	zassert_true(frames >= 1 + 20 / 4, "%u READs", frames);
	zassert_equal(tag.writes, 0);
	zassert_equal(tag.bad_cmds, 0);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	it_stop_idle();
}

/*
 * A buffer one byte too small: -EMSGSIZE with the length, the buffer
 * unchanged (rw.h, nfcs_rw_read_ndef()), and the next read with room works.
 */
ZTEST(it_read, test_read_buffer_too_small)
{
	static struct img im;
	uint8_t msg[30];
	uint8_t buf[sizeof(msg) - 1];
	size_t len = 0;

	it_msg_fill(2, msg, sizeof(msg));
	it_img_b1(&im, msg, sizeof(msg));
	it_card_add(0, it_id0, sizeof(it_id0), &tag);

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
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
