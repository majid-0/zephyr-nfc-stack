/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.1 (HFXO before activation),
 *          8.13.2 (sense mode) and 8.13.14.55 (FIELDPRESENT)
 */

/*
 * Activation timing: the crystal oscillator held over field losses, the
 * model refusing an activation without it, and the activation delay (a
 * bench candidate, CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US) against the
 * model's test option that ignores an activation that comes too early.
 */

#include <errno.h>

#include "common.h"

#if CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US == 0

ZTEST(nfct, test_model_refuses_activate_without_crystal)
{
	/* The driver's configuration begins with its struct nfct_hw. */
	const struct nfct_hw *hw = t_dev->config;

	nfct_model_field(true);
	nfct_hw_write(hw, NFCT_TASKS_SENSE, NFCT_TRIGGER);
	zassert_false(nfct_model_clock_on());
	nfct_hw_write(hw, NFCT_TASKS_ACTIVATE, NFCT_TRIGGER);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE, "activated without the crystal");
	zassert_equal(nfct_model_violations(), 1U);
	/* The violation was the point; the suite's check after the case wants none. */
	nfct_model_reset();
}

ZTEST(nfct, test_crystal_held_over_field_loss)
{
	uint8_t sel_res = 0xFF;

	t_listen(&t_id4);
	/* From listen start, unless requested per field (8.13.1: off is allowed in sense). */
	zassert_equal(nfct_model_clock_on(), !IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD));
	for (int i = 0; i < 3; i++) {
		nfct_model_field(true);
		t_expect(NFCT_EVT_FIELD_ON);
		zassert_true(nfct_model_clock_on());
		zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
		nfct_model_field(false);
		t_expect(NFCT_EVT_FIELD_OFF);
		zassert_equal(nfct_model_clock_on(),
			      !IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD));
	}
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	t_expect(NFCT_EVT_SELECTED);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_false(nfct_model_clock_on());
}

static uint8_t act_par[DIV_ROUND_UP(sizeof(t_rx), 8U)];

static int act_wait(k_timeout_t timeout)
{
	return nfct_wait_par(t_dev, &t_evt, t_rx, act_par, sizeof(t_rx), timeout);
}

/*
 * A field that comes and goes before the owner thread has handled its detection, as a polling
 * reader's field can: with the crystal held the FIELDDETECTED_ACTIVATE shortcut activates the
 * peripheral at the field (8.13.1), and the field loss takes it back to the sense mode. Nothing is
 * reported, the peripheral is in the sense mode, the next field is detected and selected, and the
 * listen stops with 0 and the next open and start are 0. Activated by the owner thread after the
 * field went, it stayed in RampUp and every stop and open returned -EIO (doc/status.md, "NFCT
 * without a field").
 */
static void field_gone_before_the_owner(uint32_t opts)
{
	uint8_t sel_res = 0xFF;

	t_open();
	zassert_equal(nfct_listen_start_opts(t_dev, &t_id4, opts), 0);
	nfct_model_field(true);
	nfct_model_field(false);
	zassert_equal(act_wait(K_NO_WAIT), -EAGAIN, "event %d", t_evt.type);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE, "state %d", nfct_model_state());
	nfct_model_field(true);
	zassert_equal(act_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(act_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_SELECTED);
	nfct_model_field(false);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_close(t_dev), 0);
	t_open();
	zassert_equal(nfct_listen_start_opts(t_dev, &t_id4, opts), 0);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_close(t_dev), 0);
}

ZTEST(nfct, test_field_gone_before_the_owner_thread)
{
	if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD)) {
		/* No shortcut without the crystal running in the sense mode (8.13.1). */
		ztest_test_skip();
	}
	field_gone_before_the_owner(0U);
	field_gone_before_the_owner(NFCT_LISTEN_CALLER_PARITY);
}

/* READ of block 0 of a Type 2 tag: a frame for the caller. */
static const uint8_t act_cmd[2] = {0x30, 0x00};

/*
 * The field goes while a frame waits for the caller, who then goes back to idle (nfct_skip()):
 * the way back runs with the peripheral in the sense mode already, after the handler armed the
 * shortcut. It stays armed (8.13.1), so the next field is activated, reported and selected.
 */
ZTEST(nfct, test_shortcut_armed_after_a_way_back_without_the_field)
{
	uint8_t sel_res = 0xFF;

	if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD)) {
		/* No shortcut without the crystal running in the sense mode (8.13.1). */
		ztest_test_skip();
	}
	t_selected(&t_id4);
	t_frame(act_cmd, sizeof(act_cmd));
	nfct_model_field(false);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_IDLE), 0);
	zassert_equal(nfct_model_reg(NFCT_SHORTS) & NFCT_SHORTS_FIELDDETECTED_ACTIVATE,
		      NFCT_SHORTS_FIELDDETECTED_ACTIVATE);
	t_expect(NFCT_EVT_FIELD_OFF);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE, "state %d", nfct_model_state());
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	t_expect(NFCT_EVT_SELECTED);
	zassert_equal(nfct_listen_stop(t_dev), 0);
}

/* The reader's field comes back right after the driver's first SHORTS write. */
static void field_back_at_shorts(uint32_t val)
{
	ARG_UNUSED(val);
	nfct_model_shorts_hook(NULL);
	nfct_model_field(true);
}

/*
 * As above, but the next field comes while the way back runs, right after its first SHORTS
 * write: the shortcut the handler armed at the field loss is the handler's, and the way back
 * leaves it armed, so that field activates the peripheral (8.13.1) and the listener is selected
 * in it, without the field going and coming again.
 */
ZTEST(nfct, test_field_back_during_a_way_back_activates)
{
	uint8_t sel_res = 0xFF;

	if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD)) {
		/* No shortcut without the crystal running in the sense mode (8.13.1). */
		ztest_test_skip();
	}
	t_selected(&t_id4);
	t_frame(act_cmd, sizeof(act_cmd));
	nfct_model_field(false);
	nfct_model_shorts_hook(field_back_at_shorts);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_IDLE), 0);
	nfct_model_shorts_hook(NULL);
	zassert_not_equal(nfct_model_state(), NFCT_MODEL_SENSE, "the field was not activated");
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	t_expect(NFCT_EVT_FIELD_OFF);
	t_expect(NFCT_EVT_FIELD_ON);
	t_expect(NFCT_EVT_SELECTED);
	zassert_equal(nfct_listen_stop(t_dev), 0);
}

/*
 * The field goes, comes back and the listener is selected again, all before the owner thread
 * waits: the shortcut activated the peripheral without it. The new selection is not dropped
 * with the field loss: the loss, the field and the selection are reported in that order, and
 * the next frame reaches the caller.
 */
ZTEST(nfct, test_selection_kept_after_a_field_loss_seen_late)
{
	uint8_t sel_res = 0xFF;

	if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD)) {
		/* Without the shortcut the owner thread activates: no selection can wait. */
		ztest_test_skip();
	}
	t_selected(&t_id4);
	nfct_model_field(false);
	nfct_model_field(true);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	t_expect(NFCT_EVT_DESELECTED);
	t_expect(NFCT_EVT_FIELD_OFF);
	t_expect(NFCT_EVT_FIELD_ON);
	t_expect(NFCT_EVT_SELECTED);
	t_frame(act_cmd, sizeof(act_cmd));
	zassert_equal(nfct_listen_stop(t_dev), 0);
}

#else /* CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US != 0 */

/* Wait in the driver long enough for the delay and the re-check. */
static void t_settle(void)
{
	zassert_equal(t_wait(K_USEC(3U * CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US)), -EAGAIN);
}

ZTEST(nfct_delay, test_activate_after_the_delay)
{
	uint8_t sel_res = 0xFF;

	nfct_model_activate_delay(CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US);
	t_listen(&t_id4);
	for (int i = 0; i < 2; i++) {
		nfct_model_field(true);
		t_expect(NFCT_EVT_FIELD_ON);
		t_settle();
		zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE, "state %d", nfct_model_state());
		zassert_equal(nfct_model_activations_ignored(), 0U);
		zassert_equal(nfct_model_reader_activate(&sel_res), 0);
		t_expect(NFCT_EVT_SELECTED);
		nfct_model_field(false);
		t_expect(NFCT_EVT_DESELECTED);
		t_expect(NFCT_EVT_FIELD_OFF);
	}
	/* Held over the field loss only when requested per listening, not per field. */
	zassert_equal(nfct_model_clock_on(), !IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD));
}

ZTEST(nfct_delay, test_early_activate_ignored_and_field_recheck)
{
	uint8_t sel_res = 0xFF;

	/* The model wants more than the driver waits: the activation is ignored. */
	nfct_model_activate_delay(5U * CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US);
	t_listen(&t_id4);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	/* Not activated, so the re-check finds no field (8.13.14.55): a field loss. */
	t_expect(NFCT_EVT_FIELD_OFF);
	zassert_true(nfct_model_activations_ignored() >= 1U);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE);
	zassert_equal(nfct_model_reader_activate(&sel_res), -EIO);
	/* The next field, with the model's delay as the driver's. */
	nfct_model_activate_delay(CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US);
	nfct_model_field(false);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	t_settle();
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	t_expect(NFCT_EVT_SELECTED);
}

#endif /* CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US */
