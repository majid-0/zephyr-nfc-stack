/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 6.9, 14.6, 14.8, 16.1 and
 *          16.2 and Appendix B.7, B.9 (Tables 54 to 63, 74 to 78, 114, 116);
 *          NFC Forum Activity 2.3 sections 6.6 and 6.10; ISO/IEC 14443-4:2018 sections 5.4,
 *          5.5, 5.6, 5.7, 7.2.2, 7.6 and 8.1; ISO/IEC 7816-4:2020 section 5.6 (Table 6, 6700h)
 */

/*
 * Listen-side ISO-DEP of card emulation on NFC-A, for the Type 4A tag and the
 * APDU handler; see ce_isodep.h and ce.h.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "ce_isodep.h"
#if defined(CONFIG_NFC_STACK_CE_T4T)
#include "ce_t4t.h"
#endif

LOG_MODULE_DECLARE(nfcs_l4_ce, CONFIG_NFC_STACK_CE_LOG_LEVEL);

BUILD_ASSERT(CONFIG_NFC_STACK_CE_FRAME_MAX >= NFCS_CE_ISODEP_FRAME_MIN,
	     "a Type 4A listener announces FSC 32 or more (Digital 2.3 Table 114)");

/* SLP_REQ: 50h 00h. Digital 2.3 section 6.9.1, Table 21. */
#define SLP_REQ_0 0x50U
#define SLP_REQ_1 0x00U
/* RATS: E0h PARAM; FSDI in b8 to b5, DID in b4 to b1. Digital 2.3 Tables 54, 55. */
#define RATS_CMD  0xE0U
#define RATS_LEN  2U
#define DID_MASK  0x0FU
/* DID 15 is RFU: a Syntax Error. Digital 2.3 Req 14.6.1.13. */
#define DID_RFU   15U
/* FSDI and FSCI Dh to Fh are RFU, taken as Ch. Digital 2.3 Req 14.6.1.9, Tables 56, 60. */
#define FSXI_MAX  0xCU
/* FSCI 8h, 256 bytes: the largest an 8-bit-sized frame buffer can need. Digital 2.3 Table 60. */
#define FSCI_TOP  8U

/* ATS: TL T0 TA(1) TB(1) TC(1), then the historical bytes. Digital 2.3 Tables 58, 59. */
#define ATS_LEN       5U
#define T0_TA_TB_TC   0x70U
/* TB(1): FWI in b8 to b5, SFGI in b4 to b1. Digital 2.3 Table 62. */
#define TB1_FWI_SHIFT 4U
#define TB1_SFGI_MASK 0x0FU
/* TC(1): DID supported (b2), NAD not (b1). Digital 2.3 Table 63. */
#define TC1_DID       0x02U
/* FWI_T4AT,MAX of a listener. Digital 2.3 Table 114. */
#define FWI_MAX       8U

/* FWT = (256 x 16 / fc) x 2^FWI (Digital 2.3 section 14.8.1); fc = 13.56 MHz (section 1.11). */
#define FWT_UNIT_FC 4096U
#define FC_KHZ      13560U
/* FWT_T4AT,ACTIVATION and FWT_ISODEP,DEACTIVATION of a listener: 65536 / fc. Tables 114, 116. */
#define FWT_ACT_FC  65536U
#define US_PER_MS   1000U

/* PCB. Digital 2.3 Tables 74 to 77; ISO/IEC 14443-4 section 7.2.2.1. */
#define PCB_TYPE         (0x3U << 6)
#define PCB_I            0x00U
#define PCB_R            0x80U
#define PCB_S            0xC0U
#define PCB_CHAIN        BIT(4)
#define PCB_NAK          BIT(4)
#define PCB_DID          BIT(3)
#define PCB_NAD          BIT(2)
#define PCB_B2           BIT(1)
#define PCB_BN           BIT(0)
/* I-block: b6 0, b2 1. R-block: b6 1, b3 0, b2 1. S-block: b3 0, b2 1, b1 0. */
#define I_FIXED_MASK     (BIT(5) | PCB_B2)
#define I_FIXED          PCB_B2
#define R_FIXED_MASK     (BIT(5) | PCB_NAD | PCB_B2)
#define R_FIXED          (BIT(5) | PCB_B2)
#define S_FIXED_MASK     (PCB_NAD | PCB_B2 | PCB_BN)
#define S_FIXED          PCB_B2
#define S_KIND           (0x3U << 4)
#define S_DESELECT       0x00U
#define I_BLOCK          (PCB_I | PCB_B2)
#define R_ACK            (PCB_R | BIT(5) | PCB_B2)
#define S_DESELECT_BLOCK (PCB_S | PCB_B2)
/* DID byte: power level b8 b7 and b6 b5 must be 0. Digital 2.3 Table 78, Req 16.1.2.14. */
#define DID_FIXED        (0xFU << 4)

/* PPS (ISO/IEC 14443-4 sections 5.4, 5.5): PPSS Dh|CID, PPS0 01h or 11h, PPS1 00h for D = 1. */
#define PPSS_HI      0xD0U
#define PPSS_HI_MASK 0xF0U
#define PPS0_NO_PPS1 0x01U
#define PPS0_PPS1    0x11U
#define PPS1_D1      0x00U

/* Wrong length: no further indication. ISO/IEC 7816-4 section 5.6, Table 6. */
#define SW_WRONG_LENGTH_1 0x67U
#define SW_WRONG_LENGTH_2 0x00U

enum isodep_state {
	/* ACTIVE_A: waiting for RATS. Activity 2.3 section 6.6. */
	ST_ACTIVE_A,
	/* CARD_EMULATOR_4A. Activity 2.3 section 6.10. */
	ST_CE_4A,
};

/* FSC or FSD for a code of Digital 2.3 Tables 56 and 60. */
static uint16_t fs_of(uint8_t code)
{
	static const uint16_t fs[] = {16, 24, 32, 40, 48, 64, 96, 128, 256, 512, 1024, 2048, 4096};

	return fs[MIN(code, FSXI_MAX)];
}

static uint32_t fwt_us(uint8_t fwi)
{
	return (uint32_t)(((uint64_t)FWT_UNIT_FC << fwi) * US_PER_MS / FC_KHZ);
}

/* The session of a Type 4 or APDU profile. */
static struct nfcs_ce_isodep_data *iso_of(const struct nfcs_ce_profile *p)
{
	struct nfcs_ce_isodep_data *d = NULL;

#if defined(CONFIG_NFC_STACK_CE_T4T)
	if (p->kind == NFCS_CE_T4T) {
		d = &p->t4t->iso;
	}
#endif
#if defined(CONFIG_NFC_STACK_CE_APDU)
	if (p->kind == NFCS_CE_APDU) {
		d = &p->apdu->iso;
	}
#endif
	return d;
}

/* Where the command is assembled and the response taken from; the Type 4 tag's own start. */
static int buffers_set(const struct nfcs_ce_profile *p, struct nfcs_ce_isodep_data *d)
{
	int ret = -EINVAL;

#if defined(CONFIG_NFC_STACK_CE_T4T)
	if (p->kind == NFCS_CE_T4T) {
		/* The response is written over the command (ce_t4t.h). */
		d->cmd = p->t4t->apdu;
		d->cmd_cap = sizeof(p->t4t->apdu);
		d->rsp = p->t4t->apdu;
		ret = nfcs_ce_t4t_start(p);
	}
#endif
#if defined(CONFIG_NFC_STACK_CE_APDU)
	if (p->kind == NFCS_CE_APDU) {
		uint8_t ta1;
		const uint8_t *hist;
		size_t hist_len;

		d->cmd = p->apdu->cmd;
		d->cmd_cap = sizeof(p->apdu->cmd);
		d->rsp = p->apdu->rsp;
		/* TA(1) b4 RFU, too many historical bytes, or none where some are counted. */
		ret = nfcs_ce_ats_of(p, &ta1, &hist, &hist_len);
	}
#endif
	return ret;
}

int nfcs_ce_isodep_start(const struct nfcs_ce_profile *p, size_t frame_max, uint32_t reply_us)
{
	struct nfcs_ce_isodep_data *d = iso_of(p);
	int ret;

	if (frame_max < NFCS_CE_ISODEP_FRAME_MIN) {
		LOG_DBG("isodep: frames of %zu bytes cannot carry FSC 32", frame_max);
		return -ENOTSUP;
	}
	ret = buffers_set(p, d);
	if (ret != 0) {
		return ret;
	}
	d->frame_max = frame_max;
	/* The largest FSC whose bytes, CRC_A not counted, fit a frame. */
	d->fsci = 0U;
	for (uint8_t i = 0U; i <= FSCI_TOP; i++) {
		if ((size_t)fs_of(i) - NFCS_CE_ISODEP_CRC_LEN <= frame_max) {
			d->fsci = i;
		}
	}
	/*
	 * The caller's FSCI when it states one not above that (ce.h, struct nfcs_ce_ats); its
	 * range was checked by nfcs_ce_ats_of() in buffers_set().
	 */
	if ((p->kind == NFCS_CE_APDU) && p->ats_given && (p->ats->fsci != 0U) &&
	    (p->ats->fsci < d->fsci)) {
		d->fsci = p->ats->fsci;
	}
	/* The smallest FWI whose FWT is not shorter than the radio's reply time (ce.h). */
	d->fwi = FWI_MAX;
	if (reply_us != 0U) {
		for (uint8_t i = 0U; i <= FWI_MAX; i++) {
			if (fwt_us(i) >= reply_us) {
				d->fwi = i;
				break;
			}
		}
	}
	/*
	 * SFGI 0, no guard time after the ATS (section 14.8.2), unless the caller's TB(1) states
	 * one: then its SFGI as given, and its FWI when it is above the one above, so the frame
	 * waiting time announced still covers the radio's reply time (Req 14.8.1.4; ce.h, struct
	 * nfcs_ce_ats). Its range was checked by nfcs_ce_ats_of() in buffers_set().
	 */
	d->sfgi = 0U;
	if ((p->kind == NFCS_CE_APDU) && p->ats_given) {
		d->fwi = MAX(d->fwi, (uint8_t)(p->ats->tb1 >> TB1_FWI_SHIFT));
		d->sfgi = p->ats->tb1 & TB1_SFGI_MASK;
	}
	d->state = ST_ACTIVE_A;
	LOG_DBG("isodep: FSCI %u, FWI %u, SFGI %u", d->fsci, d->fwi, d->sfgi);
	return 0;
}

void nfcs_ce_isodep_activated(const struct nfcs_ce_profile *p)
{
	iso_of(p)->state = ST_ACTIVE_A;
#if defined(CONFIG_NFC_STACK_CE_T4T)
	if (p->kind == NFCS_CE_T4T) {
		nfcs_ce_t4t_reset(p);
	}
#endif
}

void nfcs_ce_isodep_sent(const struct nfcs_ce_profile *p)
{
	iso_of(p)->last_written = false;
}

/* RATS in ACTIVE_A: the ATS, and CARD_EMULATOR_4A. Digital 2.3 section 14.6. */
static enum nfcs_ce_isodep_result rats(const struct nfcs_ce_profile *p, uint8_t param, uint8_t *tx,
				       struct nfcs_ce_isodep_out *out)
{
	struct nfcs_ce_isodep_data *d = iso_of(p);
	uint8_t ta1;
	const uint8_t *hist_at;
	size_t hist;

	/* Checked at nfcs_start(): the profile's TA(1) and historical bytes (ce.h). */
	(void)nfcs_ce_ats_of(p, &ta1, &hist_at, &hist);
	if ((param & DID_MASK) == DID_RFU) {
		LOG_DBG("isodep: RATS with DID 15: OTHER");
		return NFCS_CE_ISODEP_OTHER;
	}
	d->fsd = fs_of(param >> 4);
	d->did = param & DID_MASK;
	d->state = ST_CE_4A;
	/* Block number 1 at activation (Req 16.2.4.2). */
	d->bn = 1U;
	d->pps_open = true;
	d->rx_chain = false;
	d->tx_chain = false;
	d->last_len = 0U;
	d->apdu_len = 0U;
	/* The historical bytes, cut so that the ATS with CRC_A fits FSD (ce.h, chosen). */
	hist = MIN(hist, (size_t)d->fsd - NFCS_CE_ISODEP_CRC_LEN - ATS_LEN);
	tx[0] = (uint8_t)(ATS_LEN + hist);
	tx[1] = T0_TA_TB_TC | d->fsci;
	/* TA(1) as the profile gives it, 00h by default; the stack stays at 106 kbit/s (ce.h). */
	tx[2] = ta1;
	tx[3] = (uint8_t)((d->fwi << TB1_FWI_SHIFT) | d->sfgi);
	tx[4] = TC1_DID;
	if (hist != 0U) {
		(void)memcpy(&tx[ATS_LEN], hist_at, hist);
	}
	out->len = ATS_LEN + hist;
	out->fdt_us = FWT_ACT_FC * US_PER_MS / FC_KHZ;
	LOG_DBG("isodep: RATS, FSD %u, DID %u", d->fsd, d->did);
	return NFCS_CE_ISODEP_SEND;
}

/* The first frame after the ATS, when it is a PPS request. ISO/IEC 14443-4 section 5.7.2.2. */
static enum nfcs_ce_isodep_result pps(const struct nfcs_ce_profile *p, const uint8_t *rx,
				      size_t len, uint8_t *tx, struct nfcs_ce_isodep_out *out)
{
	const bool valid = ((rx[0] & DID_MASK) == iso_of(p)->did) &&
			   (((len == 2U) && (rx[1] == PPS0_NO_PPS1)) ||
			    ((len == 3U) && (rx[1] == PPS0_PPS1) && (rx[2] == PPS1_D1)));

	if (!valid) {
		LOG_DBG("isodep: PPS not taken");
		return NFCS_CE_ISODEP_IGNORE;
	}
	tx[0] = rx[0];
	out->len = 1U;
	out->fdt_us = FWT_ACT_FC * US_PER_MS / FC_KHZ;
	LOG_DBG("isodep: PPS for 106 kbit/s answered");
	return NFCS_CE_ISODEP_SEND;
}

/* The prologue of a block of the card: PCB, and the DID when the reader's block had one. */
static size_t prologue(const struct nfcs_ce_isodep_data *d, uint8_t pcb, bool with_did, uint8_t *tx)
{
	if (with_did) {
		tx[0] = pcb | PCB_DID;
		tx[1] = d->did;
		return 2U;
	}
	tx[0] = pcb;
	return 1U;
}

/* Remember the block at tx as the last one sent. */
static enum nfcs_ce_isodep_result send_block(struct nfcs_ce_isodep_data *d, size_t len,
					     struct nfcs_ce_isodep_out *out)
{
	d->last_len = len;
	d->last_written = out->written;
	out->len = len;
	out->fdt_us = fwt_us(d->fwi);
	return NFCS_CE_ISODEP_SEND;
}

/* The next block of the response, chained when it does not fit. Reqs 16.2.3.3, 14.6.1.5. */
static enum nfcs_ce_isodep_result next_rsp_block(struct nfcs_ce_isodep_data *d, bool with_did,
						 uint8_t *tx, struct nfcs_ce_isodep_out *out)
{
	const size_t room_all = MIN(d->frame_max, (size_t)d->fsd - NFCS_CE_ISODEP_CRC_LEN);
	const size_t pro = with_did ? 2U : 1U;
	const size_t left = d->apdu_len - d->rsp_off;
	const size_t n = MIN(left, room_all - pro);

	d->tx_chain = n < left;
	(void)prologue(d, I_BLOCK | d->bn | (d->tx_chain ? PCB_CHAIN : 0U), with_did, tx);
	(void)memcpy(&tx[pro], &d->rsp[d->rsp_off], n);
	d->rsp_off += n;
	return send_block(d, pro + n, out);
}

#if defined(CONFIG_NFC_STACK_CE_APDU)
/* A whole command of an APDU profile to its handler (ce.h, APDU handler). */
static enum nfcs_ce_isodep_result apdu_command(const struct nfcs_ce_profile *p,
					       struct nfcs_ce_isodep_data *d, bool with_did,
					       uint8_t *tx, struct nfcs_ce_isodep_out *out)
{
	uint8_t *rsp = p->apdu->rsp;
	size_t n = 0U;
	enum nfcs_ce_action action;

	if (d->overflow) {
		LOG_DBG("isodep: command longer than %zu bytes: 6700h", d->cmd_cap);
		rsp[0] = SW_WRONG_LENGTH_1;
		rsp[1] = SW_WRONG_LENGTH_2;
		n = 2U;
		action = NFCS_CE_SEND;
	} else {
		action = p->apdu_fn(p->user, d->cmd, d->apdu_len, rsp, sizeof(p->apdu->rsp), &n);
	}
	if ((action == NFCS_CE_SEND) && (n > sizeof(p->apdu->rsp))) {
		LOG_ERR("handler response of %zu bytes too long: silent", n);
		action = NFCS_CE_SILENT;
	}
	switch (action) {
	case NFCS_CE_SEND:
		d->apdu_len = n;
		d->rsp_off = 0U;
		return next_rsp_block(d, with_did, tx, out);
	case NFCS_CE_GO_IDLE:
		return NFCS_CE_ISODEP_IDLE;
	case NFCS_CE_GO_SLEEP:
		return NFCS_CE_ISODEP_SLEEP;
	case NFCS_CE_SILENT:
	default:
		/* As if the block never came: the reader's recovery sends it again. */
		LOG_DBG("isodep: handler action %d: block left unanswered", (int)action);
		d->bn ^= 1U;
		return NFCS_CE_ISODEP_IGNORE;
	}
}
#endif

/* A whole command, assembled at d->cmd: carried out, and the first block of its response. */
static enum nfcs_ce_isodep_result command(const struct nfcs_ce_profile *p,
					  struct nfcs_ce_isodep_data *d, bool with_did, uint8_t *tx,
					  struct nfcs_ce_isodep_out *out)
{
#if defined(CONFIG_NFC_STACK_CE_APDU)
	if (p->kind == NFCS_CE_APDU) {
		return apdu_command(p, d, with_did, tx, out);
	}
#endif
#if defined(CONFIG_NFC_STACK_CE_T4T)
	d->apdu_len = nfcs_ce_t4t_apdu(p, d->apdu_len, d->overflow, &out->written);
#endif
	d->rsp_off = 0U;
	return next_rsp_block(d, with_did, tx, out);
}

static enum nfcs_ce_isodep_result i_block(const struct nfcs_ce_profile *p, const uint8_t *rx,
					  size_t len, size_t pro, bool with_did, uint8_t *tx,
					  struct nfcs_ce_isodep_out *out)
{
	struct nfcs_ce_isodep_data *d = iso_of(p);
	const uint8_t pcb = rx[0];
	const size_t inf = len - pro;
	bool was_chain;
	size_t was_len;
	enum nfcs_ce_isodep_result res;
	size_t room;

	if (((pcb & I_FIXED_MASK) != I_FIXED) || ((pcb & PCB_NAD) != 0U)) {
		LOG_DBG("isodep: I-block %02x refused (coding or NAD)", pcb);
		return NFCS_CE_ISODEP_IGNORE;
	}
	if ((pcb & PCB_BN) == d->bn) {
		/* A reader's I-block carries the other number (ISO/IEC 14443-4 7.6.4.2 NOTE 1). */
		LOG_DBG("isodep: I-block with the card's own number ignored");
		return NFCS_CE_ISODEP_IGNORE;
	}
	/* Toggle before answering (Req 16.2.4.4). */
	d->bn ^= 1U;
	d->tx_chain = false;
	/* The chain as it was before this block, should the block be left unanswered. */
	was_chain = d->rx_chain;
	was_len = d->apdu_len;
	if (!d->rx_chain) {
		d->apdu_len = 0U;
		d->overflow = false;
	}
	room = d->cmd_cap - d->apdu_len;
	if (inf > room) {
		d->overflow = true;
	}
	(void)memcpy(&d->cmd[d->apdu_len], &rx[pro], MIN(inf, room));
	d->apdu_len += MIN(inf, room);
	if ((pcb & PCB_CHAIN) != 0U) {
		/* Each chained block is acknowledged with R(ACK) (Req 16.2.3.1). */
		d->rx_chain = true;
		return send_block(d, prologue(d, R_ACK | d->bn, with_did, tx), out);
	}
	d->rx_chain = false;
	if ((d->apdu_len == 0U) && !d->overflow) {
		/* An empty I-block gets an empty I-block (Req 16.2.5.8). */
		d->rsp_off = 0U;
		return next_rsp_block(d, with_did, tx, out);
	}
	res = command(p, d, with_did, tx, out);
	if (res == NFCS_CE_ISODEP_IGNORE) {
		/*
		 * Unanswered, as if it never came (ce.h, APDU handler): the chain
		 * goes back to before this block, so the reader's resend of it
		 * completes the same command.
		 */
		d->rx_chain = was_chain;
		d->apdu_len = was_chain ? was_len : 0U;
	}
	return res;
}

static enum nfcs_ce_isodep_result r_block(struct nfcs_ce_isodep_data *d, uint8_t pcb, size_t len,
					  size_t pro, bool with_did, uint8_t *tx,
					  struct nfcs_ce_isodep_out *out)
{
	if (((pcb & R_FIXED_MASK) != R_FIXED) || (len != pro)) {
		LOG_DBG("isodep: R-block %02x refused (coding)", pcb);
		return NFCS_CE_ISODEP_IGNORE;
	}
	if ((pcb & PCB_BN) == d->bn) {
		/* The last block again (ISO/IEC 14443-4 rule 11; Req 16.2.5.9). */
		if (d->last_len == 0U) {
			LOG_DBG("isodep: R-block before any block of the card");
			return NFCS_CE_ISODEP_IGNORE;
		}
		LOG_DBG("isodep: last block again");
		out->len = d->last_len;
		out->written = d->last_written;
		out->fdt_us = fwt_us(d->fwi);
		return NFCS_CE_ISODEP_SEND;
	}
	if ((pcb & PCB_NAK) != 0U) {
		/* R(ACK) to an R(NAK) of the other number, no toggle (Req 16.2.5.10). */
		return send_block(d, prologue(d, R_ACK | d->bn, with_did, tx), out);
	}
	if (!d->tx_chain) {
		/* An R(ACK) when the card is not chaining (NOTE after Req 16.2.5.11). */
		LOG_DBG("isodep: R(ACK) outside a chain ignored");
		return NFCS_CE_ISODEP_IGNORE;
	}
	/* Toggle, and the chain goes on (Reqs 16.2.4.5, 16.2.5.11). */
	d->bn ^= 1U;
	return next_rsp_block(d, with_did, tx, out);
}

static enum nfcs_ce_isodep_result s_block(struct nfcs_ce_isodep_data *d, uint8_t pcb, size_t len,
					  size_t pro, bool with_did, uint8_t *tx,
					  struct nfcs_ce_isodep_out *out)
{
	if (((pcb & S_FIXED_MASK) != S_FIXED) || ((pcb & S_KIND) != S_DESELECT) || (len != pro)) {
		/* S(WTX) never asked for, S(PARAMETERS), or a coding error: ignored. */
		LOG_DBG("isodep: S-block %02x ignored", pcb);
		return NFCS_CE_ISODEP_IGNORE;
	}
	/* S(DESELECT) Response, then SLEEP_A (Req 16.2.7.2; Activity Req 6.10.1.2). */
	out->len = prologue(d, S_DESELECT_BLOCK, with_did, tx);
	out->fdt_us = FWT_ACT_FC * US_PER_MS / FC_KHZ;
	/*
	 * The state stays: if the answer is not sent in time the reader sends
	 * S(DESELECT) again (Req 16.2.7.7); once it is sent the card sleeps and
	 * the next activation starts from ACTIVE_A. The tx buffer no longer
	 * holds the last block.
	 */
	d->last_len = 0U;
	LOG_DBG("isodep: S(DESELECT)");
	return NFCS_CE_ISODEP_SEND_SLEEP;
}

/* A block in CARD_EMULATOR_4A. Digital 2.3 sections 16.1, 16.2; Activity 2.3 section 6.10. */
static enum nfcs_ce_isodep_result on_block(const struct nfcs_ce_profile *p, const uint8_t *rx,
					   size_t len, uint8_t *tx, struct nfcs_ce_isodep_out *out)
{
	struct nfcs_ce_isodep_data *d = iso_of(p);
	const uint8_t pcb = rx[0];
	bool with_did = false;
	size_t pro = 1U;

	if ((pcb & PCB_DID) != 0U) {
		/* DID field: its value must be the card's (Req 16.1.2.12). */
		if ((len < 2U) || ((rx[1] & DID_FIXED) != 0U) || ((rx[1] & DID_MASK) != d->did)) {
			LOG_DBG("isodep: block for another DID, or a bad DID byte");
			return NFCS_CE_ISODEP_IGNORE;
		}
		with_did = true;
		pro = 2U;
	}
	if (!with_did && (d->did != 0U)) {
		/* Without a DID field only DID 0 is answered, without one. */
		LOG_DBG("isodep: block without the DID %u", d->did);
		return NFCS_CE_ISODEP_IGNORE;
	}
	switch (pcb & PCB_TYPE) {
	case PCB_I:
		return i_block(p, rx, len, pro, with_did, tx, out);
	case PCB_R:
		return r_block(d, pcb, len, pro, with_did, tx, out);
	case PCB_S:
		return s_block(d, pcb, len, pro, with_did, tx, out);
	default:
		/* Block type 01b. ISO/IEC 14443-4 section 7.2.2.1. */
		LOG_DBG("isodep: block type 01b ignored");
		return NFCS_CE_ISODEP_IGNORE;
	}
}

enum nfcs_ce_isodep_result nfcs_ce_isodep_frame(const struct nfcs_ce_profile *p, const uint8_t *rx,
						size_t rx_bits, uint8_t *tx,
						struct nfcs_ce_isodep_out *out)
{
	struct nfcs_ce_isodep_data *d = iso_of(p);
	const size_t len = rx_bits / 8U;
	bool pps_first;

	out->written = false;
	if (d->state == (uint8_t)ST_ACTIVE_A) {
		if ((rx_bits == RATS_LEN * 8U) && (rx[0] == SLP_REQ_0) && (rx[1] == SLP_REQ_1)) {
			/* Activity 2.3 Req 6.6.1.1; Digital 2.3 Req 6.9.2.2: no answer. */
			LOG_DBG("isodep: SLP_REQ");
			return NFCS_CE_ISODEP_SLEEP;
		}
		if ((rx_bits == RATS_LEN * 8U) && (rx[0] == RATS_CMD)) {
			return rats(p, rx[1], tx, out);
		}
		LOG_DBG("isodep: OTHER before RATS");
		return NFCS_CE_ISODEP_OTHER;
	}
	if ((rx_bits == 0U) || ((rx_bits % 8U) != 0U)) {
		LOG_DBG("isodep: frame of %zu bits ignored", rx_bits);
		return NFCS_CE_ISODEP_IGNORE;
	}
	/* Only the first frame after the ATS may be a PPS (ISO/IEC 14443-4 section 5.7.2.2). */
	pps_first = d->pps_open;
	if (pps_first && (rx_bits == RATS_LEN * 8U) && (rx[0] == RATS_CMD)) {
		/* The ATS may not have reached the reader, which sends RATS again (chosen). */
		LOG_DBG("isodep: RATS again before any block");
		return rats(p, rx[1], tx, out);
	}
	d->pps_open = false;
	if (pps_first && ((rx[0] & PPSS_HI_MASK) == PPSS_HI)) {
		return pps(p, rx, len, tx, out);
	}
	return on_block(p, rx, len, tx, out);
}
