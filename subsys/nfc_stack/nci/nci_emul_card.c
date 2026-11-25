/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 7, 8.2.1 (the Status octet of a frame), 8.3 and
 *          Tables 68 and 95
 */

/* Card models as the targets of the emulated NCI controller (nci_emul_card.h). */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "nci_emul_card.h"
#include "nci_emul_rf.h"

/* The last slot, out of the way of a test that fills the field from slot 0. */
#define SLOT (NFCS_NCI_EMUL_RF_TARGETS_MAX - 1U)

static enum nfcs_nci_emul_rf_result map(enum nfcs_card_model_reply r)
{
	if (r == NFCS_CARD_MODEL_REPLY_SEND) {
		return NFCS_NCI_EMUL_RF_ANSWER;
	}
	return (r == NFCS_CARD_MODEL_REPLY_CORRUPT) ? NFCS_NCI_EMUL_RF_CORRUPT
						    : NFCS_NCI_EMUL_RF_SILENT;
}

static enum nfcs_nci_emul_rf_result on_frame(void *ctx, const uint8_t *cmd, size_t len,
					     uint8_t *ans, size_t cap, size_t *ans_len,
					     uint8_t *last_bits)
{
	struct nfcs_card_model *card = ctx;
	enum nfcs_card_model_reply r;
	size_t n = 0U;

	*ans_len = 0U;
	*last_bits = 0U;
	if (card->kind == NFCS_CARD_MODEL_APDU) {
		r = nfcs_card_model_apdu(card, cmd, len, ans, cap, &n);
		*ans_len = n;
	} else {
		r = nfcs_card_model_frame_a(card, cmd, len, ans, cap, &n);
		*ans_len = DIV_ROUND_UP(n, 8U);
		*last_bits = (uint8_t)(n % 8U);
	}
	return map(r);
}

static void on_event(void *ctx, enum nfcs_nci_emul_rf_event ev)
{
	struct nfcs_card_model *card = ctx;

	switch (ev) {
	case NFCS_NCI_EMUL_RF_EV_POWER_UP:
		/* The field went off in the period before the poll. NCI 2.0 section 7.1. */
		nfcs_card_model_field(card, false);
		nfcs_card_model_field(card, true);
		break;
	case NFCS_NCI_EMUL_RF_EV_ACTIVATED:
		nfcs_card_model_activated(card);
		break;
	default:
		nfcs_card_model_deactivated(card);
		break;
	}
}

/* The card at @p slot leaves the field; the other cards stay. */
static void take(struct nfcs_nci_emul_card *c, size_t slot)
{
	struct nfcs_card_model *card = c->by_slot[slot];

	nfcs_nci_emul_rf_remove(c->nci, (uint8_t)slot);
	c->by_slot[slot] = NULL;
	if (card != NULL) {
		nfcs_card_model_field(card, false);
	}
}

static int add(void *ctx, struct nfcs_card_model *card)
{
	struct nfcs_nci_emul_card *c = ctx;
	struct nfcs_nci_emul_rf_target t = {0};
	size_t slot = SLOT + 1U;
	int ret;

	/* The highest free slot. */
	for (size_t s = 0U; s < NFCS_NCI_EMUL_RF_TARGETS_MAX; s++) {
		if (c->by_slot[s] == NULL) {
			slot = s;
		}
	}
	if (slot > SLOT) {
		return -ENOMEM;
	}
	t.kind = (card->kind == NFCS_CARD_MODEL_APDU) ? NFCS_NCI_EMUL_RF_ISO_DEP
						      : NFCS_NCI_EMUL_RF_T2T;
	t.sens_res[0] = card->a.sens_res[0];
	t.sens_res[1] = card->a.sens_res[1];
	(void)memcpy(t.nfcid1, card->a.nfcid1, card->a.nfcid1_len);
	t.nfcid1_len = card->a.nfcid1_len;
	t.sel_res = card->a.sel_res;
	if (card->kind == NFCS_CARD_MODEL_APDU) {
		t.rats_res_len = (uint8_t)nfcs_card_model_ats(card, t.rats_res, sizeof(t.rats_res));
	}
	t.frame = on_frame;
	t.event = on_event;
	t.ctx = card;
	nfcs_card_model_field(card, false);
	ret = nfcs_nci_emul_rf_add(c->nci, (uint8_t)slot, &t);
	if (ret == 0) {
		c->by_slot[slot] = card;
	}
	return ret;
}

static void remove_one(void *ctx, struct nfcs_card_model *card)
{
	struct nfcs_nci_emul_card *c = ctx;

	for (size_t s = 0U; s < NFCS_NCI_EMUL_RF_TARGETS_MAX; s++) {
		if (c->by_slot[s] == card) {
			take(c, s);
		}
	}
}

static int place(void *ctx, struct nfcs_card_model *card)
{
	struct nfcs_nci_emul_card *c = ctx;

	for (size_t s = 0U; s < NFCS_NCI_EMUL_RF_TARGETS_MAX; s++) {
		take(c, s);
	}
	return (card != NULL) ? add(ctx, card) : 0;
}

static const struct nfcs_card_model_antenna_api api = {
	.techs = BIT(NFCS_CARD_MODEL_TECH_A),
	.place = place,
	.add = add,
	.remove = remove_one,
};

int nfcs_nci_emul_card_register(struct nfcs_nci_emul_card *c, const struct device *reader,
				struct nfcs_nci_emul *nci)
{
	c->nci = nci;
	(void)memset(c->by_slot, 0, sizeof(c->by_slot));
	c->ant.reader = reader;
	c->ant.api = &api;
	c->ant.ctx = c;
	return nfcs_card_model_antenna_register(&c->ant);
}
