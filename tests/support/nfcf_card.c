/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 42 to 45, sections 8.4, 8.7.1,
 *          Appendix B.4
 */

#include <string.h>

#include <zephyr/sys/util.h>

#include "nfcf_card.h"

/* SENSF_REQ with LEN; SENSF_RES code; RC values (Tables 42, 43, 45). */
#define REQ_LEN   6U
#define REQ_CODE  0x00U
#define RES_CODE  0x01U
#define RC_NONE   0x00U
#define RC_SC     0x01U
#define RC_ADV    0x02U
/* TDELAY and TTIMESLOT, listen values (Table 111). */
#define TDELAY_FC (512U * 64U)
#define TSLOT_FC  (256U * 64U)

size_t nfcf_card_sensf(struct nfcf_card *c, const uint8_t *tx, size_t len, uint8_t *ans)
{
	const uint8_t *sc;
	const uint8_t *id;
	bool sc_all;
	bool sys2;
	uint8_t rc;
	size_t k = 0U;

	if ((len != REQ_LEN) || (tx[0] != REQ_LEN) || (tx[1] != REQ_CODE)) {
		return 0U;
	}
	sc_all = (tx[2] == 0xFFU) && (tx[3] == 0xFFU);
	sys2 = !sc_all && !c->nfc_dep && c->has_sys2 && (tx[2] == c->sc2[0]) &&
	       (tx[3] == c->sc2[1]);
	rc = tx[4];
	if (!sys2 && (c->nfc_dep ? (!sc_all || (rc != RC_NONE))
				 : (!sc_all && ((tx[2] != c->sc[0]) || (tx[3] != c->sc[1]))))) {
		return 0U;
	}
	sc = sys2 ? c->sc2 : c->sc;
	id = sys2 ? c->nfcid2_2 : c->nfcid2;

	ans[k++] = 0U; /* LEN, set below */
	ans[k++] = RES_CODE;
	memcpy(&ans[k], id, 8U);
	k += 8U;
	memcpy(&ans[k], c->pad, 8U);
	k += 8U;
	if ((rc == RC_SC) && !c->nfc_dep) {
		ans[k++] = sc[0];
		ans[k++] = sc[1];
	} else if ((rc == RC_ADV) && c->adv) {
		ans[k++] = c->rd_adv[0];
		ans[k++] = c->rd_adv[1];
	}
	ans[0] = (uint8_t)k;
	c->answers++;
	return k;
}

static size_t on_frame(struct bf_card *base, enum nfcs_tech tech, enum nfcs_bitrate rate,
		       const uint8_t *tx, size_t len, uint8_t *ans, uint32_t *start_fc)
{
	struct nfcf_card *c = (struct nfcf_card *)base;
	uint8_t n;

	if (tech != NFCS_TECH_F) {
		return 0U;
	}
	if ((rate != NFCS_BITRATE_212) && !((rate == NFCS_BITRATE_424) && c->at_424)) {
		return 0U;
	}
	if ((len < REQ_LEN) || (tx[0] != REQ_LEN)) {
		return 0U;
	}
	n = (uint8_t)(c->slot_pick % ((tx[5] & 0x0FU) + 1U));
	*start_fc = TDELAY_FC + (uint32_t)n * TSLOT_FC;

	return nfcf_card_sensf(c, tx, len, ans);
}

void nfcf_card_init(struct nfcf_card *card)
{
	card->base.frame = on_frame;
	card->base.field = NULL;
	card->answers = 0U;
}
