/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2, 6.2, 7.1-7.3, 8.2, 8.3, Tables 20, 48, 49, 66-68,
 *          77-81, 95, 97, 129, 131, 133, 134, 139; NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          section 6.9, Table 21 (SLP_REQ); NCI 2.0 sections 5.2.2, 5.2.6, 5.2.7, 6.1.8, 6.1.9,
 *          6.3, 8.3.3, Tables 10, 33-36, 49-55, 59, 69, 71, 98, 99, 116, 130, 138 (listen side);
 *          NCI 2.0 Tables 70, 74, 96, 132 (NFC-B and NFC-V in Poll Mode)
 */

/*
 * The RF side of the generic emulated NCI controller (nci_emul_rf.h),
 * written from the controller's side of NCI 2.0.
 *
 * The lock is held over every handler, the target hooks included, and over
 * the calls into the generic controller that queue what the handler sends:
 * so a poll on the work queue and a command of the host never interleave,
 * and what the controller sends keeps the order of its state changes.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include "nci_emul.h"
#include "nci_emul_rf.h"

/* RF Management opcodes. NCI 2.0 Table 139. */
#define OID_DISCOVER_MAP    0x00U
#define OID_SET_ROUTING     0x01U
#define OID_DISCOVER        0x03U
#define OID_DISCOVER_SELECT 0x04U
#define OID_DEACTIVATE      0x06U
#define OID_NAK_PRESENCE    0x10U
#define OID_T3T_POLLING     0x08U

/* Core opcodes. NCI 2.0 Table 139. */
#define OID_GENERIC_ERROR   0x07U
#define OID_INTERFACE_ERROR 0x08U

/* Status codes. NCI 2.0 Table 129. */
#define ST_OK                0x00U
#define ST_REJECTED          0x01U
#define ST_FRAME_CORRUPTED   0x02U
#define ST_FAILED            0x03U
#define ST_SEMANTIC_ERROR    0x06U
#define ST_OK_1_BIT          0x11U
#define ST_ALREADY_STARTED   0xA0U
#define ST_ACTIVATION_FAILED 0xA1U
#define ST_TRANSMISSION_EXC  0xB0U
#define ST_PROTOCOL_EXC      0xB1U
#define ST_TIMEOUT_EXC       0xB2U

/* RF Protocols. NCI 2.0 Table 133. */
#define PROTO_UNDETERMINED 0x00U
#define PROTO_T2T          0x02U
#define PROTO_T3T          0x03U
#define PROTO_ISO_DEP      0x04U
#define PROTO_T5T          0x06U
/* The proprietary range. NCI 2.0 Table 133. */
#define PROTO_PROP_FIRST   0x80U
#define PROTO_PROP_LAST    0xFEU

/* RF Interfaces; the proprietary range. NCI 2.0 Table 134. */
#define INTF_FRAME      0x01U
#define INTF_ISO_DEP    0x02U
#define INTF_PROP_FIRST 0x80U
#define INTF_PROP_LAST  0xFEU

/* NFC_A_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_A_POLL 0x00U
/* NFC_B_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_B_POLL 0x01U
/* NFC_F_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_F_POLL 0x02U
/* NFC_V_PASSIVE_POLL_MODE. NCI 2.0 Table 131. */
#define MODE_V_POLL 0x06U

/* NFC_A_PASSIVE_LISTEN_MODE, NFC_B_PASSIVE_LISTEN_MODE. NCI 2.0 Table 131. */
#define MODE_A_LISTEN 0x80U
#define MODE_B_LISTEN 0x81U

/* NFC_RF_TECHNOLOGY_A and _B. NCI 2.0 Table 130. */
#define TECH_A 0x00U
#define TECH_B 0x01U

/* Bit rate 106 kbit/s. NCI 2.0 Table 132. */
#define BIT_RATE_106      0x00U
/* 212 kbit/s: NCI 2.0 Table 132, and the Bit Rate of Table 72. */
#define BIT_RATE_212      0x01U
/* 26 kbit/s, NFC-V. NCI 2.0 Table 132. */
#define BIT_RATE_26       0x20U
/* SENSF_RES Response Length of Table 72, and its longest in Table 93. */
#define SENSF_RES_LEN     16U
#define SENSF_RES_LEN_MAX 18U

/* Mode octet of a mapping: b0 Poll Mode. NCI 2.0 Table 49. */
#define MAP_MODE_POLL   BIT(0)
/* b1 Listen Mode. NCI 2.0 Table 49. */
#define MAP_MODE_LISTEN BIT(1)

/* Listen Mode Routing Entry Types, the low nibble of Qualifier-Type. NCI 2.0 Tables 52, 53. */
#define ROUTE_TYPE_MASK   0x0FU
#define ROUTE_TECH        0x0U
#define ROUTE_PROTO       0x1U
#define ROUTE_AID         0x2U
/* Value of a technology- or protocol-based entry: Route, Power State, one octet. Tables 54, 55. */
#define ROUTE_VALUE_LEN   3U
/* DH-NFCEE. NCI 2.0 Table 116. */
#define NFCEE_DH          0x00U
/* Power State b0: Switched On. NCI 2.0 Table 59. */
#define POWER_SWITCHED_ON BIT(0)
/* NFCC Features octet 1: b1 technology, b2 protocol, b3 AID based routing. NCI 2.0 Table 10. */
#define FEAT_ROUTE_TECH   BIT(1)
#define FEAT_ROUTE_PROTO  BIT(2)
#define FEAT_ROUTE_AID    BIT(3)

/* LA_SEL_INFO and LB_SENSB_INFO. NCI 2.0 Table 138. */
#define CFG_LA_SEL_INFO    0x32U
#define CFG_LB_SENSB_INFO  0x38U
/* LA_SEL_INFO b5 and LB_SENSB_INFO b0: ISO-DEP supported. NCI 2.0 Tables 34, 36. */
#define SEL_INFO_ISO_DEP   BIT(5)
#define SENSB_INFO_ISO_DEP BIT(0)

/* Deactivation Types and Reasons. NCI 2.0 Tables 80, 81. */
#define DEACT_IDLE      0x00U
#define DEACT_SLEEP     0x01U
#define DEACT_SLEEP_AF  0x02U
#define DEACT_DISCOVERY 0x03U
#define REASON_DH       0x00U
#define REASON_ENDPOINT 0x01U
#define REASON_LINK     0x02U
#define REASON_DH_ERROR 0x04U

/* Notification Type of RF_DISCOVER_NTF. NCI 2.0 Table 66. */
#define NTF_LAST       0x00U
#define NTF_LAST_LIMIT 0x01U
#define NTF_MORE       0x02U

/* SLP_REQ. Digital 2.3 section 6.9, Table 21. */
#define SLP_REQ_0 0x50U
#define SLP_REQ_1 0x00U

/* Test values of the model's defaults (nci_emul_rf.h). */
#define DEFAULT_DEVICES_LIMIT 4U
#define DEFAULT_PERIOD_US     5000U
#define DEFAULT_MAX_PAYLOAD   255U
#define DEFAULT_CREDITS       1U
/* Status codes for the presence octets of NCI 2.0 section 8.3.2.5. */
#define DEFAULT_PRESENCE_OK   0x00U
#define DEFAULT_PRESENCE_GONE 0x03U

static struct nfcs_nci_emul_rf *rf_of(struct nfcs_nci_emul *emul)
{
	return emul->rf;
}

static void target_event(struct nfcs_nci_emul_rf *rf, uint8_t slot, enum nfcs_nci_emul_rf_event ev)
{
	const struct nfcs_nci_emul_rf_target *t = &rf->targets[slot];

	if (t->event != NULL) {
		t->event(t->ctx, ev);
	}
}

static bool is_f(const struct nfcs_nci_emul_rf_target *t)
{
	return t->kind == NFCS_NCI_EMUL_RF_T3T;
}

static bool is_b(const struct nfcs_nci_emul_rf_target *t)
{
	return (t->kind == NFCS_NCI_EMUL_RF_ISO_DEP_B) || (t->kind == NFCS_NCI_EMUL_RF_FRAME_B);
}

static bool is_v(const struct nfcs_nci_emul_rf_target *t)
{
	return t->kind == NFCS_NCI_EMUL_RF_T5T;
}

static uint8_t mode_of(const struct nfcs_nci_emul_rf_target *t)
{
	if (is_f(t)) {
		return MODE_F_POLL;
	}
	if (is_b(t)) {
		return MODE_B_POLL;
	}

	return is_v(t) ? MODE_V_POLL : MODE_A_POLL;
}

/* The discovery names the technology of @p t. */
static bool polled(const struct nfcs_nci_emul_rf *rf, const struct nfcs_nci_emul_rf_target *t)
{
	if (is_f(t)) {
		return rf->poll_f;
	}
	if (is_b(t)) {
		return rf->poll_b;
	}

	return is_v(t) ? rf->poll_v : rf->poll_a;
}

/* An ISO-DEP target: the protocol runs inside the controller (A or B). */
static bool is_isodep(const struct nfcs_nci_emul_rf_target *t)
{
	return (t->kind == NFCS_NCI_EMUL_RF_ISO_DEP) || (t->kind == NFCS_NCI_EMUL_RF_ISO_DEP_B);
}

/*
 * Table 68: SENS_RES, NFCID1 Length, NFCID1, SEL_RES Length, SEL_RES, HRx
 * Length; for NFC-B Table 70: SENSB_RES Response Length, SENSB_RES Response;
 * for NFC-F Table 72: Bit Rate, SENSF_RES Response Length, SENSF_RES; for NFC-V
 * Table 74: RES_FLAG, DSFID, UID.
 */
static size_t put_tech_params(const struct nfcs_nci_emul_rf_target *t, uint8_t *out)
{
	size_t n = 0U;

	if (is_b(t)) {
		out[n++] = t->sensb_res_len;
		(void)memcpy(&out[n], t->sensb_res, t->sensb_res_len);
		return n + t->sensb_res_len;
	}
	if (is_v(t)) {
		out[n++] = t->res_flag;
		out[n++] = t->dsfid;
		(void)memcpy(&out[n], t->nfcid1, NFCS_NCI_EMUL_RF_V_UID_LEN);
		return n + NFCS_NCI_EMUL_RF_V_UID_LEN;
	}
	if (is_f(t)) {
		out[n++] = BIT_RATE_212;
		out[n++] = SENSF_RES_LEN;
		(void)memcpy(&out[n], t->sensf_res, SENSF_RES_LEN);
		return n + SENSF_RES_LEN;
	}

	out[n++] = t->sens_res[0];
	out[n++] = t->sens_res[1];
	out[n++] = t->nfcid1_len;
	(void)memcpy(&out[n], t->nfcid1, t->nfcid1_len);
	n += t->nfcid1_len;
	out[n++] = 1U;
	out[n++] = t->sel_res;
	out[n++] = 0U;

	return n;
}

static uint8_t proto_of(const struct nfcs_nci_emul_rf_target *t)
{
	if (t->kind == NFCS_NCI_EMUL_RF_PROP) {
		return t->protocol;
	}

	if (is_f(t)) {
		return PROTO_T3T;
	}
	if (is_v(t)) {
		return PROTO_T5T;
	}
	if (t->kind == NFCS_NCI_EMUL_RF_FRAME_B) {
		return PROTO_UNDETERMINED;
	}

	return is_isodep(t) ? PROTO_ISO_DEP : PROTO_T2T;
}

/* The interface a protocol is mapped to in Poll Mode. NCI 2.0 section 6.2. */
static uint8_t intf_of_locked(const struct nfcs_nci_emul_rf *rf,
			      const struct nfcs_nci_emul_rf_target *t)
{
	if (is_isodep(t)) {
		return rf->isodep_intf;
	}
	if (t->kind == NFCS_NCI_EMUL_RF_PROP) {
		for (uint8_t i = 0U; i < rf->prop_map_count; i++) {
			if (rf->prop_map[i][0] == t->protocol) {
				return rf->prop_map[i][1];
			}
		}
	}

	return INTF_FRAME;
}

/* RF_INTF_ACTIVATED_NTF for @p slot on @p intf, RFST_POLL_ACTIVE. NCI 2.0 Tables 78, 95. */
static void activate_locked(struct nfcs_nci_emul_rf *rf, uint8_t slot, uint8_t intf,
			    uint32_t delay_us)
{
	const struct nfcs_nci_emul_rf_target *t = &rf->targets[slot];
	uint8_t p[64];
	size_t n = 0U;
	size_t tl;
	uint8_t rate;

	p[n++] = (uint8_t)(slot + 1U);
	p[n++] = intf;
	p[n++] = proto_of(t);
	p[n++] = mode_of(t);
	p[n++] = rf->max_payload;
	p[n++] = rf->credits;
	tl = put_tech_params(t, &p[n + 1U]);
	p[n] = (uint8_t)tl;
	n += 1U + tl;
	p[n++] = mode_of(t);
	rate = is_f(t) ? BIT_RATE_212 : (is_v(t) ? BIT_RATE_26 : BIT_RATE_106);
	p[n++] = rate;
	p[n++] = rate;
	if (intf == INTF_ISO_DEP) {
		/* The RATS Response of Table 95, or for NFC-B the ATTRIB Response of Table 96. */
		const uint8_t *act = is_b(t) ? t->attrib_res : t->rats_res;
		uint8_t act_len = is_b(t) ? t->attrib_res_len : t->rats_res_len;

		p[n++] = (uint8_t)(1U + act_len);
		p[n++] = act_len;
		(void)memcpy(&p[n], act, act_len);
		n += act_len;
	} else {
		/* No Activation Parameters on the Frame RF Interface. NCI 2.0 section 8.2.3.2. */
		p[n++] = 0U;
	}
	rf->state = NFCS_NCI_EMUL_RFST_POLL_ACTIVE;
	rf->active = slot;
	rf->active_intf = intf;
	rf->stats.activations++;
	target_event(rf, slot, NFCS_NCI_EMUL_RF_EV_ACTIVATED);
	(void)nfcs_nci_emul_queue_activated(rf->emul, p, n, delay_us);
}

static void schedule_poll_locked(struct nfcs_nci_emul_rf *rf)
{
	(void)k_work_reschedule(&rf->poll_work, K_USEC(rf->period_us));
}

/* One poll in RFST_DISCOVERY. NCI 2.0 sections 5.2.2, 7.1. */
static void poll_locked(struct nfcs_nci_emul_rf *rf)
{
	uint8_t found[NFCS_NCI_EMUL_RF_TARGETS_MAX];
	uint8_t count = 0U;
	bool more = false;

	rf->stats.polls++;
	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_RF_TARGETS_MAX; i++) {
		if (!rf->present[i] || !polled(rf, &rf->targets[i])) {
			continue;
		}
		/* The field was off during the Idle Duration before: power-up. */
		target_event(rf, i, NFCS_NCI_EMUL_RF_EV_POWER_UP);
		if (count < rf->devices_limit) {
			found[count++] = i;
		} else {
			more = true;
		}
	}

	if (count == 0U) {
		/* Nothing answered: the next poll comes when a target enters the field. */
		return;
	}
	if (count == 1U) {
		activate_locked(rf, found[0], intf_of_locked(rf, &rf->targets[found[0]]), 0U);
		return;
	}

	rf->series = 0U;
	for (uint8_t k = 0U; k < count; k++) {
		const struct nfcs_nci_emul_rf_target *t = &rf->targets[found[k]];
		uint8_t p[32];
		size_t n = 0U;
		size_t tl;

		/* RF_DISCOVER_NTF. NCI 2.0 Table 66. */
		p[n++] = (uint8_t)(found[k] + 1U);
		p[n++] = proto_of(t);
		p[n++] = mode_of(t);
		tl = put_tech_params(t, &p[n + 1U]);
		p[n] = (uint8_t)tl;
		n += 1U + tl;
		p[n++] = (k + 1U < count) ? NTF_MORE : (more ? NTF_LAST_LIMIT : NTF_LAST);
		rf->series |= (uint8_t)BIT(found[k]);
		rf->stats.discover_ntfs++;
		(void)nfcs_nci_emul_queue_ntf(rf->emul, NFCS_NCI_EMUL_GID_RF, OID_DISCOVER, p, n,
					      0U);
	}
	rf->state = NFCS_NCI_EMUL_RFST_W4_HOST_SELECT;
}

/* ---- Listen side: the remote reader ---- */

/* Why the controller does not serve the reader now; NULL when it does. */
static const char *reader_refusal_locked(struct nfcs_nci_emul_rf *rf)
{
	uint8_t tech = rf->reader.tech;
	uint8_t v = 0U;
	size_t n = 0U;
	int ret;

	if ((rf->listen_techs & BIT(tech)) == 0U) {
		return "discovery does not listen on the technology";
	}
	if (rf->isodep_listen_intf != INTF_ISO_DEP) {
		return "ISO-DEP is not mapped to the ISO-DEP RF Interface in Listen Mode";
	}
	if (!rf->route_isodep && ((rf->route_techs & BIT(tech)) == 0U)) {
		return "no route to the DH";
	}
	ret = nfcs_nci_emul_cfg_get(
		rf->emul, (tech == TECH_A) ? CFG_LA_SEL_INFO : CFG_LB_SENSB_INFO, &v, 1U, &n);
	if ((ret != 0) || (n != 1U) ||
	    ((v & ((tech == TECH_A) ? SEL_INFO_ISO_DEP : SENSB_INFO_ISO_DEP)) == 0U)) {
		return "the configuration does not announce ISO-DEP";
	}

	return NULL;
}

/* After the host's answer to the last command: the reader's end. */
static void reader_end_locked(struct nfcs_nci_emul_rf *rf)
{
	rf->reader_st.done = true;
	switch (rf->reader.end) {
	case NFCS_NCI_EMUL_RF_READER_DESELECT:
		/* After S(DESELECT). NCI 2.0 sections 5.2.6, 8.3.3.3. */
		(void)nfcs_nci_emul_deactivate(rf->emul, DEACT_SLEEP, REASON_ENDPOINT, 0U);
		rf->state = NFCS_NCI_EMUL_RFST_LISTEN_SLEEP;
		break;
	case NFCS_NCI_EMUL_RF_READER_FIELD_OFF:
		/* The listener leaves Listen Mode. NCI 2.0 section 5.2.6. */
		(void)nfcs_nci_emul_deactivate(rf->emul, DEACT_DISCOVERY, REASON_LINK, 0U);
		rf->state = NFCS_NCI_EMUL_RFST_DISCOVERY;
		break;
	case NFCS_NCI_EMUL_RF_READER_IDLE:
		/* Not NCI 2.0 section 5.2.6: RFST_IDLE until the next RF_DISCOVER_CMD. */
		(void)nfcs_nci_emul_deactivate(rf->emul, DEACT_IDLE, REASON_LINK, 0U);
		rf->state = NFCS_NCI_EMUL_RFST_IDLE;
		break;
	default:
		break;
	}
}

static void reader_next_locked(struct nfcs_nci_emul_rf *rf)
{
	const struct nfcs_nci_emul_rf_apdu *c;

	if (rf->reader_next >= rf->reader.count) {
		reader_end_locked(rf);
		return;
	}
	c = &rf->reader.cmds[rf->reader_next];
	/* One APDU, one data message to the host. NCI 2.0 section 8.3.1.2. */
	(void)nfcs_nci_emul_queue_data(rf->emul, 0U, 0U, c->data, c->len, 0U);
	if ((rf->reader.end == NFCS_NCI_EMUL_RF_READER_LEAVE) &&
	    ((rf->reader_next + 1U) == rf->reader.count)) {
		/* The field goes before the answer. NCI 2.0 section 5.2.6. */
		rf->reader_st.done = true;
		(void)nfcs_nci_emul_deactivate(rf->emul, DEACT_DISCOVERY, REASON_LINK, 0U);
		rf->state = NFCS_NCI_EMUL_RFST_DISCOVERY;
	}
}

/* The reader, armed, activates the card when the controller serves it. */
static void reader_try_locked(struct nfcs_nci_emul_rf *rf)
{
	const struct nfcs_nci_emul_rf_reader *r = &rf->reader;
	uint8_t p[32];
	size_t n = 0U;

	if (!rf->reader_armed) {
		return;
	}
	rf->reader_st.refused = reader_refusal_locked(rf);
	if (rf->reader_st.refused != NULL) {
		return;
	}
	/* RF_INTF_ACTIVATED_NTF in Listen Mode. NCI 2.0 Tables 78, 69, 71, 98, 99. */
	p[n++] = 0x01U;
	p[n++] = INTF_ISO_DEP;
	p[n++] = PROTO_ISO_DEP;
	p[n++] = (r->tech == TECH_A) ? MODE_A_LISTEN : MODE_B_LISTEN;
	p[n++] = rf->max_payload;
	p[n++] = rf->credits;
	if (r->tech == TECH_A) {
		/* No NFC-A Listen Mode parameters. Table 69. */
		p[n++] = 0U;
	} else {
		/* SENSB_REQ byte 2, the AFI: 00h, all families. Table 71. */
		p[n++] = 1U;
		p[n++] = 0x00U;
	}
	p[n++] = p[3];
	p[n++] = BIT_RATE_106;
	p[n++] = BIT_RATE_106;
	p[n++] = r->act_len;
	(void)memcpy(&p[n], r->act, r->act_len);
	n += r->act_len;
	rf->reader_armed = false;
	rf->reader_next = 0U;
	rf->reader_st.activations++;
	rf->state = NFCS_NCI_EMUL_RFST_LISTEN_ACTIVE;
	rf->stats.activations++;
	(void)nfcs_nci_emul_queue_activated(rf->emul, p, n, 0U);
	reader_next_locked(rf);
}

/* A data message of the host in RFST_LISTEN_ACTIVE: the answer to the reader's command. */
static void reader_answer_locked(struct nfcs_nci_emul_rf *rf, const uint8_t *p, size_t len)
{
	uint8_t i = rf->reader_next;

	if (i >= rf->reader.count) {
		nfcs_nci_emul_violate(rf->emul, "listen: host data with no command to answer");
		return;
	}
	rf->reader_len[i] = (uint16_t)MIN(len, (size_t)NFCS_NCI_EMUL_RF_READER_RSP_MAX);
	(void)memcpy(rf->reader_rsp[i], p, rf->reader_len[i]);
	rf->reader_st.answers++;
	rf->reader_next++;
	reader_next_locked(rf);
}

static void poll_work_fn(struct k_work *work)
{
	struct k_work_delayable *dw = k_work_delayable_from_work(work);
	struct nfcs_nci_emul_rf *rf = CONTAINER_OF(dw, struct nfcs_nci_emul_rf, poll_work);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	if ((rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_DISCOVERY) ||
	    (rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_LISTEN_SLEEP)) {
		reader_try_locked(rf);
	}
	if ((rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_DISCOVERY) &&
	    (rf->poll_a || rf->poll_b || rf->poll_f || rf->poll_v) && !rf->no_polling) {
		poll_locked(rf);
	}
	k_spin_unlock(&rf->lock, key);
}

static void reply_status(struct nfcs_nci_emul_rf *rf, uint8_t oid, uint8_t status)
{
	nfcs_nci_emul_reply(rf->emul, NFCS_NCI_EMUL_GID_RF, oid, &status, 1U);
}

static void cmd_map_locked(struct nfcs_nci_emul_rf *rf, const uint8_t *p, size_t len)
{
	rf->stats.map_cmds++;
	if (rf->state != (uint8_t)NFCS_NCI_EMUL_RFST_IDLE) {
		/* Only in RFST_IDLE. NCI 2.0 section 5.2.1. */
		reply_status(rf, OID_DISCOVER_MAP, ST_SEMANTIC_ERROR);
		return;
	}
	if (len < 1U || len != 1U + 3U * (size_t)p[0]) {
		reply_status(rf, OID_DISCOVER_MAP, ST_REJECTED);
		return;
	}
	/* Unmapped protocols go to the Frame RF Interface. NCI 2.0 section 6.2. */
	rf->isodep_intf = INTF_FRAME;
	rf->prop_map_count = 0U;
	rf->isodep_listen_intf = INTF_FRAME;
	for (uint8_t i = 0U; i < p[0]; i++) {
		const uint8_t *m = &p[1U + 3U * i];

		if (m[0] == PROTO_ISO_DEP && (m[1] & MAP_MODE_POLL) != 0U) {
			rf->isodep_intf = m[2];
		}
		if (m[0] >= PROTO_PROP_FIRST && m[0] <= PROTO_PROP_LAST &&
		    (m[1] & MAP_MODE_POLL) != 0U &&
		    rf->prop_map_count < NFCS_NCI_EMUL_RF_PROP_MAPS) {
			rf->prop_map[rf->prop_map_count][0] = m[0];
			rf->prop_map[rf->prop_map_count][1] = m[2];
			rf->prop_map_count++;
		}
		if (m[0] == PROTO_ISO_DEP && (m[1] & MAP_MODE_LISTEN) != 0U) {
			rf->isodep_listen_intf = m[2];
		}
	}
	reply_status(rf, OID_DISCOVER_MAP, ST_OK);
}

static void cmd_discover_locked(struct nfcs_nci_emul_rf *rf, const uint8_t *p, size_t len)
{
	bool poll_a = false;
	bool poll_b = false;
	bool poll_f = false;
	bool poll_v = false;
	uint8_t listen = 0U;

	rf->stats.discover_cmds++;
	if (rf->state != (uint8_t)NFCS_NCI_EMUL_RFST_IDLE) {
		reply_status(rf, OID_DISCOVER, ST_ALREADY_STARTED);
		return;
	}
	if (len < 1U || len != 1U + 2U * (size_t)p[0]) {
		reply_status(rf, OID_DISCOVER, ST_REJECTED);
		return;
	}
	for (uint8_t i = 0U; i < p[0]; i++) {
		if (p[1U + 2U * i] == MODE_A_POLL) {
			poll_a = true;
		} else if (p[1U + 2U * i] == MODE_B_POLL) {
			poll_b = true;
		} else if (p[1U + 2U * i] == MODE_F_POLL) {
			poll_f = true;
		} else if (p[1U + 2U * i] == MODE_V_POLL) {
			poll_v = true;
		} else if (p[1U + 2U * i] == MODE_A_LISTEN) {
			listen |= (uint8_t)BIT(TECH_A);
		} else if (p[1U + 2U * i] == MODE_B_LISTEN) {
			listen |= (uint8_t)BIT(TECH_B);
		} else {
			/* Another mode: not modelled, left out. */
		}
	}
	if (!poll_a && !poll_b && !poll_f && !poll_v && (listen == 0U)) {
		/* The model polls NFC-A, -B, -F and -V and listens on NFC-A and NFC-B only. */
		reply_status(rf, OID_DISCOVER, ST_REJECTED);
		return;
	}
	reply_status(rf, OID_DISCOVER, ST_OK);
	rf->no_polling =
		(rf->discover_floor_end != 0) && (k_uptime_ticks() < rf->discover_floor_end);
	rf->poll_a = poll_a;
	rf->poll_b = poll_b;
	rf->poll_f = poll_f;
	rf->poll_v = poll_v;
	rf->listen_techs = listen;
	rf->state = NFCS_NCI_EMUL_RFST_DISCOVERY;
	schedule_poll_locked(rf);
}

static void cmd_select_locked(struct nfcs_nci_emul_rf *rf, const uint8_t *p, size_t len)
{
	uint8_t slot;

	rf->stats.select_cmds++;
	if (rf->state != (uint8_t)NFCS_NCI_EMUL_RFST_W4_HOST_SELECT) {
		reply_status(rf, OID_DISCOVER_SELECT, ST_SEMANTIC_ERROR);
		return;
	}
	/* RF Discovery ID, RF Protocol, RF Interface. NCI 2.0 Table 77. */
	if (len != 3U || p[0] == 0U || p[0] > NFCS_NCI_EMUL_RF_TARGETS_MAX ||
	    (rf->series & BIT(p[0] - 1U)) == 0U || p[1] != proto_of(&rf->targets[p[0] - 1U]) ||
	    (p[2] != INTF_FRAME && p[2] != INTF_ISO_DEP &&
	     p[2] != intf_of_locked(rf, &rf->targets[p[0] - 1U])) ||
	    (p[2] == INTF_ISO_DEP && p[1] != PROTO_ISO_DEP)) {
		reply_status(rf, OID_DISCOVER_SELECT, ST_REJECTED);
		return;
	}
	slot = p[0] - 1U;
	reply_status(rf, OID_DISCOVER_SELECT, ST_OK);
	if (!rf->present[slot]) {
		/* NCI 2.0 section 5.2.4: stays in RFST_W4_HOST_SELECT. */
		uint8_t st = ST_ACTIVATION_FAILED;

		(void)nfcs_nci_emul_queue_ntf(rf->emul, NFCS_NCI_EMUL_GID_CORE, OID_GENERIC_ERROR,
					      &st, 1U, 0U);
		return;
	}
	activate_locked(rf, slot, p[2], 0U);
}

/* RF_DEACTIVATE_CMD in RFST_LISTEN_ACTIVE on the ISO-DEP RF Interface. NCI 2.0 5.2.6, 8.3.3.3. */
static void deactivate_listen_locked(struct nfcs_nci_emul_rf *rf, uint8_t type)
{
	if ((type != DEACT_IDLE) && (type != DEACT_DISCOVERY)) {
		reply_status(rf, OID_DEACTIVATE, ST_REJECTED);
		return;
	}
	reply_status(rf, OID_DEACTIVATE, ST_OK);
	(void)nfcs_nci_emul_deactivate(rf->emul, type, REASON_DH, 0U);
	if (type == DEACT_IDLE) {
		(void)k_work_cancel_delayable(&rf->poll_work);
		rf->state = NFCS_NCI_EMUL_RFST_IDLE;
	} else {
		rf->state = NFCS_NCI_EMUL_RFST_DISCOVERY;
	}
}

/* RF_SET_LISTEN_MODE_ROUTING_CMD. NCI 2.0 section 6.3.2, Tables 50-55, 59. */
static void cmd_routing_locked(struct nfcs_nci_emul_rf *rf, const uint8_t *p, size_t len)
{
	struct nfcs_nci_emul_init_info ii;
	size_t off = 2U;

	rf->stats.routing_cmds++;
	if (rf->state != (uint8_t)NFCS_NCI_EMUL_RFST_IDLE) {
		reply_status(rf, OID_SET_ROUTING, ST_SEMANTIC_ERROR);
		return;
	}
	if ((len < 2U) || (p[0] > 1U) || (p[1] == 0U)) {
		reply_status(rf, OID_SET_ROUTING, ST_REJECTED);
		return;
	}
	nfcs_nci_emul_init_info_get(rf->emul, &ii);
	for (uint8_t i = 0U; i < p[1]; i++) {
		uint8_t type;
		uint8_t l;
		const uint8_t *v;

		if ((off + 2U) > len) {
			rf->pend_bad = true;
			break;
		}
		type = p[off] & ROUTE_TYPE_MASK;
		l = p[off + 1U];
		v = &p[off + 2U];
		if ((off + 2U + l) > len) {
			rf->pend_bad = true;
			break;
		}
		rf->pend_size += (uint16_t)2U + (uint16_t)l;
		if (((type == ROUTE_TECH) && ((ii.features[1] & FEAT_ROUTE_TECH) == 0U)) ||
		    ((type == ROUTE_PROTO) && ((ii.features[1] & FEAT_ROUTE_PROTO) == 0U)) ||
		    ((type == ROUTE_AID) && ((ii.features[1] & FEAT_ROUTE_AID) == 0U)) ||
		    (type > ROUTE_AID)) {
			rf->pend_bad = true;
		} else if ((type != ROUTE_AID) && (l != ROUTE_VALUE_LEN)) {
			rf->pend_bad = true;
		} else if ((type != ROUTE_AID) && (v[0] == NFCEE_DH) &&
			   ((v[1] & POWER_SWITCHED_ON) != 0U)) {
			if (type == ROUTE_PROTO) {
				rf->pend_isodep = rf->pend_isodep || (v[2] == PROTO_ISO_DEP);
			} else if (v[2] <= TECH_B) {
				rf->pend_techs |= (uint8_t)BIT(v[2]);
			} else {
				/* Another technology: not modelled. */
			}
		} else {
			/* Another route or power state: not to the DH when switched on. */
		}
		off += 2U + (size_t)l;
	}
	if (p[0] == 1U && !rf->pend_bad) {
		/* More to follow: effective after the last. */
		reply_status(rf, OID_SET_ROUTING, ST_OK);
		return;
	}
	if (rf->pend_bad || (rf->pend_size >= ii.max_routing_table)) {
		/* The table is emptied. NCI 2.0 section 6.3.2. */
		nfcs_nci_emul_violate(rf->emul, "listen routing the controller did not announce");
		rf->route_isodep = false;
		rf->route_techs = 0U;
		reply_status(rf, OID_SET_ROUTING, ST_FAILED);
	} else {
		rf->route_isodep = rf->pend_isodep;
		rf->route_techs = rf->pend_techs;
		reply_status(rf, OID_SET_ROUTING, ST_OK);
	}
	rf->pend_isodep = false;
	rf->pend_techs = 0U;
	rf->pend_size = 0U;
	rf->pend_bad = false;
}

static void cmd_deactivate_locked(struct nfcs_nci_emul_rf *rf, const uint8_t *p, size_t len)
{
	uint8_t type;
	uint8_t reason = REASON_DH;
	bool isodep;

	if (len != 1U) {
		reply_status(rf, OID_DEACTIVATE, ST_REJECTED);
		return;
	}
	type = p[0];
	rf->stats.deactivate_cmds[MIN(type, 3U)]++;
	rf->stats.last_deactivate = type;
	/* The floor runs from the response; one that leaves the state is no matter. */
	if (rf->discover_floor_ms != 0U) {
		rf->discover_floor_end =
			k_uptime_ticks() + k_ms_to_ticks_ceil64(rf->discover_floor_ms);
	}
	rf->no_polling = false;
	if (rf->loss_before_deact && (rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_POLL_ACTIVE)) {
		/* nfcs_nci_emul_rf_link_loss_before_deactivate(): lost first. */
		rf->loss_before_deact = false;
		(void)nfcs_nci_emul_deactivate(rf->emul, DEACT_DISCOVERY, REASON_LINK, 0U);
		target_event(rf, rf->active, NFCS_NCI_EMUL_RF_EV_DEACTIVATED);
		rf->state = NFCS_NCI_EMUL_RFST_DISCOVERY;
	}

	switch (rf->state) {
	case NFCS_NCI_EMUL_RFST_DISCOVERY:
	case NFCS_NCI_EMUL_RFST_W4_HOST_SELECT:
		/* The type is ignored: RFST_IDLE. NCI 2.0 sections 5.2.2-5.2.4. */
		(void)k_work_cancel_delayable(&rf->poll_work);
		rf->state = NFCS_NCI_EMUL_RFST_IDLE;
		reply_status(rf, OID_DEACTIVATE, ST_OK);
		return;
	case NFCS_NCI_EMUL_RFST_POLL_ACTIVE:
		break;
	case NFCS_NCI_EMUL_RFST_LISTEN_ACTIVE:
		deactivate_listen_locked(rf, type);
		return;
	case NFCS_NCI_EMUL_RFST_LISTEN_SLEEP:
		/* Only Idle Mode is named here. NCI 2.0 section 5.2.7. */
		if (type != DEACT_IDLE) {
			reply_status(rf, OID_DEACTIVATE, ST_SEMANTIC_ERROR);
			return;
		}
		(void)k_work_cancel_delayable(&rf->poll_work);
		rf->state = NFCS_NCI_EMUL_RFST_IDLE;
		reply_status(rf, OID_DEACTIVATE, ST_OK);
		return;
	default:
		reply_status(rf, OID_DEACTIVATE, ST_SEMANTIC_ERROR);
		return;
	}

	isodep = rf->active_intf == INTF_ISO_DEP;
	if (type > DEACT_DISCOVERY || (type == DEACT_SLEEP_AF && isodep)) {
		/* NCI 2.0 sections 7.3.2, 8.3.2.3: no notification follows. */
		reply_status(rf, OID_DEACTIVATE, ST_REJECTED);
		return;
	}
	reply_status(rf, OID_DEACTIVATE, ST_OK);
	if (isodep && !rf->present[rf->active]) {
		/* The card does not answer its deactivation. NCI 2.0 sections 5.2.5, 8.3.2.3. */
		reason = REASON_DH_ERROR;
		if (type == DEACT_SLEEP || type == DEACT_SLEEP_AF) {
			(void)nfcs_nci_emul_deactivate(rf->emul, type, reason, 0U);
			return;
		}
	}
	(void)nfcs_nci_emul_deactivate(rf->emul, type, reason, 0U);
	target_event(rf, rf->active, NFCS_NCI_EMUL_RF_EV_DEACTIVATED);
	if (type == DEACT_IDLE) {
		rf->state = NFCS_NCI_EMUL_RFST_IDLE;
	} else if (type == DEACT_DISCOVERY) {
		rf->state = NFCS_NCI_EMUL_RFST_DISCOVERY;
		schedule_poll_locked(rf);
	} else {
		/* Sleep: the target stays in the greedy collection. NCI 2.0 section 5.2.5. */
		rf->state = NFCS_NCI_EMUL_RFST_W4_HOST_SELECT;
		rf->series |= (uint8_t)BIT(rf->active);
	}
}

static void cmd_presence_locked(struct nfcs_nci_emul_rf *rf)
{
	uint8_t v;

	rf->stats.presence_cmds++;
	if (rf->state != (uint8_t)NFCS_NCI_EMUL_RFST_POLL_ACTIVE ||
	    rf->active_intf != INTF_ISO_DEP) {
		/* NCI 2.0 section 8.3.2.5. */
		reply_status(rf, OID_NAK_PRESENCE, ST_SEMANTIC_ERROR);
		return;
	}
	reply_status(rf, OID_NAK_PRESENCE, ST_OK);
	v = rf->present[rf->active] ? rf->presence_ok : rf->presence_gone;
	(void)nfcs_nci_emul_queue_ntf(rf->emul, NFCS_NCI_EMUL_GID_RF, OID_NAK_PRESENCE, &v, 1U,
				      rf->answer_delay_us);
}

/* RF_T3T_POLLING_CMD and its notification. NCI 2.0 section 8.2.2.2, Table 93. */
static void cmd_t3t_poll_locked(struct nfcs_nci_emul_rf *rf, const uint8_t *p, size_t len)
{
	uint8_t ntf[2U + NFCS_NCI_EMUL_RF_TARGETS_MAX * (1U + SENSF_RES_LEN_MAX)];
	size_t n = 2U;
	uint8_t count = 0U;

	rf->stats.t3t_poll_cmds++;
	if ((rf->state != (uint8_t)NFCS_NCI_EMUL_RFST_POLL_ACTIVE) ||
	    (rf->active_intf != INTF_FRAME) || !is_f(&rf->targets[rf->active])) {
		reply_status(rf, OID_T3T_POLLING, ST_SEMANTIC_ERROR);
		return;
	}
	if (len != 4U) {
		reply_status(rf, OID_T3T_POLLING, NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR);
		return;
	}
	reply_status(rf, OID_T3T_POLLING, ST_OK);
	rf->stats.t3t_poll_ok++;
	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_RF_TARGETS_MAX; i++) {
		const struct nfcs_nci_emul_rf_target *t = &rf->targets[i];
		size_t m;

		if (!rf->present[i] || !is_f(t) || (t->sensf == NULL)) {
			continue;
		}
		m = t->sensf(t->ctx, p, &ntf[n + 1U], SENSF_RES_LEN_MAX);
		if ((m != SENSF_RES_LEN) && (m != SENSF_RES_LEN_MAX)) {
			continue;
		}
		ntf[n] = (uint8_t)m;
		n += 1U + m;
		count++;
	}
	/* Status, Number of Responses, the Responses; or STATUS_FAILED alone. */
	ntf[0] = (count > 0U) ? ST_OK : ST_FAILED;
	ntf[1] = count;
	(void)nfcs_nci_emul_queue_ntf(rf->emul, NFCS_NCI_EMUL_GID_RF, OID_T3T_POLLING, ntf,
				      (count > 0U) ? n : 1U, rf->answer_delay_us);
}

void nfcs_nci_emul_rf_cmd(struct nfcs_nci_emul *emul, uint8_t oid, const uint8_t *payload,
			  size_t len)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	switch (oid) {
	case OID_DISCOVER_MAP:
		cmd_map_locked(rf, payload, len);
		break;
	case OID_SET_ROUTING:
		cmd_routing_locked(rf, payload, len);
		break;
	case OID_DISCOVER:
		cmd_discover_locked(rf, payload, len);
		break;
	case OID_DISCOVER_SELECT:
		cmd_select_locked(rf, payload, len);
		break;
	case OID_DEACTIVATE:
		cmd_deactivate_locked(rf, payload, len);
		break;
	case OID_NAK_PRESENCE:
		cmd_presence_locked(rf);
		break;
	case OID_T3T_POLLING:
		cmd_t3t_poll_locked(rf, payload, len);
		break;
	default:
		/* Not modelled: an unknown command. NCI 2.0 section 3.2.2. */
		reply_status(rf, oid, NFCS_NCI_EMUL_STATUS_SYNTAX_ERROR);
		break;
	}
	k_spin_unlock(&rf->lock, key);
}

/* The fault to play on this exchange of @p slot, using it up. */
static enum nfcs_nci_emul_rf_fault fault_take_locked(struct nfcs_nci_emul_rf *rf, uint8_t slot)
{
	if (rf->fault[slot] == NFCS_NCI_EMUL_RF_FAULT_NONE) {
		return NFCS_NCI_EMUL_RF_FAULT_NONE;
	}
	if (rf->fault_skip[slot] > 0U) {
		rf->fault_skip[slot]--;
		return NFCS_NCI_EMUL_RF_FAULT_NONE;
	}
	if (rf->fault_count[slot] > 0U) {
		enum nfcs_nci_emul_rf_fault f = rf->fault[slot];

		if (--rf->fault_count[slot] == 0U) {
			rf->fault[slot] = NFCS_NCI_EMUL_RF_FAULT_NONE;
		}
		return f;
	}
	rf->fault[slot] = NFCS_NCI_EMUL_RF_FAULT_NONE;

	return NFCS_NCI_EMUL_RF_FAULT_NONE;
}

static void interface_error(struct nfcs_nci_emul_rf *rf, uint8_t status)
{
	/* Status, Conn ID 0 (Static RF Connection). NCI 2.0 Table 20. */
	uint8_t p[2] = {status, 0x00U};

	(void)nfcs_nci_emul_queue_ntf(rf->emul, NFCS_NCI_EMUL_GID_CORE, OID_INTERFACE_ERROR, p,
				      sizeof(p), rf->answer_delay_us);
}

static void answer(struct nfcs_nci_emul_rf *rf, size_t len)
{
	(void)nfcs_nci_emul_queue_data(rf->emul, 0U, 0U, rf->ans, len, rf->answer_delay_us);
}

/* One frame on the Frame RF Interface. NCI 2.0 sections 8.2.1, 8.2.3.4. */
static void frame_locked(struct nfcs_nci_emul_rf *rf, uint8_t slot, enum nfcs_nci_emul_rf_fault f,
			 const uint8_t *p, size_t len)
{
	const struct nfcs_nci_emul_rf_target *t = &rf->targets[slot];
	enum nfcs_nci_emul_rf_result r;
	size_t n = 0U;
	uint8_t bits = 0U;

	if (len == 2U && p[0] == SLP_REQ_0 && p[1] == SLP_REQ_1) {
		rf->stats.slp_reqs++;
	}
	if (!rf->present[slot] || f == NFCS_NCI_EMUL_RF_FAULT_SILENT ||
	    f == NFCS_NCI_EMUL_RF_FAULT_PROTOCOL || f == NFCS_NCI_EMUL_RF_FAULT_NO_NTF) {
		return;
	}
	r = t->frame(t->ctx, p, len, rf->ans, NFCS_NCI_EMUL_RF_FRAME_MAX, &n, &bits);
	if (f == NFCS_NCI_EMUL_RF_FAULT_CORRUPT || r == NFCS_NCI_EMUL_RF_CORRUPT) {
		/* Part of the payload may come, with the Status. NCI 2.0 section 8.2.1.2. */
		rf->ans[0] = ST_FRAME_CORRUPTED;
		answer(rf, 1U);
		return;
	}
	if (r != NFCS_NCI_EMUL_RF_ANSWER) {
		return;
	}
	n = MIN(n, (size_t)NFCS_NCI_EMUL_RF_FRAME_MAX);
	rf->ans[n] = (bits == 0U) ? ST_OK : (uint8_t)(ST_OK_1_BIT + bits - 1U);
	answer(rf, n + 1U);
}

/* One APDU on the ISO-DEP RF Interface. NCI 2.0 sections 8.3.1, 8.3.2.4. */
static void apdu_locked(struct nfcs_nci_emul_rf *rf, uint8_t slot, enum nfcs_nci_emul_rf_fault f,
			const uint8_t *p, size_t len)
{
	const struct nfcs_nci_emul_rf_target *t = &rf->targets[slot];
	enum nfcs_nci_emul_rf_result r;
	size_t n = 0U;
	uint8_t bits = 0U;

	if (f == NFCS_NCI_EMUL_RF_FAULT_NO_NTF) {
		return;
	}
	if (!rf->present[slot] || f == NFCS_NCI_EMUL_RF_FAULT_SILENT) {
		interface_error(rf, ST_TIMEOUT_EXC);
		return;
	}
	if (f == NFCS_NCI_EMUL_RF_FAULT_CORRUPT) {
		interface_error(rf, ST_TRANSMISSION_EXC);
		return;
	}
	if (f == NFCS_NCI_EMUL_RF_FAULT_PROTOCOL) {
		interface_error(rf, ST_PROTOCOL_EXC);
		return;
	}
	r = t->frame(t->ctx, p, len, rf->ans, NFCS_NCI_EMUL_RF_FRAME_MAX, &n, &bits);
	switch (r) {
	case NFCS_NCI_EMUL_RF_ANSWER:
		answer(rf, MIN(n, (size_t)NFCS_NCI_EMUL_RF_FRAME_MAX));
		break;
	case NFCS_NCI_EMUL_RF_CORRUPT:
		interface_error(rf, ST_TRANSMISSION_EXC);
		break;
	case NFCS_NCI_EMUL_RF_PROTOCOL:
		interface_error(rf, ST_PROTOCOL_EXC);
		break;
	default:
		interface_error(rf, ST_TIMEOUT_EXC);
		break;
	}
}

/*
 * One data message on a proprietary RF Interface: whole to the target's
 * hook, its answer whole back. Faults: SILENT, PROTOCOL and NO_NTF send
 * nothing; CORRUPT sends nothing either, the interface's own status codes
 * being the chip emulator's to give.
 */
static void prop_locked(struct nfcs_nci_emul_rf *rf, uint8_t slot, enum nfcs_nci_emul_rf_fault f,
			const uint8_t *p, size_t len)
{
	const struct nfcs_nci_emul_rf_target *t = &rf->targets[slot];
	size_t n = 0U;

	if (f != NFCS_NCI_EMUL_RF_FAULT_NONE || t->prop_data == NULL) {
		return;
	}
	if (t->prop_data(t->ctx, rf->active_intf, p, len, rf->ans, NFCS_NCI_EMUL_RF_FRAME_MAX,
			 &n) != NFCS_NCI_EMUL_RF_ANSWER) {
		return;
	}
	answer(rf, MIN(n, (size_t)NFCS_NCI_EMUL_RF_FRAME_MAX));
}

void nfcs_nci_emul_rf_data(struct nfcs_nci_emul *emul, const uint8_t *payload, size_t len)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);
	uint8_t slot = rf->active;
	enum nfcs_nci_emul_rf_fault f;

	if (rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_LISTEN_ACTIVE) {
		reader_answer_locked(rf, payload, len);
		k_spin_unlock(&rf->lock, key);
		return;
	}
	if (rf->state != (uint8_t)NFCS_NCI_EMUL_RFST_POLL_ACTIVE) {
		/* Not an activation of this model: the core's own tests. */
		k_spin_unlock(&rf->lock, key);
		return;
	}
	rf->stats.exchanges++;
	if (rf->leave_armed[slot]) {
		if (rf->leave_left[slot] == 0U) {
			rf->leave_armed[slot] = false;
			rf->present[slot] = false;
		} else {
			rf->leave_left[slot]--;
		}
	}
	f = fault_take_locked(rf, slot);
	if (rf->active_intf >= INTF_PROP_FIRST && rf->active_intf <= INTF_PROP_LAST) {
		prop_locked(rf, slot, f, payload, len);
	} else if (rf->active_intf == INTF_ISO_DEP) {
		apdu_locked(rf, slot, f, payload, len);
	} else {
		frame_locked(rf, slot, f, payload, len);
	}
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_reset(struct nfcs_nci_emul *emul)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	(void)k_work_cancel_delayable(&rf->poll_work);
	rf->state = NFCS_NCI_EMUL_RFST_IDLE;
	rf->series = 0U;
	/* A reset starts the controller afresh: no deactivation counts any more. */
	rf->discover_floor_end = 0;
	rf->no_polling = false;
	/* The mapping is lost with the configuration. NCI 2.0 section 6.2. */
	rf->isodep_intf = INTF_ISO_DEP;
	rf->prop_map_count = 0U;
	rf->poll_a = false;
	rf->poll_b = false;
	rf->poll_f = false;
	rf->poll_v = false;
	rf->listen_techs = 0U;
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_config_reset(struct nfcs_nci_emul *emul)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	rf->isodep_listen_intf = INTF_FRAME;
	rf->route_isodep = false;
	rf->route_techs = 0U;
	rf->pend_isodep = false;
	rf->pend_techs = 0U;
	rf->pend_size = 0U;
	rf->pend_bad = false;
	k_spin_unlock(&rf->lock, key);
}

int nfcs_nci_emul_rf_reader_start(struct nfcs_nci_emul *emul,
				  const struct nfcs_nci_emul_rf_reader *reader)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key;

	if ((reader == NULL) || (reader->tech > TECH_B) ||
	    (reader->count > NFCS_NCI_EMUL_RF_READER_CMDS_MAX) ||
	    (reader->act_len > NFCS_NCI_EMUL_RF_READER_ACT_MAX) ||
	    ((reader->count > 0U) && (reader->cmds == NULL))) {
		return -EINVAL;
	}
	key = k_spin_lock(&rf->lock);
	rf->reader = *reader;
	rf->reader_armed = true;
	rf->reader_next = 0U;
	rf->reader_st = (struct nfcs_nci_emul_rf_reader_state){0};
	(void)memset(rf->reader_len, 0, sizeof(rf->reader_len));
	if ((rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_DISCOVERY) ||
	    (rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_LISTEN_SLEEP)) {
		schedule_poll_locked(rf);
	}
	k_spin_unlock(&rf->lock, key);

	return 0;
}

void nfcs_nci_emul_rf_reader_state(struct nfcs_nci_emul *emul,
				   struct nfcs_nci_emul_rf_reader_state *st)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	*st = rf->reader_st;
	k_spin_unlock(&rf->lock, key);
}

int nfcs_nci_emul_rf_reader_answer(struct nfcs_nci_emul *emul, uint8_t index, uint8_t *buf,
				   size_t cap, size_t *len)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);
	int ret = 0;

	if ((index >= NFCS_NCI_EMUL_RF_READER_CMDS_MAX) || (index >= rf->reader_next)) {
		ret = -ENOENT;
	} else if (cap < rf->reader_len[index]) {
		ret = -ENOMEM;
	} else {
		(void)memcpy(buf, rf->reader_rsp[index], rf->reader_len[index]);
		*len = rf->reader_len[index];
	}
	k_spin_unlock(&rf->lock, key);

	return ret;
}

void nfcs_nci_emul_rf_init(struct nfcs_nci_emul_rf *rf, struct nfcs_nci_emul *emul)
{
	rf->emul = emul;
	k_work_init_delayable(&rf->poll_work, poll_work_fn);
	emul->rf = rf;
	nfcs_nci_emul_rf_restart(emul);
}

void nfcs_nci_emul_rf_restart(struct nfcs_nci_emul *emul)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	(void)k_work_cancel_delayable(&rf->poll_work);
	(void)memset(&rf->devices_limit, 0,
		     sizeof(*rf) - offsetof(struct nfcs_nci_emul_rf, devices_limit));
	rf->devices_limit = DEFAULT_DEVICES_LIMIT;
	rf->period_us = DEFAULT_PERIOD_US;
	rf->presence_ok = DEFAULT_PRESENCE_OK;
	rf->presence_gone = DEFAULT_PRESENCE_GONE;
	rf->max_payload = DEFAULT_MAX_PAYLOAD;
	rf->credits = DEFAULT_CREDITS;
	rf->state = NFCS_NCI_EMUL_RFST_IDLE;
	/* The default mapping. NCI 2.0 section 6.2. */
	rf->isodep_intf = INTF_ISO_DEP;
	/* Nothing mapped in Listen Mode, no route. */
	rf->isodep_listen_intf = INTF_FRAME;
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_config(struct nfcs_nci_emul *emul, uint8_t devices_limit, uint32_t period_us,
			     uint8_t presence_ok, uint8_t presence_gone, uint8_t max_payload,
			     uint8_t credits)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	rf->devices_limit = CLAMP(devices_limit, 1U, NFCS_NCI_EMUL_RF_TARGETS_MAX);
	rf->period_us = period_us;
	rf->presence_ok = presence_ok;
	rf->presence_gone = presence_gone;
	rf->max_payload = max_payload;
	rf->credits = credits;
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_discover_floor(struct nfcs_nci_emul *emul, uint32_t ms)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	rf->discover_floor_ms = ms;
	k_spin_unlock(&rf->lock, key);
}

int nfcs_nci_emul_rf_add(struct nfcs_nci_emul *emul, uint8_t slot,
			 const struct nfcs_nci_emul_rf_target *target)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key;

	if (slot >= NFCS_NCI_EMUL_RF_TARGETS_MAX || target == NULL || target->frame == NULL ||
	    (target->kind != NFCS_NCI_EMUL_RF_T3T && target->kind != NFCS_NCI_EMUL_RF_ISO_DEP_B &&
	     target->kind != NFCS_NCI_EMUL_RF_FRAME_B && target->kind != NFCS_NCI_EMUL_RF_T5T &&
	     target->nfcid1_len != 4U && target->nfcid1_len != 7U && target->nfcid1_len != 10U) ||
	    target->rats_res_len > NFCS_NCI_EMUL_RF_RATS_MAX ||
	    (is_b(target) && ((target->sensb_res_len != 11U && target->sensb_res_len != 12U) ||
			      target->attrib_res_len > NFCS_NCI_EMUL_RF_RATS_MAX)) ||
	    (target->kind == NFCS_NCI_EMUL_RF_T5T &&
	     target->nfcid1_len != NFCS_NCI_EMUL_RF_V_UID_LEN) ||
	    (target->kind == NFCS_NCI_EMUL_RF_PROP &&
	     (target->prop_data == NULL || target->protocol < PROTO_PROP_FIRST ||
	      target->protocol > PROTO_PROP_LAST))) {
		return -EINVAL;
	}
	key = k_spin_lock(&rf->lock);
	rf->targets[slot] = *target;
	rf->present[slot] = true;
	rf->fault[slot] = NFCS_NCI_EMUL_RF_FAULT_NONE;
	rf->leave_armed[slot] = false;
	if (rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_DISCOVERY) {
		schedule_poll_locked(rf);
	}
	k_spin_unlock(&rf->lock, key);

	return 0;
}

void nfcs_nci_emul_rf_remove(struct nfcs_nci_emul *emul, uint8_t slot)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	if (slot < NFCS_NCI_EMUL_RF_TARGETS_MAX) {
		rf->present[slot] = false;
	}
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_return(struct nfcs_nci_emul *emul, uint8_t slot)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	if (slot < NFCS_NCI_EMUL_RF_TARGETS_MAX && rf->targets[slot].frame != NULL) {
		rf->present[slot] = true;
		if (rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_DISCOVERY) {
			schedule_poll_locked(rf);
		}
	}
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_fault(struct nfcs_nci_emul *emul, uint8_t slot,
			    enum nfcs_nci_emul_rf_fault fault, uint32_t skip, uint32_t count)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	if (slot < NFCS_NCI_EMUL_RF_TARGETS_MAX) {
		rf->fault[slot] = fault;
		rf->fault_skip[slot] = skip;
		rf->fault_count[slot] = (count == 0U) ? 1U : count;
	}
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_leave_after(struct nfcs_nci_emul *emul, uint8_t slot, uint32_t n)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	if (slot < NFCS_NCI_EMUL_RF_TARGETS_MAX) {
		rf->leave_armed[slot] = true;
		rf->leave_left[slot] = n;
	}
	k_spin_unlock(&rf->lock, key);
}

void nfcs_nci_emul_rf_answer_delay(struct nfcs_nci_emul *emul, uint32_t us)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);

	rf->answer_delay_us = us;
}

int nfcs_nci_emul_rf_link_loss(struct nfcs_nci_emul *emul)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);
	int ret = -ENOTCONN;

	if (rf->state == (uint8_t)NFCS_NCI_EMUL_RFST_POLL_ACTIVE) {
		/* NCI 2.0 section 5.2, Figure 10: RF_DEACTIVATE_NTF (Discovery, Link_Loss). */
		ret = nfcs_nci_emul_deactivate(emul, DEACT_DISCOVERY, REASON_LINK, 0U);
		target_event(rf, rf->active, NFCS_NCI_EMUL_RF_EV_DEACTIVATED);
		rf->state = NFCS_NCI_EMUL_RFST_DISCOVERY;
		schedule_poll_locked(rf);
	}
	k_spin_unlock(&rf->lock, key);

	return ret;
}

void nfcs_nci_emul_rf_link_loss_before_deactivate(struct nfcs_nci_emul *emul)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	rf->loss_before_deact = true;
	k_spin_unlock(&rf->lock, key);
}

uint8_t nfcs_nci_emul_rf_state(struct nfcs_nci_emul *emul)
{
	return rf_of(emul)->state;
}

void nfcs_nci_emul_rf_stats_get(struct nfcs_nci_emul *emul, struct nfcs_nci_emul_rf_stats *stats)
{
	struct nfcs_nci_emul_rf *rf = rf_of(emul);
	k_spinlock_key_t key = k_spin_lock(&rf->lock);

	*stats = rf->stats;
	k_spin_unlock(&rf->lock, key);
}
