/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* The event listener and the frame tap of stack.h, on the fake backend. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "test_common.h"

struct seen {
	unsigned int calls;
	enum nfcs_event_type type;
	const struct nfcs_target *target;
	void *user;
	k_tid_t thread;
	/* Whether the stack was inside its backend during the call. */
	atomic_val_t in_backend;
};

static struct seen seen;

static void on_event(const struct nfcs_event *event, void *user)
{
	seen.calls++;
	seen.type = event->type;
	seen.target = event->target;
	seen.user = user;
	seen.thread = k_current_get();
	seen.in_backend = atomic_get(&test_stack.in_backend);
}

static void tap(void *user, bool tx, const uint8_t *data, size_t bits, uint32_t rx_status)
{
	ARG_UNUSED(user);
	ARG_UNUSED(tx);
	ARG_UNUSED(data);
	ARG_UNUSED(bits);
	ARG_UNUSED(rx_status);
}

static void event_tap_before(void *f)
{
	test_before(f);
	memset(&seen, 0, sizeof(seen));
}

static void event_tap_after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_stop(&test_stack);
	zassert_ok(nfcs_set_event_cb(&test_stack, NULL, NULL));
}

ZTEST_SUITE(event_tap, NULL, NULL, event_tap_before, event_tap_after, NULL);

/* The listener gets the event nfcs_process() returns, in the pump, outside the backend. */
ZTEST(event_tap, test_event_cb_sees_each_event)
{
	struct nfcs_event event;
	int user;

	zassert_ok(nfcs_set_event_cb(&test_stack, on_event, &user));
	test_fake->events = test_evt_activated;
	test_fake->event_count = ARRAY_SIZE(test_evt_activated);
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_ok(nfcs_process(&test_stack, &event, K_MSEC(10)));

	zassert_equal(seen.calls, 1U);
	zassert_equal(seen.type, NFCS_EVT_TARGET_FOUND);
	zassert_equal_ptr(seen.target, event.target);
	zassert_equal_ptr(seen.user, &user);
	zassert_equal_ptr(seen.thread, k_current_get());
	zassert_equal(seen.in_backend, 0);
}

/* No event, no call: a wait that ends with -EAGAIN reports nothing. */
ZTEST(event_tap, test_event_cb_not_called_without_event)
{
	struct nfcs_event event;

	zassert_ok(nfcs_set_event_cb(&test_stack, on_event, NULL));
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(5)), -EAGAIN);
	zassert_equal(seen.calls, 0U);
}

/* Cleared, it is not called; it stays set over a stop and a start. */
ZTEST(event_tap, test_event_cb_set_and_cleared)
{
	struct nfcs_event event;

	zassert_ok(nfcs_set_event_cb(&test_stack, on_event, NULL));
	test_start_with_target();
	zassert_equal(seen.calls, 1U);
	zassert_ok(nfcs_stop(&test_stack));
	fake_backend_reset(test_fake);
	test_start_with_target();
	zassert_equal(seen.calls, 2U);
	zassert_ok(nfcs_stop(&test_stack));

	zassert_ok(nfcs_set_event_cb(&test_stack, NULL, NULL));
	fake_backend_reset(test_fake);
	test_fake->events = test_evt_activated;
	test_fake->event_count = ARRAY_SIZE(test_evt_activated);
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_ok(nfcs_process(&test_stack, &event, K_MSEC(10)));
	zassert_equal(seen.calls, 2U);
}

ZTEST(event_tap, test_event_cb_arguments_and_state)
{
	zassert_equal(nfcs_set_event_cb(NULL, on_event, NULL), -EINVAL);
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_set_event_cb(&test_stack, on_event, NULL), -EBUSY);
	zassert_equal(nfcs_set_event_cb(&test_stack, NULL, NULL), -EBUSY);
}

/* A backend without a tap: -ENOTSUP to set one, 0 to clear. */
ZTEST(event_tap, test_frame_tap_needs_a_backend_with_one)
{
	zassert_equal(nfcs_set_frame_tap(NULL, tap, NULL), -EINVAL);
	zassert_equal(nfcs_set_frame_tap(&test_stack, tap, NULL), -ENOTSUP);
	zassert_ok(nfcs_set_frame_tap(&test_stack, NULL, NULL));
	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_set_frame_tap(&test_stack, tap, NULL), -EBUSY);
	zassert_equal(nfcs_set_frame_tap(&test_stack, NULL, NULL), -EBUSY);
}
