/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* The stop protocol, including a stop from a second thread. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "test_common.h"

#define HELPER_STACK_SIZE 2048
#define HELPER_DELAY      K_MSEC(20)

static K_THREAD_STACK_DEFINE(helper_stack, HELPER_STACK_SIZE);
static struct k_thread helper;
static int helper_ret;

static void stop_after_delay(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	k_sleep(HELPER_DELAY);
	helper_ret = nfcs_stop(&test_stack);
}

static void process_after_delay(void *p1, void *p2, void *p3)
{
	struct nfcs_event event;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	k_sleep(HELPER_DELAY);
	helper_ret = nfcs_process(&test_stack, &event, K_NO_WAIT);
}

static void run_helper(k_thread_entry_t entry)
{
	helper_ret = 1;
	k_thread_create(&helper, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack), entry, NULL,
			NULL, NULL, k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
}

ZTEST(stop, test_stop_needs_a_started_stack)
{
	zassert_equal(nfcs_stop(NULL), -EINVAL);
	zassert_equal(nfcs_stop(&test_stack), -EALREADY);
	zassert_equal(test_fake->aborts, 0U);
	zassert_equal(test_fake->stops, 0U);
}

ZTEST(stop, test_stop_from_the_pump_thread_idles_the_backend)
{
	struct nfcs_event event;

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_stop(&test_stack), 0);

	zassert_equal(test_fake->aborts, 1U);
	zassert_equal(test_fake->stops, 1U);
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EBUSY);
	zassert_equal(nfcs_stop(&test_stack), -EALREADY);
}

ZTEST(stop, test_stop_drops_an_active_target)
{
	test_start_with_target();

	zassert_equal(nfcs_stop(&test_stack), 0);
	zassert_equal(nfcs_rw_presence(&test_stack), -ENOTCONN);
}

ZTEST(stop, test_the_stack_can_be_started_again_after_a_stop)
{
	struct nfcs_event event;

	test_start_with_target();
	zassert_equal(nfcs_stop(&test_stack), 0);

	fake_backend_reset(test_fake);
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(test_fake->discovery_starts, 1U);
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EAGAIN);
}

ZTEST(stop, test_a_failing_backend_stop_is_reported_and_the_stack_is_stopped)
{
	test_fake->stop_ret = -EIO;

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_stop(&test_stack), -EIO);
	zassert_equal(nfcs_stop(&test_stack), -EALREADY);
}

ZTEST(stop, test_stop_from_another_thread_cancels_a_blocked_pump)
{
	struct nfcs_event event;
	int64_t start;

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	run_helper(stop_after_delay);

	start = k_uptime_get();
	zassert_equal(nfcs_process(&test_stack, &event, K_SECONDS(5)), -ECANCELED);
	zassert_true(k_uptime_get() - start < 1000);

	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, 0);

	/* The backend's stop ran exactly once, after the pump had left it. */
	zassert_equal(test_fake->aborts, 1U);
	zassert_equal(test_fake->stops, 1U);
	zassert_equal(test_fake->stops_while_busy, 0U);
	zassert_equal(atomic_get(&test_stack.in_backend), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EBUSY);
}

ZTEST(stop, test_a_pump_blocked_forever_is_released_by_stop)
{
	struct nfcs_event event;

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	run_helper(stop_after_delay);

	zassert_equal(nfcs_process(&test_stack, &event, K_FOREVER), -ECANCELED);
	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, 0);
	zassert_equal(test_fake->stops_while_busy, 0U);
}

ZTEST(stop, test_a_second_thread_in_the_stack_is_refused)
{
	struct nfcs_event event;

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	run_helper(process_after_delay);

	/* The pump is inside the backend while the helper tries to enter. */
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(100)), -EAGAIN);

	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, -EBUSY);
	zassert_equal(atomic_get(&test_stack.in_backend), 0);
}

ZTEST_SUITE(stop, NULL, NULL, test_before, NULL, NULL);
