/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3 to 6.9 (Tables 6, 10, 12,
 *          13, 16, 17, 18, 20, 21), 12.6.1.2 and its NOTE, 14.6 (Tables 54 to 63) and 16.1
 *          (Tables 74 to 77); NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55
 *          (NACK, ACK); NFC Forum Activity 2.3 (2023-02-03) sections 6.6, 6.7 and 6.10;
 *          ISO/IEC 14443-3:2018 Annex B (CRC_A); ISO/IEC 14443-4:2018 sections 5 (PPS),
 *          7.6.4 and 7.6.5 (Rules C to E, 2, 10 to 13); NFC Forum Type 2 Tag Operation 1.1
 *          (2011-05-31) sections 5.1 to 5.4; NFC Forum Digital Protocol 2.3 sections 7.6 to 7.8
 *          (Tables 25 to 28, 37 to 40), 9.5 and 9.6 (Tables 50 to 52) and 15.6 (Tables 65 to
 *          73); NFC Forum Activity 2.3 sections 6.11 to 6.14 (NFC-B listen states);
 *          ISO/IEC 15693-3:2019 clause 8 (anticollision, slots); NFC Forum Digital Protocol
 *          2.3 sections 8.4 and 8.6 (Tables 42 to 45); NFC Forum Activity 2.3 sections 6.2,
 *          6.15 and 6.18 (NFC-F listen states)
 */

/*
 * The card model of <nfc_stack/test/card_model.h>: an NFC-A listener with a
 * Type 2 memory, a frame function or ISO-DEP above it; an NFC-B listener, with
 * ISO-DEP or a frame function; NFC-F and NFC-V listeners with a frame function; and
 * the registry of antennas the emulated chips put cards on.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/test/card_model.h>

/* Listen states. Activity 2.3 section 6 (READY_A to READY_A'' are one state with a level). */
enum {
	ST_OFF,
	ST_IDLE,
	ST_READY,
	ST_ACTIVE,
	ST_SLEEP,
	/* NFC-B only: SENSB_RES sent (READY_B_DECL); ST_READY is READY_B_REQU. */
	ST_READY_DECL,
};

/* Short frame commands. Digital 2.3 Table 6. */
#define SENS_REQ    0x26U
#define ALL_REQ     0x52U
/* NVB of SEL_REQ; those of SDD_REQ are below it (Tables 12, 18). */
#define NVB_SEL     0x70U
/* Cascade tag (Table 17); SEL_RES b3, NFCID1 not complete (Table 20); b6, ISO-DEP. */
#define CT          0x88U
#define SAK_CASCADE 0x04U
#define SAK_ISO_DEP 0x20U
/* SLP_REQ (Table 21). */
#define SLP_REQ_0   0x50U
#define SLP_REQ_1   0x00U

/* Type 2 commands (T2TOP 1.1 sections 5.1 to 5.3); ACK and NACK (Digital 1.0 Tables 55, 53). */
#define T2T_READ     0x30U
#define T2T_WRITE    0xA2U
#define T2T_SECTOR   0xC2U
#define T2T_ACK      0x0AU
#define T2T_NACK     0x00U
#define T2T_ACK_BITS 4U
#define T2T_BLOCK    4U
#define T2T_READ_LEN 16U

/* RATS (Digital 2.3 Table 54); PPS start byte (ISO/IEC 14443-4 section 5.1). */
#define RATS        0xE0U
#define PPS_MASK    0xF0U
#define PPS_SS      0xD0U
/* PCB of the blocks. Digital 2.3 Tables 74 to 77. */
#define PCB_I_MASK  0xE2U
#define PCB_I       0x02U
#define PCB_R_MASK  0xE6U
#define PCB_R       0xA2U
#define PCB_S_MASK  0xC7U
#define PCB_S       0xC2U
#define PCB_CHAIN   0x10U
#define PCB_NAK     0x10U
#define PCB_DID     0x08U
#define PCB_NAD     0x04U
#define PCB_BN      0x01U
#define PCB_S_TYPE  0x30U
#define PCB_S_DESEL 0x00U
/* Bytes of CRC_A after a block. Digital 2.3 section 6.4. */
#define CRC_LEN     2U

/*
 * NFC-B commands: REQ byte, PARAM bits, Apn, SLPB_REQ, SENSB_RES, ATTRIB.
 * Digital 2.3 Tables 25 to 28, 37 to 39, 65.
 */
#define B_REQ        0x05U
#define B_REQ_LEN    3U
#define B_PARAM_ALLB 0x08U
#define B_PARAM_EXT  0x10U
#define B_PARAM_NI   0x07U
#define B_NI_MAX     4U
#define B_APN_LOW    0x0FU
#define B_APN        0x05U
#define B_SLPB       0x50U
#define B_SLPB_LEN   5U
#define B_SENSB_RES  0x50U
#define B_ATTRIB     0x1DU
#define B_ATTRIB_MIN 9U
#define B_ID_LEN     4U
#define B_PROTO_4B   0x01U
#define B_DID_MASK   0x0FU
#define B_FSDI_MASK  0x0FU

/*
 * NFC-V: INV_FLAG b3 (inventory) and b6 (1 slot), REQ_FLAG b6 (address),
 * INVENTORY_REQ code, slots of the 16 slot mode. Digital 2.3 Tables 50, 51;
 * Type 5 Tag 1.0 Table 15.
 */
#define V_FLAG_INVENTORY 0x04U
#define V_FLAG_ONE_SLOT  0x20U
#define V_FLAG_ADDRESS   0x20U
#define V_CMD_INVENTORY  0x01U
#define V_SLOTS          16U
#define V_UID_LEN        8U
#define V_MASK_MAX       64U
#define V_MASK_MAX_16    60U
#define V_HDR_ADDRESSED  10U

/*
 * NFC-F: SENSF_REQ, LEN first (00h SC RC TSN), its SC for all, RC 01h; SENSF_RES 01h NFCID2 PAD
 * [RD]; TSN masked to the slot count. Digital 2.3 sections 8.4, 8.6, Tables 42 to 45.
 */
#define F_REQ_LEN   6U
#define F_SENSF_REQ 0x00U
#define F_SC_ALL    0xFFU
#define F_RC_SC     0x01U
#define F_TSN_MASK  0x0FU
#define F_SENSF_RES 0x01U
#define F_ID_LEN    8U
#define F_PAD_LEN   8U
#define F_RES_LEN   (2U + F_ID_LEN + F_PAD_LEN)
#define F_RD_LEN    2U
#define F_SLOT_MAX  15U

#define FRAME_MAX ((size_t)CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX)
#define APDU_MAX  ((size_t)CONFIG_NFC_STACK_TEST_CARD_MODEL_APDU_MAX)

/* FSDI and FSCI to FSD and FSC, codes 0 to 8. Digital 2.3 Tables 56 and 60. */
static const uint16_t fsx_of[9] = {16U, 24U, 32U, 40U, 48U, 64U, 96U, 128U, 256U};

static const uint8_t sel_cmd[3] = {0x93U, 0x95U, 0x97U};

static void crc_a(const uint8_t *d, size_t n, uint8_t out[2])
{
	/* ISO/IEC 14443-3 Annex B: preset 6363h, the reflected polynomial, low byte first. */
	uint16_t crc = 0x6363U;

	for (size_t i = 0U; i < n; i++) {
		uint8_t b = (uint8_t)(d[i] ^ (uint8_t)(crc & 0xFFU));

		b = (uint8_t)(b ^ (uint8_t)(b << 4));
		crc = (uint16_t)((crc >> 8) ^ ((uint16_t)b << 8) ^ ((uint16_t)b << 3) ^
				 ((uint16_t)b >> 4));
	}
	out[0] = (uint8_t)(crc & 0xFFU);
	out[1] = (uint8_t)(crc >> 8);
}

static bool crc_ok(const uint8_t *d, size_t n)
{
	uint8_t c[2];

	if (n < (CRC_LEN + 1U)) {
		return false;
	}
	crc_a(d, n - CRC_LEN, c);
	return (c[0] == d[n - 2U]) && (c[1] == d[n - 1U]);
}

static uint8_t levels_of(const struct nfcs_card_model *card)
{
	return (card->a.nfcid1_len == 4U) ? 1U : ((card->a.nfcid1_len == 7U) ? 2U : 3U);
}

/* NFCID1 CLn of the card's level: CT and three bytes, or the last four. Table 17. */
static void part_of(const struct nfcs_card_model *card, uint8_t level, uint8_t out[4])
{
	const uint8_t start = (uint8_t)(3U * level);

	if ((level + 1U) < levels_of(card)) {
		out[0] = CT;
		(void)memcpy(&out[1], &card->a.nfcid1[start], 3);
	} else {
		(void)memcpy(out, &card->a.nfcid1[start], 4);
	}
}

/* Selected as the events count it: an APDU card only once RATS made it ISO-DEP. */
static bool reported_active(const struct nfcs_card_model *card)
{
	return (card->state == ST_ACTIVE) && ((card->kind != NFCS_CARD_MODEL_APDU) || card->iso);
}

static void emit(struct nfcs_card_model *card, enum nfcs_card_model_event ev)
{
	if (card->event_fn != NULL) {
		card->event_fn(card->user, ev);
	}
}

static void iso_reset(struct nfcs_card_model *card)
{
	card->iso = false;
	card->pps_open = false;
	card->muted = false;
	card->rx_chain = false;
	card->tx_chain = false;
	card->cmd_len = 0U;
	card->rsp_len = 0U;
	card->rsp_off = 0U;
	card->last_len = 0U;
}

/* Leave the selected state: SLEEP when asked or when woken from it, else IDLE. */
static void leave(struct nfcs_card_model *card, bool sleep)
{
	const bool was_active = reported_active(card);

	card->state = (sleep || card->from_sleep) ? ST_SLEEP : ST_IDLE;
	iso_reset(card);
	if (was_active) {
		emit(card, NFCS_CARD_MODEL_EV_DEACTIVATED);
	}
}

static void selected(struct nfcs_card_model *card)
{
	card->state = ST_ACTIVE;
	iso_reset(card);
	if (card->kind != NFCS_CARD_MODEL_APDU) {
		card->stats.activations++;
		emit(card, NFCS_CARD_MODEL_EV_ACTIVATED);
	}
}

/* The fault for this command, used up; every command passes here once. */
static enum nfcs_card_model_fault_kind fault_take(struct nfcs_card_model *card)
{
	enum nfcs_card_model_fault_kind f = card->fault;

	card->stats.commands++;
	if (f == NFCS_CARD_MODEL_FAULT_NONE) {
		return f;
	}
	if (card->fault_skip > 0U) {
		card->fault_skip--;
		return NFCS_CARD_MODEL_FAULT_NONE;
	}
	if (!card->fault_all) {
		card->fault_count--;
		if (card->fault_count == 0U) {
			card->fault = NFCS_CARD_MODEL_FAULT_NONE;
		}
	}
	card->stats.faulted++;
	return f;
}

/* ---- Type 2 memory ---- */

static void t2t_ack(uint8_t *rsp, size_t *bits, bool ack)
{
	rsp[0] = ack ? T2T_ACK : T2T_NACK;
	*bits = T2T_ACK_BITS;
}

static enum nfcs_card_model_reply t2t_cmd(struct nfcs_card_model *card, const uint8_t *cmd,
					  size_t len, uint8_t *rsp, size_t *bits)
{
	const size_t blocks = card->mem_len / T2T_BLOCK;
	bool ok = false;

	if ((len == 2U) && (cmd[0] == T2T_READ)) {
		if (cmd[1] < blocks) {
			for (size_t i = 0U; i < T2T_READ_LEN; i++) {
				rsp[i] =
					card->mem[((size_t)cmd[1] * T2T_BLOCK + i) % card->mem_len];
			}
			*bits = T2T_READ_LEN * 8U;
			return NFCS_CARD_MODEL_REPLY_SEND;
		}
	} else if ((len == (2U + T2T_BLOCK)) && (cmd[0] == T2T_WRITE)) {
		const size_t bno = cmd[1];
		uint8_t *b = &card->mem[bno * T2T_BLOCK];

		if (!card->read_only && (bno >= 2U) && (bno < blocks)) {
			ok = true;
			if (bno == 2U) {
				/* Bytes 0, 1 kept; the static lock bytes ORed (T2TOP 2.1). */
				b[2] |= cmd[4];
				b[3] |= cmd[5];
			} else if (bno == 3U) {
				for (size_t i = 0U; i < T2T_BLOCK; i++) {
					b[i] |= cmd[2U + i];
				}
			} else {
				(void)memcpy(b, &cmd[2], T2T_BLOCK);
			}
		}
	} else if ((len == 2U) && (cmd[0] == T2T_SECTOR)) {
		/* One sector: packet 1 is NACK. T2TOP 1.1 section 5.3. */
	} else {
		/* Not a Type 2 command: no answer, the card falls back. */
		leave(card, false);
		return NFCS_CARD_MODEL_REPLY_NONE;
	}
	t2t_ack(rsp, bits, ok);
	if (!ok) {
		/* Digital 2.3 Req 12.6.1.2, NOTE: back to IDLE after an error. */
		leave(card, false);
	}
	return NFCS_CARD_MODEL_REPLY_SEND;
}

/* A command for the card's own memory or the application's function, a fault played on it. */
static enum nfcs_card_model_reply app_cmd(struct nfcs_card_model *card, const uint8_t *cmd,
					  size_t len, uint8_t *rsp, size_t cap, size_t *bits)
{
	enum nfcs_card_model_fault_kind f;
	enum nfcs_card_model_reply r = NFCS_CARD_MODEL_REPLY_NONE;

	*bits = 0U;
	f = fault_take(card);
	if (f == NFCS_CARD_MODEL_FAULT_SILENT) {
		if (card->kind == NFCS_CARD_MODEL_T2T) {
			leave(card, false);
		}
		return r;
	}
	if (card->kind == NFCS_CARD_MODEL_T2T) {
		r = t2t_cmd(card, cmd, len, rsp, bits);
	} else {
		const size_t room = MIN(cap, FRAME_MAX);
		size_t n = 0U;
		enum nfcs_card_model_action a = card->frame_fn(card->user, cmd, len, rsp, room, &n);

		if ((a == NFCS_CARD_MODEL_SEND) || (a == NFCS_CARD_MODEL_SEND_GO_IDLE)) {
			if (((n >= 1U) && (n <= 7U)) ||
			    ((n >= 8U) && ((n % 8U) == 0U) && ((n / 8U) <= room))) {
				*bits = n;
				r = NFCS_CARD_MODEL_REPLY_SEND;
			}
			if (a == NFCS_CARD_MODEL_SEND_GO_IDLE) {
				leave(card, false);
			}
		} else if (a == NFCS_CARD_MODEL_GO_IDLE) {
			leave(card, false);
		} else if (a == NFCS_CARD_MODEL_GO_SLEEP) {
			leave(card, true);
		} else {
			/* SILENT, or a value outside the enum */
		}
	}
	if ((r == NFCS_CARD_MODEL_REPLY_SEND) && (f == NFCS_CARD_MODEL_FAULT_CORRUPT)) {
		r = NFCS_CARD_MODEL_REPLY_CORRUPT;
	}
	return r;
}

/* A frame after selection on the Frame tier: SLP_REQ, Type 2 or the application's function. */
static enum nfcs_card_model_reply payload(struct nfcs_card_model *card, const uint8_t *cmd,
					  size_t len, uint8_t *rsp, size_t cap, size_t *bits)
{
	*bits = 0U;
	if ((len == 2U) && (cmd[0] == SLP_REQ_0) && (cmd[1] == SLP_REQ_1)) {
		leave(card, true);
		return NFCS_CARD_MODEL_REPLY_NONE;
	}
	return app_cmd(card, cmd, len, rsp, cap, bits);
}

/* ---- ISO-DEP ---- */

static uint8_t fsci_fit(uint8_t code)
{
	uint8_t fsci = (code == 0U) ? 8U : code;

	/* Lowered until FSC, its CRC included, fits the frame buffer. */
	while ((fsci > 0U) && (fsx_of[fsci] > (FRAME_MAX + CRC_LEN))) {
		fsci--;
	}
	return fsci;
}

static uint8_t fsci_of(const struct nfcs_card_model *card)
{
	return fsci_fit(card->a.fsci);
}

/* The ATS from TL. Digital 2.3 Tables 58 to 63. */
static size_t ats_build(const struct nfcs_card_model *card, uint8_t *out)
{
	out[0] = (uint8_t)(5U + card->a.hist_len);
	out[1] = (uint8_t)(0x70U | fsci_of(card)); /* TA(1), TB(1), TC(1) present */
	out[2] = 0x00U;                            /* 106 kbit/s both ways only */
	out[3] = (uint8_t)(card->a.fwi << 4);      /* SFGI 0 */
	out[4] = 0x00U;                            /* no DID, no NAD */
	(void)memcpy(&out[5], card->a.hist, card->a.hist_len);
	return 5U + card->a.hist_len;
}

static void keep_last(struct nfcs_card_model *card, const uint8_t *tx, size_t n)
{
	(void)memcpy(card->last, tx, n);
	card->last_len = n;
}

/* The next part of the response as an I-block. Rule 10, Rule 13. */
static size_t send_part(struct nfcs_card_model *card, uint8_t *tx, bool did, uint8_t did_b)
{
	const size_t frame = MIN((size_t)card->fsd, FRAME_MAX + CRC_LEN) - CRC_LEN;
	const size_t head = did ? 2U : 1U;
	const size_t room = frame - head;
	const size_t left = card->rsp_len - card->rsp_off;
	const size_t n = MIN(left, room);
	const bool chain = left > room;

	tx[0] = (uint8_t)(PCB_I | card->bn | (chain ? PCB_CHAIN : 0U) | (did ? PCB_DID : 0U));
	if (did) {
		tx[1] = did_b;
	}
	(void)memcpy(&tx[head], &card->rsp[card->rsp_off], n);
	card->rsp_off += n;
	card->tx_chain = chain;
	keep_last(card, tx, head + n);
	return head + n;
}

static size_t r_block(struct nfcs_card_model *card, uint8_t *tx, bool did, uint8_t did_b)
{
	tx[0] = (uint8_t)(PCB_R | card->bn | (did ? PCB_DID : 0U));
	if (did) {
		tx[1] = did_b;
	}
	keep_last(card, tx, did ? 2U : 1U);
	return card->last_len;
}

static enum nfcs_card_model_reply iso_rats(struct nfcs_card_model *card, const uint8_t *p,
					   size_t len, uint8_t *tx, size_t *bytes)
{
	if ((len == 2U) && (p[0] == RATS)) {
		const uint8_t fsdi = (uint8_t)(p[1] >> 4);

		iso_reset(card);
		card->fsd = fsx_of[MIN(fsdi, 8U)]; /* FSDI 9 to F: taken as 8 (chosen) */
		card->iso = true;
		card->pps_open = true;
		card->bn = PCB_BN; /* Rule C */
		card->stats.activations++;
		*bytes = ats_build(card, tx);
		emit(card, NFCS_CARD_MODEL_EV_ACTIVATED);
		return NFCS_CARD_MODEL_REPLY_SEND;
	}
	if ((len == 2U) && (p[0] == SLP_REQ_0) && (p[1] == SLP_REQ_1)) {
		leave(card, true);
	} else {
		/* OTHER before RATS. Activity 2.3 Req 6.6.1.5. */
		leave(card, false);
	}
	return NFCS_CARD_MODEL_REPLY_NONE;
}

static enum nfcs_card_model_reply iso_i_block(struct nfcs_card_model *card, const uint8_t *p,
					      size_t len, size_t head, uint8_t *tx, size_t *bytes)
{
	const bool did = head == 2U;
	const uint8_t did_b = did ? p[1] : 0U;
	const size_t n = len - head;
	enum nfcs_card_model_fault_kind f;
	enum nfcs_card_model_action a;
	size_t rsp_len = 0U;

	card->bn ^= PCB_BN; /* Rule D */
	card->muted = false;
	card->tx_chain = false;
	if (!card->rx_chain) {
		card->cmd_len = 0U;
	}
	if ((card->cmd_len + n) > APDU_MAX) {
		/* Longer than the buffer: no answer, the reader times out. */
		card->rx_chain = false;
		card->cmd_len = 0U;
		card->muted = true;
		return NFCS_CARD_MODEL_REPLY_NONE;
	}
	(void)memcpy(&card->cmd[card->cmd_len], &p[head], n);
	card->cmd_len += n;
	if ((p[0] & PCB_CHAIN) != 0U) {
		card->rx_chain = true;
		*bytes = r_block(card, tx, did, did_b); /* Rule 2 */
		return NFCS_CARD_MODEL_REPLY_SEND;
	}
	card->rx_chain = false;
	f = fault_take(card);
	if (f == NFCS_CARD_MODEL_FAULT_SILENT) {
		card->muted = true;
		return NFCS_CARD_MODEL_REPLY_NONE;
	}
	a = card->apdu_fn(card->user, card->cmd, card->cmd_len, card->rsp, APDU_MAX, &rsp_len);
	card->cmd_len = 0U;
	if ((a != NFCS_CARD_MODEL_SEND) || (rsp_len > APDU_MAX)) {
		card->muted = true;
		return NFCS_CARD_MODEL_REPLY_NONE;
	}
	card->rsp_len = rsp_len;
	card->rsp_off = 0U;
	*bytes = send_part(card, tx, did, did_b);
	return (f == NFCS_CARD_MODEL_FAULT_CORRUPT) ? NFCS_CARD_MODEL_REPLY_CORRUPT
						    : NFCS_CARD_MODEL_REPLY_SEND;
}

/* One frame, CRC_A removed, to a card in CARD_EMULATOR_4A or waiting for RATS. */
static enum nfcs_card_model_reply iso_frame(struct nfcs_card_model *card, const uint8_t *p,
					    size_t len, uint8_t *tx, size_t *bytes)
{
	const uint8_t pcb = p[0];
	/* b4 of an I-, R- or S-block PCB: a DID follows (Tables 75 to 77; b8 b7 01b is no block).
	 */
	const bool did = ((pcb & 0xC0U) != 0x40U) && ((pcb & PCB_DID) != 0U);
	const size_t head = did ? 2U : 1U;
	const uint8_t did_b = (did && (len >= 2U)) ? p[1] : 0U;

	*bytes = 0U;
	if (!card->iso) {
		return iso_rats(card, p, len, tx, bytes);
	}
	if (card->pps_open && ((pcb & PPS_MASK) == PPS_SS)) {
		card->pps_open = false;
		tx[0] = pcb; /* PPSS. ISO/IEC 14443-4 section 5.3 */
		*bytes = 1U;
		return NFCS_CARD_MODEL_REPLY_SEND;
	}
	card->pps_open = false;
	if (len < head) {
		return NFCS_CARD_MODEL_REPLY_NONE;
	}
	if ((pcb & PCB_I_MASK) == PCB_I) {
		if ((pcb & PCB_NAD) != 0U) {
			return NFCS_CARD_MODEL_REPLY_NONE; /* no NAD in TC(1) */
		}
		return iso_i_block(card, p, len, head, tx, bytes);
	}
	if ((pcb & PCB_R_MASK) == PCB_R) {
		if (card->muted || (len != head)) {
			return NFCS_CARD_MODEL_REPLY_NONE;
		}
		if ((pcb & PCB_BN) == card->bn) {
			if (card->last_len == 0U) {
				return NFCS_CARD_MODEL_REPLY_NONE;
			}
			(void)memcpy(tx, card->last, card->last_len); /* Rule 11 */
			*bytes = card->last_len;
			return NFCS_CARD_MODEL_REPLY_SEND;
		}
		if ((pcb & PCB_NAK) != 0U) {
			*bytes = r_block(card, tx, did, did_b); /* Rule 12 */
			return NFCS_CARD_MODEL_REPLY_SEND;
		}
		if (card->tx_chain) {
			card->bn ^= PCB_BN;                       /* Rule E */
			*bytes = send_part(card, tx, did, did_b); /* Rule 13 */
			return NFCS_CARD_MODEL_REPLY_SEND;
		}
		return NFCS_CARD_MODEL_REPLY_NONE;
	}
	if (((pcb & PCB_S_MASK) == PCB_S) && ((pcb & PCB_S_TYPE) == PCB_S_DESEL) && (len == head)) {
		(void)memcpy(tx, p, head);
		*bytes = head;
		leave(card, true); /* Activity 2.3 Req 6.10.1.2 */
		return NFCS_CARD_MODEL_REPLY_SEND;
	}
	/* S(WTX) responses (never asked for) and blocks that break the coding: ignored. */
	return NFCS_CARD_MODEL_REPLY_NONE;
}

/* ---- Air ---- */

static bool rf_short(struct nfcs_card_model *card, uint8_t cmd, uint8_t *tx, size_t *tx_bits)
{
	if (((cmd == SENS_REQ) && (card->state != ST_SLEEP)) || (cmd == ALL_REQ)) {
		const bool was_active = reported_active(card);

		card->from_sleep = card->state == ST_SLEEP;
		card->state = ST_READY;
		card->level = 0U;
		iso_reset(card);
		if (was_active) {
			emit(card, NFCS_CARD_MODEL_EV_DEACTIVATED);
		}
		tx[0] = card->a.sens_res[0];
		tx[1] = card->a.sens_res[1];
		*tx_bits = 16U;
		return true;
	}
	return false;
}

static bool bit_at(const uint8_t *d, size_t i)
{
	return ((d[i / 8U] >> (i % 8U)) & 1U) != 0U;
}

/*
 * SDD_REQ and SEL_REQ of the card's cascade level. NVB 20h to 6Fh is SDD_REQ,
 * whole or split (Digital 2.3 Table 12): the frame has NVB's high nibble bytes
 * and its low nibble bits; the card answers with the part of its 5 bytes
 * (CLn and BCC) after the data bits the reader sent, if those match. The
 * answer is tx[*first .. *end).
 */
static bool rf_ready(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_bits, uint8_t *tx,
		     size_t *first, size_t *end)
{
	const size_t n = rx_bits / 8U;
	uint8_t part[5];

	if ((rx_bits < 16U) || (rx[0] != sel_cmd[card->level])) {
		return false;
	}
	part_of(card, card->level, part);
	part[4] = (uint8_t)(part[0] ^ part[1] ^ part[2] ^ part[3]);
	if (((rx_bits % 8U) == 0U) && (n == 9U) && (rx[1] == NVB_SEL) && crc_ok(rx, n) &&
	    (memcmp(&rx[2], part, 4) == 0) && (rx[6] == part[4])) {
		if ((card->level + 1U) < levels_of(card)) {
			tx[0] = SAK_CASCADE;
			card->level++;
		} else {
			tx[0] = (uint8_t)(card->a.sel_res & (uint8_t)~SAK_CASCADE);
			selected(card);
		}
		crc_a(tx, 1U, &tx[1]);
		*end = 24U;
		return true;
	}
	/* NVB says the length of the frame: bytes 2 to 6, and 0 to 7 bits of one more. */
	if ((rx[1] >= NVB_SEL) || ((rx[1] >> 4) < 2U) || ((rx[1] & 0x0FU) > 7U) ||
	    (rx_bits != (((size_t)(rx[1] >> 4) * 8U) + (size_t)(rx[1] & 0x0FU)))) {
		return false;
	}
	/* The data bits the reader sent must be the card's first ones. */
	for (size_t i = 0U; i < (rx_bits - 16U); i++) {
		if (bit_at(&rx[2], i) != bit_at(part, i)) {
			return false;
		}
	}
	(void)memcpy(tx, part, sizeof(part));
	*first = rx_bits - 16U;
	*end = 40U;
	return true;
}

static bool rf_locked(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_bits, uint8_t *tx,
		      size_t *first, size_t *tx_bits)
{
	enum nfcs_card_model_reply r;
	size_t n = rx_bits / 8U;
	size_t bits = 0U;

	*first = 0U;
	if (card->state == ST_OFF) {
		return false;
	}
	card->stats.frames++;
	if (rx_bits == 7U) {
		return rf_short(card, (uint8_t)(rx[0] & 0x7FU), tx, tx_bits);
	}
	if (rx_bits < 8U) {
		return false;
	}
	if (card->state == ST_READY) {
		/* A split SDD_REQ ends inside a byte. */
		return rf_ready(card, rx, rx_bits, tx, first, tx_bits);
	}
	if ((rx_bits % 8U) != 0U) {
		return false;
	}
	if ((card->state != ST_ACTIVE) || !crc_ok(rx, n)) {
		return false;
	}
	n -= CRC_LEN;
	if (card->kind == NFCS_CARD_MODEL_APDU) {
		size_t bytes = 0U;

		r = iso_frame(card, rx, n, tx, &bytes);
		bits = bytes * 8U;
	} else {
		r = payload(card, rx, n, tx, FRAME_MAX, &bits);
	}
	if (r == NFCS_CARD_MODEL_REPLY_NONE) {
		return false;
	}
	if ((bits % 8U) == 0U) {
		crc_a(tx, bits / 8U, &tx[bits / 8U]);
		bits += CRC_LEN * 8U;
		if (r == NFCS_CARD_MODEL_REPLY_CORRUPT) {
			tx[(bits / 8U) - 1U] ^= 0xFFU; /* CRC_A2 inverted */
		}
	} else if (r == NFCS_CARD_MODEL_REPLY_CORRUPT) {
		tx[0] ^= (uint8_t)(BIT(bits) - 1U);
	} else {
		/* a clean short answer */
	}
	*tx_bits = bits;
	return true;
}

bool nfcs_card_model_rf_a_part(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_bits,
			       uint8_t *tx, size_t tx_cap, size_t *tx_first, size_t *tx_end)
{
	k_spinlock_key_t key;
	bool ret = false;

	if ((card == NULL) || (rx == NULL) || (tx == NULL) || (tx_first == NULL) ||
	    (tx_end == NULL) || (rx_bits == 0U) || (tx_cap < (FRAME_MAX + CRC_LEN)) ||
	    (card->tech != NFCS_CARD_MODEL_TECH_A)) {
		return false;
	}
	key = k_spin_lock(&card->lock);
	ret = rf_locked(card, rx, rx_bits, tx, tx_first, tx_end);
	k_spin_unlock(&card->lock, key);
	return ret;
}

bool nfcs_card_model_rf_a(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_bits,
			  uint8_t *tx, size_t tx_cap, size_t *tx_bits)
{
	size_t first = 0U;
	size_t end = 0U;

	if ((tx_bits == NULL) ||
	    !nfcs_card_model_rf_a_part(card, rx, rx_bits, tx, tx_cap, &first, &end)) {
		return false;
	}
	/* A split SDD_REQ's answer: the bits the reader has not sent, from bit 0. */
	for (size_t i = first; i < end; i++) {
		const uint8_t m = (uint8_t)BIT((i - first) % 8U);

		if (bit_at(tx, i)) {
			tx[(i - first) / 8U] |= m;
		} else {
			tx[(i - first) / 8U] &= (uint8_t)~m;
		}
	}
	*tx_bits = end - first;
	return true;
}

/* ---- NFC-B ---- */

/* The SENSB_RES, byte 1 on. Digital 2.3 Tables 28 to 35; Protocol Info, Table 29. */
static size_t b_sensb_res(const struct nfcs_card_model *card, bool ext, uint8_t *tx)
{
	const uint8_t type = (card->kind == NFCS_CARD_MODEL_APDU) ? B_PROTO_4B : 0U;

	tx[0] = B_SENSB_RES;
	(void)memcpy(&tx[1], card->b.nfcid0, B_ID_LEN);
	(void)memcpy(&tx[5], card->b.app, sizeof(card->b.app));
	/* 106 kbit/s only, both ways; FSCI and Protocol_Type; FWI, ADC 00b, FO 00b (no DID, NAD).
	 */
	tx[9] = 0x00U;
	tx[10] = (uint8_t)((fsci_fit(card->b.fsci) << 4) | type);
	tx[11] = (uint8_t)(card->b.fwi << 4);
	if (ext) {
		/* SFGI 0. Table 28. */
		tx[12] = 0x00U;
		return 13U;
	}
	return 12U;
}

/* Whether the card waits in READY_B_DECL, or is the selected card without ISO-DEP. */
static bool b_declared(const struct nfcs_card_model *card)
{
	return (card->state == ST_READY_DECL) ||
	       ((card->state == ST_ACTIVE) && (card->kind == NFCS_CARD_MODEL_FRAME));
}

/* An ALLB_REQ or SENSB_REQ. Activity 2.3 sections 6.11 to 6.13. */
static bool b_request(struct nfcs_card_model *card, const uint8_t *rx, uint8_t *tx, size_t *n)
{
	const bool allb = (rx[2] & B_PARAM_ALLB) != 0U;
	const uint8_t ni = rx[2] & B_PARAM_NI;
	const uint8_t slots = (ni > B_NI_MAX) ? 16U : (uint8_t)BIT(ni);
	const bool was_active = reported_active(card);

	if (((card->state == ST_ACTIVE) && (card->kind == NFCS_CARD_MODEL_APDU)) ||
	    ((card->state == ST_SLEEP) && !allb)) {
		return false;
	}
	iso_reset(card);
	if (was_active) {
		emit(card, NFCS_CARD_MODEL_EV_DEACTIVATED);
	}
	if ((rx[1] != 0x00U) && (rx[1] != card->b.afi)) {
		card->state = ST_IDLE;
		return false;
	}
	/* R, the slot taken: fixed by the identity instead of drawn. */
	card->level = (uint8_t)(((card->b.slot - 1U) % slots) + 1U);
	if (card->level == 1U) {
		*n = b_sensb_res(card, (rx[2] & B_PARAM_EXT) != 0U, tx);
		card->state = ST_READY_DECL;
		return true;
	}
	card->state = ST_READY;
	return false;
}

/* ATTRIB in READY_B_DECL of an ISO-DEP card: the response, and ISO-DEP from here. */
static bool b_attrib(struct nfcs_card_model *card, const uint8_t *rx, uint8_t *tx, size_t *n)
{
	if ((card->state != ST_READY_DECL) || (card->kind != NFCS_CARD_MODEL_APDU)) {
		return false;
	}
	iso_reset(card);
	card->state = ST_ACTIVE;
	card->fsd = fsx_of[MIN(rx[6] & B_FSDI_MASK, 8U)]; /* FSDI 9 to F: taken as 8 (chosen) */
	card->iso = true;
	card->bn = PCB_BN; /* Rule C */
	card->stats.activations++;
	/* MBLI 0 (no information), and the DID received. Table 73. */
	tx[0] = rx[8] & B_DID_MASK;
	*n = 1U;
	emit(card, NFCS_CARD_MODEL_EV_ACTIVATED);
	return true;
}

static bool b_frame(struct nfcs_card_model *card, const uint8_t *rx, size_t len, uint8_t *tx,
		    size_t *n, bool *bad)
{
	enum nfcs_card_model_reply r;
	size_t bits = 0U;

	if (card->kind == NFCS_CARD_MODEL_APDU) {
		if ((card->state != ST_ACTIVE) || !card->iso) {
			return false;
		}
		r = iso_frame(card, rx, len, tx, n);
	} else {
		if (!b_declared(card)) {
			return false;
		}
		if (card->state == ST_READY_DECL) {
			selected(card);
		}
		r = app_cmd(card, rx, len, tx, FRAME_MAX, &bits);
		/* Whole bytes only: the chip adds the CRC. */
		*n = ((bits % 8U) == 0U) ? (bits / 8U) : 0U;
	}
	*bad = r == NFCS_CARD_MODEL_REPLY_CORRUPT;
	return (r != NFCS_CARD_MODEL_REPLY_NONE) && (*n > 0U);
}

static bool rf_b_locked(struct nfcs_card_model *card, const uint8_t *rx, size_t len, uint8_t *tx,
			size_t *n, bool *bad)
{
	if (card->state == ST_OFF) {
		return false;
	}
	card->stats.frames++;
	if ((len == B_REQ_LEN) && (rx[0] == B_REQ)) {
		return b_request(card, rx, tx, n);
	}
	if ((len == 1U) && ((rx[0] & B_APN_LOW) == B_APN)) {
		/* SLOT_MARKER of the slot R. Table 38. */
		if ((card->state == ST_READY) && (((rx[0] >> 4) + 1U) == card->level)) {
			*n = b_sensb_res(card, false, tx);
			card->state = ST_READY_DECL;
			return true;
		}
		return false;
	}
	if ((len == B_SLPB_LEN) && (rx[0] == B_SLPB) &&
	    (memcmp(&rx[1], card->b.nfcid0, B_ID_LEN) == 0)) {
		if (!b_declared(card)) {
			return false;
		}
		leave(card, true);
		tx[0] = 0x00U; /* SLPB_RES, Table 40 */
		*n = 1U;
		return true;
	}
	if ((len >= B_ATTRIB_MIN) && (rx[0] == B_ATTRIB)) {
		if (memcmp(&rx[1], card->b.nfcid0, B_ID_LEN) != 0) {
			return false;
		}
		return b_attrib(card, rx, tx, n);
	}
	return b_frame(card, rx, len, tx, n, bad);
}

bool nfcs_card_model_rf_b(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_len,
			  uint8_t *tx, size_t tx_cap, size_t *tx_len, bool *bad_eod)
{
	k_spinlock_key_t key;
	bool ret;

	if ((card == NULL) || (rx == NULL) || (tx == NULL) || (tx_len == NULL) ||
	    (bad_eod == NULL) || (rx_len == 0U) || (tx_cap < FRAME_MAX) ||
	    (card->tech != NFCS_CARD_MODEL_TECH_B)) {
		return false;
	}
	*tx_len = 0U;
	*bad_eod = false;
	key = k_spin_lock(&card->lock);
	ret = rf_b_locked(card, rx, rx_len, tx, tx_len, bad_eod);
	k_spin_unlock(&card->lock, key);
	return ret;
}

/* ---- NFC-V ---- */

static bool v_uid_bit(const struct nfcs_card_model *card, unsigned int i)
{
	return ((card->v.uid[i / 8U] >> (i % 8U)) & 1U) != 0U;
}

/* INVENTORY_RES: RES_FLAG 00h, DSFID, the UID. Digital 2.3 Table 52. */
static bool v_inventory_res(const struct nfcs_card_model *card, uint8_t *tx, size_t *n)
{
	tx[0] = 0x00U;
	tx[1] = card->v.dsfid;
	(void)memcpy(&tx[2], card->v.uid, V_UID_LEN);
	*n = 2U + V_UID_LEN;
	return true;
}

/* INVENTORY_REQ: MASK_LEN least significant UID bits equal the mask (Req 9.6.1.9). */
static bool v_inventory(struct nfcs_card_model *card, const uint8_t *rx, size_t len, uint8_t *tx,
			size_t *n)
{
	unsigned int mask_len;

	card->v_round = false;
	if ((len < 3U) || (rx[1] != V_CMD_INVENTORY)) {
		return false;
	}
	mask_len = rx[2];
	if ((mask_len > V_MASK_MAX) || (len != (3U + DIV_ROUND_UP(mask_len, 8U)))) {
		return false;
	}
	for (unsigned int i = 0U; i < mask_len; i++) {
		if (v_uid_bit(card, i) != (((rx[3U + (i / 8U)] >> (i % 8U)) & 1U) != 0U)) {
			return false;
		}
	}
	if ((rx[0] & V_FLAG_ONE_SLOT) != 0U) {
		return v_inventory_res(card, tx, n);
	}
	if (mask_len > V_MASK_MAX_16) {
		return false;
	}
	/* The slot is the next 4 UID bits after the mask. ISO/IEC 15693-3 clause 8. */
	card->v_round = true;
	card->v_slot = 0U;
	card->v_my_slot = 0U;
	for (unsigned int b = 0U; b < 4U; b++) {
		card->v_my_slot |= (uint8_t)(v_uid_bit(card, mask_len + b) ? BIT(b) : 0U);
	}
	return (card->v_my_slot == 0U) ? v_inventory_res(card, tx, n) : false;
}

static bool rf_v_locked(struct nfcs_card_model *card, const uint8_t *rx, size_t len, bool eof_only,
			bool coding_error, uint8_t *tx, size_t *n, bool *bad)
{
	enum nfcs_card_model_reply r;
	size_t bits = 0U;

	if (card->state == ST_OFF) {
		return false;
	}
	card->stats.frames++;
	if (eof_only) {
		/* Each Isolated EoF Frame opens the next slot of a round. */
		if (!card->v_round) {
			return false;
		}
		card->v_slot++;
		if (card->v_slot >= V_SLOTS) {
			card->v_round = false;
			return false;
		}
		return (card->v_slot == card->v_my_slot) ? v_inventory_res(card, tx, n) : false;
	}
	if (coding_error || (rx == NULL) || (len < 2U)) {
		return false;
	}
	if ((rx[0] & V_FLAG_INVENTORY) != 0U) {
		return v_inventory(card, rx, len, tx, n);
	}
	card->v_round = false;
	/* Addressed: only for this UID. Not addressed: carried out (Type 5 Tag 1.0, Assumption 1).
	 */
	if (((rx[0] & V_FLAG_ADDRESS) != 0U) &&
	    ((len < V_HDR_ADDRESSED) || (memcmp(&rx[2], card->v.uid, V_UID_LEN) != 0))) {
		return false;
	}
	if (card->state == ST_IDLE) {
		selected(card);
	}
	r = app_cmd(card, rx, len, tx, FRAME_MAX, &bits);
	*n = ((bits % 8U) == 0U) ? (bits / 8U) : 0U;
	*bad = r == NFCS_CARD_MODEL_REPLY_CORRUPT;
	return (r != NFCS_CARD_MODEL_REPLY_NONE) && (*n > 0U);
}

bool nfcs_card_model_rf_v(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_len,
			  bool eof_only, bool coding_error, uint8_t *tx, size_t tx_cap,
			  size_t *tx_len, bool *bad_eod)
{
	k_spinlock_key_t key;
	bool ret;

	if ((card == NULL) || (tx == NULL) || (tx_len == NULL) || (bad_eod == NULL) ||
	    (!eof_only && (rx == NULL)) || (tx_cap < FRAME_MAX) ||
	    (card->tech != NFCS_CARD_MODEL_TECH_V)) {
		return false;
	}
	*tx_len = 0U;
	*bad_eod = false;
	key = k_spin_lock(&card->lock);
	ret = rf_v_locked(card, rx, rx_len, eof_only, coding_error, tx, tx_len, bad_eod);
	k_spin_unlock(&card->lock, key);
	return ret;
}

/* ---- NFC-F ---- */

/* A SENSF_REQ: its SENSF_RES, LEN first, and the slot. Digital 2.3 section 8.6. */
static bool f_sensf(struct nfcs_card_model *card, const uint8_t *rx, uint8_t *tx, size_t cap,
		    size_t *n, uint8_t *slot)
{
	const bool all = (rx[2] == F_SC_ALL) && (rx[3] == F_SC_ALL);
	const bool own = (rx[2] == card->f.system_code[0]) && (rx[3] == card->f.system_code[1]);
	/* An RFU TSN masked with 0Fh (Req 8.6.1.14); 00h, 01h, 03h, 07h, 0Fh unchanged. Table 44.
	 */
	const uint8_t slots = (uint8_t)((rx[5] & F_TSN_MASK) + 1U);
	/* RD only for RC 01h (Req 8.6.2.17); none for 02h (Req 8.6.2.19, chosen) or RFU. */
	size_t len = F_RES_LEN;

	if (rx[4] == F_RC_SC) {
		len += F_RD_LEN;
	}
	if ((!all && !own) || (len > cap)) {
		/* Req 8.6.1.6: no SENSF_RES for another SC. */
		return false;
	}
	tx[0] = (uint8_t)len;
	tx[1] = F_SENSF_RES;
	(void)memcpy(&tx[2], card->f.nfcid2, F_ID_LEN);
	(void)memcpy(&tx[2U + F_ID_LEN], card->f.pad, F_PAD_LEN);
	if (len > F_RES_LEN) {
		(void)memcpy(&tx[F_RES_LEN], card->f.system_code, F_RD_LEN);
	}
	*n = len;
	/* The slot, fixed by the identity instead of drawn (Req 8.6.1.13). */
	*slot = (uint8_t)(card->f.slot % slots);
	/* READY_F, or CARD_EMULATOR_3 kept (Activity 2.3 Reqs 6.2.1.13, 6.18.1.2). */
	if (card->state != ST_ACTIVE) {
		card->state = ST_READY;
	}
	return true;
}

static bool rf_f_locked(struct nfcs_card_model *card, const uint8_t *rx, size_t len, uint8_t *tx,
			size_t cap, size_t *n, uint8_t *slot, bool *bad)
{
	enum nfcs_card_model_reply r;
	size_t bits = 0U;

	if (card->state == ST_OFF) {
		return false;
	}
	card->stats.frames++;
	if ((len < 2U) || (rx[0] != len)) {
		/* LEN is n + 1 for n payload bytes; another is a Transmission Error (Req 8.4.1.2).
		 */
		return false;
	}
	if ((len == F_REQ_LEN) && (rx[1] == F_SENSF_REQ)) {
		return f_sensf(card, rx, tx, cap, n, slot);
	}
	/* A command for the card, in IDLE, READY_F or CARD_EMULATOR_3 (Activity 2.3 6.2, 6.15). */
	if (card->state != ST_ACTIVE) {
		selected(card);
	}
	r = app_cmd(card, rx, len, tx, cap, &bits);
	if (card->state == ST_SLEEP) {
		/* No SLEEP_AF in the model: GO_SLEEP is GO_IDLE (card_model.h). */
		card->state = ST_IDLE;
	}
	*n = ((bits % 8U) == 0U) ? (bits / 8U) : 0U;
	*bad = r == NFCS_CARD_MODEL_REPLY_CORRUPT;
	return (r != NFCS_CARD_MODEL_REPLY_NONE) && (*n > 0U);
}

bool nfcs_card_model_rf_f(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_len,
			  uint8_t *tx, size_t tx_cap, size_t *tx_len, uint8_t *tx_slot,
			  bool *bad_eod)
{
	k_spinlock_key_t key;
	bool ret;

	if ((card == NULL) || (rx == NULL) || (tx == NULL) || (tx_len == NULL) ||
	    (tx_slot == NULL) || (bad_eod == NULL) || (rx_len == 0U) || (tx_cap < FRAME_MAX) ||
	    (card->tech != NFCS_CARD_MODEL_TECH_F)) {
		return false;
	}
	*tx_len = 0U;
	*tx_slot = 0U;
	*bad_eod = false;
	key = k_spin_lock(&card->lock);
	ret = rf_f_locked(card, rx, rx_len, tx, MIN(tx_cap, FRAME_MAX), tx_len, tx_slot, bad_eod);
	k_spin_unlock(&card->lock, key);
	return ret;
}

void nfcs_card_model_field(struct nfcs_card_model *card, bool on)
{
	k_spinlock_key_t key = k_spin_lock(&card->lock);

	if (on && (card->state == ST_OFF)) {
		card->state = ST_IDLE;
		card->from_sleep = false;
		card->level = 0U;
		card->v_round = false;
		iso_reset(card);
		card->stats.field_ons++;
		emit(card, NFCS_CARD_MODEL_EV_FIELD_ON);
	} else if (!on && (card->state != ST_OFF)) {
		if (reported_active(card)) {
			emit(card, NFCS_CARD_MODEL_EV_DEACTIVATED);
		}
		card->state = ST_OFF;
		iso_reset(card);
		emit(card, NFCS_CARD_MODEL_EV_FIELD_OFF);
	} else {
		/* no change */
	}
	k_spin_unlock(&card->lock, key);
}

/* ---- Controller entry points ---- */

void nfcs_card_model_activated(struct nfcs_card_model *card)
{
	k_spinlock_key_t key = k_spin_lock(&card->lock);

	if (card->state != ST_OFF) {
		selected(card);
		if (card->kind == NFCS_CARD_MODEL_APDU) {
			card->iso = true;
			card->stats.activations++;
			emit(card, NFCS_CARD_MODEL_EV_ACTIVATED);
		}
	}
	k_spin_unlock(&card->lock, key);
}

void nfcs_card_model_deactivated(struct nfcs_card_model *card)
{
	k_spinlock_key_t key = k_spin_lock(&card->lock);

	if (card->state == ST_ACTIVE) {
		leave(card, true);
	}
	k_spin_unlock(&card->lock, key);
}

enum nfcs_card_model_reply nfcs_card_model_frame_a(struct nfcs_card_model *card, const uint8_t *cmd,
						   size_t cmd_len, uint8_t *rsp, size_t rsp_cap,
						   size_t *rsp_bits)
{
	enum nfcs_card_model_reply r = NFCS_CARD_MODEL_REPLY_NONE;
	k_spinlock_key_t key;

	if ((cmd == NULL) || (cmd_len == 0U) || (rsp == NULL) || (rsp_bits == NULL) ||
	    (rsp_cap < T2T_READ_LEN)) {
		return r;
	}
	key = k_spin_lock(&card->lock);
	if ((card->state == ST_ACTIVE) && (card->kind != NFCS_CARD_MODEL_APDU)) {
		r = payload(card, cmd, cmd_len, rsp, rsp_cap, rsp_bits);
	}
	k_spin_unlock(&card->lock, key);
	return r;
}

enum nfcs_card_model_reply nfcs_card_model_apdu(struct nfcs_card_model *card, const uint8_t *cmd,
						size_t cmd_len, uint8_t *rsp, size_t rsp_cap,
						size_t *rsp_len)
{
	enum nfcs_card_model_reply r = NFCS_CARD_MODEL_REPLY_NONE;
	k_spinlock_key_t key;

	if ((cmd == NULL) || (cmd_len == 0U) || (rsp == NULL) || (rsp_len == NULL)) {
		return r;
	}
	key = k_spin_lock(&card->lock);
	if ((card->state == ST_ACTIVE) && card->iso) {
		const enum nfcs_card_model_fault_kind f = fault_take(card);
		size_t n = 0U;

		if ((f != NFCS_CARD_MODEL_FAULT_SILENT) &&
		    (card->apdu_fn(card->user, cmd, cmd_len, rsp, MIN(rsp_cap, APDU_MAX), &n) ==
		     NFCS_CARD_MODEL_SEND) &&
		    (n <= MIN(rsp_cap, APDU_MAX))) {
			*rsp_len = n;
			r = (f == NFCS_CARD_MODEL_FAULT_CORRUPT) ? NFCS_CARD_MODEL_REPLY_CORRUPT
								 : NFCS_CARD_MODEL_REPLY_SEND;
		}
	}
	k_spin_unlock(&card->lock, key);
	return r;
}

size_t nfcs_card_model_ats(const struct nfcs_card_model *card, uint8_t *ats, size_t cap)
{
	uint8_t full[NFCS_CARD_MODEL_ATS_MAX];
	size_t n;

	if ((card == NULL) || (ats == NULL)) {
		return 0U;
	}
	n = ats_build(card, full) - 1U;
	if (n > cap) {
		return 0U;
	}
	(void)memcpy(ats, &full[1], n);
	return n;
}

size_t nfcs_card_model_poll_res(const struct nfcs_card_model *card, uint8_t *res, size_t cap)
{
	uint8_t full[F_RES_LEN];
	size_t n = 0U;

	if ((card == NULL) || (res == NULL)) {
		return 0U;
	}
	switch (card->tech) {
	case NFCS_CARD_MODEL_TECH_B:
		/* SENSB_RES without its byte 1 (50h), no extended byte. Digital 2.3 Table 28. */
		n = b_sensb_res(card, false, full) - 1U;
		break;
	case NFCS_CARD_MODEL_TECH_F:
		/* SENSF_RES bytes 2 to 17: NFCID2, PAD0, PAD1, MRTI, PAD2. Table 45. */
		(void)memcpy(&full[1], card->f.nfcid2, F_ID_LEN);
		(void)memcpy(&full[1U + F_ID_LEN], card->f.pad, F_PAD_LEN);
		n = F_ID_LEN + F_PAD_LEN;
		break;
	case NFCS_CARD_MODEL_TECH_V:
		/* INVENTORY_RES: RES_FLAG, DSFID, UID. Table 52. */
		n = 0U;
		(void)v_inventory_res(card, &full[1], &n);
		break;
	default:
		/* NFC-A: the controller takes the identity itself (nfcs_card_model_a). */
		break;
	}
	if ((n == 0U) || (n > cap)) {
		return 0U;
	}
	(void)memcpy(res, &full[1], n);
	return n;
}

/* ---- Set-up, faults and counts ---- */

static int init(struct nfcs_card_model *card, const struct nfcs_card_model_a *a,
		enum nfcs_card_model_kind kind)
{
	bool apdu = kind == NFCS_CARD_MODEL_APDU;
	bool iso_dep = (a != NULL) && ((a->sel_res & SAK_ISO_DEP) != 0U);

	if ((card == NULL) || (a == NULL) ||
	    ((a->nfcid1_len != 4U) && (a->nfcid1_len != 7U) && (a->nfcid1_len != 10U)) ||
	    ((a->sel_res & SAK_CASCADE) != 0U)) {
		return -EINVAL;
	}
	if ((apdu != iso_dep) || (apdu && ((a->fsci > 8U) || (a->fwi > 14U) ||
					   (a->hist_len > NFCS_CARD_MODEL_HIST_MAX)))) {
		return -EINVAL;
	}
	(void)memset(card, 0, sizeof(*card));
	card->tech = NFCS_CARD_MODEL_TECH_A;
	card->kind = kind;
	card->a = *a;
	card->state = ST_OFF;
	return 0;
}

int nfcs_card_model_init_t2t(struct nfcs_card_model *card, const struct nfcs_card_model_a *a,
			     uint8_t *mem, size_t mem_len, bool read_only)
{
	int ret;

	if ((mem == NULL) || (mem_len < 16U) || (mem_len > 4096U) ||
	    ((mem_len % T2T_BLOCK) != 0U)) {
		return -EINVAL;
	}
	ret = init(card, a, NFCS_CARD_MODEL_T2T);
	if (ret == 0) {
		card->mem = mem;
		card->mem_len = mem_len;
		card->read_only = read_only;
	}
	return ret;
}

int nfcs_card_model_init_frame(struct nfcs_card_model *card, const struct nfcs_card_model_a *a,
			       nfcs_card_model_frame_fn fn, void *user)
{
	int ret = (fn == NULL) ? -EINVAL : init(card, a, NFCS_CARD_MODEL_FRAME);

	if (ret == 0) {
		card->frame_fn = fn;
		card->user = user;
	}
	return ret;
}

int nfcs_card_model_init_apdu(struct nfcs_card_model *card, const struct nfcs_card_model_a *a,
			      nfcs_card_model_apdu_fn fn, void *user)
{
	int ret = (fn == NULL) ? -EINVAL : init(card, a, NFCS_CARD_MODEL_APDU);

	if (ret == 0) {
		card->apdu_fn = fn;
		card->user = user;
	}
	return ret;
}

static int init_b(struct nfcs_card_model *card, const struct nfcs_card_model_b *b,
		  enum nfcs_card_model_kind kind)
{
	if ((card == NULL) || (b == NULL) || (b->slot < 1U) || (b->slot > 16U) || (b->fsci > 8U) ||
	    (b->fwi > 14U)) {
		return -EINVAL;
	}
	(void)memset(card, 0, sizeof(*card));
	card->tech = NFCS_CARD_MODEL_TECH_B;
	card->kind = kind;
	card->b = *b;
	card->state = ST_OFF;
	return 0;
}

int nfcs_card_model_init_b_frame(struct nfcs_card_model *card, const struct nfcs_card_model_b *b,
				 nfcs_card_model_frame_fn fn, void *user)
{
	int ret = (fn == NULL) ? -EINVAL : init_b(card, b, NFCS_CARD_MODEL_FRAME);

	if (ret == 0) {
		card->frame_fn = fn;
		card->user = user;
	}
	return ret;
}

int nfcs_card_model_init_b_apdu(struct nfcs_card_model *card, const struct nfcs_card_model_b *b,
				nfcs_card_model_apdu_fn fn, void *user)
{
	int ret = (fn == NULL) ? -EINVAL : init_b(card, b, NFCS_CARD_MODEL_APDU);

	if (ret == 0) {
		card->apdu_fn = fn;
		card->user = user;
	}
	return ret;
}

int nfcs_card_model_init_v_frame(struct nfcs_card_model *card, const struct nfcs_card_model_v *v,
				 nfcs_card_model_frame_fn fn, void *user)
{
	if ((card == NULL) || (v == NULL) || (fn == NULL) || (v->uid[V_UID_LEN - 1U] != 0xE0U)) {
		return -EINVAL;
	}
	(void)memset(card, 0, sizeof(*card));
	card->tech = NFCS_CARD_MODEL_TECH_V;
	card->kind = NFCS_CARD_MODEL_FRAME;
	card->v = *v;
	card->frame_fn = fn;
	card->user = user;
	card->state = ST_OFF;
	return 0;
}

int nfcs_card_model_init_f_frame(struct nfcs_card_model *card, const struct nfcs_card_model_f *f,
				 nfcs_card_model_frame_fn fn, void *user)
{
	if ((card == NULL) || (f == NULL) || (fn == NULL) || (f->slot > F_SLOT_MAX)) {
		return -EINVAL;
	}
	(void)memset(card, 0, sizeof(*card));
	card->tech = NFCS_CARD_MODEL_TECH_F;
	card->kind = NFCS_CARD_MODEL_FRAME;
	card->f = *f;
	card->frame_fn = fn;
	card->user = user;
	card->state = ST_OFF;
	return 0;
}

void nfcs_card_model_set_event_fn(struct nfcs_card_model *card, nfcs_card_model_event_fn fn)
{
	k_spinlock_key_t key = k_spin_lock(&card->lock);

	card->event_fn = fn;
	k_spin_unlock(&card->lock, key);
}

void nfcs_card_model_fault(struct nfcs_card_model *card, enum nfcs_card_model_fault_kind kind,
			   uint32_t skip, uint32_t count)
{
	k_spinlock_key_t key = k_spin_lock(&card->lock);

	card->fault = kind;
	card->fault_skip = skip;
	card->fault_count = count;
	card->fault_all = count == 0U;
	k_spin_unlock(&card->lock, key);
}

void nfcs_card_model_stats_get(struct nfcs_card_model *card, struct nfcs_card_model_stats *out)
{
	k_spinlock_key_t key = k_spin_lock(&card->lock);

	*out = card->stats;
	k_spin_unlock(&card->lock, key);
}

void nfcs_card_model_stats_clear(struct nfcs_card_model *card)
{
	k_spinlock_key_t key = k_spin_lock(&card->lock);

	(void)memset(&card->stats, 0, sizeof(card->stats));
	k_spin_unlock(&card->lock, key);
}

/* ---- Antennas ---- */

static struct nfcs_card_model_antenna *antennas[CONFIG_NFC_STACK_TEST_CARD_MODEL_ANTENNAS];
static size_t antenna_count;
static K_MUTEX_DEFINE(antenna_mutex);

int nfcs_card_model_antenna_register(struct nfcs_card_model_antenna *ant)
{
	/* Boot only, from an emulator's init, before any thread places a card: no lock. */
	if (antenna_count >= ARRAY_SIZE(antennas)) {
		return -ENOMEM;
	}
	(void)memset(ant->cards, 0, sizeof(ant->cards));
	ant->count = 0U;
	antennas[antenna_count] = ant;
	antenna_count++;
	return 0;
}

static struct nfcs_card_model_antenna *find(const struct device *reader)
{
	for (size_t i = 0U; i < antenna_count; i++) {
		if (antennas[i]->reader == reader) {
			return antennas[i];
		}
	}
	return NULL;
}

int nfcs_card_model_place(const struct device *reader, struct nfcs_card_model *card)
{
	struct nfcs_card_model_antenna *ant;
	int ret = 0;

	(void)k_mutex_lock(&antenna_mutex, K_FOREVER);
	ant = find(reader);
	if (ant == NULL) {
		ret = -ENODEV;
	} else if ((card != NULL) && ((ant->api->techs & BIT(card->tech)) == 0U)) {
		ret = -ENOTSUP;
	} else if ((card != NULL) && (card->antenna != NULL) && (card->antenna != ant)) {
		ret = -EBUSY;
	} else {
		ret = ant->api->place(ant->ctx, card);
		/* The cards there left the field, also when the new one did not get in. */
		for (size_t i = 0U; i < ant->count; i++) {
			ant->cards[i]->antenna = NULL;
			ant->cards[i] = NULL;
		}
		ant->count = 0U;
		if ((ret == 0) && (card != NULL)) {
			card->antenna = ant;
			ant->cards[0] = card;
			ant->count = 1U;
		}
	}
	(void)k_mutex_unlock(&antenna_mutex);
	return ret;
}

int nfcs_card_model_remove(const struct device *reader)
{
	return nfcs_card_model_place(reader, NULL);
}

int nfcs_card_model_add(const struct device *reader, struct nfcs_card_model *card)
{
	struct nfcs_card_model_antenna *ant;
	int ret = 0;

	if (card == NULL) {
		return -EINVAL;
	}
	(void)k_mutex_lock(&antenna_mutex, K_FOREVER);
	ant = find(reader);
	if (ant == NULL) {
		ret = -ENODEV;
	} else if ((ant->api->techs & BIT(card->tech)) == 0U) {
		ret = -ENOTSUP;
	} else if (card->antenna == ant) {
		/* Already here: as it is. */
		ret = 0;
	} else if (card->antenna != NULL) {
		ret = -EBUSY;
	} else if (ant->count >= ARRAY_SIZE(ant->cards)) {
		ret = -ENOMEM;
	} else {
		ret = ant->api->add(ant->ctx, card);
		if (ret == 0) {
			card->antenna = ant;
			ant->cards[ant->count] = card;
			ant->count++;
		}
	}
	(void)k_mutex_unlock(&antenna_mutex);
	return ret;
}

int nfcs_card_model_remove_card(struct nfcs_card_model *card)
{
	struct nfcs_card_model_antenna *ant;
	int ret = -ENOENT;

	if (card == NULL) {
		return -EINVAL;
	}
	(void)k_mutex_lock(&antenna_mutex, K_FOREVER);
	ant = card->antenna;
	if (ant != NULL) {
		ant->api->remove_card(ant->ctx, card);
		/* The others keep their order. */
		for (size_t i = 0U; i < ant->count; i++) {
			if (ant->cards[i] == card) {
				for (size_t j = i + 1U; j < ant->count; j++) {
					ant->cards[j - 1U] = ant->cards[j];
				}
				ant->count--;
				ant->cards[ant->count] = NULL;
				break;
			}
		}
		card->antenna = NULL;
		ret = 0;
	}
	(void)k_mutex_unlock(&antenna_mutex);
	return ret;
}

size_t nfcs_card_model_cards(const struct device *reader, struct nfcs_card_model **out, size_t cap)
{
	struct nfcs_card_model_antenna *ant;
	size_t count = 0U;

	(void)k_mutex_lock(&antenna_mutex, K_FOREVER);
	ant = find(reader);
	if (ant != NULL) {
		count = ant->count;
		for (size_t i = 0U; (i < count) && (i < cap); i++) {
			out[i] = ant->cards[i];
		}
	}
	(void)k_mutex_unlock(&antenna_mutex);
	return count;
}

struct nfcs_card_model *nfcs_card_model_on(const struct device *reader)
{
	struct nfcs_card_model *card = NULL;

	(void)nfcs_card_model_cards(reader, &card, 1U);
	return card;
}
