/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 3.1, 14.6.2, 14.8.1 and 16.2.2
 *          (Reqs 14.6.2.24, 16.2.2.8, Table 114); NFC Forum Type 4 Tag Operation 3.0 (T4TOP,
 *          2014-01-23) section 5.5.7, Tables 8 and 24; include/nfc_stack/rw.h ("How long an
 *          NDEF call takes, on a Type 4 tag", "A failed NDEF call on a Type 4 tag",
 *          nfcs_rw_write_ndef())
 */

/*
 * The 5000 ms each Type 4 exchange is given, against a tag that asks for
 * waiting-time extensions during one UpdateBinary. rw.h: an extension the tag
 * asks for before the 5000 ms are up is answered and waited for in full.
 * After them, the first one after each block the reader sends is still
 * answered (Digital 2.3 Req 16.2.5.2); one that follows the reader's own
 * S(WTX) response is not, the exchange returns -ETIMEDOUT and the ISO-DEP
 * session is over. Every request below after the first follows a response,
 * so these tests reach the second rule; the first is tested in
 * tests/backend/digital (test_isodep_timing.c).
 *
 * The card: FWI 8, the largest a card may send (Digital 2.3 Req 14.6.2.24,
 * Table 114), so FWT = 1048576 fc = 77 ms; WTXM 59 in every request, so
 * FWT_TEMP = 59 x FWT = 61865984 fc = 4.56 s (section 16.2.2). It asks for
 * extensions before its answer to the first UpdateBinary of the write (the
 * one that sets NLEN to 0000h, rw.h), which it has carried out by then:
 * - request 1 at once after the command;
 * - request 2 at REQ2_LATE_FC = 4.5 s after the response to request 1, inside
 *   FWT_TEMP and before the 5000 ms of the exchange are up;
 * - then, 1.0 s after the response to request 2, past the 5000 ms but inside
 *   FWT_TEMP, either the answer (two requests) or request 3 (three).
 */

#include <string.h>

#include "itest.h"

/* fc = 13.56 MHz: carrier periods per millisecond. Digital 2.3 section 3.1 (fc). */
#define DOC_FC_PER_MS 13560U
/* WTXM, 1 to 59. Digital 2.3 Req 16.2.2.8. */
#define DOC_WTXM_MAX  59U
/* FWI_T4AT,MAX of a card, Listen Mode. Digital 2.3 Req 14.6.2.24, Table 114. */
#define DOC_FWI_CARD  8U

/* rw.h: each Type 4 exchange is given 5000 ms. */
#define T4_BUDGET_MS 5000

#define REQ2_LATE_FC (4500U * DOC_FC_PER_MS)
#define LAST_LATE_FC (1000U * DOC_FC_PER_MS)

/* Block answers of the card before the first UpdateBinary: one per detection exchange (rw.h). */
#define DETECT_ANSWERS 5U

/* A frame on air from the reader: an I-block carrying an UpdateBinary (T4TOP Table 24). */
#define APDU_INS_AT 2U
#define INS_UPDATE  0xD6U

/* The tag holds a message, asks for @p requests extensions before its first UpdateBinary answer. */
static void setup(const uint8_t *old, size_t n, uint8_t requests)
{
	const struct isodep_card_fault req2 = {
		.flags = ISODEP_CARD_F_LATE,
		.on = ISODEP_CARD_ON_BLOCK,
		.skip = DETECT_ANSWERS + 1U,
		.count = 1,
		.late_fc = REQ2_LATE_FC,
	};
	const struct isodep_card_fault last = {
		.flags = ISODEP_CARD_F_LATE,
		.on = ISODEP_CARD_ON_BLOCK,
		.skip = DETECT_ANSWERS + 2U,
		.count = 1,
		.late_fc = LAST_LATE_FC,
	};

	it_tag_setup(&t4t_spec_b, old, n);
	it_icfg.ats.fwi = DOC_FWI_CARD;
	it_icfg.wtxm[0] = DOC_WTXM_MAX;
	it_icfg.wtxm_len = 1;
	it_card_add();
	it_app.wtx_update = requests;
	it_start();
	(void)it_find();
	it_air_begin();
	isodep_card_emul_set_fault(it_emul, &it_card, &req2);
	isodep_card_emul_set_fault2(it_emul, &it_card, &last);
}

/* The air log index of the first reader I-block that carries an UpdateBinary. */
static uint32_t first_update_frame(void)
{
	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev;

		zassert_ok(st25r3916_emul_air_get(it_emul, k, &ev));
		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.len > APDU_INS_AT &&
		    (ev.bytes[0] & DOC_PCB_TYPE) == DOC_PCB_I &&
		    ev.bytes[APDU_INS_AT] == INS_UPDATE) {
			return k;
		}
	}
	zassert_unreachable("no UpdateBinary on air");

	return 0;
}

/* S(WTX) responses on air from index @p from on; the index of the last one in @p last. */
static uint32_t wtx_responses(uint32_t from, uint32_t *last)
{
	uint32_t n = 0;

	for (uint32_t k = from; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev;

		zassert_ok(st25r3916_emul_air_get(it_emul, k, &ev));
		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.len == 2U &&
		    ev.bytes[0] == DOC_S_WTX) {
			zassert_equal(ev.bytes[1], DOC_WTXM_MAX, "S(WTX) response INF %02x",
				      ev.bytes[1]);
			*last = k;
			n++;
		}
	}

	return n;
}

/*
 * Request 2 comes before the 5000 ms are up, the answer after them, inside
 * the extension: the reader answers request 2, waits the whole FWT_TEMP it
 * asked for (at least 59 x FWT), takes the late answer, and the write
 * succeeds. Catches a reader that cuts a begun wait at the budget.
 */
ZTEST(it_wtx_budget, test_extension_ends_after_budget)
{
	uint8_t old[30];
	uint8_t msg[20];
	struct st25r3916_emul_air_event resp;
	struct st25r3916_emul_air_event upd;
	uint32_t first;
	uint32_t last = 0;
	int ret;

	it_msg_fill(30, old, sizeof(old));
	it_msg_fill(31, msg, sizeof(msg));
	setup(old, sizeof(old), 2);

	ret = nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg));
	zassert_ok(ret, "nfcs_rw_write_ndef() returned %d", ret);
	first = first_update_frame();
	zassert_ok(st25r3916_emul_air_get(it_emul, first, &upd));
	zassert_equal(wtx_responses(first, &last), it_card.iso.stats.wtx_requests,
		      "S(WTX) responses on air");
	/* The second response of the first UpdateBinary: frame first + 2 (I, response 1, 2). */
	zassert_ok(st25r3916_emul_air_get(it_emul, first + 2U, &resp));
	zassert_equal(resp.bytes[0], DOC_S_WTX, "frame after response 1: %02x", resp.bytes[0]);
	zassert_true(resp.start_us - upd.start_us < T4_BUDGET_MS * 1000LL,
		     "response 2 at %lld us, after the budget", resp.start_us - upd.start_us);
	zassert_true(resp.end_us - upd.start_us > T4_BUDGET_MS * 1000LL,
		     "the answer at %lld us, not after the budget", resp.end_us - upd.start_us);
	zassert_true(resp.nrt_fc - DOC_RX_START_DETECT_FC >=
			     DOC_FWT_FC(DOC_FWI_CARD) * DOC_WTXM_MAX,
		     "wait of %u fc after the S(WTX) response", resp.nrt_fc);
	zassert_equal(resp.outcome, ST25R3916_EMUL_AIR_RX, "the late answer not taken");

	(void)it_check_air();
	(void)it_check_updates(msg, sizeof(msg), t4t_spec_b.mlc);
	it_expect_file(msg, sizeof(msg));
	zassert_equal(it_card.iso.stats.wtx_responses, it_card.iso.stats.wtx_requests);

	it_app.wtx_update = 0;
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	it_stop_idle();
}

/*
 * Request 3 comes after the 5000 ms are up and follows the reader's S(WTX)
 * response to request 2: the reader does not answer it, the write returns
 * -ETIMEDOUT and sends nothing more. The tag carried out
 * the UpdateBinary that set NLEN to 0000h and no other: it shows no message,
 * the bytes after NLEN as they were (rw.h nfcs_rw_write_ndef()). The session
 * is over: every call returns -EPROTO and sends nothing until the target is
 * released; found again, it reads as holding no message (rw.h -ENOENT,
 * NLEN 0). Catches a reader that answers past the budget a request that
 * follows its own S(WTX) response, and one that stops answering them early.
 */
ZTEST(it_wtx_budget, test_extension_asked_after_budget)
{
	static const uint8_t cmd[] = {0x00, 0xB0, 0x00, 0x00, 0x02};
	const struct isodep_card_fault none = {0};
	static const uint8_t zero[DOC_NLEN_LEN];
	const uint8_t empty[1] = {0};
	uint8_t old[30];
	uint8_t msg[20];
	uint8_t buf[64];
	uint8_t rx[16];
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(200),
	};
	struct st25r3916_emul_air_event resp;
	struct st25r3916_emul_air_event upd;
	const int64_t tick_us = k_ticks_to_us_ceil64(1);
	uint32_t first;
	uint32_t last = 0;
	uint32_t n;
	uint32_t card_frames;
	size_t len = 0;

	it_msg_fill(32, old, sizeof(old));
	it_msg_fill(33, msg, sizeof(msg));
	setup(old, sizeof(old), 3);

	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)), -ETIMEDOUT);
	first = first_update_frame();
	zassert_ok(st25r3916_emul_air_get(it_emul, first, &upd));
	n = wtx_responses(first, &last);
	zassert_equal(n, 2, "%u S(WTX) responses", n);
	zassert_ok(st25r3916_emul_air_get(it_emul, last, &resp));
	/* No S(WTX) response after the budget ended; the deadline is checked at tick resolution. */
	zassert_true(resp.start_us - upd.start_us < T4_BUDGET_MS * 1000LL + tick_us,
		     "an S(WTX) response at %lld us", resp.start_us - upd.start_us);
	/* Request 3 came after the budget, inside FWT_TEMP, and was taken, not answered. */
	zassert_true(resp.end_us - upd.start_us > T4_BUDGET_MS * 1000LL,
		     "request 3 at %lld us, before the budget ended", resp.end_us - upd.start_us);
	zassert_equal(resp.outcome, ST25R3916_EMUL_AIR_RX, "request 3 not received");
	/* Nothing sent after response 2: request 3 got no response. */
	zassert_equal(last, st25r3916_emul_air_count(it_emul) - 1U,
		      "a frame after the last S(WTX) response");
	zassert_equal(it_card.iso.stats.wtx_requests, 3, "%u S(WTX) requests",
		      it_card.iso.stats.wtx_requests);
	zassert_equal(it_card.iso.stats.wtx_responses, 2);
	zassert_equal(it_card.iso.stats.proto_errors + it_card.iso.stats.tx_errors, 0);

	/* The tag: one UpdateBinary, NLEN 0000h, every other byte as before. */
	zassert_equal(it_tag.updates, 1, "%u UpdateBinary commands", it_tag.updates);
	zassert_true(
		t4t_log_is_update(it_tag_entry(it_tag.exchanges - 1U), 0x0000U, zero, sizeof(zero)),
		"the last command does not set NLEN 0000h");
	it_expect_file(empty, 0);

	/* The session is over: -EPROTO, nothing on air, nothing to the card or the tag. */
	st25r3916_emul_air_clear(it_emul);
	card_frames = it_card.iso.log_count;
	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)), -EPROTO);
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -EPROTO);
	zassert_equal(nfcs_rw_exchange(&it_stack, &xfer), -EPROTO);
	zassert_equal(it_air_frames(), 0, "%u frames sent on an ended session", it_air_frames());
	zassert_equal(it_card.iso.log_count, card_frames, "the card received a frame");
	zassert_equal(it_tag.updates, 1, "the tag received an UpdateBinary");

	/* Released and found again: NLEN 0 reads as no message. */
	isodep_card_emul_set_fault(it_emul, &it_card, &none);
	it_app.wtx_update = 0;
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	(void)it_find();
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
	it_expect_file(empty, 0);
	it_stop_idle();
}

ZTEST_SUITE(it_wtx_budget, NULL, NULL, it_before, it_after, NULL);
