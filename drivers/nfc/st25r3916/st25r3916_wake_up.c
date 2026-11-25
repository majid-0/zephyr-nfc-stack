/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 sections 4.2.5 (Wake-up mode), 4.2.11, 4.4.10, 4.5.3 (Table 21,
 *          Operation control: wu), 4.5.36 (Table 64), 4.5.67 (Tables 103, 104), 4.5.68 (Table 105),
 *          4.5.72 (Table 109); DS13541 Rev 11 sections 4.2.4, 4.2.5 and Tables 22, 64, 103,
 *          105, 115
 */

/*
 * Low-power card detection in the chip's Wake-up mode; the contract is
 * st25r3916_wake_up_wait() in the public header.
 */

#include <errno.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

BUILD_ASSERT(ST25R3916_WAKE_UP_DELTA <= 15U, "am_d and pm_d are 4 bits (Tables 105, 109)");

/*
 * Wake-up timer control (Table 103): wur 0 and wut 000, a measurement every
 * 100 ms (Table 104), with the amplitude and the phase measurement; no IRQ at
 * every timeout (wto 0).
 */
#define WU_TIMER_CONTROL                                                                           \
	(FIELD_PREP(ST25R3916_FIELD_WUT, 0U) | ST25R3916_BIT_WAM | ST25R3916_BIT_WPH)

/*
 * Amplitude and phase measurement configuration (Tables 105 and 109): the
 * difference that raises the interrupt, the auto-averaged reference (ae 1),
 * weight 4 (aew 00), the measurement that raises the interrupt left out of
 * the average (aam 0).
 */
#define WU_AM_CONFIGURATION                                                                        \
	(FIELD_PREP(ST25R3916_FIELD_AM_D, ST25R3916_WAKE_UP_DELTA) | ST25R3916_BIT_AM_AE)
#define WU_PM_CONFIGURATION                                                                        \
	(FIELD_PREP(ST25R3916_FIELD_PM_D, ST25R3916_WAKE_UP_DELTA) | ST25R3916_BIT_PM_AE)

/* The interrupts of the two measurements (Table 64). */
#define WU_IRQS (ST25R3916_IRQ_WAM | ST25R3916_IRQ_WPH)

/* Configuration first: never written in Wake-up mode (section 4.2.5). */
static int wake_up_configure(const struct device *dev)
{
	int ret;

	ret = st25r3916_reg_write(dev, ST25R3916_REG_WAKE_UP_TIMER_CONTROL, WU_TIMER_CONTROL);
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_AMPLITUDE_MEASUREMENT_CONFIGURATION,
					  WU_AM_CONFIGURATION);
	}
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_PHASE_MEASUREMENT_CONFIGURATION,
					  WU_PM_CONFIGURATION);
	}
	if (ret == 0) {
		ret = st25r3916_irq_set_enabled(dev, WU_IRQS);
	}
	if (ret == 0) {
		ret = st25r3916_irq_clear(dev);
	}
	return ret;
}

int st25r3916_wake_up_wait(const struct device *dev, k_timeout_t timeout)
{
	uint32_t seen = 0U;
	int ret;
	int err;

	if (st25r3916_abort_marked(dev)) {
		LOG_DBG("%s: wake-up: abort marked", dev->name);
		return -ECANCELED;
	}

	ret = wake_up_configure(dev);
	if (ret != 0) {
		LOG_DBG("%s: wake-up: configuration failed (%d)", dev->name, ret);
		return -EIO;
	}

	/* wu alone: Wake-up mode, oscillator and field off (Table 21, section 4.2.5). */
	ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_WU);
	if (ret != 0) {
		LOG_DBG("%s: wake-up: entry failed (%d)", dev->name, ret);
		return -EIO;
	}
	LOG_DBG("%s: in Wake-up mode", dev->name);

	ret = st25r3916_irq_wait_abortable(dev, WU_IRQS, timeout, &seen);

	/*
	 * Back to Ready mode whatever ended the wait: through Power-down and the
	 * whole bring-up of a resume (st25r3916_priv.h), since the regulators
	 * were off in Wake-up mode as in Power-down (section 4.2.11) and the
	 * datasheet does not say that the result of Adjust regulators (section
	 * 4.4.10) outlives that.
	 */
	err = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, 0U);
	if ((err == 0) && (ret == -ECANCELED)) {
		/*
		 * Aborted: Power-down is quiet (field and receiver off, section
		 * 4.2.1), and the bring-up, bounded by the oscillator's start,
		 * is left to st25r3916_wake_up_finish(), outside the abort's
		 * bound.
		 */
		((struct st25r3916_data *)dev->data)->resume_due = true;
		LOG_DBG("%s: wake-up: aborted, in Power-down", dev->name);
		return -ECANCELED;
	}
	if (err == 0) {
		err = st25r3916_pm_action(dev, PM_DEVICE_ACTION_RESUME);
	}
	if (err != 0) {
		LOG_ERR("%s: wake-up: no way back to Ready mode (%d)", dev->name, err);
		return -EIO;
	}

	switch (ret) {
	case 0:
		LOG_DBG("%s: wake-up: %s%s", dev->name,
			((seen & ST25R3916_IRQ_WAM) != 0U) ? "amplitude " : "",
			((seen & ST25R3916_IRQ_WPH) != 0U) ? "phase" : "");
		return 0;
	case -EAGAIN:
	case -ECANCELED:
		LOG_DBG("%s: wake-up: %s", dev->name, (ret == -EAGAIN) ? "nothing" : "aborted");
		return ret;
	default:
		LOG_DBG("%s: wake-up: wait failed (%d)", dev->name, ret);
		return -EIO;
	}
}

int st25r3916_wake_up_finish(const struct device *dev)
{
	struct st25r3916_data *data = dev->data;
	int ret;

	if (!data->resume_due) {
		return 0;
	}
	ret = st25r3916_pm_action(dev, PM_DEVICE_ACTION_RESUME);
	if (ret != 0) {
		LOG_ERR("%s: wake-up: no way back to Ready mode (%d)", dev->name, ret);
		return -EIO;
	}
	return 0;
}
