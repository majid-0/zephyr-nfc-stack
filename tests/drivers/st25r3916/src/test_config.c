/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.4, 4.5
 */

/*
 * What boot leaves, and the device PM framework, in each of the three build
 * configurations of testcase.yaml. Device init ends with
 * pm_device_driver_init(): without CONFIG_PM_DEVICE it runs TURN_ON then
 * RESUME; with it and no runtime PM the device also ends ACTIVE; with
 * CONFIG_PM_DEVICE_RUNTIME and zephyr,pm-device-runtime-auto on the node it
 * stays SUSPENDED until a runtime reference is taken. Only the suite of the
 * configuration being built is compiled, so no test is skipped.
 */

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include "test_common.h"

/* Defaults of the emulator after a reset: what boot's adjustment and calibration give. */
#define BOOT_REGULATOR_DISPLAY 0x90
#define BOOT_RC_READOUT        0x03

static void expect_boot_common(size_t i)
{
	const struct test_chip *chip = test_chips[i];
	const struct test_boot_state *b = &test_boot[i];

	zassert_true(device_is_ready(chip->dev), "%s: not ready", chip->name);
	zassert_equal(b->violations, 0, "%s: boot caused %u violation(s), last: %s", chip->name,
		      b->violations, b->reason);
	zassert_equal(b->identity, chip->identity);
	/* The bits TURN_ON sets, per the contract of st25r3916_pm_action(). */
	test_expect_io_configuration(chip, b->io_configuration_1, b->io_configuration_2);
	zassert_false(b->cmd_running, "%s", chip->name);
	if (!test_chip_is_b(chip)) {
		zassert_true(b->power_on_test_write_done, "%s", chip->name);
	}
}

/* The masks recorded at boot, as an interrupt word of the enabled interrupts. */
static uint32_t boot_enabled_irqs(size_t i)
{
	uint32_t masked = 0;

	for (unsigned int r = 0; r < 4; r++) {
		masked |= (uint32_t)test_boot[i].masks[r] << (8 * r);
	}

	return ~masked;
}

static __maybe_unused void expect_boot_ready(size_t i)
{
	const struct test_chip *chip = test_chips[i];
	const struct test_boot_state *b = &test_boot[i];

	expect_boot_common(i);
	zassert_equal(b->operation_control, ST25R3916_BIT_EN, "%s: operation control %02x",
		      chip->name, b->operation_control);
	zassert_true((b->auxiliary_display & ST25R3916_BIT_OSC_OK) != 0, "%s", chip->name);
	/* RESUME enables these two only: the contract of st25r3916_pm_action(). */
	zassert_equal(boot_enabled_irqs(i) & test_all_irqs(chip), TEST_READY_IRQS,
		      "%s: masks %02x %02x %02x %02x", chip->name, b->masks[0], b->masks[1],
		      b->masks[2], b->masks[3]);
	zassert_true(b->adjust_regulators_seen, "%s", chip->name);
	zassert_equal(b->regulator_display, BOOT_REGULATOR_DISPLAY, "%s", chip->name);
	zassert_equal(b->rc_calibration_seen, test_chip_is_b(chip), "%s", chip->name);
	if (test_chip_is_b(chip)) {
		zassert_equal(FIELD_GET(ST25R3916_FIELD_RC_CAL_RO, b->aws_time_6), BOOT_RC_READOUT);
	}
}

static __maybe_unused void expect_boot_power_down(size_t i)
{
	const struct test_chip *chip = test_chips[i];
	const struct test_boot_state *b = &test_boot[i];

	expect_boot_common(i);
	zassert_equal(b->operation_control, 0x00, "%s: operation control %02x", chip->name,
		      b->operation_control);
	zassert_true((b->auxiliary_display & ST25R3916_BIT_OSC_OK) == 0, "%s", chip->name);
	zassert_equal(boot_enabled_irqs(i) & test_all_irqs(chip), 0,
		      "%s: masks %02x %02x %02x %02x", chip->name, b->masks[0], b->masks[1],
		      b->masks[2], b->masks[3]);
	zassert_false(b->adjust_regulators_seen, "%s", chip->name);
	zassert_false(b->rc_calibration_seen, "%s", chip->name);
}

#if !defined(CONFIG_PM_DEVICE)

TEST_BUS(st25r3916_config_no_pm, test_boot_leaves_both_chips_in_ready)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		expect_boot_ready(i);
	}
}

ZTEST_SUITE(st25r3916_config_no_pm, NULL, test_setup, test_before, test_after, NULL);

#else /* CONFIG_PM_DEVICE */

/* After the before-hook's reset: the chip powered up again and brought to Ready directly. */
static __maybe_unused void bring_up(const struct test_chip *chip)
{
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON), "%s", chip->name);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s", chip->name);
	test_expect_ready(chip, BOOT_REGULATOR_DISPLAY, BOOT_RC_READOUT);
}

static void expect_state(const struct test_chip *chip, enum pm_device_state want)
{
	enum pm_device_state state;

	zassert_ok(pm_device_state_get(chip->dev, &state));
	zassert_equal(state, want, "%s: state %s, want %s", chip->name, pm_device_state_str(state),
		      pm_device_state_str(want));
}

#if !defined(CONFIG_PM_DEVICE_RUNTIME)

TEST_BUS(st25r3916_config_pm_device, test_boot_leaves_both_devices_active_and_ready)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		expect_boot_ready(i);
		expect_state(test_chips[i], PM_DEVICE_STATE_ACTIVE);
	}
}

TEST_BUS(st25r3916_config_pm_device, test_suspend_and_resume_through_the_framework)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		bring_up(chip);
		expect_state(chip, PM_DEVICE_STATE_ACTIVE);

		zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_SUSPEND), "%s",
			   chip->name);
		expect_state(chip, PM_DEVICE_STATE_SUSPENDED);
		test_expect_power_down(chip);

		st25r3916_emul_set_adjust_regulators(chip->emul, K_MSEC(2), 0xA0);
		zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		expect_state(chip, PM_DEVICE_STATE_ACTIVE);
		test_expect_ready(chip, 0xA0, BOOT_RC_READOUT);
	}
}

/* Frames one successful SUSPEND sends, measured, then the device is ACTIVE again. */
static uint32_t suspend_frames(const struct test_chip *chip)
{
	uint32_t base = st25r3916_emul_frame_count(chip->emul);
	uint32_t steps;

	zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_SUSPEND), "%s", chip->name);
	steps = st25r3916_emul_frame_count(chip->emul) - base;
	zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_RESUME), "%s", chip->name);
	zassert_true(steps > 0, "%s", chip->name);

	return steps;
}

TEST_BUS(st25r3916_config_pm_device, test_failed_suspend_leaves_the_device_active)
{
	/*
	 * The contract of st25r3916_pm_action(): a SUSPEND that fails leaves
	 * the chip in Ready mode, so the framework's ACTIVE state stays true,
	 * and a later SUSPEND works.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t steps;

		bring_up(chip);
		expect_state(chip, PM_DEVICE_STATE_ACTIVE);
		steps = suspend_frames(chip);

		for (uint32_t k = 0; k < steps; k++) {
			st25r3916_emul_fail(chip->emul, k, 1, -EIO);
			zassert_equal(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_SUSPEND),
				      -EIO, "%s: bus error at frame %u of %u", chip->name, k,
				      steps);
			st25r3916_emul_fail(chip->emul, 0, 0, 0);
			expect_state(chip, PM_DEVICE_STATE_ACTIVE);
			test_expect_ready_mode(chip);

			zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_SUSPEND),
				   "%s: SUSPEND after a failed one, frame %u", chip->name, k);
			expect_state(chip, PM_DEVICE_STATE_SUSPENDED);
			test_expect_power_down(chip);
			zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
				   chip->name);
			expect_state(chip, PM_DEVICE_STATE_ACTIVE);
		}
	}
}

ZTEST_SUITE(st25r3916_config_pm_device, NULL, test_setup, test_before, test_after, NULL);

#else /* CONFIG_PM_DEVICE_RUNTIME */

BUILD_ASSERT(DT_PROP(DT_NODELABEL(st25r3916), zephyr_pm_device_runtime_auto) &&
		     DT_PROP(DT_NODELABEL(st25r3916b), zephyr_pm_device_runtime_auto),
	     "this scenario needs pm_runtime.overlay");

TEST_BUS(st25r3916_config_pm_runtime, test_boot_leaves_both_devices_suspended_in_power_down)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		expect_boot_power_down(i);
		zassert_true(pm_device_runtime_is_enabled(chip->dev), "%s", chip->name);
		expect_state(chip, PM_DEVICE_STATE_SUSPENDED);
		zassert_equal(pm_device_runtime_usage(chip->dev), 0);
	}
}

TEST_BUS(st25r3916_config_pm_runtime, test_runtime_reference_brings_the_chip_up_and_down)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		/* The reset in the before-hook powered the chip up again. */
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON));
		test_expect_turned_on(chip);
		st25r3916_emul_set_adjust_regulators(chip->emul, K_MSEC(2), 0xB0);

		zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
		expect_state(chip, PM_DEVICE_STATE_ACTIVE);
		test_expect_ready(chip, 0xB0, BOOT_RC_READOUT);

		zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
		expect_state(chip, PM_DEVICE_STATE_SUSPENDED);
		test_expect_power_down(chip);

		/* And up again. */
		zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
		test_expect_ready(chip, 0xB0, BOOT_RC_READOUT);
		zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
		test_expect_power_down(chip);
		zassert_equal(pm_device_runtime_usage(chip->dev), 0);
	}
}

TEST_BUS(st25r3916_config_pm_runtime, test_failed_runtime_put_keeps_the_device_active)
{
	/*
	 * A failed SUSPEND leaves the chip in Ready mode (contract of
	 * st25r3916_pm_action()); runtime PM then keeps the device ACTIVE with
	 * its reference, and a later put works.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		uint32_t steps;

		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON));
		zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
		steps = st25r3916_emul_frame_count(chip->emul) - base;
		zassert_true(steps > 0, "%s", chip->name);
		zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);

		for (uint32_t k = 0; k < steps; k++) {
			st25r3916_emul_fail(chip->emul, k, 1, -EIO);
			zassert_equal(pm_device_runtime_put(chip->dev), -EIO,
				      "%s: bus error at frame %u of %u", chip->name, k, steps);
			st25r3916_emul_fail(chip->emul, 0, 0, 0);
			expect_state(chip, PM_DEVICE_STATE_ACTIVE);
			zassert_equal(pm_device_runtime_usage(chip->dev), 1, "%s", chip->name);
			test_expect_ready_mode(chip);

			zassert_ok(pm_device_runtime_put(chip->dev), "%s: frame %u", chip->name, k);
			expect_state(chip, PM_DEVICE_STATE_SUSPENDED);
			test_expect_power_down(chip);
			zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
		}

		zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
		zassert_equal(pm_device_runtime_usage(chip->dev), 0);
	}
}

TEST_BUS(st25r3916_config_pm_runtime, test_failed_runtime_get_leaves_the_device_suspended)
{
	/*
	 * A RESUME that fails puts the chip back in Power-down with every
	 * interrupt masked (contract of st25r3916_pm_action()); runtime PM
	 * returns the error and the device stays SUSPENDED without a reference.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON));
		st25r3916_emul_set_osc_delay(chip->emul, K_FOREVER);
		zassert_equal(pm_device_runtime_get(chip->dev), -EIO, "%s", chip->name);
		expect_state(chip, PM_DEVICE_STATE_SUSPENDED);
		zassert_equal(pm_device_runtime_usage(chip->dev), 0, "%s", chip->name);
		test_expect_power_down(chip);

		/* With an oscillator that starts, the next reference works. */
		st25r3916_emul_set_osc_delay(chip->emul, K_MSEC(1));
		zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
		test_expect_ready(chip, BOOT_REGULATOR_DISPLAY, BOOT_RC_READOUT);
		zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
		expect_state(chip, PM_DEVICE_STATE_SUSPENDED);
	}
}

ZTEST_SUITE(st25r3916_config_pm_runtime, NULL, test_setup, test_before, test_after, NULL);

#endif /* CONFIG_PM_DEVICE_RUNTIME */
#endif /* CONFIG_PM_DEVICE */
