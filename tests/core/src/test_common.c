/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "test_common.h"

FAKE_BACKEND_DEFINE(test_backend);

NFCS_STACK_DEFINE(test_stack, &test_backend);

struct fake_backend *const test_fake = &test_backend_data;

const struct nfcs_discovery_cfg test_poll_a = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
};

const struct nfcs_backend_event test_evt_activated[1] = {
	{
		.type = NFCS_BE_EVT_ACTIVATED,
		.target = {.tech = NFCS_TECH_A, .protocol = NFCS_PROTO_T2T, .max_xfer = 64U},
	},
};

void test_before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&test_stack);
	fake_backend_reset(test_fake);
}

void test_start_with_target(void)
{
	struct nfcs_event event;

	test_fake->events = test_evt_activated;
	test_fake->event_count = ARRAY_SIZE(test_evt_activated);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
}
