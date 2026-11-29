/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) Reqs 7.1.1.1 and 7.1.1.2 (field off, field on)
 */

/* Field trace of the digital backend; see digital_trace.h. */

#include <zephyr/logging/log.h>

#include "digital_trace.h"
#include "rf_provider.h"

/* Always at debug level: the option is the switch (digital_trace.h). */
LOG_MODULE_REGISTER(nfcs_l2_digital_trace, LOG_LEVEL_DBG);

void nfcs_digital_trace_field(const struct nfcs_rf *rf, bool on, const char *why, int err)
{
	LOG_DBG("radio %p: field %s (%s): %d", (const void *)rf, on ? "on" : "off", why, err);
}
