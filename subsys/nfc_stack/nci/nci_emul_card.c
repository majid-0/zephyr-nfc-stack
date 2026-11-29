/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 7, 8.2.1 (the Status octet of a frame), 8.3 and
 *          Tables 68 and 95; NCI 2.0 sections 8.2.1.1 and 8.2.2.2, Tables 70, 72, 74, 93 and 96
 *          (NFC-B, NFC-F and NFC-V targets); NFC Forum Digital Protocol 2.3 (2021-08-03) section
 *          8.4 and Tables 42, 52 and 73 (SENSF_REQ, INVENTORY_RES, ATTRIB Response)
 */

/* Card models as the targets of the emulated NCI controller (nci_emul_card.h). */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "nci_emul_card.h"
#include "nci_emul_rf.h"

/* The last slot, out of the way of a test that fills the field from slot 0. */
#define SLOT (NFCS_NCI_EMUL_RF_TARGETS_MAX - 1U)

/* SENSF_REQ: LEN 6, command code 00h. Digital 2.3 section 8.4, Table 42. */
#define SENSF_REQ_LEN 6U
#define SENSF_REQ     0x00U
/* INVENTORY_RES: RES_FLAG, DSFID, the UID. Digital 2.3 Table 52. */
#define V_RES_LEN     (2U + NFCS_NCI_EMUL_RF_V_UID_LEN)

static enum nfcs_nci_emul_rf_result map(enum nfcs_card_model_reply r)
{
	if (r == NFCS_CARD_MODEL_REPLY_SEND) {
		return NFCS_NCI_EMUL_RF_ANSWER;
	}
	return (r == NFCS_CARD_MODEL_REPLY_CORRUPT) ? NFCS_NCI_EMUL_RF_CORRUPT
						    : NFCS_NCI_EMUL_RF_SILENT;
}

/*
 * A frame of the Frame RF Interface on NFC-B, NFC-F or NFC-V, as the card takes it on air without
 * its CRC (NCI 2.0 section 8.2.1): NFC-F with LEN first both ways (section 8.2.1.1), NFC-V from
 * REQ_FLAG on. Whole bytes only.
 */
static enum nfcs_nci_emul_rf_result frame_bfv(struct nfcs_card_model *card, const uint8_t *cmd,
					      size_t len, uint8_t *ans, size_t cap, size_t *ans_len)
{
	size_t n = 0U;
	uint8_t slot = 0U;
	bool bad = false;
	bool ok;

	if (card->tech == NFCS_CARD_MODEL_TECH_B) {
		ok = nfcs_card_model_rf_b(card, cmd, len, ans, cap, &n, &bad);
	} else if (card->tech == NFCS_CARD_MODEL_TECH_F) {
		/* The time slot is the controller's own business: ignored. */
		ok = nfcs_card_model_rf_f(card, cmd, len, ans, cap, &n, &slot, &bad);
	} else {
		ok = nfcs_card_model_rf_v(card, cmd, len, false, false, ans, cap, &n, &bad);
	}
	if (!ok) {
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	*ans_len = n;
	return bad ? NFCS_NCI_EMUL_RF_CORRUPT : NFCS_NCI_EMUL_RF_ANSWER;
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
	if ((card->kind != NFCS_CARD_MODEL_APDU) && (card->tech != NFCS_CARD_MODEL_TECH_A)) {
		return frame_bfv(card, cmd, len, ans, cap, ans_len);
	}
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

/*
 * RF_T3T_POLLING_CMD: its SENSF_REQ (SC, RC, TSN; NCI 2.0 Table 93) to the card as on air, LEN
 * and the command code first (Digital 2.3 Table 42), and bytes 2 on of its SENSF_RES back.
 */
static size_t on_sensf(void *ctx, const uint8_t req[4], uint8_t *res, size_t cap)
{
	struct nfcs_card_model *card = ctx;
	const uint8_t frame[SENSF_REQ_LEN] = {SENSF_REQ_LEN, SENSF_REQ, req[0],
					      req[1],        req[2],    req[3]};
	uint8_t tx[CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX];
	size_t n = 0U;
	uint8_t slot = 0U;
	bool bad = false;

	if (!nfcs_card_model_rf_f(card, frame, sizeof(frame), tx, sizeof(tx), &n, &slot, &bad) ||
	    bad || (n < 2U) || ((n - 2U) > cap)) {
		return 0U;
	}
	(void)memcpy(res, &tx[2], n - 2U);
	return n - 2U;
}

/* The target of the controller's RF model for @p card: its kind and identity (nci_emul_rf.h). */
static void target_of(struct nfcs_card_model *card, struct nfcs_nci_emul_rf_target *t)
{
	uint8_t res[V_RES_LEN];

	if (card->tech == NFCS_CARD_MODEL_TECH_B) {
		t->kind = (card->kind == NFCS_CARD_MODEL_APDU) ? NFCS_NCI_EMUL_RF_ISO_DEP_B
							       : NFCS_NCI_EMUL_RF_FRAME_B;
		t->sensb_res_len =
			(uint8_t)nfcs_card_model_poll_res(card, t->sensb_res, sizeof(t->sensb_res));
		if (card->kind == NFCS_CARD_MODEL_APDU) {
			/* MBLI 0, DID 0: the controller's ATTRIB carries DID 0 (chosen). Table 73.
			 */
			t->attrib_res[0] = 0x00U;
			t->attrib_res_len = 1U;
		}
	} else if (card->tech == NFCS_CARD_MODEL_TECH_F) {
		t->kind = NFCS_NCI_EMUL_RF_T3T;
		(void)nfcs_card_model_poll_res(card, t->sensf_res, sizeof(t->sensf_res));
		t->sensf = on_sensf;
	} else if (card->tech == NFCS_CARD_MODEL_TECH_V) {
		t->kind = NFCS_NCI_EMUL_RF_T5T;
		(void)nfcs_card_model_poll_res(card, res, sizeof(res));
		t->res_flag = res[0];
		t->dsfid = res[1];
		(void)memcpy(t->nfcid1, &res[2], NFCS_NCI_EMUL_RF_V_UID_LEN);
		t->nfcid1_len = NFCS_NCI_EMUL_RF_V_UID_LEN;
	} else {
		t->kind = (card->kind == NFCS_CARD_MODEL_APDU) ? NFCS_NCI_EMUL_RF_ISO_DEP
							       : NFCS_NCI_EMUL_RF_T2T;
		t->sens_res[0] = card->a.sens_res[0];
		t->sens_res[1] = card->a.sens_res[1];
		(void)memcpy(t->nfcid1, card->a.nfcid1, card->a.nfcid1_len);
		t->nfcid1_len = card->a.nfcid1_len;
		t->sel_res = card->a.sel_res;
		if (card->kind == NFCS_CARD_MODEL_APDU) {
			t->rats_res_len = (uint8_t)nfcs_card_model_ats(card, t->rats_res,
								       sizeof(t->rats_res));
		}
	}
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
	target_of(card, &t);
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
	.techs = BIT(NFCS_CARD_MODEL_TECH_A) | BIT(NFCS_CARD_MODEL_TECH_B) |
		 BIT(NFCS_CARD_MODEL_TECH_F) | BIT(NFCS_CARD_MODEL_TECH_V),
	.place = place,
	.add = add,
	.remove_card = remove_one,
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
