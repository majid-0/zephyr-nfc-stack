/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8 (Req 6.8.2.3 and
 *          Table 20: SEL_RES of a Type 2 and of a Type 4A tag); NFC Forum Type 2 Tag
 *          Operation 1.1 (2011-05-31) sections 2.1, 2.3, 6.1; NFC Forum Type 4 Tag Operation
 *          3.0 (2014-01-23) sections 5.5.1 to 5.5.7 (NDEF read and update procedures)
 */

/*
 * Hands-free emulation paths on the nRF54LM20 DK with the three radios stacked on it.
 *
 * The PN7160 presents a Type 4 tag, which the ST25R3916 polls for, reads, and writes to: the
 * emulated tag's message holds the new text, and the pump of the PN7160 has been told of
 * it (NFCS_EVT_CE_NDEF_WRITTEN).
 *
 * The ST25R3916 listens on NFC-A, a Type 2 tag (read-only on this chip: no 4-bit ACK in
 * passive target mode, DS13541 Table 71) and then a Type 4 tag, while the PN7160 polls.
 * A node with the digital backend never emulates (core/stack.c), so these two cases run in
 * the scenario that builds without it (CONFIG_NFC_STACK_DIGITAL=n) and are skipped in the
 * other; the cases that poll with the ST25R3916 are skipped in that one.
 *
 * The stacks and the helpers are those of test_poll.c.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

extern struct nfcs_stack hw_st_stack;
extern struct nfcs_stack hw_nci_stack;
extern const uint8_t hw_msg_old[9];
extern const uint8_t hw_msg_new[10];
extern const struct nfcs_discovery_cfg hw_poll_a;

int hw_card_start(struct nfcs_stack *stack, const struct nfcs_ce_profile *profile);
int hw_card_written(void);
void hw_stop_both(struct nfcs_stack *reader);
void hw_read_write_cycle(struct nfcs_stack *reader, enum nfcs_protocol protocol,
			 const struct nfcs_listen_a *id);
void hw_t2t_image(uint8_t mem[64], const struct nfcs_listen_a *id);
void hw_t4t_message(uint8_t *msg, size_t cap, size_t *len);
const struct nfcs_target *hw_wait_found(struct nfcs_stack *reader, struct nfcs_event *evt);

/* SENS_RES 44h 00h: double-size NFCID1. SEL_RES 00h: Type 2 tag; 20h: Type 4A tag. */
static const struct nfcs_listen_a pn_t4t_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x12, 0x22, 0x32, 0x42, 0x52, 0x62},
};
static const struct nfcs_listen_a st_t2t_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x13, 0x23, 0x33, 0x43, 0x53, 0x63},
};
static const struct nfcs_listen_a st_t4t_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x14, 0x24, 0x34, 0x44, 0x54, 0x64},
};

static uint8_t pn_t4t_msg[64];
static size_t pn_t4t_len;
static uint8_t st_t2t_mem[64];
static uint8_t st_t4t_msg[64];
static size_t st_t4t_len;

NFCS_CE_T4T_DEFINE(hw_pn_t4t, &pn_t4t_id, pn_t4t_msg, sizeof(pn_t4t_msg), &pn_t4t_len, false);
NFCS_CE_T2T_DEFINE(hw_st_t2t, &st_t2t_id, st_t2t_mem, sizeof(st_t2t_mem), false);
NFCS_CE_T4T_DEFINE(hw_st_t4t, &st_t4t_id, st_t4t_msg, sizeof(st_t4t_msg), &st_t4t_len, false);

/* The ST25R3916 listens only where its node has no backend. */
static void skip_with_digital(void)
{
	if (IS_ENABLED(CONFIG_NFC_STACK_DIGITAL)) {
		ztest_test_skip();
	}
}

ZTEST(three_radios_hw, test_pn7160_presents_type4_to_st25r)
{
	if (!IS_ENABLED(CONFIG_NFC_STACK_DIGITAL)) {
		ztest_test_skip();
	}
	hw_t4t_message(pn_t4t_msg, sizeof(pn_t4t_msg), &pn_t4t_len);

	zassert_ok(hw_card_start(&hw_nci_stack, &hw_pn_t4t));
	hw_read_write_cycle(&hw_st_stack, NFCS_PROTO_ISO_DEP, &pn_t4t_id);
	hw_stop_both(&hw_st_stack);

	/* The reader's write reached the emulated tag's message. */
	zassert_true(hw_card_written() >= 1, "no NFCS_EVT_CE_NDEF_WRITTEN");
	zassert_equal(pn_t4t_len, sizeof(hw_msg_new), "NLEN %zu", pn_t4t_len);
	zassert_mem_equal(pn_t4t_msg, hw_msg_new, sizeof(hw_msg_new));
}

/*
 * Read-only on this chip (T-42): the ST25R3916 sends no 4-bit frame in passive target mode
 * (DS13541 Table 71, Table 28 note 1), so the WRITE gets no ACK and does not land (ce_t2t.h).
 * The reader finds and reads the tag, its write fails, and the image keeps the old message.
 */
ZTEST(three_radios_hw, test_st25r_listens_type2_while_pn7160_polls)
{
	uint8_t buf[64];
	size_t len = 0U;
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;
	int ret;

	skip_with_digital();
	hw_t2t_image(st_t2t_mem, &st_t2t_id);

	zassert_ok(hw_card_start(&hw_st_stack, &hw_st_t2t));
	zassert_ok(nfcs_start(&hw_nci_stack, &hw_poll_a));
	tgt = hw_wait_found(&hw_nci_stack, &evt);
	zassert_equal(tgt->protocol, NFCS_PROTO_T2T, "protocol %d", tgt->protocol);
	zassert_mem_equal(tgt->id, st_t2t_id.nfcid1, st_t2t_id.nfcid1_len);
	zassert_ok(nfcs_rw_read_ndef(&hw_nci_stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_old), "length %zu", len);
	zassert_mem_equal(buf, hw_msg_old, sizeof(hw_msg_old));
	ret = nfcs_rw_write_ndef(&hw_nci_stack, hw_msg_new, sizeof(hw_msg_new));
	zassert_not_equal(ret, 0, "the write to a read-only Type 2 card passed");
	(void)nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP);
	hw_stop_both(&hw_nci_stack);

	/* The NDEF Message TLV of the image still holds the old message. */
	zassert_equal(st_t2t_mem[17], sizeof(hw_msg_old), "TLV length %u", st_t2t_mem[17]);
	zassert_mem_equal(&st_t2t_mem[18], hw_msg_old, sizeof(hw_msg_old));
}

ZTEST(three_radios_hw, test_st25r_listens_type4_while_pn7160_polls)
{
	skip_with_digital();
	hw_t4t_message(st_t4t_msg, sizeof(st_t4t_msg), &st_t4t_len);

	zassert_ok(hw_card_start(&hw_st_stack, &hw_st_t4t));
	hw_read_write_cycle(&hw_nci_stack, NFCS_PROTO_ISO_DEP, &st_t4t_id);
	hw_stop_both(&hw_nci_stack);

	zassert_true(hw_card_written() >= 1, "no NFCS_EVT_CE_NDEF_WRITTEN");
	zassert_equal(st_t4t_len, sizeof(hw_msg_new), "NLEN %zu", st_t4t_len);
	zassert_mem_equal(st_t4t_msg, hw_msg_new, sizeof(hw_msg_new));
}
