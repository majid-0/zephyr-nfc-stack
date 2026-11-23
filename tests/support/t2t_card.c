/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 10, 11 and 20, Req 12.6.1.2;
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) Table 3, RQ_T2T_CSE_017; NFC Forum
 * Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK)
 */

/* The card model and the tag model joined; see t2t_card.h. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "st25r3916_emul.h"
#include "t2t_card.h"

BUILD_ASSERT(NFCA_CARD_SLOTS_MAX <= ST25R3916_EMUL_LISTEN_SLOTS_MAX,
	     "a card answer must fit an emulator listener answer");
BUILD_ASSERT(T2T_TAG_READ_ANSWER <= NFCA_CARD_T2T_ANSWER_MAX,
	     "a READ answer must fit the card's hook");

/*
 * SENS_RES byte 1 by NFCID1 size: b8 b7 = 00b, 01b, 10b for single, double,
 * triple size, and bit frame SDD in b1; byte 2 00h. Digital 2.3 Tables 10 and 11.
 */
#define SENS_RES_4  0x01U
#define SENS_RES_7  0x41U
#define SENS_RES_10 0x81U

/* Not a protocol value: the tag model does not wait, any valid timeout will do. */
#define TAG_XFER_TIMEOUT K_MSEC(100)

/* The card's Type 2 hook: one command to the tag model, its result as bits on air. */
static uint16_t tag_answer(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans)
{
	struct t2t_card *c = ctx;
	uint8_t rx[T2T_TAG_READ_ANSWER] = {0};
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = len,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = TAG_XFER_TIMEOUT,
	};
	struct t2t_card_entry *e = NULL;
	int ret;

	c->hooked = true;
	if (c->count < T2T_CARD_LOG_MAX) {
		e = &c->log[c->count];
		memset(e, 0, sizeof(*e));
		e->cmd = cmd[0];
		e->bno = len > 1U ? cmd[1] : 0U;
	}
	c->count++;

	ret = t2t_tag_exchange(c->tag, &xfer);
	if (ret == -EPROTO) {
		/* NACK, 4 bits. Digital 1.0 Table 53 (t2t_card.h). */
		ans[0] = T2T_CARD_NACK;
		return T2T_TAG_ACK_BITS;
	}
	if (ret != 0) {
		return 0U;
	}
	if (xfer.rx_len == T2T_TAG_READ_ANSWER && xfer.rx_last_bits == 0U) {
		/* READ: 16 bytes, CRC_A added by the card. T2TOP 1.1 Table 3. */
		memcpy(ans, rx, T2T_TAG_READ_ANSWER);
		return T2T_TAG_READ_ANSWER * 8U;
	}
	if (xfer.rx_len == 1U && xfer.rx_last_bits == T2T_TAG_ACK_BITS) {
		/* ACK or another 4-bit value. Digital 1.0 Table 55 (t2t_card.h). */
		ans[0] = rx[0] & BIT_MASK(T2T_TAG_ACK_BITS);
		return T2T_TAG_ACK_BITS;
	}

	return 0U;
}

static void card_field(void *ctx, bool on)
{
	struct t2t_card *c = ctx;

	nfca_card_field(&c->card, on);
	/* Field off or on: power-up, sector 0. T2TOP 1.1 RQ_T2T_CSE_017. */
	t2t_tag_power_up(c->tag);
}

static bool card_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		       struct st25r3916_emul_listen_frame *answer)
{
	struct t2t_card *c = ctx;
	const struct nfca_card_rx rx = {
		.data = frame->data,
		.bits = frame->bits,
		.parity_ok = frame->parity,
	};
	struct nfca_card_tx tx;
	uint32_t at = c->count;
	bool was_active = nfca_card_state(&c->card) == NFCA_CARD_ACTIVE;
	bool answers;

	if (c->leave_armed && was_active) {
		if (c->leave_left == 0U) {
			c->leave_armed = false;
			nfca_card_set_present(&c->card, false);
			t2t_tag_power_up(c->tag);
			return false;
		}
		c->leave_left--;
	}

	c->hooked = false;
	answers = nfca_card_frame(&c->card, &rx, &tx);
	if (was_active && nfca_card_state(&c->card) != NFCA_CARD_ACTIVE) {
		/* Fallen back, OTHER or SLP_REQ: the tag model's sector by its switch. */
		t2t_tag_fall_back(c->tag);
	}
	if (c->hooked && at < T2T_CARD_LOG_MAX) {
		c->log[at].answered = answers;
		c->log[at].delay_fc = answers ? tx.delay_fc : 0U;
	}
	if (!answers) {
		return false;
	}
	answer->delay_fc = tx.delay_fc;
	answer->slots = tx.slots;
	memcpy(answer->sym, tx.sym, sizeof(tx.sym));

	return true;
}

int t2t_card_attach(const struct emul *emul, struct t2t_card *c, const uint8_t *nfcid1, uint8_t len,
		    struct t2t_tag *tag)
{
	const struct st25r3916_emul_listener listener = {
		.field = card_field,
		.frame = card_frame,
		.ctx = c,
	};

	if (len != 4U && len != 7U && len != 10U) {
		return -EINVAL;
	}

	memset(c, 0, sizeof(*c));
	memcpy(c->cfg.nfcid1, nfcid1, len);
	c->cfg.nfcid1_len = len;
	c->cfg.sens_res[0] = len == 4U ? SENS_RES_4 : (len == 7U ? SENS_RES_7 : SENS_RES_10);
	c->cfg.sens_res[1] = 0x00U;
	c->cfg.sel_res = NFCA_CARD_SEL_RES_T2T;
	c->cfg.t2t_fn = tag_answer;
	c->cfg.t2t_ctx = c;
	/* A Type 2 tag falls back after a NACK or a silence. Digital 2.3 Req 12.6.1.2, NOTE. */
	c->cfg.t2t_error_idle = true;
	c->tag = tag;
	/* The card does the fall-backs and activations on air (t2t_tag.h, two levels). */
	tag->air = true;
	tag->pending = false;
	tag->sector = 0U;
	nfca_card_init(&c->card, &c->cfg);

	return st25r3916_emul_listener_add(emul, &listener);
}

struct leave_arg {
	struct t2t_card *c;
	uint32_t n;
};

static void leave_run(void *arg)
{
	struct leave_arg *a = arg;

	a->c->leave_armed = true;
	a->c->leave_left = a->n;
}

void t2t_card_leave_after(const struct emul *emul, struct t2t_card *c, uint32_t n)
{
	struct leave_arg arg = {.c = c, .n = n};

	st25r3916_emul_listeners_run(emul, leave_run, &arg);
}

static void clear_run(void *arg)
{
	struct t2t_card *c = arg;

	c->count = 0U;
	memset(c->log, 0, sizeof(c->log));
}

void t2t_card_log_clear(const struct emul *emul, struct t2t_card *c)
{
	st25r3916_emul_listeners_run(emul, clear_run, c);
}
