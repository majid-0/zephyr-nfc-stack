/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* The radio this suite runs on, with or without the NFC-V poll built. */

#include <zephyr/ztest.h>

#include <nfc_stack/rf.h>

ZTEST(nfcv_radio, test_radio_polls_nfc_v)
{
	const struct nfcs_rf *rf = NFCS_RF_DT_GET(DT_NODELABEL(nfc));

	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_V), NFCS_TIER_RF);
}

ZTEST_SUITE(nfcv_radio, NULL, NULL, NULL, NULL, NULL);
