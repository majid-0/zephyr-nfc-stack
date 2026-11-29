/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.3.3, 4.4, 4.5
 */

/*
 * Device power management of the ST25R3916 and ST25R3916B.
 *
 * The device states map onto the chip's operation modes: suspended is
 * Power-down (Operation control all 0), active is Ready (en set, oscillator
 * stable, regulators adjusted). Section numbers below are DS12484 first, then
 * DS13541 where it numbers the same text differently.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* out_cl code that disables MCU_CLK. DS12484 Table 19; DS13541 Table 20. */
#define OUT_CL_DISABLED 0x3

/*
 * Wait for one of @p irq, and turn a timeout into -EIO with a log that names
 * the step.
 */
static int wait_for(const struct device *dev, uint32_t irq, k_timeout_t timeout, const char *step)
{
	uint32_t seen;
	int ret;

	ret = st25r3916_irq_wait(dev, irq, timeout, &seen);
	if (ret == -EAGAIN) {
		LOG_ERR("%s: %s did not finish in time", dev->name, step);
		return -EIO;
	}

	return ret;
}

/*
 * The RF-shaping registers the node declares, after Set default: each read,
 * written only if it differs, and logged with what was found. A register the
 * node does not declare is not touched and keeps its reset value, which
 * differs between the two chips in places (DS12484 and DS13541 Tables 40 to
 * 43, 76, 83, 86).
 */
static int rf_settings_apply(const struct device *dev)
{
	const struct st25r3916_config *cfg = dev->config;

	for (size_t i = 0; i < ARRAY_SIZE(cfg->rf); i++) {
		const struct st25r3916_rf_setting *rf = &cfg->rf[i];
		uint8_t found = 0U;
		int ret;

		if (!rf->declared) {
			continue;
		}
		ret = st25r3916_reg_read(dev, rf->reg, &found);
		if (ret < 0) {
			return ret;
		}
		if (found == rf->val) {
			LOG_INF("%s: register %02Xh %02Xh, as declared", dev->name, rf->reg, found);
			continue;
		}
		ret = st25r3916_reg_write(dev, rf->reg, rf->val);
		if (ret < 0) {
			return ret;
		}
		LOG_INF("%s: register %02Xh %02Xh, written %02Xh as declared", dev->name, rf->reg,
			found, rf->val);
	}

	return 0;
}

/*
 * TURN_ON: the chip has just been powered. Put every register in a known
 * state and leave the chip in Power-down mode.
 */
static int chip_setup(const struct device *dev)
{
	const struct st25r3916_config *cfg = dev->config;
	uint8_t io_conf_2 = 0U;
	int ret;

	/* Nothing is written to a chip that is missing or of the other kind. */
	ret = st25r3916_check_id(dev);
	if (ret < 0) {
		return ret;
	}

	/*
	 * Power-down mode first. The chip may have kept running through a
	 * reset of the MCU, and the Operation control register table says its
	 * default is applied at power-up only, so Set default may not clear
	 * it (DS12484 Table 21 note 1; DS13541 Table 22 note 1). Clearing it
	 * before Set default means the regulators and the field are off while
	 * the supply mode is back at its default.
	 */
	ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, 0U);
	if (ret < 0) {
		return ret;
	}

	/* Set default: every other register to its default (section 4.4.1). */
	ret = st25r3916_cmd(dev, ST25R3916_CMD_SET_DEFAULT);
	if (ret < 0) {
		return ret;
	}

	/*
	 * The ST25R3916 needs test register 04h written 10h after every Set
	 * default, or its overheat protection can trip early (DS12484 Rev 8
	 * section 4.1, page 23). The ST25R3916B needs no such write.
	 */
	if (cfg->ic_type == ST25R3916_IC_TYPE_ST25R3916) {
		ret = st25r3916_test_write(dev, ST25R3916_TEST_POWER_ON_ADDR,
					   ST25R3916_TEST_POWER_ON_VALUE);
		if (ret < 0) {
			return ret;
		}
	}

	/*
	 * IO configuration register 1, written whole: MCU_CLK off and no LF
	 * clock on it; differential antenna drive and I2C hold time at their
	 * defaults (section 4.1; DS12484 Table 19; DS13541 Table 20).
	 */
	ret = st25r3916_reg_write(dev, ST25R3916_REG_IO_CONFIGURATION_1,
				  FIELD_PREP(ST25R3916_FIELD_OUT_CL, OUT_CL_DISABLED) |
					  ST25R3916_BIT_LF_CLK_OFF);
	if (ret < 0) {
		return ret;
	}

	/*
	 * IO configuration register 2, written whole: the supply mode must be
	 * right before en starts the regulators (DS12484 4.2.11; DS13541
	 * 4.2.10), and the I/O drive strength. Other bits at their defaults
	 * (DS12484 Table 20; DS13541 Table 21).
	 */
	if (cfg->supply_3v3) {
		io_conf_2 |= (uint8_t)ST25R3916_BIT_SUP3V;
	}
	if (cfg->strong_io_drive) {
		io_conf_2 |= (uint8_t)ST25R3916_BIT_IO_DRV_LVL;
	}

	ret = st25r3916_reg_write(dev, ST25R3916_REG_IO_CONFIGURATION_2, io_conf_2);
	if (ret < 0) {
		return ret;
	}

	ret = rf_settings_apply(dev);
	if (ret < 0) {
		return ret;
	}

	/* Every interrupt masked, then the status registers read empty (section 4.3.1). */
	ret = st25r3916_irq_set_enabled(dev, 0U);
	if (ret < 0) {
		return ret;
	}

	return st25r3916_irq_clear(dev);
}

/*
 * Set en and wait for the oscillator (DS12484 4.2 and 4.2.6; DS13541 4.2 and
 * 4.2.5). If its interrupt does not come, look at osc_ok once to tell a dead
 * IRQ line from an oscillator that did not start.
 */
static int osc_start(const struct device *dev)
{
	uint32_t seen;
	uint8_t aux;
	int ret;

	/* Ready mode: en alone, written whole (DS12484 Table 21; DS13541 Table 22). */
	ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_irq_wait(dev, ST25R3916_IRQ_OSC, ST25R3916_OSC_START_TIMEOUT, &seen);
	if (ret != -EAGAIN) {
		return ret;
	}

	/* osc_ok in the Auxiliary display register (DS12484 and DS13541 Table 98). */
	ret = st25r3916_reg_read(dev, ST25R3916_REG_AUXILIARY_DISPLAY, &aux);
	if (ret < 0) {
		LOG_ERR("%s: no oscillator interrupt, osc_ok unreadable: %d", dev->name, ret);
	} else if ((aux & ST25R3916_BIT_OSC_OK) != 0U) {
		LOG_ERR("%s: oscillator stable but no interrupt came: check the IRQ line",
			dev->name);
	} else {
		LOG_ERR("%s: oscillator did not become stable in time", dev->name);
	}

	return -EIO;
}

/*
 * Write reg_s to 1 and back to 0, in two frames, as Adjust regulators needs
 * beforehand (section 4.4.10; DS12484 and DS13541 Table 90). Done in
 * Power-down mode: with reg_s at 1 the regulators take their voltage from the
 * rege bits, which are 0 here, a code with no documented voltage in the 3.3 V
 * supply mode (DS12484 and DS13541 Table 92). The regulators are off in
 * Power-down, so that setting never reaches them. The register is written
 * whole: nothing else in it is used yet.
 */
static int reg_s_toggle(const struct device *dev)
{
	int ret;

	ret = st25r3916_reg_write(dev, ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL,
				  ST25R3916_BIT_REG_S);
	if (ret < 0) {
		return ret;
	}

	return st25r3916_reg_write(dev, ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL, 0U);
}

/*
 * Adjust regulators (section 4.4.10). While it runs the chip switches its
 * transmitter and receiver on to load the supply, so the antenna is driven
 * for up to 5 ms.
 */
static int regulators_adjust(const struct device *dev)
{
	int ret;

	ret = st25r3916_cmd(dev, ST25R3916_CMD_ADJUST_REGULATORS);
	if (ret < 0) {
		return ret;
	}

	/*
	 * The command ends with an interrupt, and the bus stays quiet until
	 * then (section 4.3.3; DS12484 Table 13; DS13541 Table 14).
	 */
	return wait_for(dev, ST25R3916_IRQ_DCT, ST25R3916_ADJUST_REGULATORS_TIMEOUT,
			"Adjust regulators");
}

/* Trigger RC calibration, ST25R3916B only (DS13541 4.1 and 4.4.15). */
static int rc_calibrate(const struct device *dev)
{
	int ret;

	ret = st25r3916_cmd(dev, ST25R3916_CMD_TRIGGER_RC_CALIBRATION);
	if (ret < 0) {
		return ret;
	}

	/* I_dct marks the end of the calibration (DS13541 4.4.15). */
	return wait_for(dev, ST25R3916_IRQ_DCT, ST25R3916_RC_CALIBRATION_TIMEOUT,
			"Trigger RC calibration");
}

/* Put the chip in Power-down mode with every interrupt masked (section 4.2). */
static int chip_power_down(const struct device *dev)
{
	int ret;

	ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, 0U);
	if (ret < 0) {
		return ret;
	}

	return st25r3916_irq_set_enabled(dev, 0U);
}

/* Microseconds since @p start, a k_cycle_get_32() reading. */
static uint32_t us_since(uint32_t start)
{
	return k_cyc_to_us_floor32(k_cycle_get_32() - start);
}

/*
 * Debug line with how long each wait of a resume took, next to its timeout,
 * so that a bench log shows how the chosen timeouts compare with the chip.
 * A step that did not run is reported as 0 us. Logged once, after the last
 * wait, so that the line's output time is in none of the measurements.
 */
static void log_waits(const struct device *dev, int ret, uint32_t osc_us, uint32_t adjust_us,
		      uint32_t rc_us)
{
	uint32_t osc_max = k_ticks_to_us_floor32(ST25R3916_OSC_START_TIMEOUT.ticks);
	uint32_t adjust_max = k_ticks_to_us_floor32(ST25R3916_ADJUST_REGULATORS_TIMEOUT.ticks);
	uint32_t rc_max = k_ticks_to_us_floor32(ST25R3916_RC_CALIBRATION_TIMEOUT.ticks);

	LOG_DBG("%s: resume %d: oscillator %u us (timeout %u us), Adjust regulators %u us "
		"(timeout %u us), RC calibration %u us (timeout %u us)",
		dev->name, ret, osc_us, osc_max, adjust_us, adjust_max, rc_us, rc_max);
}

/* RESUME: Power-down to Ready mode. */
static int bring_up(const struct device *dev)
{
	const struct st25r3916_config *cfg = dev->config;
	uint32_t osc_us = 0U;
	uint32_t adjust_us = 0U;
	uint32_t rc_us = 0U;
	struct st25r3916_data *data = dev->data;
	uint32_t start;
	int ret = 0;

	/*
	 * A delayed suspend that failed left the chip possibly in Ready mode: it is
	 * in Power-down before the regulators are touched (reg_s below needs them off).
	 */
	if (data->power_down_due) {
		ret = chip_power_down(dev);
		if (ret == 0) {
			data->power_down_due = false;
		}
	}

	/* Only the two interrupts this sequence waits for, and none older (section 4.3.1). */
	if (ret == 0) {
		ret = st25r3916_irq_set_enabled(dev, ST25R3916_IRQ_OSC | ST25R3916_IRQ_DCT);
	}
	if (ret == 0) {
		ret = st25r3916_irq_clear(dev);
	}

	if (ret == 0) {
		ret = reg_s_toggle(dev);
	}

	/* Each time covers the frame that starts the step and the wait for its end. */
	if (ret == 0) {
		start = k_cycle_get_32();
		ret = osc_start(dev);
		osc_us = us_since(start);
	}

	if (ret == 0) {
		start = k_cycle_get_32();
		ret = regulators_adjust(dev);
		adjust_us = us_since(start);
	}

	if ((ret == 0) && (cfg->ic_type == ST25R3916_IC_TYPE_ST25R3916B)) {
		start = k_cycle_get_32();
		ret = rc_calibrate(dev);
		rc_us = us_since(start);
	}

	log_waits(dev, ret, osc_us, adjust_us, rc_us);

	if (ret < 0) {
		/* Best effort; the first error is the one reported. */
		(void)chip_power_down(dev);
		return ret;
	}
	/* Ready mode: no bring-up is owed for a Wake-up mode left by an abort. */
	data->resume_due = false;

	return 0;
}

/*
 * SUSPEND: Ready to Power-down mode, nothing left pending. The write that
 * changes the mode comes last: if an earlier frame fails, the chip is still
 * in Ready mode and the device is still active, so the two agree.
 */
static int chip_suspend(const struct device *dev)
{
	int ret;

	ret = st25r3916_irq_set_enabled(dev, 0U);
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_irq_clear(dev);
	if (ret < 0) {
		return ret;
	}

	return st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, 0U);
}

/*
 * Whether this suspend is the one Zephyr's delayed suspend work runs: the device state is
 * suspending then. A put that suspends at once calls the action with the state still active.
 */
static bool suspend_is_delayed(const struct device *dev)
{
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;

	(void)pm_device_state_get(dev, &state);

	return state == PM_DEVICE_STATE_SUSPENDING;
}

/*
 * Whether a suspend must be refused. With runtime PM the chip is in use while its usage count is
 * above 0; the count is already down by the put that asks for the suspend. A delayed suspend
 * runs in the suspending state, and a get that arrives meanwhile raises the count before it
 * waits for that suspend to end: the suspend is not refused then. Without runtime PM the chip is
 * in use while an owner has taken it.
 */
static bool in_use(const struct device *dev)
{
	const struct st25r3916_data *data = dev->data;
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;

	if (pm_device_runtime_is_enabled(dev)) {
		(void)pm_device_state_get(dev, &state);
		return (pm_device_runtime_usage(dev) > 0) && (state != PM_DEVICE_STATE_SUSPENDING);
	}

	return atomic_ptr_get(&data->holder) != NULL;
}

int st25r3916_power_cycle(const struct device *dev, void *who)
{
	const struct st25r3916_data *data = dev->data;
	int ret;

	if (who == NULL) {
		return -EINVAL;
	}
	if (atomic_ptr_get(&data->holder) != who) {
		return -EBUSY;
	}

	/* The two actions' own steps, with the chip held throughout. */
	ret = chip_suspend(dev);
	if (ret == 0) {
		ret = bring_up(dev);
	}

	return ret;
}

int st25r3916_pm_action(const struct device *dev, enum pm_device_action action)
{
	struct st25r3916_data *data = dev->data;
	int ret;

	/*
	 * Suspend and resume send SPI frames and wait for the chip's
	 * interrupt, which needs a thread that may sleep. System-managed
	 * device PM calls from the idle thread with interrupts locked;
	 * -ENOTSUP makes it leave this device alone.
	 */
	if (((action == PM_DEVICE_ACTION_SUSPEND) || (action == PM_DEVICE_ACTION_RESUME)) &&
	    !k_can_yield()) {
		return -ENOTSUP;
	}

	switch (action) {
	case PM_DEVICE_ACTION_TURN_ON:
		return chip_setup(dev);
	case PM_DEVICE_ACTION_RESUME:
		return bring_up(dev);
	case PM_DEVICE_ACTION_SUSPEND:
		if (in_use(dev)) {
			LOG_DBG("%s: suspend refused, the chip is in use", dev->name);
			return -EBUSY;
		}
		ret = chip_suspend(dev);
		if ((ret < 0) && suspend_is_delayed(dev)) {
			/*
			 * Zephyr's delayed suspend work asserts that this action returns 0, and
			 * has restored the usage count, so nobody holds the device: it is
			 * counted suspended whatever happens here. Put the chip in Power-down
			 * if the bus allows; if not, the next RESUME starts with that write.
			 */
			LOG_ERR("%s: delayed suspend failed: %d; the device is counted suspended",
				dev->name, ret);
			data->power_down_due = (chip_power_down(dev) < 0);
			ret = 0;
		}
		return ret;
	default:
		return -ENOTSUP;
	}
}
