/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Radio power: the runtime PM reference of a radio, taken and given back in
 * one place (power.h).
 */

#include <errno.h>
#include <stdbool.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>

#include "power.h"

LOG_MODULE_DECLARE(nfcs_l3_core, CONFIG_NFC_STACK_LOG_LEVEL);

int nfcs_power_get(const struct device *dev)
{
	int ret = pm_device_runtime_get(dev);

	if (ret < 0) {
		LOG_DBG("%s: runtime PM get: %d", dev->name, ret);
		return -EIO;
	}
	return 0;
}

/*
 * Give the reference back, with the suspend delayed when delayed is true. 0, -EALREADY when no
 * reference was counted, or -EIO.
 */
static int give(const struct device *dev, bool delayed)
{
	int ret;

	if (delayed) {
		ret = pm_device_runtime_put_async(dev, K_MSEC(CONFIG_NFC_STACK_PM_DWELL_MS));
	} else {
		ret = pm_device_runtime_put(dev);
	}
	if (ret == -EALREADY) {
		/* Someone else gave the reference back: none is counted for the radio now. */
		LOG_DBG("%s: runtime PM put: no reference was counted", dev->name);
		return -EALREADY;
	}
	if (ret < 0) {
		/* A failed suspend keeps the reference counted (Zephyr's runtime_suspend()). */
		LOG_DBG("%s: runtime PM put: %d", dev->name, ret);
		return -EIO;
	}
	return 0;
}

int nfcs_power_put(const struct device *dev)
{
	return give(dev, IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME_ASYNC) &&
				 (CONFIG_NFC_STACK_PM_DWELL_MS > 0));
}

int nfcs_power_put_now(const struct device *dev)
{
	return give(dev, false);
}

int nfcs_power_settle(const struct device *dev)
{
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;
	int ret;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME_ASYNC)) {
		return 0;
	}
	ret = pm_device_state_get(dev, &state);
	if (ret == -ENOSYS) {
		/* The device has no PM: nothing can be pending. */
		return 0;
	}
	if (ret < 0) {
		LOG_DBG("%s: runtime PM state: %d", dev->name, ret);
		return -EIO;
	}
	if (state != PM_DEVICE_STATE_SUSPENDING) {
		return 0;
	}
	/* A get cancels the pending suspend; the synchronous put then suspends at once. */
	ret = nfcs_power_get(dev);
	if (ret < 0) {
		return ret;
	}
	return (give(dev, false) == 0) ? 0 : -EIO;
}
