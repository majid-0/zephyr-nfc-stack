/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.1, 8.13.2, 8.13.3, 8.13.8,
 *          8.13.14.57, 8.13.14.71, 8.13.14.74;
 *          NFC Forum Digital Protocol 2.3, sections 6.6.1 (SENS_REQ), 6.6.2 (ALL_REQ), 6.7 and 6.8
 * (SDD_REQ, SEL_REQ, Tables 18 to 20), 6.9.1 (Table 21, SLP_REQ);
 *          NFC Forum Activity 2.3, section 9.2.3.20 (SLP_REQ in technology detection)
 */

/* Field, collision resolution, sleep, field loss, wake-ups. */

#include <errno.h>

#include <zephyr/irq_offload.h>

#include "common.h"

ZTEST(nfct, test_field_on_and_off_in_sense)
{
	t_listen(&t_id4);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	/* The oscillator runs before activation (8.13.1). */
	zassert_true(nfct_model_clock_on());
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	nfct_model_field(false);
	t_expect(NFCT_EVT_FIELD_OFF);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE);
	/* Held from listen start to listen stop unless requested per field (8.13.1). */
	zassert_equal(nfct_model_clock_on(), !IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD));
	/* And again. */
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
}

/*
 * A listen that never saw a field stops with 0 and leaves the peripheral disabled and the
 * crystal released, and the next open and listen start are 0 (doc/status.md, "NFCT without a
 * field": activated with no field, the bench read RampUp after TASKS_DISABLE for good). The
 * same with caller parity, and after a session with it.
 */
static void stop_without_a_field(uint32_t opts)
{
	t_open();
	zassert_equal(nfct_listen_start_opts(t_dev, &t_id4, opts), 0);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
	zassert_equal(nfct_model_reg(NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK, 0U);
	zassert_false(nfct_model_clock_on());
	zassert_equal(nfct_close(t_dev), 0);
	t_open();
	zassert_equal(nfct_listen_start_opts(t_dev, &t_id4, opts), 0);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_close(t_dev), 0);
}

ZTEST(nfct, test_listen_stops_without_a_field)
{
	static uint8_t par[DIV_ROUND_UP(sizeof(t_rx), 8U)];

	stop_without_a_field(0U);
	stop_without_a_field(NFCT_LISTEN_CALLER_PARITY);
	/* After a session with caller parity: selected, then the field gone. */
	t_open();
	zassert_equal(nfct_listen_start_opts(t_dev, &t_id4, NFCT_LISTEN_CALLER_PARITY), 0);
	nfct_model_field(true);
	zassert_equal(nfct_wait_par(t_dev, &t_evt, t_rx, par, sizeof(t_rx), T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
	nfct_model_field(false);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_close(t_dev), 0);
	stop_without_a_field(NFCT_LISTEN_CALLER_PARITY);
}

ZTEST(nfct, test_field_on_clock_failure_is_eio)
{
	if (!IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD)) {
		/* Held from listen start: no request at the field. */
		ztest_test_skip();
	}
	t_listen(&t_id4);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	nfct_model_fault(NFCT_MODEL_FAULT_CLOCK_FAIL);
	nfct_model_field(true);
	zassert_equal(t_wait(T_WAIT), -EIO);
	/* Not activated without the oscillator. */
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE);
	/* The field is still there and no new event comes for it: the next wait tries again. */
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	zassert_true(nfct_model_clock_on());
}

static void selected_with(const struct nfct_id *id)
{
	t_selected(id);
	/* Collision resolution on while selected (the default) or off; receive shortcut on. */
	zassert_equal(nfct_model_reg(NFCT_SHORTS),
		      NFCT_SHORTS_FIELDLOST_SENSE | NFCT_SHORTS_TXFRAMEEND_ENABLERXDATA);
	zassert_equal(nfct_model_reg(NFCT_AUTOCOLRESCONFIG),
		      NFCT_AUTOCOLRESCONFIG_BIT1 |
			      (IS_ENABLED(CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON)
				       ? 0U
				       : NFCT_AUTOCOLRESCONFIG_DISABLED));
	zassert_true(nfct_model_rx_ready());
	zassert_equal(nfct_model_state(), NFCT_MODEL_ACTIVE);
	zassert_equal(nfct_close(t_dev), 0);
	nfct_model_reset();
}

ZTEST(nfct, test_selected_with_each_nfcid1_size)
{
	selected_with(&t_id4);
	selected_with(&t_id7);
	selected_with(&t_id10);
}

ZTEST(nfct, test_collision_resolution_errors_are_not_reported)
{
	uint8_t sel_res;
	static const uint8_t wrong_sel[7] = {0x93, 0x70, 0x09, 0x09, 0x09, 0x09, 0x00};
	static const uint8_t slp_req[2] = {0x50, 0x00};

	t_listen(&t_id4);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	/*
	 * ALL_REQ 52h (Digital 2.3 section 6.6.2), then a SEL_REQ, SEL 93h and NVB
	 * 70h (sections 6.7.1, 6.8.1), for another NFCID1: COLLISION in the
	 * peripheral, nothing reported.
	 */
	t_send((const uint8_t[]){0x52}, 7U, 0U);
	t_send(wrong_sel, 56U, NFCT_MODEL_CRC);
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	/* SLP_REQ during collision resolution: a frame delay timeout follows (8.13.8). */
	t_send((const uint8_t[]){0x52}, 7U, 0U);
	t_send(slp_req, 16U, NFCT_MODEL_CRC);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SLEEP);
	nfct_model_advance_fc(NFCT_FRAMEDELAYMAX_MAX + 1U);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	/* Woken by ALL_REQ and selected. */
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	t_expect(NFCT_EVT_SELECTED);
	zassert_equal(nfct_model_reg(NFCT_ERRORSTATUS), 0U, "timeout of colres not cleared");
}

/* FRAMEDELAYMAX is the reset value outside the selection and the long window inside. */
static void window_is(bool selected)
{
	zassert_equal(nfct_model_reg(NFCT_FRAMEDELAYMAX),
		      selected ? NFCT_FRAME_DELAY_MAX_FC : NFCT_FRAME_DELAY_COLRES_FC);
}

ZTEST(nfct, test_slp_req_in_collision_resolution_times_out_at_the_reset_window)
{
	static const uint8_t slp_req[2] = {0x50, 0x00};

	t_listen(&t_id7);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	window_is(false);
	/* ALL_REQ answered, SLP_REQ not (Activity 2.3 section 9.2.3.20 sends it). */
	t_send((const uint8_t[]){0x52}, 7U, 0U);
	t_send(slp_req, 16U, NFCT_MODEL_CRC);
	zassert_equal(nfct_model_reg(NFCT_ERRORSTATUS), 0U);
	/* The frame delay timer of the unanswered frame ends at the reset value (8.13.8). */
	nfct_model_advance_fc(NFCT_FRAME_DELAY_COLRES_FC + 1U);
	zassert_equal(nfct_model_reg(NFCT_ERRORSTATUS) & NFCT_ERRORSTATUS_FRAMEDELAYTIMEOUT,
		      NFCT_ERRORSTATUS_FRAMEDELAYTIMEOUT);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	window_is(false);
	/* The next ALL_REQ finds the timer ended and is answered at nA,MIN on the grid. */
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
	t_expect(NFCT_EVT_SELECTED);
	window_is(true);
	zassert_equal(nfct_model_reg(NFCT_ERRORSTATUS), 0U, "timeout of colres not cleared");
	zassert_equal(nfct_model_violations(), 0U, "%s", nfct_model_violation_reason());
}

ZTEST(nfct, test_frame_delay_window_back_on_every_way_out_of_the_selection)
{
	static const uint8_t slp_req[2] = {0x50, 0x00};
	static const uint8_t read4[2] = {0x30, 0x04};

	t_selected(&t_id4);
	window_is(true);
	/* SLP_REQ. */
	t_send(slp_req, 16U, NFCT_MODEL_CRC);
	t_expect(NFCT_EVT_SLEEP);
	window_is(false);
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
	t_expect(NFCT_EVT_SELECTED);
	window_is(true);
	/* A frame not answered, the listener to idle. */
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_IDLE), 0);
	window_is(false);
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
	t_expect(NFCT_EVT_SELECTED);
	window_is(true);
	if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON)) {
		/* A damaged frame restarts collision resolution (8.13.8). */
		t_send(read4, 16U, NFCT_MODEL_CRC | NFCT_MODEL_BAD_CRC);
		zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
		window_is(false);
		zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
		t_expect(NFCT_EVT_SLEEP);
		t_expect(NFCT_EVT_SELECTED);
		window_is(true);
	}
	/* The field goes. */
	nfct_model_field(false);
	t_expect(NFCT_EVT_DESELECTED);
	t_expect(NFCT_EVT_FIELD_OFF);
	window_is(false);
	zassert_equal(nfct_model_violations(), 0U, "%s", nfct_model_violation_reason());
}

ZTEST(nfct, test_slp_req_after_selection_is_sleep)
{
	static const uint8_t slp_req[2] = {0x50, 0x00};
	uint8_t sel_res;

	t_selected(&t_id4);
	t_send(slp_req, 16U, NFCT_MODEL_CRC);
	t_expect(NFCT_EVT_SLEEP);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SLEEP);
	zassert_equal(nfct_model_reg(NFCT_AUTOCOLRESCONFIG), NFCT_AUTOCOLRESCONFIG_BIT1);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	/* SENS_REQ 26h does not wake it; ALL_REQ does (Digital 2.3 sections 6.6.1, 6.6.2). */
	t_send((const uint8_t[]){0x26}, 7U, 0U);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SLEEP);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	t_expect(NFCT_EVT_SELECTED);
	t_frame((const uint8_t[]){0x30, 0x04}, 2U);
}

ZTEST(nfct, test_field_lost_while_selected)
{
	t_selected(&t_id4);
	nfct_model_field(false);
	t_expect(NFCT_EVT_DESELECTED);
	t_expect(NFCT_EVT_FIELD_OFF);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	zassert_equal(nfct_model_clock_on(), !IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD));
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE);
	zassert_equal(nfct_model_reg(NFCT_AUTOCOLRESCONFIG), NFCT_AUTOCOLRESCONFIG_BIT1);
	/* A new field, a new selection. */
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
	t_expect(NFCT_EVT_SELECTED);
}

ZTEST(nfct, test_field_lost_with_a_frame_waiting)
{
	t_selected(&t_id4);
	t_frame((const uint8_t[]){0x30, 0x04}, 2U);
	nfct_model_field(false);
	/* The frame no longer waits; the next wait reports the loss. */
	zassert_equal(nfct_send(t_dev, (const uint8_t[]){0x0A}, 4U, 0U), -ETIMEDOUT);
	t_expect(NFCT_EVT_DESELECTED);
	t_expect(NFCT_EVT_FIELD_OFF);
	zassert_equal(nfct_model_sent_count(), 0U);
}

ZTEST(nfct, test_wait_arguments_and_state)
{
	zassert_equal(nfct_wait(t_dev, NULL, t_rx, 1U, K_NO_WAIT), -EINVAL);
	zassert_equal(nfct_wait(t_dev, &t_evt, NULL, 1U, K_NO_WAIT), -EINVAL);
	zassert_equal(nfct_wait(t_dev, &t_evt, t_rx, 0U, K_NO_WAIT), -EINVAL);
	t_open();
	zassert_equal(t_wait(K_NO_WAIT), -EBUSY);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), 0);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
}

ZTEST(nfct, test_wait_times_out)
{
	int64_t t0;

	t_listen(&t_id4);
	t0 = k_uptime_get();
	zassert_equal(t_wait(K_MSEC(20)), -EAGAIN);
	zassert_true(k_uptime_get() - t0 >= 20);
}

static void field_on_later(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	nfct_model_field(true);
}

K_TIMER_DEFINE(field_timer, field_on_later, NULL);

ZTEST(nfct, test_event_during_the_wait)
{
	t_listen(&t_id4);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	k_timer_start(&field_timer, K_MSEC(10), K_NO_WAIT);
	zassert_equal(t_wait(K_FOREVER), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
}

static void wake_offload(const void *arg)
{
	ARG_UNUSED(arg);
	nfct_wake(t_dev);
}

static void wake_later(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	nfct_wake(t_dev);
}

K_TIMER_DEFINE(wake_timer, wake_later, NULL);

ZTEST(nfct, test_wake_with_cancel_is_ecanceled)
{
	t_listen(&t_id4);
	t_cancel = true;
	k_timer_start(&wake_timer, K_MSEC(10), K_NO_WAIT);
	zassert_equal(t_wait(K_FOREVER), -ECANCELED);
	zassert_true(t_cancel_asked > 0U);
}

ZTEST(nfct, test_spurious_wake_waits_on)
{
	int64_t t0;

	t_listen(&t_id4);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	/* From an interrupt, before the wait: a wake with no cancel. */
	irq_offload(wake_offload, NULL);
	t0 = k_uptime_get();
	zassert_equal(t_wait(K_MSEC(20)), -EAGAIN);
	zassert_true(k_uptime_get() - t0 >= 20, "a spurious wake ended the wait");
	zassert_true(t_cancel_asked > 0U);
}

ZTEST(nfct, test_wake_before_open_does_no_harm)
{
	nfct_wake(t_dev);
	irq_offload(wake_offload, NULL);
	zassert_equal(nfct_model_accesses(), 0U);
	t_listen(&t_id4);
	zassert_equal(t_wait(K_MSEC(5)), -EAGAIN);
}

static int check_in_isr;

static void check_id_offload(const void *arg)
{
	ARG_UNUSED(arg);
	check_in_isr = k_is_in_isr() ? nfct_check_id(&t_id7) : -EFAULT;
}

ZTEST(nfct, test_check_id_from_an_interrupt)
{
	irq_offload(check_id_offload, NULL);
	zassert_equal(check_in_isr, 0);
}

/* nfct_dump() reads registers only: state, events and the pad setting stay (8.13.3, 8.13.14.74). */
ZTEST(nfct, test_dump_changes_nothing)
{
	t_listen(&t_id4);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	nfct_dump(t_dev);
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	zassert_equal(nfct_model_reg(NFCT_PADCONFIG) & NFCT_PADCONFIG_ENABLE,
		      NFCT_PADCONFIG_ENABLE);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	nfct_model_field(false);
	t_expect(NFCT_EVT_FIELD_OFF);
}
