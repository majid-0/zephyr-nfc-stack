/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Zephyr device runtime power management (pm_device_runtime_put(): a suspend action that
 *          fails leaves the usage count as it was before the put)
 */

/*
 * Test support: a device whose runtime PM suspend fails on request. The device's PM action is
 * wrapped; while a failure is armed, the SUSPEND action returns -EIO without reaching the driver,
 * so the put that asked for it fails and Zephyr keeps the usage count. Header only: one device
 * per test image.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_PM_FAULT_H_
#define NFC_STACK_TESTS_SUPPORT_PM_FAULT_H_

#include <errno.h>
#include <stdbool.h>

#include <zephyr/device.h>
#include <zephyr/pm/device.h>

#if defined(CONFIG_PM_DEVICE)

static pm_device_action_cb_t pm_fault_real;
static bool pm_fault_armed;

static inline int pm_fault_action(const struct device *dev, enum pm_device_action action)
{
	if (pm_fault_armed && (action == PM_DEVICE_ACTION_SUSPEND)) {
		return -EIO;
	}
	return pm_fault_real(dev, action);
}

/* Fail every suspend of @p dev from now until pm_fault_clear(). */
static inline void pm_fault_arm(const struct device *dev)
{
	if (pm_fault_real == NULL) {
		pm_fault_real = dev->pm_base->action_cb;
		dev->pm_base->action_cb = pm_fault_action;
	}
	pm_fault_armed = true;
}

/* Suspends reach the driver again. */
static inline void pm_fault_clear(void)
{
	pm_fault_armed = false;
}

#endif /* CONFIG_PM_DEVICE */

#endif /* NFC_STACK_TESTS_SUPPORT_PM_FAULT_H_ */
