/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.3 and 6.1 (CC, NDEF
 *          Message TLV); NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 5.1 (NLEN);
 *          include/nfc_stack/stack.h (nfcs_targets(), nfcs_select(),
 *          NFCS_DISCOVERY_SELECT_MANUAL) and rw.h
 */

/*
 * Several cards on one antenna, through <nfc_stack/test/card_model.h> alone: a
 * Type 2 tag and a Type 4 tag in the field of the emulated ST25R3916 and of the
 * emulated PN7160, a stack above each, discovery that lists both, a choice of
 * one of them, and one card taken away.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/test/card_model.h>

#define FIND_TIMEOUT K_SECONDS(2)
#define MSG_MAX      40U

NFCS_STACK_DT_DEFINE(st_stack, DT_NODELABEL(nfc_st));
NFCS_STACK_DT_DEFINE(nci_stack, DT_NODELABEL(nfc_nci));

static const struct device *const st = DEVICE_DT_GET(DT_NODELABEL(nfc_st));
static const struct device *const nci = DEVICE_DT_GET(DT_NODELABEL(nfc_nci));

static const struct nfcs_card_model_a t2_id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x00U,
	.nfcid1 = {0x04U, 0x51U, 0x62U, 0x73U, 0x84U, 0x95U, 0xA6U},
	.nfcid1_len = 7U,
};
static const struct nfcs_card_model_a t4_id = {
	.sens_res = {0x04U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1 = {0x08U, 0x42U, 0x53U, 0x64U},
	.nfcid1_len = 4U,
	.fwi = 4U,
};

static struct nfcs_card_model t2;
static struct nfcs_card_model t4;
static struct nfcs_card_model_t4t t4_tag;
static uint8_t t2_mem[64];
static uint8_t t4_file[64];
static uint8_t t2_msg[MSG_MAX];
static uint8_t t4_msg[MSG_MAX - 8U];

static void fill(uint8_t seed, uint8_t *buf, size_t n)
{
	for (size_t i = 0U; i < n; i++) {
		buf[i] = (uint8_t)(seed + (i * 7U));
	}
}

/* A Type 2 tag with the NDEF Message TLV of t2_msg, and a Type 4 tag with t4_msg. */
static void make_cards(void)
{
	fill(0x10U, t2_msg, sizeof(t2_msg));
	fill(0x90U, t4_msg, sizeof(t4_msg));
	(void)memset(t2_mem, 0, sizeof(t2_mem));
	t2_mem[12] = 0xE1U;
	t2_mem[13] = 0x10U;
	t2_mem[14] = 0x06U;
	t2_mem[16] = 0x03U;
	t2_mem[17] = (uint8_t)sizeof(t2_msg);
	(void)memcpy(&t2_mem[18], t2_msg, sizeof(t2_msg));
	t2_mem[18U + sizeof(t2_msg)] = 0xFEU;
	(void)memset(t4_file, 0, sizeof(t4_file));
	t4_file[1] = (uint8_t)sizeof(t4_msg);
	(void)memcpy(&t4_file[2], t4_msg, sizeof(t4_msg));
	zassert_ok(nfcs_card_model_init_t2t(&t2, &t2_id, t2_mem, sizeof(t2_mem), false));
	zassert_ok(nfcs_card_model_t4t_init(&t4_tag, t4_file, sizeof(t4_file), false));
	zassert_ok(nfcs_card_model_init_apdu(&t4, &t4_id, nfcs_card_model_t4t_apdu, &t4_tag));
}

static void read_expect(struct nfcs_stack *stack, const uint8_t *msg, size_t n)
{
	static uint8_t buf[256];
	size_t len = 0U;

	zassert_ok(nfcs_rw_read_ndef(stack, buf, sizeof(buf), &len));
	zassert_equal(len, n, "message of %zu bytes, expected %zu", len, n);
	zassert_mem_equal(buf, msg, n);
}

static const struct nfcs_discovery_cfg manual = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
	.flags = NFCS_DISCOVERY_SELECT_MANUAL,
};

/* A poll, and the candidates it lists: @p want of them, in @p cands. */
static void list(struct nfcs_stack *stack, struct nfcs_candidate *cands, size_t want)
{
	struct nfcs_event evt = {0};
	size_t count = 0U;

	zassert_ok(nfcs_start(stack, &manual));
	zassert_ok(nfcs_process(stack, &evt, FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(evt.count, want);
	zassert_ok(nfcs_targets(stack, cands, want, &count));
	zassert_equal(count, want);
}

static size_t index_of(const struct nfcs_candidate *cands, size_t n, const uint8_t *id, size_t len)
{
	for (size_t i = 0U; i < n; i++) {
		if ((cands[i].id_len == len) && (memcmp(cands[i].id, id, len) == 0)) {
			return i;
		}
	}
	zassert_unreachable("a card is not listed");
	return 0U;
}

/* Both cards listed with their own protocol; the second one added is chosen and read. */
static void both_listed_second_selected(struct nfcs_stack *stack, const struct device *reader)
{
	struct nfcs_candidate cands[2] = {0};
	struct nfcs_card_model_stats stats;
	const struct nfcs_target *t = NULL;
	size_t i4;
	size_t i2;

	make_cards();
	zassert_ok(nfcs_card_model_add(reader, &t2));
	zassert_ok(nfcs_card_model_add(reader, &t4));
	list(stack, cands, 2U);
	i2 = index_of(cands, 2U, t2_id.nfcid1, t2_id.nfcid1_len);
	i4 = index_of(cands, 2U, t4_id.nfcid1, t4_id.nfcid1_len);
	zassert_not_equal(i2, i4);
	zassert_equal(cands[i2].protocols, BIT(NFCS_PROTO_T2T));
	zassert_equal(cands[i4].protocols, BIT(NFCS_PROTO_ISO_DEP));

	zassert_ok(nfcs_select(stack, (uint8_t)i4, NFCS_PROTO_ISO_DEP, FIND_TIMEOUT, &t));
	zassert_equal(t->id_len, t4_id.nfcid1_len);
	zassert_mem_equal(t->id, t4_id.nfcid1, t4_id.nfcid1_len);
	read_expect(stack, t4_msg, sizeof(t4_msg));
	nfcs_card_model_stats_get(&t2, &stats);
	zassert_equal(stats.commands, 0U, "the Type 2 tag was commanded");
	zassert_ok(nfcs_rw_release(stack, NFCS_RELEASE_SLEEP));
	zassert_ok(nfcs_stop(stack));
}

/* The same, the first one added is chosen. */
static void both_listed_first_selected(struct nfcs_stack *stack, const struct device *reader)
{
	struct nfcs_candidate cands[2] = {0};
	struct nfcs_card_model_stats stats;
	const struct nfcs_target *t = NULL;

	make_cards();
	zassert_ok(nfcs_card_model_add(reader, &t2));
	zassert_ok(nfcs_card_model_add(reader, &t4));
	list(stack, cands, 2U);
	zassert_ok(nfcs_select(stack, (uint8_t)index_of(cands, 2U, t2_id.nfcid1, t2_id.nfcid1_len),
			       NFCS_PROTO_T2T, FIND_TIMEOUT, &t));
	zassert_mem_equal(t->id, t2_id.nfcid1, t2_id.nfcid1_len);
	read_expect(stack, t2_msg, sizeof(t2_msg));
	nfcs_card_model_stats_get(&t4, &stats);
	zassert_equal(stats.commands, 0U, "the Type 4 tag was commanded");
	zassert_ok(nfcs_stop(stack));
}

/* One card taken away: the other one is listed alone, and chosen. */
static void remove_one_leaves_the_other(struct nfcs_stack *stack, const struct device *reader)
{
	struct nfcs_candidate cands[2] = {0};
	struct nfcs_card_model *on[4] = {0};
	const struct nfcs_target *t = NULL;

	make_cards();
	zassert_ok(nfcs_card_model_add(reader, &t2));
	zassert_ok(nfcs_card_model_add(reader, &t4));
	zassert_equal(nfcs_card_model_cards(reader, on, ARRAY_SIZE(on)), 2U);
	zassert_equal(on[0], &t2);
	zassert_equal(on[1], &t4);
	zassert_equal(nfcs_card_model_on(reader), &t2, "the first one placed");

	zassert_ok(nfcs_card_model_remove_card(&t2));
	zassert_equal(nfcs_card_model_cards(reader, on, ARRAY_SIZE(on)), 1U);
	zassert_equal(on[0], &t4);
	zassert_equal(nfcs_card_model_on(reader), &t4);
	zassert_equal(nfcs_card_model_remove_card(&t2), -ENOENT, "not on an antenna now");
	list(stack, cands, 1U);
	zassert_mem_equal(cands[0].id, t4_id.nfcid1, t4_id.nfcid1_len);
	zassert_ok(nfcs_select(stack, 0U, NFCS_PROTO_ISO_DEP, FIND_TIMEOUT, &t));
	read_expect(stack, t4_msg, sizeof(t4_msg));
	zassert_ok(nfcs_stop(stack));

	/* Back beside it, the card is listed again. */
	zassert_ok(nfcs_card_model_add(reader, &t2));
	list(stack, cands, 2U);
	zassert_ok(nfcs_stop(stack));
}

/* The card is taken away while the reader polls: the next poll lists the other one alone. */
static void remove_while_polling(struct nfcs_stack *stack, const struct device *reader)
{
	struct nfcs_candidate cands[2] = {0};

	make_cards();
	zassert_ok(nfcs_card_model_add(reader, &t2));
	zassert_ok(nfcs_card_model_add(reader, &t4));
	list(stack, cands, 2U);
	zassert_ok(nfcs_stop(stack));
	zassert_ok(nfcs_card_model_remove_card(&t4));
	list(stack, cands, 1U);
	zassert_mem_equal(cands[0].id, t2_id.nfcid1, t2_id.nfcid1_len);
	zassert_ok(nfcs_stop(stack));
	zassert_ok(nfcs_card_model_remove(reader));
	zassert_equal(nfcs_card_model_cards(reader, NULL, 0U), 0U);
	zassert_is_null(nfcs_card_model_on(reader));
}

/* nfcs_card_model_place() puts the card in place of the cards there. */
static void place_replaces_all(struct nfcs_stack *stack, const struct device *reader)
{
	struct nfcs_candidate cands[2] = {0};
	struct nfcs_card_model *on[4] = {0};

	make_cards();
	zassert_ok(nfcs_card_model_add(reader, &t2));
	zassert_ok(nfcs_card_model_add(reader, &t4));
	zassert_ok(nfcs_card_model_place(reader, &t4));
	zassert_equal(nfcs_card_model_cards(reader, on, ARRAY_SIZE(on)), 1U);
	zassert_equal(on[0], &t4);
	list(stack, cands, 1U);
	zassert_mem_equal(cands[0].id, t4_id.nfcid1, t4_id.nfcid1_len);
	zassert_ok(nfcs_stop(stack));
	/* The Type 2 tag left with the replacement: it is free for another antenna. */
	zassert_ok(nfcs_card_model_place(reader == st ? nci : st, &t2));
	zassert_ok(nfcs_card_model_remove(reader == st ? nci : st));
	zassert_ok(nfcs_card_model_remove(reader));
}

ZTEST(card_model_several, test_st25r3916_both_listed_second_selected)
{
	both_listed_second_selected(&st_stack, st);
}

ZTEST(card_model_several, test_pn7160_both_listed_second_selected)
{
	both_listed_second_selected(&nci_stack, nci);
}

ZTEST(card_model_several, test_st25r3916_both_listed_first_selected)
{
	both_listed_first_selected(&st_stack, st);
}

ZTEST(card_model_several, test_pn7160_both_listed_first_selected)
{
	both_listed_first_selected(&nci_stack, nci);
}

ZTEST(card_model_several, test_st25r3916_remove_one_leaves_the_other)
{
	remove_one_leaves_the_other(&st_stack, st);
}

ZTEST(card_model_several, test_pn7160_remove_one_leaves_the_other)
{
	remove_one_leaves_the_other(&nci_stack, nci);
}

ZTEST(card_model_several, test_st25r3916_remove_between_polls)
{
	remove_while_polling(&st_stack, st);
}

ZTEST(card_model_several, test_pn7160_remove_between_polls)
{
	remove_while_polling(&nci_stack, nci);
}

ZTEST(card_model_several, test_st25r3916_place_replaces_all)
{
	place_replaces_all(&st_stack, st);
}

ZTEST(card_model_several, test_pn7160_place_replaces_all)
{
	place_replaces_all(&nci_stack, nci);
}

/* Cards per antenna are bounded by CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS. */
static void bound(const struct device *reader)
{
	static struct nfcs_card_model many[CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS + 1U];
	struct nfcs_card_model_a id = t2_id;
	static uint8_t mem[CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS + 1U][16];

	for (size_t i = 0U; i < ARRAY_SIZE(many); i++) {
		id.nfcid1[6] = (uint8_t)i;
		zassert_ok(nfcs_card_model_init_t2t(&many[i], &id, mem[i], sizeof(mem[i]), false));
	}
	for (size_t i = 0U; i < CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS; i++) {
		zassert_ok(nfcs_card_model_add(reader, &many[i]), "card %zu", i);
	}
	zassert_equal(nfcs_card_model_add(reader, &many[CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS]),
		      -ENOMEM);
	zassert_equal(nfcs_card_model_cards(reader, NULL, 0U),
		      CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS);
	/* A card taken away leaves room. */
	zassert_ok(nfcs_card_model_remove_card(&many[0]));
	zassert_ok(nfcs_card_model_add(reader, &many[CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS]));
	zassert_ok(nfcs_card_model_remove(reader));
}

ZTEST(card_model_several, test_the_number_of_cards_is_bounded)
{
	bound(st);
	bound(nci);
}

/* The refusals of nfcs_card_model_place(), for add; and a card added twice. */
ZTEST(card_model_several, test_add_refusals)
{
	struct nfcs_card_model f;
	struct nfcs_card_model *on[2] = {0};

	make_cards();
	zassert_equal(nfcs_card_model_add(NULL, &t2), -ENODEV);
	zassert_equal(nfcs_card_model_add(st, NULL), -EINVAL);
	/* A technology no emulated chip models: outside the enum. */
	f = t2;
	f.tech = (enum nfcs_card_model_tech)(NFCS_CARD_MODEL_TECH_V + 1);
	zassert_equal(nfcs_card_model_add(nci, &f), -ENOTSUP);
	zassert_equal(nfcs_card_model_add(st, &f), -ENOTSUP);
	zassert_ok(nfcs_card_model_add(st, &t2));
	zassert_equal(nfcs_card_model_add(nci, &t2), -EBUSY, "one antenna at a time");
	zassert_ok(nfcs_card_model_add(st, &t2), "again on its own antenna: no change");
	zassert_equal(nfcs_card_model_cards(st, on, ARRAY_SIZE(on)), 1U);
	zassert_ok(nfcs_card_model_remove_card(&t2));
	zassert_equal(nfcs_card_model_remove_card(NULL), -EINVAL);
	zassert_equal(nfcs_card_model_cards(NULL, on, ARRAY_SIZE(on)), 0U);
}

static enum nfcs_card_model_action no_answer(void *user, const uint8_t *cmd, size_t n, uint8_t *rsp,
					     size_t cap, size_t *bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(n);
	ARG_UNUSED(rsp);
	ARG_UNUSED(cap);
	ARG_UNUSED(bits);
	return NFCS_CARD_MODEL_SILENT;
}

/*
 * NFC-B and NFC-V cards beside each other, and beside an NFC-A one, on the
 * emulated ST25R3916: a poll for NFC-A lists the NFC-A card alone.
 */
ZTEST(card_model_several, test_other_technologies_beside_each_other)
{
	static const struct nfcs_card_model_b b_id = {
		.nfcid0 = {0x08U, 0x01U, 0x02U, 0x03U},
		.slot = 1U,
		.fsci = 5U,
		.fwi = 4U,
	};
	static const struct nfcs_card_model_v v_id = {
		.uid = {0x13U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U, 0x04U, 0xE0U},
	};
	static struct nfcs_card_model b;
	static struct nfcs_card_model v;
	struct nfcs_candidate cands[2] = {0};
	struct nfcs_card_model *on[4] = {0};

	make_cards();
	zassert_ok(nfcs_card_model_init_b_frame(&b, &b_id, no_answer, NULL));
	zassert_ok(nfcs_card_model_init_v_frame(&v, &v_id, no_answer, NULL));
	zassert_ok(nfcs_card_model_add(st, &b));
	zassert_ok(nfcs_card_model_add(st, &v));
	zassert_ok(nfcs_card_model_add(st, &t2));
	zassert_equal(nfcs_card_model_cards(st, on, ARRAY_SIZE(on)), 3U);
	zassert_equal(nfcs_card_model_add(nci, &b), -EBUSY, "one antenna at a time");
	list(&st_stack, cands, 1U);
	zassert_mem_equal(cands[0].id, t2_id.nfcid1, t2_id.nfcid1_len);
	zassert_ok(nfcs_stop(&st_stack));

	zassert_ok(nfcs_card_model_remove_card(&b));
	zassert_equal(nfcs_card_model_cards(st, on, ARRAY_SIZE(on)), 2U);
	zassert_equal(on[0], &v);
	zassert_equal(on[1], &t2);
	zassert_ok(nfcs_card_model_remove_card(&t2));
	zassert_ok(nfcs_card_model_remove_card(&v));
	zassert_is_null(nfcs_card_model_on(st));
}

/*
 * Cards of different technologies on the emulated controller's antenna: an NFC-A Type 2 tag and an
 * NFC-B card, a poll for both technologies lists both (NCI 2.0 section 7.1, one RF_DISCOVER_NTF
 * each), and a poll for NFC-A lists the NFC-A card alone.
 */
ZTEST(card_model_several, test_pn7160_two_technologies_both_listed)
{
	static const struct nfcs_card_model_b b_id = {
		.nfcid0 = {0x08U, 0x01U, 0x02U, 0x03U},
		.slot = 1U,
		.fsci = 5U,
		.fwi = 4U,
	};
	static struct nfcs_card_model b;
	const struct nfcs_discovery_cfg ab = {
		.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B),
		.flags = NFCS_DISCOVERY_SELECT_MANUAL,
	};
	struct nfcs_candidate cands[2] = {0};
	struct nfcs_event evt = {0};
	size_t count = 0U;
	size_t ib;

	make_cards();
	zassert_ok(nfcs_card_model_init_b_frame(&b, &b_id, no_answer, NULL));
	zassert_ok(nfcs_card_model_add(nci, &t2));
	zassert_ok(nfcs_card_model_add(nci, &b));
	zassert_ok(nfcs_start(&nci_stack, &ab));
	zassert_ok(nfcs_process(&nci_stack, &evt, FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGETS_FOUND, "event %d", evt.type);
	zassert_equal(evt.count, 2U);
	zassert_ok(nfcs_targets(&nci_stack, cands, 2U, &count));
	zassert_equal(count, 2U);
	(void)index_of(cands, 2U, t2_id.nfcid1, t2_id.nfcid1_len);
	ib = index_of(cands, 2U, b_id.nfcid0, sizeof(b_id.nfcid0));
	zassert_equal(cands[ib].tech, NFCS_TECH_B);
	zassert_ok(nfcs_stop(&nci_stack));

	list(&nci_stack, cands, 1U);
	zassert_mem_equal(cands[0].id, t2_id.nfcid1, t2_id.nfcid1_len);
	zassert_ok(nfcs_stop(&nci_stack));
}

static void after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_stop(&st_stack);
	(void)nfcs_stop(&nci_stack);
	(void)nfcs_card_model_remove(st);
	(void)nfcs_card_model_remove(nci);
}

ZTEST_SUITE(card_model_several, NULL, NULL, NULL, after, NULL);
