/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.9 and 12.6.1.2 (its NOTE),
 *          Tables 10, 11, 20 and 21; NFC Forum Digital Protocol 1.0 (2010-11-17) Table 53
 *          (NACK); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) RQ_T2T_CSE_017; NFC Forum
 *          NCI 2.0 section 8.2.1, Tables 70, 74, 96; NFC Forum Digital Protocol 2.3 Tables 28,
 *          33 (SENSB_RES), section 15.6.2 (ATTRIB Response)
 */

/* The tag models joined to the emulated NCI controller; see nci_rf_tags.h. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "nci_rf_tags.h"

/*
 * SENS_RES byte 1 by NFCID1 size: b8 b7 = 00b, 01b, 10b for single, double,
 * triple size, and bit frame SDD in b1; byte 2 00h. Digital 2.3 Tables 10, 11.
 */
#define SENS_RES_4  0x01U
#define SENS_RES_7  0x41U
#define SENS_RES_10 0x81U

/* NACK, 4 bits: 0h. Digital 1.0 Table 53. */
#define NACK      0x00U
#define NACK_BITS 4U

/* SLP_REQ. Digital 2.3 Table 21. */
#define SLP_REQ_0 0x50U
#define SLP_REQ_1 0x00U

/*
 * RATS response from its byte 2 (T0, TA, TB, TC): FSCI 8, TA TB TC present;
 * TA 00h; TB FWI 8, SFGI 0; TC 02h. Test values, not those of a product.
 */
static const uint8_t rats_res[] = {0x78U, 0x00U, 0x80U, 0x02U};

/* Not a protocol value: the models do not wait. */
#define MODEL_TIMEOUT K_MSEC(100)

static uint8_t sens_res0(uint8_t len)
{
	return (len == 4U) ? SENS_RES_4 : ((len == 7U) ? SENS_RES_7 : SENS_RES_10);
}

static void t2t_fall_back(struct nci_rf_t2t *j)
{
	if (j->active) {
		j->active = false;
		t2t_tag_fall_back(j->tag);
	}
}

static enum nfcs_nci_emul_rf_result t2t_frame(void *ctx, const uint8_t *cmd, size_t len,
					      uint8_t *ans, size_t cap, size_t *ans_len,
					      uint8_t *last_bits)
{
	struct nci_rf_t2t *j = ctx;
	uint8_t rx[T2T_TAG_READ_ANSWER] = {0};
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = len,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = MODEL_TIMEOUT,
	};
	bool sel2;
	int ret;

	j->frames++;
	if (len == 2U && cmd[0] == SLP_REQ_0 && cmd[1] == SLP_REQ_1) {
		/* SLEEP_A, no answer. Digital 2.3 section 6.9. */
		j->slp_reqs++;
		t2t_fall_back(j);
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	if (!j->active) {
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	sel2 = j->tag->pending;
	ret = t2t_tag_exchange(j->tag, &xfer);
	if (ret == -EPROTO) {
		ans[0] = NACK;
		*ans_len = 1U;
		*last_bits = NACK_BITS;
		t2t_fall_back(j);
		return NFCS_NCI_EMUL_RF_ANSWER;
	}
	if (ret == -EBADMSG) {
		return NFCS_NCI_EMUL_RF_CORRUPT;
	}
	if (ret == -ETIMEDOUT && sel2 && len == T2T_TAG_CMD_SS2_LEN) {
		/* The passive ACK of packet 2: the tag stays active. */
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	if (ret != 0) {
		t2t_fall_back(j);
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	*ans_len = MIN(xfer.rx_len, cap);
	memcpy(ans, rx, *ans_len);
	*last_bits = xfer.rx_last_bits;

	return NFCS_NCI_EMUL_RF_ANSWER;
}

static void t2t_event(void *ctx, enum nfcs_nci_emul_rf_event ev)
{
	struct nci_rf_t2t *j = ctx;

	switch (ev) {
	case NFCS_NCI_EMUL_RF_EV_POWER_UP:
		j->active = false;
		t2t_tag_power_up(j->tag);
		break;
	case NFCS_NCI_EMUL_RF_EV_ACTIVATED:
		j->active = true;
		j->activations++;
		break;
	default:
		t2t_fall_back(j);
		break;
	}
}

int nci_rf_t2t_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t2t *j,
		   struct t2t_tag *tag, const uint8_t *id, uint8_t len)
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_T2T,
		.sens_res = {sens_res0(len), 0x00U},
		.nfcid1_len = len,
		.sel_res = NCI_RF_SEL_RES_T2T,
		.frame = t2t_frame,
		.event = t2t_event,
		.ctx = j,
	};

	if (len > sizeof(t.nfcid1)) {
		return -EINVAL;
	}
	memset(j, 0, sizeof(*j));
	j->tag = tag;
	tag->air = true;
	tag->pending = false;
	tag->sector = 0U;
	memcpy(t.nfcid1, id, len);

	return nfcs_nci_emul_rf_add(emul, slot, &t);
}

static enum nfcs_nci_emul_rf_result t4t_apdu(void *ctx, const uint8_t *cmd, size_t len,
					     uint8_t *ans, size_t cap, size_t *ans_len,
					     uint8_t *last_bits)
{
	struct nci_rf_t4t *j = ctx;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = len,
		.rx = ans,
		.rx_cap = cap,
		.timeout = MODEL_TIMEOUT,
	};
	int ret;

	j->apdus++;
	*last_bits = 0U;
	ret = t4t_tag_exchange(j->tag, &xfer);
	if (ret == -EBADMSG) {
		return NFCS_NCI_EMUL_RF_CORRUPT;
	}
	if (ret == -EPROTO) {
		return NFCS_NCI_EMUL_RF_PROTOCOL;
	}
	if (ret != 0) {
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	*ans_len = xfer.rx_len;

	return NFCS_NCI_EMUL_RF_ANSWER;
}

static void t4t_event(void *ctx, enum nfcs_nci_emul_rf_event ev)
{
	struct nci_rf_t4t *j = ctx;

	if (ev == NFCS_NCI_EMUL_RF_EV_ACTIVATED) {
		j->activations++;
	}
}

int nci_rf_t4t_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t4t *j,
		   struct t4t_tag *tag, const uint8_t *id, uint8_t len)
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_ISO_DEP,
		.sens_res = {sens_res0(len), 0x00U},
		.nfcid1_len = len,
		.sel_res = NCI_RF_SEL_RES_ISO_DEP,
		.rats_res_len = sizeof(rats_res),
		.frame = t4t_apdu,
		.event = t4t_event,
		.ctx = j,
	};

	if (len > sizeof(t.nfcid1)) {
		return -EINVAL;
	}
	memset(j, 0, sizeof(*j));
	j->tag = tag;
	memcpy(t.nfcid1, id, len);
	memcpy(t.rats_res, rats_res, sizeof(rats_res));

	return nfcs_nci_emul_rf_add(emul, slot, &t);
}

/*
 * SENSB_RES from its byte 2 on, after the NFCID0: Application Data (AFI, CRC_B of
 * the AID, number of applications) and Protocol Info (bit rates, FSCI 8 with
 * Protocol_Type 1b, FWI 8). Test values, not those of a product. Digital 2.3
 * Tables 28, 33.
 */
static const uint8_t sensb_rest[] = {0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x81U, 0x80U};
/* The ATTRIB Response: MBLI 0, DID 0. Digital 2.3 section 15.6.2. */
static const uint8_t attrib_res[] = {0x00U};

int nci_rf_t4t_b_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t4t *j,
		     struct t4t_tag *tag, const uint8_t nfcid0[4])
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_ISO_DEP_B,
		.sensb_res_len = 4U + sizeof(sensb_rest),
		.attrib_res_len = sizeof(attrib_res),
		.frame = t4t_apdu,
		.event = t4t_event,
		.ctx = j,
	};

	memset(j, 0, sizeof(*j));
	j->tag = tag;
	memcpy(t.sensb_res, nfcid0, 4U);
	memcpy(&t.sensb_res[4], sensb_rest, sizeof(sensb_rest));
	memcpy(t.attrib_res, attrib_res, sizeof(attrib_res));

	return nfcs_nci_emul_rf_add(emul, slot, &t);
}

static enum nfcs_nci_emul_rf_result t5t_frame(void *ctx, const uint8_t *cmd, size_t len,
					      uint8_t *ans, size_t cap, size_t *ans_len,
					      uint8_t *last_bits)
{
	struct nci_rf_t5t *j = ctx;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = len,
		.rx = ans,
		.rx_cap = cap,
		.timeout = MODEL_TIMEOUT,
	};
	int ret;

	j->frames++;
	*last_bits = 0U;
	ret = t5t_tag_exchange(j->tag, &xfer);
	if (ret == -EBADMSG) {
		return NFCS_NCI_EMUL_RF_CORRUPT;
	}
	if (ret != 0) {
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	*ans_len = xfer.rx_len;

	return NFCS_NCI_EMUL_RF_ANSWER;
}

static void t5t_event(void *ctx, enum nfcs_nci_emul_rf_event ev)
{
	struct nci_rf_t5t *j = ctx;

	if (ev == NFCS_NCI_EMUL_RF_EV_ACTIVATED) {
		j->activations++;
	}
}

int nci_rf_t5t_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t5t *j,
		   struct t5t_tag *tag, uint8_t dsfid)
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_T5T,
		.nfcid1_len = NFCS_NCI_EMUL_RF_V_UID_LEN,
		.dsfid = dsfid,
		.frame = t5t_frame,
		.event = t5t_event,
		.ctx = j,
	};

	memset(j, 0, sizeof(*j));
	j->tag = tag;
	memcpy(t.nfcid1, tag->uid, T5T_TAG_UID_LEN);

	return nfcs_nci_emul_rf_add(emul, slot, &t);
}
