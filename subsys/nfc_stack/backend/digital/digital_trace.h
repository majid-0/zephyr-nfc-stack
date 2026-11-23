/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) Reqs 7.1.1.1 and 7.1.1.2 (field off, field on)
 */

/**
 * @file
 * @brief Field trace of the digital backend, for a bench run.
 *
 * Internal to the stack. With CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE, one line
 * each time the backend switches its chip's field on or off, with the
 * chip, the reason and the result of the register write, in the log module
 * nfc_stack_digital_trace at debug level, whatever the level of the
 * backend's own module. Without the option the call is empty.
 */

#ifndef NFC_STACK_DIGITAL_TRACE_H_
#define NFC_STACK_DIGITAL_TRACE_H_

#include <stdbool.h>

#include <zephyr/device.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE)

/**
 * The field of @p chip was switched on (@p on) or off.
 *
 * @param chip The ST25R3916 chip device.
 * @param on true for on.
 * @param why What the backend was doing, a constant string.
 * @param err The result of the register write: 0, or the chip layer's code.
 */
void nfcs_digital_trace_field(const struct device *chip, bool on, const char *why, int err);

#else

static inline void nfcs_digital_trace_field(const struct device *chip, bool on, const char *why,
					    int err)
{
	ARG_UNUSED(chip);
	ARG_UNUSED(on);
	ARG_UNUSED(why);
	ARG_UNUSED(err);
}

#endif /* CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE */

#endif /* NFC_STACK_DIGITAL_TRACE_H_ */
