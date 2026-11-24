/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Radio power: the one helper that takes and gives back the runtime PM
 * reference of a radio. A radio is powered only while the stack state needs
 * it. Without CONFIG_NFC_STACK_PM every function does nothing and returns 0.
 * On a node without runtime PM the functions also do nothing and return 0.
 *
 * All functions are for a thread only, never an interrupt, and may block for
 * the device's resume or suspend action.
 */

#ifndef NFC_STACK_CORE_POWER_H_
#define NFC_STACK_CORE_POWER_H_

#include <zephyr/device.h>
#include <zephyr/sys/util.h>

#ifdef CONFIG_NFC_STACK_PM

/**
 * @brief Take the runtime PM reference of a radio, which resumes it.
 *
 * Thread only. Blocks for the resume action.
 *
 * @param dev Radio device.
 *
 * @retval 0 on success, or when the node has no runtime PM.
 * @retval -EIO if the resume failed (the cause is in the debug log).
 */
int nfcs_power_get(const struct device *dev);

/**
 * @brief Give the reference back between two uses of the radio (between polls).
 *
 * With CONFIG_NFC_STACK_PM_DWELL_MS above 0 and CONFIG_PM_DEVICE_RUNTIME_ASYNC
 * the suspend is delayed by that time, and a get inside it cancels it.
 * Otherwise the radio is suspended before the call returns.
 *
 * Thread only. Blocks for the suspend action unless it is delayed.
 *
 * @param dev Radio device, with a reference taken by nfcs_power_get().
 *
 * @retval 0 on success, or when the node has no runtime PM.
 * @retval -EALREADY if no reference was counted: the caller holds none now.
 * @retval -EIO if the suspend failed; the reference stays counted (the cause
 *         is in the debug log).
 */
int nfcs_power_put(const struct device *dev);

/**
 * @brief Give the reference back at the end of a session (nfcs_stop()).
 *
 * The suspend is synchronous: the radio is in its suspended state when the
 * call returns, whatever the dwell time.
 *
 * Thread only. Blocks for the suspend action.
 *
 * @param dev Radio device, with a reference taken by nfcs_power_get().
 *
 * @retval 0 on success, or when the node has no runtime PM.
 * @retval -EALREADY if no reference was counted: the caller holds none now.
 * @retval -EIO if the suspend failed; the reference stays counted (the cause
 *         is in the debug log).
 */
int nfcs_power_put_now(const struct device *dev);

/**
 * @brief Suspend a radio whose last put may have left a delayed suspend pending.
 *
 * For a holder that does not keep the reference at stop. If the radio is in
 * the suspending state, takes a reference (which cancels the pending suspend)
 * and gives it back synchronously, so the radio is suspended on return.
 * Otherwise does nothing.
 *
 * Thread only. Blocks for the resume and suspend actions.
 *
 * @param dev Radio device.
 *
 * @retval 0 on success, when nothing was pending, or when the device has no PM.
 * @retval -EIO if the resume or the suspend failed (the cause is in the debug log).
 */
int nfcs_power_settle(const struct device *dev);

#else

static inline int nfcs_power_get(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 0;
}

static inline int nfcs_power_put(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 0;
}

static inline int nfcs_power_put_now(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 0;
}

static inline int nfcs_power_settle(const struct device *dev)
{
	ARG_UNUSED(dev);
	return 0;
}

#endif /* CONFIG_NFC_STACK_PM */

#endif /* NFC_STACK_CORE_POWER_H_ */
