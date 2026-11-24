/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 6.10 (FDT_A,LISTEN), Tables 22
 *          and 23; ISO/IEC 14443-3:2018 section 6.2.3.1 (odd parity)
 */

/* Card models in the field of the emulated ST25R3916 (st25r3916_emul_card.h). */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/init.h>
#include <zephyr/sys/util.h>

#include "st25r3916_emul.h"
#include "st25r3916_emul_bfv.h"
#include "st25r3916_emul_card.h"

/* FDT_A,LISTEN at n = 9: n x 128 + 84 after a last bit 1, + 20 after a 0. Tables 22, 23. */
#define FDT_N_MIN 9U
#define BIT_FC    128U
#define FDT_ADD_1 84U
#define FDT_ADD_0 20U

BUILD_ASSERT((CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX + 2U) * 9U <=
		     ST25R3916_EMUL_LISTEN_SLOTS_MAX,
	     "a card answer must fit an emulator listener answer");

static uint8_t bit_of(const uint8_t *d, size_t i)
{
	return (uint8_t)((d[i / 8U] >> (i % 8U)) & 1U);
}

/* Odd parity: the bit that makes the ones of the byte and it odd. */
static uint8_t parity_of(uint8_t b)
{
	b ^= (uint8_t)(b >> 4);
	b ^= (uint8_t)(b >> 2);
	b ^= (uint8_t)(b >> 1);
	return (uint8_t)((b & 1U) ^ 1U);
}

static void slot_put(struct st25r3916_emul_listen_frame *ans, uint8_t v)
{
	if (v != 0U) {
		ans->sym[ans->slots / 8U] |= (uint8_t)BIT(ans->slots % 8U);
	}
	ans->slots++;
}

static void on_field(void *ctx, bool on)
{
	struct st25r3916_emul_antenna *c = ctx;

	c->field = on;
	if (c->card != NULL) {
		nfcs_card_model_field(c->card, on);
	}
}

static bool on_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		     struct st25r3916_emul_listen_frame *answer)
{
	struct st25r3916_emul_antenna *c = ctx;
	size_t bits = 0U;
	uint8_t last;

	if ((c->card == NULL) || (frame->bits == 0U) || ((frame->bits >= 8U) && !frame->parity)) {
		/* No card, or a frame without parity bits, which no NFC-A card takes. */
		return false;
	}
	if (!nfcs_card_model_rf_a(c->card, frame->data, frame->bits, c->tx, sizeof(c->tx), &bits)) {
		return false;
	}
	/* The poller's last bit before EoF: a parity bit after a whole byte, else a data bit. */
	if ((frame->bits % 8U) == 0U) {
		last = parity_of(frame->data[(frame->bits / 8U) - 1U]);
	} else {
		last = bit_of(frame->data, (size_t)frame->bits - 1U);
	}
	answer->delay_fc = (FDT_N_MIN * BIT_FC) + ((last != 0U) ? FDT_ADD_1 : FDT_ADD_0);
	answer->slots = 0U;
	if (bits < 8U) {
		for (size_t i = 0U; i < bits; i++) {
			slot_put(answer, bit_of(c->tx, i));
		}
	} else {
		for (size_t i = 0U; i < (bits / 8U); i++) {
			for (size_t j = 0U; j < 8U; j++) {
				slot_put(answer, bit_of(c->tx, (i * 8U) + j));
			}
			slot_put(answer, parity_of(c->tx[i]));
		}
	}
	return true;
}

struct swap {
	struct st25r3916_emul_antenna *c;
	struct nfcs_card_model *card;
};

static void swap_run(void *arg)
{
	struct swap *s = arg;
	struct st25r3916_emul_antenna *c = s->c;

	if (c->card != NULL) {
		nfcs_card_model_field(c->card, false);
	}
	c->card = s->card;
	if (c->card != NULL) {
		/* A card placed again starts from power-up. */
		nfcs_card_model_field(c->card, false);
		if (c->field) {
			nfcs_card_model_field(c->card, true);
		}
	}
}

/* The NFC-B or NFC-V card of the emulator's card path (st25r3916_emul_bfv.h). */
static void bv_field(void *ctx, bool on)
{
	nfcs_card_model_field(ctx, on);
}

/*
 * A frame as the emulator hands it to a card: without its EoD. A frame whose
 * EoD is wrong, or whose NFC-V coding is broken, is not one the card takes.
 */
static bool bv_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
		     struct st25r3916_emul_card_tx *tx)
{
	struct nfcs_card_model *card = ctx;
	size_t len = 0U;
	bool bad = false;
	bool ok;

	if (!rx->eof_only && (!rx->eod_ok || rx->coding_error || (rx->data == NULL))) {
		return false;
	}
	if (card->tech == NFCS_CARD_MODEL_TECH_V) {
		ok = nfcs_card_model_rf_v(card, rx->data, rx->len, rx->eof_only, false, tx->data,
					  sizeof(tx->data), &len, &bad);
	} else {
		ok = !rx->eof_only && nfcs_card_model_rf_b(card, rx->data, rx->len, tx->data,
							   sizeof(tx->data), &len, &bad);
	}
	if (!ok || (len == 0U) || (len > sizeof(tx->data))) {
		return false;
	}
	tx->len = len;
	tx->bad_eod = bad;
	return true;
}

/* The NFC-A listener leaves the field with its card, and the antenna is told so. */
static void a_out(struct st25r3916_emul_antenna *c)
{
	struct swap s = {.c = c, .card = NULL};

	if (st25r3916_emul_listener_strength(c->emul, c, 0U) == -ENOENT) {
		/* The emulator was reset, so no card is in its field. */
		c->card = NULL;
		return;
	}
	st25r3916_emul_listeners_run(c->emul, swap_run, &s);
}

static int place_bv(struct st25r3916_emul_antenna *c, struct nfcs_card_model *card)
{
	const struct st25r3916_emul_card ec = {
		.tech = (card->tech == NFCS_CARD_MODEL_TECH_V) ? ST25R3916_EMUL_CARD_V
							       : ST25R3916_EMUL_CARD_B,
		.field = bv_field,
		.frame = bv_frame,
		.ctx = card,
	};

	a_out(c);
	/* A card placed again starts from power-up; the emulator tells it the field's state. */
	nfcs_card_model_field(card, false);
	if (st25r3916_emul_card_add(c->emul, &ec) != 0) {
		return -ENOMEM;
	}
	c->bv = card;
	return 0;
}

static int place(void *ctx, struct nfcs_card_model *card)
{
	struct st25r3916_emul_antenna *c = ctx;
	struct swap s = {.c = c, .card = card};

	/* One card on the antenna: the card path of the emulator is emptied for every placement. */
	st25r3916_emul_cards_clear(c->emul);
	if (c->bv != NULL) {
		nfcs_card_model_field(c->bv, false);
		c->bv = NULL;
	}
	if ((card != NULL) && (card->tech != NFCS_CARD_MODEL_TECH_A)) {
		return place_bv(c, card);
	}

	if (st25r3916_emul_listener_strength(c->emul, c, 0U) == -ENOENT) {
		const struct st25r3916_emul_listener l = {
			.field = on_field,
			.frame = on_frame,
			.ctx = c,
		};

		/* Registered anew: the emulator was reset, so no card is in its field. */
		c->card = NULL;
		if ((card != NULL) && (st25r3916_emul_listener_add(c->emul, &l) != 0)) {
			return -ENOMEM;
		}
	}
	st25r3916_emul_listeners_run(c->emul, swap_run, &s);
	return 0;
}

static const struct nfcs_card_model_antenna_api api = {
	.techs = BIT(NFCS_CARD_MODEL_TECH_A) | BIT(NFCS_CARD_MODEL_TECH_B) |
		 BIT(NFCS_CARD_MODEL_TECH_V),
	.place = place,
};

int st25r3916_emul_antenna_register(struct st25r3916_emul_antenna *c, const struct emul *emul)
{
	c->emul = emul;
	c->card = NULL;
	c->bv = NULL;
	c->field = false;
	c->ant.reader = emul->dev;
	c->ant.api = &api;
	c->ant.ctx = c;
	return nfcs_card_model_antenna_register(&c->ant);
}

/* One antenna per enabled chip node of either compatible, registered at boot. */
#define CARD_DEFINE(node) static struct st25r3916_emul_antenna card_##node;
#define CARD_REGISTER(node)                                                                        \
	ret = st25r3916_emul_antenna_register(&card_##node, EMUL_DT_GET(node));                    \
	if (ret != 0) {                                                                            \
		return ret;                                                                        \
	}

DT_FOREACH_STATUS_OKAY(st_st25r3916, CARD_DEFINE)
DT_FOREACH_STATUS_OKAY(st_st25r3916b, CARD_DEFINE)

static int cards_init(void)
{
	int ret = 0;

	DT_FOREACH_STATUS_OKAY(st_st25r3916, CARD_REGISTER)
	DT_FOREACH_STATUS_OKAY(st_st25r3916b, CARD_REGISTER)
	return ret;
}

SYS_INIT(cards_init, APPLICATION, 0);
