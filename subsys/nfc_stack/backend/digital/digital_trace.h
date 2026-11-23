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
 * each time the backend switches its radio's field on or off, with the
 * radio handle, the reason and the result of nfcs_rf_field() (at stop, of
 * nfcs_rf_release(), which switches the field off), in the log module
 * nfc_stack_digital_trace at debug level, whatever the level of the
 * backend's own module. Without the option the call is empty.
 */

#ifndef NFC_STACK_DIGITAL_TRACE_H_
#define NFC_STACK_DIGITAL_TRACE_H_

#include <stdbool.h>

#include <zephyr/sys/util.h>

struct nfcs_rf;

#if defined(CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE)

/**
 * The field of @p rf was switched on (@p on) or off.
 *
 * @param rf The radio whose field changed.
 * @param on true for on.
 * @param why What the backend was doing, a constant string.
 * @param err The result of nfcs_rf_field(), or at stop of the release: 0, or an error code.
 */
void nfcs_digital_trace_field(const struct nfcs_rf *rf, bool on, const char *why, int err);

#else

static inline void nfcs_digital_trace_field(const struct nfcs_rf *rf, bool on, const char *why,
					    int err)
{
	ARG_UNUSED(rf);
	ARG_UNUSED(on);
	ARG_UNUSED(why);
	ARG_UNUSED(err);
}

#endif /* CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE */

#endif /* NFC_STACK_DIGITAL_TRACE_H_ */
