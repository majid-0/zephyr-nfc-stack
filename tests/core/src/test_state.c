/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* The core state table: which transition and which call is legal where. */

#include <errno.h>

#include <zephyr/ztest.h>
#include <zephyr/sys/util.h>

#include "stack_priv.h"
#include "test_common.h"
#include "xfer_script.h"

#define S(x) ((uint32_t)BIT(NFCS_STATE_##x))

/* The test's own copy of the states each state may go to. */
static const uint32_t expected_to[NFCS_STATE_COUNT] = {
	[NFCS_STATE_STOPPED] = S(DISCOVERING) | S(LISTENING),
	[NFCS_STATE_DISCOVERING] = S(CANDIDATES) | S(ACTIVE) | S(FAULT) | S(STOPPING),
	[NFCS_STATE_CANDIDATES] = S(ACTIVE) | S(DISCOVERING) | S(FAULT) | S(STOPPING),
	[NFCS_STATE_ACTIVE] = S(DISCOVERING) | S(FAULT) | S(STOPPING),
	[NFCS_STATE_LISTENING] = S(CE_ACTIVE) | S(FAULT) | S(STOPPING),
	[NFCS_STATE_CE_ACTIVE] = S(LISTENING) | S(FAULT) | S(STOPPING),
	[NFCS_STATE_FAULT] = S(STOPPING),
	[NFCS_STATE_STOPPING] = S(STOPPED),
};

/* The test's own copy of the states each call is legal in. */
static const uint32_t expected_in[NFCS_CALL_COUNT] = {
	[NFCS_CALL_START] = S(STOPPED),
	[NFCS_CALL_STOP] =
		S(DISCOVERING) | S(CANDIDATES) | S(ACTIVE) | S(LISTENING) | S(CE_ACTIVE) | S(FAULT),
	[NFCS_CALL_PROCESS] = S(DISCOVERING) | S(CANDIDATES) | S(LISTENING) | S(CE_ACTIVE),
	[NFCS_CALL_RW] = S(DISCOVERING) | S(CANDIDATES) | S(ACTIVE),
	[NFCS_CALL_CONFIG] = S(STOPPED),
	[NFCS_CALL_SELECT] = S(CANDIDATES),
};

static struct nfcs_stack s;

ZTEST(state, test_the_stack_starts_stopped)
{
	const struct nfcs_stack fresh = {0};

	zassert_equal(nfcs_state_get(&fresh), NFCS_STATE_STOPPED);
}

ZTEST(state, test_the_setter_accepts_exactly_the_transitions_of_the_table)
{
	for (int from = 0; from < (int)NFCS_STATE_COUNT; from++) {
		for (int to = 0; to < (int)NFCS_STATE_COUNT; to++) {
			const bool expected = (from == to) || ((expected_to[from] & BIT(to)) != 0U);
			int ret;

			s.state = (uint8_t)from;
			ret = nfcs_state_set(&s, (enum nfcs_state)to);

			if (expected) {
				zassert_equal(ret, 0, "%d -> %d", from, to);
				zassert_equal((int)nfcs_state_get(&s), to, "%d -> %d", from, to);
			} else {
				zassert_equal(ret, -EBUSY, "%d -> %d", from, to);
				zassert_equal((int)nfcs_state_get(&s), from, "%d -> %d", from, to);
			}
		}
	}
}

ZTEST(state, test_an_out_of_range_state_is_refused)
{
	s.state = (uint8_t)NFCS_STATE_DISCOVERING;

	zassert_equal(nfcs_state_set(&s, NFCS_STATE_COUNT), -EINVAL);
	zassert_equal(nfcs_state_get(&s), NFCS_STATE_DISCOVERING);
}

ZTEST(state, test_one_table_says_which_call_is_legal_in_which_state)
{
	for (int state = 0; state < (int)NFCS_STATE_COUNT; state++) {
		s.state = (uint8_t)state;

		for (int call = 0; call < (int)NFCS_CALL_COUNT; call++) {
			const bool expected = (expected_in[call] & BIT(state)) != 0U;

			zassert_equal(nfcs_state_allows(&s, (enum nfcs_call)call), expected,
				      "state %d call %d", state, call);
		}
		zassert_false(nfcs_state_allows(&s, NFCS_CALL_COUNT), "state %d", state);
	}
}

ZTEST_SUITE(state, NULL, NULL, NULL, NULL, NULL);

/* The state of a stack on the fake backend, call by call. */

static const uint8_t cmd[] = {0x30, 0x04};

ZTEST(state_stack, test_the_calls_move_the_stack_through_its_states)
{
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED);
	test_start_with_target();
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_ACTIVE);
	zassert_ok(nfcs_rw_release(&test_stack, NFCS_RELEASE_SLEEP));
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_DISCOVERING);
	zassert_ok(nfcs_stop(&test_stack));
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED, "set at the end of a stop");
}

ZTEST(state_stack, test_a_failing_stop_still_ends_stopped)
{
	test_fake->stop_ret = -EIO;
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_stop(&test_stack), -EIO);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED);
}

ZTEST(state_stack, test_a_failed_start_stays_stopped)
{
	test_fake->discovery_start_ret = -EIO;
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), -EIO);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED, "no FAULT before a start");
}

/* After -EIO only nfcs_stop() is legal; nfcs_start() then works (stack.h, "After -EIO"). */
static void expect_fault_then_restart(void)
{
	uint8_t rx[8];
	struct nfcs_xfer xfer = {.tx = cmd,
				 .tx_len = sizeof(cmd),
				 .rx = rx,
				 .rx_cap = sizeof(rx),
				 .timeout = K_MSEC(10)};
	struct nfcs_event event;

	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_FAULT);
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EBUSY);
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -EBUSY);
	zassert_equal(nfcs_rw_presence(&test_stack), -EBUSY);
	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP), -EBUSY);
	zassert_is_null(nfcs_target_nfca(&test_stack.target));
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), -EALREADY);
	zassert_equal(test_fake->exchanges, 0U, "nothing reached the backend in FAULT");

	zassert_ok(nfcs_stop(&test_stack));
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_STOPPED);
	fake_backend_reset(test_fake);
	test_start_with_target();
}

ZTEST(state_stack, test_an_eio_of_process_faults_the_stack)
{
	static const struct nfcs_backend_event bad[] = {
		{.type = NFCS_BE_EVT_LISTEN_ACTIVATED},
	};
	struct nfcs_event event;

	test_fake->events = bad;
	test_fake->event_count = ARRAY_SIZE(bad);
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), -EIO);
	expect_fault_then_restart();
}

ZTEST(state_stack, test_an_eio_of_an_exchange_faults_the_stack)
{
	static const struct nfcs_script_step steps[] = {
		{.tx = cmd, .tx_len = sizeof(cmd), .ret = -EIO},
	};
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 64U);
	uint8_t rx[8];
	struct nfcs_xfer xfer = {.tx = cmd,
				 .tx_len = sizeof(cmd),
				 .rx = rx,
				 .rx_cap = sizeof(rx),
				 .timeout = K_MSEC(10)};

	test_start_with_target();
	test_fake->script = &script;
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -EIO);
	test_fake->script = NULL;
	test_fake->exchanges = 0U;
	expect_fault_then_restart();
}

ZTEST_SUITE(state_stack, NULL, NULL, test_before, NULL, NULL);
