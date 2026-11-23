/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * A stack attached to the radio (rf_provider.h, nfcs_rf_attach()): direct
 * claims are kept out from the attach to the detach, while the stack itself
 * takes and gives the radio with nfcs_rf_claim_attached() and
 * nfcs_rf_release().
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"
#include "rf_provider.h"

static void need_claim(void)
{
	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM));
}

ZTEST(rf_conf, test_attach_without_direct_claim_is_enotsup)
{
	RF_CONF_NEED(!nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM));
	zassert_equal(nfcs_rf_attach(rf_conf_rf()), -ENOTSUP);
	zassert_equal(nfcs_rf_claim_attached(rf_conf_rf()), -ENOTSUP);
}

ZTEST(rf_conf, test_attach_keeps_direct_claims_out)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	unsigned int calls;

	need_claim();
	calls = rf_conf_calls();
	zassert_equal(nfcs_rf_attach(rf), 0);
	/* Attaching touches no chip. */
	zassert_equal(rf_conf_calls(), calls);
	zassert_equal(nfcs_rf_claim(rf), -EBUSY);
	zassert_equal(nfcs_rf_claim_attached(rf), 0);
	zassert_equal(nfcs_rf_claim_attached(rf), -EBUSY, "claimed already");
	zassert_equal(nfcs_rf_detach(rf), -EBUSY, "claimed: release first");
	zassert_equal(nfcs_rf_release(rf), 0);
	/* Between the stack's own claims the radio stays kept. */
	zassert_equal(nfcs_rf_claim(rf), -EBUSY);
	zassert_equal(nfcs_rf_detach(rf), 0);
	zassert_equal(nfcs_rf_detach(rf), -EALREADY);
	zassert_equal(nfcs_rf_claim_attached(rf), -EBUSY, "no stack attached");
	zassert_equal(nfcs_rf_claim(rf), 0);
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_attach_refused_while_claimed_or_attached)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	need_claim();
	zassert_equal(nfcs_rf_attach(NULL), -EINVAL);
	zassert_equal(nfcs_rf_detach(NULL), -EINVAL);
	zassert_equal(nfcs_rf_claim_attached(NULL), -EINVAL);
	zassert_equal(nfcs_rf_claim(rf), 0);
	zassert_equal(nfcs_rf_attach(rf), -EBUSY);
	zassert_equal(nfcs_rf_release(rf), 0);
	zassert_equal(nfcs_rf_attach(rf), 0);
	zassert_equal(nfcs_rf_attach(rf), -EBUSY, "a stack is attached already");
	if (rf_conf_session() != NULL) {
		zassert_equal(nfcs_rf_attach(rf_conf_session()), -EBUSY);
		zassert_equal(nfcs_rf_detach(rf_conf_session()), -EINVAL);
	}
}

static int release_fn(void *arg)
{
	ARG_UNUSED(arg);
	return nfcs_rf_release(rf_conf_rf());
}

/* The stack's stop releases from another thread, then detaches (stack.h, nfcs_stop()). */
ZTEST(rf_conf, test_attached_claim_released_from_another_thread)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	need_claim();
	zassert_equal(nfcs_rf_attach(rf), 0);
	zassert_equal(nfcs_rf_claim_attached(rf), 0);
	rf_conf_later(release_fn, NULL, 0U);
	zassert_equal(rf_conf_join(), 0);
	zassert_equal(nfcs_rf_detach(rf), 0);
	zassert_equal(nfcs_rf_claim(rf), 0);
	rf_conf_no_violations();
}
