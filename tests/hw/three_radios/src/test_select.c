/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8 (Table 20: SEL_RES of
 *          a Type 2 and of a Type 4A tag); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31)
 *          sections 2.1, 2.3, 6.1; NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 5.5
 *          (NDEF read and write procedures); NFC Forum Activity 2.3 section 5 (discovery)
 */

/*
 * Several cards at once, hands-free, on the nRF54LM20 DK with the three radios stacked on it:
 * two radios present a card each and the third lists them, chooses each in turn, reads and writes
 * its NDEF message and releases it to sleep.
 *
 * - The ST25R3916 polls (digital backend), the NFCT presents a Type 2 tag and the PN7160 a
 *   Type 4 tag.
 * - The PN7160 polls, the NFCT presents a Type 2 tag and the ST25R3916 a Type 4 tag (the image
 *   without the digital backend). The NCI backend lists the controller's own activation, one
 *   target at a time (stack.h, manual discovery); both cards are chosen in turn all the same.
 * - Carry-over of the NCI backend: select() of a held target that has left the field.
 *
 * The helpers are those of test_paths.c, and so is the suite.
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
extern const uint8_t hw_msg_new[10];
extern const struct nfcs_discovery_cfg hw_poll_a_manual;

int hw_emu_start(unsigned int slot, struct nfcs_stack *stack,
		 const struct nfcs_ce_profile *profile);
int hw_emu_stop(unsigned int slot);
void hw_emu_report(unsigned int slot, const char *radio, const char *kind);
void hw_skip_without_digital(void);
void hw_skip_with_digital(void);
void hw_t2t_image(uint8_t mem[64], const struct nfcs_listen_a *id);
void hw_t4t_message(uint8_t *msg, size_t cap, size_t *len);

#define LIST_BUDGET_MS 15000
#define LIST_STEP      K_MSEC(500)
#define CAND_MAX       4

/* SENS_RES 44h 00h: double-size NFCID1. SEL_RES 00h: Type 2 tag; 20h: Type 4A tag. */
static const struct nfcs_listen_a sel_t2t_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x41, 0x5B, 0x6B, 0x7B, 0x8B, 0x9B},
};
static const struct nfcs_listen_a sel_t4t_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x42, 0x5C, 0x6C, 0x7C, 0x8C, 0x9C},
};

static uint8_t t2t_mem[64];
static uint8_t t4t_msg[64];
static size_t t4t_len;
NFCS_CE_T2T_DEFINE(hw_sel_t2t, &sel_t2t_id, t2t_mem, sizeof(t2t_mem), false);
NFCS_CE_T4T_DEFINE(hw_sel_t4t, &sel_t4t_id, t4t_msg, sizeof(t4t_msg), &t4t_len, false);

static void prepare_cards(void)
{
	hw_t2t_image(t2t_mem, &sel_t2t_id);
	hw_t4t_message(t4t_msg, sizeof(t4t_msg), &t4t_len);
}

/* Waits for a list of candidates; false when the budget ends. */
static bool wait_list(struct nfcs_stack *reader, struct nfcs_event *evt)
{
	int64_t end = k_uptime_get() + LIST_BUDGET_MS;
	int ret;

	while (k_uptime_get() < end) {
		ret = nfcs_process(reader, evt, LIST_STEP);
		if (ret == 0) {
			zassert_equal(evt->type, NFCS_EVT_TARGETS_FOUND, "event %d", evt->type);
			return true;
		}
		zassert_equal(ret, -EAGAIN, "nfcs_process: %d", ret);
	}
	return false;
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

/* The target is active: read its message, write another, read that back, release it to sleep. */
static void session(struct nfcs_stack *reader, enum nfcs_protocol protocol)
{
	uint8_t buf[64];
	size_t len = 0U;

	zassert_ok(nfcs_rw_read_ndef(reader, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_old), "length %zu", len);
	zassert_mem_equal(buf, hw_msg_old, sizeof(hw_msg_old));
	zassert_ok(nfcs_rw_write_ndef(reader, hw_msg_new, sizeof(hw_msg_new)));
	memset(buf, 0, sizeof(buf));
	zassert_ok(nfcs_rw_read_ndef(reader, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_new), "length %zu", len);
	zassert_mem_equal(buf, hw_msg_new, sizeof(hw_msg_new));
	printk("NOTE select: NDEF round trip on protocol %d complete\n", protocol);
	zassert_ok(nfcs_rw_release(reader, NFCS_RELEASE_SLEEP));
}

/*
 * Lists, until the card with this identifier is among the candidates (budget: LIST_BUDGET_MS per
 * try), then chooses it and runs a session. Returns how many candidates the list held.
 */
static unsigned int choose_card(struct nfcs_stack *reader, const struct nfcs_listen_a *want)
{
	struct nfcs_candidate cands[CAND_MAX];
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt = NULL;
	size_t count = 0U;
	int index = -1;

	for (int attempt = 0; (attempt < 6) && (index < 0); attempt++) {
		zassert_true(wait_list(reader, &evt), "no list of candidates");
		zassert_ok(nfcs_targets(reader, cands, CAND_MAX, &count));
		for (size_t i = 0U; i < count; i++) {
			printk("NOTE select: candidate %u tech %d id_len %u protocols %02x\n",
			       (unsigned int)i, cands[i].tech, cands[i].id_len, cands[i].protocols);
			if ((cands[i].id_len == want->nfcid1_len) &&
			    (memcmp(cands[i].id, want->nfcid1, want->nfcid1_len) == 0)) {
				index = (int)i;
			}
		}
	}
	zassert_true(index >= 0, "the card is not among the candidates");
	zassert_ok(nfcs_select(reader, (uint8_t)index, first_protocol(cands[index].protocols),
			       K_SECONDS(5), &tgt));
	zassert_equal(tgt->id_len, want->nfcid1_len);
	zassert_mem_equal(tgt->id, want->nfcid1, want->nfcid1_len);
	session(reader, tgt->protocol);
	return (unsigned int)count;
}

/* ST25R3916 lists the NFCT's Type 2 tag and the PN7160's Type 4 tag, and chooses each in turn. */
ZTEST(three_radios_paths, test_st25r_lists_nfct_and_pn7160_and_chooses_each)
{
	unsigned int first;

	hw_skip_without_digital();
	prepare_cards();
	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_sel_t2t));
	zassert_ok(hw_emu_start(1U, &hw_nci_stack, &hw_sel_t4t));
	zassert_ok(nfcs_start(&hw_st_stack, &hw_poll_a_manual));

	first = choose_card(&hw_st_stack, &sel_t2t_id);
	printk("NOTE select: first list held %u candidates\n", first);
	(void)choose_card(&hw_st_stack, &sel_t4t_id);

	zassert_ok(nfcs_stop(&hw_st_stack));
	zassert_ok(hw_emu_stop(1U));
	zassert_ok(hw_emu_stop(0U));
	hw_emu_report(0U, "nfct", "t2t");
	hw_emu_report(1U, "pn7160", "t4t");
	zassert_equal(t2t_mem[17], sizeof(hw_msg_new), "TLV length %u", t2t_mem[17]);
	zassert_mem_equal(&t2t_mem[18], hw_msg_new, sizeof(hw_msg_new));
	zassert_equal(t4t_len, sizeof(hw_msg_new), "NLEN %zu", t4t_len);
	zassert_mem_equal(t4t_msg, hw_msg_new, sizeof(hw_msg_new));
	zassert_equal(first, 2U, "the first list held %u candidates, not both", first);
}

/* PN7160 lists the NFCT's Type 2 tag and the ST25R3916's Type 4 tag, and chooses each in turn. */
ZTEST(three_radios_paths, test_pn7160_lists_nfct_and_st25r_and_chooses_each)
{
	hw_skip_with_digital();
	prepare_cards();
	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_sel_t2t));
	zassert_ok(hw_emu_start(1U, &hw_st_stack, &hw_sel_t4t));
	zassert_ok(nfcs_start(&hw_nci_stack, &hw_poll_a_manual));

	(void)choose_card(&hw_nci_stack, &sel_t2t_id);
	(void)choose_card(&hw_nci_stack, &sel_t4t_id);

	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(1U));
	zassert_ok(hw_emu_stop(0U));
	hw_emu_report(0U, "nfct", "t2t");
	hw_emu_report(1U, "st25r3916", "t4t");
	zassert_equal(t2t_mem[17], sizeof(hw_msg_new), "TLV length %u", t2t_mem[17]);
	zassert_equal(t4t_len, sizeof(hw_msg_new), "NLEN %zu", t4t_len);
}

/*
 * The ST25R3916's Type 4 tag alone, listed and chosen by the PN7160: tells the card alone from the
 * manual discovery, where the cases that find it with automatic discovery did not (test_poll.c,
 * test_paths.c).
 */
ZTEST(three_radios_paths, test_pn7160_lists_a_lone_st25r_card)
{
	hw_skip_with_digital();
	prepare_cards();
	zassert_ok(hw_emu_start(1U, &hw_st_stack, &hw_sel_t4t));
	zassert_ok(nfcs_start(&hw_nci_stack, &hw_poll_a_manual));

	(void)choose_card(&hw_nci_stack, &sel_t4t_id);

	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(1U));
	hw_emu_report(1U, "st25r3916", "t4t");
	zassert_equal(t4t_len, sizeof(hw_msg_new), "NLEN %zu", t4t_len);
}

/*
 * The NCI backend holds the controller's own activation as a one-entry list. A card that leaves
 * before the application chooses it shows as -ENOTCONN, from select() or from the next exchange
 * (stack.h, nfcs_select(); the next exchange of a held target, accepted for the NCI backend).
 */
ZTEST(three_radios_paths, test_pn7160_select_of_a_card_that_left)
{
	struct nfcs_candidate cands[CAND_MAX];
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt = NULL;
	size_t count = 0U;
	int sel;
	int next = 0;

	hw_skip_without_digital();
	prepare_cards();
	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_sel_t2t));
	zassert_ok(nfcs_start(&hw_nci_stack, &hw_poll_a_manual));
	zassert_true(wait_list(&hw_nci_stack, &evt), "no list of candidates");
	zassert_ok(nfcs_targets(&hw_nci_stack, cands, CAND_MAX, &count));
	zassert_true(count >= 1U);

	/* The card goes: the NFCT stops presenting it, with the candidate still held. */
	zassert_ok(hw_emu_stop(0U));

	sel = nfcs_select(&hw_nci_stack, 0U, first_protocol(cands[0].protocols), K_SECONDS(5),
			  &tgt);
	if (sel == 0) {
		uint8_t buf[64];
		size_t len = 0U;

		printk("NOTE select of a card that left: presence %d\n",
		       nfcs_rw_presence(&hw_nci_stack));
		next = nfcs_rw_read_ndef(&hw_nci_stack, buf, sizeof(buf), &len);
	}
	printk("NOTE select of a card that left: select %d, next exchange %d\n", sel, next);
	zassert_true((sel == -ENOTCONN) || ((sel == 0) && (next == -ENOTCONN)),
		     "select %d, next %d", sel, next);
	(void)nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP);
	zassert_ok(nfcs_stop(&hw_nci_stack));
}
