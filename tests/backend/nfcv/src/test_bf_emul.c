/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2, 9.3.5 and 9.3.6;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6, 8.6 and 15.6
 */

/*
 * The NFC-B and NFC-F poll activities (activity_nfcb.h, activity_nfcf.h)
 * over the ST25R3916B radio on the emulated chip, with the card models of
 * tests/support/nfcb_card.h and nfcf_card.h put in the emulated chip's field
 * through a small bridge: what the chip sends, as a card receives it, goes
 * to the model; the model's answer and its start time come back as the
 * card's answer. So the activities, the radio provider, the chip layer and
 * the emulated chip run together.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rf.h>

#include "activity_nfcb.h"
#include "activity_nfcf.h"
#include "nfcb_card.h"
#include "nfcf_card.h"
#include "st25r3916_emul_bfv.h"

#define CHIP_NODE DT_NODELABEL(nfc)

static const struct nfcs_rf *const rf = NFCS_RF_DT_GET(CHIP_NODE);
static const struct emul *const chip = EMUL_DT_GET(CHIP_NODE);

/* One model behind one card of the emulated chip. */
struct bridge {
	struct bf_card *card;
	enum nfcs_tech tech;
	enum nfcs_bitrate rate;
};

static struct bridge bridges[4];
static size_t nbridges;

static void bridge_field(void *ctx, bool on)
{
	struct bridge *b = ctx;

	if (b->card->field != NULL) {
		b->card->field(b->card, on);
	}
}

static bool bridge_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
			 struct st25r3916_emul_card_tx *tx)
{
	struct bridge *b = ctx;
	uint8_t ans[BF_FRAME_MAX];
	uint32_t start_fc = 0U;
	size_t n;

	/* A frame without a correct EoD is not received by a card. */
	if ((rx->data == NULL) || !rx->eod_ok) {
		return false;
	}
	n = b->card->frame(b->card, b->tech, b->rate, rx->data, rx->len, ans, &start_fc);
	if ((n == 0U) || (n > sizeof(tx->data))) {
		return false;
	}
	memcpy(tx->data, ans, n);
	tx->len = n;
	tx->delay_fc = MAX(start_fc, 1U);

	return true;
}

static void card_in(struct bf_card *card, enum nfcs_tech tech, enum nfcs_bitrate rate)
{
	struct bridge *b = &bridges[nbridges++];
	const struct st25r3916_emul_card c = {
		.tech = (tech == NFCS_TECH_B) ? ST25R3916_EMUL_CARD_B : ST25R3916_EMUL_CARD_F,
		.field = bridge_field,
		.frame = bridge_frame,
		.ctx = b,
	};

	b->card = card;
	b->tech = tech;
	b->rate = rate;
	zassert_ok(st25r3916_emul_card_add(chip, &c));
}

static void b_card(struct nfcb_card *card, uint8_t id0, uint8_t pick)
{
	memset(card, 0, sizeof(*card));
	card->nfcid0[0] = id0;
	card->nfcid0[1] = 0x11U;
	card->nfcid0[2] = 0x22U;
	card->nfcid0[3] = 0x33U;
	/* Bit rates 00h; FSCI 8 with Protocol_Type 1 (Type 4B); FWI 4, ADC 00b, FO DID (Table 30).
	 */
	card->proto[0] = 0x00U;
	card->proto[1] = 0x81U;
	card->proto[2] = 0x41U;
	card->proto[3] = 0x20U;
	card->slot_pick = pick;
	nfcb_card_init(card);
}

static void f_card(struct nfcf_card *card, uint8_t id, uint8_t pick)
{
	memset(card, 0, sizeof(*card));
	card->nfcid2[0] = 0x02U;
	card->nfcid2[1] = 0xFEU;
	card->nfcid2[7] = id;
	card->sc[0] = 0x12U;
	card->sc[1] = 0xFCU;
	card->slot_pick = pick;
	nfcf_card_init(card);
}

static void bf_before(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	st25r3916_emul_cards_clear(chip);
	nbridges = 0U;
	zassert_ok(nfcs_rf_claim(rf));
}

static void bf_after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	st25r3916_emul_cards_clear(chip);
}

ZTEST_SUITE(bf_emul, NULL, NULL, bf_before, bf_after, NULL);

/* NFC-B: detection, Collision Resolution of two cards, ATTRIB of the last one. */
ZTEST(bf_emul, test_nfcb_detect_resolve_activate)
{
	static struct nfcb_card c1, c2;
	struct nfcs_act_nfcb_pace pace;
	struct nfcs_act_nfcb_dev devs[4];
	struct nfcs_act_nfcb_active act;
	size_t count = 0U;
	bool coll = true;
	bool found = false;

	zassert_ok(nfcs_act_nfcb_mode(rf));
	zassert_ok(nfcs_rf_field(rf, true));
	nfcs_act_nfcb_pace_init(&pace);
	zassert_ok(nfcs_act_nfcb_detect(rf, &pace, false, &found));
	zassert_false(found);

	b_card(&c1, 0x01U, 0U);
	card_in(&c1.base, NFCS_TECH_B, NFCS_BITRATE_106);
	zassert_ok(nfcs_act_nfcb_detect(rf, &pace, false, &found));
	zassert_true(found);

	b_card(&c2, 0x02U, 1U);
	card_in(&c2.base, NFCS_TECH_B, NFCS_BITRATE_106);
	memset(devs, 0, sizeof(devs));
	zassert_ok(
		nfcs_act_nfcb_resolve(rf, &pace, false, 4U, devs, ARRAY_SIZE(devs), &count, &coll));
	zassert_equal(count, 2U, "found %u", (unsigned int)count);
	zassert_false(coll);
	zassert_ok(nfcs_act_nfcb_activate(rf, &pace, &devs[count - 1U], 8U, 0U, &act));
	zassert_equal(act.fsc, 256U, "FSCI 8 (Digital 2.3 Table 32)");
}

/* NFC-F at 212 and 424 kbit/s: detection and Collision Resolution of two cards. */
ZTEST(bf_emul, test_nfcf_detect_resolve)
{
	static struct nfcf_card f1, f2;
	static const enum nfcs_bitrate rates[] = {NFCS_BITRATE_212, NFCS_BITRATE_424};

	for (size_t r = 0; r < ARRAY_SIZE(rates); r++) {
		struct nfcs_dig_nfcf_sensf gre[4];
		struct nfcs_dig_nfcf_sensf devs[4];
		size_t n_gre = 0U;
		size_t count = 0U;
		bool found = false;
		bool coll = true;

		st25r3916_emul_cards_clear(chip);
		nbridges = 0U;
		f_card(&f1, 0x01U, 0U);
		f_card(&f2, 0x02U, 1U);
		f1.at_424 = true;
		f2.at_424 = true;
		card_in(&f1.base, NFCS_TECH_F, rates[r]);
		card_in(&f2.base, NFCS_TECH_F, rates[r]);
		zassert_ok(nfcs_act_nfcf_mode(rf, rates[r]));
		zassert_ok(nfcs_rf_field(rf, true));
		zassert_ok(nfcs_act_nfcf_detect(rf, rates[r], gre, &n_gre, &found));
		zassert_true(found, "rate %d", (int)rates[r]);
		zassert_equal(n_gre, 1U, "the earliest slot is seen (KNOWN LIMIT)");
		zassert_equal(gre[0].nfcid2[7], 0x01U);
		zassert_ok(nfcs_act_nfcf_resolve(rf, rates[r], 4U, gre, n_gre, devs,
						 ARRAY_SIZE(devs), &count, &coll));
		zassert_true(count >= 1U);
		zassert_mem_equal(devs[0].nfcid2, f1.nfcid2, 8);
	}
}
