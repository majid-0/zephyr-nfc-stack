/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* nfcs_rw_reactivate() and NFCS_RELEASE_FIELD_RESET in the core, on the fake backend. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "test_common.h"

ZTEST_SUITE(reactivate, NULL, NULL, test_before, NULL, NULL);

/* A backend without the op: -ENOTSUP, and the target stays active. */
ZTEST(reactivate, test_reactivate_needs_the_op)
{
	zassert_equal(nfcs_rw_reactivate(NULL), -EINVAL);
	zassert_equal(nfcs_rw_reactivate(&test_stack), -ENOTCONN);
	test_start_with_target();
	zassert_equal(nfcs_rw_reactivate(&test_stack), -ENOTSUP);
	zassert_equal(nfcs_rw_presence(&test_stack), test_fake->presence_ret);
}

/* The new release mode reaches the backend as it is. */
ZTEST(reactivate, test_field_reset_passed_on)
{
	test_start_with_target();
	zassert_ok(nfcs_rw_release(&test_stack, NFCS_RELEASE_FIELD_RESET));
	zassert_equal(test_fake->last_release, NFCS_RELEASE_FIELD_RESET);
	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_FIELD_RESET), -ENOTCONN);
}
