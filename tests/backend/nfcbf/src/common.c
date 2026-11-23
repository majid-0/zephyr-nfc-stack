/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 30, 32, 33, 36 (Protocol Info),
 *          Table 46 (NFCID2)
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

void bf_before(void *fixture)
{
	ARG_UNUSED(fixture);
	bf_field_reset();
	zassert_ok(nfcs_rf_claim(&bf_radio));
}

void bf_after(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfcs_rf_release(&bf_radio);
	zassert_equal(bf_field_misuse(), 0U, "a frame without both CRC flags");
}

void bf_start(enum nfcs_tech tech, enum nfcs_bitrate rate)
{
	zassert_ok(nfcs_rf_set_mode(&bf_radio, NFCS_RF_ROLE_POLL, tech, rate, rate));
	zassert_ok(nfcs_rf_field(&bf_radio, true));
}

void bf_card_b(struct nfcb_card *card, uint8_t id0, uint8_t pick)
{
	memset(card, 0, sizeof(*card));
	card->nfcid0[0] = id0;
	card->nfcid0[1] = 0x11U;
	card->nfcid0[2] = 0x22U;
	card->nfcid0[3] = 0x33U;
	/* Bit rates 00h; FSCI 8 with Protocol_Type 1 (Type 4B); FWI 4, ADC 00b, FO DID. */
	card->proto[0] = 0x00U;
	card->proto[1] = 0x81U;
	card->proto[2] = 0x41U;
	card->proto[3] = 0x20U;
	card->slot_pick = pick;
	nfcb_card_init(card);
}

void bf_card_f(struct nfcf_card *card, uint8_t id, uint8_t pick)
{
	memset(card, 0, sizeof(*card));
	/* 02FEh would be "Device Identification"; any other start is proprietary (Table 46). */
	card->nfcid2[0] = 0x02U;
	card->nfcid2[1] = 0xFEU;
	card->nfcid2[7] = id;
	card->sc[0] = 0x12U;
	card->sc[1] = 0xFCU;
	card->slot_pick = pick;
	nfcf_card_init(card);
}
