/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Session handles: what works on them, open and close, and the radio's own handle meanwhile. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"
#include "rf_provider.h"

static uint8_t rx[8];
static const uint8_t tx[2] = {0x30, 0x00};
static const uint8_t ans[2] = {0x0F, 0xF0};

static void session_frame(struct nfcs_rf_frame *frame)
{
	const struct nfcs_rf *s = rf_conf_session();

	*frame = (struct nfcs_rf_frame){
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = tx,
		.tx_bits = 16U,
		.fwt_fc = MIN(nfcs_rf_limit(s, NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_A), 4096U),
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
}

static int session_xfer(void)
{
	struct nfcs_rf_frame frame;

	session_frame(&frame);
	return nfcs_rf_transceive(rf_conf_session(), &frame);
}

static int session_xfer_fn(void *arg)
{
	ARG_UNUSED(arg);
	return session_xfer();
}

static void session_opened(void)
{
	RF_CONF_NEED(rf_conf_session() != NULL);
	zassert_equal(nfcs_rf_session_open(rf_conf_session(), k_current_get()), 0);
}

ZTEST(rf_conf, test_session_transceive_and_queries_work)
{
	const struct nfcs_rf *s;

	session_opened();
	s = rf_conf_session();
	zassert_not_equal(nfcs_rf_tiers(s, NFCS_RF_ROLE_POLL, rf_conf_target.session_tech), 0U);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(session_xfer(), 0);
	zassert_mem_equal(rx, ans, sizeof(ans));
	/* From another thread than the pump: -EBUSY. */
	zassert_equal(rf_conf_other(session_xfer_fn, NULL), -EBUSY);
}

ZTEST(rf_conf, test_session_every_other_call_is_ebusy)
{
	const struct nfcs_rf *s;
	struct nfcs_rf_frame frame;
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};
	unsigned int calls;

	session_opened();
	s = rf_conf_session();
	session_frame(&frame);
	calls = rf_conf_calls();
	/* -EBUSY comes before -ENOTSUP: every one of these operations is NULL on a session. */
	zassert_equal(nfcs_rf_claim(s), -EBUSY);
	zassert_equal(nfcs_rf_release(s), -EBUSY);
	zassert_equal(nfcs_rf_set_mode(s, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      -EBUSY);
	zassert_equal(nfcs_rf_reset(s), -EBUSY);
	zassert_equal(nfcs_rf_chip_reset(s), -EBUSY);
	zassert_equal(nfcs_rf_field(s, true), -EBUSY);
	zassert_equal(nfcs_rf_lpcd_wait(s, K_NO_WAIT), -EBUSY);
	zassert_equal(nfcs_rf_listen_start_a(s, rf_conf_default_id(NFCS_TECH_A), 0U), -EBUSY);
	zassert_equal(nfcs_rf_listen_start_b(s, rf_conf_default_id(NFCS_TECH_B)), -EBUSY);
	zassert_equal(nfcs_rf_listen_start_f(s, rf_conf_default_id(NFCS_TECH_F)), -EBUSY);
	zassert_equal(nfcs_rf_listen_start_v(s, rf_conf_default_id(NFCS_TECH_V)), -EBUSY);
	zassert_equal(nfcs_rf_listen_wait(s, &evt, K_NO_WAIT), -EBUSY);
	zassert_equal(nfcs_rf_listen_send(s, &frame), -EBUSY);
	zassert_equal(nfcs_rf_listen_skip(s, NFCS_RF_LISTEN_KEEP), -EBUSY);
	zassert_equal(nfcs_rf_listen_stop(s), -EBUSY);
	/* A NULL pointer still comes first. */
	zassert_equal(nfcs_rf_listen_start_a(s, NULL, 0U), -EINVAL);
	zassert_equal(nfcs_rf_listen_wait(s, NULL, K_NO_WAIT), -EINVAL);
	zassert_equal(rf_conf_calls(), calls);
}

ZTEST(rf_conf, test_session_open_close)
{
	const struct nfcs_rf *s = rf_conf_session();

	RF_CONF_NEED(s != NULL);
	zassert_equal(nfcs_rf_session_open(NULL, k_current_get()), -EINVAL);
	zassert_equal(nfcs_rf_session_open(rf_conf_rf(), k_current_get()), -EINVAL);
	zassert_equal(nfcs_rf_session_open(s, NULL), -EINVAL);
	zassert_equal(nfcs_rf_session_close(NULL), -EINVAL);
	zassert_equal(nfcs_rf_session_close(rf_conf_rf()), -EINVAL);
	zassert_equal(nfcs_rf_session_close(s), -EALREADY);

	zassert_equal(nfcs_rf_session_open(s, k_current_get()), 0);
	zassert_equal(nfcs_rf_session_open(s, k_current_get()), -EALREADY);
	zassert_equal(nfcs_rf_session_close(s), 0);
	zassert_equal(nfcs_rf_session_close(s), -EALREADY);

	/* Closed: no owner, so -EBUSY from the old pump and from any other thread. */
	zassert_equal(session_xfer(), -EBUSY);
	zassert_equal(rf_conf_other(session_xfer_fn, NULL), -EBUSY);
	if (rf_conf_peer()->sent_count != NULL) {
		zassert_equal(rf_conf_peer()->sent_count(), 0U);
	}
}

ZTEST(rf_conf, test_session_abort)
{
	const struct nfcs_rf *s;

	session_opened();
	s = rf_conf_session();
	nfcs_rf_abort(s);
	zassert_equal(session_xfer(), -ECANCELED);
	zassert_equal(session_xfer(), -ECANCELED);
	/* Not cleared by set_mode, which a session refuses. */
	zassert_equal(nfcs_rf_set_mode(s, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      -EBUSY);
	zassert_equal(session_xfer(), -ECANCELED);
	/* The queries are not affected. */
	zassert_not_equal(nfcs_rf_tiers(s, NFCS_RF_ROLE_POLL, rf_conf_target.session_tech), 0U);

	/* A new session starts without it. */
	zassert_equal(nfcs_rf_session_close(s), 0);
	zassert_equal(nfcs_rf_session_open(s, k_current_get()), 0);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(session_xfer(), 0);
}

static int session_abort_fn(void *arg)
{
	ARG_UNUSED(arg);
	nfcs_rf_abort(rf_conf_session());
	return 0;
}

ZTEST(rf_conf, test_session_abort_during_transceive)
{
	int64_t done;
	int ret;

	session_opened();
	rf_conf_answer(RF_CONF_ANS_HOLD, NULL, 0U);
	rf_conf_later(session_abort_fn, NULL, 20U);
	ret = session_xfer();
	done = k_uptime_get();
	zassert_equal(rf_conf_join(), 0);
	zassert_equal(ret, -ECANCELED);
	zassert_true(done - rf_conf_later_at() <= RF_CONF_ABORT_BOUND_MS);
}

ZTEST(rf_conf, test_session_frame_rules_of_its_technology)
{
	const struct nfcs_rf *s;
	enum nfcs_tech tech = rf_conf_target.session_tech;
	struct nfcs_rf_frame frame;
	static const uint8_t req[1] = {0x26};

	session_opened();
	s = rf_conf_session();

	/* What does not depend on the technology is checked as on the radio's own handle. */
	session_frame(&frame);
	frame.flags |= RF_CONF_UNKNOWN_FLAG;
	zassert_equal(nfcs_rf_transceive(s, &frame), -EINVAL);
	session_frame(&frame);
	frame.tx_bits = 12U;
	zassert_equal(nfcs_rf_transceive(s, &frame), -EINVAL);

	/* A frame option of another technology. */
	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_SHORT_FRAME,
				       .tx = req,
				       .tx_bits = 7U,
				       .fwt_fc = 1U,
				       .rx = rx,
				       .rx_cap = sizeof(rx)};
	if (tech != NFCS_TECH_A) {
		zassert_equal(nfcs_rf_transceive(s, &frame), -EINVAL);
		/* Judged after a pending abort. */
		nfcs_rf_abort(s);
		zassert_equal(nfcs_rf_transceive(s, &frame), -ECANCELED);
	} else if ((nfcs_rf_tiers(s, NFCS_RF_ROLE_POLL, tech) & NFCS_TIER_RF) == 0U) {
		zassert_equal(nfcs_rf_transceive(s, &frame), -ENOTSUP);
	} else {
		/* Nothing to refuse on this target. */
	}
}

ZTEST(rf_conf, test_session_open_blocks_the_radio_handle)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint8_t frx[4];
	struct nfcs_rf_frame frame;
	bool claimed = nfcs_rf_has(rf, NFCS_RF_FEAT_DIRECT_CLAIM);

	RF_CONF_NEED(rf_conf_session() != NULL);
	if (claimed) {
		zassert_equal(nfcs_rf_claim(rf), 0);
	}
	zassert_equal(nfcs_rf_session_open(rf_conf_session(), k_current_get()), 0);

	/*
	 * From the pump thread, the owner of the radio's own handle too: -EBUSY,
	 * before the check for a missing operation.
	 */
	rf_conf_frame(&frame, tx, sizeof(tx), frx, sizeof(frx));
	frame.fwt_fc = 1U;
	zassert_equal(nfcs_rf_claim(rf), -EBUSY);
	zassert_equal(nfcs_rf_release(rf), -EBUSY);
	zassert_equal(nfcs_rf_reset(rf), -EBUSY);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      -EBUSY);
	zassert_equal(nfcs_rf_chip_reset(rf), -EBUSY);
	zassert_equal(nfcs_rf_field(rf, true), -EBUSY);
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EBUSY);
	zassert_equal(nfcs_rf_lpcd_wait(rf, K_NO_WAIT), -EBUSY);
	zassert_equal(rf_conf_listen_start(NFCS_TECH_A, NULL, 0U), -EBUSY);
	zassert_equal(nfcs_rf_listen_stop(rf), -EBUSY);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), -EBUSY);
	/* Queries and abort still work on it; the abort reaches the open session. */
	zassert_equal(nfcs_rf_has(rf, NFCS_RF_FEAT_DIRECT_CLAIM), claimed);
	nfcs_rf_abort(rf);
	zassert_equal(session_xfer(), -ECANCELED);

	/* Closed again: the owner has its radio back, with the abort pending. */
	zassert_equal(nfcs_rf_session_close(rf_conf_session()), 0);
	if (claimed) {
		zassert_equal(nfcs_rf_chip_reset(rf), -ECANCELED);
		zassert_equal(nfcs_rf_reset(rf), 0);
		zassert_equal(nfcs_rf_chip_reset(rf), 0);
	}
}

static int radio_abort_fn(void *arg)
{
	ARG_UNUSED(arg);
	nfcs_rf_abort(rf_conf_rf());
	return 0;
}

ZTEST(rf_conf, test_radio_abort_reaches_a_blocked_session_call)
{
	int64_t done;
	int ret;

	session_opened();
	rf_conf_answer(RF_CONF_ANS_HOLD, NULL, 0U);
	rf_conf_later(radio_abort_fn, NULL, 20U);
	ret = session_xfer();
	done = k_uptime_get();
	zassert_equal(rf_conf_join(), 0);
	zassert_equal(ret, -ECANCELED);
	zassert_true(done - rf_conf_later_at() <= RF_CONF_ABORT_BOUND_MS,
		     "returned %lld ms after the abort", done - rf_conf_later_at());
	/* Sticky on the session, and set on the radio's own handle too. */
	zassert_equal(session_xfer(), -ECANCELED);
	zassert_true(nfcs_rf_abort_pending(rf_conf_rf()));
	/* Only the next session open clears the session's. */
	zassert_equal(nfcs_rf_session_close(rf_conf_session()), 0);
	zassert_equal(nfcs_rf_session_open(rf_conf_session(), k_current_get()), 0);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(session_xfer(), 0);
	zassert_true(nfcs_rf_abort_pending(rf_conf_rf()));
}

/* A thread object never started: a pump other than the test thread. */
static struct k_thread other_pump;

ZTEST(rf_conf, test_session_reopened_for_another_pump)
{
	const struct nfcs_rf *s = rf_conf_session();
	unsigned int calls;

	RF_CONF_NEED(s != NULL);
	zassert_equal(nfcs_rf_session_open(s, k_current_get()), 0);
	zassert_equal(nfcs_rf_session_close(s), 0);
	zassert_equal(nfcs_rf_session_open(s, &other_pump), 0);
	/* The old pump is no longer the owner. */
	calls = rf_conf_calls();
	zassert_equal(session_xfer(), -EBUSY);
	zassert_equal(rf_conf_calls(), calls);
	zassert_equal(nfcs_rf_session_close(s), 0);
}
