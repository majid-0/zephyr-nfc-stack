/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8 (Table 20: SEL_RES of
 *          a Type 2 and of a Type 4A tag); NFC Forum Activity 2.3 section 9.3 (collision
 *          resolution); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 6.1; NFC Forum
 *          Type 4 Tag Operation 3.0 (2014-01-23) section 5.5 (NDEF read procedure)
 */

/*
 * The PN7160 as the reader of two NFC-A cards at once, and its presence check of a Type 4 card,
 * on the nRF54LM20 DK with the three radios stacked on it. A suite of its own: the suites of a
 * boot run in the order of their names, so this one runs before any other case has used a radio.
 *
 * - The two-card cells (the image without the digital backend): five cells of three rounds each;
 *   a round prints one line and the case goes on to the next. Cells 1, 2, 3 and 5 are counted in
 *   the last line, cell 4 (automatic discovery) is recorded only.
 * - The presence check (the image with the digital backend): the NFCT's Type 4 tag three times
 *   while it is there and three times after it has gone, each call printed with its return and
 *   how long it took.
 *
 * The cards are started by the helpers of test_paths.c; the identities, the profiles and the wait
 * are this file's own, so that a miss is printed and the case goes on.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

extern struct nfcs_stack hw_st_stack;
extern struct nfcs_stack hw_nci_stack;
extern struct nfcs_stack hw_nfct_stack;
extern const uint8_t hw_msg_old[9];
extern const struct nfcs_discovery_cfg hw_poll_a;
extern const struct nfcs_discovery_cfg hw_poll_a_manual;

int hw_emu_start(unsigned int slot, struct nfcs_stack *stack,
		 const struct nfcs_ce_profile *profile);
int hw_emu_stop(unsigned int slot);
void hw_skip_without_digital(void);
void hw_skip_with_digital(void);
void hw_t2t_image(uint8_t mem[64], const struct nfcs_listen_a *id);
void hw_t4t_message(uint8_t *msg, size_t cap, size_t *len);
const struct nfcs_target *hw_find(struct nfcs_stack *reader, const struct nfcs_discovery_cfg *cfg,
				  const char *radio, const char *tech, struct nfcs_event *evt);

/* Each card of a round must be listed within this budget, polled in steps of PAIR_STEP. */
#define PAIR_BUDGET_MS 5000
#define PAIR_STEP      K_MSEC(500)
#define PAIR_ROUNDS    3
#define PAIR_CAND_MAX  4
#define PAIR_SELECT    K_SECONDS(5)
/* Rounds counted in the last line: cells 1, 2, 3 and 5. */
#define PAIR_JUDGED    (4 * PAIR_ROUNDS)
#define PRESENCE_CALLS 3

/* The slots of test_paths.c's helpers: the NFCT presents in 0, the ST25R3916 in 1. */
#define SLOT_NFCT 0U
#define SLOT_ST   1U

/* SENS_RES 44h 00h: double-size NFCID1. SEL_RES 00h: Type 2 tag; 20h: Type 4A tag. */
#define PAIR_ID7(sel, b1)                                                                          \
	{.sens_res = {0x44, 0x00},                                                                 \
	 .sel_res = (sel),                                                                         \
	 .nfcid1_len = 7U,                                                                         \
	 .nfcid1 = {0x04, (b1), 0x5D, 0x6D, 0x7D, 0x8D, 0x9D}}

static const struct nfcs_listen_a nfct_t2t_id = PAIR_ID7(0x00, 0x61);
static const struct nfcs_listen_a st_t4t_id = PAIR_ID7(0x20, 0x62);
static const struct nfcs_listen_a nfct_t4t_id = PAIR_ID7(0x20, 0x63);
static const struct nfcs_listen_a st_t2t_id = PAIR_ID7(0x00, 0x64);

static uint8_t nfct_t2t_mem[64];
static uint8_t st_t2t_mem[64];
static uint8_t nfct_t4t_msg[64];
static size_t nfct_t4t_len;
static uint8_t st_t4t_msg[64];
static size_t st_t4t_len;
NFCS_CE_T2T_DEFINE(pair_nfct_t2t, &nfct_t2t_id, nfct_t2t_mem, sizeof(nfct_t2t_mem), false);
NFCS_CE_T2T_DEFINE(pair_st_t2t, &st_t2t_id, st_t2t_mem, sizeof(st_t2t_mem), false);
NFCS_CE_T4T_DEFINE(pair_nfct_t4t, &nfct_t4t_id, nfct_t4t_msg, sizeof(nfct_t4t_msg), &nfct_t4t_len,
		   false);
NFCS_CE_T4T_DEFINE(pair_st_t4t, &st_t4t_id, st_t4t_msg, sizeof(st_t4t_msg), &st_t4t_len, false);

/* One card of a round: who presents it, as what, and what became of it. */
struct pair_card {
	const char *name;
	unsigned int slot;
	struct nfcs_stack *stack;
	const struct nfcs_ce_profile *profile;
	const struct nfcs_listen_a *id;
	/* 1: listed, chosen and read; 0: not listed within the budget; < 0: the error. */
	int result;
};

static void prepare_cards(void)
{
	hw_t2t_image(nfct_t2t_mem, &nfct_t2t_id);
	hw_t2t_image(st_t2t_mem, &st_t2t_id);
	hw_t4t_message(nfct_t4t_msg, sizeof(nfct_t4t_msg), &nfct_t4t_len);
	hw_t4t_message(st_t4t_msg, sizeof(st_t4t_msg), &st_t4t_len);
}

static enum nfcs_protocol first_protocol(uint8_t mask)
{
	for (unsigned int p = 0U; p < (unsigned int)NFCS_PROTO_NONE; p++) {
		if ((mask & BIT(p)) != 0U) {
			return (enum nfcs_protocol)p;
		}
	}
	return NFCS_PROTO_NONE;
}

static bool same_id(const uint8_t *id, uint8_t id_len, const struct nfcs_listen_a *want)
{
	return (id_len == want->nfcid1_len) && (memcmp(id, want->nfcid1, want->nfcid1_len) == 0);
}

/* The card is active: read its message and release it to sleep. 1, or the first error. */
static int read_and_sleep(struct nfcs_stack *reader)
{
	uint8_t buf[64];
	size_t len = 0U;
	int ret = nfcs_rw_read_ndef(reader, buf, sizeof(buf), &len);

	if ((ret == 0) && ((len != sizeof(hw_msg_old)) || (memcmp(buf, hw_msg_old, len) != 0))) {
		ret = -EBADMSG;
	}
	if (ret != 0) {
		(void)nfcs_rw_release(reader, NFCS_RELEASE_DROP);
		return ret;
	}
	ret = nfcs_rw_release(reader, NFCS_RELEASE_SLEEP);
	return (ret == 0) ? 1 : ret;
}

/*
 * Manual discovery: lists until @p card is among the candidates, within PAIR_BUDGET_MS, then
 * chooses and reads it. Sets card->result; raises *most to the longest list seen. A result of the
 * reader that is neither 0 nor -EAGAIN ends the wait as the card's error.
 */
static void list_and_choose(struct nfcs_stack *reader, struct pair_card *card, size_t *most)
{
	int64_t end = k_uptime_get() + PAIR_BUDGET_MS;
	struct nfcs_candidate cands[PAIR_CAND_MAX];
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt = NULL;

	card->result = 0;
	while (k_uptime_get() < end) {
		size_t count = 0U;
		int index = -1;
		int ret = nfcs_process(reader, &evt, PAIR_STEP);

		if (ret == -EAGAIN) {
			continue;
		}
		if (ret != 0) {
			card->result = ret;
			return;
		}
		if (evt.type != NFCS_EVT_TARGETS_FOUND) {
			card->result = -EPROTO;
			return;
		}
		ret = nfcs_targets(reader, cands, PAIR_CAND_MAX, &count);
		if ((ret != 0) && (ret != -EMSGSIZE)) {
			card->result = ret;
			return;
		}
		*most = MAX(*most, count);
		for (size_t i = 0U; i < MIN(count, (size_t)PAIR_CAND_MAX); i++) {
			if (same_id(cands[i].id, cands[i].id_len, card->id)) {
				index = (int)i;
			}
		}
		if (index >= 0) {
			ret = nfcs_select(reader, (uint8_t)index,
					  first_protocol(cands[index].protocols), PAIR_SELECT,
					  &tgt);
			card->result = (ret == 0) ? read_and_sleep(reader) : ret;
			return;
		}
		/* Not this card: the next nfcs_process() drops the list and polls again. */
	}
}

static void print_card(const struct pair_card *card)
{
	if (card->result == 1) {
		printk("; %s read", card->name);
	} else if (card->result == 0) {
		printk("; %s not listed", card->name);
	} else {
		printk("; %s error %d", card->name, card->result);
	}
}

/* Starts the cards of a round. False when one did not start; its result holds the error. */
static bool start_cards(struct pair_card *cards, size_t n)
{
	bool ok = true;

	for (size_t i = 0U; i < n; i++) {
		int ret = hw_emu_start(cards[i].slot, cards[i].stack, cards[i].profile);

		if (ret != 0) {
			cards[i].result = ret;
			ok = false;
		}
	}
	return ok;
}

static void stop_all(struct pair_card *cards, size_t n)
{
	int ret = nfcs_stop(&hw_nci_stack);

	if (ret != 0) {
		printk("NOTE pair reader stop %d\n", ret);
	}
	for (size_t i = n; i > 0U; i--) {
		ret = hw_emu_stop(cards[i - 1U].slot);
		if (ret != 0) {
			printk("NOTE pair card %s stop %d\n", cards[i - 1U].name, ret);
		}
	}
}

/* One round of a manual cell. True when every card was listed, chosen and read. */
static bool manual_round(int cell, int round, struct pair_card *cards, size_t n)
{
	size_t most = 0U;
	bool pass = true;
	int ret;

	prepare_cards();
	if (start_cards(cards, n)) {
		ret = nfcs_start(&hw_nci_stack, &hw_poll_a_manual);
		if (ret != 0) {
			for (size_t i = 0U; i < n; i++) {
				cards[i].result = ret;
			}
		} else {
			for (size_t i = 0U; i < n; i++) {
				list_and_choose(&hw_nci_stack, &cards[i], &most);
			}
		}
	}
	stop_all(cards, n);

	printk("NOTE pair cell %d round %d manual list held %u", cell, round, (unsigned int)most);
	for (size_t i = 0U; i < n; i++) {
		print_card(&cards[i]);
		pass = pass && (cards[i].result == 1);
	}
	printk("%s\n", pass ? ": all read" : ": miss");
	return pass;
}

/* One round of cell 4, automatic discovery: what is found within the budget, twice. */
static void automatic_round(int round, struct pair_card *cards, size_t n)
{
	prepare_cards();
	if (start_cards(cards, n) && (nfcs_start(&hw_nci_stack, &hw_poll_a) == 0)) {
		for (int find = 1; find <= 2; find++) {
			int64_t end = k_uptime_get() + PAIR_BUDGET_MS;
			struct nfcs_event evt = {0};
			int ret = -EAGAIN;

			while ((ret == -EAGAIN) && (k_uptime_get() < end)) {
				ret = nfcs_process(&hw_nci_stack, &evt, PAIR_STEP);
			}
			printk("NOTE pair cell 4 round %d find %d:", round, find);
			if ((ret == 0) && (evt.type == NFCS_EVT_TARGET_FOUND) &&
			    (evt.target != NULL)) {
				printk(" protocol %d NFCID1", evt.target->protocol);
				for (uint8_t i = 0U; i < evt.target->id_len; i++) {
					printk(" %02x", evt.target->id[i]);
				}
				printk("\n");
				(void)nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_SLEEP);
			} else if (ret == 0) {
				printk(" event %d\n", evt.type);
			} else {
				printk(" nothing (%d)\n", ret);
			}
		}
	} else {
		printk("NOTE pair cell 4 round %d: a start failed\n", round);
	}
	stop_all(cards, n);
}

/* ---- suite --------------------------------------------------------------------------- */

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&hw_nfct_stack);
	(void)nfcs_stop(&hw_nci_stack);
	(void)nfcs_stop(&hw_st_stack);
}

/* A failed assert must leave no pump running: it would corrupt the next case. */
static void after(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&hw_nci_stack);
	(void)hw_emu_stop(SLOT_ST);
	(void)hw_emu_stop(SLOT_NFCT);
	(void)nfcs_stop(&hw_nfct_stack);
	(void)nfcs_stop(&hw_st_stack);
}

ZTEST_SUITE(three_radios_a_pair, NULL, NULL, before, after, NULL);

/* ---- the cases ------------------------------------------------------------------------ */

/*
 * The PN7160 lists and chooses the NFCT's and the ST25R3916's cards, alone and together, three
 * rounds per cell. Cells: (1) the NFCT's Type 2 tag alone, manual; (2) the ST25R3916's Type 4 tag
 * alone, manual; (3) both, manual; (4) both, automatic, recorded only; (5) both, manual, the kinds
 * swapped. No write: the cards hold hw_msg_old throughout.
 */
ZTEST(three_radios_a_pair, test_pn7160_two_cards_cells)
{
	int passed = 0;

	hw_skip_with_digital();
	for (int round = 1; round <= PAIR_ROUNDS; round++) {
		struct pair_card c1[] = {
			{"nfct t2t", SLOT_NFCT, &hw_nfct_stack, &pair_nfct_t2t, &nfct_t2t_id, 0},
		};

		passed += manual_round(1, round, c1, ARRAY_SIZE(c1)) ? 1 : 0;
	}
	for (int round = 1; round <= PAIR_ROUNDS; round++) {
		struct pair_card c2[] = {
			{"st25r t4t", SLOT_ST, &hw_st_stack, &pair_st_t4t, &st_t4t_id, 0},
		};

		passed += manual_round(2, round, c2, ARRAY_SIZE(c2)) ? 1 : 0;
	}
	for (int round = 1; round <= PAIR_ROUNDS; round++) {
		struct pair_card c3[] = {
			{"nfct t2t", SLOT_NFCT, &hw_nfct_stack, &pair_nfct_t2t, &nfct_t2t_id, 0},
			{"st25r t4t", SLOT_ST, &hw_st_stack, &pair_st_t4t, &st_t4t_id, 0},
		};

		passed += manual_round(3, round, c3, ARRAY_SIZE(c3)) ? 1 : 0;
	}
	for (int round = 1; round <= PAIR_ROUNDS; round++) {
		struct pair_card c4[] = {
			{"nfct t2t", SLOT_NFCT, &hw_nfct_stack, &pair_nfct_t2t, &nfct_t2t_id, 0},
			{"st25r t4t", SLOT_ST, &hw_st_stack, &pair_st_t4t, &st_t4t_id, 0},
		};

		automatic_round(round, c4, ARRAY_SIZE(c4));
	}
	for (int round = 1; round <= PAIR_ROUNDS; round++) {
		struct pair_card c5[] = {
			{"nfct t4t", SLOT_NFCT, &hw_nfct_stack, &pair_nfct_t4t, &nfct_t4t_id, 0},
			{"st25r t2t", SLOT_ST, &hw_st_stack, &pair_st_t2t, &st_t2t_id, 0},
		};

		passed += manual_round(5, round, c5, ARRAY_SIZE(c5)) ? 1 : 0;
	}
	printk("NOTE pair CELLS passed %d of %d\n", passed, PAIR_JUDGED);
	zassert_equal(passed, PAIR_JUDGED, "cells passed %d of %d", passed, PAIR_JUDGED);
}

/* One presence check, printed with its return and the milliseconds it took. */
static int presence_line(const char *when, int call)
{
	int64_t t0 = k_uptime_get();
	int ret = nfcs_rw_presence(&hw_nci_stack);

	printk("NOTE pair presence %s %d: %d in %d ms\n", when, call, ret,
	       (int)(k_uptime_get() - t0));
	return ret;
}

/*
 * The PN7160's presence check of the NFCT's Type 4 tag: three calls while the card is there, then
 * the card stops and three calls more. Each call is printed first; then every "there" call must
 * be 0 and every "gone" call not 0.
 */
ZTEST(three_radios_a_pair, test_pn7160_presence_there_and_gone)
{
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;
	int there[PRESENCE_CALLS];
	int gone[PRESENCE_CALLS];

	hw_skip_without_digital();
	prepare_cards();
	zassert_ok(hw_emu_start(SLOT_NFCT, &hw_nfct_stack, &pair_nfct_t4t));
	tgt = hw_find(&hw_nci_stack, &hw_poll_a, "pn7160", "A", &evt);
	zassert_equal(tgt->protocol, NFCS_PROTO_ISO_DEP, "protocol %d", tgt->protocol);
	for (int call = 0; call < PRESENCE_CALLS; call++) {
		there[call] = presence_line("there", call + 1);
	}
	zassert_ok(hw_emu_stop(SLOT_NFCT));
	for (int call = 0; call < PRESENCE_CALLS; call++) {
		gone[call] = presence_line("gone", call + 1);
	}
	(void)nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP);
	zassert_ok(nfcs_stop(&hw_nci_stack));
	for (int call = 0; call < PRESENCE_CALLS; call++) {
		zassert_ok(there[call], "there %d: %d", call + 1, there[call]);
		zassert_not_equal(gone[call], 0, "gone %d: 0", call + 1);
	}
}
