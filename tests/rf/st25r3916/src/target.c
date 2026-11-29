/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 3.1 (bit duration), 6.3.3 and 6.3.4
 *          (Standard Frame and Bit Oriented SDD Frame, odd parity), 6.4 (CRC_A), Tables 22, 23
 *          and 109 (FDT_A,LISTEN,MIN)
 */

/*
 * The radio the conformance suite runs against: the ST25R3916 provider on the
 * emulated chip of node "nfc", and its far end.
 *
 * The far end is one or two scripted NFC-A cards in the chip's field
 * (listeners of st25r3916_emul.h). A case queues what the next frame is
 * answered with; the card plays it as bit periods on air, with the parity
 * bits Digital 2.3 section 6.3 gives and, when the poll frame carried CRC_A
 * and the answer is whole bytes, CRC_A after the data (section 6.4). A
 * collision is two cards whose answers differ from the bit the case names.
 * A frame the chip sent with no parity bits of its own (no_tx_par, the
 * provider's NFCS_RF_CALLER_PARITY) is answered with no CRC_A and with the
 * parity bits the case gives, or the odd ones (one inverted for
 * RF_CONF_ANS_PARITY_BAD) when it gives none; the far end reads such a frame
 * back as bytes and parity bits by taking its stream apart, 9 bits a byte.
 * No answer queued, or RF_CONF_ANS_NONE: no card answers.
 *
 * An answer that comes only after some milliseconds, or never (HOLD), uses
 * the emulator's No-response timer that never runs out
 * (ST25R3916_EMUL_RF_NRT_HANGS): the chip then waits for the answer however
 * late it starts, as a reader does whose card has begun a long answer, and
 * the frame ends with that answer, at the driver's own bound, or by an abort.
 *
 * For NFC-B, NFC-F and NFC-V the far end is two cards of each technology
 * (st25r3916_emul_bfv.h) that play the same queue: the answer's Data, the
 * card adding the EoD (a wrong one for RF_CONF_ANS_CRC_BAD); a collision is
 * the second card answering at once with the bit at coll_bit flipped. What
 * such a frame looked like on air is taken from the card's side, so that a
 * case sees the Data as rf.h counts it (NFC-F LEN first, NFC-V decoded).
 *
 * In listen the far end is the emulator's reader model
 * (st25r3916_emul_listen.h): a reader thread plays the steps in order, as a
 * reader on air would, an activation once the chip listens, a frame once its
 * receiver is armed, each for at most READER_PATIENCE polls. The identity is
 * read back from the passive target memory.
 *
 * The hooks the chip cannot give stay NULL, and the cases that need them are
 * skipped: external_field (the chip layer does no RF
 * collision avoidance), advance_us, hold and unhold. fail_next makes the next SPI transfer fail
 * with the error, which covers -EIO; for the chip reset, whose milder steps are best effort, the
 * next write to Power-down; calls counts SPI transfers, every one a
 * provider operation's. lpcd_change is the emulator's change near the
 * antenna, which a wake-up measurement sees (st25r3916_emul_wake_up_change()).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include "rf_conf.h"
#include "st25r3916_emul.h"
#include "st25r3916_emul_bfv.h"
#include "st25r3916_emul_listen.h"
#include "st25r3916_reg.h"
#include "target.h"

#define CHIP_NODE DT_NODELABEL(nfc)

const struct emul *const target_emul = EMUL_DT_GET(CHIP_NODE);

/* Preset of CRC_A, low byte first on air. Digital 2.3 section 6.4 (Req 6.4.1.3). */
#define CRC_A_PRESET 0x6363U

/* Carrier periods per millisecond (st25r3916_reg.h: DS12484 4.2.6, DS13541 4.2.5). */
#define FC_PER_MS (ST25R3916_FC_HZ / 1000U)

/* SENS_REQ and ALL_REQ, the 7-bit values REQA and WUPA put on air. Digital 2.3 Tables 7 and 8. */
#define SENS_REQ 0x26U
#define ALL_REQ  0x52U

/* Answers the far end holds before frames take them. */
#define QUEUE_LEN 4

/* Longest answer a case gives, in bytes. */
#define ANSWER_MAX 64

/*
 * When a late answer starts: 200000/fc, about 15 ms, far beyond every wait the
 * suite gives with one (rf_conf_fwt(), 4096/fc). Chosen.
 */
#define LATE_FC 200000U

struct queued {
	enum rf_conf_ans kind;
	uint8_t data[ANSWER_MAX];
	size_t bits;
	/* Parity bits the case gave, laid out as in struct nfcs_rf_frame. */
	uint8_t par[ANSWER_MAX / 8];
	bool has_par;
	uint16_t coll_bit;
	uint32_t delay_ms;
};

static struct {
	struct queued q[QUEUE_LEN];
	size_t head;
	size_t count;
	/* The answer of the frame on air, taken by card 0, read by card 1. */
	struct queued cur;
	bool cur_valid;
	uint32_t rf_base;
	uint32_t spi_base;
	uint32_t violations_base;
	uint8_t sent_tx[ST25R3916_FIFO_SIZE];
	uint8_t sent_par[ST25R3916_FIFO_SIZE / 8];
	/* The last frames the B, F and V cards received, newest at bfv_head - 1. */
	struct {
		uint8_t data[ANSWER_MAX];
		size_t len;
		bool eod_ok;
		bool eof_only;
	} bfv_log[QUEUE_LEN];
	size_t bfv_head;
	size_t bfv_count;
} far;

static uint16_t crc_a(const uint8_t *data, size_t len)
{
	return crc16_ccitt(CRC_A_PRESET, data, len);
}

static uint8_t bit_at(const uint8_t *data, size_t i)
{
	return (data[i / 8U] >> (i % 8U)) & 1U;
}

static void slot_put(struct st25r3916_emul_listen_frame *a, uint8_t v)
{
	if (v != 0U) {
		a->sym[a->slots / 8U] |= (uint8_t)BIT(a->slots % 8U);
	}
	a->slots++;
}

/* The poll frame carried CRC_A: whole bytes whose last two are the CRC_A of the rest. */
static bool poll_had_crc(const struct st25r3916_emul_poll_frame *f)
{
	size_t len = f->bits / 8U;

	if ((f->bits % 8U) != 0U || len < 3U) {
		return false;
	}
	return crc_a(f->data, len - 2U) == sys_get_le16(&f->data[len - 2U]);
}

/*
 * Lay out @p bits of @p data as bit periods: data bits least significant
 * first, the odd parity bit after each byte of the frame (Digital 2.3
 * section 6.3.3). After an SDD frame that ended @p split bits into a byte,
 * the first 8 - split bits complete that byte (section 6.3.4); the parity
 * bit after them is undefined there and sent as 0. A partial last byte has
 * no parity bit. @p flip_parity inverts the first parity bit; @p drop_last
 * leaves the last parity bit out.
 */
static void encode(struct st25r3916_emul_listen_frame *a, const uint8_t *data, size_t bits,
		   uint8_t split, bool flip_parity, bool drop_last)
{
	size_t chunk = (split != 0U) ? (8U - split) : 8U;
	size_t i = 0U;
	bool first = true;

	while (i < bits) {
		size_t n = MIN(chunk, bits - i);
		uint8_t ones = 0U;
		bool last = (i + n) >= bits;

		for (size_t k = 0; k < n; k++) {
			uint8_t v = bit_at(data, i + k);

			ones += v;
			slot_put(a, v);
		}
		i += n;
		if (n == chunk && !(last && drop_last)) {
			uint8_t par = (split != 0U && first) ? 0U : (uint8_t)((ones & 1U) == 0U);

			if (first && flip_parity) {
				par ^= 1U;
			}
			slot_put(a, par);
		}
		first = false;
		chunk = 8U;
	}
}

/*
 * Caller parity: each whole byte of @p data, least significant bit first,
 * then its parity bit from @p par, or the odd one (Digital 2.3 section 6.3.3)
 * with the first inverted by @p flip_parity where @p par is NULL; a partial
 * last byte without one.
 */
static void encode_par(struct st25r3916_emul_listen_frame *a, const uint8_t *data, size_t bits,
		       const uint8_t *par, bool flip_parity)
{
	for (size_t i = 0U; i < bits; i += 8U) {
		size_t n = MIN(8U, bits - i);
		uint8_t ones = 0U;
		uint8_t p;

		for (size_t k = 0; k < n; k++) {
			uint8_t v = bit_at(data, i + k);

			ones += v;
			slot_put(a, v);
		}
		if (n < 8U) {
			break;
		}
		if (par != NULL) {
			p = bit_at(par, i / 8U);
		} else {
			p = (uint8_t)((ones & 1U) == 0U) ^ ((flip_parity && i == 0U) ? 1U : 0U);
		}
		slot_put(a, p);
	}
}

/* FDT_A,LISTEN,MIN after a last bit 1: 9 x 128/fc + 84/fc (Digital 2.3 Tables 22, 23, 109). */
#define FDT_LISTEN_FC (9U * 128U + 84U)

static bool card_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		       struct st25r3916_emul_listen_frame *answer)
{
	uintptr_t card = (uintptr_t)ctx;
	struct queued *c = &far.cur;
	uint8_t buf[ANSWER_MAX + 2];
	size_t bits;
	uint8_t split = 0U;

	if (card == 0U) {
		far.cur_valid = far.count > 0U;
		if (far.cur_valid) {
			far.cur = far.q[far.head];
			far.head = (far.head + 1U) % QUEUE_LEN;
			far.count--;
		}
	}
	if (!far.cur_valid || c->kind == RF_CONF_ANS_NONE || c->kind == RF_CONF_ANS_HOLD) {
		return false;
	}
	if (card != 0U && c->kind != RF_CONF_ANS_COLLISION) {
		return false;
	}

	bits = c->bits;
	memcpy(buf, c->data, DIV_ROUND_UP(bits, 8U));
	if (!frame->parity) {
		/* A caller-parity frame: its bits are a stream with parity bits in it. */
		if (card != 0U) {
			buf[c->coll_bit / 8U] ^= (uint8_t)BIT(c->coll_bit % 8U);
		}
		answer->delay_fc = FDT_LISTEN_FC;
		if (c->kind == RF_CONF_ANS_LATE) {
			answer->delay_fc = LATE_FC;
		} else if (c->delay_ms > 0U) {
			answer->delay_fc += c->delay_ms * FC_PER_MS;
		}
		encode_par(answer, buf, bits, c->has_par ? c->par : NULL,
			   c->kind == RF_CONF_ANS_PARITY_BAD);
		return answer->slots > 0U;
	}
	if ((bits % 8U) == 0U && bits >= 8U &&
	    (poll_had_crc(frame) || c->kind == RF_CONF_ANS_CRC_BAD)) {
		uint16_t crc = crc_a(buf, bits / 8U);

		if (c->kind == RF_CONF_ANS_CRC_BAD) {
			crc ^= 0xFFFFU;
		}
		sys_put_le16(crc, &buf[bits / 8U]);
		bits += 16U;
	}
	if (frame->bits >= 16U && (frame->bits % 8U) != 0U) {
		split = frame->bits % 8U;
	}
	if (card != 0U) {
		/* The second card differs from coll_bit on. */
		buf[c->coll_bit / 8U] ^= (uint8_t)BIT(c->coll_bit % 8U);
	}

	answer->delay_fc = FDT_LISTEN_FC;
	if (c->kind == RF_CONF_ANS_LATE) {
		answer->delay_fc = LATE_FC;
	} else if (c->delay_ms > 0U) {
		answer->delay_fc += c->delay_ms * FC_PER_MS;
	}
	encode(answer, buf, bits, split, c->kind == RF_CONF_ANS_PARITY_BAD,
	       c->kind == RF_CONF_ANS_FRAMING_BAD);
	return answer->slots > 0U;
}

static void card_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

/* A card of NFC-B, NFC-F or NFC-V: card 0 takes the queue entry, card 1 joins a collision. */
static bool bfv_card_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
			   struct st25r3916_emul_card_tx *tx)
{
	uintptr_t card = (uintptr_t)ctx & 1U;
	struct queued *c = &far.cur;

	if (card == 0U) {
		size_t at = far.bfv_head % QUEUE_LEN;

		far.bfv_log[at].len = MIN(rx->len, (size_t)ANSWER_MAX);
		if (rx->data != NULL) {
			memcpy(far.bfv_log[at].data, rx->data, far.bfv_log[at].len);
		}
		far.bfv_log[at].eod_ok = rx->eod_ok;
		far.bfv_log[at].eof_only = rx->eof_only;
		far.bfv_head++;
		far.bfv_count = MIN(far.bfv_count + 1U, (size_t)QUEUE_LEN);

		far.cur_valid = far.count > 0U;
		if (far.cur_valid) {
			far.cur = far.q[far.head];
			far.head = (far.head + 1U) % QUEUE_LEN;
			far.count--;
		}
	}
	if (!far.cur_valid || c->kind == RF_CONF_ANS_NONE || c->kind == RF_CONF_ANS_HOLD ||
	    (c->bits < 8U)) {
		return false;
	}
	if (card != 0U && c->kind != RF_CONF_ANS_COLLISION) {
		return false;
	}
	tx->len = c->bits / 8U;
	memcpy(tx->data, c->data, tx->len);
	if (card != 0U) {
		tx->data[c->coll_bit / 8U] ^= (uint8_t)BIT(c->coll_bit % 8U);
	}
	tx->bad_eod = c->kind == RF_CONF_ANS_CRC_BAD;
	/* NFC-B and NFC-F as soon as an NFC-A card; NFC-V at the cards' default. */
	tx->delay_fc = ((uintptr_t)ctx < 4U) ? FDT_LISTEN_FC : 0U;
	if (c->kind == RF_CONF_ANS_LATE) {
		tx->delay_fc = LATE_FC;
	} else if (c->delay_ms > 0U) {
		tx->delay_fc += c->delay_ms * FC_PER_MS;
	}
	return true;
}

static void listen_reset(void);

static void peer_reset(void)
{
	listen_reset();
	st25r3916_emul_listeners_clear(target_emul);
	st25r3916_emul_answer_clear(target_emul);
	st25r3916_emul_rf_faults(target_emul, 0U);
	st25r3916_emul_fail(target_emul, 0U, 0U, 0);
	memset(&far, 0, sizeof(far));
	for (uintptr_t i = 0U; i < 2U; i++) {
		const struct st25r3916_emul_listener l = {
			.field = card_field, .frame = card_frame, .ctx = (void *)i};

		(void)st25r3916_emul_listener_add(target_emul, &l);
	}
	st25r3916_emul_cards_clear(target_emul);
	for (uintptr_t t = 0U; t < 3U; t++) {
		for (uintptr_t i = 0U; i < 2U; i++) {
			const struct st25r3916_emul_card c = {
				.tech = (enum st25r3916_emul_card_tech)t,
				.frame = bfv_card_frame,
				.ctx = (void *)(2U * t + i),
			};

			(void)st25r3916_emul_card_add(target_emul, &c);
		}
	}
	far.rf_base = st25r3916_emul_rf_frame_count(target_emul);
	far.spi_base = st25r3916_emul_frame_count(target_emul);
	far.violations_base = st25r3916_emul_violations(target_emul);
}

static void queue_put(void *arg)
{
	const struct queued *q = arg;

	if (far.count < QUEUE_LEN) {
		far.q[(far.head + far.count) % QUEUE_LEN] = *q;
		far.count++;
	}
}

static void peer_answer(const struct rf_conf_answer *in)
{
	struct queued q = {
		.kind = in->kind,
		.bits = MIN(in->bits, 8U * ANSWER_MAX),
		.coll_bit = in->coll_bit,
		.delay_ms = in->delay_ms,
	};
	bool waits = in->kind == RF_CONF_ANS_HOLD || in->delay_ms > 0U;

	if (in->data != NULL) {
		memcpy(q.data, in->data, DIV_ROUND_UP(q.bits, 8U));
	}
	if (in->par != NULL) {
		memcpy(q.par, in->par, DIV_ROUND_UP(q.bits / 8U, 8U));
		q.has_par = true;
	}
	st25r3916_emul_rf_faults(target_emul, waits ? ST25R3916_EMUL_RF_NRT_HANGS : 0U);
	st25r3916_emul_listeners_run(target_emul, queue_put, &q);
}

static size_t peer_sent_count(void)
{
	return st25r3916_emul_rf_frame_count(target_emul) - far.rf_base;
}

/* The chip is in a B, F or V reader mode (Mode definition om, DS12484 Table 23). */
static bool mode_is_bfv(void)
{
	uint8_t mode = 0U;

	(void)st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION, &mode);
	unsigned int om = FIELD_GET(ST25R3916_FIELD_OM, mode);

	return (om == 2U) || (om == 3U) || (om == 14U);
}

static bool peer_sent(size_t i, struct rf_conf_sent *out)
{
	struct st25r3916_emul_rf_frame rec;
	size_t n = peer_sent_count();

	if (i >= n || st25r3916_emul_rf_frame_get(target_emul, n - 1U - i, &rec) != 0) {
		return false;
	}
	*out = (struct rf_conf_sent){.tx = far.sent_tx};
	if (mode_is_bfv()) {
		size_t at;

		if (i >= far.bfv_count) {
			return false;
		}
		at = (far.bfv_head - 1U - i) % QUEUE_LEN;
		memcpy(far.sent_tx, far.bfv_log[at].data, far.bfv_log[at].len);
		out->tx_bits = far.bfv_log[at].len * 8U;
		out->flags = (far.bfv_log[at].eod_ok ? NFCS_RF_TX_CRC : 0U) |
			     (far.bfv_log[at].eof_only ? NFCS_RF_ISOLATED_EOF : 0U) |
			     (rec.crc_check ? NFCS_RF_RX_CRC : 0U);
		return true;
	}
	if (rec.cmd == ST25R3916_CMD_TRANSMIT_REQA || rec.cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
		far.sent_tx[0] = (rec.cmd == ST25R3916_CMD_TRANSMIT_REQA) ? SENS_REQ : ALL_REQ;
		out->tx_bits = 7U;
		out->flags = NFCS_RF_SHORT_FRAME;
		return true;
	}
	if (rec.no_tx_par) {
		/* The stream the chip sent: 9 bits a byte and its parity bit (Digital 2.3 6.3.3).
		 */
		size_t bits = (rec.len - ((rec.last_bits != 0U) ? 1U : 0U)) * 8U + rec.last_bits;
		size_t at = 0U;
		size_t n = 0U;

		memset(far.sent_tx, 0, sizeof(far.sent_tx));
		memset(far.sent_par, 0, sizeof(far.sent_par));
		while (at < bits) {
			size_t take = MIN(8U, bits - at);

			for (size_t k = 0; k < take; k++) {
				far.sent_tx[n / 8U] |=
					(uint8_t)(bit_at(rec.bytes, at + k) << (n % 8U));
				n++;
			}
			at += take;
			if (take == 8U && at < bits) {
				far.sent_par[(n / 8U - 1U) / 8U] |=
					(uint8_t)(bit_at(rec.bytes, at) << ((n / 8U - 1U) % 8U));
				at++;
			}
		}
		out->tx_bits = n;
		out->tx_par = far.sent_par;
		out->flags = NFCS_RF_CALLER_PARITY;
		return true;
	}
	memcpy(far.sent_tx, rec.bytes, rec.len);
	out->tx_bits = (rec.len - ((rec.last_bits != 0U) ? 1U : 0U)) * 8U + rec.last_bits;
	out->flags = (rec.tx_crc ? NFCS_RF_TX_CRC : 0U) | (rec.crc_check ? NFCS_RF_RX_CRC : 0U) |
		     (rec.antcl ? NFCS_RF_SDD_FRAME : 0U);
	return true;
}

static void peer_fail_next(enum rf_conf_op op, int err)
{
	if (op == RF_CONF_OP_CHIP_RESET) {
		/*
		 * The chip reset takes its milder steps as best effort and always
		 * goes through Power-down: it fails when that write does.
		 */
		st25r3916_emul_fail_power_down(target_emul, 1U);
		return;
	}
	st25r3916_emul_fail(target_emul, 0U, 1U, err);
}

static unsigned int peer_calls(void)
{
	return st25r3916_emul_frame_count(target_emul) - far.spi_base;
}

static unsigned int peer_violations(void)
{
	return st25r3916_emul_violations(target_emul) - far.violations_base;
}

static bool peer_field_on(void)
{
	return st25r3916_emul_field_is_on(target_emul);
}

static void peer_lpcd_change(void)
{
	st25r3916_emul_wake_up_change(target_emul);
}

/* Listen: the reader model, played by a thread of its own. */

#define STEP_MAX        32U
#define READER_POLL     K_USEC(200)
#define READER_PATIENCE 1000U
#define READER_STACK    3072

/* SLP_REQ, Digital 2.3 Table 21. */
static const uint8_t slp_req[2] = {0x50, 0x00};

struct step {
	enum rf_conf_step_kind kind;
	uint8_t data[STEP_MAX];
	size_t bits;
	atomic_val_t gen;
};

K_MSGQ_DEFINE(steps, sizeof(struct step), 8, 4);
static atomic_t gen;

static bool until(bool (*ready)(void), atomic_val_t g)
{
	for (unsigned int i = 0U; i < READER_PATIENCE; i++) {
		if (atomic_get(&gen) != g) {
			return false;
		}
		if (ready()) {
			return true;
		}
		k_sleep(READER_POLL);
	}
	return false;
}

static bool activatable(void)
{
	enum st25r3916_emul_pta s = st25r3916_emul_pta_state(target_emul);

	return (s == ST25R3916_EMUL_PTA_IDLE) || (s == ST25R3916_EMUL_PTA_HALT);
}

static bool rx_ready(void)
{
	return st25r3916_emul_reader_rx_ready(target_emul);
}

/* The chip is in FeliCa passive target mode (DS12484 Table 24, om 0100b). */
static bool listening_f(void)
{
	uint8_t mode = 0U;

	(void)st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION, &mode);
	return FIELD_GET(ST25R3916_FIELD_OM, mode) == 4U;
}

/* SENSF_REQ for any System Code, RC 00h, one slot. Digital 2.3 Table 42. */
static const uint8_t sensf_req[6] = {0x06, 0x00, 0xFF, 0xFF, 0x00, 0x00};

static void play_f(const struct step *s)
{
	uint32_t crc = ST25R3916_EMUL_READER_CRC;

	switch (s->kind) {
	case RF_CONF_STEP_ACTIVATE:
		if (until(activatable, s->gen)) {
			(void)st25r3916_emul_reader_send_f(target_emul, sensf_req,
							   sizeof(sensf_req), crc, NULL, 0U, NULL);
		}
		break;
	case RF_CONF_STEP_FRAME:
	case RF_CONF_STEP_FRAME_DAMAGED:
		if (s->kind == RF_CONF_STEP_FRAME_DAMAGED) {
			crc |= ST25R3916_EMUL_READER_BAD_CRC;
		}
		if (until(rx_ready, s->gen)) {
			(void)st25r3916_emul_reader_send_f(target_emul, s->data, s->bits / 8U, crc,
							   NULL, 0U, NULL);
		}
		break;
	default:
		break;
	}
}

static void play(const struct step *s)
{
	if ((s->kind != RF_CONF_STEP_FIELD_ON) && (s->kind != RF_CONF_STEP_FIELD_OFF) &&
	    listening_f()) {
		play_f(s);
		return;
	}
	switch (s->kind) {
	case RF_CONF_STEP_FIELD_ON:
		st25r3916_emul_reader_field(target_emul, true);
		break;
	case RF_CONF_STEP_FIELD_OFF:
		st25r3916_emul_reader_field(target_emul, false);
		break;
	case RF_CONF_STEP_ACTIVATE:
		if (until(activatable, s->gen)) {
			(void)st25r3916_emul_reader_activate(target_emul, true, NULL, NULL, NULL);
		}
		break;
	case RF_CONF_STEP_SLEEP_REQ:
		if (until(rx_ready, s->gen)) {
			(void)st25r3916_emul_reader_send(target_emul, slp_req, 16U,
							 ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL);
		}
		break;
	default:
		if (until(rx_ready, s->gen)) {
			(void)st25r3916_emul_reader_send(
				target_emul, s->data, s->bits,
				ST25R3916_EMUL_READER_CRC | ((s->kind == RF_CONF_STEP_FRAME_DAMAGED)
								     ? ST25R3916_EMUL_READER_BAD_CRC
								     : 0U),
				NULL, 0U, NULL);
		}
		break;
	}
}

static void reader_entry(void *p1, void *p2, void *p3)
{
	struct step s;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		(void)k_msgq_get(&steps, &s, K_FOREVER);
		if (s.gen == atomic_get(&gen)) {
			play(&s);
		}
	}
}

/* More urgent than the test thread: a step runs as soon as that thread waits. */
K_THREAD_DEFINE(reader, READER_STACK, reader_entry, NULL, NULL, NULL,
		CONFIG_ZTEST_THREAD_PRIORITY - 1, 0, 0);

/* The reader model: queued steps dropped, its field off. */
static void listen_reset(void)
{
	(void)atomic_inc(&gen);
	k_msgq_purge(&steps);
	st25r3916_emul_reader_field(target_emul, false);
}

static void peer_step(const struct rf_conf_step *in)
{
	struct step s = {.kind = in->kind, .bits = in->bits, .gen = atomic_get(&gen)};

	if (in->data != NULL) {
		memcpy(s.data, in->data, MIN(DIV_ROUND_UP(in->bits, 8U), STEP_MAX));
	}
	zassert_equal(k_msgq_put(&steps, &s, K_NO_WAIT), 0, "reader queue full");
}

static enum rf_conf_listener peer_listener(void)
{
	uint8_t mode = 0U;
	uint8_t op = 0U;

	(void)st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION, &mode);
	(void)st25r3916_emul_reg_get(target_emul, ST25R3916_REG_OPERATION_CONTROL, &op);
	switch (st25r3916_emul_pta_state(target_emul)) {
	case ST25R3916_EMUL_PTA_POWER_OFF:
		/* Without a field a listening chip waits in POWER OFF (Table 69): idle here. */
		return ((mode & ST25R3916_BIT_TARG) != 0U && (op & ST25R3916_BIT_RX_EN) != 0U)
			       ? RF_CONF_LISTENER_IDLE
			       : RF_CONF_LISTENER_OFF;
	case ST25R3916_EMUL_PTA_ACTIVE:
	case ST25R3916_EMUL_PTA_ACTIVE_STAR:
		return RF_CONF_LISTENER_ACTIVE;
	case ST25R3916_EMUL_PTA_IDLE:
		return st25r3916_emul_reader_f_active(target_emul) ? RF_CONF_LISTENER_ACTIVE
								   : RF_CONF_LISTENER_IDLE;
	case ST25R3916_EMUL_PTA_HALT:
	case ST25R3916_EMUL_PTA_READY_L1_STAR:
	case ST25R3916_EMUL_PTA_READY_L2_STAR:
		return RF_CONF_LISTENER_SLEEP;
	default:
		return RF_CONF_LISTENER_IDLE;
	}
}

/*
 * The identity as the passive target memory holds it (DS12484 Table 7,
 * DS13541 Table 8; the layout the chip layer chose), the size from nfc_id
 * (DS12484 Table 36).
 */
static const void *peer_identity(enum nfcs_tech tech)
{
	static struct nfcs_listen_a id;
	static struct nfcs_listen_f idf;
	uint8_t pt[ST25R3916_PT_MEMORY_SIZE];
	uint8_t aux = 0U;

	st25r3916_emul_pt_memory_get(target_emul, pt);
	if (tech == NFCS_TECH_F) {
		/* NFCF_SC at 15, NFCID2 at 18, PAD at 26 (DS12484 Table 7, Table 8). */
		memcpy(idf.system_code, &pt[15], sizeof(idf.system_code));
		memcpy(idf.nfcid2, &pt[18], sizeof(idf.nfcid2));
		memcpy(idf.pad, &pt[26], sizeof(idf.pad));
		return &idf;
	}
	(void)st25r3916_emul_reg_get(target_emul, ST25R3916_REG_AUXILIARY_DEFINITION, &aux);
	memset(&id, 0, sizeof(id));
	id.nfcid1_len = (FIELD_GET(ST25R3916_FIELD_NFC_ID, aux) == 1U) ? 7U : 4U;
	memcpy(id.nfcid1, pt, id.nfcid1_len);
	id.sens_res[0] = pt[10];
	id.sens_res[1] = pt[11];
	id.sel_res = pt[(id.nfcid1_len == 7U) ? 13 : 12];
	return &id;
}

static const struct rf_conf_peer peer = {
	.reset = peer_reset,
	.step = peer_step,
	.listener = peer_listener,
	.identity = peer_identity,
	.answer = peer_answer,
	.sent_count = peer_sent_count,
	.sent = peer_sent,
	.fail_next = peer_fail_next,
	.calls = peer_calls,
	.violations = peer_violations,
	.field_on = peer_field_on,
	.lpcd_change = peer_lpcd_change,
};

const struct rf_conf_target rf_conf_target = {
	.name = "st25r3916",
	.rf = NFCS_RF_DT_GET(CHIP_NODE),
	.session = NULL,
	.peer = &peer,
	/*
	 * No RF_CONF_CLAIM_ENODEV: only a chip device that is not ready gives
	 * -ENODEV (device_is_ready()), an initialised device cannot become
	 * unready, and fail_next can only fail SPI transfers (-EIO). The -ENODEV
	 * path is covered by test_unready_chip_is_enodev_and_second_chip_works
	 * on the node whose init never runs.
	 */
	.flags = 0U,
};

void target_far_end_reset(void)
{
	peer_reset();
}

static int target_init(void)
{
	/* Where the chip's EoF ends against a card's FDT (st25r3916_emul_set_eof()). */
	(void)st25r3916_emul_set_eof(target_emul, CONFIG_TEST_EOF_READING,
				     ST25R3916_EMUL_PAUSE_FC_DEFAULT);
	peer_reset();
	return 0;
}

SYS_INIT(target_init, APPLICATION, 0);
