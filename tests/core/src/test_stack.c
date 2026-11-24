/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Start, discovery and events. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "test_common.h"

ZTEST(stack, test_start_rejects_bad_arguments)
{
	const struct nfcs_discovery_cfg nothing = {0};
	const struct nfcs_discovery_cfg unknown = {.poll_techs = BIT(NFCS_TECH_COUNT)};

	zassert_equal(nfcs_start(NULL, &test_poll_a), -EINVAL);
	zassert_equal(nfcs_start(&test_stack, NULL), -EINVAL);
	zassert_equal(nfcs_start(&test_stack, &nothing), -EINVAL);
	zassert_equal(nfcs_start(&test_stack, &unknown), -EINVAL);
	zassert_equal(test_fake->discovery_starts, 0U);
}

ZTEST(stack, test_start_arms_discovery_once)
{
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(test_fake->discovery_starts, 1U);
	zassert_equal(test_fake->last_poll_techs, NFCS_TECH_BIT(NFCS_TECH_A));

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), -EALREADY);
	zassert_equal(test_fake->discovery_starts, 1U);
}

ZTEST(stack, test_start_refuses_a_technology_the_backend_lacks)
{
	const struct nfcs_discovery_cfg poll_v = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_V)};

	test_fake->caps.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A);

	zassert_equal(nfcs_start(&test_stack, &poll_v), -ENOTSUP);
	zassert_equal(test_fake->discovery_starts, 0U);

	/* A failed start leaves the stack startable. */
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
}

ZTEST(stack, test_a_failed_backend_start_is_reported_and_retryable)
{
	test_fake->discovery_start_ret = -EIO;
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), -EIO);

	test_fake->discovery_start_ret = 0;
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
}

ZTEST(stack, test_process_needs_a_started_stack)
{
	struct nfcs_event event;

	zassert_equal(nfcs_process(NULL, &event, K_MSEC(1)), -EINVAL);
	zassert_equal(nfcs_process(&test_stack, NULL, K_MSEC(1)), -EINVAL);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(1)), -EBUSY);
}

ZTEST(stack, test_process_times_out_with_nothing_to_report)
{
	struct nfcs_event event;
	int64_t start;

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);

	start = k_uptime_get();
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(50)), -EAGAIN);
	zassert_true(k_uptime_get() - start >= 50);

	/* State is unchanged: the next call waits again. */
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EAGAIN);
}

ZTEST(stack, test_process_reports_an_activated_target)
{
	struct nfcs_event event = {0};

	test_fake->events = test_evt_activated;
	test_fake->event_count = ARRAY_SIZE(test_evt_activated);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);

	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
	zassert_not_null(event.target);
	zassert_equal(event.target->tech, NFCS_TECH_A);
	zassert_equal(event.target->protocol, NFCS_PROTO_T2T);
	zassert_equal(event.target->max_xfer, 64U);
}

/*
 * The NFC-B activation data of the active target is read with nfcs_target_nfcb(); a target of
 * another technology has none.
 */
ZTEST(stack, test_the_active_nfc_b_target_has_its_activation_data)
{
	static const struct nfcs_backend_event events[] = {{
		.type = NFCS_BE_EVT_ACTIVATED,
		.target = {.tech = NFCS_TECH_B, .protocol = NFCS_PROTO_ISO_DEP, .max_xfer = 256U},
		.nfcb = {.sensb_res = {0x01, 0x02, 0x03, 0x04, 0xA0, 0xA1, 0xA2, 0xA3, 0x00, 0x71,
				       0x81},
			 .sensb_res_len = 11U,
			 .attrib_res = {0x30},
			 .attrib_res_len = 1U},
	}};
	const struct nfcs_nfcb_params *b;
	struct nfcs_event event = {0};

	test_fake->events = events;
	test_fake->event_count = ARRAY_SIZE(events);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);
	zassert_equal(event.target->tech, NFCS_TECH_B);
	zassert_equal(event.target->protocol, NFCS_PROTO_ISO_DEP);

	b = nfcs_target_nfcb(event.target);
	zassert_not_null(b);
	zassert_equal(b->sensb_res_len, 11U);
	zassert_equal(b->sensb_res[0], 0x01U);
	zassert_equal(b->sensb_res[10], 0x81U);
	zassert_equal(b->attrib_res_len, 1U);
	zassert_equal(b->attrib_res[0], 0x30U);
	zassert_is_null(nfcs_target_nfca(event.target));
	zassert_is_null(nfcs_target_nfcb(NULL));
}

ZTEST(stack, test_a_target_of_another_technology_has_no_nfc_b_data)
{
	test_start_with_target();

	zassert_is_null(nfcs_target_nfcb(&test_stack.target));
}

ZTEST(stack, test_process_is_refused_while_a_target_is_active)
{
	struct nfcs_event event;

	test_start_with_target();

	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(1)), -EBUSY);
}

ZTEST(stack, test_process_takes_the_first_of_several_targets)
{
	static const struct nfcs_backend_event events[] = {
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 2U},
		{
			.type = NFCS_BE_EVT_ACTIVATED,
			.target = {.tech = NFCS_TECH_A,
				   .protocol = NFCS_PROTO_ISO_DEP,
				   .max_xfer = 256U},
		},
	};
	struct nfcs_event event;

	test_fake->events = events;
	test_fake->event_count = ARRAY_SIZE(events);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);

	zassert_equal(test_fake->selects, 1U);
	zassert_equal(test_fake->last_select, 0U);
	zassert_equal(event.target->protocol, NFCS_PROTO_ISO_DEP);
}

ZTEST(stack, test_process_reports_a_failed_selection)
{
	static const struct nfcs_backend_event events[] = {
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 2U},
	};
	struct nfcs_event event;

	test_fake->events = events;
	test_fake->event_count = ARRAY_SIZE(events);
	test_fake->select_ret = -ETIMEDOUT;

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), -ETIMEDOUT);
}

ZTEST(stack, test_process_skips_a_stray_deactivation)
{
	static const struct nfcs_backend_event events[] = {
		{.type = NFCS_BE_EVT_DEACTIVATED},
	};
	struct nfcs_event event;

	test_fake->events = events;
	test_fake->event_count = ARRAY_SIZE(events);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), -EAGAIN);
	zassert_equal(test_fake->next_event, 1U);
}

ZTEST(stack, test_process_treats_an_unexpected_backend_event_as_a_chip_fault)
{
	static const struct nfcs_backend_event listen_events[] = {
		{.type = NFCS_BE_EVT_LISTEN_ACTIVATED},
	};
	static const struct nfcs_backend_event empty_discovery[] = {
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 0U},
	};
	struct nfcs_event event;

	test_fake->events = listen_events;
	test_fake->event_count = ARRAY_SIZE(listen_events);
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), -EIO);

	zassert_equal(nfcs_stop(&test_stack), 0);
	fake_backend_reset(test_fake);

	test_fake->events = empty_discovery;
	test_fake->event_count = ARRAY_SIZE(empty_discovery);
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), -EIO);
	zassert_equal(test_fake->selects, 0U);
}

ZTEST_SUITE(stack, NULL, NULL, test_before, NULL, NULL);
