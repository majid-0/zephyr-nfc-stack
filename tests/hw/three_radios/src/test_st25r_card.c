/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8 (Table 20: SEL_RES of
 *          a Type 2 tag); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1, 2.3 and
 *          6.1 (READ, command 30h); NFC Forum Activity 2.3 section 5 (discovery)
 */

/*
 * The ST25R3916 presents an NFC-A card without ISO-DEP, round after round, and the PN7160 polls
 * for it: 24 rounds, a Type 2 tag and a frame card by turns (the tag first), each round with an
 * NFCID1 of its own; two rounds with automatic discovery, then two with manual discovery (the list,
 * then the choice, as test_select.c does), and so on. Each round must find the card within 10 s and
 * read it (ten READs of the frame card; the NDEF message of the tag); then the reader and the card
 * stop.
 *
 * The tag is read-only on this chip: the ST25R3916 sends no 4-bit frame in passive target mode
 * (DS13541 Table 71, Table 28 note 1), so a WRITE gets no ACK (st25r3916_listen_send(), -ENOTSUP)
 * and does not land (ce_t2t.h). Each tag round still sends a WRITE: it must fail, the tag's image
 * must still hold the old message, and the rounds after it must find the card (T-42: a 4-bit ACK
 * sent as it was before left the card unseen in the rounds after it).
 *
 * A round that fails prints its number, the discovery, the card and the step that failed, and the
 * case goes on to the next round, so that one run shows the pattern. Every round prints one ROUND
 * line; the case fails at the end if any round failed.
 *
 * The suite sorts before the others, so that its first round is the first card of the boot. It
 * runs in both images: with the digital backend a polling stack emulates on its radio too.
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
extern const struct nfcs_discovery_cfg hw_poll_a;
extern const struct nfcs_discovery_cfg hw_poll_a_manual;

int hw_emu_start(unsigned int slot, struct nfcs_stack *stack,
		 const struct nfcs_ce_profile *profile);
int hw_emu_stop(unsigned int slot);
void hw_t2t_image(uint8_t mem[64], const struct nfcs_listen_a *id);

#define ROUNDS     24
#define FIND_MS    10000
#define FIND_STEP  K_MSEC(500)
#define READS      10
#define CAND_MAX   4
#define SELECT_END K_SECONDS(5)

/* READ of block 0 (T2TOP 6.1) and the 16 bytes the frame card answers, as hw_frame_st's do. */
static const uint8_t card_read[2] = {0x30, 0x00};
static const uint8_t card_block[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
				       0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};

/*
 * SENS_RES 44h 00h: double-size NFCID1; SEL_RES 00h: Type 2 tag (Table 20). Bytes 1 and 2 of the
 * NFCID1 are set per round (card_id()), so that no two rounds present the same card.
 */
static struct nfcs_listen_a frame_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x60, 0x00, 0x3C, 0x4C, 0x5C, 0x6C},
};
static struct nfcs_listen_a tag_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x70, 0x00, 0x3D, 0x4D, 0x5D, 0x6D},
};

static enum nfcs_ce_action card_handler(void *user, const uint8_t *cmd, size_t cmd_len,
					uint8_t *rsp, size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);

	if ((cmd_len < sizeof(card_read)) || (cmd[0] != card_read[0]) ||
	    (rsp_cap < sizeof(card_block))) {
		return NFCS_CE_SILENT;
	}
	memcpy(rsp, card_block, sizeof(card_block));
	*rsp_bits = 8U * sizeof(card_block);
	return NFCS_CE_SEND;
}

static uint8_t tag_mem[64];
NFCS_CE_FRAME_A_DEFINE(hw_card_frame_st, &frame_id, card_handler, NULL);
NFCS_CE_T2T_DEFINE(hw_card_t2t_st, &tag_id, tag_mem, sizeof(tag_mem), false);

/* What a round got to. */
enum step {
	STEP_START,
	STEP_FIND,
	STEP_SELECT,
	STEP_READ,
	STEP_WRITE,
	STEP_STOP,
	STEP_DONE,
};

static const char *const step_name[] = {
	[STEP_START] = "card start", [STEP_FIND] = "not found", [STEP_SELECT] = "select",
	[STEP_READ] = "read",        [STEP_WRITE] = "write",    [STEP_STOP] = "stop",
	[STEP_DONE] = "none",
};

struct round {
	bool manual;
	bool tag;
	enum step failed;
	int ret;
	int find_ms;
	/* What the WRITE of a tag round returned (it must fail on this chip). */
	int write_ret;
};

static struct nfcs_listen_a *card_id(unsigned int r, bool tag)
{
	struct nfcs_listen_a *id = tag ? &tag_id : &frame_id;

	id->nfcid1[2] = (uint8_t)(0x10U + r);
	return id;
}

/* Automatic discovery: the first target. -ETIMEDOUT when none came within FIND_MS. */
static int find_auto(struct nfcs_stack *reader, const struct nfcs_listen_a *id)
{
	int64_t end = k_uptime_get() + FIND_MS;
	struct nfcs_event evt = {0};
	int ret;

	ret = nfcs_start(reader, &hw_poll_a);
	if (ret != 0) {
		return ret;
	}
	while (k_uptime_get() < end) {
		ret = nfcs_process(reader, &evt, FIND_STEP);
		if (ret == -EAGAIN) {
			continue;
		}
		if (ret != 0) {
			return ret;
		}
		if ((evt.type != NFCS_EVT_TARGET_FOUND) || (evt.target == NULL)) {
			printk("NOTE card: event %d\n", evt.type);
			continue;
		}
		if ((evt.target->id_len != id->nfcid1_len) ||
		    (memcmp(evt.target->id, id->nfcid1, id->nfcid1_len) != 0)) {
			printk("NOTE card: another target found, id_len %u\n", evt.target->id_len);
			return -ENOENT;
		}
		return 0;
	}
	return -ETIMEDOUT;
}

/* Manual discovery: the card among the candidates, then chosen. */
static int find_manual(struct nfcs_stack *reader, const struct nfcs_listen_a *id, bool *listed)
{
	int64_t end = k_uptime_get() + FIND_MS;
	struct nfcs_candidate cands[CAND_MAX];
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt = NULL;
	size_t count = 0U;
	int ret;

	*listed = false;
	ret = nfcs_start(reader, &hw_poll_a_manual);
	if (ret != 0) {
		return ret;
	}
	while (k_uptime_get() < end) {
		ret = nfcs_process(reader, &evt, FIND_STEP);
		if (ret == -EAGAIN) {
			continue;
		}
		if (ret != 0) {
			return ret;
		}
		if (evt.type != NFCS_EVT_TARGETS_FOUND) {
			printk("NOTE card: event %d\n", evt.type);
			continue;
		}
		ret = nfcs_targets(reader, cands, CAND_MAX, &count);
		if (ret != 0) {
			return ret;
		}
		for (size_t i = 0U; i < count; i++) {
			if ((cands[i].id_len != id->nfcid1_len) ||
			    (memcmp(cands[i].id, id->nfcid1, id->nfcid1_len) != 0)) {
				continue;
			}
			*listed = true;
			printk("NOTE card: listed as candidate %zu of %zu, protocols %02x\n", i,
			       count, cands[i].protocols);
			return nfcs_select(reader, (uint8_t)i, NFCS_PROTO_T2T, SELECT_END, &tgt);
		}
		printk("NOTE card: %zu candidates, the card not among them\n", count);
		return -ENOENT;
	}
	return -ETIMEDOUT;
}

static int read_frame_card(struct nfcs_stack *reader)
{
	uint8_t rx[32];

	for (int n = 0; n < READS; n++) {
		struct nfcs_xfer xfer = {
			.tx = card_read,
			.tx_len = sizeof(card_read),
			.rx = rx,
			.rx_cap = sizeof(rx),
			.timeout = K_MSEC(500),
		};
		int ret = nfcs_rw_exchange(reader, &xfer);

		if (ret != 0) {
			printk("NOTE card: READ %d returned %d\n", n, ret);
			return ret;
		}
		if ((xfer.rx_len < sizeof(card_block)) ||
		    (memcmp(rx, card_block, sizeof(card_block)) != 0)) {
			printk("NOTE card: READ %d answered %zu bytes, not the block\n", n,
			       xfer.rx_len);
			return -EBADMSG;
		}
	}
	return 0;
}

static int read_message(struct nfcs_stack *reader, const uint8_t *want, size_t want_len)
{
	uint8_t buf[64] = {0};
	size_t len = 0U;
	int ret = nfcs_rw_read_ndef(reader, buf, sizeof(buf), &len);

	if (ret != 0) {
		return ret;
	}
	return ((len == want_len) && (memcmp(buf, want, want_len) == 0)) ? 0 : -EBADMSG;
}

/* One round: the card presented, found, read, for the tag a WRITE that must fail, both stopped. */
static void run_round(unsigned int r, struct round *res)
{
	struct nfcs_stack *reader = &hw_nci_stack;
	const struct nfcs_listen_a *id = card_id(r, res->tag);
	const struct nfcs_ce_profile *card = res->tag ? &hw_card_t2t_st : &hw_card_frame_st;
	int64_t t0;
	bool listed = false;
	int ret;
	int stop_reader;
	int stop_card;

	res->failed = STEP_DONE;
	res->ret = 0;
	res->find_ms = -1;
	if (res->tag) {
		hw_t2t_image(tag_mem, id);
	}

	ret = hw_emu_start(0U, &hw_st_stack, card);
	if (ret != 0) {
		res->failed = STEP_START;
		res->ret = ret;
		(void)hw_emu_stop(0U);
		return;
	}

	t0 = k_uptime_get();
	ret = res->manual ? find_manual(reader, id, &listed) : find_auto(reader, id);
	if (ret == 0) {
		res->find_ms = (int)(k_uptime_get() - t0);
	} else {
		res->failed = (res->manual && listed) ? STEP_SELECT : STEP_FIND;
		res->ret = ret;
	}
	if ((ret == 0) && !res->tag) {
		ret = read_frame_card(reader);
		if (ret != 0) {
			res->failed = STEP_READ;
			res->ret = ret;
		}
	}
	if ((ret == 0) && res->tag) {
		ret = read_message(reader, hw_msg_old, sizeof(hw_msg_old));
		if (ret != 0) {
			res->failed = STEP_READ;
			res->ret = ret;
		}
	}
	if ((ret == 0) && res->tag) {
		/* Read-only on this chip: the WRITE must fail (no ACK). */
		res->write_ret = nfcs_rw_write_ndef(reader, hw_msg_new, sizeof(hw_msg_new));
		if (res->write_ret == 0) {
			res->failed = STEP_WRITE;
			res->ret = 0;
		}
	}
	if (res->find_ms >= 0) {
		/* Automatic rounds are released as frame_case() does, manual ones as session(). */
		(void)nfcs_rw_release(reader, res->manual ? NFCS_RELEASE_SLEEP : NFCS_RELEASE_DROP);
	}

	stop_reader = nfcs_stop(reader);
	stop_card = hw_emu_stop(0U);
	if ((res->failed == STEP_DONE) && ((stop_reader != 0) || (stop_card != 0))) {
		res->failed = STEP_STOP;
		res->ret = (stop_reader != 0) ? stop_reader : stop_card;
	}
	/* The tag's own image still holds the old message (T2TOP 2.3: the NDEF Message TLV). */
	if ((res->failed == STEP_DONE) && res->tag &&
	    ((tag_mem[17] != sizeof(hw_msg_old)) ||
	     (memcmp(&tag_mem[18], hw_msg_old, sizeof(hw_msg_old)) != 0))) {
		res->failed = STEP_WRITE;
		res->ret = -EBADMSG;
	}
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&hw_nfct_stack);
	(void)nfcs_stop(&hw_nci_stack);
	(void)nfcs_stop(&hw_st_stack);
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&hw_nci_stack);
	(void)hw_emu_stop(0U);
	(void)nfcs_stop(&hw_st_stack);
}

ZTEST_SUITE(three_radios_card, NULL, NULL, before, after, NULL);

ZTEST(three_radios_card, test_st25r_plain_card_found_every_round)
{
	struct round res[ROUNDS];
	unsigned int failed = 0U;

	for (unsigned int r = 0U; r < ROUNDS; r++) {
		res[r] = (struct round){
			.manual = ((r / 2U) % 2U) != 0U,
			.tag = (r % 2U) == 0U,
		};
		run_round(r, &res[r]);
		printk("ROUND %u discovery=%s card=%s id=%02x find_ms=%d failed=%s ret=%d "
		       "write=%d\n",
		       r + 1U, res[r].manual ? "manual" : "auto", res[r].tag ? "t2t" : "frame",
		       (unsigned int)(0x10U + r), res[r].find_ms, step_name[res[r].failed],
		       res[r].ret, res[r].write_ret);
		if (res[r].failed != STEP_DONE) {
			failed++;
		}
	}
	printk("ROUNDS passed %u of %u\n", ROUNDS - failed, ROUNDS);
	zassert_equal(failed, 0U, "%u of %u rounds failed", failed, ROUNDS);
}
