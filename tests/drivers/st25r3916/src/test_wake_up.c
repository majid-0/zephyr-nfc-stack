/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 sections 4.2.5 (Wake-up mode), 4.2.6, Tables 21, 64, 103 to 105 and
 *          109; DS13541 Rev 11 section 4.2.4, Tables 22, 64, 103, 105 and 115
 */

/*
 * st25r3916_wake_up_wait(), from the chip header's contract: the wake-up
 * registers written before Wake-up mode is entered, wu alone in Operation
 * control while it waits, a change near the antenna (the emulator's
 * st25r3916_emul_wake_up_change()) ending the wait with 0, a timeout with
 * -EAGAIN, the holder's abort with -ECANCELED, and Ready mode again after
 * each, through Power-down and a resume's bring-up, with the field off.
 */

#include <errno.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>
#include "st25r3916_irq.h"
#include "st25r3916_reg.h"
#include "test_common.h"

/* When the change or the abort comes, and the bound rf.h gives a blocked call after an abort. */
#define LATER_MS       20
#define ABORT_BOUND_MS 30

static int user;

static void ready(const struct test_chip *chip)
{
	st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
	st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
	st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON));
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME));
	zassert_ok(st25r3916_nfca_setup(chip->dev));
	zassert_ok(st25r3916_take(chip->dev, &user));
}

/* Ready mode as a resume leaves it, field off: what the header promises after. */
static void expect_after(const struct test_chip *chip)
{
	zassert_false(st25r3916_emul_wake_up_active(chip->emul), "still in Wake-up mode");
	test_expect_ready(chip, 0x90, 0x03);
	zassert_false(st25r3916_emul_field_is_on(chip->emul));
}

/* The wake-up registers as the header gives them: Tables 103, 105 and 109. */
static void expect_configuration(const struct test_chip *chip)
{
	zassert_equal(test_emul_reg(chip, ST25R3916_REG_WAKE_UP_TIMER_CONTROL),
		      ST25R3916_BIT_WAM | ST25R3916_BIT_WPH, "100 ms, amplitude and phase");
	zassert_equal(test_emul_reg(chip, ST25R3916_REG_AMPLITUDE_MEASUREMENT_CONFIGURATION),
		      FIELD_PREP(ST25R3916_FIELD_AM_D, ST25R3916_WAKE_UP_DELTA) |
			      ST25R3916_BIT_AM_AE);
	zassert_equal(test_emul_reg(chip, ST25R3916_REG_PHASE_MEASUREMENT_CONFIGURATION),
		      FIELD_PREP(ST25R3916_FIELD_PM_D, ST25R3916_WAKE_UP_DELTA) |
			      ST25R3916_BIT_PM_AE);
}

TEST_BUS(st25r3916_wake_up, test_change_ends_the_wait)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t entries;

		ready(chip);
		entries = st25r3916_emul_wake_up_entries(chip->emul);
		/* A change before the call is seen by the first measurement. */
		st25r3916_emul_wake_up_change(chip->emul);
		zassert_ok(st25r3916_wake_up_wait(chip->dev, K_MSEC(200)), "%s", chip->name);
		zassert_equal(st25r3916_emul_wake_up_entries(chip->emul), entries + 1U,
			      "Wake-up mode entered once");
		expect_configuration(chip);
		expect_after(chip);
		/* Frames work again once NFC-A is set up. */
		zassert_ok(st25r3916_nfca_setup(chip->dev));
		zassert_ok(st25r3916_field_on(chip->dev));
		zassert_ok(st25r3916_field_off(chip->dev));
	}
}

TEST_BUS(st25r3916_wake_up, test_nothing_is_eagain)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		int64_t t0;

		ready(chip);
		t0 = k_uptime_get();
		zassert_equal(st25r3916_wake_up_wait(chip->dev, K_MSEC(50)), -EAGAIN);
		zassert_true(k_uptime_get() - t0 >= 50, "returned before the timeout");
		expect_after(chip);
	}
}

static const struct test_chip *later_chip;
static K_SEM_DEFINE(later_done, 0, 1);

static void later_change(struct k_work *w)
{
	ARG_UNUSED(w);
	zassert_true(st25r3916_emul_wake_up_active(later_chip->emul), "not in Wake-up mode");
	st25r3916_emul_wake_up_change(later_chip->emul);
	k_sem_give(&later_done);
}

static void later_abort(struct k_work *w)
{
	ARG_UNUSED(w);
	st25r3916_abort(later_chip->dev, &user);
	k_sem_give(&later_done);
}

static K_WORK_DELAYABLE_DEFINE(change_work, later_change);
static K_WORK_DELAYABLE_DEFINE(abort_work, later_abort);

/* A change while the chip waits in Wake-up mode raises its interrupt and ends the wait. */
TEST_BUS(st25r3916_wake_up, test_change_during_the_wait)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		later_chip = chip;
		k_sem_reset(&later_done);
		(void)k_work_schedule(&change_work, K_MSEC(LATER_MS));
		zassert_ok(st25r3916_wake_up_wait(chip->dev, K_FOREVER));
		zassert_ok(k_sem_take(&later_done, K_SECONDS(1)));
		expect_after(chip);
	}
}

/* The holder's abort ends a wait with no timeout within the bound, Ready mode again. */
TEST_BUS(st25r3916_wake_up, test_abort_ends_the_wait)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		int64_t t0;

		ready(chip);
		later_chip = chip;
		k_sem_reset(&later_done);
		t0 = k_uptime_get();
		(void)k_work_schedule(&abort_work, K_MSEC(LATER_MS));
		zassert_equal(st25r3916_wake_up_wait(chip->dev, K_FOREVER), -ECANCELED);
		zassert_true(k_uptime_get() - t0 <= LATER_MS + ABORT_BOUND_MS, "%lld ms",
			     k_uptime_get() - t0);
		zassert_ok(k_sem_take(&later_done, K_SECONDS(1)));
		/* Aborted: left in Power-down, quiet, the bring-up owed (st25r3916.h). */
		zassert_false(st25r3916_emul_wake_up_active(chip->emul), "still in Wake-up mode");
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL), 0U);
		zassert_false(st25r3916_emul_field_is_on(chip->emul));
		zassert_ok(st25r3916_wake_up_finish(chip->dev));
		expect_after(chip);
		/* Nothing owed now: does nothing. */
		zassert_ok(st25r3916_wake_up_finish(chip->dev));
		expect_after(chip);
		/* The mark stays: the next wait is cut at once, until it is cleared. */
		zassert_equal(st25r3916_wake_up_wait(chip->dev, K_MSEC(50)), -ECANCELED);
		st25r3916_abort_clear(chip->dev, &user);
		zassert_equal(st25r3916_wake_up_wait(chip->dev, K_MSEC(10)), -EAGAIN);
	}
}

/* A bus error before Wake-up mode is entered: -EIO, the chip still in Ready mode. */
TEST_BUS(st25r3916_wake_up, test_bus_error_is_eio)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		st25r3916_emul_fail(chip->emul, 0U, 1U, -EIO);
		zassert_equal(st25r3916_wake_up_wait(chip->dev, K_MSEC(10)), -EIO);
		zassert_false(st25r3916_emul_wake_up_active(chip->emul));
		test_expect_ready_mode(chip);
	}
}

static void wake_up_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_give(test_chips[i]->dev, &user);
	}
	(void)k_work_cancel_delayable(&change_work);
	(void)k_work_cancel_delayable(&abort_work);
	test_after(fixture);
}

ZTEST_SUITE(st25r3916_wake_up, NULL, test_setup, test_before, wake_up_after, NULL);
