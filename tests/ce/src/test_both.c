/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ); NFC Forum Digital
 *          Protocol 2.3 (2021-08-03) Table 20 (SEL_RES of a Type 4A tag)
 */

/*
 * A stack with a backend and a radio (stack.h, nfcs_start()): a start that
 * polls runs on the backend; a start with a profile runs on the backend when
 * it listens on any technology, else on the radio. The stop, the abort and the
 * pump follow the run.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>

#include "common.h"

#define HELPER_STACK_SIZE 2048
#define HELPER_DELAY      K_MSEC(20)

static uint8_t mem[64];
NFCS_CE_T2T_DEFINE(both_tag, &ce_id_t2t, mem, sizeof(mem), false);
static const struct nfcs_discovery_cfg listen_cfg = {.listen = &both_tag};
static const struct nfcs_discovery_cfg poll_cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

/* SEL_RES 20h: Type 4A (Digital 2.3 Table 20). */
static const struct nfcs_listen_a id_4a = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0x01, 0x02, 0x03},
};
NFCS_CE_APDU_A_DEFINE(both_apdu, &id_4a, NULL, 0U, ce_silent_apdu, NULL);

/* READ of block 0. T2TOP section 5.1, Table 6. */
static const uint8_t read0[2] = {0x30, 0x00};

/* The backend of node ce_both (common.c), with no radio: NFCS_STACK_DEFINE() names none. */
extern const struct nfcs_backend NFCS_BACKEND_DT_NAME(DT_NODELABEL(ce_both));
NFCS_STACK_DEFINE(be_only_stack, &NFCS_BACKEND_DT_NAME(DT_NODELABEL(ce_both)));

static K_THREAD_STACK_DEFINE(helper_stack, HELPER_STACK_SIZE);
static struct k_thread helper;
static int helper_ret;

static void start_listen(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	helper_ret = nfcs_start(&ce_both_stack, &listen_cfg);
}

static void unhold(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	fake_rf_unhold(&ce_fake);
}

static K_TIMER_DEFINE(unhold_timer, unhold, NULL);

ZTEST(ce_both, test_a_backend_that_does_not_listen_hands_the_profile_to_the_radio)
{
	bool left = false;

	/* fake_backend_reset(): listen_techs 0. */
	zassert_equal(nfcs_start(&ce_both_stack, &listen_cfg), 0);
	zassert_true(ce_fake.claimed, "the radio was not claimed");
	zassert_equal(ce_fake.role, NFCS_RF_ROLE_LISTEN);
	zassert_equal(ce_both_fake->discovery_starts, 0U, "the backend was started");
	ce_activate(&ce_both_stack);
	zassert_not_null(ce_frame(&ce_both_stack, read0, 16U, &left), "no READ Response");
	zassert_equal(nfcs_stop(&ce_both_stack), 0);
	zassert_false(ce_fake.claimed, "stop did not release the radio");
	zassert_equal(ce_both_fake->aborts, 0U, "the stop aborted the backend");
	zassert_equal(ce_both_fake->stops, 0U, "the stop stopped the backend");

	/* The next start polls, on the backend, as before. */
	zassert_equal(nfcs_start(&ce_both_stack, &poll_cfg), 0);
	zassert_equal(ce_both_fake->discovery_starts, 1U);
	zassert_false(ce_fake.claimed);
	zassert_equal(nfcs_stop(&ce_both_stack), 0);
	zassert_equal(ce_both_fake->stops, 1U);
}

ZTEST(ce_both, test_a_backend_that_listens_gets_every_profile)
{
	const struct nfcs_discovery_cfg apdu_cfg = {.listen = &both_apdu};

	/* Any listen technology: the backend's rules, a Type 2 tag refused (core/listen_be.c). */
	ce_both_fake->caps.listen_techs = NFCS_TECH_BIT(NFCS_TECH_A);
	zassert_equal(nfcs_start(&ce_both_stack, &listen_cfg), -ENOTSUP);
	/* An ISO-DEP card starts on the backend, the radio left alone. */
	if (IS_ENABLED(CONFIG_NFC_STACK_CE_APDU)) {
		zassert_equal(nfcs_start(&ce_both_stack, &apdu_cfg), 0);
		zassert_equal(ce_both_fake->discovery_starts, 1U, "not started on the backend");
		zassert_equal(nfcs_stop(&ce_both_stack), 0);
		zassert_equal(ce_both_fake->stops, 1U);
	}
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

/* An ISO-DEP card, which a backend that listens on NFC-A would take: refused for listen_techs 0. */
ZTEST(ce_both, test_no_listening_backend_and_no_radio_is_enotsup)
{
	const struct nfcs_discovery_cfg apdu_cfg = {.listen = &both_apdu};

	zassert_is_null(be_only_stack.rf);
	zassert_equal(nfcs_start(&be_only_stack, &apdu_cfg), -ENOTSUP);
	zassert_equal(ce_both_fake->discovery_starts, 0U);
}

ZTEST(ce_both, test_polling_and_a_profile_in_one_start_is_enotsup)
{
	const struct nfcs_discovery_cfg both = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
						.listen = &both_tag};

	zassert_equal(nfcs_start(&ce_both_stack, &both), -ENOTSUP);
	zassert_equal(ce_both_fake->discovery_starts, 0U);
	zassert_equal(ce_fake.calls_total, 0U);
}

/* A reader call during a listen run answers as on a stack on a radio: -EBUSY (rw.h). */
ZTEST(ce_both, test_a_reader_call_during_a_listen_run_answers_as_on_a_radio)
{
	struct nfcs_stack *const stacks[] = {&ce_stack, &ce_both_stack};
	struct nfcs_candidate cand;
	size_t count = 0U;

	ARRAY_FOR_EACH(stacks, i) {
		zassert_equal(nfcs_start(stacks[i], &listen_cfg), 0, "stack %zu", i);
		zassert_equal(nfcs_rw_presence(stacks[i]), -EBUSY, "stack %zu", i);
		zassert_equal(nfcs_targets(stacks[i], &cand, 1U, &count), -EBUSY, "stack %zu", i);
		zassert_equal(nfcs_stop(stacks[i]), 0);
	}
	zassert_equal(ce_both_fake->exchanges, 0U);
	zassert_equal(ce_both_fake->selects, 0U);
}

/* A stop while the start is inside the radio's claim ends the run on the radio, not the backend. */
ZTEST(ce_both, test_a_stop_during_a_start_on_the_radio_leaves_the_backend_alone)
{
	fake_rf_hold(&ce_fake, FAKE_RF_OP_CLAIM);
	k_thread_create(&helper, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack), start_listen,
			NULL, NULL, NULL, k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
	k_sleep(HELPER_DELAY);
	k_timer_start(&unhold_timer, HELPER_DELAY, K_NO_WAIT);
	zassert_equal(nfcs_stop(&ce_both_stack), 0);
	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, -ECANCELED, "start returned %d", helper_ret);
	zassert_false(ce_fake.claimed, "the radio stayed claimed");
	zassert_equal(ce_both_fake->aborts, 0U, "the stop aborted the backend");
	zassert_equal(ce_both_fake->stops, 0U, "the stop stopped the backend");

	zassert_equal(nfcs_start(&ce_both_stack, &poll_cfg), 0);
	zassert_equal(nfcs_stop(&ce_both_stack), 0);
}

ZTEST_SUITE(ce_both, NULL, NULL, ce_before, ce_after, NULL);
