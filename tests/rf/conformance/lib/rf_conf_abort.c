/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* nfcs_rf_abort(): before and during a call, from a thread and an interrupt, sticky until cleared.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"
#include "rf_provider.h"

/* How long the helper waits before it aborts a blocked call. */
#define ABORT_DELAY_MS 20U
/* How long a blocked call would wait without the abort. */
#define LONG_WAIT      K_SECONDS(3)

static uint8_t rx[8];
static const uint8_t tx[2] = {0x30, 0x00};

static void frame_init(struct nfcs_rf_frame *frame)
{
	rf_conf_frame(frame, tx, sizeof(tx), rx, sizeof(rx));
}

static int transceive_once(void)
{
	struct nfcs_rf_frame frame;

	frame_init(&frame);
	return nfcs_rf_transceive(rf_conf_rf(), &frame);
}

/* Poll A at the lowest rate, field on; or skip. */
static bool poll_ready(void)
{
	if (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A) == 0U) {
		return false;
	}
	rf_conf_poll(NFCS_TECH_A);
	return true;
}

/* The first technology the radio can listen on with a start that works, or -1. */
static int listen_tech(void)
{
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, t) == 0U) {
			continue;
		}
		if (t == NFCS_TECH_A && !nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LISTEN_AUTO_SDD)) {
			continue;
		}
		return t;
	}
	return -1;
}

static void lpcd_ready(void)
{
	enum nfcs_bitrate rate;

	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LPCD));
	RF_CONF_NEED(nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U);
	rf_conf_claim();
	rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);
	zassert_equal(nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate),
		      0);
}

ZTEST(rf_conf, test_abort_before_a_blocking_call)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};
	unsigned int calls;
	bool ran = false;
	int t;

	if (poll_ready()) {
		calls = rf_conf_calls();
		nfcs_rf_abort(rf);
		zassert_equal(transceive_once(), -ECANCELED);
		zassert_equal(rf_conf_calls(), calls, "the provider was entered");
		if (rf_conf_peer()->sent_count != NULL) {
			zassert_equal(rf_conf_peer()->sent_count(), 0U, "a frame was sent");
		}
		zassert_equal(nfcs_rf_reset(rf), 0);
		ran = true;
	}
	if (nfcs_rf_has(rf, NFCS_RF_FEAT_LPCD) &&
	    nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U) {
		lpcd_ready();
		calls = rf_conf_calls();
		nfcs_rf_abort(rf);
		zassert_equal(nfcs_rf_lpcd_wait(rf, LONG_WAIT), -ECANCELED);
		zassert_equal(rf_conf_calls(), calls, "the provider was entered");
		zassert_equal(nfcs_rf_reset(rf), 0);
		ran = true;
	}
	t = listen_tech();
	if (t >= 0) {
		rf_conf_listening(t);
		calls = rf_conf_calls();
		nfcs_rf_abort(rf);
		zassert_equal(nfcs_rf_listen_wait(rf, &evt, LONG_WAIT), -ECANCELED);
		zassert_equal(rf_conf_calls(), calls, "the provider was entered");
		ran = true;
	}
	RF_CONF_NEED(ran);
}

/* Start an abort from another thread, run @p call, check it ended by the abort in time. */
static void abort_during(int (*call)(void))
{
	int64_t t0 = k_uptime_get();
	int ret;
	int64_t done;

	rf_conf_later(rf_conf_abort_fn, (void *)rf_conf_rf(), ABORT_DELAY_MS);
	ret = call();
	done = k_uptime_get();
	zassert_equal(rf_conf_join(), 0);
	zassert_equal(ret, -ECANCELED);
	zassert_true(done - t0 >= ABORT_DELAY_MS, "returned before the abort");
	zassert_true(done - rf_conf_later_at() <= RF_CONF_ABORT_BOUND_MS,
		     "returned %lld ms after the abort", done - rf_conf_later_at());
}

static int call_transceive(void)
{
	return transceive_once();
}

static int call_lpcd(void)
{
	return nfcs_rf_lpcd_wait(rf_conf_rf(), LONG_WAIT);
}

static int call_listen_wait(void)
{
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};

	return nfcs_rf_listen_wait(rf_conf_rf(), &evt, LONG_WAIT);
}

static int call_listen_wait_forever(void)
{
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};

	return nfcs_rf_listen_wait(rf_conf_rf(), &evt, K_FOREVER);
}

ZTEST(rf_conf, test_abort_during_transceive)
{
	RF_CONF_NEED(poll_ready());
	rf_conf_answer(RF_CONF_ANS_HOLD, NULL, 0U);
	abort_during(call_transceive);
	/* Still pending: the next call is cancelled too. */
	zassert_equal(transceive_once(), -ECANCELED);
}

ZTEST(rf_conf, test_abort_during_lpcd_wait)
{
	lpcd_ready();
	abort_during(call_lpcd);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}
}

ZTEST(rf_conf, test_abort_during_listen_wait)
{
	int t = listen_tech();

	RF_CONF_NEED(t >= 0);
	rf_conf_listening(t);
	abort_during(call_listen_wait);
	zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	rf_conf_listening(t);
	abort_during(call_listen_wait_forever);
}

static const struct nfcs_rf *timer_rf;
static bool timer_in_isr;

static void abort_from_timer(struct k_timer *timer)
{
	ARG_UNUSED(timer);

	timer_in_isr = k_is_in_isr();
	nfcs_rf_abort(timer_rf);
}

K_TIMER_DEFINE(abort_timer, abort_from_timer, NULL);

ZTEST(rf_conf, test_abort_from_an_interrupt)
{
	int t = listen_tech();
	int ret;

	timer_rf = rf_conf_rf();
	timer_in_isr = false;
	if (t >= 0) {
		rf_conf_listening(t);
		k_timer_start(&abort_timer, K_MSEC(ABORT_DELAY_MS), K_NO_WAIT);
		ret = call_listen_wait();
	} else if (nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LPCD)) {
		lpcd_ready();
		k_timer_start(&abort_timer, K_MSEC(ABORT_DELAY_MS), K_NO_WAIT);
		ret = call_lpcd();
	} else {
		RF_CONF_NEED(poll_ready());
		rf_conf_answer(RF_CONF_ANS_HOLD, NULL, 0U);
		k_timer_start(&abort_timer, K_MSEC(ABORT_DELAY_MS), K_NO_WAIT);
		ret = call_transceive();
	}
	k_timer_stop(&abort_timer);
	zassert_true(timer_in_isr, "the timer did not run in interrupt context");
	zassert_equal(ret, -ECANCELED);
}

ZTEST(rf_conf, test_abort_is_sticky)
{
	RF_CONF_NEED(poll_ready());
	nfcs_rf_abort(rf_conf_rf());
	zassert_equal(transceive_once(), -ECANCELED);
	zassert_equal(transceive_once(), -ECANCELED);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), false), -ECANCELED);
	if (rf_conf_peer()->violations != NULL) {
		zassert_equal(rf_conf_peer()->violations(), 0U);
	}
}

ZTEST(rf_conf, test_abort_cleared_by_set_mode_reset_release_claim)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static const uint8_t ans[2] = {0x01, 0x02};
	enum nfcs_bitrate rate;

	RF_CONF_NEED(poll_ready());
	rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);

	/* set_mode works with an abort pending and clears it. */
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate), 0);
	zassert_equal(nfcs_rf_field(rf, true), 0);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(transceive_once(), 0);

	/* reset. */
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_reset(rf), 0);
	rf_conf_poll(NFCS_TECH_A);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(transceive_once(), 0);

	/* release, then claim again. */
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_release(rf), 0);
	rf_conf_poll(NFCS_TECH_A);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(transceive_once(), 0);

	/* An abort on an unclaimed radio is cleared by the next claim. */
	zassert_equal(nfcs_rf_release(rf), 0);
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_claim(rf), 0);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate), 0);
	zassert_equal(nfcs_rf_field(rf, true), 0);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(transceive_once(), 0);
}

ZTEST(rf_conf, test_abort_cleared_by_claim_alone)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	RF_CONF_NEED(poll_ready());
	zassert_equal(nfcs_rf_release(rf), 0);
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_claim(rf), 0);
	/* chip_reset neither clears an abort nor ignores one: 0 shows none is pending. */
	zassert_equal(nfcs_rf_chip_reset(rf), 0);
}

ZTEST(rf_conf, test_abort_not_cleared_by_listen_stop_chip_reset_field)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	int t = listen_tech();

	if (t >= 0) {
		rf_conf_listening(t);
		nfcs_rf_abort(rf);
		/* listen_stop works with an abort pending and leaves it. */
		zassert_equal(nfcs_rf_listen_stop(rf), 0);
		zassert_equal(rf_conf_listen_start(t, NULL, 0U), -ECANCELED);
		zassert_equal(nfcs_rf_chip_reset(rf), -ECANCELED);
		zassert_equal(rf_conf_listen_start(t, NULL, 0U), -ECANCELED);
		zassert_equal(nfcs_rf_reset(rf), 0);
	}
	if (poll_ready()) {
		nfcs_rf_abort(rf);
		zassert_equal(nfcs_rf_field(rf, false), -ECANCELED);
		zassert_equal(nfcs_rf_chip_reset(rf), -ECANCELED);
		zassert_equal(nfcs_rf_field(rf, false), -ECANCELED);
		zassert_equal(transceive_once(), -ECANCELED);
	} else {
		RF_CONF_NEED(t >= 0);
	}
}

/* How long the helper keeps a held call blocked after its abort. */
#define UNHOLD_DELAY_MS 40U

static int64_t unhold_at;

/* For rf_conf_later(): abort, wait, then end the hold. */
static int abort_then_unhold_fn(void *arg)
{
	ARG_UNUSED(arg);
	nfcs_rf_abort(rf_conf_rf());
	k_msleep(UNHOLD_DELAY_MS);
	unhold_at = k_uptime_get();
	rf_conf_peer()->unhold();
	return 0;
}

/* Hold @p op, run @p call with an abort arriving during it: it runs to its end. */
static void abort_during_held(enum rf_conf_op op, int (*call)(void))
{
	int64_t done;
	int ret;

	RF_CONF_NEED_PEER(hold);
	RF_CONF_NEED_PEER(unhold);
	rf_conf_peer()->hold(op);
	rf_conf_later(abort_then_unhold_fn, NULL, ABORT_DELAY_MS);
	ret = call();
	done = k_uptime_get();
	zassert_equal(rf_conf_join(), 0);
	zassert_equal(ret, 0, "op %d: %d", op, ret);
	zassert_true(done >= unhold_at, "op %d returned before its end", op);
	zassert_true(nfcs_rf_abort_pending(rf_conf_rf()), "op %d: abort lost", op);
}

static int call_chip_reset(void)
{
	return nfcs_rf_chip_reset(rf_conf_rf());
}

static int call_claim(void)
{
	return nfcs_rf_claim(rf_conf_rf());
}

static int call_release(void)
{
	return nfcs_rf_release(rf_conf_rf());
}

static int call_reset(void)
{
	return nfcs_rf_reset(rf_conf_rf());
}

static int call_set_mode(void)
{
	enum nfcs_bitrate rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);

	return nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate);
}

ZTEST(rf_conf, test_abort_during_chip_reset_stays_pending)
{
	RF_CONF_NEED(poll_ready());
	abort_during_held(RF_CONF_OP_CHIP_RESET, call_chip_reset);
	/*
	 * The record is as after claim (no mode): transceive checks the state
	 * before the abort and gives -EBUSY, where a stale record would give
	 * -ECANCELED.
	 */
	zassert_equal(transceive_once(), -EBUSY);
	zassert_equal(nfcs_rf_chip_reset(rf_conf_rf()), -ECANCELED);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}
}

ZTEST(rf_conf, test_abort_during_a_clearing_call_stays_pending)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	RF_CONF_NEED(poll_ready());

	/* set_mode: runs to its end, the mode is set, the abort pending after it. */
	abort_during_held(RF_CONF_OP_SET_MODE, call_set_mode);
	zassert_equal(nfcs_rf_field(rf, true), -ECANCELED);
	zassert_equal(nfcs_rf_reset(rf), 0);
	zassert_false(nfcs_rf_abort_pending(rf));

	abort_during_held(RF_CONF_OP_RESET, call_reset);
	zassert_equal(nfcs_rf_chip_reset(rf), -ECANCELED);

	abort_during_held(RF_CONF_OP_RELEASE, call_release);
	zassert_equal(nfcs_rf_release(rf), -EALREADY);

	abort_during_held(RF_CONF_OP_CLAIM, call_claim);
	/* Claimed, with the abort that came during the claim pending. */
	zassert_equal(nfcs_rf_chip_reset(rf), -ECANCELED);
	zassert_equal(nfcs_rf_reset(rf), 0);
	zassert_equal(nfcs_rf_chip_reset(rf), 0);
}

ZTEST(rf_conf, test_abort_kept_when_set_mode_fails)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static const uint8_t ans[2] = {0x01, 0x02};
	const bool any_code = (rf_conf_target.flags & RF_CONF_FAIL_EXACT) != 0U;

	RF_CONF_NEED(poll_ready());
	RF_CONF_NEED_PEER(fail_next);

	nfcs_rf_abort(rf);
	if (any_code) {
		/* The provider refuses: the mode and the field as before, the abort kept. */
		rf_conf_peer()->fail_next(RF_CONF_OP_SET_MODE, -ENOTSUP);
		zassert_equal(call_set_mode(), -ENOTSUP);
		zassert_true(nfcs_rf_abort_pending(rf));
		zassert_equal(transceive_once(), -ECANCELED, "the field or the mode was dropped");
		if (rf_conf_peer()->field_on != NULL) {
			zassert_true(rf_conf_peer()->field_on());
		}
	}

	/* -EIO: no mode set, the abort kept. */
	rf_conf_peer()->fail_next(RF_CONF_OP_SET_MODE, -EIO);
	zassert_equal(call_set_mode(), -EIO);
	zassert_true(nfcs_rf_abort_pending(rf));
	zassert_equal(nfcs_rf_field(rf, true), -EBUSY);

	if (any_code) {
		/* Another code from the chip: as -EIO. */
		rf_conf_peer()->fail_next(RF_CONF_OP_SET_MODE, -ENODEV);
		zassert_equal(call_set_mode(), -ENODEV);
		zassert_true(nfcs_rf_abort_pending(rf));
		zassert_equal(nfcs_rf_field(rf, true), -EBUSY);
	}

	/* Only a set_mode that succeeds clears it. */
	zassert_equal(call_set_mode(), 0);
	zassert_false(nfcs_rf_abort_pending(rf));
	zassert_equal(nfcs_rf_field(rf, true), 0);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(transceive_once(), 0);
}

ZTEST(rf_conf, test_abort_ignores_null_and_works_on_unclaimed)
{
	nfcs_rf_abort(NULL);
	nfcs_rf_abort(rf_conf_rf());
	/* The queries are not affected. */
	zassert_equal(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM),
		      rf_conf_has_op(RF_CONF_OP_CLAIM));
	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM));
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), 0);
	zassert_equal(nfcs_rf_chip_reset(rf_conf_rf()), 0);
}

/* A reset from another thread fails its owner check (a release from there would take the claim). */
static int reset_other_fn(void *arg)
{
	ARG_UNUSED(arg);
	return (nfcs_rf_reset(rf_conf_rf()) == -EBUSY) ? 0 : -EINVAL;
}

ZTEST(rf_conf, test_abort_survives_a_clearing_call_that_fails_its_checks)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	RF_CONF_NEED(poll_ready());
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_set_mode(rf, (enum nfcs_rf_role)9, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      -EINVAL);
	zassert_equal(nfcs_rf_claim(rf), -EBUSY);
	zassert_equal(rf_conf_other(reset_other_fn, NULL), 0);
	/* Still pending. */
	zassert_equal(nfcs_rf_chip_reset(rf), -ECANCELED);
}

ZTEST(rf_conf, test_abort_during_a_slow_answer)
{
	static const uint8_t ans[2] = {0x01, 0x02};
	const struct rf_conf_answer slow = {
		.kind = RF_CONF_ANS_OK, .data = ans, .bits = 16U, .delay_ms = 2000U};
	const struct rf_conf_answer quick = {
		.kind = RF_CONF_ANS_OK, .data = ans, .bits = 16U, .delay_ms = 10U};

	RF_CONF_NEED(poll_ready());
	RF_CONF_NEED_PEER(answer);
	/* An answer that takes a while still arrives. */
	rf_conf_peer()->answer(&quick);
	zassert_equal(transceive_once(), 0);
	zassert_mem_equal(rx, ans, sizeof(ans));
	/* An abort ends the wait for one. */
	rf_conf_peer()->answer(&slow);
	abort_during(call_transceive);
}

ZTEST(rf_conf, test_abort_cancels_listen_send_and_skip)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static const uint8_t cmd[2] = {0x30, 0x04};
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};
	struct nfcs_rf_frame a = {.flags = NFCS_RF_TX_CRC, .tx = tx, .tx_bits = 16U};
	int t = listen_tech();

	RF_CONF_NEED(t >= 0);
	rf_conf_listening(t);
	rf_conf_field_on();
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 16U);
	zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_MSEC(100)), 0);
	zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_MSEC(100)), 0);
	zassert_equal(evt.type, NFCS_RF_LISTEN_DATA);
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -ECANCELED);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), -ECANCELED);
	if (rf_conf_peer()->sent_count != NULL) {
		zassert_equal(rf_conf_peer()->sent_count(), 0U);
	}
}
