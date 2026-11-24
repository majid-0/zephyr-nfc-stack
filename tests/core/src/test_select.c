/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Several targets in the field: manual selection, the candidates, and the automatic choice. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "stack_priv.h"
#include "test_common.h"
#include "xfer_script.h"

#define PROTO(p) ((uint8_t)BIT(NFCS_PROTO_##p))

/* Three targets of three kinds, as a backend lists them. */
static const struct nfcs_candidate cands3[3] = {
	{
		.tech = NFCS_TECH_A,
		.id = {0x01, 0x02, 0x03, 0x04},
		.id_len = 4U,
		.nfca = {.sens_res = {0x44, 0x00}, .sel_res = 0x00},
		.protocols = PROTO(T2T),
	},
	{
		.tech = NFCS_TECH_A,
		.id = {0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17},
		.id_len = 7U,
		.nfca = {.sens_res = {0x44, 0x03}, .sel_res = 0x20},
		.protocols = PROTO(ISO_DEP) | PROTO(T3T),
	},
	{
		.tech = NFCS_TECH_F,
		.id = {0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28},
		.id_len = 8U,
		.protocols = PROTO(T3T),
	},
};

static const struct nfcs_backend_event found3[] = {
	{.type = NFCS_BE_EVT_DISCOVERED, .count = 3U},
	{
		.type = NFCS_BE_EVT_ACTIVATED,
		.target = {.tech = NFCS_TECH_A, .protocol = NFCS_PROTO_T2T, .max_xfer = 64U},
	},
};

static const struct nfcs_discovery_cfg poll_manual = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
	.flags = NFCS_DISCOVERY_SELECT_MANUAL,
};

/* Start in manual mode with @p events and three candidates; consume TARGETS_FOUND. */
static void start_manual(const struct nfcs_backend_event *events, size_t n)
{
	struct nfcs_event event = {0};

	test_fake->events = events;
	test_fake->event_count = n;
	test_fake->cands = cands3;
	test_fake->cand_count = ARRAY_SIZE(cands3);

	zassert_ok(nfcs_start(&test_stack, &poll_manual));
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);
	zassert_equal(event.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(event.count, 3U);
	zassert_is_null(event.target);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_CANDIDATES);
}

ZTEST(select, test_manual_mode_lists_selects_and_runs_a_session)
{
	static const uint8_t cmd[] = {0x30, 0x04};
	static const uint8_t answer[] = {0xAA};
	static const struct nfcs_script_step steps[] = {
		{.tx = cmd, .tx_len = sizeof(cmd), .rx = answer, .rx_len = sizeof(answer)},
	};
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 64U);
	struct nfcs_candidate out[3];
	const struct nfcs_target *target = NULL;
	struct nfcs_event event;
	uint8_t rx[4];
	struct nfcs_xfer xfer = {.tx = cmd,
				 .tx_len = sizeof(cmd),
				 .rx = rx,
				 .rx_cap = sizeof(rx),
				 .timeout = K_MSEC(10)};
	size_t count = 0U;

	start_manual(found3, ARRAY_SIZE(found3));
	zassert_equal(test_fake->discovery_flags, NFCS_DISCOVERY_SELECT_MANUAL);
	zassert_equal(test_fake->selects, 0U, "the application chooses");

	zassert_ok(nfcs_targets(&test_stack, out, ARRAY_SIZE(out), &count));
	zassert_equal(count, 3U);
	zassert_mem_equal(out, cands3, sizeof(cands3));

	zassert_ok(nfcs_select(&test_stack, 2U, NFCS_PROTO_T3T, K_MSEC(10), &target));
	zassert_equal(test_fake->last_select, 2U);
	zassert_equal(test_fake->last_select_protocol, NFCS_PROTO_T3T);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_ACTIVE);
	zassert_equal(target, &test_stack.target);
	zassert_equal(target->protocol, NFCS_PROTO_T2T);
	zassert_equal(target->max_xfer, 64U);

	test_fake->script = &script;
	zassert_ok(nfcs_rw_exchange(&test_stack, &xfer));
	zassert_equal(xfer.rx_len, 1U);
	test_fake->script = NULL;

	zassert_ok(nfcs_rw_release(&test_stack, NFCS_RELEASE_SLEEP));
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_DISCOVERING);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(1)), -EAGAIN);
}

ZTEST(select, test_manual_mode_reports_one_target_too)
{
	static const struct nfcs_backend_event one[] = {
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 1U},
	};
	struct nfcs_event event = {0};

	test_fake->events = one;
	test_fake->event_count = ARRAY_SIZE(one);
	test_fake->cands = cands3;
	test_fake->cand_count = 1U;

	zassert_ok(nfcs_start(&test_stack, &poll_manual));
	zassert_ok(nfcs_process(&test_stack, &event, K_MSEC(10)));
	zassert_equal(event.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(event.count, 1U);
}

ZTEST(select, test_a_choice_not_made_returns_to_discovery)
{
	const struct nfcs_target *target = NULL;
	struct nfcs_event event;

	start_manual(found3, 1U);

	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(1)), -EAGAIN);
	zassert_equal(test_fake->selects, 0U);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_DISCOVERING);
	zassert_equal(nfcs_select(&test_stack, 0U, NFCS_PROTO_T2T, K_MSEC(1), &target), -EBUSY);
}

ZTEST(select, test_bad_arguments_and_a_refused_protocol_leave_the_candidates)
{
	struct nfcs_candidate out[3];
	const struct nfcs_target *target = NULL;
	size_t count = 0U;

	start_manual(found3, ARRAY_SIZE(found3));

	zassert_equal(nfcs_targets(&test_stack, out, 1U, &count), -EMSGSIZE);
	zassert_equal(count, 3U);
	zassert_mem_equal(&out[0], &cands3[0], sizeof(cands3[0]));
	zassert_equal(nfcs_targets(&test_stack, NULL, 3U, &count), -EINVAL);
	zassert_equal(nfcs_targets(&test_stack, out, 0U, &count), -EINVAL);
	zassert_equal(nfcs_targets(&test_stack, out, 3U, NULL), -EINVAL);
	zassert_equal(nfcs_select(&test_stack, 0U, NFCS_PROTO_T2T, K_MSEC(1), NULL), -EINVAL);

	zassert_equal(nfcs_select(&test_stack, 3U, NFCS_PROTO_T2T, K_MSEC(1), &target), -EINVAL);
	zassert_equal(test_fake->selects, 0U, "the core checks the index");
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_CANDIDATES);

	/* Candidate 0 offers a Type 2 tag only. */
	zassert_equal(nfcs_select(&test_stack, 0U, NFCS_PROTO_ISO_DEP, K_MSEC(1), &target),
		      -EINVAL);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_CANDIDATES);

	zassert_ok(nfcs_select(&test_stack, 0U, NFCS_PROTO_T2T, K_MSEC(10), &target));
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_ACTIVE);
}

/* Calls of the candidates in a state that holds none. */
static void expect_busy(void)
{
	struct nfcs_candidate out[3];
	const struct nfcs_target *target = NULL;
	size_t count = 0U;

	zassert_equal(nfcs_targets(&test_stack, out, ARRAY_SIZE(out), &count), -EBUSY);
	zassert_equal(nfcs_select(&test_stack, 0U, NFCS_PROTO_T2T, K_MSEC(1), &target), -EBUSY);
	zassert_equal(test_fake->selects, 0U);
}

/* The exchange of a session finds no active target while the candidates wait. */
static void expect_rw_notconn(void)
{
	static const uint8_t cmd[] = {0x30, 0x04};
	uint8_t rx[4];
	struct nfcs_xfer xfer = {.tx = cmd,
				 .tx_len = sizeof(cmd),
				 .rx = rx,
				 .rx_cap = sizeof(rx),
				 .timeout = K_MSEC(10)};

	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -ENOTCONN);
	zassert_equal(test_fake->exchanges, 0U);
}

ZTEST(select, test_the_calls_are_legal_in_candidates_only)
{
	zassert_ok(nfcs_start(&test_stack, &poll_manual));
	expect_busy();
	zassert_ok(nfcs_stop(&test_stack));

	fake_backend_reset(test_fake);
	test_start_with_target();
	expect_busy();
	zassert_ok(nfcs_stop(&test_stack));

	fake_backend_reset(test_fake);
	start_manual(found3, ARRAY_SIZE(found3));
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_CANDIDATES);
	expect_rw_notconn();
}

ZTEST(select, test_a_target_that_left_returns_to_discovery)
{
	static const struct nfcs_backend_event deactivated[] = {
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 3U},
		{.type = NFCS_BE_EVT_DEACTIVATED},
	};
	static const struct nfcs_backend_event discovered[] = {
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 3U},
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 3U},
	};
	static const struct nfcs_backend_event silent[] = {
		{.type = NFCS_BE_EVT_DISCOVERED, .count = 3U},
	};
	static const struct {
		const struct nfcs_backend_event *events;
		size_t n;
		int expected;
	} cases[] = {
		{deactivated, ARRAY_SIZE(deactivated), -ENOTCONN},
		{discovered, ARRAY_SIZE(discovered), -ENOTCONN},
		{silent, ARRAY_SIZE(silent), -ETIMEDOUT},
	};

	for (size_t i = 0U; i < ARRAY_SIZE(cases); i++) {
		const struct nfcs_target *target = NULL;

		fake_backend_reset(test_fake);
		start_manual(cases[i].events, cases[i].n);

		zassert_equal(nfcs_select(&test_stack, 1U, NFCS_PROTO_ISO_DEP, K_MSEC(5), &target),
			      cases[i].expected, "case %zu", i);
		zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_DISCOVERING, "case %zu", i);
		zassert_ok(nfcs_stop(&test_stack));
	}
}

ZTEST(select, test_the_automatic_mode_takes_candidate_0_with_its_first_protocol)
{
	struct nfcs_event event = {0};

	test_fake->events = found3;
	test_fake->event_count = ARRAY_SIZE(found3);
	/* Candidate 1 offers ISO-DEP and Type 3; the lowest number is Type 3. */
	test_fake->cands = &cands3[1];
	test_fake->cand_count = 2U;

	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(test_fake->discovery_flags, 0U);
	zassert_ok(nfcs_process(&test_stack, &event, K_MSEC(10)));

	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
	zassert_equal(test_fake->selects, 1U);
	zassert_equal(test_fake->last_select, 0U);
	zassert_equal(test_fake->last_select_protocol, NFCS_PROTO_T3T);
}

ZTEST(select, test_a_candidate_with_no_protocol_is_a_fault)
{
	static const struct nfcs_candidate none = {.tech = NFCS_TECH_A};
	struct nfcs_event event;

	test_fake->events = found3;
	test_fake->event_count = ARRAY_SIZE(found3);
	test_fake->cands = &none;
	test_fake->cand_count = 1U;

	zassert_ok(nfcs_start(&test_stack, &test_poll_a));
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), -EIO);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_FAULT);
}

ZTEST(select, test_an_activation_in_manual_mode_is_a_fault)
{
	struct nfcs_event event;

	test_fake->events = test_evt_activated;
	test_fake->event_count = ARRAY_SIZE(test_evt_activated);

	zassert_ok(nfcs_start(&test_stack, &poll_manual));
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), -EIO);
	zassert_equal(nfcs_state_get(&test_stack), NFCS_STATE_FAULT);
}

ZTEST(select, test_start_refuses_flags_it_does_not_know)
{
	const struct nfcs_discovery_cfg unknown = {
		.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
		.flags = BIT(1),
	};
	const struct nfcs_discovery_cfg with_listen = {
		.flags = NFCS_DISCOVERY_SELECT_MANUAL,
		/* Never read: the flag is refused first. */
		.listen = (const struct nfcs_ce_profile *)&cands3,
	};

	zassert_equal(nfcs_start(&test_stack, &unknown), -EINVAL);
	zassert_equal(nfcs_start(&test_stack, &with_listen), -EINVAL);
	zassert_equal(test_fake->discovery_starts, 0U);
}

ZTEST_SUITE(select, NULL, NULL, test_before, NULL, NULL);
