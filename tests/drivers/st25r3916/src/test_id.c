/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.3.3, 4.5
 */

/*
 * Boot and the identity check. Two more nodes have their device init
 * deferred, so that a test can run init once against a chip set up to fail.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "test_common.h"

/* The IC identity register is read with mode byte 40h | 3Fh. DS12484 Table 11; DS13541 Table 12. */
#define IDENTITY_READ (ST25R3916_SPI_REG_READ | ST25R3916_REG_IC_IDENTITY)

TEST_BUS(st25r3916_id, test_both_devices_are_ready_after_boot)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		zassert_true(device_is_ready(test_chips[i]->dev), "%s: not ready",
			     test_chips[i]->name);
		zassert_equal(test_boot[i].violations, 0,
			      "%s: boot caused %u violation(s), last: %s", test_chips[i]->name,
			      test_boot[i].violations, test_boot[i].reason);
	}
}

TEST_BUS(st25r3916_id, test_irq_pins_are_inputs_after_boot)
{
	/* IRQ is a chip output. DS12484 section 4.3.1, Table 9; DS13541 section 4.3.1, Table 10. */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		gpio_flags_t flags = 0;

		zassert_ok(gpio_emul_flags_get(chip->irq.port, chip->irq.pin, &flags));
		zassert_true((flags & GPIO_INPUT) != 0, "%s: pin %u flags %08x", chip->name,
			     chip->irq.pin, flags);
		zassert_true((flags & GPIO_OUTPUT) == 0, "%s: pin %u flags %08x", chip->name,
			     chip->irq.pin, flags);
	}
}

TEST_BUS(st25r3916_id, test_deferred_devices_have_emulators_from_boot)
{
	/* The entries of test_all_chips after test_chips are the deferred nodes. */
	for (size_t i = ARRAY_SIZE(test_chips); i < ARRAY_SIZE(test_all_chips); i++) {
		const struct test_chip *chip = test_all_chips[i];

		zassert_false(device_is_ready(chip->dev), "%s: ready", chip->name);
		/* The emulator was initialised: power-up identity, no violation. */
		zassert_equal(test_boot[i].identity, chip->identity, "%s: identity %02x at boot",
			      chip->name, test_boot[i].identity);
		zassert_not_null(test_boot[i].reason, "%s: emulator not initialised", chip->name);
		zassert_str_equal(test_boot[i].reason, "none");
		zassert_equal(test_boot[i].violations, 0);
		/* The driver did not touch it at boot: still in Power-down. */
		zassert_equal(test_boot[i].frames, 0, "%s: %u frame(s) at boot", chip->name,
			      test_boot[i].frames);
		zassert_equal(test_boot[i].operation_control, 0x00);
	}
}

TEST_BUS(st25r3916_id, test_init_refuses_the_other_chip)
{
	const struct test_chip *chip = &test_chip_b_deferred;

	/* The ST25R3916B node finds a chip that reports the ST25R3916 type code. */
	zassert_ok(st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_IC_IDENTITY,
					  test_chip_a.identity));
	zassert_false(device_is_ready(chip->dev));
	zassert_equal(device_init(chip->dev), -ENODEV);
	zassert_false(device_is_ready(chip->dev), "%s: ready", chip->name);
	TEST_EXPECT_FRAME_HEAD(chip, 0, 2, IDENTITY_READ);
}

TEST_BUS(st25r3916_id, test_init_reports_a_bus_error)
{
	const struct test_chip *chip = &test_chip_a_deferred;

	st25r3916_emul_fail(chip->emul, 0, 1, -EIO);
	zassert_false(device_is_ready(chip->dev));
	zassert_equal(device_init(chip->dev), -EIO);
	zassert_false(device_is_ready(chip->dev), "%s: ready", chip->name);
	test_expect_frames(chip, 0);
}

TEST_BUS(st25r3916_id, test_init_fails_when_the_oscillator_never_starts)
{
	/*
	 * Init brings the chip to Ready mode: in every configuration here,
	 * since these nodes do not have zephyr,pm-device-runtime-auto. The
	 * start-up is reported by I_osc (DS12484 section 4.2.6; DS13541 section
	 * 4.2.5); without it init gives up after the documented timeout.
	 */
	static const struct test_chip *const chips[] = {&test_chip_a_deferred_osc,
							&test_chip_b_deferred_osc};

	for (size_t i = 0; i < ARRAY_SIZE(chips); i++) {
		const struct test_chip *chip = chips[i];
		int64_t start;
		int64_t took;

		st25r3916_emul_set_osc_delay(chip->emul, K_FOREVER);
		zassert_false(device_is_ready(chip->dev));
		start = k_uptime_get();
		zassert_equal(device_init(chip->dev), -EIO, "%s", chip->name);
		took = k_uptime_get() - start;
		zassert_false(device_is_ready(chip->dev), "%s: ready", chip->name);

		zassert_true(took >= test_timeout_ms(ST25R3916_OSC_START_TIMEOUT),
			     "%s: gave up after %lld ms", chip->name, took);
		/* Slack, plus a tick each way for the timeout and the measurement. */
		zassert_true(took <= test_timeout_ms(ST25R3916_OSC_START_TIMEOUT) + 50 +
					     2 * test_tick_ms(),
			     "%s: took %lld ms", chip->name, took);
		/* Back in Power-down with every interrupt masked. */
		test_expect_power_down(chip);
	}
}

TEST_BUS(st25r3916_id, test_identity_register_reads_the_documented_byte)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t val = 0;

		zassert_ok(st25r3916_reg_read(chip->dev, ST25R3916_REG_IC_IDENTITY, &val));
		zassert_equal(val, chip->identity, "%s: identity %02x, want %02x", chip->name, val,
			      chip->identity);
		zassert_equal(FIELD_GET(ST25R3916_FIELD_IC_TYPE, val), chip->ic_type);
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 2, IDENTITY_READ);
	}
}

TEST_BUS(st25r3916_id, test_check_id_passes_with_any_revision)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		for (uint8_t rev = 0; rev <= FIELD_GET(ST25R3916_FIELD_IC_REV, 0xFF); rev++) {
			uint8_t id = FIELD_PREP(ST25R3916_FIELD_IC_TYPE, chip->ic_type) |
				     FIELD_PREP(ST25R3916_FIELD_IC_REV, rev);

			zassert_ok(
				st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_IC_IDENTITY, id));
			zassert_ok(st25r3916_check_id(chip->dev), "%s: identity %02x refused",
				   chip->name, id);
			TEST_EXPECT_FRAME_HEAD(chip, 0, 2, IDENTITY_READ);
		}
	}
}

TEST_BUS(st25r3916_id, test_check_id_refuses_the_other_chip)
{
	zassert_ok(st25r3916_emul_reg_set(test_chip_a.emul, ST25R3916_REG_IC_IDENTITY,
					  test_chip_b.identity));
	zassert_equal(st25r3916_check_id(test_chip_a.dev), -ENODEV);
	TEST_EXPECT_FRAME_HEAD(&test_chip_a, 0, 2, IDENTITY_READ);

	zassert_ok(st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_IC_IDENTITY,
					  test_chip_a.identity));
	zassert_equal(st25r3916_check_id(test_chip_b.dev), -ENODEV);
	TEST_EXPECT_FRAME_HEAD(&test_chip_b, 0, 2, IDENTITY_READ);
}

TEST_BUS(st25r3916_id, test_check_id_refuses_an_empty_or_floating_bus)
{
	/* All zeros or all ones on MISO is no chip at all. */
	static const uint8_t ids[] = {0x00, 0xFF};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		for (size_t j = 0; j < ARRAY_SIZE(ids); j++) {
			zassert_ok(st25r3916_emul_reg_set(test_chips[i]->emul,
							  ST25R3916_REG_IC_IDENTITY, ids[j]));
			zassert_equal(st25r3916_check_id(test_chips[i]->dev), -ENODEV,
				      "%s: identity %02x accepted", test_chips[i]->name, ids[j]);
		}
	}
}

TEST_BUS(st25r3916_id, test_check_id_reports_a_bus_error)
{
	static const int errs[] = {-EIO, -ETIMEDOUT, -EINVAL};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		for (size_t j = 0; j < ARRAY_SIZE(errs); j++) {
			st25r3916_emul_fail(test_chips[i]->emul, 0, 1, errs[j]);
			zassert_equal(st25r3916_check_id(test_chips[i]->dev), -EIO,
				      "%s: bus error %d", test_chips[i]->name, errs[j]);
		}
		test_expect_frames(test_chips[i], 0);
	}
}

ZTEST_SUITE(st25r3916_id, NULL, test_setup, test_before, test_after, NULL);
