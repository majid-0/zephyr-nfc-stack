/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Low-power card detection: nfcs_rf_lpcd_wait(). */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"

#define SHORT_WAIT K_MSEC(30)

static void lpcd_mode(void)
{
	enum nfcs_bitrate rate;

	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LPCD));
	RF_CONF_NEED(nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U);
	rf_conf_claim();
	rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);
	zassert_equal(nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate),
		      0);
}

ZTEST(rf_conf, test_lpcd_without_feature_is_enotsup)
{
	RF_CONF_NEED(!nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LPCD));
	zassert_equal(nfcs_rf_lpcd_wait(rf_conf_rf(), K_NO_WAIT), -ENOTSUP);
	if (nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM)) {
		zassert_equal(nfcs_rf_claim(rf_conf_rf()), 0);
		zassert_equal(nfcs_rf_lpcd_wait(rf_conf_rf(), K_NO_WAIT), -ENOTSUP);
	}
}

ZTEST(rf_conf, test_lpcd_state_rules)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	enum nfcs_bitrate rate;

	RF_CONF_NEED(nfcs_rf_has(rf, NFCS_RF_FEAT_LPCD));
	rf_conf_claim();
	/* No mode. */
	zassert_equal(nfcs_rf_lpcd_wait(rf, K_NO_WAIT), -EBUSY);
	/* Field on. */
	rf_conf_poll(NFCS_TECH_A);
	zassert_equal(nfcs_rf_lpcd_wait(rf, K_NO_WAIT), -EBUSY);
	/* Listen mode. */
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, t) != 0U) {
			rate = rf_conf_rate(NFCS_RF_ROLE_LISTEN, t);
			zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, t, rate, rate), 0);
			zassert_equal(nfcs_rf_lpcd_wait(rf, K_NO_WAIT), -EBUSY);
			break;
		}
	}
}

ZTEST(rf_conf, test_lpcd_change_and_no_change)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	int64_t t0;

	lpcd_mode();
	RF_CONF_NEED_PEER(lpcd_change);

	/* K_NO_WAIT: -EAGAIN at once. */
	t0 = k_uptime_get();
	zassert_equal(nfcs_rf_lpcd_wait(rf, K_NO_WAIT), -EAGAIN);
	zassert_true(k_uptime_get() - t0 <=
		     (int64_t)nfcs_rf_limit(rf, NFCS_RF_LIMIT_TRANSPORT_MS, NFCS_TECH_A) + 1);

	/* Nothing within the timeout. */
	zassert_equal(nfcs_rf_lpcd_wait(rf, SHORT_WAIT), -EAGAIN);

	/* A change. */
	rf_conf_peer()->lpcd_change();
	zassert_equal(nfcs_rf_lpcd_wait(rf, SHORT_WAIT), 0);

	/* Back in the poll mode set before, field off: the field can go on. */
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}
	zassert_equal(nfcs_rf_field(rf, true), 0);
	rf_conf_no_violations();
}

static int lpcd_change_fn(void *arg)
{
	ARG_UNUSED(arg);
	rf_conf_peer()->lpcd_change();
	return 0;
}

ZTEST(rf_conf, test_lpcd_change_during_the_wait)
{
	lpcd_mode();
	RF_CONF_NEED_PEER(lpcd_change);
	rf_conf_later(lpcd_change_fn, NULL, 20U);
	zassert_equal(nfcs_rf_lpcd_wait(rf_conf_rf(), K_FOREVER), 0);
	zassert_equal(rf_conf_join(), 0);
}

ZTEST(rf_conf, test_lpcd_eio_keeps_the_mode)
{
	lpcd_mode();
	RF_CONF_NEED_PEER(fail_next);
	rf_conf_peer()->fail_next(RF_CONF_OP_LPCD_WAIT, -EIO);
	zassert_equal(nfcs_rf_lpcd_wait(rf_conf_rf(), SHORT_WAIT), -EIO);
	/* The poll mode set before is kept: the wait and the field work. */
	zassert_equal(nfcs_rf_lpcd_wait(rf_conf_rf(), K_NO_WAIT), -EAGAIN);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), 0);
}
