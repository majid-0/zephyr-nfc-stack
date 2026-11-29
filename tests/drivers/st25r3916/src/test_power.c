/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.3.3, 4.4, 4.5
 */

/*
 * Device power management through st25r3916_pm_action(), as its comment in
 * st25r3916_priv.h specifies, on both chips. The PM framework is not used
 * here, so these run the same in every build configuration.
 *
 * What the documents require, and the emulator checks as a violation: the
 * power-on test write on the ST25R3916 after power-up and Set default and
 * before en (DS12484 section 4.1); FIFO, passive target memory and the
 * commands that need en only with a stable oscillator (section 4.3.3 of
 * both); Adjust regulators only after reg_s was toggled and with reg_s 0
 * (section 4.4.10 of both); no frame while a command that reports its end
 * runs (section 4.3.3). The tests check the rest: the order the contract
 * gives, and the state each action leaves.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "test_common.h"

/* Frames of one action, oldest first, as far as the test needs them. */
struct seen_frame {
	int len;
	int osc_stable;
	uint8_t bytes[2 + ST25R3916_REG_COUNT];
};

#define MAX_FRAMES ST25R3916_EMUL_FRAME_LOG_DEPTH

static struct seen_frame frames[MAX_FRAMES];

/* Some time comfortably above what the actions take when nothing fails. */
#define SLACK_MS 50

/* SLACK_MS, plus one tick of granularity each way for the timeouts and the measurement. */
static int64_t slack_ms(void)
{
	return SLACK_MS + 2 * test_tick_ms();
}

static size_t collect(const struct test_chip *chip, uint32_t base)
{
	uint32_t n = st25r3916_emul_frame_count(chip->emul) - base;

	zassert_true(n <= MAX_FRAMES, "%s: %u frames, more than the log keeps", chip->name, n);
	for (uint32_t k = 0; k < n; k++) {
		size_t back = n - 1 - k;

		memset(&frames[k], 0, sizeof(frames[k]));
		frames[k].len = st25r3916_emul_frame_get(chip->emul, back, frames[k].bytes,
							 sizeof(frames[k].bytes));
		frames[k].osc_stable = st25r3916_emul_frame_osc_stable(chip->emul, back);
	}

	return n;
}

/*
 * The value a frame writes to a register, if it is a register write (with
 * the space-B prefix for a space B register) whose burst covers it. DS12484
 * Table 11 and section 4.3.3; DS13541 Table 12 and section 4.3.3.
 */
static bool frame_writes(const struct seen_frame *f, uint16_t reg, uint8_t *val)
{
	size_t pos = 0;
	bool space_b = false;
	unsigned int start;
	unsigned int addr = reg & ST25R3916_SPI_ADDR_MASK;
	size_t count;

	if (f->len < 2) {
		return false;
	}
	if (f->bytes[0] == ST25R3916_CMD_REGISTER_SPACE_B_ACCESS) {
		space_b = true;
		pos = 1;
	}
	if ((f->bytes[pos] & GENMASK(7, 6)) != ST25R3916_SPI_REG_WRITE ||
	    space_b != ((reg & ST25R3916_RS_B) != 0)) {
		return false;
	}
	start = f->bytes[pos] & ST25R3916_SPI_ADDR_MASK;
	count = f->len - pos - 1;
	if (addr < start || addr >= start + count || pos + 1 + (addr - start) >= sizeof(f->bytes)) {
		return false;
	}
	*val = f->bytes[pos + 1 + (addr - start)];

	return true;
}

static bool frame_is_cmd(const struct seen_frame *f, uint8_t cmd)
{
	return f->len == 1 && f->bytes[0] == cmd;
}

static void turn_on(const struct test_chip *chip)
{
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON), "%s: TURN_ON",
		   chip->name);
}

static bool frame_is_reg_read(const struct seen_frame *f)
{
	size_t pos = (f->len > 0 && f->bytes[0] == ST25R3916_CMD_REGISTER_SPACE_B_ACCESS) ? 1 : 0;

	return f->len >= 2 && (f->bytes[pos] & GENMASK(7, 6)) == ST25R3916_SPI_REG_READ;
}

/*
 * Checks what the documents and the contract require of the frames since
 * @p base, which starts with the chip in Power-down (en 0), up to the end of
 * a successful RESUME:
 *
 * - Every write of IO configuration 2 keeps the node's supply mode, and with
 *   @p supply_in_window one comes before en: the supply mode must be right
 *   before en starts the regulators (DS12484 4.2.11; DS13541 4.2.10).
 * - Exactly one Adjust regulators, after en and in a frame that started with
 *   the oscillator stable (the command needs en: DS12484 Table 13, DS13541
 *   Table 14; section 4.3.3), with reg_s 0 and after reg_s was written 1
 *   then 0 since the window began (section 4.4.10). The emulator counts each
 *   of these as a violation too.
 * - Both writes of that toggle are made while en is 0: the contract of
 *   st25r3916_pm_action() ("while the regulators are still off").
 * - On the ST25R3916B one Trigger RC calibration with the oscillator stable
 *   (DS13541 4.1, 4.4.15); on the ST25R3916 none, as it does not have the
 *   command (DS12484 Table 13).
 *
 * No frame between a long command and its interrupt (section 4.3.3) is a
 * violation in the emulator, which TEST_BUS() checks. Nothing else about the
 * order is required, so nothing else is checked.
 */
static void expect_resume_order(const struct test_chip *chip, uint32_t base, bool supply_in_window)
{
	size_t n = collect(chip, base);
	bool en = false;
	bool supply_before_en = false;
	int en_at = -1;
	int adjust_at = -1;
	int rc_at = -1;
	int set_at = -1;
	int clear_at = -1;
	bool toggle_while_en = false;
	bool reg_s = false;
	uint8_t val;

	for (size_t k = 0; k < n; k++) {
		const struct seen_frame *f = &frames[k];

		if (frame_writes(f, ST25R3916_REG_OPERATION_CONTROL, &val)) {
			en = (val & ST25R3916_BIT_EN) != 0;
			if (en && en_at < 0) {
				en_at = k;
			}
		}
		if (frame_writes(f, ST25R3916_REG_IO_CONFIGURATION_2, &val)) {
			zassert_equal(val & ST25R3916_BIT_SUP3V,
				      test_io_configuration_2(chip) & ST25R3916_BIT_SUP3V,
				      "%s: frame %zu writes IO configuration 2 = %02x", chip->name,
				      k, val);
			if (en_at < 0) {
				supply_before_en = true;
			}
		}
		if (frame_writes(f, ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL, &val)) {
			reg_s = (val & ST25R3916_BIT_REG_S) != 0;
			if (reg_s) {
				set_at = k;
				clear_at = -1;
				toggle_while_en = en;
			} else if (set_at >= 0 && clear_at < 0) {
				clear_at = k;
				toggle_while_en = toggle_while_en || en;
			}
		}
		if (frame_is_cmd(f, ST25R3916_CMD_ADJUST_REGULATORS)) {
			zassert_equal(adjust_at, -1, "%s: Adjust regulators sent twice",
				      chip->name);
			adjust_at = k;
			zassert_true(en, "%s: Adjust regulators with en 0", chip->name);
			zassert_equal(f->osc_stable, 1,
				      "%s: Adjust regulators before the oscillator is stable",
				      chip->name);
			zassert_false(reg_s, "%s: Adjust regulators with reg_s 1", chip->name);
			zassert_true(set_at >= 0 && clear_at > set_at,
				     "%s: no reg_s toggle 1 then 0 before Adjust regulators",
				     chip->name);
			zassert_false(toggle_while_en,
				      "%s: reg_s toggled while en was 1 (frames %d, %d)",
				      chip->name, set_at, clear_at);
		}
		if (frame_is_cmd(f, ST25R3916_CMD_TRIGGER_RC_CALIBRATION)) {
			zassert_equal(rc_at, -1, "%s: Trigger RC calibration sent twice",
				      chip->name);
			rc_at = k;
			zassert_equal(f->osc_stable, 1,
				      "%s: RC calibration before the oscillator is stable",
				      chip->name);
		}
	}

	zassert_true(en_at >= 0, "%s: en never set", chip->name);
	zassert_true(adjust_at > en_at, "%s: no Adjust regulators after en", chip->name);
	if (supply_in_window) {
		zassert_true(supply_before_en, "%s: supply mode not written before en", chip->name);
	}
	if (test_chip_is_b(chip)) {
		zassert_true(rc_at > en_at, "%s: no Trigger RC calibration", chip->name);
	} else {
		zassert_equal(rc_at, -1, "%s: Trigger RC calibration sent", chip->name);
	}
}

/* TURN_ON. */

TEST_BUS(st25r3916_power, test_turn_on_leaves_power_down_set_up_from_devicetree)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		turn_on(chip);
		test_expect_turned_on(chip);
		/* Set default was sent: the registers start from known values. */
		zassert_true(test_cmd_logged(chip, ST25R3916_CMD_SET_DEFAULT), "%s", chip->name);
	}
}

/*
 * The RF settings the node declares (st,receiver-configuration,
 * st,tx-driver, st,field-detector-thresholds) are read after Set default and
 * written only where they differ; a node that declares none gets no extra
 * frame and keeps the reset values (finding 15). In the overlay the ST25R3916B
 * declares its Receiver configuration reset values, a TX driver and field
 * detector thresholds that differ; the ST25R3916 declares nothing.
 */
TEST_BUS(st25r3916_power, test_turn_on_applies_the_declared_rf_settings)
{
	static const uint16_t regs[] = {
		ST25R3916_REG_RECEIVER_CONFIGURATION_1,
		ST25R3916_REG_RECEIVER_CONFIGURATION_2,
		ST25R3916_REG_RECEIVER_CONFIGURATION_3,
		ST25R3916_REG_RECEIVER_CONFIGURATION_4,
		ST25R3916_REG_TX_DRIVER,
		ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_ACTIVATION_THRESHOLD,
		ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_DEACTIVATION_THRESHOLD,
	};
	static const uint8_t declared_b[] = {0x08, 0x2D, 0xD8, 0x00, 0x72, 0x13, 0x02};
	static const bool written_b[] = {false, false, false, false, true, true, true};
	static const uint8_t reset_a[] = {0x00, 0x2C, 0xD8, 0x00, 0x70, 0x33, 0x33};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		bool is_b = chip->ic_type == ST25R3916_IC_TYPE_ST25R3916B;
		uint32_t base = st25r3916_emul_frame_count(chip->emul);
		size_t n;

		turn_on(chip);
		n = collect(chip, base);
		for (size_t r = 0; r < ARRAY_SIZE(regs); r++) {
			uint8_t val = 0U;
			bool wrote = false;

			zassert_ok(st25r3916_emul_reg_get(chip->emul, regs[r], &val));
			zassert_equal(val, is_b ? declared_b[r] : reset_a[r], "%s: %02xh is %02xh",
				      chip->name, regs[r], val);
			for (size_t k = 0; k < n; k++) {
				uint8_t w;

				wrote = wrote || frame_writes(&frames[k], regs[r], &w);
			}
			zassert_equal(wrote, is_b && written_b[r], "%s: %02xh written %d",
				      chip->name, regs[r], wrote);
		}
	}

	/* They last: through a resume, the reader and listen set-ups, a suspend and resume. */
	zassert_ok(st25r3916_pm_action(test_chip_b.dev, PM_DEVICE_ACTION_RESUME));
	zassert_ok(st25r3916_nfca_setup(test_chip_b.dev));
	zassert_ok(st25r3916_poll_setup(test_chip_b.dev, ST25R3916_POLL_B));
	zassert_ok(st25r3916_poll_setup(test_chip_b.dev, ST25R3916_POLL_F212));
	zassert_ok(st25r3916_poll_setup(test_chip_b.dev, ST25R3916_POLL_V));
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
	zassert_ok(st25r3916_listen_setup_a(test_chip_b.dev));
	zassert_ok(st25r3916_listen_off(test_chip_b.dev));
#endif
	zassert_ok(st25r3916_pm_action(test_chip_b.dev, PM_DEVICE_ACTION_SUSPEND));
	zassert_ok(st25r3916_pm_action(test_chip_b.dev, PM_DEVICE_ACTION_RESUME));
	for (size_t r = 0; r < ARRAY_SIZE(regs); r++) {
		uint8_t val = 0U;

		zassert_ok(st25r3916_emul_reg_get(test_chip_b.emul, regs[r], &val));
		zassert_equal(val, declared_b[r], "%02xh is %02xh after the set-ups", regs[r], val);
	}
}

TEST_BUS(st25r3916_power, test_turn_on_stops_a_running_chip)
{
	/*
	 * Whether Set default clears Operation control is not certain (DS12484
	 * Table 21 footnote 1 against section 4.4.1); the emulator keeps it, so
	 * only an explicit write of 0 stops the chip here.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		test_enable_oscillator(chip);
		zassert_ok(
			st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_IO_CONFIGURATION_1, 0x30));
		st25r3916_emul_irq_raise(chip->emul,
					 ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE) |
						 ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_A));
		zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 1);

		turn_on(chip);
		test_expect_turned_on(chip);
	}
}

TEST_BUS(st25r3916_power, test_turn_on_reports_a_bus_error_at_each_step)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t steps;

		turn_on(chip);
		steps = st25r3916_emul_frame_count(chip->emul);
		zassert_true(steps > 0);

		for (uint32_t k = 0; k < steps; k++) {
			st25r3916_emul_reset(chip->emul);
			st25r3916_emul_fail(chip->emul, k, 1, -EIO);
			zassert_equal(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON),
				      -EIO, "%s: bus error at frame %u of %u", chip->name, k,
				      steps);
		}
		st25r3916_emul_fail(chip->emul, 0, 0, 0);
	}
}

/* RESUME. */

TEST_BUS(st25r3916_power, test_resume_brings_the_chip_to_ready)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		int64_t start;

		/* TURN_ON is in the window: it writes the supply mode that must precede en. */
		base = st25r3916_emul_frame_count(chip->emul);
		turn_on(chip);
		/* A start-up long enough to show that RESUME waits for it. */
		st25r3916_emul_set_osc_delay(chip->emul, K_MSEC(20));
		st25r3916_emul_set_adjust_regulators(chip->emul, K_MSEC(4), 0xB0);
		st25r3916_emul_set_rc_calibration(chip->emul, K_MSEC(3), 0x06);

		start = k_uptime_get();
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		/* The contract: RESUME "sets en and waits for the oscillator". */
		zassert_true(k_uptime_get() - start >= 20, "%s: did not wait", chip->name);

		test_expect_ready(chip, 0xB0, 0x06);
		expect_resume_order(chip, base, true);
		/* TURN_ON's set-up from devicetree is still there. */
		test_expect_io_configuration(chip,
					     test_emul_reg(chip, ST25R3916_REG_IO_CONFIGURATION_1),
					     test_emul_reg(chip, ST25R3916_REG_IO_CONFIGURATION_2));
	}
}

TEST_BUS(st25r3916_power, test_resume_with_quick_commands)
{
	/* Commands that end as their frame ends: the interrupts are pending at once. */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		turn_on(chip);
		st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
		st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0xC0);
		st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x01);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		test_expect_ready(chip, 0xC0, 0x01);
	}
}

TEST_BUS(st25r3916_power, test_resume_forgets_older_interrupts)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;

		turn_on(chip);

		/*
		 * The driver collected an oscillator-stable and a command-finished
		 * interrupt before, and the chip holds them again, masked. Taking
		 * any of them for the new ones would send Adjust regulators before
		 * the oscillator is stable, or a frame while a command runs.
		 */
		zassert_ok(st25r3916_irq_set_enabled(chip->dev,
						     ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE)));
		st25r3916_emul_irq_raise(chip->emul,
					 ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE) | TEST_READY_IRQS);
		zassert_ok(st25r3916_irq_wait(chip->dev, ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE),
					      K_MSEC(100), &seen));
		zassert_ok(st25r3916_irq_set_enabled(chip->dev, 0));
		st25r3916_emul_irq_raise(chip->emul, TEST_READY_IRQS);

		st25r3916_emul_set_osc_delay(chip->emul, K_MSEC(10));
		st25r3916_emul_set_adjust_regulators(chip->emul, K_MSEC(4), 0xD0);
		st25r3916_emul_set_rc_calibration(chip->emul, K_MSEC(4), 0x02);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		test_expect_ready(chip, 0xD0, 0x02);
	}
}

/* SUSPEND, and RESUME again. */

TEST_BUS(st25r3916_power, test_suspend_goes_to_power_down_and_resume_works_again)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;

		turn_on(chip);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME));
		test_expect_ready(chip, 0x90, 0x03);

		/* A masked interrupt is pending; SUSPEND clears it. */
		st25r3916_emul_irq_raise(chip->emul, ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_CRC));
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND), "%s",
			   chip->name);
		/* The contract: Operation control is written to 0 in the last frame. */
		TEST_EXPECT_FRAME(chip, 0,
				  ST25R3916_SPI_REG_WRITE | ST25R3916_REG_OPERATION_CONTROL, 0x00);
		test_expect_power_down(chip);
		for (unsigned int r = 0; r < 4; r++) {
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT + r), 0,
				      "%s: interrupt register %02xh not cleared", chip->name,
				      ST25R3916_REG_MAIN_INTERRUPT + r);
		}

		st25r3916_emul_set_adjust_regulators(chip->emul, K_MSEC(2), 0xE0);
		st25r3916_emul_set_rc_calibration(chip->emul, K_MSEC(2), 0x04);
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		test_expect_ready(chip, 0xE0, 0x04);
		/* The supply mode was written by TURN_ON, before this window. */
		expect_resume_order(chip, base, false);
	}
}

/*
 * SUSPEND while the chip is in use: -EBUSY, nothing sent, the chip stays in Ready mode. Without
 * runtime PM the chip is in use while an owner has taken it (st25r3916_take()); with runtime PM
 * while its usage count is above 0.
 */

static int owner;

TEST_BUS(st25r3916_power, test_suspend_is_refused_while_the_chip_is_taken)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		int ret;

		if (pm_device_runtime_is_enabled(chip->dev)) {
			ztest_test_skip();
		}
		turn_on(chip);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		zassert_ok(st25r3916_take(chip->dev, &owner), "%s", chip->name);

		base = st25r3916_emul_frame_count(chip->emul);
		ret = st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND);
		st25r3916_give(chip->dev, &owner);
		zassert_equal(ret, -EBUSY, "%s: SUSPEND of a taken chip: %d", chip->name, ret);
		zassert_equal(st25r3916_emul_frame_count(chip->emul), base,
			      "%s: a refused SUSPEND sent frames", chip->name);
		test_expect_ready_mode(chip);

		/* Given back, the chip suspends. */
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND), "%s",
			   chip->name);
		test_expect_power_down(chip);
	}
}

TEST_BUS(st25r3916_power, test_suspend_is_refused_while_the_usage_count_is_above_zero)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		int ret;

		if (!pm_device_runtime_is_enabled(chip->dev)) {
			ztest_test_skip();
		}
		/* The emulated chip starts each case unconfigured. */
		turn_on(chip);
		zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);

		base = st25r3916_emul_frame_count(chip->emul);
		ret = st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND);
		zassert_equal(ret, -EBUSY, "%s: SUSPEND with usage %d: %d", chip->name,
			      pm_device_runtime_usage(chip->dev), ret);
		zassert_equal(st25r3916_emul_frame_count(chip->emul), base,
			      "%s: a refused SUSPEND sent frames", chip->name);
		test_expect_ready_mode(chip);

		/* The last put suspends it. */
		zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
		test_expect_power_down(chip);
	}
}

/* Failures in RESUME: -EIO within the documented timeout, then Power-down, masked. */

static int64_t resume_failing(const struct test_chip *chip)
{
	int64_t start = k_uptime_get();

	zassert_equal(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), -EIO, "%s",
		      chip->name);

	return k_uptime_get() - start;
}

/*
 * After a command that never reports, the contract of st25r3916_pm_action()
 * puts the chip back in Power-down with every interrupt masked although it may
 * still be busy. Checks that exactly those two frames, Operation control = 0
 * and the mask write, followed the command, in either order, and that the
 * emulator saw as many frames reach the busy chip as came up to and including
 * the write that cleared en (which ends the command in the emulator).
 */
static void expect_recovery_from_hung(const struct test_chip *chip, uint32_t base, uint8_t cmd)
{
	size_t n = collect(chip, base);
	uint32_t masked = test_all_irqs(chip);
	uint32_t want_hung = 0;
	bool op_seen = false;
	bool mask_seen = false;
	int cmd_at = -1;
	uint8_t val;

	for (size_t k = 0; k < n; k++) {
		if (frame_is_cmd(&frames[k], cmd)) {
			cmd_at = k;
		}
	}
	zassert_true(cmd_at >= 0, "%s: command %02x not sent", chip->name, cmd);
	zassert_equal(n - 1 - cmd_at, 2, "%s: %zu frames after the command, want 2", chip->name,
		      n - 1 - cmd_at);

	for (size_t k = cmd_at + 1; k < n; k++) {
		const struct seen_frame *f = &frames[k];

		if (!op_seen) {
			want_hung++;
		}
		if (f->len == 2 && frame_writes(f, ST25R3916_REG_OPERATION_CONTROL, &val)) {
			zassert_equal(val, 0x00, "%s: operation control written %02x", chip->name,
				      val);
			op_seen = true;
		} else if (f->len == 5 &&
			   frame_writes(f, ST25R3916_REG_MASK_MAIN_INTERRUPT, &val)) {
			for (unsigned int r = 0; r < 4; r++) {
				zassert_equal(f->bytes[1 + r], (masked >> (8 * r)) & 0xFF,
					      "%s: mask register %u written %02x", chip->name, r,
					      f->bytes[1 + r]);
			}
			mask_seen = true;
		} else {
			zassert_unreachable(
				"%s: unexpected frame %s after the command", chip->name,
				test_hex(f->bytes, MIN((size_t)f->len, sizeof(f->bytes))));
		}
	}
	zassert_true(op_seen && mask_seen, "%s", chip->name);
	zassert_equal(st25r3916_emul_hung_frame_count(chip->emul), want_hung,
		      "%s: %u frames reached the busy chip, want %u", chip->name,
		      st25r3916_emul_hung_frame_count(chip->emul), want_hung);
}

TEST_BUS(st25r3916_power, test_resume_fails_when_the_oscillator_never_starts)
{
	const int64_t timeout = test_timeout_ms(ST25R3916_OSC_START_TIMEOUT);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		int64_t took;

		turn_on(chip);
		st25r3916_emul_set_osc_delay(chip->emul, K_FOREVER);
		took = resume_failing(chip);
		zassert_true(took >= timeout && took <= timeout + slack_ms(),
			     "%s: gave up after %lld ms", chip->name, took);
		test_expect_power_down(chip);
		zassert_false(test_cmd_logged(chip, ST25R3916_CMD_ADJUST_REGULATORS));

		/* With an oscillator that starts, RESUME from there works. */
		st25r3916_emul_set_osc_delay(chip->emul, K_MSEC(1));
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		test_expect_ready(chip, 0x90, 0x03);
	}
}

TEST_BUS(st25r3916_power, test_resume_fails_when_adjust_regulators_never_finishes)
{
	const int64_t timeout = test_timeout_ms(ST25R3916_ADJUST_REGULATORS_TIMEOUT);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		int64_t took;

		uint32_t base;

		turn_on(chip);
		st25r3916_emul_set_adjust_regulators(chip->emul, K_FOREVER, 0x90);
		base = st25r3916_emul_frame_count(chip->emul);
		took = resume_failing(chip);
		zassert_true(took >= timeout && took <= timeout + slack_ms(),
			     "%s: gave up after %lld ms", chip->name, took);
		test_expect_power_down(chip);
		expect_recovery_from_hung(chip, base, ST25R3916_CMD_ADJUST_REGULATORS);
		zassert_true(test_cmd_logged(chip, ST25R3916_CMD_ADJUST_REGULATORS));
		zassert_false(test_cmd_logged(chip, ST25R3916_CMD_TRIGGER_RC_CALIBRATION));
	}
}

TEST_BUS(st25r3916_power, test_resume_fails_when_rc_calibration_never_finishes)
{
	const struct test_chip *chip = &test_chip_b;
	const int64_t timeout = test_timeout_ms(ST25R3916_RC_CALIBRATION_TIMEOUT);
	int64_t took;
	uint32_t base;

	turn_on(chip);
	st25r3916_emul_set_rc_calibration(chip->emul, K_FOREVER, 0x03);
	base = st25r3916_emul_frame_count(chip->emul);
	took = resume_failing(chip);
	zassert_true(took >= timeout && took <= timeout + slack_ms(), "gave up after %lld ms",
		     took);
	test_expect_power_down(chip);
	expect_recovery_from_hung(chip, base, ST25R3916_CMD_TRIGGER_RC_CALIBRATION);
	zassert_true(test_cmd_logged(chip, ST25R3916_CMD_TRIGGER_RC_CALIBRATION));
}

TEST_BUS(st25r3916_power, test_resume_fails_on_a_bus_error_at_each_step)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		uint32_t steps;

		turn_on(chip);
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME));
		steps = st25r3916_emul_frame_count(chip->emul) - base;

		for (uint32_t k = 0; k < steps; k++) {
			st25r3916_emul_reset(chip->emul);
			turn_on(chip);
			st25r3916_emul_fail(chip->emul, k, 1, -EIO);
			zassert_equal(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), -EIO,
				      "%s: bus error at frame %u of %u", chip->name, k, steps);
			st25r3916_emul_fail(chip->emul, 0, 0, 0);
			test_expect_power_down(chip);
			zassert_equal(st25r3916_emul_violations(chip->emul), 0,
				      "%s: bus error at frame %u: %s", chip->name, k,
				      st25r3916_emul_violation_reason(chip->emul));
		}
	}
}

TEST_BUS(st25r3916_power, test_suspend_fails_on_a_bus_error_at_each_step)
{
	/*
	 * The contract: Operation control is written last, so a SUSPEND that
	 * fails at any frame leaves the chip in Ready mode (a failed frame does
	 * not reach the chip, so this holds for the last frame too), and a
	 * SUSPEND after it works.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		uint32_t steps;

		turn_on(chip);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME));
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND));
		steps = st25r3916_emul_frame_count(chip->emul) - base;
		zassert_true(steps > 0);

		for (uint32_t k = 0; k < steps; k++) {
			st25r3916_emul_reset(chip->emul);
			turn_on(chip);
			zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME));
			st25r3916_emul_fail(chip->emul, k, 1, -EIO);
			zassert_equal(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND),
				      -EIO, "%s: bus error at frame %u of %u", chip->name, k,
				      steps);
			st25r3916_emul_fail(chip->emul, 0, 0, 0);
			test_expect_ready_mode(chip);

			zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND),
				   "%s: SUSPEND after a failed one, frame %u", chip->name, k);
			test_expect_power_down(chip);
		}
	}
}

TEST_BUS(st25r3916_power, test_turn_on_clears_operation_control_before_set_default)
{
	/*
	 * An MCU reset left the chip running with the field on. The contract:
	 * TURN_ON checks the identity, then writes Operation control 0 before
	 * Set default, and leaves the chip in Power-down. The identity read
	 * comes first (contract: "nothing is written to" another chip).
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		int clear_at = -1;
		int default_at = -1;
		size_t n;
		uint8_t val;

		test_enable_oscillator(chip);
		zassert_ok(st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_OPERATION_CONTROL,
						  ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN |
							  ST25R3916_BIT_TX_EN));
		turn_on(chip);
		n = collect(chip, 0);

		zassert_true(n > 0 && frame_is_reg_read(&frames[0]), "%s: identity not read first",
			     chip->name);
		for (size_t k = 1; k < n; k++) {
			if (clear_at < 0 && !frame_is_reg_read(&frames[k])) {
				zassert_true(
					frame_writes(&frames[k], ST25R3916_REG_OPERATION_CONTROL,
						     &val) &&
						val == 0x00,
					"%s: frame %zu is %s, want operation control = 0",
					chip->name, k,
					test_hex(frames[k].bytes, MIN((size_t)frames[k].len,
								      sizeof(frames[k].bytes))));
				clear_at = k;
			}
			if (frame_is_cmd(&frames[k], ST25R3916_CMD_SET_DEFAULT)) {
				default_at = k;
			}
		}
		zassert_true(clear_at > 0 && default_at > clear_at,
			     "%s: operation control cleared at frame %d, Set default at %d",
			     chip->name, clear_at, default_at);
		test_expect_turned_on(chip);
	}
}

/* Contexts that may not sleep: SUSPEND and RESUME refuse them. */

struct offload_call {
	const struct device *dev;
	enum pm_device_action action;
	int ret;
};

static void pm_action_offloaded(const void *arg)
{
	struct offload_call *call = (struct offload_call *)arg;

	call->ret = st25r3916_pm_action(call->dev, call->action);
}

static int pm_action_in_isr(const struct test_chip *chip, enum pm_device_action action)
{
	struct offload_call call = {.dev = chip->dev, .action = action, .ret = 1};

	irq_offload(pm_action_offloaded, &call);

	return call.ret;
}

TEST_BUS(st25r3916_power, test_suspend_and_resume_refuse_an_interrupt)
{
	/*
	 * The contract: from a context that may not sleep SUSPEND and RESUME
	 * return -ENOTSUP and change nothing. The commands are made to finish
	 * at once so that a driver that went ahead would not need to sleep.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;

		turn_on(chip);
		st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
		st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
		st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);

		base = st25r3916_emul_frame_count(chip->emul);
		zassert_equal(pm_action_in_isr(chip, PM_DEVICE_ACTION_RESUME), -ENOTSUP, "%s",
			      chip->name);
		zassert_equal(st25r3916_emul_frame_count(chip->emul), base,
			      "%s: RESUME sent frames", chip->name);
		test_expect_turned_on(chip);

		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_equal(pm_action_in_isr(chip, PM_DEVICE_ACTION_SUSPEND), -ENOTSUP, "%s",
			      chip->name);
		zassert_equal(st25r3916_emul_frame_count(chip->emul), base,
			      "%s: SUSPEND sent frames", chip->name);
		test_expect_ready(chip, 0x90, 0x03);
	}
}

/* Other actions. */

TEST_BUS(st25r3916_power, test_other_actions_are_not_supported)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		zassert_equal(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_OFF), -ENOTSUP,
			      "%s", chip->name);
		test_expect_frames(chip, 0);
	}
}

/*
 * A delayed suspend never fails: Zephyr's work for it restores the usage count when the action
 * fails, so nobody holds the device, and then asserts that the action returned 0. The action
 * logs a failed power-down of a suspending device and returns 0; the next RESUME brings the chip
 * up from wherever it was left.
 */

#if defined(CONFIG_PM_DEVICE_RUNTIME_ASYNC)

/* Waits until a delayed suspend has run, in the state it ended in. */
static void wait_suspend_done(const struct test_chip *chip)
{
	enum pm_device_state state = PM_DEVICE_STATE_SUSPENDING;

	for (int i = 0; (i < 200) && (state == PM_DEVICE_STATE_SUSPENDING); i++) {
		k_msleep(5);
		zassert_ok(pm_device_state_get(chip->dev, &state), "%s", chip->name);
	}
	zassert_not_equal(state, PM_DEVICE_STATE_SUSPENDING, "%s: the suspend never ran",
			  chip->name);
}

/* One failed delayed suspend of a chip held by one reference, then a get that brings it up. */
static void failed_delayed_suspend(const struct test_chip *chip, uint32_t at, uint32_t count)
{
	enum pm_device_state state;

	st25r3916_emul_fail(chip->emul, at, count, -EIO);
	zassert_ok(pm_device_runtime_put_async(chip->dev, K_NO_WAIT), "%s", chip->name);
	wait_suspend_done(chip);
	st25r3916_emul_fail(chip->emul, 0, 0, 0);

	zassert_ok(pm_device_state_get(chip->dev, &state));
	zassert_equal(state, PM_DEVICE_STATE_SUSPENDED, "%s: frame %u, %u failing", chip->name, at,
		      count);
	zassert_equal(pm_device_runtime_usage(chip->dev), 0, "%s: frame %u, %u failing", chip->name,
		      at, count);

	zassert_ok(pm_device_runtime_get(chip->dev), "%s: frame %u, %u failing", chip->name, at,
		   count);
	test_expect_ready(chip, 0xB0, 0x04);
	zassert_equal(st25r3916_emul_violations(chip->emul), 0, "%s: frame %u, %u failing: %s",
		      chip->name, at, count, st25r3916_emul_violation_reason(chip->emul));
}

TEST_BUS(st25r3916_power, test_delayed_suspend_that_fails_still_suspends_the_device)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		uint32_t steps;

		if (!pm_device_runtime_is_enabled(chip->dev)) {
			ztest_test_skip();
		}
		turn_on(chip);
		st25r3916_emul_set_adjust_regulators(chip->emul, K_MSEC(2), 0xB0);
		st25r3916_emul_set_rc_calibration(chip->emul, K_MSEC(2), 0x04);
		zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);

		/* A delayed suspend that works, to count its frames. */
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(pm_device_runtime_put_async(chip->dev, K_NO_WAIT), "%s", chip->name);
		wait_suspend_done(chip);
		steps = st25r3916_emul_frame_count(chip->emul) - base;
		zassert_true(steps > 0, "%s", chip->name);
		test_expect_power_down(chip);

		for (uint32_t k = 0; k < steps; k++) {
			/* One failing frame: the chip is then put in Power-down at once. */
			zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
			failed_delayed_suspend(chip, k, 1);
			/* Two: the power-down after the failure fails too, and RESUME does it. */
			zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
			zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
			failed_delayed_suspend(chip, k, 2);
			zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
		}
		test_expect_power_down(chip);
	}
}

#endif /* CONFIG_PM_DEVICE_RUNTIME_ASYNC */

/*
 * st25r3916_power_cycle(): Power-down and back to Ready mode for the holder, the chip held all
 * along.
 */

static int other_owner;

TEST_BUS(st25r3916_power, test_power_cycle_is_refused_for_another_holder_and_for_nobody)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;

		turn_on(chip);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		base = st25r3916_emul_frame_count(chip->emul);

		zassert_equal(st25r3916_power_cycle(chip->dev, NULL), -EINVAL, "%s", chip->name);
		/* Nobody holds the chip. */
		zassert_equal(st25r3916_power_cycle(chip->dev, &owner), -EBUSY, "%s", chip->name);

		zassert_ok(st25r3916_take(chip->dev, &other_owner), "%s", chip->name);
		zassert_equal(st25r3916_power_cycle(chip->dev, &owner), -EBUSY, "%s", chip->name);
		st25r3916_give(chip->dev, &other_owner);

		zassert_equal(st25r3916_emul_frame_count(chip->emul), base,
			      "%s: a refused power cycle sent frames", chip->name);
		test_expect_ready_mode(chip);
	}
}

TEST_BUS(st25r3916_power, test_power_cycle_goes_through_power_down_with_the_chip_held)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		int down_at = -1;
		int up_at = -1;
		uint32_t base;
		size_t n;
		uint8_t val;

		turn_on(chip);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		zassert_ok(st25r3916_take(chip->dev, &owner), "%s", chip->name);

		st25r3916_emul_set_adjust_regulators(chip->emul, K_MSEC(2), 0xE0);
		st25r3916_emul_set_rc_calibration(chip->emul, K_MSEC(2), 0x04);
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(st25r3916_power_cycle(chip->dev, &owner), "%s", chip->name);

		/* Ready mode again, as a resume leaves it, and held still. */
		test_expect_ready(chip, 0xE0, 0x04);
		zassert_equal(st25r3916_take(chip->dev, &other_owner), -EBUSY,
			      "%s: not held after the cycle", chip->name);
		zassert_ok(st25r3916_take(chip->dev, &owner), "%s", chip->name);

		/* Operation control 0 (Power-down), then en (Ready), in that order. */
		n = collect(chip, base);
		for (size_t k = 0; k < n; k++) {
			if (frame_writes(&frames[k], ST25R3916_REG_OPERATION_CONTROL, &val)) {
				if ((val == 0U) && (down_at < 0)) {
					down_at = k;
				}
				if (((val & ST25R3916_BIT_EN) != 0U) && (up_at < 0)) {
					up_at = k;
				}
			}
		}
		zassert_true((down_at >= 0) && (up_at > down_at),
			     "%s: Power-down at frame %d, Ready at %d", chip->name, down_at, up_at);
		expect_resume_order(chip, base, false);
		st25r3916_give(chip->dev, &owner);
	}
}

ZTEST_SUITE(st25r3916_power, NULL, test_setup, test_before, test_after, NULL);
