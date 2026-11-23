/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* NFCS_STACK_DT_DEFINE(): what a stack runs on, picked by name at link time. */

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/ztest.h>

#include "common.h"

NFCS_RF_DT_EXTERN(DT_NODELABEL(ce_radio))
extern const struct nfcs_backend NFCS_BACKEND_DT_NAME(DT_NODELABEL(ce_both));

static const struct nfcs_discovery_cfg poll_a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

ZTEST(ce_dt, test_a_node_with_only_a_radio_gets_a_stack_on_the_radio)
{
	zassert_equal_ptr(ce_stack.rf, NFCS_RF_DT_GET(DT_NODELABEL(ce_radio)));
	zassert_is_null(ce_stack.backend);
}

ZTEST(ce_dt, test_a_node_with_a_backend_gets_a_stack_on_the_backend)
{
	zassert_equal_ptr(ce_both_stack.backend, &NFCS_BACKEND_DT_NAME(DT_NODELABEL(ce_both)));
	zassert_equal(nfcs_start(&ce_both_stack, &poll_a), 0);
	zassert_equal(ce_both_fake->discovery_starts, 1U);
	zassert_equal(nfcs_stop(&ce_both_stack), 0);
	zassert_equal(ce_both_fake->stops, 1U);
}

ZTEST(ce_dt, test_a_node_with_neither_cannot_start)
{
	zassert_is_null(ce_bare_stack.backend);
	zassert_is_null(ce_bare_stack.rf);
	zassert_equal(nfcs_start(&ce_bare_stack, &poll_a), -ENODEV);
	zassert_equal(nfcs_stop(&ce_bare_stack), -EALREADY);
}

ZTEST(ce_dt, test_a_stack_on_a_radio_does_not_poll)
{
	zassert_equal(nfcs_start(&ce_stack, &poll_a), -ENOTSUP);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
	zassert_equal(nfcs_stop(&ce_stack), -EALREADY);
}

ZTEST_SUITE(ce_dt, NULL, NULL, ce_before, ce_after, NULL);
