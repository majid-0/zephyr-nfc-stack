/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.7.2, 16.2.7 and B.9
 *          (Tables 17, 77, 116); NFC Forum Activity 2.3 (2023-02-03) section 9.6.5
 */

/*
 * Release of an ISO-DEP target (SLEEP: one S(DESELECT); DROP: nothing;
 * stop), the sleep list for it, errors from the chip at each step, abort()
 * from an interrupt and from a thread during a long wait, and the arguments
 * of exchange().
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id7[] = {0x04, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76};
static const uint8_t id4[] = {0x61, 0x62, 0x63, 0x64};

ZTEST_SUITE(digital_isodep_release, NULL, NULL, iso_before, iso_after, NULL);

static uint8_t rx[64];

static uint32_t deselects_on_air(uint32_t from)
{
	uint32_t n = 0;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.len == 1 && ev.bytes[0] == 0xC2) {
			n++;
		}
	}

	return n;
}

static void expect_active_held(void)
{
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "not ACTIVE");
	zassert_true(st25r3916_emul_field_is_on(test_emul), "field off");
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(test_chip), 1, "reference not held");
	}
}

/*
 * SLEEP: one S(DESELECT) (Activity 2.3 Req 9.6.5.1) with the
 * FWT_DEACTIVATION wait, then the field off; the card is not reported while
 * it stays, and is reported once it has left for a poll and come back.
 */
DTEST(digital_isodep_release, test_sleep)
{
	struct nfcs_backend_event evt;
	struct st25r3916_emul_air_event ev;
	uint32_t mark;
	uint32_t i;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_activate_be(id7, sizeof(id7));
	zassert_ok(iso_xchg((const uint8_t[]){1}, 1, rx, sizeof(rx), NULL, K_MSEC(100)));
	mark = test_air_count();
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	zassert_equal(iso_air_frames(mark), 1, "one frame");
	i = iso_air_frame(mark, 0);
	ev = test_air(i);
	zassert_equal(ev.bytes[0], 0xC2);
	zassert_equal(ev.len, 1);
	zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_DESELECT_WAIT_FC));
	zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX, "the card answered");
	zassert_equal(test_air_events(i, ST25R3916_EMUL_AIR_FIELD_OFF), 1, "field off after it");
	zassert_equal(iso_stats(0)->deselects, 1);
	test_expect_idle_power();
	zassert_equal(BE_API->presence(&test_be), -ENOTCONN);

	test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_equal(iso_stats(0)->rats, 1, "remembered: not activated again");
	iso_present(0, false);
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	iso_present(0, true);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	iso_expect_activated(&evt, id7, sizeof(id7));
	zassert_equal(iso_stats(0)->rats, 2);
}

/*
 * SLEEP with no answer, a damaged one, a wrong one: released all the same
 * (0), S(DESELECT) sent once (CHOSEN), the field off, and the card
 * remembered as after a good answer.
 */
DTEST(digital_isodep_release, test_sleep_bad_answers)
{
	static const uint32_t faults[] = {ISODEP_CARD_F_SILENT, ISODEP_CARD_F_CRC,
					  ISODEP_CARD_F_I_BLOCK, ISODEP_CARD_F_RNAK};

	for (size_t k = 0; k < ARRAY_SIZE(faults); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_DESELECT,
						    .flags = faults[k]};
		uint32_t mark;

		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		iso_activate_be(id4, sizeof(id4));
		iso_fault(0, &f);
		mark = test_air_count();
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP), "fault %x", faults[k]);
		zassert_equal(deselects_on_air(mark), 1, "fault %x: S(DESELECT) count", faults[k]);
		zassert_equal(iso_air_frames(mark), 1, "fault %x", faults[k]);
		test_expect_idle_power();
		test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
		zassert_equal(iso_stats(0)->rats, 1, "fault %x: remembered", faults[k]);
		test_stop();
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
	}
}

/* DROP: no frame, field off; the card is found again at the next poll. */
DTEST(digital_isodep_release, test_drop)
{
	struct nfcs_backend_event evt;
	uint32_t mark;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	zassert_equal(iso_air_frames(mark), 0, "a frame on DROP");
	test_expect_idle_power();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	iso_expect_activated(&evt, id4, sizeof(id4));
	zassert_equal(iso_stats(0)->deselects, 0);
}

/* stop() with an ISO-DEP target: no frame, field off, no reference. */
DTEST(digital_isodep_release, test_stop)
{
	uint32_t mark;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
	test_stop();
	zassert_equal(iso_air_frames(mark), 0);
	test_expect_idle_power();
	zassert_equal(BE_API->exchange(&test_be, &(struct nfcs_xfer){.tx = rx,
								     .tx_len = 1,
								     .rx = rx,
								     .rx_cap = 1,
								     .timeout = K_MSEC(10)}),
		      -ENOTCONN);
}

/* A random NFCID1 (Digital 2.3 Table 17) is not remembered: SLEEP, then found again. */
DTEST(digital_isodep_release, test_random_id)
{
	struct nfcs_backend_event evt;
	uint8_t first[4];

	iso_card_add_random(0, 0x1234);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(evt.target.id_len, 4);
	zassert_equal(evt.target.id[0], 0x08);
	memcpy(first, evt.target.id, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	zassert_false(memcmp(first, evt.target.id, 4) == 0, "the same random NFCID1");
}

/*
 * The chip failing in an exchange (the first block, a block mid-chain, an
 * SPI transfer, a transmission that never ends, the R(ACK) while the card's
 * chained answer is being received): -EIO, the target still active with
 * field and reference; stop() then works (digital_backend.h: only stop()
 * follows).
 */
DTEST(digital_isodep_release, test_chip_errors_in_exchange)
{
	static uint8_t cmd[300];

	for (int k = 0; k < 5; k++) {
		size_t len = sizeof(cmd);

		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		if (k == 4) {
			/* A chained answer of 3 blocks to a one-byte command. */
			iso_cfg[0].chunk = 10;
			iso_apps[0].len = 30;
			len = 1;
		}
		iso_activate_be(id4, sizeof(id4));
		switch (k) {
		case 0:
			st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
			break;
		case 1:
			st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 1, 1);
			break;
		case 2:
			st25r3916_emul_fail(test_emul, 2, 1, -EIO);
			break;
		case 3:
			st25r3916_emul_rf_faults(test_emul, ST25R3916_EMUL_RF_NO_TXE);
			break;
		default:
			/* The second frame, the R(ACK) for the card's first chained block. */
			st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 1, 1);
			break;
		}
		iso_clear(0);
		zassert_equal(iso_xchg(cmd, len, rx, sizeof(rx), NULL, K_SECONDS(1)), -EIO,
			      "case %d", k);
		if (k == 4) {
			zassert_equal(iso_stats(0)->answers, 1, "the card's first block came");
		}
		st25r3916_emul_fail(test_emul, 0, 0, 0);
		st25r3916_emul_fail_cmd(test_emul, 0, 0, 0);
		st25r3916_emul_rf_faults(test_emul, 0);
		expect_active_held();
		test_stop();
		test_expect_idle_power();
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
	}
}

/* The chip failing on S(DESELECT): -EIO, still ACTIVE (digital_backend.h, deactivate()). */
DTEST(digital_isodep_release, test_chip_error_in_deselect)
{
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_activate_be(id4, sizeof(id4));
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP), -EIO);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE");
	test_stop();
	test_expect_idle_power();
}

/*
 * The chip failing on RATS (the second frame with CRC_A for a single-size
 * NFCID1, after SEL_REQ): wait_event() -EIO, field off, reference released,
 * POLLING; the next poll activates the card.
 */
DTEST(digital_isodep_release, test_chip_error_in_rats)
{
	struct nfcs_backend_event evt;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 1, 1);
	test_start();
	test_wait(TEST_EVENT_TIMEOUT, -EIO);
	zassert_equal(iso_stats(0)->rats, 0);
	test_expect_idle_power();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	iso_expect_activated(&evt, id4, sizeof(id4));
}

/* abort() from a k_timer expiry (an interrupt) or the system work queue (a thread). */
static struct k_timer abort_timer;
static struct k_work_delayable abort_work;
static bool abort_in_isr;

static void abort_timer_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	abort_in_isr = k_is_in_isr();
	BE_API->abort(&test_be);
}

static void abort_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	abort_in_isr = k_is_in_isr();
	BE_API->abort(&test_be);
}

/*
 * abort() during an exchange waiting on a long FWT (FWI 10, 309 ms): the
 * frame handed to the chip runs to its end, no R(NAK) follows, -ECANCELED;
 * every later exchange is -ECANCELED at once; stop() recovers.
 */
DTEST(digital_isodep_release, test_abort_during_long_fwt)
{
	const struct isodep_card_fault silent = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_SILENT, .count = 3};

	k_timer_init(&abort_timer, abort_timer_fn, NULL);
	k_work_init_delayable(&abort_work, abort_work_fn);
	for (int isr = 0; isr <= 1; isr++) {
		struct st25r3916_emul_air_event ev;
		uint32_t mark;
		int64_t t0;
		int64_t took;

		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		iso_cfg[0].ats.fwi = 10;
		iso_activate_be(id4, sizeof(id4));
		iso_fault(0, &silent);
		mark = test_air_count();
		abort_in_isr = isr == 0;
		if (isr != 0) {
			k_timer_start(&abort_timer, K_MSEC(50), K_NO_WAIT);
		} else {
			(void)k_work_schedule(&abort_work, K_MSEC(50));
		}
		t0 = test_now_us();
		zassert_equal(iso_xchg((const uint8_t[]){1}, 1, rx, sizeof(rx), NULL, K_SECONDS(3)),
			      -ECANCELED);
		took = test_now_us() - t0;
		zassert_equal(abort_in_isr, isr != 0, "abort() context");
		zassert_equal(iso_air_frames(mark), 1, "a frame after the cancel");
		ev = test_air(iso_air_frame(mark, 0));
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE, "the frame ran to its end");
		zassert_true(took >= iso_fc_us_floor(DOC_FWT_FC(10)), "back after %lld us", took);
		mark = test_air_count();
		zassert_equal(iso_xchg((const uint8_t[]){1}, 1, rx, sizeof(rx), NULL, K_SECONDS(3)),
			      -ECANCELED);
		zassert_equal(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP), -ECANCELED);
		zassert_equal(iso_air_frames(mark), 0);
		test_stop();
		test_expect_idle_power();
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
	}
}

/* A listener that never answers and calls abort() when S(DESELECT) (C2h) goes on air. */
static bool abort_on_deselect(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			      struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(answer);
	if (frame->bits == 24 && frame->data[0] == 0xC2) {
		BE_API->abort(&test_be);
	}

	return false;
}

static void no_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

/*
 * abort() while S(DESELECT) is on air: the frame runs to its end and the
 * card answers, but deactivate() returns -ECANCELED and leaves the target
 * ACTIVE with field and reference (digital_backend.h, deactivate(): a cancel
 * leaves the state unchanged and only stop() follows); nothing is
 * remembered, so after stop() the card is found again at once.
 */
DTEST(digital_isodep_release, test_abort_during_deselect)
{
	const struct st25r3916_emul_listener l = {.field = no_field, .frame = abort_on_deselect};
	struct nfcs_backend_event evt;
	uint32_t mark;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_activate_be(id4, sizeof(id4));
	zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
	mark = test_air_count();
	zassert_equal(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP), -ECANCELED);
	zassert_equal(deselects_on_air(mark), 1, "S(DESELECT) not sent");
	zassert_equal(iso_stats(0)->deselects, 1, "the card did not take it");
	expect_active_held();
	test_stop();
	test_expect_idle_power();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	iso_expect_activated(&evt, id4, sizeof(id4));
}

/* NFCS_XFER_NO_RX is -EINVAL, nothing sent (CHOSEN, Req 16.2.5.8); the target in step. */
DTEST(digital_isodep_release, test_no_rx_flag)
{
	struct nfcs_xfer x = {
		.tx = rx, .tx_len = 1, .flags = NFCS_XFER_NO_RX, .timeout = K_MSEC(50)};
	uint32_t mark;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
	zassert_equal(BE_API->exchange(&test_be, &x), -EINVAL);
	zassert_equal(iso_air_frames(mark), 0);
	rx[0] = 0x5C;
	zassert_ok(iso_xchg(rx, 1, rx + 1, 4, NULL, K_MSEC(100)));
	zassert_equal(rx[1], 0x5C);
}
