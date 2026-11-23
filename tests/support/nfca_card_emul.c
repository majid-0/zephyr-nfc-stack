/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <string.h>

#include <zephyr/sys/util.h>

#include "nfca_card_emul.h"
#include "st25r3916_emul.h"

BUILD_ASSERT(NFCA_CARD_SLOTS_MAX <= ST25R3916_EMUL_LISTEN_SLOTS_MAX,
	     "a card answer must fit an emulator listener answer");

static void card_field(void *ctx, bool on)
{
	nfca_card_field(ctx, on);
}

static bool card_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		       struct st25r3916_emul_listen_frame *answer)
{
	const struct nfca_card_rx rx = {
		.data = frame->data,
		.bits = frame->bits,
		.parity_ok = frame->parity,
	};
	struct nfca_card_tx tx;

	if (!nfca_card_frame(ctx, &rx, &tx)) {
		return false;
	}
	answer->delay_fc = tx.delay_fc;
	answer->slots = tx.slots;
	memcpy(answer->sym, tx.sym, sizeof(tx.sym));

	return true;
}

int nfca_card_emul_attach(const struct emul *emul, struct nfca_card *card)
{
	const struct st25r3916_emul_listener listener = {
		.field = card_field,
		.frame = card_frame,
		.ctx = card,
	};

	return st25r3916_emul_listener_add(emul, &listener);
}

struct present_arg {
	struct nfca_card *card;
	bool present;
};

static void present_run(void *arg)
{
	struct present_arg *a = arg;

	nfca_card_set_present(a->card, a->present);
}

void nfca_card_emul_set_present(const struct emul *emul, struct nfca_card *card, bool present)
{
	struct present_arg arg = {.card = card, .present = present};

	st25r3916_emul_listeners_run(emul, present_run, &arg);
}

struct fault_arg {
	struct nfca_card *card;
	const struct nfca_card_fault *fault;
};

static void fault_run(void *arg)
{
	struct fault_arg *a = arg;

	nfca_card_set_fault(a->card, a->fault);
}

void nfca_card_emul_set_fault(const struct emul *emul, struct nfca_card *card,
			      const struct nfca_card_fault *fault)
{
	struct fault_arg arg = {.card = card, .fault = fault};

	st25r3916_emul_listeners_run(emul, fault_run, &arg);
}

struct miss_arg {
	struct nfca_card *card;
	uint32_t after;
	uint32_t count;
};

static void miss_run(void *arg)
{
	struct miss_arg *a = arg;

	nfca_card_miss_fields(a->card, a->after, a->count);
}

void nfca_card_emul_miss_fields(const struct emul *emul, struct nfca_card *card, uint32_t after,
				uint32_t count)
{
	struct miss_arg arg = {.card = card, .after = after, .count = count};

	st25r3916_emul_listeners_run(emul, miss_run, &arg);
}

struct slp_arg {
	struct nfca_card *card;
	uint32_t count;
};

static void slp_run(void *arg)
{
	struct slp_arg *a = arg;

	nfca_card_ignore_slp_req(a->card, a->count);
}

void nfca_card_emul_ignore_slp_req(const struct emul *emul, struct nfca_card *card, uint32_t count)
{
	struct slp_arg arg = {.card = card, .count = count};

	st25r3916_emul_listeners_run(emul, slp_run, &arg);
}

int nfca_card_emul_strength(const struct emul *emul, struct nfca_card *card, uint8_t strength)
{
	return st25r3916_emul_listener_strength(emul, card, strength);
}
