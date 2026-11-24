/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8 (Req 6.8.2.3 and
 *          Table 20: SEL_RES of a Type 2 and of a Type 4A tag), 9.5.2 (the 8-byte UID of
 *          NFC-V); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1 (memory), 2.3
 *          (TLV blocks), 6.1 (CC); NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 5.5
 *          (NDEF read and write procedures); NFC Forum Type 5 Tag 1.0 sections 5.5
 * (READ_MULTIPLE_BLOCK, Table 25) and 17.5 (addressed mode, Table 15)
 */

/*
 * Hands-free reader paths on the nRF54LM20 DK with the three radios stacked on it: the
 * NFCT presents a Type 2 tag, then a Type 4 tag, and the ST25R3916 polls; then the same
 * with the PN7160 polling. Each case finds the tag, reads its NDEF message, writes
 * another, reads it back and releases the tag, then stops both stacks and takes the 0 of
 * nfcs_stop() as the proof that both radios are idle (stack.h: "the chip is idle").
 *
 * One more case is not hands-free: NFC-V on the ST25R3916, with a person's ISO/IEC 15693
 * tag on the antenna (CONFIG_THREE_RADIOS_NFCV_TAG). Skipped otherwise.
 *
 * The three stacks are defined here, once per node; test_ce.c uses them and the helpers
 * below.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

NFCS_STACK_DT_DEFINE(hw_st_stack, DT_NODELABEL(nfc_st));
NFCS_STACK_DT_DEFINE(hw_nci_stack, DT_NODELABEL(nfc_nci));
NFCS_STACK_DT_DEFINE(hw_nfct_stack, DT_NODELABEL(nfct));

/* How long a reader may take to find a card that is there. */
#define FIND_BUDGET_MS 15000
/* One wait inside the budget. */
#define FIND_STEP      K_MSEC(500)
/* How long the pump of a card may take to end after nfcs_stop(). */
#define CARD_END       K_SECONDS(5)
/* Pump thread of the card: above the ztest thread, so that a reply is never late. */
#define CARD_PRIO      K_PRIO_COOP(1)
#define CARD_STACK     4096

/* NDEF messages: one Text record each, "hi" and "ok!" in English (Text RTD 1.0). */
const uint8_t hw_msg_old[9] = {0xD1, 0x01, 0x05, 0x54, 0x02, 'e', 'n', 'h', 'i'};
const uint8_t hw_msg_new[10] = {0xD1, 0x01, 0x06, 0x54, 0x02, 'e', 'n', 'o', 'k', '!'};

/* SENS_RES 44h 00h: double-size NFCID1. SEL_RES 00h: Type 2 tag; 20h: Type 4A tag. */
static const struct nfcs_listen_a t2t_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
};
static const struct nfcs_listen_a t4t_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x11, 0x21, 0x31, 0x41, 0x51, 0x61},
};

static uint8_t t2t_mem[64];
static uint8_t t4t_msg[64];
static size_t t4t_len;

NFCS_CE_T2T_DEFINE(hw_nfct_t2t, &t2t_id, t2t_mem, sizeof(t2t_mem), false);
NFCS_CE_T4T_DEFINE(hw_nfct_t4t, &t4t_id, t4t_msg, sizeof(t4t_msg), &t4t_len, false);

static const struct nfcs_discovery_cfg poll_a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
static const struct nfcs_discovery_cfg poll_v = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_V)};

/* The pump of the card on the stack under test. */
static K_THREAD_STACK_DEFINE(card_stack_mem, CARD_STACK);
static struct k_thread card_thread;
static K_SEM_DEFINE(card_started, 0, 1);
static struct nfcs_stack *card_stack;
static const struct nfcs_ce_profile *card_profile;
static int card_start_ret;
static atomic_t card_written;
static bool card_running;

static void card_entry(void *p1, void *p2, void *p3)
{
	const struct nfcs_discovery_cfg cfg = {.listen = card_profile};
	struct nfcs_event evt;
	int ret;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	card_start_ret = nfcs_start(card_stack, &cfg);
	k_sem_give(&card_started);
	while (card_start_ret == 0) {
		ret = nfcs_process(card_stack, &evt, K_FOREVER);
		if ((ret == 0) && (evt.type == NFCS_EVT_CE_NDEF_WRITTEN)) {
			(void)atomic_inc(&card_written);
		} else if ((ret != 0) && (ret != -EAGAIN)) {
			break;
		}
	}
}

int hw_card_start(struct nfcs_stack *stack, const struct nfcs_ce_profile *profile)
{
	card_stack = stack;
	card_profile = profile;
	card_start_ret = -EINVAL;
	atomic_set(&card_written, 0);
	k_sem_reset(&card_started);
	(void)k_thread_create(&card_thread, card_stack_mem, K_THREAD_STACK_SIZEOF(card_stack_mem),
			      card_entry, NULL, NULL, NULL, CARD_PRIO, 0, K_NO_WAIT);
	card_running = true;
	zassert_ok(k_sem_take(&card_started, K_SECONDS(10)), "the card did not start");
	return card_start_ret;
}

/* Stops the card and waits for its pump. Returns what nfcs_stop() returned. */
int hw_card_stop(void)
{
	int ret = 0;

	if (card_running) {
		if (card_start_ret == 0) {
			ret = nfcs_stop(card_stack);
		}
		zassert_ok(k_thread_join(&card_thread, CARD_END), "the card's pump did not end");
		card_running = false;
	}
	return ret;
}

/* NDEF messages written to the card since hw_card_start(). */
int hw_card_written(void)
{
	return (int)atomic_get(&card_written);
}

/* Waits for the reader's first target. */
const struct nfcs_target *hw_wait_found(struct nfcs_stack *reader, struct nfcs_event *evt)
{
	int64_t end = k_uptime_get() + FIND_BUDGET_MS;
	int ret;

	while (true) {
		ret = nfcs_process(reader, evt, FIND_STEP);
		if (ret == 0) {
			break;
		}
		zassert_equal(ret, -EAGAIN, "nfcs_process: %d", ret);
		zassert_true(k_uptime_get() < end, "no target within %d ms", FIND_BUDGET_MS);
	}
	zassert_equal(evt->type, NFCS_EVT_TARGET_FOUND, "event %d", evt->type);
	zassert_not_null(evt->target);
	return evt->target;
}

/*
 * One session of a reader on a Type 2 or Type 4 card: find it, read the message, write a
 * new one, read that back and release. The card holds hw_msg_old. The reader is left
 * started.
 */
void hw_read_write_cycle(struct nfcs_stack *reader, enum nfcs_protocol protocol,
			 const struct nfcs_listen_a *id)
{
	uint8_t buf[64];
	size_t len = 0U;
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;

	zassert_ok(nfcs_start(reader, &poll_a));
	tgt = hw_wait_found(reader, &evt);
	zassert_equal(tgt->tech, NFCS_TECH_A);
	zassert_equal(tgt->protocol, protocol, "protocol %d", tgt->protocol);
	zassert_equal(tgt->id_len, id->nfcid1_len, "id_len %u", tgt->id_len);
	zassert_mem_equal(tgt->id, id->nfcid1, id->nfcid1_len);

	zassert_ok(nfcs_rw_read_ndef(reader, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_old), "length %zu", len);
	zassert_mem_equal(buf, hw_msg_old, sizeof(hw_msg_old));

	zassert_ok(nfcs_rw_write_ndef(reader, hw_msg_new, sizeof(hw_msg_new)));
	memset(buf, 0, sizeof(buf));
	zassert_ok(nfcs_rw_read_ndef(reader, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_new), "length %zu", len);
	zassert_mem_equal(buf, hw_msg_new, sizeof(hw_msg_new));

	zassert_ok(nfcs_rw_release(reader, NFCS_RELEASE_DROP));
}

/* Stops the reader and the card; both must report an idle chip. */
void hw_stop_both(struct nfcs_stack *reader)
{
	int reader_ret = nfcs_stop(reader);
	int card_ret = hw_card_stop();

	zassert_ok(reader_ret, "reader's radio not idle: %d", reader_ret);
	zassert_ok(card_ret, "card's radio not idle: %d", card_ret);
}

/* Blocks 0 to 2 hold the identity; the CC and an NDEF Message TLV follow (T2TOP 2.1, 2.3, 6.1). */
void hw_t2t_image(uint8_t mem[64], const struct nfcs_listen_a *id)
{
	const uint8_t *u = id->nfcid1;

	memset(mem, 0, 64);
	memcpy(&mem[0], &u[0], 3);
	mem[3] = 0x88U ^ u[0] ^ u[1] ^ u[2];
	memcpy(&mem[4], &u[3], 4);
	mem[8] = u[3] ^ u[4] ^ u[5] ^ u[6];
	/* CC: magic E1h, mapping 1.0, 48 data bytes, read and write access. */
	mem[12] = 0xE1U;
	mem[13] = 0x10U;
	mem[14] = 0x06U;
	mem[15] = 0x00U;
	mem[16] = 0x03U;
	mem[17] = sizeof(hw_msg_old);
	memcpy(&mem[18], hw_msg_old, sizeof(hw_msg_old));
	mem[18 + sizeof(hw_msg_old)] = 0xFEU;
}

/* A Type 4 profile's message buffer, holding hw_msg_old. */
void hw_t4t_message(uint8_t *msg, size_t cap, size_t *len)
{
	memset(msg, 0, cap);
	memcpy(msg, hw_msg_old, sizeof(hw_msg_old));
	*len = sizeof(hw_msg_old);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&hw_nfct_stack);
	(void)nfcs_stop(&hw_nci_stack);
	(void)nfcs_stop(&hw_st_stack);
	hw_t2t_image(t2t_mem, &t2t_id);
	hw_t4t_message(t4t_msg, sizeof(t4t_msg), &t4t_len);
}

static void type2_case(struct nfcs_stack *reader)
{
	zassert_ok(hw_card_start(&hw_nfct_stack, &hw_nfct_t2t));
	hw_read_write_cycle(reader, NFCS_PROTO_T2T, &t2t_id);
	hw_stop_both(reader);

	/* The card's image holds the new message in its NDEF Message TLV. */
	zassert_equal(t2t_mem[17], sizeof(hw_msg_new), "TLV length %u", t2t_mem[17]);
	zassert_mem_equal(&t2t_mem[18], hw_msg_new, sizeof(hw_msg_new));
}

static void type4_case(struct nfcs_stack *reader)
{
	zassert_ok(hw_card_start(&hw_nfct_stack, &hw_nfct_t4t));
	hw_read_write_cycle(reader, NFCS_PROTO_ISO_DEP, &t4t_id);
	hw_stop_both(reader);

	/* The stack told the pump of the write, and the message buffer holds it. */
	zassert_true(hw_card_written() >= 1, "no NFCS_EVT_CE_NDEF_WRITTEN");
	zassert_equal(t4t_len, sizeof(hw_msg_new), "NLEN %zu", t4t_len);
	zassert_mem_equal(t4t_msg, hw_msg_new, sizeof(hw_msg_new));
}

/* The ST25R3916 polls through the digital backend; without it the node only emulates. */
static void skip_without_digital(void)
{
	if (!IS_ENABLED(CONFIG_NFC_STACK_DIGITAL)) {
		ztest_test_skip();
	}
}

ZTEST(three_radios_hw, test_st25r_reads_nfct_type2)
{
	skip_without_digital();
	type2_case(&hw_st_stack);
}

ZTEST(three_radios_hw, test_st25r_reads_nfct_type4)
{
	skip_without_digital();
	type4_case(&hw_st_stack);
}

ZTEST(three_radios_hw, test_pn7160_reads_nfct_type2)
{
	type2_case(&hw_nci_stack);
}

ZTEST(three_radios_hw, test_pn7160_reads_nfct_type4)
{
	type4_case(&hw_nci_stack);
}

/*
 * NFC-V, attended: the ST25R3916 finds a person's ISO/IEC 15693 tag by inventory and reads
 * four blocks of it in addressed mode with READ_MULTIPLE_BLOCK (T5T Table 25: first block,
 * number of blocks less one).
 */
ZTEST(three_radios_hw, test_st25r_reads_an_nfcv_tag)
{
	uint8_t cmd[12] = {0x22U, 0x23U};
	uint8_t rx[1 + (4 * 32)];
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(500),
	};

	if (!IS_ENABLED(CONFIG_THREE_RADIOS_NFCV_TAG)) {
		ztest_test_skip();
	}
	skip_without_digital();

	zassert_ok(nfcs_start(&hw_st_stack, &poll_v));
	tgt = hw_wait_found(&hw_st_stack, &evt);
	zassert_equal(tgt->tech, NFCS_TECH_V);
	zassert_equal(tgt->protocol, NFCS_PROTO_T5T, "protocol %d", tgt->protocol);
	zassert_equal(tgt->id_len, 8U, "id_len %u", tgt->id_len);

	memcpy(&cmd[2], tgt->id, 8);
	cmd[10] = 0U;
	cmd[11] = 3U;
	zassert_ok(nfcs_rw_exchange(&hw_st_stack, &xfer));
	zassert_equal(xfer.rx_last_bits, 0U);
	zassert_true(xfer.rx_len >= (1U + 4U * 4U), "answer %zu bytes", xfer.rx_len);
	zassert_equal(rx[0], 0U, "response flags %02x", rx[0]);

	zassert_ok(nfcs_rw_release(&hw_st_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&hw_st_stack));
}

ZTEST_SUITE(three_radios_hw, NULL, NULL, before, NULL, NULL);
