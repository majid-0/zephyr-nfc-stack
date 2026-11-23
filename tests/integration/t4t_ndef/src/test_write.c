/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.1.2.1, 5.4 and
 *          5.5.7, Tables 4, 24, 25 and 29; NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          sections 14.8.1, 16.2.2, 16.3.2 (S(WTX), FWT_TEMP), Tables 77 and 114;
 *          include/nfc_stack/rw.h
 *          (nfcs_rw_write_ndef())
 */

/*
 * nfcs_rw_write_ndef() then nfcs_rw_read_ndef(), from the application through
 * ISO-DEP to the tag's files. The order on the tag's side is what rw.h
 * states: NLEN 0000h, the message, NLEN last (it_check_updates()).
 */

#include <string.h>

#include "itest.h"

/* rw.h "How long an NDEF call takes, on a Type 4 tag": a write makes at most 7 + ceil(n / p). */
static void expect_write_exchanges(size_t n, uint16_t mlc)
{
	size_t p = MIN((size_t)mlc, (size_t)DOC_PIECE_MAX);

	zassert_true(it_tag.exchanges <= 7U + DIV_ROUND_UP(n, p), "%u exchanges for %zu bytes",
		     it_tag.exchanges, n);
}

/* Write @p msg on the tag set up, check it on the tag's side and on air, read it back. */
static void write_then_read(const uint8_t *msg, size_t n, uint16_t mlc)
{
	int ret;

	it_start();
	(void)it_find();
	it_air_begin();
	ret = nfcs_rw_write_ndef(&it_stack, msg, n);
	zassert_ok(ret, "nfcs_rw_write_ndef() returned %d", ret);
	(void)it_check_air();
	(void)it_check_updates(msg, n, mlc);
	expect_write_exchanges(n, mlc);
	it_expect_file(msg, n);

	it_air_begin();
	it_read_expect(msg, n);
	(void)it_check_air();
	zassert_equal(it_tag.updates, 0, "a read sent an UpdateBinary");
	it_stop_idle();
}

/*
 * One piece: 20 bytes, under MLc 52, on the empty (INITIALIZED) tag of
 * Appendix C's CC. A write turns it READ/WRITE (T4TOP RQ_T4T_NDA_063).
 */
ZTEST(it_write, test_write_one_piece)
{
	uint8_t msg[20];

	it_msg_fill(3, msg, sizeof(msg));
	it_tag_setup(&t4t_spec_b, NULL, 0);
	it_card_add();
	write_then_read(msg, sizeof(msg), t4t_spec_b.mlc);
	zassert_equal(it_tag.updates_done, 0, "the read wrote");
}

/*
 * Several pieces: 120 bytes over an older 30-byte message on a tag of MLc 52
 * (T4TOP Table 4: the most data one UpdateBinary takes). The bytes after the
 * new message keep their content (rw.h).
 */
ZTEST(it_write, test_write_several_pieces)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	uint8_t old[30];
	uint8_t msg[120];

	it_msg_fill(4, old, sizeof(old));
	it_msg_fill(5, msg, sizeof(msg));
	it_tag_setup(&spec, old, sizeof(old));
	it_card_add();
	write_then_read(msg, sizeof(msg), spec.mlc);
}

/*
 * A message that fills the NDEF file exactly: 48 bytes in a file of 50
 * (T4TOP section 5.1.2.1: the maximum NDEF file size counts NLEN).
 */
ZTEST(it_write, test_write_fills_file)
{
	uint8_t msg[48];

	it_msg_fill(6, msg, sizeof(msg));
	it_tag_setup(&t4t_spec_b, NULL, 0);
	it_card_add();
	write_then_read(msg, sizeof(msg), t4t_spec_b.mlc);
}

/*
 * A message one byte too long for the file: 49 + 2 > 50 (T4TOP section
 * 5.5.7, update procedure item 1). rw.h: -ENOSPC, the tag unchanged; no UpdateBinary
 * reaches it. The old message still reads back.
 */
ZTEST(it_write, test_write_no_room)
{
	uint8_t old[10];
	uint8_t msg[49];

	it_msg_fill(7, old, sizeof(old));
	it_msg_fill(8, msg, sizeof(msg));
	it_tag_setup(&t4t_spec_b, old, sizeof(old));
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)), -ENOSPC);
	(void)it_check_air();
	zassert_equal(it_tag.updates, 0, "%u UpdateBinary commands", it_tag.updates);
	it_expect_unchanged();
	it_read_expect(old, sizeof(old));
	it_stop_idle();
}

/*
 * A read-only tag: NDEF file write access FFh (T4TOP section 5.1.2.1,
 * READ-ONLY state of section 5.4.3, RQ_T4T_NDA_013). rw.h: the write is -EACCES with the tag
 * unchanged; no UpdateBinary reaches it; the message still reads.
 */
ZTEST(it_write, test_write_read_only)
{
	struct t4t_cc_spec spec = t4t_spec_b;
	uint8_t old[30];
	uint8_t msg[10];

	spec.write_access = DOC_ACCESS_NONE;
	it_msg_fill(9, old, sizeof(old));
	it_msg_fill(10, msg, sizeof(msg));
	it_tag_setup(&spec, old, sizeof(old));
	it_card_add();

	it_start();
	(void)it_find();
	it_air_begin();
	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)), -EACCES);
	(void)it_check_air();
	zassert_equal(it_tag.updates, 0, "%u UpdateBinary commands", it_tag.updates);
	it_expect_unchanged();
	it_read_expect(old, sizeof(old));
	it_stop_idle();
}

/* WTXM the tag asks for while it writes, and when its answer comes after the S(WTX) response. */
#define WTX_M        8U
/*
 * Later than the reader may wait after a plain block, FWT + Delta FWT_T4AT +
 * Delta T_T4AT,POLL = 65536 + 49152 + 222384 = 337072 fc (Digital 2.3 Req
 * 14.8.1.3, Table 114), and within FWT_TEMP = FWT x WTXM = 524288 fc
 * (section 16.2.2),
 * so the answer is taken only if the reader honours the extension.
 */
#define WTX_DELAY_FC 500000U

/*
 * A tag that asks for more time with an S(WTX) request before answering each
 * UpdateBinary (Digital 2.3 section 16.2.2, Req 16.2.5.7). The reader answers
 * each with an S(WTX) response of the same WTXM (Req 16.2.2.12) and then waits
 * at least FWT_TEMP + Delta FWT_T4AT (Req 16.3.2.1); the write succeeds
 * within rw.h's budget of 5000 ms per exchange, and the message reads back.
 */
ZTEST(it_write, test_write_wtx)
{
	const struct t4t_cc_spec spec = it_spec_b_size(0x0400U);
	uint8_t msg[120];
	unsigned int updates;
	uint32_t responses = 0;
	int ret;

	it_msg_fill(11, msg, sizeof(msg));
	it_tag_setup(&spec, NULL, 0);
	it_icfg.wtxm[0] = WTX_M;
	it_icfg.wtxm_len = 1;
	it_icfg.wtx_delay_fc = WTX_DELAY_FC;
	it_card_add();
	it_app.wtx_update = 1;

	it_start();
	(void)it_find();
	it_air_begin();
	ret = nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg));
	zassert_ok(ret, "nfcs_rw_write_ndef() returned %d", ret);
	(void)it_check_air();
	updates = it_check_updates(msg, sizeof(msg), spec.mlc);
	it_expect_file(msg, sizeof(msg));
	zassert_equal(it_card.iso.stats.wtx_requests, updates, "%u S(WTX) requests for %u updates",
		      it_card.iso.stats.wtx_requests, updates);
	zassert_equal(it_card.iso.stats.wtx_responses, updates, "%u S(WTX) responses",
		      it_card.iso.stats.wtx_responses);

	/* Each S(WTX) response on air: F2h, the request's WTXM, and a wait of FWT_TEMP or more. */
	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev;

		zassert_ok(st25r3916_emul_air_get(it_emul, k, &ev));
		if (ev.kind != ST25R3916_EMUL_AIR_FRAME || ev.len != 2U ||
		    ev.bytes[0] != DOC_S_WTX) {
			continue;
		}
		zassert_equal(ev.bytes[1], WTX_M, "S(WTX) response INF %02x", ev.bytes[1]);
		zassert_true(ev.nrt_fc - DOC_RX_START_DETECT_FC >= DOC_FWT_FC(IT_ATS_FWI) * WTX_M,
			     "wait of %u fc after the S(WTX) response", ev.nrt_fc);
		responses++;
	}
	zassert_equal(responses, updates, "%u S(WTX) responses on air", responses);

	it_app.wtx_update = 0;
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	it_stop_idle();
}

ZTEST_SUITE(it_write, NULL, NULL, it_before, it_after, NULL);
