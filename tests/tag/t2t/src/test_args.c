/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Tables 3 and 4;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Table 55 (ACK);
 *          subsys/nfc_stack/tag/t2t.h
 */

/* Arguments, the context, and the parameters of every exchange. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static uint8_t buf[64];
static void *seen_ctx;
static unsigned int calls;

/* An exchange function that records its context and serves the model. */
static int spy(void *ctx, struct nfcs_xfer *xfer)
{
	seen_ctx = ctx;
	calls++;

	return t2t_tag_exchange(&tag, xfer);
}

static void load(void)
{
	t2t_tag_load_b1(&tag);
	/* Figure 5 with a 3-byte message: 03 03 D0 00 00 FE. */
	memcpy(&tag.mem[16], ((uint8_t[]){0x03, 0x03, 0xD0, 0x00, 0x00, 0xFE}), 6);
	calls = 0U;
	seen_ctx = NULL;
}

ZTEST(t2t_args, test_detect_rejects_null_arguments)
{
	struct nfcs_t2t_tag info;

	load();
	/* t2t.h detect: -EINVAL for NULL fn or tag; nothing sent. */
	zassert_equal(nfcs_t2t_detect(NULL, &tag, &info), -EINVAL);
	zassert_equal(nfcs_t2t_detect(spy, &tag, NULL), -EINVAL);
	zassert_equal(calls, 0U);
	zassert_equal(tag.exchanges, 0U);
}

ZTEST(t2t_args, test_read_rejects_bad_arguments)
{
	size_t len = 0x1234U;

	load();
	/* t2t.h read: fn, msg or len NULL, or cap 0; nothing sent, *len not written. */
	zassert_equal(nfcs_t2t_read_ndef(NULL, &tag, buf, sizeof(buf), &len), -EINVAL);
	zassert_equal(nfcs_t2t_read_ndef(spy, &tag, NULL, sizeof(buf), &len), -EINVAL);
	zassert_equal(nfcs_t2t_read_ndef(spy, &tag, buf, sizeof(buf), NULL), -EINVAL);
	zassert_equal(nfcs_t2t_read_ndef(spy, &tag, buf, 0U, &len), -EINVAL);
	zassert_equal(calls, 0U);
	zassert_equal(len, 0x1234U);
}

ZTEST(t2t_args, test_write_rejects_bad_arguments)
{
	load();
	/* t2t.h write: fn or msg NULL, or len 0; nothing sent. */
	zassert_equal(nfcs_t2t_write_ndef(NULL, &tag, buf, 3U), -EINVAL);
	zassert_equal(nfcs_t2t_write_ndef(spy, &tag, NULL, 3U), -EINVAL);
	zassert_equal(nfcs_t2t_write_ndef(spy, &tag, buf, 0U), -EINVAL);
	zassert_equal(calls, 0U);
}

ZTEST(t2t_args, test_the_context_is_passed_unchanged)
{
	static int token;
	struct nfcs_t2t_tag info;
	size_t len;

	load();
	zassert_ok(nfcs_t2t_detect(spy, &token, &info));
	zassert_equal_ptr(seen_ctx, &token);

	/* A NULL context is passed as it is. */
	seen_ctx = &token;
	zassert_ok(nfcs_t2t_read_ndef(spy, NULL, buf, sizeof(buf), &len));
	zassert_is_null(seen_ctx);
	zassert_equal(len, 3U);

	seen_ctx = NULL;
	zassert_ok(nfcs_t2t_write_ndef(spy, &token, (uint8_t[]){1, 2}, 2U));
	zassert_equal_ptr(seen_ctx, &token);
}

ZTEST(t2t_args, test_every_exchange_has_the_stated_parameters)
{
	size_t len;

	load();

	/* One call of each kind; check_xfers() states the rules and their sources. */
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
	check_xfers(&tag);
	/* READ 30h 03h first (T2TOP Table 3, t2t.h). */
	zassert_mem_equal(tag.log[0].tx, ((uint8_t[]){0x30, 0x03}), 2);
	zassert_equal(tag.log[0].tx_len, 2U);

	t2t_tag_clear_log(&tag);
	zassert_ok(nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, (uint8_t[]){0xAB}, 1U));
	check_xfers(&tag);
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		const struct t2t_log_entry *e = &tag.log[k];

		if (t2t_log_is_write(e)) {
			/* WRITE A2h BNo and 4 bytes (T2TOP Table 4). */
			zassert_equal(e->tx_len, 6U);
			zassert_equal(e->tx[0], 0xA2);
		}
	}
	zassert_true(log_writes(&tag) > 0U);
	/* Figure 5, write 1 byte: 03 01 AB FE in block 4, after 03 00 AB FE. */
	zassert_mem_equal(&tag.mem[16], ((uint8_t[]){0x03, 0x01, 0xAB, 0xFE}), 4);
}

ZTEST(t2t_args, test_nothing_is_kept_between_calls)
{
	struct nfcs_t2t_tag info;
	size_t len;

	/* t2t.h: no state between calls; detection at the start of every call. */
	load();
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
	zassert_equal(len, 3U);

	/* Another tag behind the same function: the new content is read. */
	tag.mem[17] = 0x01;
	tag.mem[18] = 0x77;
	t2t_tag_clear_log(&tag);
	zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, buf, sizeof(buf), &len));
	zassert_equal(len, 1U);
	zassert_equal(buf[0], 0x77);
	zassert_equal(t2t_log_bno(&tag.log[0]), 3U);

	t2t_tag_clear_log(&tag);
	zassert_ok(nfcs_t2t_detect(t2t_tag_exchange, &tag, &info));
	zassert_equal(t2t_log_bno(&tag.log[0]), 3U);
}

ZTEST(t2t_args, test_the_tag_description_has_the_stated_size)
{
	/* t2t.h "Memory": struct nfcs_t2t_tag is 64 bytes; the same on mps2/an385. */
	zassert_equal(sizeof(struct nfcs_t2t_tag), 64U);
}

ZTEST_SUITE(t2t_args, NULL, NULL, NULL, NULL, NULL);
