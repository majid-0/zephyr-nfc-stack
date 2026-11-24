/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) Reqs 7.1.1.1, 7.1.1.2, 9.2.3.18, Appendix C;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Reqs 6.10.1.3, 6.10.2.1, 6.10.3.1, Table 109
 */

/*
 * Timing and power, measured on the emulated chip's record of the field and
 * the frames: GT_A, FDT_A,POLL,MIN, tFIELD_OFF, the no-response time of each
 * NFC-A command, and the chip's mode and runtime PM references between
 * polls, with a target active, and after stop(). digital_backend.h, "Power".
 */

#include <string.h>

#include <zephyr/pm/device_runtime.h>

#include "common.h"
#include "isodep_fixture.h"

ZTEST_SUITE(digital_timing, NULL, NULL, test_before, test_after, NULL);

/* What the chip and PM looked like at each field-on. */
static struct {
	uint32_t ons;
	int usage;
	bool power_down;
} seen;

static void probe_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	if (!on) {
		return;
	}
	seen.ons++;
	seen.usage = IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? pm_device_runtime_usage(test_chip) : 1;
	seen.power_down = test_chip_power_down();
}

static bool probe_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(frame);
	ARG_UNUSED(answer);

	return false;
}

static void probe_add(void)
{
	const struct st25r3916_emul_listener l = {.field = probe_field, .frame = probe_frame};

	memset(&seen, 0, sizeof(seen));
	zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
}

/*
 * A whole session with four cards: discovery, activation of an asleep one,
 * exchanges, release, more polls. Every gap the documents fix is kept, and
 * every NFC-A command gets the contract's no-response time. Card 3 says
 * Type 4A and has no ISO-DEP layer: without CONFIG_NFC_STACK_DIGITAL_ISODEP
 * it is left alone; with it, it is a candidate whose activation fails (one
 * RATS, no answer, with the wait of digital_isodep.h), after which the poll
 * goes on and the candidates come again.
 */
DTEST(digital_timing, test_timing_session)
{
	const bool iso = IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP);
	struct nfcs_backend_event evt;
	uint8_t rx[16];

	test_card_add(0, (const uint8_t[]){0x05, 1, 2, 3, 4, 5, 6, 7, 8, 9}, 10,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x05, 1, 2, 3, 4, 5, 0x46, 7, 8, 9}, 10,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(2, (const uint8_t[]){0x05, 1, 2, 0x13, 0x14, 0x15, 0x16}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(3, (const uint8_t[]){0x21, 0x22, 0x23, 0x24}, 4, NFCA_CARD_SEL_RES_T4A);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, iso ? 4 : 3);
	zassert_ok(BE_API->select(&test_be, iso ? iso_candidate(false) : 0,
				  test_cand_proto(&test_be, iso ? iso_candidate(false) : 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	for (int i = 0; i < 3; i++) {
		zassert_ok(test_read(i, rx, K_MSEC(100)));
	}
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	/* Two Type 2 cards left that are not remembered (and the Type 4A one with ISO-DEP). */
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, iso ? 3 : 2);
	if (iso) {
		zassert_ok(BE_API->select(&test_be, iso_candidate(true),
					  test_cand_proto(&test_be, iso_candidate(true))));
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DEACTIVATED, "the Type 4A card reported");
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		zassert_equal(evt.count, 3);
		zassert_equal(iso_rats_on_air(0, true), 1);
	}
	zassert_ok(BE_API->select(&test_be, iso ? iso_candidate(false) : 1,
				  test_cand_proto(&test_be, iso ? iso_candidate(false) : 1)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	test_wait(K_MSEC(TEST_PERIOD_MS / 2), -EAGAIN);

	test_check_timing(0);
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);
		enum test_cmd cmd = test_cmd_of(&ev);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		if (ev.tx_crc && ev.len == 2 && ev.bytes[0] == 0xE0) {
			/* RATS: digital_isodep.h, NFCS_DIG_ISODEP_RATS_WAIT_FC. */
			zassert_true(iso, "RATS without ISO-DEP");
			zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_RATS_WAIT_FC));
			iso_expect_mask(&ev, iso_last_bit(ev.bytes, 2));
			continue;
		}
		if (cmd == TEST_CMD_OTHER) {
			continue;
		}
		/* SENS_REQ, ALL_REQ, SDD_REQ, SEL_REQ and SLP_REQ: digital_nfca.h. */
		test_expect_nfca_timers(&ev);
	}
	zassert_true(test_air_frames(0, TEST_CMD_ALL_REQ) >= 1);
	zassert_true(test_air_frames(0, TEST_CMD_SLP_REQ) >= 3);
}

/*
 * Between polls: field off, no reference; with runtime PM the chip in
 * Power-down, without it in Ready mode. During a poll one reference is held
 * and the chip is in Ready mode.
 */
DTEST(digital_timing, test_power_between_polls)
{
	probe_add();
	test_start();
	test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_true(seen.ons >= 2);
	zassert_equal(seen.usage, 1, "runtime PM usage %d during a poll", seen.usage);
	zassert_false(seen.power_down, "Power-down with the field on");
	test_expect_idle_power();
	test_check_timing(0);
}

/* The field stays on and the reference held while a target is active; released after. */
DTEST(digital_timing, test_power_active)
{
	struct nfcs_backend_event evt;
	uint8_t rx[16];

	test_card_add(0, (const uint8_t[]){0x12, 0x34, 0x56, 0x78}, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	k_sleep(K_MSEC(3 * TEST_PERIOD_MS / 2));
	zassert_true(st25r3916_emul_field_is_on(test_emul));
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_OFF), 0);
	zassert_false(test_chip_power_down());
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(test_chip), 1);
	}
	zassert_ok(test_read(0, rx, K_MSEC(100)));
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	test_expect_idle_power();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED, "resumed and set up again");
	test_stop();
	test_expect_idle_power();
}

/* After stop(): tFIELD_OFF before the next field-on (digital_backend.h, stop()). */
DTEST(digital_timing, test_field_off_after_stop)
{
	struct nfcs_backend_event evt;

	test_card_add(0, (const uint8_t[]){0x12, 0x34, 0x56, 0x78}, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	test_stop();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_OFF), 1);
	test_check_timing(0);
}

/*
 * A failed put: the chip's suspend fails, Zephyr's runtime PM keeps the
 * usage count, so the reference is still held and the chip not suspended;
 * the backend tries the put again at the end of the next poll, which
 * succeeds (digital_backend.h, "A failed put"; wait_event() -EIO for a failed
 * runtime PM call). Runtime PM scenario only.
 */
DTEST(digital_timing, test_failed_put_in_poll)
{
	struct nfcs_backend_event evt;
	int ret;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
	}
	test_start();
	st25r3916_emul_fail_power_down(test_emul, 1);
	ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS / 2));
	zassert_equal(ret, -EIO, "wait_event() after a failed put: %d", ret);
	zassert_equal(pm_device_runtime_usage(test_chip), 1, "the reference is not held");
	zassert_false(test_chip_power_down(), "suspended although the put failed");
	zassert_false(st25r3916_emul_field_is_on(test_emul));
	/* The next poll takes no second reference and puts again at its end. */
	test_wait(K_MSEC(2 * TEST_PERIOD_MS), -EAGAIN);
	test_expect_idle_power();
}

/*
 * stop() whose put fails: -EIO, IDLE, the reference still held and the chip
 * not suspended; the next stop() puts again and returns 0
 * (digital_backend.h, stop()).
 */
DTEST(digital_timing, test_failed_put_in_stop)
{
	struct nfcs_backend_event evt;
	int ret;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
	}
	test_card_add(0, (const uint8_t[]){0x12, 0x34, 0x56, 0x78}, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	st25r3916_emul_fail_power_down(test_emul, 1);
	ret = BE_API->stop(&test_be);
	zassert_equal(ret, -EIO, "stop() with a failed put: %d", ret);
	zassert_equal(pm_device_runtime_usage(test_chip), 1);
	zassert_false(test_chip_power_down());
	zassert_false(st25r3916_emul_field_is_on(test_emul), "the field-off went through");
	zassert_equal(BE_API->wait_event(&test_be, &evt, K_NO_WAIT), -EBUSY, "not IDLE");
	test_stop();
	test_expect_idle_power();
}

/*
 * With a poll period shorter than tFIELD_OFF (the 1 ms scenario), the field
 * still stays off at least tFIELD_OFF between polls: next_poll is the larger
 * of the two (digital_backend.h, the poll; Activity 2.3 Req 7.1.1.1, Table
 * 26), also after a release made late in a tick.
 */
static void short_before(void *f)
{
	if (!test_period_short(NULL)) {
		ztest_test_skip();
	}
	test_before_any(f);
}

ZTEST_SUITE(digital_short_period, NULL, NULL, short_before, test_after, NULL);

ZTEST(digital_short_period, test_gaps_at_least_field_off)
{
	struct nfcs_backend_event evt;
	uint32_t mark;

	test_start();
	test_wait(K_MSEC(60), -EAGAIN);
	zassert_true(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON) >= 3, "too few polls");
	test_check_timing(0);

	test_card_add(0, (const uint8_t[]){0x12, 0x34, 0x56, 0x78}, 4, NFCA_CARD_SEL_RES_T2T);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	mark = test_air_count();
	test_late_in_tick();
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_true(test_air(mark + 1).start_us - test_air(mark).start_us >= DOC_FIELD_OFF_US,
		     "field off %lld us after a release",
		     test_air(mark + 1).start_us - test_air(mark).start_us);
	test_check_timing(0);
	test_check_violations();
}
