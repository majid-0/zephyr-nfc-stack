/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.5.1, 5.5.6, 5.5.7,
 *          Tables 4, 10, 13, 16, 17, 21, 24, 25; subsys/nfc_stack/tag/t4t.h
 */

/* The context, the parameters of every exchange, the bound macros, no state between calls. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static size_t len;

ZTEST(t4t_args, test_the_context_is_passed_unchanged)
{
	struct nfcs_t4t_tag info;

	/* t4t.h: ctx is passed unchanged to every exchange. */
	t4t_tag_load_b(&tag);
	spy_reset();
	zassert_ok(nfcs_t4t_detect(spy_exchange, &tag, &info));
	zassert_equal_ptr(spy_ctx, &tag);
	zassert_ok(nfcs_t4t_read_ndef(spy_exchange, &tag, rbuf, sizeof(rbuf), &len));
	zassert_equal_ptr(spy_ctx, &tag);
	zassert_ok(nfcs_t4t_write_ndef(spy_exchange, &tag, rbuf, 3U));
	zassert_equal_ptr(spy_ctx, &tag);
	/* 5 + 6 + 8 exchanges, every one through the function given. */
	zassert_equal(spy_calls, 19U);
	zassert_equal(tag.exchanges, 19U);
}

ZTEST(t4t_args, test_every_exchange_has_the_stated_parameters)
{
	t4t_tag_load_b(&tag);
	zassert_ok(nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len));
	zassert_ok(nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, (const uint8_t[]){1, 2, 3, 4}, 4U));
	zassert_equal(tag.exchanges, 14U);

	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		const struct t4t_log_entry *e = &tag.log[k];

		/* t4t.h "Exchanges": flags 0, timeout NFCS_T4T_XFER_TIMEOUT_MS (CHOSEN, 5000). */
		zassert_equal(e->flags, 0U, "exchange %u", k);
		zassert_true(K_TIMEOUT_EQ(e->timeout, K_MSEC(5000)), "exchange %u", k);
		zassert_false(e->rx_null, "exchange %u", k);
	}

	/* Selects: rx_cap 258 (CHOSEN). Tables 10, 13, 21: 13 and 7 command bytes. */
	for (unsigned int k = 0U; k < 14U; k++) {
		const struct t4t_log_entry *e = &tag.log[k];

		if (e->tx[1] == 0xA4) {
			zassert_equal(e->rx_cap, 258U, "exchange %u", k);
			zassert_true((e->tx_len == 13U) || (e->tx_len == 7U));
		} else if (e->tx[1] == 0xB0) {
			/* t4t.h: rx_cap Le + 2. Table 16: 5 bytes. */
			zassert_equal(e->tx_len, 5U);
			zassert_equal(e->rx_cap, (size_t)e->tx[4] + 2U, "exchange %u", k);
		} else {
			/* t4t.h: rx_cap 2. Table 24: 5 + Lc bytes. */
			zassert_equal(e->tx[1], 0xD6);
			zassert_equal(e->tx_len, 5U + e->tx[4]);
			zassert_equal(e->rx_cap, 2U, "exchange %u", k);
		}
	}
	check_xfers(&tag);
}

ZTEST(t4t_args, test_the_bound_macros)
{
	/* T4TOP section 5.5.1: five exchanges. */
	zassert_equal(NFCS_T4T_DETECT_XFERS, 5U);

	/* t4t.h worst cases: Table 4 minima, offsets to 7FFFh (Tables 17, 25), 255-byte pieces. */
	zassert_equal(NFCS_T4T_READ_XFERS(32775U, 15U), 2190U);
	zassert_equal(NFCS_T4T_WRITE_XFERS(32766U, 2U), 16390U);
	zassert_equal(NFCS_T4T_READ_XFERS(0U, 59U), 5U);

	/* The macros against the piece counts the tests derive, n 1 to 2000, every ML 1 to 300. */
	for (uint32_t ml = 1U; ml <= 300U; ml++) {
		size_t p = piece_of((uint16_t)ml);

		for (size_t n = 1U; n <= 2000U; n += 7U) {
			zassert_equal(NFCS_T4T_PIECES(n, ml), DIV_ROUND_UP(n, p));
			zassert_equal(NFCS_T4T_READ_XFERS(n, ml), 5U + DIV_ROUND_UP(n, p));
			zassert_equal(NFCS_T4T_WRITE_XFERS(n, ml), 7U + DIV_ROUND_UP(n, p));
		}
	}

	/* Upper bounds on what the calls really do: a sweep of lengths and limits. */
	static const uint16_t mls[] = {2, 15, 59, 255, 0xFFFF};

	for (size_t a = 0U; a < ARRAY_SIZE(mls); a++) {
		for (size_t n = 1U; n <= 600U; n += 37U) {
			struct t4t_cc_spec s = spec_with(MAX(mls[a], 15U), mls[a], 0x1000);

			load_tag(&s, n);
			zassert_ok(nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, sizeof(rbuf),
						      &len));
			zassert_true(tag.exchanges <= NFCS_T4T_READ_XFERS(n, MAX(mls[a], 15U)));
			restore();
			zassert_ok(nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, wbuf, n));
			zassert_true(tag.exchanges <= NFCS_T4T_WRITE_XFERS(n, mls[a]),
				     "ML %u n %zu: %u", mls[a], n, tag.exchanges);
		}
	}
}

ZTEST(t4t_args, test_nothing_is_kept_between_calls)
{
	static const uint8_t a[] = {0xAA, 0xAB, 0xAC, 0xAD};
	static const uint8_t b[] = {0xB1};
	struct t4t_cc_spec s = spec_with(59, 52, 50);

	/* t4t.h: no state between calls; detection at the start of every call. */
	t4t_tag_load(&tag, &s, 0U);
	t4t_tag_set_msg(&tag, a, sizeof(a));
	pristine = tag;
	zassert_ok(nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len));
	zassert_equal(len, 4U);

	/* Another tag, other identifier and limits, through the same calls. */
	s = spec_with(15, 2, 20);
	s.fid = 0x0101;
	t4t_tag_load(&replay, &s, 0U);
	t4t_tag_set_msg(&replay, b, sizeof(b));
	zassert_ok(nfcs_t4t_read_ndef(t4t_tag_exchange, &replay, rbuf, sizeof(rbuf), &len));
	zassert_equal(len, 1U);
	zassert_equal(rbuf[0], 0xB1);
	check_detect_cmds(&replay, 0U, 0x0101);

	/* A failing call does not leave anything for the next one. */
	tag.app_present = false;
	zassert_equal(nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len),
		      -ENOENT);
	tag.app_present = true;
	t4t_tag_clear_log(&tag);
	zassert_ok(nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len));
	zassert_equal(tag.exchanges, 6U);
	zassert_mem_equal(rbuf, a, sizeof(a));
}

ZTEST(t4t_args, test_every_einval_the_header_lists)
{
	struct nfcs_t4t_tag info;
	struct nfcs_t4t_cc cc;
	uint8_t cmd[260];
	uint8_t piece;
	size_t count;
	const uint8_t ccb[15] = {0};

	t4t_tag_load_b(&tag);
	spy_reset();
	len = 0x5A5AU;

	zassert_equal(nfcs_t4t_cc_parse(NULL, &cc), -EINVAL);
	zassert_equal(nfcs_t4t_cc_parse(ccb, NULL), -EINVAL);
	zassert_equal(nfcs_t4t_build_select_app(NULL), -EINVAL);
	zassert_equal(nfcs_t4t_build_select_file(NULL, 0xE103), -EINVAL);
	zassert_equal(nfcs_t4t_build_read(NULL, 0, 2), -EINVAL);
	zassert_equal(nfcs_t4t_build_read(cmd, 0x8000, 2), -EINVAL);
	zassert_equal(nfcs_t4t_build_read(cmd, 0, 0), -EINVAL);
	zassert_equal(nfcs_t4t_build_update(NULL, sizeof(cmd), 0, ccb, 2), -EINVAL);
	zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), 0, NULL, 2), -EINVAL);
	zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), 0x8000, ccb, 2), -EINVAL);
	zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), 0, ccb, 0), -EINVAL);
	zassert_equal(nfcs_t4t_resp_check(NFCS_T4T_CMD_READ, 0, NULL, 2), -EINVAL);
	zassert_equal(nfcs_t4t_resp_check(NFCS_T4T_CMD_READ, 0,
					  &(struct nfcs_xfer){.rx = NULL, .rx_len = 4}, 2),
		      -EINVAL);
	zassert_equal(nfcs_t4t_resp_check((enum nfcs_t4t_cmd)7, 0,
					  &(struct nfcs_xfer){.rx = cmd, .rx_len = 2}, 0),
		      -EINVAL);
	zassert_equal(nfcs_t4t_pieces(3, 59, NULL, &count), -EINVAL);
	zassert_equal(nfcs_t4t_pieces(3, 59, &piece, NULL), -EINVAL);
	zassert_equal(nfcs_t4t_pieces(0, 59, &piece, &count), -EINVAL);
	zassert_equal(nfcs_t4t_pieces(3, 0, &piece, &count), -EINVAL);
	zassert_equal(nfcs_t4t_detect(NULL, &tag, &info), -EINVAL);
	zassert_equal(nfcs_t4t_detect(spy_exchange, &tag, NULL), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef(NULL, &tag, rbuf, 10, &len), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef(spy_exchange, &tag, NULL, 10, &len), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef(spy_exchange, &tag, rbuf, 0, &len), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef(spy_exchange, &tag, rbuf, 10, NULL), -EINVAL);
	zassert_equal(nfcs_t4t_write_ndef(NULL, &tag, rbuf, 3), -EINVAL);
	zassert_equal(nfcs_t4t_write_ndef(spy_exchange, &tag, NULL, 3), -EINVAL);
	zassert_equal(nfcs_t4t_write_ndef(spy_exchange, &tag, rbuf, 0), -EINVAL);

	/* t4t.h: nothing was sent, *len not written. */
	zassert_equal(spy_calls, 0U);
	zassert_equal(len, 0x5A5AU);
}

ZTEST_SUITE(t4t_args, NULL, NULL, NULL, NULL, NULL);
