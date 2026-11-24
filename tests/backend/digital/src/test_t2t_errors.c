/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 12.6 and B.6 (Table 113);
 *          NFC Forum Activity 2.3 (2023-02-03) sections 6.6, 6.7 and 9.4.4; NFC Forum Type 2 Tag
 *          Operation 1.1 (2011-05-31) section 5.3 and Tables 3 to 5; NFC Forum Digital Protocol
 *          1.0 (2010-11-17) Reqs 9.8.3.3 and 9.9.1.3, Tables 53, 55 and 118 (passive ACK, NACK,
 *          ACK, waits)
 */

/*
 * Error handling of the Type 2 exchange (Digital 2.3 section 12.6), through
 * the backend's exchange(), as digital_backend.h states it:
 * - Req 12.6.1.1: a READ or WRITE whose answer has a Transmission Error is
 *   sent again, up to n_T2T,RETRY,ERROR consecutive retries (Table 113, 1 to
 *   2); other commands are not.
 * - Req 12.6.1.2, its first option: after a Protocol Error (a NACK included)
 *   or a Timeout Error to READ, WRITE or SECTOR SELECT, Device Activation
 *   (ALL_REQ, one SEL_REQ per cascade level, Activity 2.3 Reqs 9.4.4.1 and
 *   9.4.4.4 to 9.4.4.11), and the error returned, or for READ and WRITE the
 *   command once more and its result. When a SECTOR SELECT packet 1 was
 *   started (sent, whatever came back) since the last activation that
 *   succeeded, the command is sent again only after the backend has
 *   selected again the sector the last acknowledged packet 2 named, sector
 *   0 included (digital_backend.h, exchange(), CHOSEN), and not at all when
 *   no packet 2 was acknowledged since that packet 1: a tag that falls back
 *   after the error (the NOTE to Req 12.6.1.2) may then be in sector 0,
 *   which Type 2 Tag Operation 1.1 RQ_T2T_CSE_017 gives after power-up and
 *   after a protocol infringement, or still in its sector, so a command meant
 *   for one sector must not land in another. Any answer to SECTOR SELECT
 *   packet 2 is a Protocol Error (Digital 1.0 Req 9.8.3.3).
 * - A wait the caller's timeout cut short is no Timeout Error: no recovery.
 *   Whether it was cut is the decision the exchange made when it chose its
 *   wait (digital_t2t.h step 1), for an absolute timeout too.
 * The card falls back after such an error as the NOTE to Req 12.6.1.2 says
 * a Type 2 tag does (nfca_card_config, t2t_error_idle), unless a test says
 * otherwise, and is in sector 0 after the fall (t2t_sector_kept false)
 * unless a test runs it under the other reading too, in which it keeps its
 * sector through the fall and the activation.
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_t2t_errors, NULL, NULL, test_before, test_after, NULL);

/* n_T2T,RETRY,ERROR, Poll Mode: 1 to 2. Digital 2.3 Table 113. */
#define DOC_RETRY_MIN 1
#define DOC_RETRY_MAX 2

/* ACK Ah and NACK 0h, 4 bits. Digital 1.0 Tables 55 and 53 (test_exchange.c says why 1.0). */
#define DOC_ACK  0xA
#define DOC_NACK 0x0

static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

/* READ block 1, WRITE block 5, SECTOR SELECT packet 1. T2TOP 1.1 Tables 3, 4, 5. */
static const uint8_t cmd_read[] = {NFCS_DIG_T2T_READ, 1};
static const uint8_t cmd_write[] = {NFCS_DIG_T2T_WRITE, 5, 0xDE, 0xAD, 0xBE, 0xEF};
static const uint8_t cmd_ss1[] = {NFCS_DIG_T2T_SECTOR_SELECT, NFCS_DIG_T2T_SECTOR_SELECT_2};
/* WRITE block 20: past a memory of 1 KiB and 64 bytes in sector 1, inside it in sector 0. */
static const uint8_t write20[] = {NFCS_DIG_T2T_WRITE, 20, 0x5A, 0x5B, 0x5C, 0x5D};
/* SECTOR SELECT packet 2: SecNo, then 3 RFU bytes 00h. T2TOP 1.1 Table 5, RQ_T2T_CSE_017. */
static const uint8_t p2_sector0[] = {0x00, 0x00, 0x00, 0x00};
/* SecNo FFh: RFU (Table 5), the backend's "not known" (digital_t2t.h, NFCS_DIG_T2T_SECNO_RFU). */
#define DOC_SECNO_RFU 0xFFU
static const uint8_t p2_sector1[] = {0x01, 0x00, 0x00, 0x00};
static const uint8_t p2_rfu[] = {0xFF, 0x00, 0x00, 0x00};

/* Air log events before the last exchange. */
static uint32_t xmark;

/* Card 0, double size, Type 2, falling back after an error when @p fall; reported ACTIVATED. */
static void activate(bool fall)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_cfgs[0].t2t_error_idle = fall;
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
}

static int xchg_f(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_cap, uint32_t flags,
		  k_timeout_t timeout, struct nfcs_xfer *out)
{
	struct nfcs_xfer x = {.tx = tx,
			      .tx_len = tx_len,
			      .rx = rx,
			      .rx_cap = rx_cap,
			      .flags = flags,
			      .timeout = timeout};
	int ret;

	xmark = test_air_count();
	ret = BE_API->exchange(&test_be, &x);
	if (out != NULL) {
		*out = x;
	}

	return ret;
}

static int xchg_t(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_cap, k_timeout_t timeout,
		  struct nfcs_xfer *out)
{
	return xchg_f(tx, tx_len, rx, rx_cap, 0, timeout, out);
}

static int xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_cap, struct nfcs_xfer *out)
{
	return xchg_t(tx, tx_len, rx, rx_cap, K_MSEC(100), out);
}

/*
 * The frames of the last exchange, one letter each: R READ, W WRITE, S
 * SECTOR SELECT packet 1, 2 a 4-byte frame (packet 2), A ALL_REQ, L SEL_REQ,
 * P SLP_REQ, Q SENS_REQ, D SDD_REQ, ? anything else. Field events fail.
 */
static void expect_frames(const char *want)
{
	char got[24];
	size_t n = 0;

	for (uint32_t i = xmark; i < test_air_count() && n + 1 < sizeof(got); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);
		char c = '?';

		zassert_equal(ev.kind, ST25R3916_EMUL_AIR_FRAME, "event %u: the field changed", i);
		switch (test_cmd_of(&ev)) {
		case TEST_CMD_SENS_REQ:
			c = 'Q';
			break;
		case TEST_CMD_ALL_REQ:
			c = 'A';
			break;
		case TEST_CMD_SDD_REQ:
			c = 'D';
			break;
		case TEST_CMD_SEL_REQ:
			c = 'L';
			break;
		case TEST_CMD_SLP_REQ:
			c = 'P';
			break;
		default:
			if (ev.len == sizeof(cmd_read) && ev.bytes[0] == NFCS_DIG_T2T_READ) {
				c = 'R';
			} else if (ev.len == sizeof(cmd_write) &&
				   ev.bytes[0] == NFCS_DIG_T2T_WRITE) {
				c = 'W';
			} else if (ev.len == sizeof(cmd_ss1) &&
				   ev.bytes[0] == NFCS_DIG_T2T_SECTOR_SELECT) {
				c = 'S';
			} else if (ev.len == 4) {
				c = '2';
			}
			break;
		}
		got[n++] = c;
	}
	got[n] = '\0';
	zassert_str_equal(got, want, "frames %s, expected %s", got, want);
}

/* What the card's Type 2 hook answers, call by call. */
enum plan {
	/* The command's own answer: READ data from the card's memory, else ACK. */
	PLAN_OWN,
	/* NACK 0h. */
	PLAN_NACK,
	/* No answer. */
	PLAN_NONE,
	/* ACK, whatever the command. */
	PLAN_ACK,
	/* 15 whole bytes, with CRC_A. */
	PLAN_LEN15,
	/* 16 whole bytes, with CRC_A, whatever the command. */
	PLAN_LEN16,
	/* One whole byte Ah, with CRC_A: the value of ACK, but not its 4-bit frame. */
	PLAN_BYTE_ACK,
	/* NACK 0h, and abort() while the frame is on air. */
	PLAN_NACK_ABORT,
};

static enum plan plan[8];
static size_t plan_len;
static size_t plan_at;

static uint16_t plan_hook(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans)
{
	enum plan p = plan_at < plan_len ? plan[plan_at] : PLAN_OWN;

	ARG_UNUSED(ctx);
	plan_at++;
	switch (p) {
	case PLAN_NACK:
		ans[0] = DOC_NACK;
		return 4;
	case PLAN_NONE:
		return 0;
	case PLAN_ACK:
		ans[0] = DOC_ACK;
		return 4;
	case PLAN_LEN15:
	case PLAN_LEN16:
		memset(ans, 0x3C, 16);
		return p == PLAN_LEN15 ? 15 * 8 : 16 * 8;
	case PLAN_BYTE_ACK:
		ans[0] = DOC_ACK;
		return 8;
	case PLAN_NACK_ABORT:
		/* abort() may come from an interrupt, so also from inside the emulator. */
		BE_API->abort(&test_be);
		ans[0] = DOC_NACK;
		return 4;
	default:
		break;
	}
	if (cmd[0] == NFCS_DIG_T2T_READ && len == 2) {
		memcpy(ans, &test_memory[0][cmd[1] * 4U], 16);
		return 16 * 8;
	}
	ans[0] = DOC_ACK;

	return 4;
}

/* Answer the next Type 2 commands of card 0 by the plan @p p of @p n steps. */
static void set_plan(const enum plan *p, size_t n)
{
	memcpy(plan, p, n * sizeof(p[0]));
	plan_len = n;
	plan_at = 0;
	test_cfgs[0].t2t_fn = plan_hook;
}

#define PLAN(...)                                                                                  \
	set_plan((const enum plan[]){__VA_ARGS__}, ARRAY_SIZE(((const enum plan[]){__VA_ARGS__})))

/* The card's own memory answers again (no hook). */
static void no_plan(void)
{
	test_cfgs[0].t2t_fn = NULL;
}

/* The header's n_T2T,RETRY,ERROR lies in the range of Digital 2.3 Table 113. */
DTEST(digital_t2t_errors, test_retry_count_in_range)
{
	zassert_true(NFCS_DIG_T2T_RETRY_ERROR >= DOC_RETRY_MIN &&
			     NFCS_DIG_T2T_RETRY_ERROR <= DOC_RETRY_MAX,
		     "n_T2T,RETRY,ERROR %u", NFCS_DIG_T2T_RETRY_ERROR);
}

/*
 * Req 12.6.1.1: k damaged answers in a row (a wrong CRC_A, a parity error,
 * an answer cut inside a byte; for WRITE, whose ACK has neither CRC_A nor
 * parity, a 4-bit answer cut to 3 bits), k from 1 to 3. The command goes out
 * 1 + min(k, n) times, n = NFCS_DIG_T2T_RETRY_ERROR, the same bytes and the
 * same wait each time, and nothing else; the exchange gives the answer when
 * k <= n, -EBADMSG (the Unrecoverable Transmission Exception) when k > n. No
 * re-activation follows.
 */
DTEST(digital_t2t_errors, test_retry_after_damage)
{
	static const struct {
		const uint8_t *cmd;
		size_t len;
		char letter;
		struct nfca_card_fault f;
	} cases[] = {
		{cmd_read, sizeof(cmd_read), 'R', {.flags = NFCA_CARD_FAULT_CRC}},
		{cmd_read, sizeof(cmd_read), 'R', {.flags = NFCA_CARD_FAULT_PARITY}},
		{cmd_read, sizeof(cmd_read), 'R', {.flags = NFCA_CARD_FAULT_CUT, .cut_slots = 20}},
		{cmd_write, sizeof(cmd_write), 'W', {.flags = NFCA_CARD_FAULT_CUT, .cut_slots = 3}},
	};

	activate(true);
	for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
		for (uint8_t k = 1; k <= 3; k++) {
			struct nfca_card_fault f = cases[c].f;
			uint32_t sent = 1 + MIN(k, NFCS_DIG_T2T_RETRY_ERROR);
			char want[8] = {0};
			uint8_t rx[16];
			struct nfcs_xfer x;
			int ret;

			f.on = NFCA_CARD_ON_T2T;
			f.repeat = k - 1;
			test_card_fault(0, &f);
			memset(want, cases[c].letter, sent);
			ret = xchg(cases[c].cmd, cases[c].len, rx, sizeof(rx), &x);
			expect_frames(want);
			for (uint32_t i = 1; i < sent; i++) {
				zassert_mem_equal(test_air(xmark + i).bytes, cases[c].cmd,
						  cases[c].len);
				zassert_equal(test_air(xmark + i).nrt_fc, test_air(xmark).nrt_fc);
			}
			if (k <= NFCS_DIG_T2T_RETRY_ERROR) {
				zassert_ok(ret, "case %u, %u damaged: %d", c, k, ret);
				if (cases[c].letter == 'R') {
					zassert_equal(x.rx_len, 16);
					zassert_mem_equal(rx, &test_memory[0][4], 16);
				} else {
					zassert_equal(rx[0], DOC_ACK);
					zassert_mem_equal(&test_memory[0][20], &cmd_write[2], 4);
				}
			} else {
				zassert_equal(ret, -EBADMSG, "case %u, %u damaged: %d", c, k, ret);
			}
			/* Drop what is left of the fault. */
			test_card_fault(0, &(struct nfca_card_fault){0});
		}
	}
	test_check_timing(0);
}

/*
 * Req 12.6.1.1 names READ and WRITE only: a damaged answer to SECTOR SELECT
 * packet 1 (its ACK cut to 3 bits) and to a proprietary command (a wrong
 * CRC_A) is -EBADMSG after one frame.
 */
DTEST(digital_t2t_errors, test_no_retry_for_other_commands)
{
	static const uint8_t prop[] = {0x60};
	uint8_t answer[3] = {0x42};
	uint8_t rx[16];
	const struct st25r3916_emul_answer bad = {
		.delay_fc = DOC_FDT_LISTEN_1, .data = answer, .len = 3};

	activate(true);
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
						     .on = NFCA_CARD_ON_T2T,
						     .cut_slots = 3});
	zassert_equal(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL), -EBADMSG);
	expect_frames("S");
	/* 42h and a CRC_A of 0000h, which is not its CRC_A. */
	zassert_ok(st25r3916_emul_answer_push(test_emul, &bad));
	zassert_equal(xchg(prop, sizeof(prop), rx, sizeof(rx), NULL), -EBADMSG);
	expect_frames("?");
}

/*
 * Req 12.6.1.2, no SECTOR SELECT before, the second attempt succeeds: after
 * a NACK or no answer to READ and WRITE the card falls back to IDLE, the
 * backend sends ALL_REQ, SEL_REQ CL1 and CL2, and the command again, which
 * is answered: the exchange gives that answer. The target stays active and
 * the card is in ACTIVE_A; the next READ needs no recovery. Catches a resend
 * that is missing, or one made only after a SECTOR SELECT.
 */
DTEST(digital_t2t_errors, test_recovery_succeeds)
{
	static const struct {
		const uint8_t *cmd;
		size_t len;
		const char *frames;
	} cmds[] = {
		{cmd_read, sizeof(cmd_read), "RALLR"},
		{cmd_write, sizeof(cmd_write), "WALLW"},
	};
	static const enum plan first[] = {PLAN_NACK, PLAN_NONE};
	uint8_t rx_last[16];

	activate(true);
	for (size_t f = 0; f < ARRAY_SIZE(first); f++) {
		for (size_t c = 0; c < ARRAY_SIZE(cmds); c++) {
			uint8_t rx[16];
			struct nfcs_xfer x;
			int ret;

			PLAN(first[f], PLAN_OWN);
			ret = xchg(cmds[c].cmd, cmds[c].len, rx, sizeof(rx), &x);
			zassert_ok(ret, "%s after %s: %d", cmds[c].frames,
				   first[f] == PLAN_NACK ? "NACK" : "silence", ret);
			expect_frames(cmds[c].frames);
			if (cmds[c].cmd == cmd_read) {
				zassert_equal(x.rx_len, 16);
				zassert_mem_equal(rx, &test_memory[0][4], 16);
			} else {
				zassert_equal(x.rx_last_bits, 4);
				zassert_equal(rx[0], DOC_ACK);
			}
			zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
			zassert_equal(BE_API->presence(&test_be), -EAGAIN);
		}
	}
	PLAN(PLAN_OWN);
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx_last, sizeof(rx_last), NULL));
	expect_frames("R");
	test_check_timing(0);
}

/*
 * The same after a silence made by the card model itself (no hook): READ
 * unanswered, then answered from the memory after the recovery.
 */
DTEST(digital_t2t_errors, test_recovery_after_silence)
{
	uint8_t rx[16];

	activate(true);
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						     .on = NFCA_CARD_ON_T2T});
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("RALLR");
	zassert_mem_equal(rx, &test_memory[0][4], 16);
}

/*
 * Req 12.6.1.2, the second attempt fails: its result is the exchange's, not
 * the first error, and there is one recovery only: NACK then NACK
 * (-EPROTO), silence then silence (-ETIMEDOUT), silence then NACK (-EPROTO),
 * NACK then silence (-ETIMEDOUT). The next exchange recovers on its own:
 * the card is in IDLE after the second failure, ignores the READ there, and
 * after the activation answers it.
 */
DTEST(digital_t2t_errors, test_recovery_second_attempt_fails)
{
	static const struct {
		enum plan p[2];
		int ret;
	} cases[] = {
		{{PLAN_NACK, PLAN_NACK}, -EPROTO},
		{{PLAN_NONE, PLAN_NONE}, -ETIMEDOUT},
		{{PLAN_NONE, PLAN_NACK}, -EPROTO},
		{{PLAN_NACK, PLAN_NONE}, -ETIMEDOUT},
	};
	uint8_t rx[16];

	activate(true);
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		int ret;

		set_plan(cases[i].p, 2);
		ret = xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL);
		zassert_equal(ret, cases[i].ret, "case %u: %d", i, ret);
		expect_frames("RALLR");
		zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE");

		PLAN(PLAN_OWN);
		zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL), "case %u", i);
		expect_frames("RALLR");
		zassert_mem_equal(rx, &test_memory[0][4], 16);
	}
	test_check_timing(0);
}

/*
 * The retry of Req 12.6.1.1 and the recovery of Req 12.6.1.2 together: a
 * damaged answer, a NACK to the retry, the recovery, and the READ answered:
 * READ, READ, ALL_REQ, SEL_REQ, SEL_REQ, READ. And the other way round: a
 * NACK, the recovery, a damaged answer to the READ sent again and its retry
 * answered: READ, ALL_REQ, SEL_REQ, SEL_REQ, READ, READ. Both give the data.
 */
DTEST(digital_t2t_errors, test_retry_and_recovery)
{
	uint8_t rx[16];

	if (NFCS_DIG_T2T_RETRY_ERROR != 1) {
		ztest_test_skip();
	}
	activate(true);
	PLAN(PLAN_OWN, PLAN_NACK, PLAN_OWN);
	test_card_fault(
		0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC, .on = NFCA_CARD_ON_T2T});
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("RRALLR");
	zassert_mem_equal(rx, &test_memory[0][4], 16);

	PLAN(PLAN_NACK, PLAN_OWN, PLAN_OWN);
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC,
						     .on = NFCA_CARD_ON_T2T,
						     .skip = 1});
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("RALLRR");
	zassert_mem_equal(rx, &test_memory[0][4], 16);
	test_check_timing(0);
}

/*
 * The recovery's activation fails on air: the first error is returned
 * (digital_backend.h, exchange(): "the tag may no longer be listening"),
 * the target stays active and deactivate() releases it.
 * - NACK, then the SEL_RES of CL1 damaged: -EPROTO, not -EBADMSG; frames
 *   READ, ALL_REQ, SEL_REQ.
 * - Silence, then no SEL_RES at CL2: -ETIMEDOUT; READ, ALL_REQ, SEL_REQ,
 *   SEL_REQ.
 * - NACK to a card that does not fall back: it stays in ACTIVE_A, takes the
 *   ALL_REQ as OTHER (Activity 2.3 Req 6.6.1.5) and does not answer:
 *   -EPROTO; READ, ALL_REQ.
 */
DTEST(digital_t2t_errors, test_recovery_activation_fails)
{
	static const struct {
		bool fall;
		enum plan first;
		struct nfca_card_fault f;
		int ret;
		const char *frames;
	} cases[] = {
		{true,
		 PLAN_NACK,
		 {.flags = NFCA_CARD_FAULT_CRC, .on = NFCA_CARD_ON_SEL_RES, .level = 1},
		 -EPROTO,
		 "RAL"},
		{true,
		 PLAN_NONE,
		 {.flags = NFCA_CARD_FAULT_SILENT, .on = NFCA_CARD_ON_SEL_RES, .level = 2},
		 -ETIMEDOUT,
		 "RALL"},
		{false, PLAN_NACK, {0}, -EPROTO, "RA"},
	};
	uint8_t rx[16];

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		int ret;

		st25r3916_emul_listeners_clear(test_emul);
		activate(cases[i].fall);
		PLAN(cases[i].first);
		test_card_fault(0, &cases[i].f);
		ret = xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL);
		zassert_equal(ret, cases[i].ret, "case %u: %d", i, ret);
		expect_frames(cases[i].frames);
		zassert_equal(BE_API->presence(&test_be), -EAGAIN, "case %u: not ACTIVE", i);
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
		test_stop();
		test_settle();
	}
}

/* The chip fails on the recovery's ALL_REQ: its -EIO is returned as it is. */
DTEST(digital_t2t_errors, test_recovery_chip_fails)
{
	uint8_t rx[16];

	activate(true);
	PLAN(PLAN_NACK);
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WUPA, 0, 1);
	zassert_equal(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL), -EIO);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN);
}

/*
 * SECTOR SELECT packet 2 (digital_backend.h, exchange()). Its silence within
 * the caller's timeout is the passive ACK (Digital 1.0 Req 9.8.3.3):
 * -ETIMEDOUT and nothing more, after which the card reads from sector 1.
 * Any answer to it is a Protocol Error (same Req): one Device Activation and
 * -EPROTO, nothing resent: the card's own NACK for the RFU sector FFh, and
 * through the hook an ACK, a whole frame and a NACK cut to 3 bits (damaged).
 * The card falls back (NOTE to Digital 2.3 Req 12.6.1.2), and the card model
 * resets its sector on the fall (t2t_sector_kept false): a READ after the
 * activation needs no recovery and reads sector 0. Catches a packet 2 answer that is resent,
 * recovered as a READ would be, or returned without the activation.
 */
DTEST(digital_t2t_errors, test_sector_select_packets)
{
	static const struct {
		enum plan p2;
		struct nfca_card_fault f;
	} hooked[] = {
		{PLAN_ACK, {0}},
		{PLAN_LEN16, {0}},
		{PLAN_NACK,
		 {.flags = NFCA_CARD_FAULT_CUT, .on = NFCA_CARD_ON_T2T, .skip = 1, .cut_slots = 3}},
	};
	uint8_t rx[16];

	activate(true);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	expect_frames("S");
	zassert_equal(xchg_t(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), K_MSEC(2), NULL),
		      -ETIMEDOUT);
	expect_frames("2");
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("R");
	zassert_mem_equal(rx, &test_memory[0][1024 + 4], 16, "not sector 1");

	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	zassert_equal(xchg(p2_rfu, sizeof(p2_rfu), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("2ALL");
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("R");
	zassert_mem_equal(rx, &test_memory[0][4], 16, "not sector 0");

	for (size_t i = 0; i < ARRAY_SIZE(hooked); i++) {
		set_plan((const enum plan[]){PLAN_OWN, hooked[i].p2}, 2);
		test_card_fault(0, &hooked[i].f);
		zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL), "case %u", i);
		zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EPROTO,
			      "case %u", i);
		expect_frames("2ALL");
		zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE, "case %u", i);
		test_card_fault(0, &(struct nfca_card_fault){0});
	}
	test_check_timing(0);
}

/*
 * Packet 2 is recognised only as a 4-byte command in the exchange right
 * after a packet 1 that got an ACK (digital_backend.h, exchange()). A 4-byte
 * command with no packet 1 before it, after a packet 1 that got a NACK and
 * was recovered, and after a READ that followed an acknowledged packet 1, is
 * any other command: its NACK is -EPROTO with no recovery and nothing more
 * on air. Catches a backend that takes every 4-byte command for packet 2.
 */
DTEST(digital_t2t_errors, test_packet2_only_after_acked_packet1)
{
	uint8_t rx[16];

	activate(true);
	PLAN(PLAN_NACK);
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("2");

	PLAN(PLAN_NACK, PLAN_NACK);
	zassert_equal(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("SALL");
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("2");

	PLAN(PLAN_OWN, PLAN_OWN, PLAN_NACK);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("2");
}

/*
 * SECTOR SELECT packet 1 refused (a card of 1 KiB answers NACK, T2TOP 1.1
 * RQ_T2T_CSE_015) or unanswered: one Device Activation and the first error,
 * -EPROTO or -ETIMEDOUT, and packet 1 is not sent again (digital_backend.h:
 * the caller repeats the sequence). Packet 1 set the flag, and the
 * recovery's activation, which succeeded, cleared it: a WRITE refused next
 * is resent after its recovery. Catches packet 1 resent as READ and WRITE
 * are, and a flag that a successful recovery leaves set.
 */
DTEST(digital_t2t_errors, test_sector_select_packet1_errors)
{
	uint8_t rx[16];

	activate(true);
	test_cfgs[0].memory_size = 1024;
	zassert_equal(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("SALL");
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);

	PLAN(PLAN_NONE);
	zassert_equal(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL), -ETIMEDOUT);
	expect_frames("SALL");

	PLAN(PLAN_NACK, PLAN_OWN);
	zassert_ok(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL));
	expect_frames("WALLW");
	test_check_timing(0);
}

/* Select sector @p p2 (packet 1, then packet 2 with its passive ACK in 2 ms), as a caller would. */
static void select_sector(const uint8_t *p2)
{
	uint8_t rx[16];

	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	expect_frames("S");
	zassert_equal(xchg_t(p2, 4, rx, sizeof(rx), K_MSEC(2), NULL), -ETIMEDOUT);
	expect_frames("2");
}

/*
 * The selection the backend makes before a resend, from air event @p at:
 * packet 1 C2h FFh and packet 2 SecNo 00h 00h 00h (T2TOP 1.1 Table 5),
 * packet 1 waited for as the caller's packet 1 (FDT_T2T,SL,MAX + Delta
 * T_POLL less the margin, Digital 1.0 Req 9.9.1.3, Table 118), packet 2's
 * answer looked for during at least NFCS_DIG_T2T_SEL2_WAIT_FC, the same
 * 20 ms (digital_t2t.h, CHOSEN: longer than PAT_T2T,SL,MAX, 1 ms), given as
 * a timeout rounded up to whole system ticks and measured up to one tick
 * above it: at most one tick more than those whole ticks (at a 100 Hz tick
 * 20 to 30 ms).
 */
static void expect_reselect(uint32_t at, uint8_t secno)
{
	uint32_t w_sl = TEST_T2T_WAIT_FC(DOC_T2T_SL_FC);
	/* One system tick past the whole ticks of the window, in fc (13.56 MHz). */
	uint64_t w_max = DIV_ROUND_UP((uint64_t)(TEST_FC_TICKS_CEIL(w_sl) + 1U) * 13560000U,
				      CONFIG_SYS_CLOCK_TICKS_PER_SEC);
	struct st25r3916_emul_air_event p1 = test_air(at);
	struct st25r3916_emul_air_event p2 = test_air(at + 1);

	zassert_equal(p1.len, sizeof(cmd_ss1));
	zassert_mem_equal(p1.bytes, cmd_ss1, sizeof(cmd_ss1));
	zassert_equal(p1.nrt_fc, test_chip_nrt(w_sl), "packet 1 wait %u", p1.nrt_fc);
	zassert_equal(p2.len, 4);
	zassert_mem_equal(p2.bytes, ((uint8_t[]){secno, 0x00, 0x00, 0x00}), 4);
	zassert_equal(NFCS_DIG_T2T_SEL2_WAIT_FC, w_sl);
	zassert_true(p2.nrt_fc >= test_chip_nrt(w_sl), "packet 2 window %u", p2.nrt_fc);
	zassert_true(p2.nrt_fc <= test_chip_nrt(w_max), "packet 2 window %u", p2.nrt_fc);
}

/*
 * Card 0 activated as activate(true) does, keeping its sector through a fall
 * and the activation after it when @p kept (nfca_card_config, t2t_sector_kept,
 * the reading of T2TOP 1.1 Appendix D in which a fall to IDLE is no protocol
 * infringement), else in sector 0 after the fall (RQ_T2T_CSE_017).
 */
static void activate_reading(bool kept)
{
	st25r3916_emul_listeners_clear(test_emul);
	activate(true);
	test_cfgs[0].t2t_sector_kept = kept;
}

/*
 * After an acknowledged SECTOR SELECT of sector 1, a READ or WRITE that gets
 * no answer is recovered (one Device Activation), the backend selects sector
 * 1 again, and sends the command once more there (digital_backend.h,
 * exchange()): WRITE, ALL_REQ, SEL_REQ, SEL_REQ, packet 1, packet 2, WRITE.
 * The card falls back to IDLE (NOTE to Digital 2.3 Req 12.6.1.2) and, under
 * the first reading, to sector 0 (T2TOP 1.1 RQ_T2T_CSE_017), so without the
 * selection the resend would land in sector 0; under the second it keeps
 * sector 1 (activate_reading()). Under both the WRITE lands in sector 1
 * block 5 and sector 0 is untouched; the READ is answered from sector 1; a
 * READ refused there again is returned with its NACK. The record of the
 * sector is 1 again after the selection, with the flag set. Catches a resend
 * without the selection, a selection of the wrong sector and no resend.
 */
static void resend_after_reselect(bool kept)
{
	static uint8_t before[TEST_MEMORY_SIZE];
	static const uint8_t read20[] = {NFCS_DIG_T2T_READ, 20};
	const struct nfca_card_fault silent = {.flags = NFCA_CARD_FAULT_SILENT,
					       .on = NFCA_CARD_ON_T2T};
	uint8_t rx[16];

	activate_reading(kept);
	memcpy(before, test_memory[0], sizeof(before));
	zassert_equal(test_data()->t2t_sector, 0, "not 0 after the activation");
	select_sector(p2_sector1);
	zassert_equal(test_data()->t2t_sector, 1);

	test_card_fault(0, &silent);
	zassert_ok(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL));
	expect_frames("WALLS2W");
	expect_reselect(xmark + 4, 1);
	zassert_equal(rx[0], DOC_ACK);
	zassert_mem_equal(&test_memory[0][1024 + 20], &cmd_write[2], 4, "not written in sector 1");
	zassert_mem_equal(test_memory[0], before, 1024, "sector 0 written");
	zassert_true(test_data()->t2t_ss_started);
	zassert_equal(test_data()->t2t_sector, 1);

	test_card_fault(0, &silent);
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("RALLS2R");
	expect_reselect(xmark + 4, 1);
	zassert_mem_equal(rx, &test_memory[0][1024 + 4], 16, "not sector 1");

	/* Block 20 lies past a memory of 1 KiB and 64 bytes in sector 1: NACK, twice. */
	test_cfgs[0].memory_size = 1024 + 64;
	zassert_equal(xchg(read20, sizeof(read20), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("RALLS2R");
	test_check_timing(0);
}

DTEST(digital_t2t_errors, test_resend_after_reselect)
{
	for (int kept = 0; kept < 2; kept++) {
		resend_after_reselect(kept != 0);
		test_stop();
		test_settle();
	}
}

/*
 * The selection before the resend is made for sector 0 too (digital_backend.h,
 * exchange(), CHOSEN): packet 2 for sector 0 acknowledged, a WRITE NACKed
 * once: WRITE, ALL_REQ, SEL_REQ, SEL_REQ, packet 1, packet 2 (SecNo 00h),
 * WRITE. Then with the card's own memory under both readings of
 * activate_reading(): sector 1 selected, then sector 0, a WRITE unanswered:
 * the same frames, and the resend lands in sector 0 block 5, sector 1
 * untouched. Catches a selection left out for sector 0, and a resend of a
 * command meant for sector 0 into another sector.
 */
DTEST(digital_t2t_errors, test_reselect_sector_0)
{
	static uint8_t before[TEST_MEMORY_SIZE];
	uint8_t rx[16];

	activate(true);
	PLAN(PLAN_OWN, PLAN_NONE, PLAN_NACK, PLAN_OWN, PLAN_NONE, PLAN_OWN);
	select_sector(p2_sector0);
	zassert_equal(test_data()->t2t_sector, 0);
	zassert_ok(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL));
	expect_frames("WALLS2W");
	expect_reselect(xmark + 4, 0);
	zassert_equal(rx[0], DOC_ACK);
	no_plan();
	test_check_timing(0);

	for (int kept = 0; kept < 2; kept++) {
		test_stop();
		test_settle();
		activate_reading(kept != 0);
		memcpy(before, test_memory[0], sizeof(before));
		select_sector(p2_sector1);
		select_sector(p2_sector0);
		zassert_equal(test_data()->t2t_sector, 0, "reading %d", kept);
		test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
							     .on = NFCA_CARD_ON_T2T});
		zassert_ok(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL), "reading %d",
			   kept);
		expect_frames("WALLS2W");
		expect_reselect(xmark + 4, 0);
		zassert_mem_equal(&test_memory[0][20], &cmd_write[2], 4,
				  "reading %d: not in sector 0", kept);
		zassert_mem_equal(&test_memory[0][1024], &before[1024], 1024,
				  "reading %d: sector 1 written", kept);
		test_check_timing(0);
	}
}

/*
 * A packet 1 went out and no packet 2 got its passive ACK since: the
 * backend does not know the sector (digital_backend.h, @c t2t_sector "not
 * known", NFCS_DIG_T2T_SECNO_RFU), so after a WRITE's NACK it recovers and
 * returns the first error, nothing resent and nothing selected: WRITE,
 * ALL_REQ, SEL_REQ, SEL_REQ (exchange(), "f set and s not known"). Packet 1
 * acknowledged by the card's own memory and then a READ in place of packet
 * 2, sent with NFCS_XFER_NO_RX: the card takes it as OTHER, no answer and
 * back to SLEEP_A from ACTIVE_A* (T2TOP 1.1 Appendix D, Requirements 3), so the WRITE next is not
 * answered either, -ETIMEDOUT; packet 1's ACK damaged (-EBADMSG); packet 2
 * sent with NFCS_XFER_NO_RX. The activation that succeeded clears the flag
 * and records sector 0. Catches a resend, or a selection, made without an
 * acknowledged packet 2.
 */
DTEST(digital_t2t_errors, test_no_resend_after_sector_select)
{
	uint8_t rx[16];

	activate(true);
	for (int c = 0; c < 3; c++) {
		switch (c) {
		case 0:
			no_plan();
			zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
			/* Woken from SLEEP_A by the poll's ALL_REQ: in ACTIVE_A*. */
			zassert_true(nfca_card_starred(&test_cards[0]));
			zassert_ok(xchg_f(cmd_read, sizeof(cmd_read), NULL, 0, NFCS_XFER_NO_RX,
					  K_MSEC(100), NULL));
			expect_frames("R");
			/* OTHER from ACTIVE_A*: SLEEP_A (Activity 2.3 Req 6.6.1.5). */
			zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_SLEEP,
				      "the READ taken while packet 2 was due");
			break;
		case 1:
			PLAN(PLAN_OWN, PLAN_NACK);
			test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
								     .on = NFCA_CARD_ON_T2T,
								     .cut_slots = 3});
			zassert_equal(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL),
				      -EBADMSG);
			break;
		default:
			PLAN(PLAN_OWN, PLAN_NONE, PLAN_NACK);
			zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
			zassert_ok(xchg_f(p2_sector1, sizeof(p2_sector1), NULL, 0, NFCS_XFER_NO_RX,
					  K_MSEC(2), NULL));
			break;
		}
		zassert_equal(test_data()->t2t_sector, DOC_SECNO_RFU, "case %d: sector known", c);
		zassert_equal(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL),
			      c == 0 ? -ETIMEDOUT : -EPROTO, "case %d", c);
		expect_frames("WALL");
		zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE, "case %d", c);
		zassert_false(test_data()->t2t_ss_started, "case %d", c);
		zassert_equal(test_data()->t2t_sector, 0, "case %d", c);
		test_card_fault(0, &(struct nfca_card_fault){0});
	}
	no_plan();
	test_check_timing(0);
}

/*
 * The selection before the resend fails: no resend, no further recovery,
 * the first error returned, and the sector not known (digital_backend.h,
 * exchange()). Its packet 1 NACKed: WRITE, ALL_REQ, SEL_REQ, SEL_REQ,
 * packet 1. Its packet 2 answered by a NACK 5 ms late: after PAT_T2T,SL,MAX
 * of 1 ms (Digital 1.0 Req 9.8.3.3 and Table 118), inside the 20 ms window
 * of NFCS_DIG_T2T_SEL2_WAIT_FC, so a refusal by the stated departure:
 * WRITE, ALL_REQ, SEL_REQ, SEL_REQ, packet 1, packet 2. A WRITE after either,
 * unanswered by the card that fell back, is not resent. Catches a resend after a failed selection,
 * a window as short as PAT, and a sector still taken as known.
 */
DTEST(digital_t2t_errors, test_no_resend_after_failed_reselect)
{
	/* 5 ms in carrier periods, fc = 13.56 MHz (Digital 2.3 section 3.1). */
	const uint32_t late_fc = 5U * 13560U;
	uint8_t rx[16];

	activate(true);
	for (int c = 0; c < 2; c++) {
		if (c == 0) {
			PLAN(PLAN_OWN, PLAN_NONE, PLAN_NONE, PLAN_NACK);
		} else {
			PLAN(PLAN_OWN, PLAN_NONE, PLAN_NONE, PLAN_OWN, PLAN_NACK);
		}
		select_sector(p2_sector1);
		if (c == 1) {
			/* The next answers: the selection's ACK, then packet 2's NACK, late. */
			test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_LATE,
								     .on = NFCA_CARD_ON_T2T,
								     .skip = 1,
								     .late_fc = late_fc});
		}
		zassert_equal(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL), -ETIMEDOUT,
			      "case %d", c);
		expect_frames(c == 0 ? "WALLS" : "WALLS2");
		if (c == 1) {
			expect_reselect(xmark + 4, 1);
		}
		zassert_equal(test_data()->t2t_sector, DOC_SECNO_RFU, "case %d", c);
		/* The card fell back on the refusal: silent, recovered, nothing resent. */
		zassert_equal(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL), -ETIMEDOUT,
			      "case %d", c);
		expect_frames("WALL");
		test_card_fault(0, &(struct nfca_card_fault){0});
	}
	no_plan();
}

/*
 * An activation that succeeds clears the flag and records sector 0
 * (digital_backend.h, exchange()), the recovery of an answered packet 2
 * included. Packet 1 acknowledged, packet 2 NACKed: -EPROTO after ALL_REQ,
 * SEL_REQ, SEL_REQ; then a WRITE NACKed once is resent with no selection:
 * WRITE, ALL_REQ, SEL_REQ, SEL_REQ, WRITE. Catches a flag or a sector that
 * the activation leaves as it was.
 */
DTEST(digital_t2t_errors, test_sector_flag_cleared_by_activation)
{
	uint8_t rx[16];

	activate(true);
	PLAN(PLAN_OWN, PLAN_NACK);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	zassert_true(test_data()->t2t_ss_started);
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("2ALL");
	zassert_false(test_data()->t2t_ss_started);
	zassert_equal(test_data()->t2t_sector, 0);

	PLAN(PLAN_NACK, PLAN_OWN);
	zassert_ok(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL));
	expect_frames("WALLW");
	no_plan();
}

/*
 * Every SECTOR SELECT packet 1 that goes out sets the flag, whatever comes back (digital_backend.h,
 * exchange()). In each case the card took packet 1 and waits for packet 2 (T2TOP 1.1 section 5.3):
 * - its ACK damaged on air (cut to 3 bits): -EBADMSG, no recovery;
 * - its ACK too late for a wait the caller cut (a card silent on air that
 *   took the command and does not fall back): -ETIMEDOUT, no recovery;
 * - packet 1 sent with NFCS_XFER_NO_RX: 0.
 * The backend does not take the next 4-byte frame for packet 2 (it returns
 * its silence as it is, with no recovery), but the card does and moves to
 * sector 1. A WRITE to block 20 there gets a NACK: one Device Activation,
 * -EPROTO, nothing resent, and sector 0, where the resend would land and
 * succeed, untouched. The cut case is left out when no relative timeout of
 * whole ticks is surely below the wait (100 Hz). Catches a flag set only by
 * an ACK.
 */
DTEST(digital_t2t_errors, test_sector_select_unclean_packet1)
{
	static uint8_t before[TEST_MEMORY_SIZE];
	uint32_t w_sl = TEST_T2T_WAIT_FC(DOC_T2T_SL_FC);
	uint32_t n_sl = TEST_FC_TICKS_CEIL(w_sl);
	uint8_t rx[16];

	activate(true);
	test_cfgs[0].memory_size = 1024 + 64;
	memcpy(before, test_memory[0], sizeof(before));
	for (int c = 0; c < 3; c++) {
		switch (c) {
		case 0:
			test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
								     .on = NFCA_CARD_ON_T2T,
								     .cut_slots = 3});
			zassert_equal(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL),
				      -EBADMSG);
			break;
		case 1:
			if (n_sl < 3) {
				TC_PRINT("no cut wait of a whole tick for packet 1\n");
				continue;
			}
			test_cfgs[0].t2t_error_idle = false;
			test_card_fault(0,
					&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
								  .on = NFCA_CARD_ON_T2T});
			zassert_equal(xchg_t(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx),
					     K_TICKS(n_sl - 2), NULL),
				      -ETIMEDOUT);
			zassert_true(test_air(xmark).nrt_fc < test_chip_nrt(w_sl),
				     "the wait was not cut");
			test_cfgs[0].t2t_error_idle = true;
			break;
		default:
			zassert_ok(xchg_f(cmd_ss1, sizeof(cmd_ss1), NULL, 0, NFCS_XFER_NO_RX,
					  K_MSEC(100), NULL));
			break;
		}
		expect_frames("S");
		zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE, "case %d", c);
		zassert_equal(
			xchg_t(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), K_MSEC(2), NULL),
			-ETIMEDOUT, "case %d", c);
		expect_frames("2");
		zassert_equal(xchg(write20, sizeof(write20), rx, sizeof(rx), NULL), -EPROTO,
			      "case %d", c);
		expect_frames("WALL");
		zassert_mem_equal(test_memory[0], before, sizeof(before), "case %d: memory written",
				  c);
		zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE, "case %d", c);
	}
	test_check_timing(0);
}

/*
 * A recovery whose activation fails changes neither the flag nor the record
 * of the sector (digital_backend.h, @c t2t_sector: "Changed by nothing
 * else"). Packet 1 acknowledged, packet 2 for sector 1, then a WRITE to block
 * 20, refused there (NACK, the memory is 1 KiB and 64 bytes): the card falls
 * back to IDLE, in sector 0 or in sector 1 by the reading (activate_reading());
 * the recovery's ALL_REQ gets no answer the chip hears, so the first error,
 * -EPROTO, after WRITE and ALL_REQ. The caller sends the WRITE again without
 * releasing the target: the card, left in READY_A* by the ALL_REQ it took,
 * takes the WRITE as OTHER and does not answer; this recovery's activation
 * succeeds, sector 1 is selected again, and the WRITE resent there is
 * refused again: -EPROTO, WRITE, ALL_REQ, SEL_REQ, SEL_REQ, packet 1, packet
 * 2, WRITE. Sector 0, where a resend without the selection would land and
 * succeed, is untouched. The card fell back on that refusal, to SLEEP_A,
 * so a WRITE to block 5 next is not answered, recovered, and lands in sector
 * 1 as well. Catches a record lost by a failed activation, and any resend
 * into sector 0.
 */
static void flag_kept_by_failed_activation(bool kept)
{
	static uint8_t before[TEST_MEMORY_SIZE];
	uint8_t rx[16];

	activate_reading(kept);
	test_cfgs[0].memory_size = 1024 + 64;
	memcpy(before, test_memory[0], sizeof(before));
	select_sector(p2_sector1);
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						     .on = NFCA_CARD_ON_SENS_RES});
	zassert_equal(xchg(write20, sizeof(write20), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("WA");
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "not ACTIVE");
	zassert_true(test_data()->t2t_ss_started);
	zassert_equal(test_data()->t2t_sector, 1);

	zassert_equal(xchg(write20, sizeof(write20), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("WALLS2W");
	expect_reselect(xmark + 4, 1);
	zassert_mem_equal(test_memory[0], before, sizeof(before), "the WRITE landed");

	test_cfgs[0].memory_size = TEST_MEMORY_SIZE;
	/* From ACTIVE_A*, woken by the recovery's ALL_REQ: the fall is to SLEEP_A. */
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_SLEEP, "no fall on the refusal");
	zassert_ok(xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL));
	expect_frames("WALLS2W");
	zassert_mem_equal(&test_memory[0][1024 + 20], &cmd_write[2], 4);
	zassert_mem_equal(&test_memory[0][20], &before[20], 4, "sector 0 block 5 written");
	test_check_timing(0);
}

DTEST(digital_t2t_errors, test_sector_flag_kept_by_failed_activation)
{
	for (int kept = 0; kept < 2; kept++) {
		flag_kept_by_failed_activation(kept != 0);
		test_stop();
		test_settle();
	}
}

/*
 * The caller's timeout and the document's wait W (FDT_T2T,x,MAX + Delta
 * T_POLL less the margin) for READ, WRITE and SECTOR SELECT packet 1, the
 * card silent once. The exchange measures T, the time left of the timeout,
 * once, never below it and at most one tick above it, and reports the wait
 * as cut when T is shorter than W (digital_t2t.h step 1); the backend then
 * makes no recovery (digital_backend.h, exchange()). With n the least whole
 * ticks not below W: a relative timeout of n - 2 ticks (T at most n - 1
 * ticks) is cut: -ETIMEDOUT, the one frame, its wait below W, no recovery.
 * One of n ticks is not: the wait is W itself and its silence a Timeout
 * Error, recovered, and READ and WRITE are sent again and answered. The card
 * fell back on the cut wait's silence, so the READ that follows is recovered;
 * after a cut READ or WRITE it is sent again, after a cut SECTOR SELECT not,
 * since packet 1 set the flag whatever came back: -ETIMEDOUT. n - 2 is left
 * out when it is below one tick (SECTOR SELECT at 100 Hz). Catches a
 * recovery after a cut wait, none after a full one, and a cut packet 1 that
 * leaves the flag clear.
 */
DTEST(digital_t2t_errors, test_caller_timeout_edge)
{
	static const struct {
		const uint8_t *cmd;
		size_t len;
		uint32_t fdt;
		const char *cut;
		const char *after;
		int after_ret;
		const char *full;
		int full_ret;
	} cmds[] = {
		{cmd_read, sizeof(cmd_read), DOC_T2T_READ_FC, "R", "RALLR", 0, "RALLR", 0},
		{cmd_write, sizeof(cmd_write), DOC_T2T_WRITE_FC, "W", "RALLR", 0, "WALLW", 0},
		{cmd_ss1, sizeof(cmd_ss1), DOC_T2T_SL_FC, "S", "RALL", -ETIMEDOUT, "SALL",
		 -ETIMEDOUT},
	};
	const struct nfca_card_fault silent = {.flags = NFCA_CARD_FAULT_SILENT,
					       .on = NFCA_CARD_ON_T2T};
	uint8_t rx[16];

	activate(true);
	for (size_t c = 0; c < ARRAY_SIZE(cmds); c++) {
		uint32_t w = TEST_T2T_WAIT_FC(cmds[c].fdt);
		uint32_t n = TEST_FC_TICKS_CEIL(w);
		int ret;

		if (n >= 3) {
			test_card_fault(0, &silent);
			ret = xchg_t(cmds[c].cmd, cmds[c].len, rx, sizeof(rx), K_TICKS(n - 2),
				     NULL);
			zassert_equal(ret, -ETIMEDOUT, "case %u, %u ticks: %d", c, n - 2, ret);
			expect_frames(cmds[c].cut);
			zassert_true(test_air(xmark).nrt_fc < test_chip_nrt(w),
				     "case %u: the wait %u was not cut", c, test_air(xmark).nrt_fc);
			test_card_fault(0, &(struct nfca_card_fault){0});
			ret = xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL);
			zassert_equal(ret, cmds[c].after_ret, "case %u, the READ after: %d", c,
				      ret);
			expect_frames(cmds[c].after);
		} else {
			TC_PRINT("case %u: W is %u ticks, no cut wait of a whole tick\n", c, n);
		}

		test_card_fault(0, &silent);
		ret = xchg_t(cmds[c].cmd, cmds[c].len, rx, sizeof(rx), K_TICKS(n), NULL);
		zassert_equal(ret, cmds[c].full_ret, "case %u, %u ticks: %d", c, n, ret);
		expect_frames(cmds[c].full);
		zassert_equal(test_air(xmark).nrt_fc, test_chip_nrt(w), "case %u", c);
		test_card_fault(0, &(struct nfca_card_fault){0});
	}
}

/*
 * An absolute timeout whose deadline lies past the wait W of a READ
 * or WRITE by less than W (8 ms, at least one tick): when the exchange
 * chooses its wait, T is W or more, so the wait is made in full and the
 * card's silence is a Timeout Error, recovered, and the command is sent
 * again and answered, although by then less than W is left (digital_t2t.h
 * step 1, digital_backend.h exchange(), "Caller's timeout"). The resend's
 * wait, below W, shows that the deadline was that near. Skipped when a
 * system tick is longer than 1 ms: the chip layer's waits then end up to a
 * tick late, so no deadline of whole ticks is sure to leave less than W and
 * still room for the resend. Catches a decision made again after the wait,
 * from the time then left.
 */
DTEST(digital_t2t_errors, test_caller_timeout_absolute)
{
	static const struct {
		const uint8_t *cmd;
		size_t len;
		uint32_t fdt;
		const char *frames;
	} cmds[] = {
		{cmd_read, sizeof(cmd_read), DOC_T2T_READ_FC, "RALLR"},
		{cmd_write, sizeof(cmd_write), DOC_T2T_WRITE_FC, "WALLW"},
	};
	uint8_t rx[16];

	if (test_tick_us() > 1000) {
		ztest_test_skip();
	}
	activate(true);
	for (size_t c = 0; c < ARRAY_SIZE(cmds); c++) {
		uint32_t w = TEST_T2T_WAIT_FC(cmds[c].fdt);
		uint32_t slack = MAX(k_ms_to_ticks_ceil32(8), 1U);
		k_timeout_t deadline;
		int ret;

		zassert_true(slack < TEST_FC_TICKS_CEIL(w) - 1, "case %u: the slack is not below W",
			     c);
		test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
							     .on = NFCA_CARD_ON_T2T});
		deadline = K_TIMEOUT_ABS_TICKS(k_uptime_ticks() + TEST_FC_TICKS_CEIL(w) + slack);
		ret = xchg_t(cmds[c].cmd, cmds[c].len, rx, sizeof(rx), deadline, NULL);
		zassert_ok(ret, "case %u: %d", c, ret);
		expect_frames(cmds[c].frames);
		zassert_equal(test_air(xmark).nrt_fc, test_chip_nrt(w), "case %u: the wait was cut",
			      c);
		zassert_true(test_air(xmark + 4).nrt_fc < test_chip_nrt(w),
			     "case %u: W or more was left for the resend, the test proves nothing",
			     c);
		if (cmds[c].cmd == cmd_read) {
			zassert_mem_equal(rx, &test_memory[0][4], 16);
		} else {
			zassert_mem_equal(&test_memory[0][20], &cmd_write[2], 4);
		}
	}
	test_check_timing(0);
}

/* The caller's buffer of @p len bytes still holds the A5h it was filled with. */
static void expect_guard(const uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		zassert_equal(buf[i], 0xA5, "byte %u of the caller's buffer written", i);
	}
}

/*
 * A READ answered by an ACK, a NACK, by 15 bytes (the hook) or 17 bytes (the card's
 * own answer with one more byte): a Syntax Error, so a Protocol Error
 * (Digital 2.3 section 1.11; a READ is answered by 16 bytes or a NACK, T2TOP
 * 1.1 Table 3): the recovery and the READ again; its 16 bytes are the
 * exchange's result, or its -EPROTO when it is wrong again. On that -EPROTO
 * the caller's buffer, with room for every one of these answers, is left as
 * it was, every byte still A5h (expect_guard()). Catches an ACK or a wrong length taken as
 * data, such an answer left unrecovered, and a copy made before the check.
 */
DTEST(digital_t2t_errors, test_read_answer_errors)
{
	static const enum plan bad[] = {PLAN_ACK, PLAN_NACK, PLAN_LEN15};
	const struct nfca_card_fault extra = {
		.flags = NFCA_CARD_FAULT_EXTRA, .on = NFCA_CARD_ON_T2T, .extra_bytes = 1};
	struct nfca_card_fault extra2 = extra;
	uint8_t guard[20];
	uint8_t rx[16];

	activate(true);
	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		set_plan((const enum plan[]){bad[i], PLAN_OWN}, 2);
		zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL), "case %u", i);
		expect_frames("RALLR");
		zassert_mem_equal(rx, &test_memory[0][4], 16);
		set_plan((const enum plan[]){bad[i], bad[i]}, 2);
		memset(guard, 0xA5, sizeof(guard));
		zassert_equal(xchg(cmd_read, sizeof(cmd_read), guard, sizeof(guard), NULL), -EPROTO,
			      "case %u", i);
		expect_frames("RALLR");
		expect_guard(guard, sizeof(guard));
		/* The card fell back after the second bad answer; the next READ recovers it. */
		PLAN(PLAN_OWN);
		zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL), "case %u", i);
		expect_frames("RALLR");
	}
	no_plan();
	test_card_fault(0, &extra);
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("RALLR");
	zassert_mem_equal(rx, &test_memory[0][4], 16);
	extra2.repeat = 1;
	test_card_fault(0, &extra2);
	memset(guard, 0xA5, sizeof(guard));
	zassert_equal(xchg(cmd_read, sizeof(cmd_read), guard, sizeof(guard), NULL), -EPROTO);
	expect_frames("RALLR");
	expect_guard(guard, sizeof(guard));
}

/*
 * An answer longer than the caller's buffer: -EMSGSIZE and no recovery, the
 * tag broke no rule (digital_t2t.h step 3, digital_backend.h exchange()).
 * The card is still active and the next READ needs no recovery. Catches an
 * -EMSGSIZE taken for a Protocol Error.
 */
DTEST(digital_t2t_errors, test_answer_longer_than_buffer)
{
	uint8_t rx[16];

	activate(true);
	zassert_equal(xchg(cmd_read, sizeof(cmd_read), rx, 8, NULL), -EMSGSIZE);
	expect_frames("R");
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("R");
}

/*
 * A card activated from SLEEP_A, in ACTIVE_A*, falls back to SLEEP_A after
 * an error (NOTE to Digital 2.3 Req 12.6.1.2), which Activity 2.3 Req
 * 9.4.4.1 covers: ALL_REQ wakes it (Req 6.7.1.1), one SEL_REQ selects it,
 * and the READ is answered.
 */
DTEST(digital_t2t_errors, test_recovery_from_active_star)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;
	uint8_t rx[16];

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_cfgs[0].t2t_error_idle = true;
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	zassert_true(nfca_card_starred(&test_cards[0]));
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						     .on = NFCA_CARD_ON_T2T});
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("RALR");
	zassert_mem_equal(rx, &test_memory[0][4], 16);
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
	zassert_true(nfca_card_starred(&test_cards[0]), "not woken from SLEEP_A");
}

/*
 * Packet 2 is expected only after an ACK to
 * packet 1 (digital_backend.h, exchange()), and an ACK is a T2T Short Frame
 * of 4 data bits (Digital 2.3 Reqs 12.3.1.1 and 12.4.1.1; digital_t2t.h,
 * NFCS_DIG_T2T_ACK_NACK_BITS). Packet 1 answered by one whole byte Ah with
 * CRC_A, and by 16 whole bytes: 0 (the answer to packet 1 has no length
 * check, digital_t2t.h), the byte or bytes copied, rx_last_bits 0. Neither is
 * an ACK, so the 4-byte command that follows is any other command: its NACK
 * is -EPROTO with no recovery, one frame on air. The card does not fall back
 * (the hook answers), so a recovery would show as an ALL_REQ. Catches any
 * answer to packet 1 taken as its ACK, and a whole byte Ah taken as one.
 */
DTEST(digital_t2t_errors, test_packet1_ack_is_4_bits)
{
	static const enum plan answers[] = {PLAN_BYTE_ACK, PLAN_LEN16};
	uint8_t rx[16];

	activate(false);
	for (size_t i = 0; i < ARRAY_SIZE(answers); i++) {
		struct nfcs_xfer x;

		set_plan((const enum plan[]){answers[i], PLAN_NACK}, 2);
		zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), &x), "case %u", i);
		expect_frames("S");
		zassert_equal(x.rx_len, answers[i] == PLAN_BYTE_ACK ? 1 : 16, "case %u", i);
		zassert_equal(x.rx_last_bits, 0, "case %u", i);
		zassert_equal(rx[0], answers[i] == PLAN_BYTE_ACK ? DOC_ACK : 0x3C, "case %u", i);
		zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EPROTO,
			      "case %u", i);
		expect_frames("2");
	}
	test_check_timing(0);
}

/*
 * Only an -ETIMEDOUT after a wait the caller's timeout
 * cut is spared the recovery (digital_backend.h, exchange(), "Caller's
 * timeout"); a NACK is a Protocol Error however long the wait was (Digital
 * 2.3 Req 12.6.1.2). READ and WRITE with a relative timeout of n - 2 ticks,
 * n the least whole ticks not below the document's wait W, so the wait is
 * cut, answered by NACK: Device Activation, and the command sent again,
 * READ, ALL_REQ, SEL_REQ, SEL_REQ, READ. The resend is answered; its result
 * is the exchange's: 0 with the data, unless at a tick longer than 1 ms the
 * caller's timeout ran out before it (then its own -ETIMEDOUT). SECTOR SELECT
 * packet 1 the same, its -EPROTO returned after the activation, when n - 2
 * is at least one tick. Catches a NACK under a cut wait left without
 * recovery.
 */
DTEST(digital_t2t_errors, test_nack_under_cut_wait_recovered)
{
	static const struct {
		const uint8_t *cmd;
		size_t len;
		uint32_t fdt;
		const char *frames;
	} cmds[] = {
		{cmd_read, sizeof(cmd_read), DOC_T2T_READ_FC, "RALLR"},
		{cmd_write, sizeof(cmd_write), DOC_T2T_WRITE_FC, "WALLW"},
		{cmd_ss1, sizeof(cmd_ss1), DOC_T2T_SL_FC, "SALL"},
	};
	uint8_t rx[16];

	activate(true);
	for (size_t c = 0; c < ARRAY_SIZE(cmds); c++) {
		uint32_t w = TEST_T2T_WAIT_FC(cmds[c].fdt);
		uint32_t n = TEST_FC_TICKS_CEIL(w);
		int ret;

		if (n < 3) {
			TC_PRINT("case %u: W is %u ticks, no cut wait of a whole tick\n", c, n);
			continue;
		}
		PLAN(PLAN_NACK, PLAN_OWN);
		ret = xchg_t(cmds[c].cmd, cmds[c].len, rx, sizeof(rx), K_TICKS(n - 2), NULL);
		expect_frames(cmds[c].frames);
		zassert_true(test_air(xmark).nrt_fc < test_chip_nrt(w),
			     "case %u: the wait %u was not cut", c, test_air(xmark).nrt_fc);
		if (cmds[c].cmd == cmd_ss1) {
			zassert_equal(ret, -EPROTO, "case %u: %d", c, ret);
		} else if (test_tick_us() <= 1000) {
			zassert_ok(ret, "case %u: %d", c, ret);
			if (cmds[c].cmd == cmd_read) {
				zassert_mem_equal(rx, &test_memory[0][4], 16);
			}
		} else {
			zassert_true(ret == 0 || ret == -ETIMEDOUT, "case %u: %d", c, ret);
		}
		zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE, "case %u", c);
	}
	no_plan();
}

/*
 * A recovery whose activation fails with -EIO returns it as it is and
 * changes neither the flag nor the record of the sector (digital_backend.h,
 * exchange()). Packet 1 acknowledged, packet 2 for sector 1, a WRITE to
 * block 20 refused there (NACK): the card falls back to IDLE and sector 0,
 * and the chip fails the recovery's ALL_REQ: -EIO. The WRITE again: the card
 * in IDLE does not answer, the recovery's activation succeeds, sector 1 is
 * selected again and the WRITE resent there is refused: -EPROTO, WRITE,
 * ALL_REQ, SEL_REQ, SEL_REQ, packet 1, packet 2, WRITE, sector 0 untouched.
 * Catches a record lost by an activation that ended with -EIO, and a resend
 * into sector 0.
 */
DTEST(digital_t2t_errors, test_sector_flag_kept_by_chip_error)
{
	static uint8_t before[TEST_MEMORY_SIZE];
	uint8_t rx[16];

	activate(true);
	test_cfgs[0].memory_size = 1024 + 64;
	memcpy(before, test_memory[0], sizeof(before));
	select_sector(p2_sector1);
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WUPA, 0, 1);
	zassert_equal(xchg(write20, sizeof(write20), rx, sizeof(rx), NULL), -EIO);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "not ACTIVE");
	zassert_true(test_data()->t2t_ss_started);
	zassert_equal(test_data()->t2t_sector, 1);

	zassert_equal(xchg(write20, sizeof(write20), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("WALLS2W");
	zassert_mem_equal(test_memory[0], before, sizeof(before), "the WRITE landed");
}

/*
 * abort() during a frame that is answered by a
 * NACK: the frame runs to its end (digital_backend.h, "Cancel"), the NACK
 * starts a recovery, and its activation stops before its first frame with
 * -ECANCELED, which the exchange returns as it is, not as a failure on air
 * (which would return the first error, -EPROTO). Nothing more goes on air.
 * For a READ (flag clear) and for SECTOR SELECT packet 1, which set the flag
 * before it was sent: the flag stays set, since only an activation that
 * succeeds clears it (digital_backend.h, t2t_ss_started; no op shows it
 * after a cancel, as only stop() follows). Catches a cancel in the recovery
 * taken as an air failure or answered with the first error, and a flag
 * cleared by a cancelled activation.
 */
DTEST(digital_t2t_errors, test_cancel_in_recovery)
{
	static const struct {
		const uint8_t *cmd;
		size_t len;
		const char *frames;
		bool flag;
	} cmds[] = {
		{cmd_read, sizeof(cmd_read), "R", false},
		{cmd_ss1, sizeof(cmd_ss1), "S", true},
	};
	uint8_t rx[16];

	for (size_t c = 0; c < ARRAY_SIZE(cmds); c++) {
		int ret;

		st25r3916_emul_listeners_clear(test_emul);
		activate(true);
		PLAN(PLAN_NACK_ABORT);
		ret = xchg(cmds[c].cmd, cmds[c].len, rx, sizeof(rx), NULL);
		zassert_equal(ret, -ECANCELED, "case %u: %d", c, ret);
		expect_frames(cmds[c].frames);
		zassert_equal(test_data()->t2t_ss_started, cmds[c].flag, "case %u: flag", c);
		test_stop();
		test_settle();
	}
}

/*
 * Every activation ends the wait for packet 2
 * (digital_backend.h, exchange()), also the one of a new poll: packet 1
 * acknowledged, the target released with DROP and found again. A 4-byte
 * command then is any other command: its NACK is -EPROTO, one frame, no
 * recovery. Catches an activation that keeps packet 2 expected.
 */
DTEST(digital_t2t_errors, test_activation_ends_packet2_wait)
{
	struct nfcs_backend_event evt;
	uint8_t rx[16];

	activate(true);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	expect_frames("S");
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	PLAN(PLAN_NACK);
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EPROTO);
	expect_frames("2");
	no_plan();
}

/*
 * Packet 2 with NFCS_XFER_NO_RX: no answer is looked
 * at and the result is returned as it is (digital_backend.h, exchange()),
 * which is 0 (digital_t2t.h step 3), with no recovery: one frame. For sector
 * 1 the card is silent and moves there, so a READ next is answered from
 * sector 1 with no recovery; for the RFU sector FFh it answers NACK, which is
 * not looked at either. Catches the answer to packet 2 judged although the
 * caller asked for none.
 */
DTEST(digital_t2t_errors, test_packet2_without_answer)
{
	uint8_t rx[16];

	activate(true);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	zassert_ok(
		xchg_f(p2_sector1, sizeof(p2_sector1), NULL, 0, NFCS_XFER_NO_RX, K_MSEC(2), NULL));
	expect_frames("2");
	zassert_ok(xchg(cmd_read, sizeof(cmd_read), rx, sizeof(rx), NULL));
	expect_frames("R");
	zassert_mem_equal(rx, &test_memory[0][1024 + 4], 16, "not sector 1");

	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	zassert_ok(xchg_f(p2_rfu, sizeof(p2_rfu), NULL, 0, NFCS_XFER_NO_RX, K_MSEC(100), NULL));
	expect_frames("2");
}

/*
 * -EIO. An answer to packet 2 starts a recovery
 * (digital_backend.h, exchange()), whose -EIO is returned as it is, as for
 * every recovery: the card's NACK for the RFU sector FFh, then the chip
 * fails the ALL_REQ. Not -EPROTO. Catches a chip error in the packet 2
 * recovery returned as the Protocol Error.
 */
DTEST(digital_t2t_errors, test_packet2_recovery_chip_error)
{
	uint8_t rx[16];

	activate(true);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WUPA, 0, 1);
	zassert_equal(xchg(p2_rfu, sizeof(p2_rfu), rx, sizeof(rx), NULL), -EIO);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "not ACTIVE");
}

/*
 * -ECANCELED. abort() while packet 2 is on air, the
 * card answering it (NACK): the frame runs to its end, the answer starts a
 * recovery, and its activation stops before its first frame: -ECANCELED,
 * not -EPROTO, and nothing more on air. Catches a cancel in the packet 2
 * recovery returned as the Protocol Error.
 */
DTEST(digital_t2t_errors, test_packet2_recovery_cancel)
{
	uint8_t rx[16];

	activate(true);
	PLAN(PLAN_OWN, PLAN_NACK_ABORT);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -ECANCELED);
	expect_frames("2");
	test_stop();
}

/* Which poll frame abort_listener() calls abort() at; .bits 0: none. */
static struct {
	uint16_t bits;
	uint8_t b0;
	uint8_t b1;
} abort_on;

/*
 * A listener that answers nothing and calls abort() while the frame
 * abort_on names is on air, as an interrupt may (digital_backend.h,
 * "Cancel"): the frame runs to its end, the next one is not sent.
 */
static bool abort_listener(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			   struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(answer);
	if (abort_on.bits != 0U && frame->bits == abort_on.bits && frame->data[0] == abort_on.b0 &&
	    frame->data[1] == abort_on.b1) {
		abort_on.bits = 0U;
		BE_API->abort(&test_be);
	}

	return false;
}

static void abort_listener_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

/*
 * The backend's own selection before a resend ends with -EIO or -ECANCELED:
 * the code is returned as it is, nothing is resent, and the record of the
 * sector is not known with the flag set (digital_backend.h, exchange(): a
 * selection that fails). Sector 1 selected, a WRITE unanswered, the
 * recovery's activation good, then:
 * - the chip fails the transmission of packet 1 (the fourth frame sent with
 *   CRC_A: WRITE, SEL_REQ CL1, SEL_REQ CL2, packet 1): -EIO, WRITE, ALL_REQ,
 *   SEL_REQ, SEL_REQ;
 * - the same for packet 2 (the fifth): -EIO, and packet 1 on air too;
 * - abort() during SEL_REQ CL2: packet 1 not sent, -ECANCELED;
 * - abort() during packet 1: packet 2 not sent, -ECANCELED.
 * No WRITE goes out after the selection, and sector 0 is as before. Catches a chip error or a
 * cancel in the selection answered with the first error or followed by a
 * resend, and a record of the sector left as known.
 */
DTEST(digital_t2t_errors, test_reselect_chip_error_and_cancel)
{
	static const struct {
		uint32_t fail_skip;
		uint16_t abort_bits;
		uint8_t abort_b0;
		uint8_t abort_b1;
		int ret;
		const char *frames;
	} cases[] = {
		{3, 0, 0, 0, -EIO, "WALL"},
		{4, 0, 0, 0, -EIO, "WALLS"},
		{0, 9 * 8, 0x95, 0x70, -ECANCELED, "WALL"},
		{0, 4 * 8, NFCS_DIG_T2T_SECTOR_SELECT, NFCS_DIG_T2T_SECTOR_SELECT_2, -ECANCELED,
		 "WALLS"},
	};
	const struct st25r3916_emul_listener l = {.field = abort_listener_field,
						  .frame = abort_listener};
	static uint8_t before[TEST_MEMORY_SIZE];
	uint8_t rx[16];

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		int ret;

		activate_reading(false);
		zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
		memcpy(before, test_memory[0], sizeof(before));
		select_sector(p2_sector1);
		test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
							     .on = NFCA_CARD_ON_T2T});
		if (cases[i].fail_skip != 0U) {
			st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC,
						cases[i].fail_skip, 1);
		} else {
			abort_on.bits = cases[i].abort_bits;
			abort_on.b0 = cases[i].abort_b0;
			abort_on.b1 = cases[i].abort_b1;
		}
		ret = xchg(cmd_write, sizeof(cmd_write), rx, sizeof(rx), NULL);
		zassert_equal(ret, cases[i].ret, "case %u: %d", i, ret);
		expect_frames(cases[i].frames);
		/* Sector 0 untouched; the first WRITE itself reached the card in sector 1. */
		zassert_mem_equal(test_memory[0], before, 1024, "case %u: sector 0 written", i);
		zassert_true(test_data()->t2t_ss_started, "case %u", i);
		zassert_equal(test_data()->t2t_sector, DOC_SECNO_RFU, "case %u: sector known", i);
		st25r3916_emul_fail_cmd(test_emul, 0, 0, 0);
		abort_on.bits = 0U;
		test_stop();
		test_settle();
	}
}

/*
 * A caller's packet 2 ending with -EIO (the chip fails its transmission) or
 * -ECANCELED (abort() before it): returned as it is, no recovery, nothing on
 * air, and the record of the sector not known with the flag set
 * (digital_backend.h, exchange(): -EIO and -ECANCELED are returned as they
 * come). Catches either code taken as the passive ACK or as an answer, and a
 * sector recorded from a packet 2 that never went out.
 */
DTEST(digital_t2t_errors, test_packet2_chip_error_and_cancel)
{
	uint8_t rx[16];

	activate(true);
	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -EIO);
	expect_frames("");
	zassert_true(test_data()->t2t_ss_started);
	zassert_equal(test_data()->t2t_sector, DOC_SECNO_RFU);
	st25r3916_emul_fail_cmd(test_emul, 0, 0, 0);
	/* The card still waits for packet 2: a new activation before the second part. */
	test_stop();
	test_settle();
	st25r3916_emul_listeners_clear(test_emul);
	activate(true);

	zassert_ok(xchg(cmd_ss1, sizeof(cmd_ss1), rx, sizeof(rx), NULL));
	BE_API->abort(&test_be);
	zassert_equal(xchg(p2_sector1, sizeof(p2_sector1), rx, sizeof(rx), NULL), -ECANCELED);
	expect_frames("");
	zassert_true(test_data()->t2t_ss_started);
	zassert_equal(test_data()->t2t_sector, DOC_SECNO_RFU);
	test_stop();
}
