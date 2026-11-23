/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 25 to 28, 37 to 40, 65 to 73,
 *          section 7.9.1 (TR0B), Appendix B.3; ISO/IEC 14443-3:2018 clauses 7.4, 7.6
 */

#include <string.h>

#include <zephyr/sys/util.h>

#include "nfcb_card.h"

/* Request byte, PARAM bits, Apn, command bytes: Digital 2.3 Tables 25, 26, 37, 39, 65. */
#define REQ        0x05U
#define P_ALLB     0x08U
#define P_EXT      0x10U
#define P_NI       0x07U
#define NI_16      4U
#define APN_LOW    0x05U
#define SLPB       0x50U
#define SENSB_RES  0x50U
#define ATTRIB     0x1DU
#define ATTRIB_MIN 9U
/* The card answers after TR0B, listen value 1024/fc (Table 110), plus TR1B 1280/fc. */
#define ANSWER_FC  (1024U + 1280U)

static size_t sensb(struct nfcb_card *c, bool ext_asked, uint8_t *ans)
{
	size_t n = 0U;

	ans[n++] = SENSB_RES;
	memcpy(&ans[n], c->nfcid0, 4U);
	n += 4U;
	memcpy(&ans[n], c->app, 4U);
	n += 4U;
	memcpy(&ans[n], c->proto, 3U);
	n += 3U;
	if (c->ext && ext_asked) {
		ans[n++] = c->proto[3];
	}
	c->state = NFCB_CARD_READY_DECL;
	c->sensb_sent++;
	return n;
}

static size_t on_frame(struct bf_card *base, enum nfcs_tech tech, enum nfcs_bitrate rate,
		       const uint8_t *tx, size_t len, uint8_t *ans, uint32_t *start_fc)
{
	struct nfcb_card *c = (struct nfcb_card *)base;
	bool ready = (c->state == NFCB_CARD_READY_REQ) || (c->state == NFCB_CARD_READY_DECL);

	*start_fc = ANSWER_FC;
	if ((tech != NFCS_TECH_B) || (rate != NFCS_BITRATE_106) || (len == 0U)) {
		return 0U;
	}

	if ((len == 3U) && (tx[0] == REQ)) {
		bool allb = (tx[2] & P_ALLB) != 0U;
		uint8_t ni = MIN((uint8_t)(tx[2] & P_NI), NI_16);
		uint8_t n = (uint8_t)(1U << ni);

		if ((tx[1] != 0U) && (tx[1] != c->afi)) {
			return 0U;
		}
		if ((c->state == NFCB_CARD_ACTIVE) || ((c->state == NFCB_CARD_HALT) && !allb)) {
			return 0U;
		}
		c->slot = (uint8_t)((c->slot_pick % n) + 1U);
		if (c->slot == 1U) {
			return sensb(c, (tx[2] & P_EXT) != 0U, ans);
		}
		c->state = NFCB_CARD_READY_REQ;
		return 0U;
	}

	if ((len == 1U) && ((tx[0] & 0x0FU) == APN_LOW)) {
		if ((c->state == NFCB_CARD_READY_REQ) &&
		    ((uint8_t)((tx[0] >> 4) + 1U) == c->slot)) {
			/* PARAM b5 of the request is not kept; a SLOT_MARKER answer is 12 bytes. */
			return sensb(c, false, ans);
		}
		return 0U;
	}

	if ((len == 5U) && (tx[0] == SLPB) && (memcmp(&tx[1], c->nfcid0, 4U) == 0)) {
		if ((ready || (c->state == NFCB_CARD_ACTIVE)) && !c->no_sleep) {
			c->state = NFCB_CARD_HALT;
			c->slpbs++;
			ans[0] = 0x00U;
			return 1U;
		}
		return 0U;
	}

	if ((len >= ATTRIB_MIN) && (tx[0] == ATTRIB) && (memcmp(&tx[1], c->nfcid0, 4U) == 0) &&
	    (c->state == NFCB_CARD_READY_DECL)) {
		c->attribs++;
		if (c->no_attrib) {
			return 0U;
		}
		c->param1 = tx[5];
		c->fsdi = tx[6] & 0x0FU;
		c->param3 = tx[7];
		c->did = tx[8] & 0x0FU;
		c->state = NFCB_CARD_ACTIVE;
		ans[0] = (uint8_t)((c->mbli << 4) | (c->wrong_did ? (c->did ^ 1U) : c->did));
		return 1U;
	}

	return 0U;
}

static void on_field(struct bf_card *base, bool on)
{
	struct nfcb_card *c = (struct nfcb_card *)base;

	ARG_UNUSED(on);
	c->state = NFCB_CARD_IDLE;
}

void nfcb_card_init(struct nfcb_card *card)
{
	card->base.frame = on_frame;
	card->base.field = on_field;
	card->state = NFCB_CARD_IDLE;
	card->sensb_sent = 0U;
	card->attribs = 0U;
	card->slpbs = 0U;
}
