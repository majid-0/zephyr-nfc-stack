/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.3.3 (Standard Frame, parity bits), 6.6.3
 *          (SENS_RES), 6.9.1 (Table 21, SLP_REQ);
 *          Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.2 (states) and 8.13.8 (Table 43)
 */

/*
 * The radio the conformance suite runs against: the NFCT radio of the
 * devicetree node nfct, reached through NFCS_RF_DT_GET(), with the
 * peripheral model as the far end. A reader thread plays the reader steps in
 * order, as a reader on air would: an activation waits until the peripheral
 * is activated, and a frame until the receiver is armed, each for at most
 * READER_PATIENCE. A frame step with parity bits goes on air with exactly
 * those, each after its byte (Digital 2.3 section 6.3.3), and no CRC_A; a
 * frame the radio sent without the peripheral's parity, whole bytes packed
 * with their parity bits as 9 bits each, is read back the same way.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include "nfct_model.h"
#include "rf_conf.h"

#define STEP_MAX        32U
#define GROUP_BITS      9U
#define READER_POLL     K_USEC(200)
#define READER_PATIENCE 1000U
#define READER_STACK    3072

/* SLP_REQ, Digital 2.3 Table 21. */
static const uint8_t slp_req[2] = {0x50, 0x00};

struct step {
	enum rf_conf_step_kind kind;
	uint8_t data[STEP_MAX];
	size_t bits;
	bool has_par;
	uint8_t par[STEP_MAX / 8U];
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
	enum nfct_model_state s = nfct_model_state();

	return (s == NFCT_MODEL_IDLE) || (s == NFCT_MODEL_SLEEP);
}

static bool bit_of(const uint8_t *b, size_t i)
{
	return ((b[i / 8U] >> (i % 8U)) & 1U) != 0U;
}

static void put_bit(uint8_t *b, size_t i, bool v)
{
	if (v) {
		b[i / 8U] |= (uint8_t)BIT(i % 8U);
	}
}

/* The bits on air of a frame with the given parity bits: 9 per whole byte. */
static size_t air_of(const struct step *s, uint8_t *air)
{
	size_t n = 0U;

	for (size_t i = 0; i < s->bits; i++) {
		put_bit(air, n++, bit_of(s->data, i));
		if ((i % 8U) == 7U) {
			put_bit(air, n++, bit_of(s->par, i / 8U));
		}
	}
	return n;
}

static void play(const struct step *s)
{
	uint8_t air[DIV_ROUND_UP(STEP_MAX * GROUP_BITS, 8U)] = {0};

	uint8_t sel_res;
	uint8_t resp[8];
	size_t resp_bits;

	switch (s->kind) {
	case RF_CONF_STEP_FIELD_ON:
		nfct_model_field(true);
		break;
	case RF_CONF_STEP_FIELD_OFF:
		nfct_model_field(false);
		break;
	case RF_CONF_STEP_ACTIVATE:
		if (until(activatable, s->gen)) {
			(void)nfct_model_reader_activate(&sel_res);
		}
		break;
	case RF_CONF_STEP_SLEEP_REQ:
		if (until(nfct_model_rx_ready, s->gen)) {
			(void)nfct_model_reader_send(slp_req, 16U, NFCT_MODEL_CRC, resp,
						     sizeof(resp), &resp_bits);
		}
		break;
	default:
		if (s->has_par && (s->kind == RF_CONF_STEP_FRAME)) {
			if (until(nfct_model_rx_ready, s->gen)) {
				(void)nfct_model_reader_send_air(air, air_of(s, air));
			}
			break;
		}
		if (until(nfct_model_rx_ready, s->gen)) {
			(void)nfct_model_reader_send(
				s->data, s->bits,
				NFCT_MODEL_CRC | ((s->kind == RF_CONF_STEP_FRAME_DAMAGED)
							  ? NFCT_MODEL_BAD_CRC
							  : 0U),
				resp, sizeof(resp), &resp_bits);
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

static void peer_reset(void)
{
	(void)atomic_inc(&gen);
	k_msgq_purge(&steps);
	nfct_model_reset();
}

static void peer_step(const struct rf_conf_step *in)
{
	struct step s = {.kind = in->kind, .bits = in->bits, .gen = atomic_get(&gen)};

	if (in->data != NULL) {
		memcpy(s.data, in->data, MIN(DIV_ROUND_UP(in->bits, 8U), STEP_MAX));
	}
	if (in->par != NULL) {
		s.has_par = true;
		memcpy(s.par, in->par, MIN(DIV_ROUND_UP(in->bits / 8U, 8U), sizeof(s.par)));
	}
	s.bits = MIN(s.bits, 8U * STEP_MAX);
	zassert_equal(k_msgq_put(&steps, &s, K_NO_WAIT), 0, "reader queue full");
}

static size_t peer_sent_count(void)
{
	return nfct_model_sent_count();
}

static bool peer_sent(size_t i, struct rf_conf_sent *out)
{
	static struct nfct_model_frame f;
	static uint8_t data[NFCT_MODEL_FRAME_MAX];
	static uint8_t par[DIV_ROUND_UP(NFCT_MODEL_FRAME_MAX, 8U)];
	size_t groups;
	size_t n = 0U;

	if (!nfct_model_sent(i, &f)) {
		return false;
	}
	if (!f.parity && (f.air_bits >= 8U)) {
		/* Caller parity: 9 bits on air per byte, a partial last byte without one. */
		memset(data, 0, sizeof(data));
		memset(par, 0, sizeof(par));
		groups = f.air_bits / GROUP_BITS;
		for (size_t g = 0; g < groups; g++) {
			for (size_t b = 0; b < 8U; b++) {
				put_bit(data, n++, bit_of(f.air, (GROUP_BITS * g) + b));
			}
			put_bit(par, g, bit_of(f.air, (GROUP_BITS * g) + 8U));
		}
		for (size_t b = GROUP_BITS * groups; b < f.air_bits; b++) {
			put_bit(data, n++, bit_of(f.air, b));
		}
		*out = (struct rf_conf_sent){
			.listen = true,
			.flags = NFCS_RF_CALLER_PARITY,
			.tx = data,
			.tx_bits = n,
			.tx_par = par,
		};
		return true;
	}
	*out = (struct rf_conf_sent){
		.listen = true,
		.flags = f.crc ? NFCS_RF_TX_CRC : ((f.bits < 8U) ? NFCS_RF_SHORT_FRAME : 0U),
		.tx = f.data,
		.tx_bits = f.bits,
	};
	return true;
}

static void peer_advance_us(uint32_t us)
{
	/* fc = 13.56 MHz. */
	uint64_t fc = ((uint64_t)us * 1356U) / 100U;

	nfct_model_advance_fc((uint32_t)MIN(fc, (uint64_t)UINT32_MAX));
}

static void peer_fail_next(enum rf_conf_op op, int err)
{
	/* The chip does not answer: a clock controller not ready, or a disable that hangs. */
	nfct_model_fault(((op == RF_CONF_OP_CLAIM) && (err == -ENODEV))
				 ? NFCT_MODEL_FAULT_CLOCK_NOT_READY
				 : NFCT_MODEL_FAULT_STUCK_DISABLE);
}

static unsigned int peer_calls(void)
{
	return nfct_model_accesses();
}

static unsigned int peer_violations(void)
{
	return nfct_model_violations();
}

static bool peer_field_on(void)
{
	/* A listener has no field of its own. */
	return false;
}

static enum rf_conf_listener peer_listener(void)
{
	switch (nfct_model_state()) {
	case NFCT_MODEL_DISABLED:
		return RF_CONF_LISTENER_OFF;
	case NFCT_MODEL_ACTIVE:
		return RF_CONF_LISTENER_ACTIVE;
	case NFCT_MODEL_SLEEP:
	case NFCT_MODEL_READY_SLEEP:
		return RF_CONF_LISTENER_SLEEP;
	default:
		return RF_CONF_LISTENER_IDLE;
	}
}

/* The identity as the registers hold it (datasheet section 8.13.8, Table 43). */
static const void *peer_identity(enum nfcs_tech tech)
{
	static struct nfcs_listen_a id;
	uint32_t sens = nfct_model_reg(NFCT_SENSRES);
	uint32_t w[3] = {nfct_model_reg(NFCT_NFCID1_THIRDLAST),
			 nfct_model_reg(NFCT_NFCID1_SECONDLAST), nfct_model_reg(NFCT_NFCID1_LAST)};
	uint8_t all[10];

	ARG_UNUSED(tech);
	memset(&id, 0, sizeof(id));
	id.sens_res[0] = (uint8_t)sens;
	id.sens_res[1] = (uint8_t)(sens >> 8);
	id.sel_res = (uint8_t)nfct_model_reg(NFCT_SELRES);
	id.nfcid1_len = (FIELD_GET(NFCT_SENSRES_NFCIDSIZE_MASK, sens) == 2U)   ? 10U
			: (FIELD_GET(NFCT_SENSRES_NFCIDSIZE_MASK, sens) == 1U) ? 7U
									       : 4U;
	for (size_t i = 0; i < 10U; i++) {
		size_t r = (i < 3U) ? 0U : ((i < 6U) ? 1U : 2U);
		size_t nb = (r == 2U) ? 4U : 3U;
		size_t k = i - (3U * r);

		all[i] = (uint8_t)(w[r] >> (8U * (nb - 1U - k)));
	}
	memcpy(id.nfcid1, &all[10U - id.nfcid1_len], id.nfcid1_len);
	return &id;
}

static const struct rf_conf_peer peer = {
	.reset = peer_reset,
	.step = peer_step,
	.sent_count = peer_sent_count,
	.sent = peer_sent,
	.advance_us = peer_advance_us,
	.fail_next = peer_fail_next,
	.calls = peer_calls,
	.violations = peer_violations,
	.field_on = peer_field_on,
	.listener = peer_listener,
	.identity = peer_identity,
};

const struct rf_conf_target rf_conf_target = {
	.name = "nfct",
	.rf = NFCS_RF_DT_GET(DT_NODELABEL(nfct)),
	.session = NULL,
	.session_tech = NFCS_TECH_A,
	.peer = &peer,
	/*
	 * With automatic collision resolution kept on while selected, a frame
	 * with a CRC or parity error restarts collision resolution and ends the
	 * selection (datasheet section 8.13.8).
	 */
	.flags = RF_CONF_CLAIM_ENODEV | (IS_ENABLED(CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON)
						 ? RF_CONF_DAMAGED_FRAME_ENDS_SELECTION
						 : 0U),
};
