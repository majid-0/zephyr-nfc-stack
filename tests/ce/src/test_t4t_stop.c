/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Stopping a Type 4 tag in the middle of an exchange; starting it on a radio that cannot carry it.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "t4t_poller.h"

#define HELPER_STACK_SIZE 2048
#define HELPER_DELAY      K_MSEC(20)

static uint8_t msg[32];
static size_t msg_len;
NFCS_CE_T4T_DEFINE(stop4_tag, &t4p_id, msg, sizeof(msg), &msg_len, false);
NFCS_CE_T4T_DEFINE(bad_id_tag, &ce_id_t2t, msg, sizeof(msg), &msg_len, false);

static struct t4p rd;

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

static void before(void *f)
{
	ce_before(f);
	msg_len = 0U;
}

ZTEST(ce_t4t_stop, test_stop_in_the_middle_of_a_chain_releases_the_radio)
{
	const uint8_t chained[3] = {T4P_I | T4P_CHAIN, 0x00, 0xD6};
	struct nfcs_event evt;
	uint8_t rsp[8];
	size_t len;

	t4p_start(&rd, &ce_stack, &stop4_tag);
	(void)t4p_rats(&rd, T4P_PARAM);
	zassert_not_null(t4p_frame(&rd, chained, sizeof(chained)));
	helper_ret = 1;
	k_thread_create(&helper, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack),
			stop_after_delay, NULL, NULL, NULL, k_thread_priority_get(k_current_get()),
			0, K_NO_WAIT);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_FOREVER), -ECANCELED);
	zassert_equal(k_thread_join(&helper, K_SECONDS(1)), 0);
	zassert_equal(helper_ret, 0);
	zassert_false(ce_fake.claimed, "the pump did not release the radio");
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_OFF);

	/* Started again, nothing of the old session is left. */
	t4p_start(&rd, &ce_stack, &stop4_tag);
	(void)t4p_rats(&rd, T4P_PARAM);
	t4p_select(&rd, 0xE104U);
	{
		const uint8_t read[5] = {0x00, 0xB0, 0x00, 0x00, 0x02};

		zassert_equal(t4p_sw(&rd, read, sizeof(read), rsp, sizeof(rsp), &len), 0x9000U);
	}
}

ZTEST(ce_t4t_stop, test_a_type_4_profile_needs_an_iso_dep_sel_res_and_a_valid_length)
{
	const struct nfcs_discovery_cfg bad_id = {.listen = &bad_id_tag};
	const struct nfcs_discovery_cfg cfg = {.listen = &stop4_tag};

	zassert_equal(nfcs_start(&ce_stack, &bad_id), -EINVAL);
	msg_len = sizeof(msg) + 1U;
	zassert_equal(nfcs_start(&ce_stack, &cfg), -EINVAL);
	zassert_false(ce_fake.claimed);
	msg_len = sizeof(msg);
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
}

ZTEST(ce_t4t_stop, test_a_radio_with_frames_too_small_for_fsc_32_cannot_emulate)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &stop4_tag};

	zassert_equal(nfcs_start(&ce_small_stack, &cfg), -ENOTSUP);
	zassert_false(ce_fake.claimed);
}

ZTEST(ce_t4t_stop, test_without_a_reply_time_the_card_announces_fwi_8_on_the_frame_tier)
{
	const struct fake_rf_sent *s;

	t4p_start(&rd, &ce_slow_stack, &stop4_tag);
	s = t4p_rats(&rd, T4P_PARAM);
	zassert_equal(s->tx[3], 0x80U, "TB(1) %02x", s->tx[3]);
	t4p_select(&rd, 0xE104U);
	zassert_equal(nfcs_stop(&ce_slow_stack), 0);
}

ZTEST_SUITE(ce_t4t_stop, NULL, NULL, before, ce_after, NULL);
