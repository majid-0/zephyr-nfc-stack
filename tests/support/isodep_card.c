/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 6.3, 6.4, 6.10, 14.6,
 *          16.1, 16.2 (Figures 8, 38; Tables 22, 23, 54 to 63, 74 to 80); NFC Forum Activity 2.3
 *          (2023-02-03) sections 6.6 and 6.10
 */

/* The ISO-DEP layer of a Type 4A card; see isodep_card.h for its rules and assumptions. */

#include <string.h>

#include <zephyr/sys/util.h>

#include "isodep_card.h"
#include "nfca_card.h"

/* RATS: E0h, PARAM, CRC_A. Digital 2.3 Table 54. PARAM b8 to b5 FSDI, b4 to b1 DID. Table 55. */
#define RATS_BITS (4U * 8U)
/* DID 15 is a Syntax Error for the listener. Digital 2.3 Req 14.6.1.13. */
#define DID_RFU   15U

/* CRC_A bytes. Digital 2.3 Req 6.4.1.3. */
#define CRC_LEN 2U

/* PCB, CRC_A: the smallest block. Digital 2.3 Figure 38. */
#define BLOCK_MIN (1U + CRC_LEN)

/* INF bytes of an I-block for a frame size: the size less PCB and CRC_A (see the header). */
#define INF_FOR(size) ((size_t)(size) - 1U - CRC_LEN)

/*
 * FSCI and FSDI to bytes, Digital 2.3 Tables 56 and 60, held to 256 by the
 * model: 9h to Ch (512 to 4096) and RFU Dh to Fh (read as Ch, Req 14.6.1.9)
 * count as 8h (see the header).
 */
static const uint16_t frame_sizes[9] = {16, 24, 32, 40, 48, 64, 96, 128, 256};

/* FSCI when T0 is absent: 2. Digital 2.3 section 14.6.2. */
#define FSCI_DEFAULT 2U

/*
 * FDT_A,LISTEN for all other commands: n bd + 84 fc after a 1, + 20 fc after
 * a 0, n >= 9. Digital 2.3 Tables 22 and 23.
 */
#define BD_FC    128U
#define N_MIN    9U
#define ADD_1_FC 84U
#define ADD_0_FC 20U

/* The byte a fault fills with. Not a protocol value. */
#define FILL 0x5AU

static uint16_t size_of(uint8_t code)
{
	return frame_sizes[MIN(code & 0x0FU, 8U)];
}

static bool bit_of(const uint8_t *buf, unsigned int i)
{
	return (buf[i / 8U] & BIT(i % 8U)) != 0;
}

/* The odd parity bit of a byte. Digital 2.3 Req 6.3.3.1. */
static bool parity_bit(uint8_t byte)
{
	return (POPCOUNT(byte) & 1) == 0;
}

static bool crc_ok(const uint8_t *data, size_t len)
{
	uint16_t crc;

	if (len < CRC_LEN) {
		return false;
	}
	crc = nfca_card_crc_a(data, len - CRC_LEN);

	return data[len - 2U] == (crc & 0xFFU) && data[len - 1U] == (crc >> 8);
}

/*
 * The first FDT_A,LISTEN grid point not before @p min: the last bit is the
 * one before EoF, the parity bit of a whole last byte (Figure 8), as in
 * nfca_card.c. Digital 2.3 Tables 22 and 23.
 */
static uint32_t grid(const uint8_t *data, uint16_t bits, bool parity_ok, uint32_t min)
{
	bool last = bit_of(data, bits - 1U);
	uint32_t add;
	uint32_t n = N_MIN;

	if (bits >= 8U && (bits % 8U) == 0U && parity_ok) {
		last = parity_bit(data[bits / 8U - 1U]);
	}
	add = last ? ADD_1_FC : ADD_0_FC;
	if (min > add) {
		n = MAX(n, DIV_ROUND_UP(min - add, BD_FC));
	}

	return n * BD_FC + add;
}

static void log_frame(struct isodep_card *card, bool tx, bool ok, const uint8_t *bytes,
		      uint16_t len)
{
	struct isodep_card_log_entry *e = &card->log[card->log_count % ISODEP_CARD_LOG_DEPTH];

	e->tx = tx;
	e->ok = ok;
	e->len = MIN(len, ISODEP_CARD_FRAME_MAX);
	memcpy(e->bytes, bytes, e->len);
	card->log_count++;
}

const struct isodep_card_log_entry *isodep_card_log(const struct isodep_card *card, uint32_t back)
{
	if (back >= card->log_count || back >= ISODEP_CARD_LOG_DEPTH) {
		return NULL;
	}

	return &card->log[(card->log_count - 1U - back) % ISODEP_CARD_LOG_DEPTH];
}

void isodep_card_ats_default(struct isodep_card_ats *ats)
{
	memset(ats, 0, sizeof(*ats));
	ats->t0 = true;
	ats->ta = true;
	ats->tb = true;
	ats->tc = true;
	ats->fsci = 8;
	ats->fwi = 4;
	ats->sfgi = 0;
}

void isodep_card_init(struct isodep_card *card, const struct isodep_card_config *cfg)
{
	memset(card, 0, sizeof(*card));
	card->cfg = cfg;
}

void isodep_card_reset(struct isodep_card *card)
{
	card->active = false;
	card->wtx_wait = false;
	card->sending = false;
	card->in_chain = false;
	card->last_len = 0;
}

static void fault_arm(struct isodep_card *card, size_t slot, const struct isodep_card_fault *fault)
{
	card->fault[slot] = *fault;
	card->fault_left[slot] = fault->count != 0U ? fault->count : 1U;
	card->fault_index[slot] = 0;
}

void isodep_card_set_fault(struct isodep_card *card, const struct isodep_card_fault *fault)
{
	const struct isodep_card_fault none = {0};

	fault_arm(card, 0, fault);
	fault_arm(card, 1, &none);
}

void isodep_card_set_fault2(struct isodep_card *card, const struct isodep_card_fault *fault)
{
	fault_arm(card, 1, fault);
}

void isodep_card_stats_clear(struct isodep_card *card)
{
	memset(&card->stats, 0, sizeof(card->stats));
	card->log_count = 0;
}

bool isodep_card_active(const struct isodep_card *card)
{
	return card->active;
}

uint8_t isodep_card_bn(const struct isodep_card *card)
{
	return card->c;
}

uint16_t isodep_card_fsd(const struct isodep_card *card)
{
	return card->fsd;
}

uint16_t isodep_card_slots(const struct isodep_card_tx *tx, uint8_t *sym, size_t size)
{
	unsigned int max = size * 8U;
	unsigned int n = 0;

	memset(sym, 0, size);
	for (unsigned int i = 0; i < tx->len; i++) {
		bool p = parity_bit(tx->bytes[i]);

		if (i == 0U && tx->bad_parity) {
			p = !p;
		}
		for (unsigned int b = 0; b < 9U && n < max; b++, n++) {
			bool v = b < 8U ? (tx->bytes[i] & BIT(b)) != 0 : p;

			if (v) {
				sym[n / 8U] |= BIT(n % 8U);
			}
		}
	}
	for (unsigned int b = 0; b < tx->bits && n < max; b++, n++) {
		if ((tx->bytes[tx->len] & BIT(b)) != 0) {
			sym[n / 8U] |= BIT(n % 8U);
		}
	}

	return (uint16_t)n;
}

/* The frame being answered, for the timing of the answer. */
struct rx_frame {
	const uint8_t *data;
	uint16_t bits;
	bool parity_ok;
};

/* The flags of one slot for the next answer (or reception) of kind @p on. */
static uint32_t slot_take(struct isodep_card *card, size_t slot, uint8_t on)
{
	struct isodep_card_fault *f = &card->fault[slot];
	uint32_t flags = f->flags;

	if (flags == 0U || (f->on & on) == 0U) {
		return 0;
	}
	if (f->skip > 0U) {
		f->skip--;
		return 0;
	}
	if (f->pattern != 0U) {
		uint8_t k = card->fault_index[slot]++;

		if (k >= 31U) {
			f->flags = 0;
		}
		return (f->pattern & BIT(MIN(k, 31U))) != 0U ? flags : 0U;
	}
	if (--card->fault_left[slot] == 0U) {
		f->flags = 0;
	}

	return flags;
}

/* The fault flags for the next answer of kind @p on, from both slots. */
static uint32_t fault_take(struct isodep_card *card, uint8_t on)
{
	uint32_t f0 = slot_take(card, 0, on);
	uint32_t f1 = slot_take(card, 1, on);

	/* The parameters come from slot 0 when it gave a flag, else from slot 1. */
	card->fault_param = f0 != 0U ? 0U : 1U;

	return f0 | f1;
}

/* Puts one frame on air with the faults of @p flags; the last step of every answer. */
static enum isodep_card_result emit(struct isodep_card *card, const uint8_t *blk, uint16_t len,
				    uint32_t flags, uint32_t delay_min, const struct rx_frame *rx,
				    struct isodep_card_tx *tx)
{
	const struct isodep_card_fault *f = &card->fault[card->fault_param];
	uint8_t b[ISODEP_CARD_FRAME_MAX];
	uint16_t n = MIN(len, ISODEP_CARD_FRAME_MAX - CRC_LEN);
	uint16_t crc;

	memcpy(b, blk, n);
	if ((flags & ISODEP_CARD_F_RNAK) != 0U) {
		b[0] = ISODEP_CARD_PCB_R | ISODEP_CARD_PCB_R_B6 | ISODEP_CARD_PCB_NAK |
		       ISODEP_CARD_PCB_B2 | card->c;
		n = 1;
	}
	if ((flags & ISODEP_CARD_F_RACK) != 0U) {
		b[0] = ISODEP_CARD_PCB_R | ISODEP_CARD_PCB_R_B6 | ISODEP_CARD_PCB_B2 | (f->bn & 1U);
		n = 1;
	}
	if ((flags & ISODEP_CARD_F_DESELECT) != 0U) {
		b[0] = ISODEP_CARD_DESELECT;
		n = 1;
	}
	if ((flags & ISODEP_CARD_F_I_BLOCK) != 0U) {
		b[0] = ISODEP_CARD_PCB_I | ISODEP_CARD_PCB_B2 | card->c;
		b[1] = FILL;
		n = 2;
	}
	if ((flags & ISODEP_CARD_F_CHAIN_END) != 0U &&
	    (b[0] & ISODEP_CARD_PCB_TYPE) == ISODEP_CARD_PCB_I &&
	    (b[0] & ISODEP_CARD_PCB_CHAIN) != 0U) {
		/* The card's answer ends here; the block is the last one it sends. */
		b[0] &= ~ISODEP_CARD_PCB_CHAIN;
		card->sending = false;
		card->ans_off = card->ans_len;
		card->last_i_chain = false;
		card->last[0] &= ~ISODEP_CARD_PCB_CHAIN;
	}
	if ((flags & ISODEP_CARD_F_PCB) != 0U) {
		b[0] = f->pcb;
	}
	if ((flags & ISODEP_CARD_F_BN) != 0U) {
		b[0] ^= ISODEP_CARD_PCB_BN;
	}
	/* The DID field, then the NAD field, after the PCB: Digital 2.3 Figure 38. */
	if ((flags & ISODEP_CARD_F_NAD) != 0U && n < ISODEP_CARD_FRAME_MAX - CRC_LEN) {
		memmove(&b[2], &b[1], n - 1U);
		b[0] |= ISODEP_CARD_PCB_NAD;
		b[1] = f->nad;
		n++;
	}
	if ((flags & ISODEP_CARD_F_DID) != 0U && n < ISODEP_CARD_FRAME_MAX - CRC_LEN) {
		memmove(&b[2], &b[1], n - 1U);
		b[0] |= ISODEP_CARD_PCB_DID;
		b[1] = f->did;
		n++;
	}
	if ((flags & ISODEP_CARD_F_LONG) != 0U) {
		uint16_t extra = MIN(f->extra, ISODEP_CARD_FRAME_MAX - CRC_LEN - n);

		memset(&b[n], FILL, extra);
		n += extra;
	}
	crc = nfca_card_crc_a(b, n);
	b[n] = crc & 0xFFU;
	b[n + 1U] = crc >> 8;
	n += CRC_LEN;
	if ((flags & ISODEP_CARD_F_CRC) != 0U) {
		b[n - 1U] ^= 0xFFU;
	}

	memset(tx, 0, sizeof(*tx));
	memcpy(tx->bytes, b, n);
	tx->len = n;
	if ((flags & ISODEP_CARD_F_SHORT) != 0U) {
		tx->len = MIN(f->cut_bytes, n);
		tx->bits = tx->len < n ? MIN(f->cut_bits, 7U) : 0U;
	}
	tx->bad_parity = (flags & ISODEP_CARD_F_PARITY) != 0U;
	tx->delay_fc = grid(rx->data, rx->bits, rx->parity_ok, delay_min);
	if ((flags & ISODEP_CARD_F_LATE) != 0U) {
		tx->delay_fc += f->late_fc;
	}
	if ((flags & ISODEP_CARD_F_EARLY) != 0U) {
		tx->delay_fc -= MIN(f->early_fc, tx->delay_fc);
	}
	if ((flags & ISODEP_CARD_F_LEAVE) != 0U) {
		isodep_card_reset(card);
		return ISODEP_CARD_LEAVE;
	}
	if ((flags & ISODEP_CARD_F_SILENT) != 0U) {
		return ISODEP_CARD_QUIET;
	}
	log_frame(card, true, (flags & ~(ISODEP_CARD_F_LATE | ISODEP_CARD_F_WTX)) == 0U, tx->bytes,
		  tx->len);
	card->stats.answers++;

	return ISODEP_CARD_ANSWER;
}

static uint8_t wtxm_at(const struct isodep_card *card, uint8_t index)
{
	const struct isodep_card_config *cfg = card->cfg;

	if (cfg->wtxm_len == 0U) {
		return 1;
	}

	return cfg->wtxm[MIN(index, cfg->wtxm_len - 1U)];
}

/* An S(WTX) request. Digital 2.3 Tables 77 and 79, Req 16.2.2.4. */
static enum isodep_card_result emit_wtx(struct isodep_card *card, uint8_t wtxm, uint32_t flags,
					const struct rx_frame *rx, struct isodep_card_tx *tx)
{
	uint8_t blk[2] = {ISODEP_CARD_WTX,
			  (uint8_t)((card->cfg->wtx_power << 6) | (wtxm & ISODEP_CARD_WTXM_MASK))};

	card->wtx_wait = true;
	card->wtx_m = wtxm & ISODEP_CARD_WTXM_MASK;
	card->stats.wtx_requests++;

	return emit(card, blk, sizeof(blk), flags, card->cfg->delay_fc, rx, tx);
}

static void keep_last(struct isodep_card *card, const uint8_t *blk, uint16_t len, bool is_i,
		      bool i_chain)
{
	memcpy(card->last, blk, len);
	card->last_len = len;
	card->last_is_i = is_i;
	card->last_i_chain = is_i && i_chain;
}

/*
 * A new block of the card (not a retransmission): it may be replaced by
 * @p wtx S(WTX) requests first (Req 16.2.5.7), or by one a fault asks for.
 */
static enum isodep_card_result send(struct isodep_card *card, const uint8_t *blk, uint16_t len,
				    bool is_i, bool i_chain, uint8_t wtx, const struct rx_frame *rx,
				    struct isodep_card_tx *tx)
{
	uint32_t flags = fault_take(card, ISODEP_CARD_ON_BLOCK);

	if ((flags & ISODEP_CARD_F_WTX) != 0U || wtx > 0U) {
		memcpy(card->pending, blk, len);
		card->pending_len = len;
		card->pending_is_i = is_i;
		card->pending_i_chain = i_chain;
		card->wtx_index = 0;
		if ((flags & ISODEP_CARD_F_WTX) != 0U) {
			card->wtx_left = 0;
			return emit_wtx(card, card->fault[card->fault_param].wtxm,
					flags & ~ISODEP_CARD_F_WTX, rx, tx);
		}
		card->wtx_left = wtx - 1U;
		return emit_wtx(card, wtxm_at(card, 0), flags, rx, tx);
	}
	keep_last(card, blk, len, is_i, i_chain);

	return emit(card, blk, len, flags, card->cfg->delay_fc, rx, tx);
}

/* The next I-block of the answer. Digital 2.3 Reqs 16.2.3.1, 16.2.3.3, 16.2.5.8. */
static enum isodep_card_result send_answer(struct isodep_card *card, uint8_t wtx,
					   const struct rx_frame *rx, struct isodep_card_tx *tx)
{
	uint8_t blk[ISODEP_CARD_FRAME_MAX];
	size_t chunk = card->cfg->chunk != 0U ? card->cfg->chunk : INF_FOR(card->fsd);
	size_t piece;
	bool chain;

	chunk = MIN(chunk, INF_FOR(ISODEP_CARD_FRAME_MAX));
	if (card->cfg->empty_first_chain && !card->empty_sent && card->ans_off == 0U &&
	    card->ans_len > chunk) {
		card->empty_sent = true;
		piece = 0;
		chain = true;
	} else {
		piece = MIN(chunk, card->ans_len - card->ans_off);
		chain = card->ans_off + piece < card->ans_len;
	}
	blk[0] = ISODEP_CARD_PCB_I | ISODEP_CARD_PCB_B2 | (chain ? ISODEP_CARD_PCB_CHAIN : 0U) |
		 card->c;
	memcpy(&blk[1], &card->ans[card->ans_off], piece);
	card->ans_off += piece;
	card->sending = chain;

	return send(card, blk, (uint16_t)(1U + piece), true, chain, wtx, rx, tx);
}

/*
 * The Fixed Values of a reader PCB, and its kind: I b6 0 and b2 1; R b6 1, b3
 * 0 and b2 1; S b3 0, b2 1 and b1 0; 01b Not Allowed. Digital 2.3 Tables 74
 * to 77; a difference is a Syntax Error (Reqs 1.9.3.4, 1.9.3.6).
 */
static bool fixed_ok(uint8_t pcb)
{
	switch (pcb & ISODEP_CARD_PCB_TYPE) {
	case ISODEP_CARD_PCB_I:
		return (pcb & ISODEP_CARD_PCB_B6) == 0U && (pcb & ISODEP_CARD_PCB_B2) != 0U;
	case ISODEP_CARD_PCB_R:
		return (pcb & ISODEP_CARD_PCB_B6) != 0U && (pcb & ISODEP_CARD_PCB_NAD) == 0U &&
		       (pcb & ISODEP_CARD_PCB_B2) != 0U;
	case ISODEP_CARD_PCB_S:
		return (pcb & ISODEP_CARD_PCB_NAD) == 0U && (pcb & ISODEP_CARD_PCB_B2) != 0U &&
		       (pcb & ISODEP_CARD_PCB_BN) == 0U;
	default:
		return false;
	}
}

static size_t echo(const uint8_t *cmd, size_t len, uint8_t *ans, size_t cap)
{
	size_t n = MIN(len, cap);

	memcpy(ans, cmd, n);

	return n;
}

/* An I-block from the reader. Digital 2.3 Reqs 16.2.3.1 to 16.2.3.5, 16.2.4.4, 16.2.5.8. */
static enum isodep_card_result on_i(struct isodep_card *card, const uint8_t *d, size_t n,
				    const struct rx_frame *rx, struct isodep_card_tx *tx)
{
	const struct isodep_card_config *cfg = card->cfg;
	bool ch = (d[0] & ISODEP_CARD_PCB_CHAIN) != 0U;
	uint8_t b = d[0] & ISODEP_CARD_PCB_BN;
	size_t inf_len = n - BLOCK_MIN;

	card->stats.i_blocks++;
	if (card->sending) {
		card->stats.proto_errors++;
		return ISODEP_CARD_QUIET;
	}
	if (cfg->check_bn && b == card->c) {
		card->stats.bn_noncompliant++;
		return ISODEP_CARD_QUIET;
	}
	if (!ch && card->in_chain && inf_len == 0U) {
		card->stats.empty_last++;
		if (cfg->empty_last_pe) {
			card->stats.proto_errors++;
			return ISODEP_CARD_QUIET;
		}
	}
	if (ch && n != card->fsc) {
		card->stats.chain_len_bad++;
	}
	card->c ^= 1U;
	if (!card->in_chain) {
		card->cmd_len = 0;
	}
	if (card->cmd_len + inf_len > ISODEP_CARD_MSG_MAX) {
		card->stats.cmd_overflow++;
		inf_len = ISODEP_CARD_MSG_MAX - card->cmd_len;
	}
	memcpy(&card->cmd[card->cmd_len], &d[1], inf_len);
	card->cmd_len += inf_len;

	if (ch) {
		uint8_t ack =
			ISODEP_CARD_PCB_R | ISODEP_CARD_PCB_R_B6 | ISODEP_CARD_PCB_B2 | card->c;

		card->in_chain = true;
		return send(card, &ack, 1, false, false, cfg->wtx_rack, rx, tx);
	}
	card->in_chain = false;
	card->stats.commands++;
	card->ans_len = cfg->app != NULL
				? cfg->app(cfg->app_ctx, card->cmd, card->cmd_len, card->ans,
					   sizeof(card->ans))
				: echo(card->cmd, card->cmd_len, card->ans, sizeof(card->ans));
	card->ans_len = MIN(card->ans_len, sizeof(card->ans));
	card->ans_off = 0;
	card->empty_sent = false;

	return send_answer(card, cfg->wtx_answer, rx, tx);
}

/*
 * The last block again (Digital 2.3 Req 16.2.5.9); with @c wtx_resend after
 * S(WTX) requests, against Req 16.2.5.7 on purpose.
 */
static enum isodep_card_result resend(struct isodep_card *card, const struct rx_frame *rx,
				      struct isodep_card_tx *tx)
{
	card->stats.retransmits++;
	if (card->cfg->wtx_resend > 0U) {
		uint8_t blk[ISODEP_CARD_FRAME_MAX];
		uint16_t len = card->last_len;

		memcpy(blk, card->last, len);
		return send(card, blk, len, card->last_is_i, card->last_i_chain,
			    card->cfg->wtx_resend, rx, tx);
	}

	return emit(card, card->last, card->last_len, fault_take(card, ISODEP_CARD_ON_BLOCK),
		    card->cfg->delay_fc, rx, tx);
}

/* An R-block from the reader. Digital 2.3 Reqs 16.2.4.5, 16.2.5.9 to 16.2.5.11. */
static enum isodep_card_result on_r(struct isodep_card *card, uint8_t pcb,
				    const struct rx_frame *rx, struct isodep_card_tx *tx)
{
	bool nak = (pcb & ISODEP_CARD_PCB_NAK) != 0U;
	uint8_t b = pcb & ISODEP_CARD_PCB_BN;

	if (nak) {
		card->stats.r_nak++;
	} else {
		card->stats.r_ack++;
	}
	if (b == card->c) {
		if (card->last_len == 0U) {
			card->stats.proto_errors++;
			return ISODEP_CARD_QUIET;
		}
		return resend(card, rx, tx);
	}
	if (nak) {
		uint8_t ack =
			ISODEP_CARD_PCB_R | ISODEP_CARD_PCB_R_B6 | ISODEP_CARD_PCB_B2 | card->c;

		return emit(card, &ack, 1, fault_take(card, ISODEP_CARD_ON_BLOCK),
			    card->cfg->delay_fc, rx, tx);
	}
	if (!card->sending || !card->last_is_i || !card->last_i_chain) {
		card->stats.proto_errors++;
		return ISODEP_CARD_QUIET;
	}
	card->c ^= 1U;

	return send_answer(card, card->cfg->wtx_next, rx, tx);
}

/*
 * After an S(WTX) request: its response, or an R-block. An R-block with the
 * card's number gets the request again (Req 16.2.5.9: the last block, not
 * acknowledged; Req 16.2.6.5), or with @c wtx_rblock_next the block the
 * request stood for.
 */
static enum isodep_card_result on_wtx_wait(struct isodep_card *card, const uint8_t *d, size_t n,
					   const struct rx_frame *rx, struct isodep_card_tx *tx)
{
	const struct isodep_card_config *cfg = card->cfg;
	uint8_t type = d[0] & ISODEP_CARD_PCB_TYPE;
	uint32_t delay = cfg->wtx_delay_fc != 0U ? cfg->wtx_delay_fc : cfg->delay_fc;

	if (type == ISODEP_CARD_PCB_S &&
	    (d[0] & ISODEP_CARD_PCB_S_KIND) == ISODEP_CARD_PCB_S_KIND && n == BLOCK_MIN + 1U) {
		card->stats.wtx_responses++;
		/* Reqs 16.2.2.7 and 16.2.2.13: power bits 00b, the same WTXM. */
		if ((d[1] & ~ISODEP_CARD_WTXM_MASK) != 0U ||
		    (d[1] & ISODEP_CARD_WTXM_MASK) != card->wtx_m) {
			card->stats.proto_errors++;
			return ISODEP_CARD_QUIET;
		}
		card->wtx_wait = false;
		if (card->wtx_left > 0U) {
			card->wtx_left--;
			card->wtx_index++;
			return emit_wtx(card, wtxm_at(card, card->wtx_index),
					fault_take(card, ISODEP_CARD_ON_BLOCK), rx, tx);
		}
		keep_last(card, card->pending, card->pending_len, card->pending_is_i,
			  card->pending_i_chain);
		return emit(card, card->pending, card->pending_len,
			    fault_take(card, ISODEP_CARD_ON_BLOCK), delay, rx, tx);
	}
	if (type == ISODEP_CARD_PCB_R && (d[0] & ISODEP_CARD_PCB_R_B6) != 0U && n == BLOCK_MIN &&
	    (d[0] & ISODEP_CARD_PCB_BN) == card->c) {
		if ((d[0] & ISODEP_CARD_PCB_NAK) != 0U) {
			card->stats.r_nak++;
		} else {
			card->stats.r_ack++;
		}
		if (!cfg->wtx_rblock_next) {
			uint8_t req[2] = {ISODEP_CARD_WTX,
					  (uint8_t)((cfg->wtx_power << 6) | card->wtx_m)};

			card->stats.retransmits++;
			return emit(card, req, sizeof(req), fault_take(card, ISODEP_CARD_ON_BLOCK),
				    cfg->delay_fc, rx, tx);
		}
		card->wtx_wait = false;
		card->wtx_left = 0;
		keep_last(card, card->pending, card->pending_len, card->pending_is_i,
			  card->pending_i_chain);
		return emit(card, card->pending, card->pending_len,
			    fault_take(card, ISODEP_CARD_ON_BLOCK), cfg->delay_fc, rx, tx);
	}
	if (type == ISODEP_CARD_PCB_R && (d[0] & ISODEP_CARD_PCB_R_B6) != 0U && n == BLOCK_MIN &&
	    (d[0] & ISODEP_CARD_PCB_NAK) != 0U && !cfg->wtx_wait_nak_quiet) {
		/* Req 16.2.5.10: R(ACK) with the card's number; the S(WTX) stays pending. */
		uint8_t ack =
			ISODEP_CARD_PCB_R | ISODEP_CARD_PCB_R_B6 | ISODEP_CARD_PCB_B2 | card->c;

		card->stats.r_nak++;
		return emit(card, &ack, 1, fault_take(card, ISODEP_CARD_ON_BLOCK), cfg->delay_fc,
			    rx, tx);
	}
	card->stats.proto_errors++;

	return ISODEP_CARD_QUIET;
}

/* S(DESELECT): the response, then SLEEP_A. Digital 2.3 Req 16.2.7.2; Activity 2.3 Req 6.10.1.2. */
static enum isodep_card_result on_deselect(struct isodep_card *card, const struct rx_frame *rx,
					   struct isodep_card_tx *tx)
{
	const uint8_t blk = ISODEP_CARD_DESELECT;
	enum isodep_card_result r;

	card->stats.deselects++;
	isodep_card_reset(card);
	r = emit(card, &blk, 1, fault_take(card, ISODEP_CARD_ON_DESELECT),
		 card->cfg->deselect_delay_fc, rx, tx);

	return r == ISODEP_CARD_ANSWER  ? ISODEP_CARD_ANSWER_SLEEP
	       : r == ISODEP_CARD_QUIET ? ISODEP_CARD_QUIET_SLEEP
					: r;
}

/* The ATS bytes, TL first. Digital 2.3 Tables 58 to 63. */
static uint16_t ats_bytes(const struct isodep_card_ats *a, uint8_t *b)
{
	uint16_t n = 1;

	if (a->use_raw) {
		memcpy(b, a->raw, a->raw_len);
		return a->raw_len;
	}
	if (a->t0) {
		b[n++] = (a->fsci & 0x0FU) | (a->ta ? ISODEP_CARD_T0_TA : 0U) |
			 (a->tb ? ISODEP_CARD_T0_TB : 0U) | (a->tc ? ISODEP_CARD_T0_TC : 0U) |
			 (a->t0_b8 ? BIT(7) : 0U);
		if (a->ta) {
			b[n++] = a->ta1;
		}
		if (a->tb) {
			b[n++] = (uint8_t)((a->fwi << 4) | (a->sfgi & 0x0FU));
		}
		if (a->tc) {
			b[n++] = a->tc1;
		}
		memcpy(&b[n], a->hist, MIN(a->hist_len, ISODEP_CARD_HIST_MAX));
		n += MIN(a->hist_len, ISODEP_CARD_HIST_MAX);
	}
	b[0] = (uint8_t)(n + a->tl_delta);

	return n;
}

/* A Valid RATS in ACTIVE_A: the ATS. Digital 2.3 sections 14.6.1, 14.6.2; Activity Req 5.6.1.3. */
static enum isodep_card_result on_rats(struct isodep_card *card, const uint8_t *d,
				       const struct rx_frame *rx, struct isodep_card_tx *tx)
{
	const struct isodep_card_ats *a = &card->cfg->ats;
	uint8_t b[ISODEP_CARD_FRAME_MAX];
	uint16_t n = ats_bytes(a, b);
	uint8_t fsci = FSCI_DEFAULT;

	if (n >= 2U && (!a->use_raw || a->raw_len >= 2U)) {
		fsci = b[1] & 0x0FU;
	}
	card->stats.rats++;
	card->stats.fsdi = d[1] >> 4;
	card->stats.did = d[1] & 0x0FU;
	card->active = true;
	card->c = 1U;
	card->fsd = size_of(d[1] >> 4);
	card->fsc = size_of(fsci);
	card->in_chain = false;
	card->sending = false;
	card->wtx_wait = false;
	card->last_len = 0;

	return emit(card, b, n, fault_take(card, ISODEP_CARD_ON_ATS), card->cfg->ats_delay_fc, rx,
		    tx);
}

enum isodep_card_result isodep_card_frame(struct isodep_card *card, const uint8_t *data,
					  uint16_t bits, bool parity_ok, struct isodep_card_tx *tx)
{
	const struct rx_frame rx = {.data = data, .bits = bits, .parity_ok = parity_ok};
	size_t n = bits / 8U;
	uint8_t pcb;
	uint8_t type;

	if (bits == 0U) {
		return card->active ? ISODEP_CARD_QUIET : ISODEP_CARD_PASS;
	}
	if (!card->active) {
		if (bits == RATS_BITS && parity_ok && crc_ok(data, n) &&
		    data[0] == ISODEP_CARD_RATS && (data[1] & 0x0FU) != DID_RFU) {
			log_frame(card, false, true, data, (uint16_t)n);
			return on_rats(card, data, &rx, tx);
		}
		return ISODEP_CARD_PASS;
	}

	log_frame(card, false, (bits % 8U) == 0U && parity_ok && crc_ok(data, n), data,
		  (uint16_t)n);
	card->stats.longest_rx = MAX(card->stats.longest_rx, (uint16_t)n);
	/* Transmission Errors: no answer, still receiving. Digital 2.3 Reqs 16.2.6.1, 16.2.6.2. */
	if ((bits % 8U) != 0U || !parity_ok || n < BLOCK_MIN || !crc_ok(data, n)) {
		card->stats.tx_errors++;
		return ISODEP_CARD_QUIET;
	}
	if (n > card->fsc) {
		card->stats.fsc_over++;
		if (!card->cfg->no_fsc_check) {
			card->stats.proto_errors++;
			return ISODEP_CARD_QUIET;
		}
	}
	pcb = data[0];
	type = pcb & ISODEP_CARD_PCB_TYPE;
	if ((fault_take(card, type == ISODEP_CARD_PCB_I ? ISODEP_CARD_ON_RX | ISODEP_CARD_ON_RX_I
							: ISODEP_CARD_ON_RX) &
	     ISODEP_CARD_F_DEAF) != 0U) {
		/* Lost on the way: the card did not receive it. */
		card->log[(card->log_count - 1U) % ISODEP_CARD_LOG_DEPTH].ok = false;
		card->stats.deaf++;
		return ISODEP_CARD_QUIET;
	}
	if ((pcb & (ISODEP_CARD_PCB_DID | ISODEP_CARD_PCB_NAD)) != 0U) {
		card->stats.did_nad++;
		card->stats.proto_errors++;
		return ISODEP_CARD_QUIET;
	}
	if (!fixed_ok(pcb)) {
		card->stats.proto_errors++;
		return ISODEP_CARD_QUIET;
	}
	if (type == ISODEP_CARD_PCB_S && (pcb & ISODEP_CARD_PCB_S_KIND) == 0U && n == BLOCK_MIN) {
		return on_deselect(card, &rx, tx);
	}
	if (card->wtx_wait) {
		return on_wtx_wait(card, data, n, &rx, tx);
	}
	if (type == ISODEP_CARD_PCB_I && (pcb & ISODEP_CARD_PCB_B2) != 0U) {
		return on_i(card, data, n, &rx, tx);
	}
	if (type == ISODEP_CARD_PCB_R && (pcb & ISODEP_CARD_PCB_R_B6) != 0U && n == BLOCK_MIN) {
		return on_r(card, pcb, &rx, tx);
	}
	if (type == ISODEP_CARD_PCB_S && (pcb & ISODEP_CARD_PCB_S_KIND) == ISODEP_CARD_PCB_S_KIND) {
		card->stats.wtx_responses++;
	}
	card->stats.proto_errors++;

	return ISODEP_CARD_QUIET;
}
