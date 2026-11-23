/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) Reqs 7.1.1.1 and 7.1.1.2 (field off, field on)
 */

/*
 * The bench field trace (CONFIG_NFC_STACK_DIGITAL_FIELD_TRACE,
 * digital_trace.h): one line when the field goes on for a poll, one when it
 * goes off at stop, each with the result of the write.
 */

#include <zephyr/logging/log.h>

#include "common.h"
#include "log_capture.h"

ZTEST_SUITE(digital_field_trace, NULL, NULL, test_before, test_after, NULL);

static const uint8_t id4[] = {0x11, 0x22, 0x33, 0x44};

static size_t found(const char *w0, const char *w1)
{
	const char *const words[] = {w0, w1, NULL};

	return log_capture_find(LOG_LEVEL_DBG, "nfc_stack_digital_trace", words);
}

DTEST(digital_field_trace, test_field_on_and_off_logged)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	log_capture_clear();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	zassert_true(found("field on (poll)", ": 0") > 0U);

	log_capture_clear();
	zassert_ok(test_be.api->stop(&test_be));
	if (found("field off (ACTIVE)", ": 0") == 0U) {
		log_capture_dump();
		zassert_unreachable("no field-off line at stop");
	}
}
