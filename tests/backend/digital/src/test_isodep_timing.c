/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.10, 14.6, 14.8, 16.2.2,
 *          16.2.6, 16.2.7, 16.3.2 and B.2, B.7 (Tables 22, 23, 54, 75 to 79, 109, 114)
 */

/*
 * Every wait of digital_isodep.h computed from the documents' formulas and
 * compared with the chip's timer values in the air log and with the gaps
 * measured on it; then the timeout of an exchange (xfer->timeout), a budget
 * checked between blocks that never shortens a wait (digital_isodep.h,
 * Budget); then the mask receive time of every ISO-DEP frame
 * (digital_isodep.h, Frames).
 * Measured times carry the tick rate's slack (slack_us()).
 */

#include <string.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id4[] = {0x51, 0x52, 0x53, 0x54};

ZTEST_SUITE(digital_isodep_timing, NULL, NULL, iso_before, iso_after, NULL);

static uint8_t rx[600];

/*
 * PCBs, Digital 2.3 section 16.1.3: R(ACK) 1010 0x1xb and R(NAK) 1011 0x1xb
 * (Table 76), compared with b4 (DID) and b1 (block number) masked off; the
 * S(WTX) PCB 1111 0010b (Table 77).
 */
#define DOC_PCB_R_MASK 0xF6U
#define DOC_PCB_R_ACK  0xA2U
#define DOC_PCB_R_NAK  0xB2U
#define DOC_PCB_S_WTX  0xF2U

static void start(uint8_t fwi)
{
	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fwi = fwi;
	iso_activate_be(id4, sizeof(id4));
}

/*
 * Slack of a measured frame: the emulated chip's end of transmission, start
 * and end of answer or no-response expiry are k_timer events, each rounded
 * up to a tick and one more; 4 ticks and 2 ms cover them at any tick rate.
 */
static int64_t slack_us(void)
{
	return 4 * test_tick_us() + 2000;
}

/*
 * FWT for several FWI, FWI 0 among them (section 14.6.2): the no-response
 * time of each block is FWT + Delta FWT_T4AT + Delta T_T4AT,POLL - margin
 * after the chip's rounding (Req 14.8.1.3), the silence measured on air
 * lasts at least FWT + Delta FWT_T4AT and not much more than that wait, the
 * mask follows the frame's last bit (Req 6.10.1.5). The I-block and three
 * R(NAK)s (digital_isodep.h, Retries), then -ETIMEDOUT.
 */
DTEST(digital_isodep_timing, test_fwt_waits)
{
	static const uint8_t fwis[] = {0, 1, 4, 6, 8, 15};
	const struct isodep_card_fault silent = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_SILENT, .count = 4};

	for (size_t k = 0; k < ARRAY_SIZE(fwis); k++) {
		uint8_t fwi = fwis[k] == 15 ? 4 : fwis[k];
		uint32_t fwt = DOC_FWT_FC(fwi);
		uint32_t mark;
		uint32_t from;

		start(fwis[k]);
		iso_fault(0, &silent);
		mark = test_air_count();
		from = iso_log_count(0);
		zassert_equal(
			iso_xchg((const uint8_t[]){0x0F}, 1, rx, sizeof(rx), NULL, K_SECONDS(3)),
			-ETIMEDOUT);
		zassert_equal(iso_air_frames(mark), 4);
		for (uint32_t f = 0; f < 4; f++) {
			struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, f));
			const struct isodep_card_log_entry *e = iso_log_at(0, from + f);
			int64_t took = ev.end_us - ev.start_us;
			uint64_t air = ISO_AIR_FC(e->len);

			zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE);
			zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(fwt)),
				      "FWI %u frame %u: no-response %u fc", fwis[k], f, ev.nrt_fc);
			iso_expect_mask(&ev, iso_last_bit(e->bytes, e->len - 2U));
			zassert_true(took >= iso_fc_us_floor(air + fwt + DOC_DFWT_FC),
				     "FWI %u: silence of %lld us", fwis[k], took);
			zassert_true(took <= iso_fc_us_ceil(air + TEST_ISO_WAIT_FC(fwt)) +
						     slack_us(),
				     "FWI %u: silence of %lld us", fwis[k], took);
		}
		test_check_timing(mark);
	}
}

/*
 * The window between FWT + Delta FWT_T4AT and FWT + Delta FWT_T4AT + Delta
 * T_T4AT,POLL, where Req 14.8.1.3 lets the reader accept or time out: the
 * header waits to Delta T_T4AT,POLL - margin, so an answer just into it and
 * one late into it are taken; one after the whole window is a Timeout Error
 * (R(NAK)s). An answer on time, at FWT, and one just inside FWT + Delta
 * FWT_T4AT, where the reader SHALL still wait, are taken.
 */
DTEST(digital_isodep_timing, test_answer_window)
{
	const uint32_t fwt = DOC_FWT_FC(4);
	const uint32_t delays[] = {fwt - 200, fwt + DOC_DFWT_FC - 2000, fwt + DOC_DFWT_FC + 2000,
				   TEST_ISO_WAIT_FC(fwt) - 2000};
	size_t got;

	start(4);
	for (size_t k = 0; k < ARRAY_SIZE(delays); k++) {
		uint32_t mark = test_air_count();

		iso_cfg[0].delay_fc = delays[k];
		zassert_ok(iso_xchg((const uint8_t[]){0x01}, 1, rx, sizeof(rx), &got, K_SECONDS(1)),
			   "answer %u fc after the block", delays[k]);
		zassert_equal(iso_air_frames(mark), 1, "answer %u fc: R-block sent", delays[k]);
	}
	iso_cfg[0].delay_fc = TEST_ISO_WAIT_FC(fwt) + 13560 + 2000;
	{
		uint32_t mark = test_air_count();

		zassert_equal(
			iso_xchg((const uint8_t[]){0x01}, 1, rx, sizeof(rx), &got, K_SECONDS(1)),
			-ETIMEDOUT);
		zassert_equal(iso_air_frames(mark), 4, "three R(NAK)s");
	}
}

/*
 * FWT_TEMP: after an S(WTX) response the wait is FWT_TEMP + Delta FWT_T4AT
 * + Delta T_T4AT,POLL - margin (Req 16.3.2.1), measured as silence on air
 * when the card says nothing more.
 */
DTEST(digital_isodep_timing, test_fwt_temp_wait)
{
	static const uint8_t ms[] = {1, 3, 7};

	for (size_t k = 0; k < ARRAY_SIZE(ms); k++) {
		const uint32_t temp = DOC_FWT_FC(5) * ms[k];
		const struct isodep_card_fault silent = {.on = ISODEP_CARD_ON_BLOCK,
							 .flags = ISODEP_CARD_F_SILENT,
							 .pattern = BIT(1)};
		struct st25r3916_emul_air_event ev;
		uint32_t mark;

		start(5);
		iso_cfg[0].wtx_answer = 1;
		iso_cfg[0].wtxm[0] = ms[k];
		iso_cfg[0].wtxm_len = 1;
		iso_fault(0, &silent);
		mark = test_air_count();
		zassert_ok(
			iso_xchg((const uint8_t[]){0x02}, 1, rx, sizeof(rx), NULL, K_SECONDS(2)));
		ev = test_air(iso_air_frame(mark, 1));
		zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(temp)), "WTXM %u", ms[k]);
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE);
		zassert_true(ev.end_us - ev.start_us >=
				     iso_fc_us_floor(ISO_AIR_FC(4) + temp + DOC_DFWT_FC),
			     "WTXM %u: %lld us", ms[k], ev.end_us - ev.start_us);
		zassert_true(ev.end_us - ev.start_us <=
				     iso_fc_us_ceil(ISO_AIR_FC(4) + TEST_ISO_WAIT_FC(temp)) +
					     slack_us(),
			     "WTXM %u: %lld us", ms[k], ev.end_us - ev.start_us);
		/* FWT_TEMP ends with the next block (Req 16.3.2.3): the R(NAK) waits FWT. */
		ev = test_air(iso_air_frame(mark, 2));
		zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(DOC_FWT_FC(5))));
	}
}

/*
 * The wait after each card block before the reader's next one, FDT_A,POLL,MIN
 * (Req 6.10.3.1), in a long chained exchange both ways; the mask of every
 * reader frame by its last bit, from the bytes the card received.
 */
DTEST(digital_isodep_timing, test_gaps_and_masks)
{
	static uint8_t cmd[200];
	uint32_t mark;
	uint32_t from;
	uint32_t frames;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = 0;
	iso_cfg[0].chunk = 7;
	iso_activate_be(id4, sizeof(id4));
	for (size_t i = 0; i < sizeof(cmd); i++) {
		cmd[i] = (uint8_t)(i * 29U);
	}
	iso_apps[0].len = 90;
	for (uint8_t b = 0; b < 8; b++) {
		iso_clear(0);
		mark = test_air_count();
		from = iso_log_count(0);
		cmd[0] = b;
		zassert_ok(iso_xchg(cmd, 30 + b, rx, sizeof(rx), NULL, K_SECONDS(2)));
		test_check_timing(mark);
		frames = iso_air_frames(mark);
		zassert_true(frames > 10);
		for (uint32_t f = 0, e = from; f < frames; f++) {
			struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, f));
			const struct isodep_card_log_entry *le;

			while (iso_log_at(0, e)->tx) {
				e++;
			}
			le = iso_log_at(0, e++);
			zassert_equal(ev.bytes[0], le->bytes[0], "frame %u", f);
			iso_expect_mask(&ev, iso_last_bit(le->bytes, le->len - 2U));
		}
	}
}

/* --- The budget (digital_isodep.h, Budget, Bound) ------------------------- */

/* Reader frames since @p from whose PCB & @p mask == @p val, one byte long when @p one. */
static uint32_t pcbs_on_air(uint32_t from, uint8_t mask, uint8_t val, bool one)
{
	uint32_t n = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && (ev.bytes[0] & mask) == val &&
		    (!one || ev.len == 1)) {
			n++;
		}
	}

	return n;
}

/*
 * The overrun the header allows past xfer->timeout (nfcs_dig_isodep_exchange(),
 * Bound): 1 tick + 500 us + (n + 2) x 2048 fc + W + Td + 4096 fc + 1048576 fc +
 * 20 ms + 6 ticks, n the bytes of the longest block sent and W the protocol
 * wait of the last frame, plus the SPI transfers and the processing, for
 * which the emulated chip is given 2 ms. W + Td + 4096 fc is the most the
 * chip can be loaded with for W; the exact load is test_chip_nrt(W), W plus
 * the start-detection delay rounded up to the timer's step (DS12484 and
 * DS13541 Tables 38, 49 to 51), which is used here.
 */
static int64_t overrun_us(uint32_t n, uint32_t w_fc)
{
	return 7 * test_tick_us() + DOC_FDT_POLL_US +
	       iso_fc_us_ceil((uint64_t)(n + 2U) * 2048U + test_chip_nrt(w_fc) + 1048576U) + 20000 +
	       2000;
}

/*
 * The overrun the header allows when an S(WTX) response is owed after the
 * deadline (Bound): the frame started before it and that response, each
 * with its wait: 1 tick + 2 x 500 us + (n + 6) x 2048 fc + W + W' +
 * 2 x (Td + 4096 fc + 1048576 fc + 20 ms + 6 ticks), plus 2 ms for the SPI
 * transfers and the processing of each of the two frames; each wait as the
 * chip is loaded with it, test_chip_nrt(), as in overrun_us().
 */
static int64_t overrun2_us(uint32_t n, uint32_t w_fc, uint32_t w2_fc)
{
	return 13 * test_tick_us() + 2 * DOC_FDT_POLL_US +
	       iso_fc_us_ceil((uint64_t)(n + 6U) * 2048U + test_chip_nrt(w_fc) +
			      test_chip_nrt(w2_fc) + 2U * 1048576U) +
	       2 * (20000 + 2000);
}

/* True when air event @p ev is an S(WTX) response of the reader: F2h and WTXM (Table 77). */
static bool is_wtx_response(const struct st25r3916_emul_air_event *ev)
{
	return ev->kind == ST25R3916_EMUL_AIR_FRAME && ev->len == 2U &&
	       ev->bytes[0] == DOC_PCB_S_WTX;
}

/*
 * Every frame since @p from started no later than the deadline @p d_us (and
 * the tick the deadline may lie past the call's start), and, when the call
 * stopped before its protocol's end, the last frame ended no earlier than
 * shortly before the deadline: a frame that ended well before it would have
 * been followed by another (Budget: checked before every frame after the
 * first).
 */
static void expect_frames_before_deadline(uint32_t from, int64_t d_us, bool stopped_by_budget)
{
	uint32_t frames = iso_air_frames(from);
	struct st25r3916_emul_air_event last;

	zassert_true(frames >= 1);
	for (uint32_t f = 0; f < frames; f++) {
		struct st25r3916_emul_air_event ev = test_air(iso_air_frame(from, f));

		zassert_true(ev.start_us <= d_us + 2 * test_tick_us() + 1000,
			     "frame %u started %lld us after the deadline", f, ev.start_us - d_us);
	}
	last = test_air(iso_air_frame(from, frames - 1));
	if (stopped_by_budget) {
		zassert_true(last.end_us >= d_us - 3 * test_tick_us() - 2000,
			     "stopped %lld us before the deadline", d_us - last.end_us);
	}
}

/*
 * A timeout shorter than FWT (1 ms, and half of FWT) with a card that
 * answers just inside FWT (FWI 8, 2000 fc before it): the wait is the
 * protocol's whole wait (Req 14.8.1.3), so the answer is taken and the
 * exchange returns 0.
 */
DTEST(digital_isodep_timing, test_answer_inside_fwt_with_short_timeout)
{
	const uint32_t fwt = DOC_FWT_FC(8);
	const k_timeout_t timeouts[] = {K_MSEC(1), K_USEC(iso_fc_us_floor(fwt / 2U))};

	for (size_t k = 0; k < ARRAY_SIZE(timeouts); k++) {
		struct st25r3916_emul_air_event ev;
		uint32_t mark;
		size_t got = 0;

		start(8);
		iso_cfg[0].delay_fc = fwt - 2000U;
		mark = test_air_count();
		zassert_ok(iso_xchg((const uint8_t[]){0x21}, 1, rx, sizeof(rx), &got, timeouts[k]),
			   "timeout %u: the answer inside FWT was not taken", (unsigned int)k);
		zassert_equal(got, 1);
		zassert_equal(rx[0], 0x21);
		zassert_equal(iso_air_frames(mark), 1);
		ev = test_air(iso_air_frame(mark, 0));
		zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(fwt)), "wait %u fc",
			      ev.nrt_fc);
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX);
	}
}

/*
 * The no-response time on air is the protocol's whole wait, FWT + Delta
 * FWT_T4AT + Delta T_T4AT,POLL - margin (Req 14.8.1.3), whatever the
 * timeout: 1 ms, half of FWT, and one and a half waits, at FWI 4, 8 and 10.
 * The card is silent. Each frame waits in full and the silence measured on
 * air lasts at least FWT + Delta FWT_T4AT; the timeout is checked between
 * frames, so a timeout
 * shorter than the wait ends the call after the first frame, with no
 * R(NAK); the call returns within the bound the header gives; the session
 * is then dead (digital_isodep.h, Session).
 */
DTEST(digital_isodep_timing, test_waits_never_cut)
{
	static const uint8_t fwis[] = {4, 8, 10};
	const struct isodep_card_fault silent = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_SILENT, .count = 4};

	for (size_t f = 0; f < ARRAY_SIZE(fwis); f++) {
		const uint32_t fwt = DOC_FWT_FC(fwis[f]);
		const uint32_t w = TEST_ISO_WAIT_FC(fwt);
		const int64_t t_us[] = {1000, iso_fc_us_floor(fwt / 2U),
					iso_fc_us_ceil((uint64_t)w + w / 2U)};

		for (size_t k = 0; k < ARRAY_SIZE(t_us); k++) {
			uint32_t mark;
			uint32_t frames;
			int64_t t0;
			int64_t took;
			int ret;

			start(fwis[f]);
			iso_fault(0, &silent);
			mark = test_air_count();
			t0 = test_now_us();
			ret = iso_xchg((const uint8_t[]){0x22}, 1, rx, sizeof(rx), NULL,
				       K_USEC(t_us[k]));
			took = test_now_us() - t0;
			zassert_equal(ret, -ETIMEDOUT, "FWI %u, timeout %lld us", fwis[f], t_us[k]);
			frames = iso_air_frames(mark);
			if (t_us[k] < iso_fc_us_floor(w)) {
				zassert_equal(frames, 1, "FWI %u, timeout %lld us: %u frames",
					      fwis[f], t_us[k], frames);
			}
			zassert_true(frames <= 4);
			for (uint32_t i = 0; i < frames; i++) {
				struct st25r3916_emul_air_event ev =
					test_air(iso_air_frame(mark, i));

				zassert_equal(ev.nrt_fc, iso_chip_nrt(w),
					      "FWI %u, timeout %lld us, frame %u: wait %u fc",
					      fwis[f], t_us[k], i, ev.nrt_fc);
				zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE);
				zassert_true(
					ev.end_us - ev.start_us >=
						iso_fc_us_floor(ISO_AIR_FC(3) + fwt + DOC_DFWT_FC),
					"FWI %u: silence of %lld us", fwis[f],
					ev.end_us - ev.start_us);
			}
			expect_frames_before_deadline(mark, t0 + t_us[k], frames < 4);
			zassert_true(took <= t_us[k] + overrun_us(1, w),
				     "FWI %u, timeout %lld us: back after %lld us, bound %lld",
				     fwis[f], t_us[k], took, t_us[k] + overrun_us(1, w));
			iso_expect_dead(0);
		}
	}
}

/*
 * A timeout that runs out during a run of S(WTX) requests (five, each 10 ms
 * after the reader's frame; a 25 ms timeout): the exchange ends with
 * -ETIMEDOUT after the wait that was under way, which ended with a request
 * that follows the reader's own S(WTX) response: that request gets none
 * (Req 16.2.5.2 lets the reader stop accepting them; digital_isodep.h,
 * Budget). The first request after the I-block is answered whenever it
 * comes (Req 16.2.5.2), so it is the only frame that may start after the
 * deadline; at 100 Hz it can come after it. Each wait is the whole wait for
 * its FWT or FWT_TEMP (Reqs 14.8.1.3, 16.3.2.1). A timeout that covers the
 * run gets the answer: each request before the deadline is answered.
 */
DTEST(digital_isodep_timing, test_timeout_during_wtx_run)
{
	const uint32_t step_fc = 10 * 13560;
	const uint32_t w = TEST_ISO_WAIT_FC(DOC_FWT_FC(4));
	/* Six frames of the reader, each followed by 10 ms, with the emulator's slack. */
	const int64_t run_us = 6 * (iso_fc_us_ceil(step_fc) + 2 * DOC_FDT_POLL_US + slack_us());
	uint32_t mark;
	uint32_t frames;
	int64_t t0;
	int64_t took;

	start(4);
	iso_cfg[0].wtx_answer = 5;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	iso_cfg[0].delay_fc = step_fc;
	mark = test_air_count();
	t0 = test_now_us();
	zassert_equal(iso_xchg((const uint8_t[]){0x04}, 1, rx, sizeof(rx), NULL, K_MSEC(25)),
		      -ETIMEDOUT);
	took = test_now_us() - t0;
	frames = iso_air_frames(mark);
	zassert_true(iso_stats(0)->wtx_requests < 6, "the whole run in 25 ms");
	zassert_true(iso_stats(0)->wtx_requests >= 2, "the first request was not answered");
	zassert_equal(iso_stats(0)->wtx_responses, iso_stats(0)->wtx_requests - 1,
		      "%u requests, %u responses: the last request must get none",
		      iso_stats(0)->wtx_requests, iso_stats(0)->wtx_responses);
	zassert_equal(frames, iso_stats(0)->wtx_requests);
	zassert_equal(test_air(iso_air_frame(mark, frames - 1)).outcome, ST25R3916_EMUL_AIR_RX,
		      "the wait under way did not run to the request");
	for (uint32_t f = 0; f < frames; f++) {
		struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, f));

		zassert_equal(ev.nrt_fc, iso_chip_nrt(w), "frame %u: wait not whole", f);
		/* Only frame 1, the response owed to the first request, may start after it. */
		if (f != 1U) {
			zassert_true(ev.start_us <= t0 + 25000 + 2 * test_tick_us() + 1000,
				     "frame %u started %lld us after the deadline", f,
				     ev.start_us - t0 - 25000);
		}
	}
	zassert_true(took <= 25000 + overrun2_us(2, w, w), "back after %lld us", took);
	iso_expect_dead(0);

	start(4);
	iso_cfg[0].wtx_answer = 5;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	iso_cfg[0].delay_fc = step_fc;
	zassert_ok(iso_xchg((const uint8_t[]){0x04}, 1, rx, sizeof(rx), NULL,
			    K_USEC(run_us + 3 * test_tick_us() + 5000)),
		   "a timeout that covers the run");
}

/* --- Req 16.2.5.2: the first S(WTX) request after a block is answered ---- */

/*
 * The card's first S(WTX) request after the I-block comes 40 ms after it,
 * past a 10 ms timeout (FWI 8: inside FWT, 77 ms). Req 16.2.5.2: the reader
 * answers it all the same, once, and waits its FWT_TEMP; the card's answer
 * then ends the call with 0. Catches a reader that applies the budget to the
 * response it owes. With a second request, which follows the reader's own
 * S(WTX) response and comes after the deadline: no response, -ETIMEDOUT,
 * the session over (Req 16.2.5.2 lets the reader stop accepting those).
 * Catches a reader that answers every request after the deadline. With a
 * timeout that covers both requests, both are answered: a request before
 * the deadline is answered as before.
 */
DTEST(digital_isodep_timing, test_first_wtx_after_the_deadline)
{
	const uint32_t step_fc = 40 * 13560;
	const uint32_t w = TEST_ISO_WAIT_FC(DOC_FWT_FC(8));

	for (uint8_t requests = 1; requests <= 2; requests++) {
		struct st25r3916_emul_air_event ev;
		uint32_t mark;
		int64_t t0;
		int64_t took;
		size_t got = 0;
		int ret;

		start(8);
		iso_cfg[0].wtx_answer = requests;
		iso_cfg[0].wtxm[0] = 1;
		iso_cfg[0].wtxm_len = 1;
		iso_cfg[0].delay_fc = step_fc;
		mark = test_air_count();
		t0 = test_now_us();
		ret = iso_xchg((const uint8_t[]){0x05}, 1, rx, sizeof(rx), &got, K_MSEC(10));
		took = test_now_us() - t0;
		zassert_equal(ret, requests == 1 ? 0 : -ETIMEDOUT, "%u requests: %d", requests,
			      ret);
		zassert_equal(iso_stats(0)->wtx_requests, requests);
		zassert_equal(iso_stats(0)->wtx_responses, 1, "%u requests: %u responses", requests,
			      iso_stats(0)->wtx_responses);
		zassert_equal(iso_air_frames(mark), 2, "I-block and one S(WTX) response");
		ev = test_air(iso_air_frame(mark, 1));
		zassert_true(is_wtx_response(&ev), "frame 1 is not the S(WTX) response");
		zassert_true(ev.start_us > t0 + 10000 + 2 * test_tick_us(),
			     "the response at %lld us, not after the deadline", ev.start_us - t0);
		zassert_equal(ev.nrt_fc, iso_chip_nrt(w), "FWT_TEMP not waited in full");
		zassert_true(took <= 10000 + overrun2_us(2, w, w), "back after %lld us", took);
		if (requests == 1) {
			zassert_equal(got, 1);
			zassert_equal(rx[0], 0x05);
			zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX);
		} else {
			zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX, "the second request");
			iso_expect_dead(0);
		}
	}

	start(8);
	iso_cfg[0].wtx_answer = 2;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	iso_cfg[0].delay_fc = step_fc;
	zassert_ok(iso_xchg((const uint8_t[]){0x06}, 1, rx, sizeof(rx), NULL, K_MSEC(400)),
		   "two requests before the deadline");
	zassert_equal(iso_stats(0)->wtx_responses, 2);
}

/*
 * The same after an R(ACK): the card chains its answer (10 and 5 bytes) and
 * sends two S(WTX) requests in place of its second block. The R(ACK) goes
 * before the 50 ms timeout; the first request comes 100 ms after it (FWI 9:
 * inside FWT, 155 ms), past the deadline: answered (Req 16.2.5.2: the first
 * request after an R-block). The second, right after the response: none,
 * -ETIMEDOUT.
 */
DTEST(digital_isodep_timing, test_first_wtx_after_the_deadline_after_r_ack)
{
	const struct isodep_card_fault late = {.flags = ISODEP_CARD_F_LATE,
					       .on = ISODEP_CARD_ON_BLOCK,
					       .skip = 1,
					       .count = 1,
					       .late_fc = 100 * 13560};
	struct st25r3916_emul_air_event ack;
	struct st25r3916_emul_air_event resp;
	uint32_t mark;
	int64_t t0;
	int64_t took;

	start(9);
	iso_cfg[0].chunk = 10;
	iso_cfg[0].wtx_next = 2;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	iso_apps[0].len = 15;
	iso_fault(0, &late);
	mark = test_air_count();
	t0 = test_now_us();
	zassert_equal(iso_xchg((const uint8_t[]){0x07}, 1, rx, sizeof(rx), NULL, K_MSEC(50)),
		      -ETIMEDOUT);
	took = test_now_us() - t0;
	zassert_equal(iso_air_frames(mark), 3, "I-block, R(ACK), S(WTX) response");
	ack = test_air(iso_air_frame(mark, 1));
	resp = test_air(iso_air_frame(mark, 2));
	zassert_equal(ack.len, 1);
	zassert_equal(ack.bytes[0] & DOC_PCB_R_MASK, DOC_PCB_R_ACK, "frame 1 %02x is not R(ACK)",
		      ack.bytes[0]);
	zassert_true(ack.start_us <= t0 + 50000, "R(ACK) after the deadline");
	zassert_true(is_wtx_response(&resp), "frame 2 is not the S(WTX) response");
	zassert_true(resp.start_us > t0 + 50000 + 2 * test_tick_us(),
		     "the response at %lld us, not after the deadline", resp.start_us - t0);
	zassert_equal(iso_stats(0)->wtx_requests, 2);
	zassert_equal(iso_stats(0)->wtx_responses, 1);
	zassert_true(took <= 50000 + overrun2_us(2, TEST_ISO_WAIT_FC(DOC_FWT_FC(9)),
						 TEST_ISO_WAIT_FC(DOC_FWT_FC(9))),
		     "back after %lld us", took);
	iso_expect_dead(0);
}

/*
 * The same after an R(NAK): the card's first S(WTX) request is lost (FWI
 * 9), the reader sends R(NAK) after the whole wait, before the timeout of
 * W + 60 ms; the card sends the request again (Req 16.2.6.5) 100 ms later,
 * past the deadline: answered (the first request after an R-block). The
 * second request of the run, right after the response: none, -ETIMEDOUT.
 */
DTEST(digital_isodep_timing, test_first_wtx_after_the_deadline_after_r_nak)
{
	const uint32_t w = TEST_ISO_WAIT_FC(DOC_FWT_FC(9));
	const int64_t t_us = iso_fc_us_ceil(w) + 60000;
	const struct isodep_card_fault lost = {
		.flags = ISODEP_CARD_F_SILENT, .on = ISODEP_CARD_ON_BLOCK, .count = 1};
	const struct isodep_card_fault late = {.flags = ISODEP_CARD_F_LATE,
					       .on = ISODEP_CARD_ON_BLOCK,
					       .skip = 1,
					       .count = 1,
					       .late_fc = 100 * 13560};
	struct st25r3916_emul_air_event nak;
	struct st25r3916_emul_air_event resp;
	uint32_t mark;
	int64_t t0;
	int64_t took;

	start(9);
	iso_cfg[0].wtx_answer = 2;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	iso_fault(0, &lost);
	iso_fault2(0, &late);
	mark = test_air_count();
	t0 = test_now_us();
	zassert_equal(iso_xchg((const uint8_t[]){0x08}, 1, rx, sizeof(rx), NULL, K_USEC(t_us)),
		      -ETIMEDOUT);
	took = test_now_us() - t0;
	zassert_equal(iso_air_frames(mark), 3, "I-block, R(NAK), S(WTX) response");
	nak = test_air(iso_air_frame(mark, 1));
	resp = test_air(iso_air_frame(mark, 2));
	zassert_equal(nak.len, 1);
	zassert_equal(nak.bytes[0] & DOC_PCB_R_MASK, DOC_PCB_R_NAK, "frame 1 %02x is not R(NAK)",
		      nak.bytes[0]);
	zassert_true(nak.start_us <= t0 + t_us, "R(NAK) after the deadline");
	zassert_true(is_wtx_response(&resp), "frame 2 is not the S(WTX) response");
	zassert_true(resp.start_us > t0 + t_us + 2 * test_tick_us(),
		     "the response at %lld us, not after the deadline", resp.start_us - t0);
	zassert_equal(iso_stats(0)->retransmits, 1, "the request was not sent again");
	zassert_equal(iso_stats(0)->wtx_requests, 2);
	zassert_equal(iso_stats(0)->wtx_responses, 1);
	zassert_true(took <= t_us + overrun2_us(2, w, w), "back after %lld us", took);
	iso_expect_dead(0);
}

/*
 * After the owed response, the card's R(ACK) to the reader's first chaining
 * I-block (FSC 16, a 20-byte command) comes past the deadline. Req 16.2.5.2
 * covers only the S(WTX) response: the reader's next I-block is a frame
 * after the deadline like any other, so it is not sent (digital_isodep.h,
 * Budget): -ETIMEDOUT, the session over, the card given one I-block only.
 * Catches a reader that still counts the response as owed when it builds the
 * I-block.
 */
DTEST(digital_isodep_timing, test_no_i_block_after_the_deadline_after_r_ack)
{
	struct st25r3916_emul_air_event resp;
	uint8_t cmd[20];
	uint32_t mark;
	int64_t t0;

	memset(cmd, 0x3C, sizeof(cmd));
	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fwi = 8;
	iso_cfg[0].ats.fsci = 0;
	iso_cfg[0].wtx_rack = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	iso_cfg[0].delay_fc = 40 * 13560;
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
	t0 = test_now_us();
	zassert_equal(iso_xchg(cmd, sizeof(cmd), rx, sizeof(rx), NULL, K_MSEC(10)), -ETIMEDOUT);
	zassert_equal(iso_air_frames(mark), 2, "I-block, S(WTX) response, %u frames",
		      iso_air_frames(mark));
	resp = test_air(iso_air_frame(mark, 1));
	zassert_true(is_wtx_response(&resp), "frame 1 is not the S(WTX) response");
	zassert_true(resp.start_us > t0 + 10000 + 2 * test_tick_us(),
		     "the response at %lld us, not after the deadline", resp.start_us - t0);
	zassert_equal(resp.outcome, ST25R3916_EMUL_AIR_RX, "the R(ACK) not received");
	zassert_equal(iso_stats(0)->wtx_responses, 1);
	zassert_equal(iso_stats(0)->i_blocks, 1, "a second I-block reached the card");
	zassert_equal(iso_stats(0)->r_ack, 0);
	iso_expect_dead(0);
}

/*
 * The worst case of the header's Bound reached: a 1 ms timeout, the card's
 * S(WTX) request (WTXM 3) just inside FWT (FWI 6), so the whole wait W of
 * the I-block runs; the owed response; the card silent after it, so the
 * whole extended wait W' runs; then the deadline has passed: -ETIMEDOUT, no
 * R(NAK). The call lasts at least W + W' and returns within the Bound
 * (1 ms + 1 tick + two protocol waits and two frame times) on the model's
 * clock.
 */
DTEST(digital_isodep_timing, test_bound_with_an_owed_response)
{
	const uint32_t fwt = DOC_FWT_FC(6);
	const uint32_t w = TEST_ISO_WAIT_FC(fwt);
	const uint32_t w2 = TEST_ISO_WAIT_FC(nfcs_dig_isodep_fwt_temp_fc(fwt, 3));
	const struct isodep_card_fault silent = {
		.flags = ISODEP_CARD_F_SILENT, .on = ISODEP_CARD_ON_BLOCK, .skip = 1, .count = 1};
	struct st25r3916_emul_air_event resp;
	uint32_t mark;
	int64_t t0;
	int64_t took;

	zassert_equal(w2, TEST_ISO_WAIT_FC(3U * fwt), "FWT_TEMP = WTXM x FWT (Req 16.2.2.10)");
	start(6);
	iso_cfg[0].wtx_answer = 1;
	iso_cfg[0].wtxm[0] = 3;
	iso_cfg[0].wtxm_len = 1;
	iso_cfg[0].delay_fc = fwt - 2000U;
	iso_fault(0, &silent);
	mark = test_air_count();
	t0 = test_now_us();
	zassert_equal(iso_xchg((const uint8_t[]){0x09}, 1, rx, sizeof(rx), NULL, K_MSEC(1)),
		      -ETIMEDOUT);
	took = test_now_us() - t0;
	zassert_equal(iso_air_frames(mark), 2, "I-block, S(WTX) response, and no R(NAK)");
	resp = test_air(iso_air_frame(mark, 1));
	zassert_true(is_wtx_response(&resp));
	zassert_equal(resp.nrt_fc, iso_chip_nrt(w2));
	zassert_equal(resp.outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_true(took >= iso_fc_us_floor((uint64_t)fwt - 2000U + 3U * fwt + DOC_DFWT_FC),
		     "back after %lld us: a wait cut", took);
	zassert_true(took <= 1000 + overrun2_us(2, w, w2), "back after %lld us, bound %lld", took,
		     1000 + overrun2_us(2, w, w2));
	iso_expect_dead(0);
}

/*
 * A timeout that runs out in the middle of the card's chained answer (5
 * blocks, each 10 ms after the reader's frame; 25 ms): -ETIMEDOUT after the
 * block that was awaited came; that block gets no R(ACK); no frame starts
 * after the deadline; the session is dead.
 */
DTEST(digital_isodep_timing, test_timeout_inside_card_chain)
{
	const uint32_t w = TEST_ISO_WAIT_FC(DOC_FWT_FC(4));
	uint32_t mark;
	uint32_t frames;
	uint32_t acks;
	int64_t t0;
	int64_t took;

	start(4);
	iso_cfg[0].chunk = 10;
	iso_cfg[0].delay_fc = 10 * 13560;
	iso_apps[0].len = 50;
	iso_clear(0);
	mark = test_air_count();
	t0 = test_now_us();
	zassert_equal(iso_xchg((const uint8_t[]){0x05}, 1, rx, sizeof(rx), NULL, K_MSEC(25)),
		      -ETIMEDOUT);
	took = test_now_us() - t0;
	frames = iso_air_frames(mark);
	acks = pcbs_on_air(mark, 0xFE, 0xA2, true);
	zassert_equal(frames, 1 + acks, "only the I-block and R(ACK)s");
	zassert_equal(iso_stats(0)->answers, acks + 1, "the last block got an R(ACK)");
	zassert_true(acks < 4, "the whole chain in 25 ms");
	zassert_equal(test_air(iso_air_frame(mark, frames - 1)).outcome, ST25R3916_EMUL_AIR_RX);
	expect_frames_before_deadline(mark, t0 + 25000, true);
	zassert_true(took <= 25000 + overrun_us(1, w), "back after %lld us", took);
	iso_expect_dead(0);
}

/*
 * A timeout that runs out in the middle of the reader's chained command (FSC
 * 16, 5 blocks, each R(ACK) 10 ms after the block; 25 ms): -ETIMEDOUT after
 * the R(ACK) that was awaited came; the next block does not go out; the card
 * never got the whole command; the session is dead.
 */
DTEST(digital_isodep_timing, test_timeout_inside_reader_chain)
{
	static uint8_t cmd[60];
	const uint32_t w = TEST_ISO_WAIT_FC(DOC_FWT_FC(4));
	uint32_t mark;
	uint32_t frames;
	int64_t t0;
	int64_t took;

	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = 0;
	iso_cfg[0].delay_fc = 10 * 13560;
	iso_activate_be(id4, sizeof(id4));
	memset(cmd, 0x66, sizeof(cmd));
	iso_clear(0);
	mark = test_air_count();
	t0 = test_now_us();
	zassert_equal(iso_xchg(cmd, sizeof(cmd), rx, sizeof(rx), NULL, K_MSEC(25)), -ETIMEDOUT);
	took = test_now_us() - t0;
	frames = iso_air_frames(mark);
	zassert_equal(pcbs_on_air(mark, 0xFE, 0x12, false), frames, "only chaining I-blocks");
	zassert_equal(iso_stats(0)->answers, frames, "each block got its R(ACK)");
	zassert_true(frames < 5, "the whole command in 25 ms");
	zassert_equal(iso_stats(0)->commands, 0);
	zassert_equal(test_air(iso_air_frame(mark, frames - 1)).outcome, ST25R3916_EMUL_AIR_RX);
	expect_frames_before_deadline(mark, t0 + 25000, true);
	zassert_true(took <= 25000 + overrun_us(16, w), "back after %lld us", took);
	iso_expect_dead(0);
}

/*
 * FWI 14, FWI_T4AT,MAX (Table 114), on air: the wait is FWT + Delta FWT_T4AT +
 * Delta T_T4AT,POLL - margin for FWT = 4096 x 2^14 fc (4.95 s), and a card that answers
 * 2000 fc before FWT is taken with a 1 ms timeout.
 */
DTEST(digital_isodep_timing, test_fwi14_on_air)
{
	const uint32_t fwt = DOC_FWT_FC(14);
	struct st25r3916_emul_air_event ev;
	uint32_t mark;
	size_t got = 0;

	start(14);
	iso_cfg[0].delay_fc = fwt - 2000U;
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0x23}, 1, rx, sizeof(rx), &got, K_MSEC(1)));
	zassert_equal(got, 1);
	ev = test_air(iso_air_frame(mark, 0));
	zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(fwt)), "wait %u fc", ev.nrt_fc);
	zassert_true(ev.end_us - ev.start_us >= iso_fc_us_floor(fwt - 2000U),
		     "answer after %lld us", ev.end_us - ev.start_us);
}

/* --- Mask receive time of every ISO-DEP frame (digital_isodep.h, Frames) -- */

/*
 * Check the mask of every reader frame since @p from whose PCB & @p mask ==
 * @p val (and of @p len bytes before CRC_A when not 0), from its bytes on
 * the air log; returns how many there were.
 */
static uint32_t check_masks(uint32_t from, uint8_t mask, uint8_t val, uint16_t len)
{
	uint32_t n = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME || (ev.bytes[0] & mask) != val ||
		    (len != 0 && ev.len != len)) {
			continue;
		}
		zassert_true(ev.tx_crc, "frame %02x without CRC_A", ev.bytes[0]);
		zassert_true(ev.len <= ST25R3916_EMUL_AIR_LOG_BYTES, "frame too long to check");
		iso_expect_mask(&ev, iso_last_bit(ev.bytes, ev.len));
		n++;
	}

	return n;
}

/* RATS (Table 54). */
DTEST(digital_isodep_timing, test_mask_rats)
{
	start(4);
	zassert_equal(check_masks(0, 0xFF, 0xE0, 2), 1);
}

/*
 * I-blocks, chaining and not, both block numbers (Table 75): FSC 16, a
 * 30-byte command (3 blocks) and four short ones.
 */
DTEST(digital_isodep_timing, test_mask_i_blocks)
{
	static uint8_t cmd[30];
	uint32_t mark;

	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = 0;
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
	for (uint8_t k = 0; k < 4; k++) {
		memset(cmd, k * 17, sizeof(cmd));
		zassert_ok(iso_xchg(cmd, 1 + k, rx, sizeof(rx), NULL, K_MSEC(200)));
	}
	zassert_ok(iso_xchg(cmd, sizeof(cmd), rx, sizeof(rx), NULL, K_MSEC(200)));
	zassert_equal(check_masks(mark, 0xEE, 0x02, 0), 7, "I-blocks");
	zassert_true(check_masks(mark, 0xFF, 0x12, 0) >= 1, "I(0) chaining");
	zassert_true(check_masks(mark, 0xFF, 0x13, 0) >= 1, "I(1) chaining");
	zassert_true(check_masks(mark, 0xFF, 0x02, 0) >= 1, "I(0)");
	zassert_true(check_masks(mark, 0xFF, 0x03, 0) >= 1, "I(1)");
}

/* R(ACK) of both numbers (Table 76): the card's chained answer of 6 blocks. */
DTEST(digital_isodep_timing, test_mask_r_ack)
{
	uint32_t mark;

	start(4);
	iso_cfg[0].chunk = 2;
	iso_apps[0].len = 12;
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0x31}, 1, rx, sizeof(rx), NULL, K_MSEC(500)));
	/* The first R(ACK) carries the toggled number, 1 (digital_isodep.h, Block numbers). */
	zassert_equal(check_masks(mark, 0xFF, 0xA3, 1), 3);
	zassert_equal(check_masks(mark, 0xFF, 0xA2, 1), 2);
}

/* R(NAK) of both numbers (Table 76): a lost answer in each of two exchanges. */
DTEST(digital_isodep_timing, test_mask_r_nak)
{
	const struct isodep_card_fault lost = {.on = ISODEP_CARD_ON_BLOCK,
					       .flags = ISODEP_CARD_F_SILENT,
					       .pattern = BIT(0) | BIT(2)};
	uint32_t mark;

	start(4);
	iso_fault(0, &lost);
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0x32}, 1, rx, sizeof(rx), NULL, K_MSEC(500)));
	zassert_ok(iso_xchg((const uint8_t[]){0x33}, 1, rx, sizeof(rx), NULL, K_MSEC(500)));
	zassert_equal(check_masks(mark, 0xFF, 0xB2, 1), 1);
	zassert_equal(check_masks(mark, 0xFF, 0xB3, 1), 1);
}

/* S(WTX) responses with several WTXM (Tables 77, 80): F2h and the WTXM. */
DTEST(digital_isodep_timing, test_mask_wtx_responses)
{
	static const uint8_t ms[] = {1, 2, 3, 7, 59};
	uint32_t mark;

	start(1);
	iso_cfg[0].wtx_answer = ARRAY_SIZE(ms);
	memcpy(iso_cfg[0].wtxm, ms, sizeof(ms));
	iso_cfg[0].wtxm_len = ARRAY_SIZE(ms);
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0x34}, 1, rx, sizeof(rx), NULL, K_SECONDS(2)));
	zassert_equal(check_masks(mark, 0xFF, 0xF2, 2), ARRAY_SIZE(ms));
}

/* S(DESELECT) (Table 77, Req 16.2.7.1) on release with SLEEP. */
DTEST(digital_isodep_timing, test_mask_deselect)
{
	uint32_t mark;

	start(4);
	mark = test_air_count();
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	zassert_equal(check_masks(mark, 0xFF, 0xC2, 1), 1);
}

/*
 * The mask of NFCS_DIG_NFCA_MASK_RX_FC (768/fc, a KNOWN DEPARTURE from Req
 * 6.10.1.5, digital_nfca.h) on ISO-DEP blocks, under the scenario's reading
 * of where the chip's EoF ends (st25r3916_emul.h): a card block that starts
 * 1/fc before the mask ends is not received (a Timeout Error, R(NAK), the
 * block again on time); one 129/fc before FDT_A,LISTEN,MIN, inside the
 * window the requirement would ignore, is taken at once.
 */
DTEST(digital_isodep_timing, test_block_in_ignore_window)
{
	const uint32_t s0 = DOC_FDT_LISTEN_0 - st25r3916_emul_eof_offset_fc(test_emul, 0);
	const uint32_t early[] = {s0 - NFCS_DIG_NFCA_MASK_RX_FC + 1, DOC_BD_FC + 1};
	uint32_t mark;

	start(4);
	for (size_t k = 0; k < ARRAY_SIZE(early); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
						    .flags = ISODEP_CARD_F_EARLY,
						    .count = 1,
						    .early_fc = early[k]};
		uint8_t b = (uint8_t)k;

		iso_fault(0, &f);
		mark = test_air_count();
		zassert_ok(iso_xchg(&b, 1, rx, sizeof(rx), NULL, K_MSEC(500)), "early %u",
			   early[k]);
		zassert_equal(rx[0], b);
		if (k == 0) {
			zassert_equal(iso_air_frames(mark), 2, "the hidden block taken");
			zassert_equal(test_air(iso_air_frame(mark, 0)).outcome,
				      ST25R3916_EMUL_AIR_NRE);
			zassert_equal(pcbs_on_air(mark, 0xFE, 0xB2, true), 1, "R(NAK)");
		} else {
			zassert_equal(iso_air_frames(mark), 1, "the early block not taken");
		}
	}
}

/*
 * RATS and an ISO-DEP block, on time and 4 bit durations late, under the
 * scenario's reading of where the chip's EoF ends: the ATS 2000/fc before
 * FWT_T4AT,ACTIVATION is taken; one 4 bd after FWT_T4AT,ACTIVATION + Delta
 * FWT_T4AT + Delta T_T4AT,POLL (Req 14.8.1.1) is a Timeout Error, so no
 * target in that poll. A block 2000/fc before FWT is taken; one 4 bd after
 * FWT + Delta FWT_T4AT + Delta T_T4AT,POLL (Req 14.8.1.3) is a Timeout
 * Error: three R(NAK)s.
 */
DTEST(digital_isodep_timing, test_rats_and_block_on_time_and_late)
{
	const uint32_t fwt = DOC_FWT_FC(4);
	const uint32_t ats_late = DOC_FWT_ACT_FC + DOC_DFWT_FC + DOC_DTPOLL_FC + 4 * DOC_BD_FC;
	uint32_t mark;

	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	st25r3916_emul_air_clear(test_emul);
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats_delay_fc = ats_late;
	test_start();
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_true(iso_rats_on_air(0, true) >= 1, "reading %d: an ATS %u fc late was taken",
		     CONFIG_TEST_EOF_READING, ats_late);
	zassert_equal(iso_rats_on_air(0, false), iso_rats_on_air(0, true));
	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats_delay_fc = DOC_FWT_ACT_FC - 2000U;
	iso_activate_be(id4, sizeof(id4));

	iso_cfg[0].delay_fc = fwt - 2000U;
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0x41}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)));
	zassert_equal(iso_air_frames(mark), 1);
	iso_cfg[0].delay_fc = fwt + DOC_DFWT_FC + DOC_DTPOLL_FC + 4 * DOC_BD_FC;
	mark = test_air_count();
	zassert_equal(iso_xchg((const uint8_t[]){0x42}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)),
		      -ETIMEDOUT, "reading %d: a block %u fc late was taken",
		      CONFIG_TEST_EOF_READING, iso_cfg[0].delay_fc);
	zassert_equal(pcbs_on_air(mark, 0xFE, 0xB2, true), 3, "R(NAK)s");
}

/*
 * The ATS at the edges of the RATS window of Req 14.8.1.1, which now holds
 * Delta FWT_T4AT: just inside FWT_T4AT,ACTIVATION + Delta FWT_T4AT, where
 * the reader SHALL still wait, and late in the window after it, 2000/fc
 * before the end of the wait digital_isodep.h hands the chip, past the point
 * FWT_T4AT,ACTIVATION + Delta T_T4AT,POLL: both are taken in the first poll,
 * RATS sent once. Catches a RATS wait that leaves Delta FWT_T4AT out.
 */
DTEST(digital_isodep_timing, test_rats_window_edges)
{
	const uint32_t delays[] = {DOC_FWT_ACT_FC + DOC_DFWT_FC - 2000U,
				   TEST_ISO_RATS_WAIT_FC - 2000U};

	zassert_true(delays[1] > DOC_FWT_ACT_FC + DOC_DTPOLL_FC, "the second ATS proves nothing");
	for (size_t k = 0; k < ARRAY_SIZE(delays); k++) {
		(void)BE_API->stop(&test_be);
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
		st25r3916_emul_air_clear(test_emul);
		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		iso_cfg[0].ats_delay_fc = delays[k];
		iso_activate_be(id4, sizeof(id4));
		zassert_equal(iso_rats_on_air(0, false), 1, "ATS %u fc after RATS: RATS %u times",
			      delays[k], iso_rats_on_air(0, false));
		zassert_equal(iso_rats_on_air(0, true), 0, "ATS %u fc after RATS not taken",
			      delays[k]);
		for (uint32_t i = 0; i < test_air_count(); i++) {
			struct st25r3916_emul_air_event ev = test_air(i);

			if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.len == 2 &&
			    ev.bytes[0] == 0xE0) {
				zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_RATS_WAIT_FC));
				zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX);
			}
		}
	}
}

/*
 * After an S(WTX) response, the card's block at the edges of the window of
 * Req 16.3.2.1: before FWT_TEMP, just inside and just after FWT_TEMP +
 * Delta FWT_T4AT, and 2000/fc before the end of the wait: each taken, with
 * no R-block. One 2000/fc after FWT_TEMP + Delta FWT_T4AT + Delta
 * T_T4AT,POLL is a Timeout Error: R(NAK) (Req 16.2.6.5), and the card's
 * block again (Req 16.2.5.9). FWI 5, WTXM 3.
 */
DTEST(digital_isodep_timing, test_fwt_temp_window_edges)
{
	const uint32_t temp = DOC_FWT_FC(5) * 3U;
	const uint32_t delays[] = {temp - 2000U, temp + DOC_DFWT_FC - 2000U,
				   temp + DOC_DFWT_FC + 2000U, TEST_ISO_WAIT_FC(temp) - 2000U};
	uint32_t mark;

	start(5);
	iso_cfg[0].wtx_answer = 1;
	iso_cfg[0].wtxm[0] = 3;
	iso_cfg[0].wtxm_len = 1;
	for (size_t k = 0; k < ARRAY_SIZE(delays); k++) {
		iso_cfg[0].wtx_delay_fc = delays[k];
		mark = test_air_count();
		zassert_ok(iso_xchg((const uint8_t[]){0x51}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)),
			   "block %u fc after the S(WTX) response", delays[k]);
		zassert_equal(iso_air_frames(mark), 2, "block %u fc: an R-block", delays[k]);
		zassert_equal(test_air(iso_air_frame(mark, 1)).nrt_fc,
			      iso_chip_nrt(TEST_ISO_WAIT_FC(temp)));
	}
	iso_cfg[0].wtx_delay_fc = DOC_FWT_FC(5) * 3U + DOC_DFWT_FC + DOC_DTPOLL_FC + 2000U;
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0x52}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)));
	zassert_equal(iso_air_frames(mark), 3, "I-block, S(WTX) response, R(NAK)");
	zassert_equal(test_air(iso_air_frame(mark, 1)).outcome, ST25R3916_EMUL_AIR_NRE,
		      "a block after the window was taken");
	zassert_equal(pcbs_on_air(mark, 0xFE, 0xB2, true), 1);
	zassert_equal(rx[0], 0x52);
}

/*
 * FWI 0 (in range, section 14.6.2): FWT 4096 fc. An answer just inside FWT +
 * Delta FWT_T4AT and one late in the window after it are taken; one after
 * FWT + Delta FWT_T4AT + Delta T_T4AT,POLL is a Timeout Error.
 */
DTEST(digital_isodep_timing, test_fwi0_window)
{
	const uint32_t fwt = DOC_FWT_FC(0);
	const uint32_t delays[] = {fwt + DOC_DFWT_FC - 2000U, TEST_ISO_WAIT_FC(fwt) - 2000U};
	uint32_t mark;

	start(0);
	for (size_t k = 0; k < ARRAY_SIZE(delays); k++) {
		iso_cfg[0].delay_fc = delays[k];
		mark = test_air_count();
		zassert_ok(iso_xchg((const uint8_t[]){0x61}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)),
			   "answer %u fc after the block", delays[k]);
		zassert_equal(iso_air_frames(mark), 1);
		zassert_equal(test_air(iso_air_frame(mark, 0)).nrt_fc,
			      iso_chip_nrt(TEST_ISO_WAIT_FC(fwt)));
	}
	iso_cfg[0].delay_fc = fwt + DOC_DFWT_FC + DOC_DTPOLL_FC + 2000U;
	mark = test_air_count();
	zassert_equal(iso_xchg((const uint8_t[]){0x62}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)),
		      -ETIMEDOUT);
	zassert_equal(iso_air_frames(mark), 4, "three R(NAK)s");
}
