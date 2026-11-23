/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 4.1 and 6.1 to 6.7 and 6.10;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.2 to 6.10, 12.3, 12.4 and 12.6;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK);
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5 and Appendix D
 */

#include <string.h>

#include <zephyr/sys/util.h>

#include "nfca_card.h"

/* SENS_REQ and ALL_REQ, 7-bit short frames. Digital 2.3 Tables 8 and 7. */
#define SENS_REQ       0x26U
#define ALL_REQ        0x52U
#define SHORT_REQ_BITS 7U

/* SEL_CMD of cascade levels 1 to 3. Digital 2.3 Table 13. */
#define SEL_CMD_CL1 0x93U
#define SEL_CMD_CL2 0x95U
#define SEL_CMD_CL3 0x97U

/* SEL_REQ: SEL_CMD, 70h, 4 bytes of NFCID1 CLn, BCC, then CRC_A. Digital 2.3 Table 18. */
#define SEL_REQ_PAR   0x70U
#define SEL_REQ_BYTES 7U

/*
 * SEL_PAR: bytes in b8 to b5, bits in b4 to b1, SEL_CMD and SEL_PAR counted.
 * An SDD_REQ has 16 to 48 data bits, SEL_PAR 20h to 60h. Digital 2.3 Tables 14
 * and 15, Req 6.3.4.2; a byte count of 6 with a bit count other than 0 a
 * listener MAY take as a Syntax Error (Req 6.7.1.6), and this one does.
 */
#define SDD_HDR_BITS 16U
#define SDD_MAX_BITS 48U

/* NFCID1 CLn and BCC: 5 bytes, 40 bits. Digital 2.3 Table 16. */
#define CLN_LEN      4U
#define SDD_RES_LEN  5U
#define SDD_RES_BITS 40U

/* Cascade tag. Digital 2.3 Req 6.7.2.9. */
#define CT 0x88U

/* SEL_RES b3: NFCID1 not complete. Digital 2.3 Table 20. */
#define SEL_RES_CASCADE  BIT(2)
/* SEL_RES b7 b6. Digital 2.3 Table 20. */
#define SEL_RES_PLATFORM GENMASK(6, 5)

/* nfcid1_0 of a dynamically generated NFCID1. Digital 2.3 Table 17. */
#define NFCID1_RANDOM 0x08U

/* SLP_REQ: 50h 00h, then CRC_A. Digital 2.3 Table 21. */
#define SLP_REQ_0 0x50U
#define SLP_REQ_1 0x00U

/* Type 2 commands: READ, WRITE, SECTOR SELECT packets 1 and 2. T2TOP 1.1 Tables 3, 4, 5. */
#define T2T_READ      0x30U
#define T2T_WRITE     0xA2U
#define T2T_SS        0xC2U
#define T2T_SS_2      0xFFU
#define T2T_SS2_LEN   4U
/* Packet 2 bytes 2 to 4, RFU, set to 00h. T2TOP 1.1 RQ_T2T_CSE_017. */
#define T2T_SS2_RFU   0x00U
#define T2T_READ_DATA 16U
#define T2T_BLOCK     4U

/* SecNo FFh is RFU; a sector is 1 KiB, 256 blocks. T2TOP 1.1 RQ_T2T_CSE_017, _018. */
#define T2T_SECTOR_RFU    0xFFU
#define T2T_SECTOR_BYTES  1024U
#define T2T_SECTOR_BLOCKS 256U

/*
 * ACK Ah and NACK 0h (Digital 1.0 Tables 55 and 53; see nfca_card.h for why that
 * version), four data bits (Digital 2.3 Reqs 12.3.1.1, 12.4.1.1).
 */
#define T2T_ACK      0xAU
#define T2T_NACK     0x0U
#define T2T_ACK_BITS 4U

/* CRC_A: preset 6363h, no final inversion (Digital 2.3 Req 6.4.1.3); see nfca_card.h. */
#define CRC_A_PRESET 0x6363U
#define CRC_A_POLY_R 0x8408U
#define CRC_A_LEN    2U

/* Commands as the listener tells them apart. */
enum cmd {
	CMD_OTHER,
	CMD_SENS_REQ,
	CMD_ALL_REQ,
	CMD_SDD_REQ,
	CMD_SEL_REQ,
	CMD_SLP_REQ,
	CMD_READ,
	CMD_WRITE,
	CMD_SS1,
	CMD_SS2,
};

struct parsed {
	enum cmd cmd;
	/* Cascade level of SDD_REQ and SEL_REQ. */
	uint8_t level;
	/* SDD_REQ: NFCID1 CLn bits sent. */
	uint8_t sdd_bits;
	/* Payload without CRC_A, for SEL_REQ and the Type 2 commands. */
	const uint8_t *payload;
};

/* An answer before it is put on air. */
struct answer {
	uint8_t bytes[T2T_READ_DATA + NFCA_CARD_EXTRA_MAX + CRC_A_LEN];
	/* Bits sent: from bit @c first to bit @c end - 1 of @c bytes. */
	uint16_t first;
	uint16_t end;
	/* A short frame: no parity bit. */
	bool short_frame;
	bool crc;
	uint8_t kind;
	uint8_t level;
	uint32_t delay_fc;
};

uint16_t nfca_card_crc_a(const uint8_t *data, size_t len)
{
	uint16_t crc = CRC_A_PRESET;

	for (size_t i = 0; i < len; i++) {
		crc ^= data[i];
		for (unsigned int b = 0; b < 8; b++) {
			crc = (crc & 1U) != 0 ? (crc >> 1) ^ CRC_A_POLY_R : crc >> 1;
		}
	}

	return crc;
}

static bool bit_of(const uint8_t *buf, unsigned int i)
{
	return (buf[i / 8] & BIT(i % 8)) != 0;
}

/* The parity bit that makes the count of 1s in b1 to b8 and P odd. Digital 2.3 Req 6.3.3.1. */
static bool parity_bit(uint8_t byte)
{
	return (POPCOUNT(byte) & 1) == 0;
}

static bool crc_ok(const uint8_t *data, size_t len)
{
	uint16_t crc;

	if (len < CRC_A_LEN) {
		return false;
	}
	crc = nfca_card_crc_a(data, len - CRC_A_LEN);

	return data[len - 2] == (crc & 0xFF) && data[len - 1] == (crc >> 8);
}

static uint8_t levels(const struct nfca_card *card)
{
	return card->cfg->nfcid1_len == 4 ? 1 : (card->cfg->nfcid1_len == 7 ? 2 : 3);
}

/* NFCID1 CLn and its BCC. Digital 2.3 Tables 16 and 19, Req 6.7.2.11. */
static void cln_of(const struct nfca_card *card, uint8_t level, uint8_t out[SDD_RES_LEN])
{
	const uint8_t *id = card->nfcid1;
	size_t at = 3U * (level - 1U);

	if (level < levels(card)) {
		out[0] = CT;
		memcpy(&out[1], &id[at], 3);
	} else {
		memcpy(out, &id[at], CLN_LEN);
	}
	out[4] = out[0] ^ out[1] ^ out[2] ^ out[3];
}

static uint32_t rng_next(struct nfca_card *card)
{
	uint32_t x = card->rng;

	/* xorshift32, any generator would do. */
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	card->rng = x;

	return x;
}

/* NO_REMOTE_FIELD to IDLE: a dynamic NFCID1 is made anew. Digital 2.3 Req 6.7.2.3. */
static void power_up(struct nfca_card *card)
{
	card->state = NFCA_CARD_IDLE;
	card->starred = false;
	card->sector = 0;
	card->sector_select_pending = false;
	card->stats.powered++;
	if (card->cfg->random_nfcid1) {
		uint8_t old[3];

		memcpy(old, &card->nfcid1[1], 3);
		do {
			uint32_t r = rng_next(card);

			card->nfcid1[0] = NFCID1_RANDOM;
			card->nfcid1[1] = r & 0xFF;
			card->nfcid1[2] = (r >> 8) & 0xFF;
			card->nfcid1[3] = (r >> 16) & 0xFF;
		} while (memcmp(old, &card->nfcid1[1], 3) == 0);
	}
}

static void power_sync(struct nfca_card *card)
{
	bool powered = card->field && card->present && !card->missing;

	if (!powered) {
		card->state = NFCA_CARD_OFF;
	} else if (card->state == NFCA_CARD_OFF) {
		power_up(card);
	}
}

void nfca_card_init(struct nfca_card *card, const struct nfca_card_config *cfg)
{
	memset(card, 0, sizeof(*card));
	card->cfg = cfg;
	card->present = true;
	card->rng = cfg->seed != 0 ? cfg->seed : 0x2545F491U;
	if (cfg->random_nfcid1) {
		card->nfcid1[0] = NFCID1_RANDOM;
	} else {
		memcpy(card->nfcid1, cfg->nfcid1, cfg->nfcid1_len);
	}
}

void nfca_card_field(struct nfca_card *card, bool on)
{
	if (on && !card->field) {
		card->stats.field_ons++;
		if (card->miss_after > 0U) {
			card->miss_after--;
		} else if (card->miss_count > 0U) {
			card->miss_count--;
			card->missing = true;
			card->stats.missed++;
		}
	} else if (!on) {
		card->missing = false;
	}
	card->field = on;
	power_sync(card);
}

void nfca_card_miss_fields(struct nfca_card *card, uint32_t after, uint32_t count)
{
	card->miss_after = after;
	card->miss_count = count;
}

void nfca_card_ignore_slp_req(struct nfca_card *card, uint32_t count)
{
	card->slp_ignore = count;
}

void nfca_card_set_present(struct nfca_card *card, bool present)
{
	card->present = present;
	power_sync(card);
}

void nfca_card_set_fault(struct nfca_card *card, const struct nfca_card_fault *fault)
{
	card->fault = *fault;
}

enum nfca_card_state nfca_card_state(const struct nfca_card *card)
{
	return card->state;
}

bool nfca_card_starred(const struct nfca_card *card)
{
	return card->starred;
}

uint8_t nfca_card_nfcid1(const struct nfca_card *card, uint8_t *buf)
{
	memcpy(buf, card->nfcid1, card->cfg->nfcid1_len);

	return card->cfg->nfcid1_len;
}

const struct nfca_card_stats *nfca_card_stats(const struct nfca_card *card)
{
	return &card->stats;
}

static uint8_t sel_cmd_level(uint8_t sel_cmd)
{
	switch (sel_cmd) {
	case SEL_CMD_CL1:
		return 1;
	case SEL_CMD_CL2:
		return 2;
	case SEL_CMD_CL3:
		return 3;
	default:
		return 0;
	}
}

/*
 * What the frame is, as far as its form goes. A frame with a parity error or
 * a wrong CRC_A where one is due is CMD_OTHER (Transmission Error, Digital 2.3
 * Req 6.4.1.4); so is a SEL_CMD outside Table 13 or a SEL_PAR outside 20h to
 * 60h or not matching the frame's length (Syntax Error, Reqs 6.7.1.4,
 * 6.7.1.6, 6.3.4.2).
 */
static void parse(const struct nfca_card *card, const struct nfca_card_rx *rx, struct parsed *p)
{
	const uint8_t *d = rx->data;
	size_t bytes = rx->bits / 8U;
	uint8_t level;

	memset(p, 0, sizeof(*p));
	if (rx->bits < 8) {
		if (rx->bits == SHORT_REQ_BITS && (d[0] & BIT_MASK(7)) == SENS_REQ) {
			p->cmd = CMD_SENS_REQ;
		} else if (rx->bits == SHORT_REQ_BITS && (d[0] & BIT_MASK(7)) == ALL_REQ) {
			p->cmd = CMD_ALL_REQ;
		}
		return;
	}
	if (!rx->parity_ok) {
		return;
	}

	level = sel_cmd_level(d[0]);
	if (level != 0 && rx->bits >= SDD_HDR_BITS) {
		unsigned int sdd_bits = (d[1] >> 4) * 8U + (d[1] & 0x0FU);

		if (rx->bits == (SEL_REQ_BYTES + CRC_A_LEN) * 8U && d[1] == SEL_REQ_PAR) {
			if (crc_ok(d, SEL_REQ_BYTES + CRC_A_LEN)) {
				p->cmd = CMD_SEL_REQ;
				p->level = level;
				p->payload = d;
			}
			return;
		}
		if ((d[1] >> 4) >= 2 && (d[1] & 0x0FU) <= 7 && sdd_bits <= SDD_MAX_BITS &&
		    sdd_bits == rx->bits) {
			p->cmd = CMD_SDD_REQ;
			p->level = level;
			p->sdd_bits = sdd_bits - SDD_HDR_BITS;
		}
		return;
	}

	if ((rx->bits % 8U) != 0 || bytes < 1 + CRC_A_LEN || !crc_ok(d, bytes)) {
		return;
	}
	p->payload = d;
	bytes -= CRC_A_LEN;
	/* INFERRED: a 4-byte frame with RFU bytes not 00h is no Valid packet 2: CMD_OTHER. */
	if (card->sector_select_pending && bytes == T2T_SS2_LEN && d[1] == T2T_SS2_RFU &&
	    d[2] == T2T_SS2_RFU && d[3] == T2T_SS2_RFU) {
		p->cmd = CMD_SS2;
	} else if (bytes == 2 && d[0] == SLP_REQ_0 && d[1] == SLP_REQ_1) {
		p->cmd = CMD_SLP_REQ;
	} else if (bytes == 2 && d[0] == T2T_READ) {
		p->cmd = CMD_READ;
	} else if (bytes == 2 && d[0] == T2T_SS && d[1] == T2T_SS_2) {
		p->cmd = CMD_SS1;
	} else if (bytes == 2 + T2T_BLOCK && d[0] == T2T_WRITE) {
		p->cmd = CMD_WRITE;
	}
}

/*
 * FDT_A,LISTEN: n bd and 84/fc after a last bit 1, 20/fc after a 0, the last
 * bit being the one on air before EoF (Digital 2.3 Table 22, Figure 8): the
 * odd parity bit of the last byte when the frame ends on a whole byte with
 * parity (Req 6.3.3.1), else the last data bit.
 */
static uint32_t fdt(const struct nfca_card_rx *rx, unsigned int n)
{
	bool last = bit_of(rx->data, rx->bits - 1U);

	if (rx->bits >= 8 && (rx->bits % 8U) == 0 && rx->parity_ok) {
		last = parity_bit(rx->data[rx->bits / 8U - 1U]);
	}

	return n * NFCA_CARD_BD_FC + (last ? NFCA_CARD_FDT_ADD_1_FC : NFCA_CARD_FDT_ADD_0_FC);
}

/* The first grid point, n >= 9, not before cfg->t2t_delay_fc. Digital 2.3 Reqs 6.10.1.2, 6.10.1.4.
 */
static uint32_t t2t_fdt(const struct nfca_card *card, const struct nfca_card_rx *rx)
{
	unsigned int n = NFCA_CARD_FDT_N_MIN;

	while (fdt(rx, n) < card->cfg->t2t_delay_fc) {
		n++;
	}

	return fdt(rx, n);
}

static void answer_bytes(struct answer *a, const uint8_t *bytes, size_t len, bool crc)
{
	memcpy(a->bytes, bytes, len);
	if (crc) {
		uint16_t c = nfca_card_crc_a(bytes, len);

		a->bytes[len] = c & 0xFF;
		a->bytes[len + 1] = c >> 8;
		len += CRC_A_LEN;
	}
	a->first = 0;
	a->end = len * 8U;
	a->crc = crc;
}

static void answer_ack(struct answer *a, uint8_t code)
{
	a->bytes[0] = code;
	a->first = 0;
	a->end = T2T_ACK_BITS;
	a->short_frame = true;
}

/* A fault was applied: keep it for @c repeat more answers, else drop it. */
static void fault_used(struct nfca_card *card)
{
	if (card->fault.repeat > 0) {
		card->fault.repeat--;
	} else {
		card->fault.flags = 0;
	}
}

/* Applies the armed fault if it matches; returns true if the answer is to be dropped. */
static bool fault_take(struct nfca_card *card, struct answer *a, uint32_t *flags)
{
	struct nfca_card_fault *f = &card->fault;

	*flags = 0;
	if (f->flags == 0 || (f->on & a->kind) == 0 || (f->level != 0 && f->level != a->level)) {
		return false;
	}
	if (f->skip > 0) {
		f->skip--;
		return false;
	}
	*flags = f->flags;
	if ((f->flags & NFCA_CARD_FAULT_BCC) != 0 && a->kind == NFCA_CARD_ON_SDD_RES) {
		a->bytes[SDD_RES_LEN - 1] ^= 0xFF;
	}
	if ((f->flags & NFCA_CARD_FAULT_CASCADE) != 0 && a->kind == NFCA_CARD_ON_SEL_RES) {
		uint8_t res = a->bytes[0] ^ SEL_RES_CASCADE;

		answer_bytes(a, &res, 1, true);
	}
	if ((f->flags & NFCA_CARD_FAULT_SEL_XOR) != 0 && a->kind == NFCA_CARD_ON_SEL_RES) {
		uint8_t res = a->bytes[0] ^ f->sel_xor;

		answer_bytes(a, &res, 1, true);
	}
	if ((f->flags & NFCA_CARD_FAULT_EXTRA) != 0 && !a->short_frame) {
		uint8_t buf[sizeof(a->bytes)];
		size_t len = a->end / 8U - (a->crc ? CRC_A_LEN : 0);
		size_t extra = MIN(f->extra_bytes, NFCA_CARD_EXTRA_MAX);
		uint16_t first = a->first;

		memcpy(buf, a->bytes, len);
		memset(&buf[len], 0x5A, extra);
		answer_bytes(a, buf, len + extra, a->crc);
		/* An SDD_RES still starts after the bits the poller sent. */
		a->first = first;
	}
	if ((f->flags & NFCA_CARD_FAULT_CRC) != 0 && a->crc) {
		a->bytes[a->end / 8U - 1U] ^= 0xFF;
	}
	if ((f->flags & NFCA_CARD_FAULT_LATE) != 0) {
		a->delay_fc += f->late_fc;
	}
	if ((f->flags & NFCA_CARD_FAULT_EARLY) != 0) {
		a->delay_fc -= MIN(f->early_fc, a->delay_fc);
	}

	return (f->flags & NFCA_CARD_FAULT_SILENT) != 0;
}

static void slot_put(struct nfca_card_tx *tx, bool v)
{
	if (v) {
		tx->sym[tx->slots / 8] |= BIT(tx->slots % 8);
	}
	tx->slots++;
}

/*
 * The bit periods: data bits LSB first, and after the eighth bit of each
 * byte its odd parity bit (Digital 2.3 Reqs 6.3.3.1, 6.3.4.1); none in a short
 * frame (6.3.2). For an SDD_RES that starts inside a byte the first parity bit
 * is that of the whole byte (Req 6.3.4.5: undefined).
 */
static bool answer_emit(struct nfca_card *card, struct answer *a, struct nfca_card_tx *tx)
{
	struct nfca_card_fault f = card->fault;
	bool first_parity = true;
	uint32_t flags;

	if (fault_take(card, a, &flags)) {
		fault_used(card);
		return false;
	}
	if (flags != 0) {
		fault_used(card);
	}
	memset(tx, 0, sizeof(*tx));
	tx->delay_fc = a->delay_fc;
	for (unsigned int i = a->first; i < a->end; i++) {
		slot_put(tx, bit_of(a->bytes, i));
		if (!a->short_frame && (i % 8U) == 7U) {
			bool p = parity_bit(a->bytes[i / 8U]);

			if (first_parity && (flags & NFCA_CARD_FAULT_PARITY) != 0) {
				p = !p;
			}
			first_parity = false;
			slot_put(tx, p);
		}
	}
	if ((flags & NFCA_CARD_FAULT_CUT) != 0 && f.cut_slots < tx->slots) {
		tx->slots = MAX(f.cut_slots, 1);
	}
	card->stats.answers++;

	return true;
}

/*
 * Sector 0 after a protocol infringement (a command other than packet 2 while
 * packet 2 is due included) or a fall-back (T2TOP 1.1 RQ_T2T_CSE_017), unless
 * cfg->t2t_sector_kept: then only power-up resets it.
 */
static void sector_reset(struct nfca_card *card)
{
	if (!card->cfg->t2t_sector_kept) {
		card->sector = 0;
	}
}

/*
 * OTHER: no answer; back to IDLE, or to SLEEP_A from a starred sub-state.
 * Activity 2.3 Reqs 6.3.1.5, 6.4.1.4, 6.5.1.3, 6.6.1.5.
 */
static void other(struct nfca_card *card)
{
	card->stats.other++;
	sector_reset(card);
	card->sector_select_pending = false;
	if (card->state == NFCA_CARD_IDLE || card->state == NFCA_CARD_SLEEP) {
		return;
	}
	card->state = card->starred ? NFCA_CARD_SLEEP : NFCA_CARD_IDLE;
	card->starred = false;
}

static bool sens_res(struct nfca_card *card, const struct nfca_card_rx *rx, struct answer *a,
		     bool starred)
{
	card->state = NFCA_CARD_READY_1;
	card->starred = starred;
	answer_bytes(a, card->cfg->sens_res, 2, false);
	a->kind = NFCA_CARD_ON_SENS_RES;
	a->delay_fc = fdt(rx, NFCA_CARD_FDT_N_MIN);

	return true;
}

/*
 * SDD_REQ in READY_A, READY_A' or READY_A'' of its level: the remaining 40 - n
 * bits of NFCID1 CLn and BCC if the first n match, else ignored. Activity 2.3
 * Reqs 6.3.1.1, 6.4.1.1, 6.5.1.1; Digital 2.3 Req 6.7.2.13.
 */
static bool sdd_res(struct nfca_card *card, const struct nfca_card_rx *rx, const struct parsed *p,
		    struct answer *a)
{
	uint8_t cln[SDD_RES_LEN];

	cln_of(card, p->level, cln);
	for (unsigned int i = 0; i < p->sdd_bits; i++) {
		if (bit_of(rx->data, SDD_HDR_BITS + i) != bit_of(cln, i)) {
			return false;
		}
	}
	memcpy(a->bytes, cln, sizeof(cln));
	a->first = p->sdd_bits;
	a->end = SDD_RES_BITS;
	a->kind = NFCA_CARD_ON_SDD_RES;
	a->level = p->level;
	a->delay_fc = fdt(rx, NFCA_CARD_FDT_N_MIN);

	return true;
}

/*
 * SEL_REQ with the card's NFCID1 CLn and BCC: SEL_RES and the next sub-state,
 * or ACTIVE_A (ACTIVE_A*). Activity 2.3 Reqs 6.3.1.2, 6.3.1.3, 6.4.1.2, 6.4.1.3,
 * 6.5.1.2; Digital 2.3 Table 20, Reqs 6.8.2.4 to 6.8.2.9 and the NOTE after
 * 6.8.2.9 (a Type 2 Tag sets b7 b6 to 00b).
 */
static bool sel_res(struct nfca_card *card, const struct nfca_card_rx *rx, const struct parsed *p,
		    struct answer *a)
{
	uint8_t cln[SDD_RES_LEN];
	uint8_t res;

	cln_of(card, p->level, cln);
	if (memcmp(&p->payload[2], cln, sizeof(cln)) != 0) {
		other(card);
		return false;
	}
	if (p->level < levels(card)) {
		/* b3 = 1; b7 b6 any value: 00b chosen. */
		res = SEL_RES_CASCADE;
		card->state = (enum nfca_card_state)(NFCA_CARD_READY_1 + p->level);
	} else {
		res = card->cfg->sel_res & ~SEL_RES_CASCADE;
		card->state = NFCA_CARD_ACTIVE;
		card->stats.activated++;
	}
	answer_bytes(a, &res, 1, true);
	a->kind = NFCA_CARD_ON_SEL_RES;
	a->level = p->level;
	a->delay_fc = fdt(rx, NFCA_CARD_FDT_N_MIN);

	return true;
}

/*
 * READ, WRITE, SECTOR SELECT in ACTIVE_A (ACTIVE_A*), state unchanged (Activity
 * 2.3 Req 6.6.1.4; but see t2t_error_fall()). Memory as T2TOP 1.1 section 5:
 * READ returns 16 bytes from BNo, WRITE writes one block and ACKs, SECTOR
 * SELECT packet 1 ACKs if the memory is above 1 KiB and NACKs otherwise, and
 * either way the card then waits for packet 2 (the SECTOR_SELECT sub-state,
 * T2TOP 1.1 Appendix D, Requirements 1 and 2); packet 2 selects the sector
 * with no answer (passive ACK). While packet 2 is due, a READ, a WRITE or a
 * packet 1 is OTHER: no answer, back to IDLE (SLEEP_A), Appendix D,
 * Requirements 3.
 */
static bool t2t(struct nfca_card *card, const struct nfca_card_rx *rx, const struct parsed *p,
		struct answer *a)
{
	const struct nfca_card_config *cfg = card->cfg;
	size_t size = cfg->memory != NULL ? cfg->memory_size : 0;
	size_t addr = ((size_t)card->sector * T2T_SECTOR_BLOCKS + p->payload[1]) * T2T_BLOCK;
	uint8_t data[T2T_READ_DATA] = {0};

	card->stats.t2t++;
	if (card->sector_select_pending && p->cmd != CMD_SS2) {
		other(card);
		return false;
	}
	card->sector_select_pending = false;

	switch (p->cmd) {
	case CMD_READ:
		if (addr >= size) {
			answer_ack(a, T2T_NACK);
			break;
		}
		memcpy(data, &cfg->memory[addr], MIN(sizeof(data), size - addr));
		answer_bytes(a, data, sizeof(data), true);
		break;
	case CMD_WRITE:
		if (addr + T2T_BLOCK > size) {
			answer_ack(a, T2T_NACK);
			break;
		}
		memcpy(&cfg->memory[addr], &p->payload[2], T2T_BLOCK);
		answer_ack(a, T2T_ACK);
		break;
	case CMD_SS1:
		card->sector_select_pending = true;
		answer_ack(a, size <= T2T_SECTOR_BYTES ? T2T_NACK : T2T_ACK);
		break;
	default:
		/* Packet 2. */
		if (p->payload[0] == T2T_SECTOR_RFU ||
		    (size_t)p->payload[0] * T2T_SECTOR_BYTES >= size) {
			answer_ack(a, T2T_NACK);
			break;
		}
		card->sector = p->payload[0];
		return false;
	}
	a->kind = NFCA_CARD_ON_T2T;
	a->delay_fc = t2t_fdt(card, rx);

	return true;
}

/*
 * A command handed to cfg->t2t_fn (nfca_card.h, nfca_card_t2t_fn): its answer
 * goes on air with CRC_A for whole bytes, as a short frame otherwise, at the
 * time of the card's own Type 2 answers. An ACK to packet 1 makes the next
 * 4-byte command with three bytes 00h packet 2 (T2TOP 1.1 RQ_T2T_CSE_015,
 * RQ_T2T_CSE_017), and any other command after it is a protocol
 * infringement, after which the sector is 0 unless cfg->t2t_sector_kept; the
 * hook decides whether it is answered. A command the hook leaves unanswered
 * is OTHER when it is such an infringement or none of the four Type 2
 * commands, and returns false having done so: the caller does not call
 * other() again.
 */
/* READ, WRITE or one of the SECTOR SELECT packets. T2TOP 1.1 Tables 3 to 5. */
static bool t2t_cmd(const struct parsed *p)
{
	return p->cmd == CMD_READ || p->cmd == CMD_WRITE || p->cmd == CMD_SS1 || p->cmd == CMD_SS2;
}

static bool t2t_hook(struct nfca_card *card, const struct nfca_card_rx *rx, const struct parsed *p,
		     struct answer *a)
{
	uint8_t data[NFCA_CARD_T2T_ANSWER_MAX];
	bool infringed = card->sector_select_pending && p->cmd != CMD_SS2;
	uint16_t bits;

	if (infringed) {
		sector_reset(card);
	}
	card->sector_select_pending = false;
	bits = card->cfg->t2t_fn(card->cfg->t2t_ctx, p->payload, rx->bits / 8U - CRC_A_LEN, data);
	if (bits > 0U && bits < 8U) {
		a->bytes[0] = data[0];
		a->first = 0;
		a->end = bits;
		a->short_frame = true;
	} else if (bits > 0U && (bits % 8U) == 0U && bits <= NFCA_CARD_T2T_ANSWER_MAX * 8U) {
		answer_bytes(a, data, bits / 8U, true);
	} else {
		if (infringed || !t2t_cmd(p)) {
			/*
			 * Anything but packet 2 in SECTOR_SELECT, or a command other
			 * than the four (a SEL_REQ included), not answered: OTHER,
			 * back to IDLE (SLEEP_A). T2TOP 1.1 Appendix D, Requirements
			 * 1 to 3; Activity 2.3 Req 6.6.1.5.
			 */
			other(card);
		}
		return false;
	}
	a->kind = NFCA_CARD_ON_T2T;
	a->delay_fc = t2t_fdt(card, rx);
	/* CHOSEN: only the hook's ACK makes the card wait for packet 2 (nfca_card.h). */
	if (p->cmd == CMD_SS1 && a->short_frame && a->end == T2T_ACK_BITS &&
	    (a->bytes[0] & BIT_MASK(T2T_ACK_BITS)) == T2T_ACK) {
		card->sector_select_pending = true;
	}

	return true;
}

static bool ready(struct nfca_card *card, const struct nfca_card_rx *rx, const struct parsed *p,
		  struct answer *a)
{
	uint8_t level = (uint8_t)(card->state - NFCA_CARD_READY_1 + 1);

	if (p->cmd == CMD_SDD_REQ && p->level == level) {
		card->stats.sdd_req++;
		return sdd_res(card, rx, p, a);
	}
	if (p->cmd == CMD_SEL_REQ && p->level == level) {
		card->stats.sel_req++;
		return sel_res(card, rx, p, a);
	}
	other(card);

	return false;
}

static bool active(struct nfca_card *card, const struct nfca_card_rx *rx, const struct parsed *p,
		   struct answer *a)
{
	bool type2 = (card->cfg->sel_res & SEL_RES_PLATFORM) == NFCA_CARD_SEL_RES_T2T;

	switch (p->cmd) {
	case CMD_SLP_REQ:
		card->stats.slp_req++;
		if (card->slp_ignore > 0U) {
			/* nfca_card_ignore_slp_req(): as if it had not arrived. */
			if (card->slp_ignore != NFCA_CARD_SLP_IGNORE_ALL) {
				card->slp_ignore--;
			}
			card->stats.slp_ignored++;
			return false;
		}
		/* Activity 2.3 Req 6.6.1.1; no answer, Digital 2.3 Req 6.9.2.2. */
		card->stats.slept++;
		card->state = NFCA_CARD_SLEEP;
		card->starred = false;
		sector_reset(card);
		card->sector_select_pending = false;
		return false;
	case CMD_READ:
	case CMD_WRITE:
	case CMD_SS1:
	case CMD_SS2:
		if (type2 && card->cfg->t2t_fn != NULL) {
			card->stats.t2t++;
			return t2t_hook(card, rx, p, a);
		}
		if (type2) {
			return t2t(card, rx, p, a);
		}
		break;
	default:
		/*
		 * With the hook, any other command with a correct CRC_A goes to it
		 * too; t2t_hook() makes one it does not answer OTHER.
		 */
		if (type2 && card->cfg->t2t_fn != NULL && p->payload != NULL) {
			return t2t_hook(card, rx, p, a);
		}
		break;
	}
	other(card);

	return false;
}

/*
 * SEL_RES b6 at the last level (sent with b3 = 0): Type 4A, or NFC-DEP and
 * Type 4A. Digital 2.3 Table 20.
 */
static bool isodep_hooked(const struct nfca_card *card)
{
	return card->cfg->isodep_fn != NULL && (card->cfg->sel_res & NFCA_CARD_SEL_RES_T4A) != 0;
}

/*
 * Whether the answer the card put on air is a Protocol Error to command @p p:
 * a 4-bit answer other than ACK (a NACK, Digital 1.0 Table 53); to a READ any
 * 4-bit answer, and whole bytes other than the 16 of a READ Response (T2TOP
 * 1.1 Table 3); to SECTOR SELECT packet 2 any answer, since only its silence
 * is the passive ACK (Digital 1.0 Req 9.8.3.3).
 */
static bool t2t_protocol_error(const struct parsed *p, const struct answer *a)
{
	bool ack = a->short_frame && a->end == T2T_ACK_BITS &&
		   (a->bytes[0] & BIT_MASK(T2T_ACK_BITS)) == T2T_ACK;
	size_t payload = a->end / 8U - (a->crc ? CRC_A_LEN : 0U);

	switch (p->cmd) {
	case CMD_SS2:
		return true;
	case CMD_READ:
		return a->short_frame || payload != T2T_READ_DATA;
	default:
		return a->short_frame && !ack;
	}
}

/*
 * With cfg->t2t_error_idle, the NOTE to Digital 2.3 Req 12.6.1.2: after a
 * Protocol Error or no answer to READ, WRITE or SECTOR SELECT packet 1, and
 * after any answer to packet 2 (t2t_protocol_error()), ACTIVE_A goes to IDLE
 * and ACTIVE_A* to SLEEP_A, and the sector is 0 again (T2TOP 1.1
 * RQ_T2T_CSE_017). Packet 2's silence is its acknowledgement. A good answer
 * to READ, WRITE or packet 1 that a fault damages on air makes no fall.
 */
static void t2t_error_fall(struct nfca_card *card, const struct parsed *p, const struct answer *a,
			   bool on_air)
{
	bool fall;

	if (!card->cfg->t2t_error_idle || card->state != NFCA_CARD_ACTIVE) {
		return;
	}
	switch (p->cmd) {
	case CMD_READ:
	case CMD_WRITE:
	case CMD_SS1:
		fall = !on_air || t2t_protocol_error(p, a);
		break;
	case CMD_SS2:
		fall = on_air;
		break;
	default:
		fall = false;
		break;
	}
	if (!fall) {
		return;
	}
	card->state = card->starred ? NFCA_CARD_SLEEP : NFCA_CARD_IDLE;
	card->starred = false;
	sector_reset(card);
	card->sector_select_pending = false;
}

bool nfca_card_frame(struct nfca_card *card, const struct nfca_card_rx *rx, struct nfca_card_tx *tx)
{
	struct answer a = {0};
	struct parsed p;
	bool answers = false;
	bool on_air;

	if (card->state == NFCA_CARD_OFF || rx->bits == 0) {
		return false;
	}
	card->stats.frames++;
	parse(card, rx, &p);
	if (p.cmd == CMD_SENS_REQ) {
		card->stats.sens_req++;
	} else if (p.cmd == CMD_ALL_REQ) {
		card->stats.all_req++;
	}

	switch (card->state) {
	case NFCA_CARD_IDLE:
		/* Activity 2.3 Reqs 6.2.1.3, 6.2.1.4, 6.2.1.17. */
		if (p.cmd == CMD_SENS_REQ || p.cmd == CMD_ALL_REQ) {
			answers = sens_res(card, rx, &a, false);
		} else {
			other(card);
		}
		break;
	case NFCA_CARD_SLEEP:
		/* Activity 2.3 Reqs 6.7.1.1, 6.7.1.2. */
		if (p.cmd == CMD_ALL_REQ) {
			answers = sens_res(card, rx, &a, true);
		} else {
			other(card);
		}
		break;
	case NFCA_CARD_READY_1:
	case NFCA_CARD_READY_2:
	case NFCA_CARD_READY_3:
		answers = ready(card, rx, &p, &a);
		break;
	case NFCA_CARD_ACTIVE:
		if (isodep_hooked(card)) {
			enum nfca_card_isodep r = card->cfg->isodep_fn(card->cfg->isodep_ctx, rx);

			if (r == NFCA_CARD_ISODEP_SLEEP) {
				/* S(DESELECT): Activity 2.3 Req 6.10.1.2. */
				card->stats.slept++;
				card->state = NFCA_CARD_SLEEP;
				card->starred = false;
			}
			if (r != NFCA_CARD_ISODEP_PASS) {
				return false;
			}
		}
		answers = active(card, rx, &p, &a);
		on_air = answers && answer_emit(card, &a, tx);
		t2t_error_fall(card, &p, &a, on_air);
		return on_air;
	default:
		break;
	}

	return answers && answer_emit(card, &a, tx);
}
