/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * nfcs_rf_provider_check() on tables that break one rule each. Built from the
 * fake's operations; independent of the pose the conformance suite runs in.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_fake.h"
#include "rf_provider.h"

static struct fake_rf table_fake;
static struct nfcs_rf_api api;
static struct nfcs_rf_caps caps;
static struct nfcs_rf_state state;
static struct nfcs_rf_state session_state;

static const struct nfcs_rf radio = {
	.api = &api,
	.caps = &caps,
	.data = &table_fake,
	.state = &state,
};

static const struct nfcs_rf session = {
	.api = &api,
	.caps = &caps,
	.data = &table_fake,
	.state = &session_state,
	.session = true,
	.radio = NULL,
};

static const struct nfcs_rf no_api = {.caps = &caps, .data = &table_fake, .state = &state};
static const struct nfcs_rf no_caps = {.api = &api, .data = &table_fake, .state = &state};
static const struct nfcs_rf no_state = {.api = &api, .caps = &caps, .data = &table_fake};

/* Every capability non-zero and every operation set: a consistent full radio. */
static void full_table(void)
{
	api = fake_rf_api_all;
	caps = (struct nfcs_rf_caps){
		.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_LPCD),
		.max_frame = {16U, 16U, 16U, 16U},
		.nfcid1_max = 4U,
		.transport_ms = 1U,
		.fwt_fc_max = 1024U,
	};
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		caps.tiers[NFCS_RF_ROLE_POLL][t] = NFCS_TIER_RF;
		caps.tiers[NFCS_RF_ROLE_LISTEN][t] = NFCS_TIER_RF;
		caps.bitrates[NFCS_RF_ROLE_POLL][t] = BIT(NFCS_BITRATE_106);
		caps.bitrates[NFCS_RF_ROLE_LISTEN][t] = BIT(NFCS_BITRATE_106);
	}
}

/* A consistent session handle: transceive and abort only, no claim, no listen. */
static void session_table(void)
{
	api = (struct nfcs_rf_api){.transceive = fake_rf_transceive, .abort = fake_rf_abort};
	caps = (struct nfcs_rf_caps){
		.tiers = {[NFCS_RF_ROLE_POLL] = {NFCS_TIER_FRAME}},
		.max_frame = {16U},
		.transport_ms = 1U,
		.fwt_fc_max = 1024U,
	};
}

static void table_before(void *fixture)
{
	ARG_UNUSED(fixture);
	fake_rf_reset_all(&table_fake);
	full_table();
}

ZTEST_SUITE(rf_provider_check, NULL, NULL, table_before, NULL, NULL);

ZTEST(rf_provider_check, test_consistent_tables_pass)
{
	zassert_equal(nfcs_rf_provider_check(&radio), 0);
	session_table();
	zassert_equal(nfcs_rf_provider_check(&session), 0);
}

ZTEST(rf_provider_check, test_missing_parts_are_einval)
{
	zassert_equal(nfcs_rf_provider_check(NULL), -EINVAL);
	zassert_equal(nfcs_rf_provider_check(&no_api), -EINVAL);
	zassert_equal(nfcs_rf_provider_check(&no_caps), -EINVAL);
	zassert_equal(nfcs_rf_provider_check(&no_state), -EINVAL);
	api.abort = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EINVAL);
}

ZTEST(rf_provider_check, test_claim_group_follows_direct_claim)
{
	caps.features &= ~BIT(NFCS_RF_FEAT_DIRECT_CLAIM);
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	api.claim = NULL;
	api.release = NULL;
	api.set_mode = NULL;
	api.reset = NULL;
	api.chip_reset = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), 0);

	full_table();
	api.claim = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.release = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.set_mode = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.reset = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.chip_reset = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
}

ZTEST(rf_provider_check, test_poll_operations_follow_poll_tiers)
{
	api.field = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.transceive = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);

	/* No poll tier anywhere: both must be NULL. */
	full_table();
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		caps.tiers[NFCS_RF_ROLE_POLL][t] = 0U;
	}
	caps.fwt_fc_max = 0U;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	api.field = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	api.transceive = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), 0);
}

ZTEST(rf_provider_check, test_lpcd_follows_its_feature)
{
	api.lpcd_wait = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	caps.features &= ~BIT(NFCS_RF_FEAT_LPCD);
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	api.lpcd_wait = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), 0);
}

ZTEST(rf_provider_check, test_listen_start_follows_its_tier)
{
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		full_table();
		caps.tiers[NFCS_RF_ROLE_LISTEN][t] = 0U;
		zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO, "tech %d", t);
		switch (t) {
		case NFCS_TECH_A:
			api.listen_start_a = NULL;
			caps.nfcid1_max = 0U;
			break;
		case NFCS_TECH_B:
			api.listen_start_b = NULL;
			break;
		case NFCS_TECH_F:
			api.listen_start_f = NULL;
			break;
		default:
			api.listen_start_v = NULL;
			break;
		}
		zassert_equal(nfcs_rf_provider_check(&radio), 0, "tech %d", t);
	}
}

ZTEST(rf_provider_check, test_listen_group_follows_any_listen_tier)
{
	api.listen_wait = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.listen_send = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.listen_skip = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	full_table();
	api.listen_stop = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);

	/* No listen tier: all of them NULL, and the starts. */
	full_table();
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		caps.tiers[NFCS_RF_ROLE_LISTEN][t] = 0U;
	}
	caps.nfcid1_max = 0U;
	api.listen_start_a = NULL;
	api.listen_start_b = NULL;
	api.listen_start_f = NULL;
	api.listen_start_v = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), -EPROTO);
	api.listen_wait = NULL;
	api.listen_send = NULL;
	api.listen_skip = NULL;
	api.listen_stop = NULL;
	zassert_equal(nfcs_rf_provider_check(&radio), 0);
}

ZTEST(rf_provider_check, test_session_never_opened_is_ebusy)
{
	static const uint8_t tx[2] = {0x30, 0x00};
	uint8_t rx[4];
	struct nfcs_rf_frame frame = {
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = tx,
		.tx_bits = 16U,
		.fwt_fc = 1U,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};

	session_table();
	zassert_equal(nfcs_rf_transceive(&session, &frame), -EBUSY);
	zassert_equal(table_fake.calls_total, 0U);
}

ZTEST(rf_provider_check, test_session_takes_transceive_and_abort_only)
{
	session_table();
	api.claim = fake_rf_claim;
	zassert_equal(nfcs_rf_provider_check(&session), -EPROTO);
	session_table();
	api.field = fake_rf_field;
	zassert_equal(nfcs_rf_provider_check(&session), -EPROTO);
	session_table();
	api.listen_stop = fake_rf_listen_stop;
	zassert_equal(nfcs_rf_provider_check(&session), -EPROTO);
	session_table();
	api.lpcd_wait = fake_rf_lpcd_wait;
	zassert_equal(nfcs_rf_provider_check(&session), -EPROTO);
	session_table();
	api.abort = NULL;
	zassert_equal(nfcs_rf_provider_check(&session), -EINVAL);
}

/* One radio with two session handles: at most one session is open at a time. */
static const struct nfcs_rf_api session_only_api = {
	.transceive = fake_rf_transceive,
	.abort = fake_rf_abort,
};
static struct nfcs_rf_state two_radio_state;
static struct nfcs_rf_state two_a_state;
static struct nfcs_rf_state two_b_state;

static const struct nfcs_rf two_radio = {
	.api = &api,
	.caps = &caps,
	.data = &table_fake,
	.state = &two_radio_state,
};

static const struct nfcs_rf two_a = {
	.api = &session_only_api,
	.caps = &caps,
	.data = &table_fake,
	.state = &two_a_state,
	.session = true,
	.radio = &two_radio,
};

static const struct nfcs_rf two_b = {
	.api = &session_only_api,
	.caps = &caps,
	.data = &table_fake,
	.state = &two_b_state,
	.session = true,
	.radio = &two_radio,
};

ZTEST(rf_provider_check, test_second_session_on_a_radio_is_ebusy)
{
	zassert_equal(nfcs_rf_session_open(&two_a, k_current_get()), 0);
	zassert_equal(nfcs_rf_session_open(&two_b, k_current_get()), -EBUSY);
	/* The refused one is not open: closing it is -EALREADY. */
	zassert_equal(nfcs_rf_session_close(&two_b), -EALREADY);
	zassert_equal(nfcs_rf_session_close(&two_a), 0);
	zassert_equal(nfcs_rf_session_open(&two_b, k_current_get()), 0);
	zassert_equal(nfcs_rf_session_close(&two_b), 0);
}
