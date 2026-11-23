/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 7.9.2 (FDTB,PP), section 8.6.1
 *          (SENSF_REQ time slots)
 */

/*
 * An abort of the radio (nfcs_rf_abort()) ends the waits of the NFC-B and
 * NFC-F activities between frames: the call returns -ECANCELED within the
 * abort bound of the run model, 30 ms, and sends nothing more.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "activity_nfcb.h"
#include "activity_nfcf.h"
#include "common.h"

/* The run model's bound from an abort to the -ECANCELED of a blocked call. */
#define ABORT_BOUND_MS 30

static void abort_fire(struct k_timer *t)
{
	ARG_UNUSED(t);
	nfcs_rf_abort(&bf_radio);
}

static K_TIMER_DEFINE(abort_timer, abort_fire, NULL);

ZTEST_SUITE(nfcbf_abort, NULL, NULL, bf_before, bf_after, NULL);

#ifdef CONFIG_NFC_STACK_POLL_B
/*
 * After an unanswered SENSB_REQ the next one waits FDTB,PP; an abort in that
 * wait ends the second detection at once, before its frame.
 */
ZTEST(nfcbf_abort, test_nfcb_pacing_wait_aborted)
{
	struct nfcs_act_nfcb_pace pace;
	bool found = true;
	int64_t t0;
	size_t sent;

	bf_start(NFCS_TECH_B, NFCS_BITRATE_106);
	nfcs_act_nfcb_pace_init(&pace);
	zassert_ok(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found));
	sent = bf_field_sent_count();
	k_timer_start(&abort_timer, K_MSEC(1), K_NO_WAIT);
	t0 = k_uptime_get();
	zassert_equal(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found), -ECANCELED);
	/* Before FDTB,PP (5.1 ms, Table 110) has run out: the wait was cut short. */
	zassert_true(k_uptime_get() - t0 < 5, "%lld ms", k_uptime_get() - t0);
	zassert_equal(bf_field_sent_count(), sent, "nothing sent after the abort");

	/* A pending abort refuses the next call at once. */
	zassert_equal(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found), -ECANCELED);
}
#endif

#ifdef CONFIG_NFC_STACK_POLL_F
/*
 * A SENSF_REQ with TSN 0Fh (collision resolution) waits out 16 slots after
 * the answer; an abort in that wait ends the call with -ECANCELED.
 */
ZTEST(nfcbf_abort, test_nfcf_slot_wait_aborted)
{
	static struct nfcf_card f1;
	struct nfcs_dig_nfcf_sensf gre[4];
	struct nfcs_dig_nfcf_sensf devs[4];
	size_t n_gre = 0U;
	size_t count = 0U;
	bool found = false;
	bool coll = false;
	int64_t t0;

	bf_card_f(&f1, 0x01U, 0U);
	bf_field_add(&f1.base);
	bf_start(NFCS_TECH_F, NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n_gre, &found));
	k_timer_start(&abort_timer, K_MSEC(1), K_NO_WAIT);
	t0 = k_uptime_get();
	zassert_equal(nfcs_act_nfcf_resolve(&bf_radio, NFCS_BITRATE_212, 4U, gre, n_gre, devs,
					    ARRAY_SIZE(devs), &count, &coll),
		      -ECANCELED);
	/* Well before the 16 slots at 212 kbit/s (about 20 ms) have passed. */
	zassert_true(k_uptime_get() - t0 < 8, "%lld ms", k_uptime_get() - t0);
	zassert_true(k_uptime_get() - t0 < ABORT_BOUND_MS);
}
#endif
