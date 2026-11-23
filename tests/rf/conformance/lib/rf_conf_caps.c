/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, section 6.7.2 (NFCID1 sizes)
 */

/* Capability queries, the provider table rules, and -ENOTSUP for a missing operation. */

#include <errno.h>

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"
#include "rf_provider.h"

#define ROLE_UNKNOWN    ((enum nfcs_rf_role)2)
#define TECH_UNKNOWN    ((enum nfcs_tech)NFCS_TECH_COUNT)
#define FEATURE_UNKNOWN ((enum nfcs_rf_feature)31)
#define LIMIT_UNKNOWN   ((enum nfcs_rf_limit)31)
#define TIER_ALL        (NFCS_TIER_RF | NFCS_TIER_FRAME | NFCS_TIER_ISO_DEP)
#define BITRATE_ALL                                                                                \
	(BIT(NFCS_BITRATE_106) | BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424) |                   \
	 BIT(NFCS_BITRATE_848) | BIT(NFCS_BITRATE_V_26))

/* Every capability answer of a radio, to compare two readings. */
struct caps_reading {
	uint8_t tiers[2][NFCS_TECH_COUNT];
	bool has[NFCS_RF_FEAT_LISTEN_AUTO_SLEEP + 1];
	uint32_t limits[NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY + 1][NFCS_TECH_COUNT];
	bool in_isr;
};

static void read_caps(struct caps_reading *r)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	r->in_isr = k_is_in_isr();
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		r->tiers[0][t] = nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, (enum nfcs_tech)t);
		r->tiers[1][t] = nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, (enum nfcs_tech)t);
		for (int l = 0; l <= NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY; l++) {
			r->limits[l][t] =
				nfcs_rf_limit(rf, (enum nfcs_rf_limit)l, (enum nfcs_tech)t);
		}
	}
	for (int f = 0; f <= NFCS_RF_FEAT_LISTEN_AUTO_SLEEP; f++) {
		r->has[f] = nfcs_rf_has(rf, (enum nfcs_rf_feature)f);
	}
}

static void read_caps_isr(const void *arg)
{
	read_caps((struct caps_reading *)arg);
}

ZTEST(rf_conf, test_caps_null_and_unknown_read_zero)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		zassert_equal(nfcs_rf_tiers(NULL, NFCS_RF_ROLE_POLL, (enum nfcs_tech)t), 0U);
		zassert_equal(nfcs_rf_tiers(rf, ROLE_UNKNOWN, (enum nfcs_tech)t), 0U);
		zassert_equal(nfcs_rf_limit(NULL, NFCS_RF_LIMIT_MAX_FRAME, (enum nfcs_tech)t), 0U);
		zassert_equal(nfcs_rf_limit(rf, LIMIT_UNKNOWN, (enum nfcs_tech)t), 0U);
	}
	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, TECH_UNKNOWN), 0U);
	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, TECH_UNKNOWN), 0U);
	for (int f = 0; f <= NFCS_RF_FEAT_LISTEN_AUTO_SLEEP; f++) {
		zassert_false(nfcs_rf_has(NULL, (enum nfcs_rf_feature)f));
	}
	zassert_false(nfcs_rf_has(rf, FEATURE_UNKNOWN));
	/* The limits that are per technology. */
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, TECH_UNKNOWN), 0U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_REPLY_US, TECH_UNKNOWN), 0U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, TECH_UNKNOWN), 0U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, TECH_UNKNOWN), 0U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY, TECH_UNKNOWN), 0U);
}

ZTEST(rf_conf, test_caps_same_from_interrupt_and_never_change)
{
	static struct caps_reading thread_read;
	static struct caps_reading isr_read;
	static struct caps_reading again;

	read_caps(&thread_read);
	irq_offload(read_caps_isr, &isr_read);
	zassert_true(isr_read.in_isr);
	isr_read.in_isr = false;
	zassert_mem_equal(&thread_read, &isr_read, sizeof(thread_read));

	/* Claiming and setting a mode does not change an answer. */
	if (nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM)) {
		zassert_equal(nfcs_rf_claim(rf_conf_rf()), 0);
	}
	read_caps(&again);
	zassert_mem_equal(&thread_read, &again, sizeof(thread_read));
}

ZTEST(rf_conf, test_caps_consistent)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint32_t nfcid1_max = nfcs_rf_limit(rf, NFCS_RF_LIMIT_NFCID1_MAX, NFCS_TECH_A);
	uint32_t fwt_max = nfcs_rf_limit(rf, NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_A);

	/* 4, 7 or 10 bytes (Digital 2.3 section 6.7.2), 0 without NFC-A listen. */
	zassert_true(nfcid1_max == 0U || nfcid1_max == 4U || nfcid1_max == 7U || nfcid1_max == 10U,
		     "NFCID1_MAX %u", nfcid1_max);
	zassert_equal(nfcid1_max == 0U, nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) == 0U);
	zassert_equal(fwt_max == 0U, !rf_conf_any_tier(NFCS_RF_ROLE_POLL));

	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		enum nfcs_tech tech = (enum nfcs_tech)t;
		uint32_t cp_max = nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY, tech);
		bool cp = (tech == NFCS_TECH_A) &&
			  (nfcs_rf_has(rf, NFCS_RF_FEAT_POLL_CALLER_PARITY) ||
			   nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_CALLER_PARITY));

		/* Caller parity: a limit of its own, never above the standard one. */
		zassert_equal(cp_max != 0U, cp, "tech %d: caller parity limit %u", t, cp_max);
		zassert_true(cp_max <= nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, tech));
		zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, tech) & ~TIER_ALL, 0U);
		zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, tech) & ~TIER_ALL, 0U);
		zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, tech) & ~BITRATE_ALL,
			      0U);
		zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, tech) & ~BITRATE_ALL,
			      0U);
		/* A mode set_mode accepts has a rate to be set at. */
		if ((nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, tech) &
		     (NFCS_TIER_RF | NFCS_TIER_FRAME)) != 0U) {
			zassert_not_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, tech), 0U);
			zassert_not_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, tech), 0U);
		}
		if ((nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, tech) &
		     (NFCS_TIER_RF | NFCS_TIER_FRAME)) != 0U) {
			zassert_not_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, tech),
					  0U);
		}
	}
	/* Limits whose technology argument is not read. */
	for (int t = 1; t < NFCS_TECH_COUNT; t++) {
		zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_NFCID1_MAX, (enum nfcs_tech)t),
			      nfcid1_max);
		zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_FWT_FC_MAX, (enum nfcs_tech)t),
			      fwt_max);
		zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_TRANSPORT_MS, (enum nfcs_tech)t),
			      nfcs_rf_limit(rf, NFCS_RF_LIMIT_TRANSPORT_MS, NFCS_TECH_A));
	}
}

ZTEST(rf_conf, test_caps_provider_table_consistent)
{
	zassert_equal(nfcs_rf_provider_check(rf_conf_rf()), 0);
	if (rf_conf_session() != NULL) {
		zassert_equal(nfcs_rf_provider_check(rf_conf_session()), 0);
	}
}

/* Every call whose operation is missing, with valid arguments; -ENOTSUP expected. */
static void missing_ops_enotsup(void)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint8_t rx[4];
	uint8_t tx[2] = {0x30, 0x00};
	struct nfcs_rf_frame frame;
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};
	unsigned int calls = rf_conf_calls();

	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));
	frame.fwt_fc = 1U;

	if (!rf_conf_has_op(RF_CONF_OP_CLAIM)) {
		zassert_equal(nfcs_rf_claim(rf), -ENOTSUP);
		zassert_equal(nfcs_rf_release(rf), -ENOTSUP);
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
					       NFCS_BITRATE_106),
			      -ENOTSUP);
		zassert_equal(nfcs_rf_reset(rf), -ENOTSUP);
		zassert_equal(nfcs_rf_chip_reset(rf), -ENOTSUP);
	}
	if (!rf_conf_has_op(RF_CONF_OP_FIELD)) {
		zassert_equal(nfcs_rf_field(rf, true), -ENOTSUP);
		zassert_equal(nfcs_rf_field(rf, false), -ENOTSUP);
		zassert_equal(nfcs_rf_transceive(rf, &frame), -ENOTSUP);
	}
	if (!rf_conf_has_op(RF_CONF_OP_LPCD_WAIT)) {
		zassert_equal(nfcs_rf_lpcd_wait(rf, K_NO_WAIT), -ENOTSUP);
	}
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (!rf_conf_has_op(RF_CONF_OP_LISTEN_START_A + t)) {
			zassert_equal(rf_conf_listen_start((enum nfcs_tech)t, NULL, 0U), -ENOTSUP,
				      "tech %d", t);
		}
	}
	if (!rf_conf_has_op(RF_CONF_OP_LISTEN_WAIT)) {
		zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_NO_WAIT), -ENOTSUP);
		zassert_equal(nfcs_rf_listen_send(rf, &frame), -ENOTSUP);
		zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), -ENOTSUP);
		zassert_equal(nfcs_rf_listen_stop(rf), -ENOTSUP);
	}
	zassert_equal(rf_conf_calls(), calls, "a missing operation reached the provider");
}

ZTEST(rf_conf, test_caps_missing_operation_is_enotsup)
{
	/* Unclaimed: -ENOTSUP comes before the owner check. */
	missing_ops_enotsup();
	if (nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM)) {
		zassert_equal(nfcs_rf_claim(rf_conf_rf()), 0);
		missing_ops_enotsup();
	}
}
