/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Stopping card emulation: during a wait, from the pump, from another thread while idle. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "common.h"

#define HELPER_STACK_SIZE 2048
#define HELPER_DELAY      K_MSEC(20)

static uint8_t mem[64];
NFCS_CE_T2T_DEFINE(stop_tag, &ce_id_t2t, mem, sizeof(mem), false);
static const struct nfcs_discovery_cfg cfg = {.listen = &stop_tag};

static const uint8_t read0[2] = {0x30, 0x00};

static K_THREAD_STACK_DEFINE(helper_stack, HELPER_STACK_SIZE);
static struct k_thread helper;
static int helper_ret;

static void stop_after_delay(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	k_sleep(HELPER_DELAY);
	helper_ret = nfcs_stop(&ce_stack);
}

static void stop_now(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	helper_ret = nfcs_stop(&ce_stack);
}

static void run_helper(k_thread_entry_t entry)
{
	helper_ret = 1;
	k_thread_create(&helper, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack), entry, NULL,
			NULL, NULL, k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
}

static void restart_and_read(void)
{
	bool left;

	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	zassert_not_null(ce_frame(&ce_stack, read0, 16U, &left));
}

ZTEST(ce_stop, test_stop_during_a_wait_releases_the_radio)
{
	struct nfcs_event evt;

	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	run_helper(stop_after_delay);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_FOREVER), -ECANCELED);
	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, 0);
	zassert_false(ce_fake.claimed, "the pump did not release the radio");
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_OFF);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EBUSY);
	restart_and_read();
}

ZTEST(ce_stop, test_stop_from_the_pump_releases_the_radio)
{
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_activate(&ce_stack);
	zassert_equal(nfcs_stop(&ce_stack), 0);
	zassert_false(ce_fake.claimed);
	zassert_equal(nfcs_stop(&ce_stack), -EALREADY);
	restart_and_read();
}

ZTEST(ce_stop, test_stop_from_another_thread_while_idle_releases_the_radio)
{
	struct nfcs_event evt;

	/* Idle after a start: the stopping thread takes the claim and releases. */
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	run_helper(stop_now);
	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, 0);
	zassert_false(ce_fake.claimed, "the stop returned with the radio claimed");
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_OFF, "the identity is still presented");
	zassert_equal(ce_fake.handovers, 1U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EBUSY);
	zassert_false(ce_fake.claimed);
	restart_and_read();

	/* Idle while activated, between two frames: the same. */
	run_helper(stop_now);
	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, 0);
	zassert_false(ce_fake.claimed);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_OFF);
	zassert_equal(ce_fake.handovers, 2U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EBUSY);
	restart_and_read();
}

ZTEST(ce_stop, test_a_release_that_fails_is_reported)
{
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_RELEASE, -EIO);
	zassert_equal(nfcs_stop(&ce_stack), -EIO);
	zassert_false(ce_fake.claimed, "released all the same (rf.h)");
	restart_and_read();
}

ZTEST_SUITE(ce_stop, NULL, NULL, ce_before, ce_after, NULL);
