/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20; NFC Forum Activity 2.3
 *          (2023-02-03) sections 6.6 and 6.10
 */

/* The NFC-A model and the ISO-DEP model joined on the emulated antenna; see isodep_card_emul.h. */

#include <string.h>

#include <zephyr/sys/util.h>

#include "isodep_card_emul.h"
#include "st25r3916_emul.h"

BUILD_ASSERT(NFCA_CARD_SLOTS_MAX <= ST25R3916_EMUL_LISTEN_SLOTS_MAX,
	     "a card answer must fit an emulator listener answer");
BUILD_ASSERT(ISODEP_CARD_FRAME_MAX * 9U <= ST25R3916_EMUL_LISTEN_SLOTS_MAX,
	     "an ISO-DEP frame must fit an emulator listener answer");

/* The card's ISO-DEP hook: every frame in ACTIVE_A goes to the ISO-DEP model first. */
static enum nfca_card_isodep hook(void *ctx, const struct nfca_card_rx *rx)
{
	struct isodep_emul_card *c = ctx;
	enum isodep_card_result r =
		isodep_card_frame(&c->iso, rx->data, rx->bits, rx->parity_ok, &c->tx);

	switch (r) {
	case ISODEP_CARD_PASS:
		return NFCA_CARD_ISODEP_PASS;
	case ISODEP_CARD_ANSWER:
		c->answer = true;
		return NFCA_CARD_ISODEP_STAY;
	case ISODEP_CARD_ANSWER_SLEEP:
		c->answer = true;
		return NFCA_CARD_ISODEP_SLEEP;
	case ISODEP_CARD_QUIET_SLEEP:
		return NFCA_CARD_ISODEP_SLEEP;
	case ISODEP_CARD_LEAVE:
		c->leave = true;
		return NFCA_CARD_ISODEP_STAY;
	default:
		return NFCA_CARD_ISODEP_STAY;
	}
}

static void card_field(void *ctx, bool on)
{
	struct isodep_emul_card *c = ctx;

	nfca_card_field(&c->card, on);
	if (!on) {
		isodep_card_reset(&c->iso);
	}
}

static bool card_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		       struct st25r3916_emul_listen_frame *answer)
{
	struct isodep_emul_card *c = ctx;
	const struct nfca_card_rx rx = {
		.data = frame->data,
		.bits = frame->bits,
		.parity_ok = frame->parity,
	};
	struct nfca_card_tx tx;
	bool answers;

	/* Out of ACTIVE_A the ISO-DEP layer is not active: a new selection starts it afresh. */
	if (nfca_card_state(&c->card) != NFCA_CARD_ACTIVE) {
		isodep_card_reset(&c->iso);
	}
	c->answer = false;
	c->leave = false;
	answers = nfca_card_frame(&c->card, &rx, &tx);
	if (c->leave) {
		nfca_card_set_present(&c->card, false);
		return false;
	}
	if (c->answer) {
		answer->delay_fc = c->tx.delay_fc;
		answer->slots = isodep_card_slots(&c->tx, answer->sym, sizeof(answer->sym));
		return answer->slots > 0U;
	}
	if (!answers) {
		return false;
	}
	answer->delay_fc = tx.delay_fc;
	answer->slots = tx.slots;
	memcpy(answer->sym, tx.sym, sizeof(tx.sym));

	return true;
}

int isodep_card_emul_attach(const struct emul *emul, struct isodep_emul_card *c,
			    struct nfca_card_config *ncfg, const struct isodep_card_config *icfg)
{
	const struct st25r3916_emul_listener listener = {
		.field = card_field,
		.frame = card_frame,
		.ctx = c,
	};

	memset(c, 0, sizeof(*c));
	ncfg->isodep_fn = hook;
	ncfg->isodep_ctx = c;
	nfca_card_init(&c->card, ncfg);
	isodep_card_init(&c->iso, icfg);

	return st25r3916_emul_listener_add(emul, &listener);
}

struct fault_arg {
	struct isodep_emul_card *c;
	const struct isodep_card_fault *fault;
	bool second;
};

static void fault_run(void *arg)
{
	struct fault_arg *a = arg;

	if (a->second) {
		isodep_card_set_fault2(&a->c->iso, a->fault);
	} else {
		isodep_card_set_fault(&a->c->iso, a->fault);
	}
}

void isodep_card_emul_set_fault(const struct emul *emul, struct isodep_emul_card *c,
				const struct isodep_card_fault *fault)
{
	struct fault_arg arg = {.c = c, .fault = fault};

	st25r3916_emul_listeners_run(emul, fault_run, &arg);
}

void isodep_card_emul_set_fault2(const struct emul *emul, struct isodep_emul_card *c,
				 const struct isodep_card_fault *fault)
{
	struct fault_arg arg = {.c = c, .fault = fault, .second = true};

	st25r3916_emul_listeners_run(emul, fault_run, &arg);
}

static void clear_run(void *arg)
{
	struct isodep_emul_card *c = arg;

	isodep_card_stats_clear(&c->iso);
}

void isodep_card_emul_stats_clear(const struct emul *emul, struct isodep_emul_card *c)
{
	st25r3916_emul_listeners_run(emul, clear_run, c);
}
