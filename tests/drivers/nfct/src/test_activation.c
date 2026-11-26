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
