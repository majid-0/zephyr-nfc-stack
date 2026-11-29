/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 6.10 (FDT_A,LISTEN), Tables 22
 *          and 23; ISO/IEC 14443-3:2018 section 6.2.3.1 (odd parity); NFC Forum Digital
 *          Protocol 2.3 section 8.7.1 and Appendix B.4 (SENSF_RES time slots), Table 42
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

/*
 * NFC-F: a SENSF_RES in time slot n starts TDELAY + n x TTIMESLOT after the SENSF_REQ, TDELAY
 * 512 x 64/fc and TTIMESLOT 256 x 64/fc (Digital 2.3 section 8.7.1, Appendix B.4); a SENSF_REQ
 * is 6 bytes from LEN with command code 00h (Table 42).
 */
#define F_TDELAY_FC (512U * 64U)
#define F_TSLOT_FC  (256U * 64U)
#define F_REQ_LEN   6U
#define F_SENSF_REQ 0x00U

BUILD_ASSERT((CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX + 2U) * 9U <=
		     ST25R3916_EMUL_LISTEN_SLOTS_MAX,
	     "a card answer must fit an emulator listener answer");
BUILD_ASSERT(CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS <= ST25R3916_EMUL_LISTENERS_MAX,
	     "every NFC-A card of an antenna needs a listener of the emulator");

static uint8_t bit_of(const uint8_t *d, size_t i)
{
	return (uint8_t)((d[i / 8U] >> (i % 8U)) & 1U);
}

/* Odd parity: the bit that makes the ones of the byte and it odd. */
static uint8_t parity_of(uint8_t b)
{
	uint8_t x = b;

	x ^= (uint8_t)(x >> 4);
	x ^= (uint8_t)(x >> 2);
	x ^= (uint8_t)(x >> 1);
	return (uint8_t)((x & 1U) ^ 1U);
}

static void slot_put(struct st25r3916_emul_listen_frame *ans, uint8_t v)
{
	if (v != 0U) {
		ans->sym[ans->slots / 8U] |= (uint8_t)BIT(ans->slots % 8U);
	}
	ans->slots++;
}

/* The listener of one slot: the card in it, if any, hears the field and the frames. */
static void on_field(void *ctx, bool on)
{
	struct st25r3916_emul_slot *s = ctx;

	s->c->field = on;
	if (s->card != NULL) {
		nfcs_card_model_field(s->card, on);
	}
}

static bool on_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		     struct st25r3916_emul_listen_frame *answer)
{
	struct st25r3916_emul_slot *s = ctx;
	struct st25r3916_emul_antenna *c = s->c;
	size_t first = 0U;
	size_t end = 0U;
	uint8_t last;

	if ((s->card == NULL) || (frame->bits == 0U) || ((frame->bits >= 8U) && !frame->parity)) {
		/* No card, or a frame without parity bits, which no NFC-A card takes. */
		return false;
	}
	if (!nfcs_card_model_rf_a_part(s->card, frame->data, frame->bits, c->tx, sizeof(c->tx),
				       &first, &end)) {
		return false;
	}
	/* The poller's last bit before EoF: a parity bit after a whole byte, else a data bit. */
	if ((frame->bits % 8U) == 0U) {
		last = parity_of(frame->data[(frame->bits / 8U) - 1U]);
	} else {
		last = bit_of(frame->data, (size_t)frame->bits - 1U);
	}
	answer->delay_fc = ((uint32_t)FDT_N_MIN * BIT_FC) + ((last != 0U) ? FDT_ADD_1 : FDT_ADD_0);
	answer->slots = 0U;
	if ((end < 8U) && (first == 0U)) {
		/* A short frame: no parity bit (Digital 2.3 section 6.3.2). */
		for (size_t i = 0U; i < end; i++) {
			slot_put(answer, bit_of(c->tx, i));
		}
	} else {
		/*
		 * The data bits first to end, and after the eighth bit of each byte its
		 * odd parity bit: also after the byte a split SDD_REQ began.
		 */
		for (size_t i = first; i < end; i++) {
			slot_put(answer, bit_of(c->tx, i));
			if ((i % 8U) == 7U) {
				slot_put(answer, parity_of(c->tx[i / 8U]));
			}
		}
	}
	return true;
}

/* Run under the emulator's lock (st25r3916_emul_listeners_run()): a slot takes its card. */
struct swap {
	struct st25r3916_emul_slot *s;
	struct nfcs_card_model *card;
};

static void swap_run(void *arg)
{
	struct swap *w = arg;
	struct st25r3916_emul_slot *s = w->s;

	if (s->card != NULL) {
		nfcs_card_model_field(s->card, false);
	}
	s->card = w->card;
	if (s->card != NULL) {
		/* A card placed again starts from power-up. */
		nfcs_card_model_field(s->card, false);
		if (s->c->field) {
			nfcs_card_model_field(s->card, true);
		}
	}
}

/* The NFC-B, NFC-F or NFC-V card of the emulator's card path (st25r3916_emul_bfv.h). */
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
	uint8_t slot = 0U;
	bool bad = false;
	bool ok;

	if (!rx->eof_only && (!rx->eod_ok || rx->coding_error || (rx->data == NULL))) {
		return false;
	}
	if (card->tech == NFCS_CARD_MODEL_TECH_F) {
		ok = !rx->eof_only && nfcs_card_model_rf_f(card, rx->data, rx->len, tx->data,
							   sizeof(tx->data), &len, &slot, &bad);
		if (ok && (rx->len == F_REQ_LEN) && (rx->data[1] == F_SENSF_REQ)) {
			/* The SENSF_RES in its time slot; other answers at the default delay. */
			tx->delay_fc = F_TDELAY_FC + ((uint32_t)slot * F_TSLOT_FC);
		}
	} else if (card->tech == NFCS_CARD_MODEL_TECH_V) {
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

/* Registered listeners the emulator has lost (it was reset) are forgotten, and their cards. */
static void sync(struct st25r3916_emul_antenna *c)
{
	for (size_t i = 0U; i < ARRAY_SIZE(c->a); i++) {
		if (c->a[i].registered &&
		    (st25r3916_emul_listener_strength(c->emul, &c->a[i], 0U) == -ENOENT)) {
			/* The emulator was reset, so no card is in its field. */
			c->a[i].registered = false;
			c->a[i].card = NULL;
		}
	}
}

static int add_a(struct st25r3916_emul_antenna *c, struct nfcs_card_model *card)
{
	struct st25r3916_emul_slot *s = NULL;
	struct swap w = {.card = card};

	sync(c);
	for (size_t i = 0U; (i < ARRAY_SIZE(c->a)) && (s == NULL); i++) {
		if (c->a[i].card == NULL) {
			s = &c->a[i];
		}
	}
	if (s == NULL) {
		return -ENOMEM;
	}
	if (!s->registered) {
		const struct st25r3916_emul_listener l = {
			.field = on_field,
			.frame = on_frame,
			.ctx = s,
		};

		s->c = c;
		if (st25r3916_emul_listener_add(c->emul, &l) != 0) {
			return -ENOMEM;
		}
		s->registered = true;
	}
	w.s = s;
	st25r3916_emul_listeners_run(c->emul, swap_run, &w);
	return 0;
}

static int add_bv(struct st25r3916_emul_antenna *c, struct nfcs_card_model *card)
{
	const struct st25r3916_emul_card ec = {
		.tech = (card->tech == NFCS_CARD_MODEL_TECH_V)   ? ST25R3916_EMUL_CARD_V
			: (card->tech == NFCS_CARD_MODEL_TECH_F) ? ST25R3916_EMUL_CARD_F
								 : ST25R3916_EMUL_CARD_B,
		.field = bv_field,
		.frame = bv_frame,
		.ctx = card,
	};

	if (c->bv_count >= ARRAY_SIZE(c->bv)) {
		return -ENOMEM;
	}
	/* A card placed again starts from power-up; the emulator tells it the field's state. */
	nfcs_card_model_field(card, false);
	if (st25r3916_emul_card_add(c->emul, &ec) != 0) {
		return -ENOMEM;
	}
	c->bv[c->bv_count] = card;
	c->bv_count++;
	return 0;
}

static int add(void *ctx, struct nfcs_card_model *card)
{
	struct st25r3916_emul_antenna *c = ctx;

	return (card->tech == NFCS_CARD_MODEL_TECH_A) ? add_a(c, card) : add_bv(c, card);
}

static void remove_one(void *ctx, struct nfcs_card_model *card)
{
	struct st25r3916_emul_antenna *c = ctx;
	struct nfcs_card_model *keep[ARRAY_SIZE(c->bv)];
	size_t kept = 0U;
	bool was_bv = false;

	sync(c);
	for (size_t i = 0U; i < ARRAY_SIZE(c->a); i++) {
		if (c->a[i].card == card) {
			struct swap w = {.s = &c->a[i], .card = NULL};

			st25r3916_emul_listeners_run(c->emul, swap_run, &w);
		}
	}
	for (size_t i = 0U; i < c->bv_count; i++) {
		if (c->bv[i] == card) {
			was_bv = true;
		} else {
			keep[kept] = c->bv[i];
			kept++;
		}
	}
	if (!was_bv) {
		return;
	}
	/* The card path has no way to take one card out: it is emptied and the others go back. */
	st25r3916_emul_cards_clear(c->emul);
	c->bv_count = 0U;
	nfcs_card_model_field(card, false);
	for (size_t i = 0U; i < kept; i++) {
		/* Back in the field, a card starts from power-up (add_bv()). */
		(void)add_bv(c, keep[i]);
	}
}

static int place(void *ctx, struct nfcs_card_model *card)
{
	struct st25r3916_emul_antenna *c = ctx;
	struct nfcs_card_model *old[ARRAY_SIZE(c->bv)];
	size_t olds = c->bv_count;

	/* The cards of the card path leave with the emulator's card path. */
	st25r3916_emul_cards_clear(c->emul);
	(void)memcpy(old, c->bv, sizeof(old));
	c->bv_count = 0U;
	for (size_t i = 0U; i < olds; i++) {
		nfcs_card_model_field(old[i], false);
	}
	sync(c);
	for (size_t i = 0U; i < ARRAY_SIZE(c->a); i++) {
		if (c->a[i].card != NULL) {
			struct swap w = {.s = &c->a[i], .card = NULL};

			st25r3916_emul_listeners_run(c->emul, swap_run, &w);
		}
	}
	return (card != NULL) ? add(ctx, card) : 0;
}

static const struct nfcs_card_model_antenna_api api = {
	.techs = BIT(NFCS_CARD_MODEL_TECH_A) | BIT(NFCS_CARD_MODEL_TECH_B) |
		 BIT(NFCS_CARD_MODEL_TECH_F) | BIT(NFCS_CARD_MODEL_TECH_V),
	.place = place,
	.add = add,
	.remove_card = remove_one,
};

int st25r3916_emul_antenna_register(struct st25r3916_emul_antenna *c, const struct emul *emul)
{
	c->emul = emul;
	(void)memset(c->a, 0, sizeof(c->a));
	for (size_t i = 0U; i < ARRAY_SIZE(c->a); i++) {
		c->a[i].c = c;
	}
	(void)memset(c->bv, 0, sizeof(c->bv));
	c->bv_count = 0U;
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
