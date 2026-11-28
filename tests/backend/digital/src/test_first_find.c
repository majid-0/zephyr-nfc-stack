/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 7.1 and 9.2.3, Appendix C (Table 26)
 */

/*
 * The time to the first find after discovery_start() (R-10 of the 2026-11-28
 * regressions audit). On the bench about one start in eight found nothing in
 * its first poll: the card, started just before the reader, did not answer
 * the first SENS_REQ, and the find then waited a whole poll period (about
 * 200 ms more, up to 907 ms over the day, against 17 to 49 ms for the earlier
 * library). Here a card enters the field a few milliseconds after the first
 * SENS_REQ, so that the first poll misses it, and the find is timed in the
 * emulator's time. The guard times stay: GT_A after every field-on and
 * tFIELD_OFF before it (test_check_timing()).
 */

#include "common.h"

/*
 * Only in the start_window scenario (testcase.yaml): the window on, the
 * period the default one, the 100 us tick of prj.conf.
 */
static void first_find_before(void *fixture)
{
	if ((CONFIG_NFC_STACK_DIGITAL_POLL_START_MS == 0) || !test_period_normal(NULL)) {
		ztest_test_skip();
	}
	test_before_any(fixture);
}

ZTEST_SUITE(digital_first_find, NULL, NULL, first_find_before, test_after, NULL);

static const uint8_t id4[] = {0x08, 0x5E, 0xA1, 0x10};

/*
 * When the card enters the field, from discovery_start(): after the first
 * SENS_REQ, which comes GT_A (5.1 ms) after the field-on, and before any
 * poll that follows a whole poll period.
 */
#define CARD_LATE_MS 8

/*
 * The bound on the first find: the largest find of the earlier library's
 * bench baseline (49 ms, BASELINE.md rows A:121 and A:122), with a margin
 * for a tick. Not a figure of a standard: none bounds the time to a find.
 */
#define FIRST_FIND_BOUND_MS 60

/* Whether the first frame on air was a SENS_REQ that nobody answered. */
static bool first_frame_missed(void)
{
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME) {
			return (test_cmd_of(&ev) == TEST_CMD_SENS_REQ) &&
			       (ev.outcome == ST25R3916_EMUL_AIR_NRE);
		}
	}
	return false;
}

static void card_in(struct k_work *work)
{
	ARG_UNUSED(work);

	test_card_present(0, true);
}

static K_WORK_DELAYABLE_DEFINE(card_work, card_in);

DTEST(digital_first_find, test_a_card_late_for_the_first_poll_is_found_soon)
{
	struct nfcs_backend_event evt;
	int64_t t0;
	int64_t found_ms;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_present(0, false);

	t0 = k_uptime_get();
	test_start();
	(void)k_work_schedule(&card_work, K_MSEC(CARD_LATE_MS));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	found_ms = k_uptime_get() - t0;
	(void)k_work_cancel_delayable(&card_work);

	test_expect_activated(&evt, id4, 4);
	/* The first poll missed it: its SENS_REQ ended on the No-response timer. */
	zassert_true(first_frame_missed(), "the first poll found the card");
	zassert_true(found_ms < FIRST_FIND_BOUND_MS, "found after %lld ms", found_ms);
	test_check_timing(0);
	test_stop();
}

/*
 * The bench's longer tail: polls that failed one after another, for up to
 * 870 ms (two to four missed periods). Here the card enters the field four
 * fifths into the start window, after many polls found nothing, and is found
 * within one start period and one poll of that, not at the next period.
 */
#define CARD_MID_WINDOW_MS ((CONFIG_NFC_STACK_DIGITAL_POLL_START_MS * 4) / 5)

DTEST(digital_first_find, test_a_card_that_comes_in_the_window_is_found_within_it)
{
	struct nfcs_backend_event evt;
	int64_t t0;
	int64_t found_ms;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_present(0, false);

	t0 = k_uptime_get();
	test_start();
	(void)k_work_schedule(&card_work, K_MSEC(CARD_MID_WINDOW_MS));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	found_ms = k_uptime_get() - t0;
	(void)k_work_cancel_delayable(&card_work);

	test_expect_activated(&evt, id4, 4);
	zassert_true(found_ms < CARD_MID_WINDOW_MS + FIRST_FIND_BOUND_MS, "found after %lld ms",
		     found_ms);
	test_check_timing(0);
	test_stop();
}

/*
 * With no card: in the start window each poll follows the field-off of the
 * one before after the start period (never below tFIELD_OFF), and after the
 * window after the usual period, so the steady duty of the field is the one
 * of CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS.
 */
DTEST(digital_first_find, test_the_start_window_ends_and_the_period_comes_back)
{
	const int64_t window_us = (int64_t)CONFIG_NFC_STACK_DIGITAL_POLL_START_MS * 1000;
	const int64_t start_gap_us = MAX(
		(int64_t)CONFIG_NFC_STACK_DIGITAL_POLL_START_PERIOD_MS * 1000, DOC_FIELD_OFF_US);
	const int64_t slack_us = 2 * test_tick_us() + 2000;
	unsigned int in_window = 0U;
	unsigned int after = 0U;
	int64_t field_off = -1;
	int64_t t0;

	t0 = test_now_us();
	test_start();
	test_wait(K_MSEC(CONFIG_NFC_STACK_DIGITAL_POLL_START_MS + 2 * TEST_PERIOD_MS +
			 TEST_PERIOD_MS / 2),
		  -EAGAIN);
	test_stop();

	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);
		int64_t gap;

		if (ev.kind == ST25R3916_EMUL_AIR_FIELD_OFF) {
			field_off = ev.start_us;
			continue;
		}
		/* One gap per poll: the field-on after a field-off of an earlier poll. */
		if ((ev.kind != ST25R3916_EMUL_AIR_FIELD_ON) || (field_off < 0)) {
			continue;
		}
		gap = ev.start_us - field_off;
		zassert_true(gap >= DOC_FIELD_OFF_US, "field off for %lld us only", gap);
		/* Each gap is one or the other, on its side of the end of the window. */
		if (gap < start_gap_us + slack_us) {
			zassert_true(field_off - t0 < window_us + slack_us,
				     "a %lld us gap %lld us after the start", gap, field_off - t0);
			in_window++;
		} else {
			zassert_true(gap >= (int64_t)TEST_PERIOD_MS * 1000, "a %lld us gap", gap);
			zassert_true(field_off - t0 > window_us - slack_us,
				     "a %lld us gap %lld us after the start", gap, field_off - t0);
			after++;
		}
	}
	zassert_true(in_window >= 2U, "%u polls in the start window", in_window);
	zassert_true(after >= 1U, "%u polls after the start window", after);
	test_check_timing(0);
}
