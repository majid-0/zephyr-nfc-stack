/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2.12, 2.2.13, 4.4.4, Tables 23 and 33
 *          to 35 (DS13541 Tables 24, 34 to 36);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.1, 7.4 (CRC_B), 8.1, 8.3, 8.4
 *          (LEN, CRC_F), 9.1 to 9.4, Appendix B.5 (Table 112);
 *          ISO/IEC 14443-3:2018 clause 7.2 and Annex B (CRC_B); ISO/IEC 15693-3:2019 clause 4.4
 *          and Annex C, Table C.1 (CRC_V)
 */

/*
 * The card side of NFC-B, NFC-F and NFC-V for the emulated chip
 * (st25r3916_emul_bfv.h). Written from the listener's side of Digital 2.3:
 * a frame is decoded as a card reads it and an answer coded as a card sends
 * it, then turned into what the chip stores.
 *
 * Assumptions, each also a CHOSEN point of st25r3916_poll.c:
 * - NFC-B and NFC-F with Transmit with CRC: the chip appends the EoD; for
 *   NFC-F it also puts LEN in front (DS13541 section 4.4.4). Received, the
 *   FIFO holds every byte after SoF or Sync: the Data and the EoD, for
 *   NFC-F with LEN first.
 * - Sub-carrier stream TX: FIFO bit i (bit i % 8 of byte i / 8) is step i
 *   of 128/fc; 1 is a pause.
 * - Sub-carrier stream RX: FIFO bit i is report period i of 256/fc; 1 is a
 *   period with the sub-carrier. The stream starts at the SoF's first loaded
 *   period and ends with the EoF's unloaded tail.
 * - Answers of several cards to one frame: NFC-V streams are superposed
 *   (a period is loaded when any card loads it); for NFC-B and NFC-F the
 *   earliest answer is received, and two that start together are received
 *   as one damaged frame (hard framing error and CRC error).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "st25r3916_emul.h"
#include "st25r3916_emul_bfv.h"
#include "st25r3916_reg.h"

/* om values (DS12484 Table 23; DS13541 Table 24). */
#define BFV_OM_B    2U
#define BFV_OM_F    3U
#define BFV_OM_STRM 14U

/* Rate codes: fc/128, fc/64, fc/32 (DS12484 Tables 25, 26; DS13541 Tables 26, 27). */
#define BFV_RATE_128 0U
#define BFV_RATE_64  1U
#define BFV_RATE_32  2U

/* Stream mode definition the cards understand: scf 01b, scp 11b, stx 000b (Tables 33 to 35). */
#define BFV_STREAM_DEF 0x38U

/* Emulators served at once: one per chip node in a test image. */
#define BFV_INSTANCES 4

/* EoD: two bytes in every technology here (Digital 2.3 sections 7.4, 8.4, 9.4). */
#define BFV_EOD_LEN 2U

/*
 * CRC_B and CRC_V: ISO/IEC 13239 with preset FFFFh, complemented, low byte
 * first (Digital 2.3 sections 7.4 and 9.4; ISO/IEC 14443-3:2018 clause 7.2,
 * ISO/IEC 15693-3:2019 Annex C, Table C.1: polynomial x^16 + x^12 + x^5 + 1
 * backward): Zephyr's crc16_ccitt() is that reflected form. CRC_F, high
 * byte first (Digital 2.3 Req 8.4.1.7): crc16_itu_t() with preset 0000h,
 * CHOSEN as in st25r3916_poll.c (ISO/IEC 18092 is not on hand).
 */
#define BFV_CRC_BV_PRESET 0xFFFFU
#define BFV_CRC_F_PRESET  0x0000U

/*
 * Default answer delays, carrier periods (CHOSEN, test values inside each
 * technology's window): NFC-B 1280/fc; NFC-F 4096/fc; NFC-V 4320/fc,
 * FDTV,LISTEN,MIN of the listener (Digital 2.3 Table 112).
 */
#define BFV_DELAY_B_FC 1280U
#define BFV_DELAY_F_FC 4096U
#define BFV_DELAY_V_FC 4320U

/*
 * Where an NFC-V answer starts against the chip's timers. A card's delay
 * counts from the rising edge of the poller's EoF (Digital 2.3 Req 9.7.1.1;
 * ISO/IEC 15693-3:2019 clause 9.1, t1), which is 1/4 bd = 128/fc before the
 * end of the EoF and so before the end of the transmission (Req 9.1.1.11).
 * The answer's SoF starts with 3/2 bd = 768/fc unloaded (Req 9.1.2.7), and
 * the stream the chip stores starts at its first loaded period (assumptions
 * above): that period comes 768/fc - 128/fc after the delay.
 */
#define BFV_V_EOF_TAIL_FC     128U
#define BFV_V_SOF_UNLOADED_FC 768U

/*
 * Air time of an answer (CHOSEN, for the emulated chip's timers only): NFC-B
 * 10 etu per byte (start bit, 8 bits, stop bit) plus 22 etu for SoF and EoF
 * at 128/fc; NFC-F
 * 48 bits preamble, 2 bytes Sync, 8 bits per byte (section 8.3); NFC-V 256/fc
 * per report period.
 */
#define BFV_B_ETU_FC      128U
#define BFV_B_SOF_EOF_ETU 22U

/*
 * Where the chip detects the start of an NFC-B answer: at the end of its
 * SoS. The datasheets tie "start of reception" to "after SOF" for the
 * General purpose timer only (DS13541 section 4.2.6 p34, DS12484 section
 * 4.2.7 p36); that I_rxs comes and the No-response timer stops there too is
 * a reading, not stated. A card's delay_fc counts to the start of the SoS (FDTB,LISTEN to
 * the SoS, Digital 2.3 section 7.9.1); the SoS is 10 etu low and 2 etu high
 * here, inside tB,LISTEN,S,1 and tB,LISTEN,S,2 (Table 110).
 */
#define BFV_B_SOS_ETU   12U
#define BFV_F_OVERHEAD  8U
#define BFV_V_PERIOD_FC 256U

/* NFC-V TX coding steps (Digital 2.3 Reqs 9.1.1.7 to 9.1.1.12): see st25r3916_poll.c. */
#define BFV_V_SOF_STEPS    8U
#define BFV_V_COUPLE_STEPS 8U
#define BFV_V_EOF_STEPS    4U

struct bfv_inst {
	const struct emul *target;
	struct st25r3916_emul_card cards[ST25R3916_EMUL_CARDS_MAX];
	size_t count;
	uint32_t frames;
	bool field;
	struct st25r3916_emul_card_tx tx[ST25R3916_EMUL_CARDS_MAX];
	uint8_t rx[ST25R3916_FIFO_SIZE + BFV_EOD_LEN + 1U];
};

static struct bfv_inst bfv_insts[BFV_INSTANCES];
static struct k_spinlock bfv_lock;

static struct bfv_inst *inst_get(const struct emul *target)
{
	for (size_t i = 0; i < ARRAY_SIZE(bfv_insts); i++) {
		if (bfv_insts[i].target == target) {
			return &bfv_insts[i];
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(bfv_insts); i++) {
		if (bfv_insts[i].target == NULL) {
			bfv_insts[i].target = target;
			return &bfv_insts[i];
		}
	}

	return NULL;
}

int st25r3916_emul_card_add(const struct emul *target, const struct st25r3916_emul_card *card)
{
	k_spinlock_key_t key;
	struct bfv_inst *in;
	int ret = 0;

	if ((card == NULL) || (card->frame == NULL) || (card->tech > ST25R3916_EMUL_CARD_V)) {
		return -EINVAL;
	}

	key = k_spin_lock(&bfv_lock);
	in = inst_get(target);
	if ((in == NULL) || (in->count == ST25R3916_EMUL_CARDS_MAX)) {
		ret = -ENOMEM;
	} else {
		in->cards[in->count++] = *card;
		if (card->field != NULL) {
			card->field(card->ctx, in->field);
		}
	}
	k_spin_unlock(&bfv_lock, key);

	return ret;
}

void st25r3916_emul_cards_clear(const struct emul *target)
{
	k_spinlock_key_t key = k_spin_lock(&bfv_lock);
	struct bfv_inst *in = inst_get(target);

	if (in != NULL) {
		in->count = 0;
		in->frames = 0;
	}
	k_spin_unlock(&bfv_lock, key);
}

uint32_t st25r3916_emul_card_frames(const struct emul *target)
{
	k_spinlock_key_t key = k_spin_lock(&bfv_lock);
	struct bfv_inst *in = inst_get(target);
	uint32_t n = (in != NULL) ? in->frames : 0U;

	k_spin_unlock(&bfv_lock, key);

	return n;
}

void st25r3916_emul_bfv_reset(const struct emul *target)
{
	k_spinlock_key_t key = k_spin_lock(&bfv_lock);
	struct bfv_inst *in = inst_get(target);

	if (in != NULL) {
		in->count = 0;
		in->frames = 0;
		in->field = false;
	}
	k_spin_unlock(&bfv_lock, key);
}

void st25r3916_emul_bfv_field(const struct emul *target, bool on)
{
	k_spinlock_key_t key = k_spin_lock(&bfv_lock);
	struct bfv_inst *in = inst_get(target);

	if ((in != NULL) && (in->field != on)) {
		in->field = on;
		for (size_t i = 0; i < in->count; i++) {
			if (in->cards[i].field != NULL) {
				in->cards[i].field(in->cards[i].ctx, on);
			}
		}
	}
	k_spin_unlock(&bfv_lock, key);
}

const char *st25r3916_emul_bfv_mode_check(const uint8_t *regs)
{
	unsigned int om = FIELD_GET(ST25R3916_FIELD_OM, regs[ST25R3916_REG_MODE_DEFINITION]);
	uint8_t rates = regs[ST25R3916_REG_BIT_RATE_DEFINITION];
	unsigned int tx = FIELD_GET(ST25R3916_FIELD_TX_RATE, rates);
	unsigned int rx = FIELD_GET(ST25R3916_FIELD_RX_RATE, rates);

	switch (om) {
	case BFV_OM_B:
		return ((tx == BFV_RATE_128) && (rx == BFV_RATE_128))
			       ? NULL
			       : "ISO14443B at another rate than fc/128 is not modelled";
	case BFV_OM_F:
		return ((tx == rx) && ((tx == BFV_RATE_64) || (tx == BFV_RATE_32)))
			       ? NULL
			       : "FeliCa at another rate than fc/64 or fc/32 both ways is not "
				 "modelled";
	case BFV_OM_STRM:
		return (regs[ST25R3916_REG_STREAM_MODE_DEFINITION] == BFV_STREAM_DEF)
			       ? NULL
			       : "Sub-carrier stream mode other than scf 01b, scp 11b, stx 000b is "
				 "not modelled";
	default:
		return "transmit command in an initiator mode other than ISO14443A, ISO14443B, "
		       "FeliCa or Sub-carrier stream is not modelled";
	}
}

static uint16_t crc_bv(const uint8_t *buf, size_t len)
{
	return (uint16_t)~crc16_ccitt(BFV_CRC_BV_PRESET, buf, len);
}

static uint16_t crc_f(const uint8_t *buf, size_t len)
{
	return crc16_itu_t(BFV_CRC_F_PRESET, buf, len);
}

static bool eod_ok(enum st25r3916_emul_card_tech tech, const uint8_t *buf, size_t len)
{
	if (len <= BFV_EOD_LEN) {
		return false;
	}
	if (tech == ST25R3916_EMUL_CARD_F) {
		return crc_f(buf, len - BFV_EOD_LEN) == sys_get_be16(&buf[len - BFV_EOD_LEN]);
	}

	return crc_bv(buf, len - BFV_EOD_LEN) == sys_get_le16(&buf[len - BFV_EOD_LEN]);
}

static bool step(const uint8_t *fifo, size_t i)
{
	return (fifo[i / 8U] & BIT(i % 8U)) != 0U;
}

/* Pauses in steps [from, from + n) of the stream; their count and the last one. */
static unsigned int pauses(const uint8_t *fifo, size_t bits, size_t from, size_t n, size_t *where)
{
	unsigned int count = 0;

	for (size_t i = from; (i < from + n) && (i < bits); i++) {
		if (step(fifo, i)) {
			count++;
			*where = i - from;
		}
	}

	return count;
}

/*
 * Read a 1 out of 4 coded frame as a listener does (Digital 2.3 Reqs
 * 9.1.1.8, 9.1.1.10, 9.1.1.12, 9.2.1.2): an Isolated EoF, or SoF, couples,
 * EoF. Returns the byte count, or -1 for a coding error; *eof_only for an
 * Isolated EoF.
 */
static int v_read(const uint8_t *fifo, size_t bits, uint8_t *out, size_t cap, bool *eof_only)
{
	size_t where = 0;
	size_t pos;
	size_t couples = 0;

	*eof_only = false;
	if ((pauses(fifo, bits, 0, BFV_V_EOF_STEPS, &where) == 1U) && (where == 2U) &&
	    (pauses(fifo, bits, BFV_V_EOF_STEPS, bits, &where) == 0U)) {
		*eof_only = true;
		return 0;
	}
	if (!step(fifo, 0) || (pauses(fifo, bits, 1, 4, &where) != 0U) || !step(fifo, 5) ||
	    (pauses(fifo, bits, 6, 2, &where) != 0U)) {
		return -1;
	}
	pos = BFV_V_SOF_STEPS;
	for (;;) {
		unsigned int n = pauses(fifo, bits, pos, BFV_V_COUPLE_STEPS, &where);

		if ((n == 1U) && ((where % 2U) == 1U)) {
			if ((couples / 4U) >= cap) {
				return -1;
			}
			if ((couples % 4U) == 0U) {
				out[couples / 4U] = 0U;
			}
			out[couples / 4U] |= (uint8_t)((where / 2U) << (2U * (couples % 4U)));
			couples++;
			pos += BFV_V_COUPLE_STEPS;
			continue;
		}
		/* The EoF: 1/2 bd, a pause, the rest of 1 bd (Req 9.1.1.12), then nothing. */
		if ((pauses(fifo, bits, pos, BFV_V_EOF_STEPS, &where) == 1U) && (where == 2U) &&
		    (pauses(fifo, bits, pos + BFV_V_EOF_STEPS, bits, &where) == 0U) &&
		    ((couples % 4U) == 0U) && (couples > 0U)) {
			return (int)couples / 4;
		}
		return -1;
	}
}

static void stream_put(uint8_t *fifo, size_t *pos, bool loaded)
{
	if (loaded) {
		fifo[*pos / 8U] |= (uint8_t)BIT(*pos % 8U);
	}
	(*pos)++;
}

/*
 * Code an answer as the chip stores it in stream mode (Digital 2.3 Reqs
 * 9.1.2.6, 9.1.2.8, 9.1.2.10): SoF from its loaded part, Manchester bits,
 * EoF. ORed into @p fifo; returns the periods.
 */
static size_t v_answer(const uint8_t *data, size_t len, uint8_t *fifo)
{
	size_t pos = 0;

	for (unsigned int i = 0; i < 3U; i++) {
		stream_put(fifo, &pos, true);
	}
	stream_put(fifo, &pos, false);
	stream_put(fifo, &pos, true);
	for (size_t i = 0; i < len * 8U; i++) {
		bool one = (data[i / 8U] & BIT(i % 8U)) != 0U;

		stream_put(fifo, &pos, !one);
		stream_put(fifo, &pos, one);
	}
	stream_put(fifo, &pos, true);
	stream_put(fifo, &pos, false);
	for (unsigned int i = 0; i < 3U; i++) {
		stream_put(fifo, &pos, true);
	}
	for (unsigned int i = 0; i < 3U; i++) {
		stream_put(fifo, &pos, false);
	}

	return pos;
}

/* The frame as a card of @p tech receives it, in in->rx; its length, or -1. */
static int frame_on_air(struct bfv_inst *in, enum st25r3916_emul_card_tech tech, uint8_t cmd,
			const uint8_t *fifo, size_t bits, bool *eof_only)
{
	bool with_crc = cmd == ST25R3916_CMD_TRANSMIT_WITH_CRC;
	size_t len = DIV_ROUND_UP(bits, 8U);
	size_t n = 0;
	int v;

	*eof_only = false;
	if (tech == ST25R3916_EMUL_CARD_V) {
		v = v_read(fifo, bits, in->rx, sizeof(in->rx), eof_only);
		return with_crc ? -1 : v;
	}
	if ((bits % 8U) != 0U) {
		return -1;
	}
	if ((tech == ST25R3916_EMUL_CARD_F) && with_crc) {
		in->rx[n++] = (uint8_t)(len + 1U);
	}
	(void)memcpy(&in->rx[n], fifo, len);
	n += len;
	if (with_crc) {
		if (tech == ST25R3916_EMUL_CARD_F) {
			sys_put_be16(crc_f(in->rx, n), &in->rx[n]);
		} else {
			sys_put_le16(crc_bv(in->rx, n), &in->rx[n]);
		}
		n += BFV_EOD_LEN;
	}

	return (int)n;
}

static uint32_t default_delay(enum st25r3916_emul_card_tech tech)
{
	switch (tech) {
	case ST25R3916_EMUL_CARD_B:
		return BFV_DELAY_B_FC;
	case ST25R3916_EMUL_CARD_F:
		return BFV_DELAY_F_FC;
	default:
		return BFV_DELAY_V_FC;
	}
}

/* An NFC-B or NFC-F answer with its EoD, into @p out; its length. */
static size_t bf_answer(enum st25r3916_emul_card_tech tech, const struct st25r3916_emul_card_tx *tx,
			uint8_t *out)
{
	(void)memcpy(out, tx->data, tx->len);
	if (tech == ST25R3916_EMUL_CARD_F) {
		sys_put_be16(crc_f(tx->data, tx->len), &out[tx->len]);
	} else {
		sys_put_le16(crc_bv(tx->data, tx->len), &out[tx->len]);
	}
	if (tx->bad_eod) {
		out[tx->len] ^= 0x01U;
	}

	return tx->len + BFV_EOD_LEN;
}

bool st25r3916_emul_bfv_frame(const struct emul *target, const uint8_t *regs, uint8_t cmd,
			      const uint8_t *fifo, size_t bits,
			      struct st25r3916_emul_bfv_answer *answer)
{
	unsigned int om = FIELD_GET(ST25R3916_FIELD_OM, regs[ST25R3916_REG_MODE_DEFINITION]);
	unsigned int rate =
		FIELD_GET(ST25R3916_FIELD_RX_RATE, regs[ST25R3916_REG_BIT_RATE_DEFINITION]);
	enum st25r3916_emul_card_tech tech;
	struct st25r3916_emul_card_rx rx = {0};
	k_spinlock_key_t key;
	struct bfv_inst *in;
	uint32_t first = UINT32_MAX;
	unsigned int at_first = 0;
	size_t first_idx = 0;
	uint32_t answered = 0;
	bool eof_only;
	int len;

	tech = (om == BFV_OM_B)   ? ST25R3916_EMUL_CARD_B
	       : (om == BFV_OM_F) ? ST25R3916_EMUL_CARD_F
				  : ST25R3916_EMUL_CARD_V;

	key = k_spin_lock(&bfv_lock);
	in = inst_get(target);
	if ((in == NULL) || (in->count == 0U)) {
		k_spin_unlock(&bfv_lock, key);
		return false;
	}

	len = frame_on_air(in, tech, cmd, fifo, bits, &eof_only);
	rx.eof_only = eof_only;
	if (len < 0) {
		rx.coding_error = true;
	} else if (!eof_only) {
		rx.data = in->rx;
		rx.eod_ok = eod_ok(tech, in->rx, (size_t)len);
		rx.len = rx.eod_ok ? (size_t)len - BFV_EOD_LEN : (size_t)len;
	} else {
		/* An EoF alone: no data to pass on. */
	}
	in->frames++;

	for (size_t i = 0; i < in->count; i++) {
		struct st25r3916_emul_card_tx *tx = &in->tx[i];

		if (in->cards[i].tech != tech) {
			continue;
		}
		(void)memset(tx, 0, sizeof(*tx));
		if (!in->cards[i].frame(in->cards[i].ctx, &rx, tx) || (tx->len == 0U) ||
		    (tx->len > ST25R3916_EMUL_CARD_ANSWER_MAX)) {
			continue;
		}
		if (tx->delay_fc == 0U) {
			tx->delay_fc = default_delay(tech);
		}
		answered |= BIT(i);
		if (tx->delay_fc < first) {
			first = tx->delay_fc;
			first_idx = i;
			at_first = 1;
		} else if (tx->delay_fc == first) {
			at_first++;
		} else {
			/* A later answer: the first one stays. */
		}
	}
	if (answered == 0U) {
		k_spin_unlock(&bfv_lock, key);
		return false;
	}

	(void)memset(answer->data, 0, ST25R3916_FIFO_SIZE);
	answer->delay_fc = (tech == ST25R3916_EMUL_CARD_V)
				   ? first - MIN(first, BFV_V_EOF_TAIL_FC) + BFV_V_SOF_UNLOADED_FC
				   : first;
	answer->flags = 0;
	answer->last_bits = 0;
	answer->start_fc = (tech == ST25R3916_EMUL_CARD_B) ? (BFV_B_SOS_ETU * BFV_B_ETU_FC) : 0U;
	if (tech == ST25R3916_EMUL_CARD_V) {
		size_t periods = 0;

		for (size_t i = 0; i < in->count; i++) {
			if ((answered & BIT(i)) != 0U) {
				uint8_t img[ST25R3916_EMUL_CARD_ANSWER_MAX + BFV_EOD_LEN];
				size_t n = in->tx[i].len;
				size_t p;

				(void)memcpy(img, in->tx[i].data, n);
				sys_put_le16(crc_bv(img, n), &img[n]);
				if (in->tx[i].bad_eod) {
					img[n] ^= 0x01U;
				}
				if ((DIV_ROUND_UP((n + BFV_EOD_LEN) * 16U + 13U, 8U)) >
				    ST25R3916_FIFO_SIZE) {
					answer->flags |= ST25R3916_EMUL_ANSWER_FIFO_OVERFLOW;
					continue;
				}
				p = v_answer(img, n + BFV_EOD_LEN, answer->data);
				periods = MAX(periods, p);
			}
		}
		answer->len = (uint16_t)DIV_ROUND_UP(periods, 8U);
		answer->last_bits = (uint8_t)(periods % 8U);
		answer->air_fc = (uint32_t)(periods * BFV_V_PERIOD_FC);
	} else {
		size_t n = MIN(in->tx[first_idx].len, (size_t)ST25R3916_FIFO_SIZE - BFV_EOD_LEN);
		uint32_t bit_fc = (tech == ST25R3916_EMUL_CARD_B) ? (uint32_t)BFV_B_ETU_FC
				  : (rate == BFV_RATE_64)         ? (uint32_t)64U
								  : (uint32_t)32U;

		in->tx[first_idx].len = n;
		answer->len = (uint16_t)bf_answer(tech, &in->tx[first_idx], answer->data);
		/* The chip's own check of the EoD it receives (I_crc). */
		if (in->tx[first_idx].bad_eod) {
			answer->flags |= ST25R3916_EMUL_ANSWER_CRC_ERROR;
		}
		if (at_first > 1U) {
			for (size_t i = 0; i < in->count; i++) {
				if (((answered & BIT(i)) != 0U) && (i != first_idx) &&
				    (in->tx[i].delay_fc == first)) {
					for (size_t j = 0; j < MIN(in->tx[i].len, n); j++) {
						answer->data[j] |= in->tx[i].data[j];
					}
				}
			}
			answer->flags |=
				ST25R3916_EMUL_ANSWER_HARD_ERROR | ST25R3916_EMUL_ANSWER_CRC_ERROR;
		}
		if (tech == ST25R3916_EMUL_CARD_B) {
			answer->air_fc =
				(uint32_t)((answer->len * 10U + BFV_B_SOF_EOF_ETU) * bit_fc);
		} else {
			answer->air_fc = (uint32_t)((answer->len + BFV_F_OVERHEAD) * 8U * bit_fc);
		}
	}
	k_spin_unlock(&bfv_lock, key);

	return true;
}
