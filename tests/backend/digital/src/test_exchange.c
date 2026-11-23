/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 6.4, 6.10, 12.3, 12.4,
 *          12.6 and B.6 (Table 113); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5
 *          (Tables 3 to 5); NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.9.1.3 and Tables
 *          53, 55 and 118 (waits, ACK and NACK); NFC Forum Activity 2.3 (2023-02-03) section 9.5.6
 */

/*
 * exchange() with an active Type 2 card: digital_t2t.h,
 * nfcs_dig_t2t_exchange(), through the backend's op. The retry after a
 * damaged answer and the recovery after a NACK or a silence have their own
 * suite, test_t2t_errors.c; here the checks look at the command's own frame,
 * the first one of the exchange (xmark).
 *
 * Why Digital 1.0 still. Digital 2.3 keeps of the Type 2 Tag platform only
 * its frames, error handling and n_T2T,RETRY,ERROR, and sends its commands
 * and timing to the Type 2 Tag specification; later versions of Digital
 * Protocol moved the Type 2 Tag platform there, and its version after 1.1,
 * which has no timing and no ACK or NACK coding, is not on hand. The waits
 * FDT_T2T,x,MAX and Delta T_POLL and the ACK and NACK values are therefore
 * cited from Digital Protocol 1.0 (Req 9.9.1.3, Tables 53, 55 and 118).
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_exchange, NULL, NULL, test_before, test_after, NULL);

static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

/* Air log events before the last exchange: its first frame is event xmark. */
static uint32_t xmark;

/* test_read(), marking the start of the exchange. */
static int rd(uint8_t block, uint8_t *out, k_timeout_t timeout)
{
	xmark = test_air_count();

	return test_read(block, out, timeout);
}

static void activate(void)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
}

/* Carrier periods of @p ticks system ticks. */
static uint64_t ticks_fc(int64_t ticks)
{
	return MAX(ticks, 0) * (uint64_t)NFCS_DIG_NFCA_FC_HZ / CONFIG_SYS_CLOCK_TICKS_PER_SEC;
}

/*
 * The no-response time of the exchange's frame: the shorter of @p cmd_fc and T,
 * the time left of @p timeout at the start of the call, which is the whole
 * timeout less what passed before the measure (at most a tick or two).
 * digital_t2t.h, step 1.
 */
static void expect_nrt(uint64_t cmd_fc, k_timeout_t timeout)
{
	struct st25r3916_emul_air_event ev = test_air(xmark);
	uint64_t t_hi = ticks_fc(timeout.ticks);
	uint64_t t_lo = ticks_fc(timeout.ticks - 2);
	uint32_t hi = test_chip_nrt(MIN(cmd_fc, MAX(t_hi, 1)));
	uint32_t lo = test_chip_nrt(MIN(cmd_fc, MAX(t_lo, 1)));

	zassert_equal(ev.kind, ST25R3916_EMUL_AIR_FRAME);
	zassert_true(ev.nrt_fc >= lo && ev.nrt_fc <= hi, "no-response %u fc, expected %u to %u",
		     ev.nrt_fc, lo, hi);
}

/* The command went out as one standard frame with CRC_A added, the answer's CRC not checked. */
static void expect_frame(const uint8_t *tx, size_t len)
{
	struct st25r3916_emul_air_event ev = test_air(xmark);
	struct st25r3916_emul_rf_frame rec;

	/* The ignore window applies to Type 2 frames too (Digital 2.3 Table 23, Req 6.10.1.5). */
	test_expect_mask(&ev, test_last_bit(&ev));

	zassert_ok(st25r3916_emul_rf_frame_get(test_emul, test_air_count() - xmark - 1, &rec));
	zassert_equal(rec.cmd, ST25R3916_CMD_TRANSMIT_WITH_CRC);
	zassert_equal(rec.len, len);
	zassert_mem_equal(rec.bytes, tx, len);
	zassert_false(rec.antcl);
	zassert_false(rec.crc_check, "ST25R3916_NFCA_TX_CRC only: the chip checks no CRC");
}

static int xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_cap, uint32_t flags,
		k_timeout_t timeout, struct nfcs_xfer *out)
{
	struct nfcs_xfer xfer = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = rx_cap,
		.flags = flags,
		.timeout = timeout,
	};
	int ret;

	xmark = test_air_count();
	ret = BE_API->exchange(&test_be, &xfer);

	if (out != NULL) {
		*out = xfer;
	}

	return ret;
}

/*
 * The wait for a recognised command with a long timeout: at least
 * FDT_T2T,x,MAX, at most FDT_T2T,x,MAX + Delta T_POLL (Digital 1.0 Req
 * 9.9.1.3, Table 118).
 */
static void expect_t2t_wait(uint32_t fdt)
{
	struct st25r3916_emul_air_event ev = test_air(xmark);

	uint32_t lo = test_chip_nrt(fdt);
	uint32_t hi = test_chip_nrt(fdt + DOC_DELTA_POLL_FC);

	/* The wait to the answer's first edge, as the chip is loaded with it. */
	zassert_true(ev.nrt_fc >= lo && ev.nrt_fc <= hi, "no-response %u fc outside %u to %u",
		     ev.nrt_fc, lo, hi);
}

/* The Table 118 values the constants carry: 5 ms, 10 ms, 1 ms, 20 ms. */
DTEST(digital_exchange, test_t2t_constants)
{
	zassert_equal(NFCS_DIG_T2T_FDT_READ_FC, DOC_T2T_READ_FC);
	zassert_equal(NFCS_DIG_T2T_FDT_WRITE_FC, DOC_T2T_WRITE_FC);
	zassert_equal(NFCS_DIG_T2T_FDT_SL_FC, DOC_T2T_SL_FC);
	zassert_equal(NFCS_DIG_T2T_DELTA_POLL_FC, DOC_DELTA_POLL_FC);
	/* ACK Ah (Table 55); NACK has b4 and b2 at 0 (Table 53). */
	zassert_equal(NFCS_DIG_T2T_ACK, 0xA);
	zassert_equal(NFCS_DIG_T2T_NACK_ZERO_BITS, 0xA);
}

/* READ: 16 bytes, CRC_A removed (T2TOP 1.1 Table 3); the READ wait (Digital 1.0 Req 9.9.1.3). */
DTEST(digital_exchange, test_read)
{
	static const uint8_t cmd[] = {NFCS_DIG_T2T_READ, 4};
	uint8_t rx[20];
	struct nfcs_xfer x;

	activate();
	zassert_ok(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_MSEC(100), &x));
	zassert_equal(x.rx_len, 16);
	zassert_equal(x.rx_last_bits, 0);
	zassert_mem_equal(rx, &test_memory[0][16], 16);
	expect_frame(cmd, sizeof(cmd));
	expect_t2t_wait(DOC_T2T_READ_FC);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE");
	test_check_timing(0);
}

/* WRITE with ACK: the 4-bit answer as received. T2TOP 1.1 Table 4; ACK, Digital 1.0 Table 55. */
DTEST(digital_exchange, test_write_ack)
{
	static const uint8_t cmd[] = {NFCS_DIG_T2T_WRITE, 5, 0xDE, 0xAD, 0xBE, 0xEF};
	uint8_t rx[4] = {0xFF, 0xFF};
	struct nfcs_xfer x;

	activate();
	zassert_ok(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_MSEC(100), &x));
	zassert_equal(x.rx_len, 1);
	zassert_equal(x.rx_last_bits, NFCS_DIG_T2T_ACK_NACK_BITS);
	zassert_equal(rx[0], 0x0A, "ACK in the low 4 bits, upper bits 0: %02x", rx[0]);
	zassert_mem_equal(&test_memory[0][20], &cmd[2], 4);
	expect_frame(cmd, sizeof(cmd));
	expect_t2t_wait(DOC_T2T_WRITE_FC);
}

/*
 * A NACK (0h, Digital 1.0 Table 53) to READ and WRITE: -EPROTO (a NACK is a
 * Protocol Error, Digital 1.0 Reqs 9.6.2.3, 9.7.2.1), the target stays
 * active. The card refuses every time; after each NACK it falls back (NOTE
 * to Digital 2.3 Req 12.6.1.2) and is activated again before the command is
 * sent once more (the recovery, test_t2t_errors.c), which it refuses too.
 */
DTEST(digital_exchange, test_nack)
{
	static const uint8_t read[] = {NFCS_DIG_T2T_READ, 16};
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 20, 1, 2, 3, 4};
	uint8_t rx[16] = {0xFF};
	struct nfcs_xfer x;

	activate();
	test_cfgs[0].memory_size = 64;
	test_cfgs[0].t2t_error_idle = true;
	zassert_equal(xchg(read, sizeof(read), rx, sizeof(rx), 0, K_MSEC(100), &x), -EPROTO);
	zassert_equal(xchg(write, sizeof(write), rx, sizeof(rx), 0, K_MSEC(100), &x), -EPROTO);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE");
}

/*
 * Every 4-bit answer, scripted on the chip: Ah is ACK, 0 with the value in
 * rx[0] (Digital 1.0 Table 55); 0h, 1h, 4h, 5h are NACK (Table 53), -EPROTO;
 * any other value is a correct frame of undefined content, a Syntax Error
 * and so a Protocol Error (Digital 2.3 section 1.11), -EPROTO. The card has
 * left the field, so the re-activation after each Protocol Error gets no
 * answer and the WRITE's own code is returned (digital_backend.h,
 * exchange(), Recovery): one ALL_REQ after it, nothing after an ACK.
 */
DTEST(digital_exchange, test_four_bit_values)
{
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3, 4};
	uint8_t rx[16];
	struct nfcs_xfer x;

	activate();
	test_card_present(0, false);
	for (uint8_t v = 0; v < 16; v++) {
		const struct st25r3916_emul_answer a = {
			.delay_fc = DOC_FDT_LISTEN_1, .data = &v, .len = 1, .last_bits = 4};
		int ret;

		zassert_ok(st25r3916_emul_answer_push(test_emul, &a));
		memset(rx, 0xFF, sizeof(rx));
		ret = xchg(write, sizeof(write), rx, sizeof(rx), 0, K_MSEC(100), &x);
		if (v == 0xA) {
			zassert_ok(ret, "ACK: %d", ret);
			zassert_equal(x.rx_len, 1);
			zassert_equal(x.rx_last_bits, 4);
			zassert_equal(rx[0], 0x0A);
			zassert_equal(test_air_frames(xmark, TEST_CMD_ALL_REQ), 0);
		} else {
			zassert_equal(ret, -EPROTO, "4-bit value %xh: %d", v, ret);
			zassert_equal(test_air_frames(xmark, TEST_CMD_ALL_REQ), 1,
				      "4-bit value %xh", v);
		}
		zassert_equal(test_air_count() - xmark, v == 0xA ? 1 : 2, "4-bit value %xh", v);
	}
}

/*
 * SECTOR SELECT (T2TOP 1.1 Table 5): packet 1 gets ACK within its own wait;
 * packet 2 has no first byte of its own, waits T, and its passive ACK is
 * -ETIMEDOUT (Digital 1.0 Req 9.8.3.3), which starts no recovery: nothing
 * follows it on air. digital_t2t.h step 1, digital_backend.h exchange().
 */
DTEST(digital_exchange, test_sector_select)
{
	static const uint8_t p1[] = {NFCS_DIG_T2T_SECTOR_SELECT, NFCS_DIG_T2T_SECTOR_SELECT_2};
	static const uint8_t p2[] = {0x01, 0x00, 0x00, 0x00};
	uint8_t rx[16];
	struct nfcs_xfer x;

	activate();
	zassert_ok(xchg(p1, sizeof(p1), rx, sizeof(rx), 0, K_MSEC(100), &x));
	zassert_equal(x.rx_len, 1);
	zassert_equal(x.rx_last_bits, 4);
	zassert_equal(rx[0], 0x0A);
	expect_t2t_wait(DOC_T2T_SL_FC);
	zassert_equal(xchg(p2, sizeof(p2), rx, sizeof(rx), 0, K_MSEC(2), NULL), -ETIMEDOUT);
	expect_nrt(UINT64_MAX, K_MSEC(2));
	zassert_equal(test_air_count() - xmark, 1, "a frame after packet 2");
	zassert_ok(rd(0, rx, K_MSEC(100)));
	zassert_mem_equal(rx, &test_memory[0][1024], 16, "sector 1");
}

/*
 * A command the contract does not recognise (a proprietary one, or READ of
 * the wrong length) is sent as it is, with T as the no-response time
 * (digital_t2t.h step 1; Activity 2.3 Req 9.5.6.1). The card takes it as
 * OTHER and stays silent; no recovery follows (Digital 2.3 Req 12.6.1.2
 * names READ, WRITE and SECTOR SELECT only).
 */
DTEST(digital_exchange, test_unknown_command)
{
	static const uint8_t prop[] = {0x60};
	static const uint8_t long_read[] = {NFCS_DIG_T2T_READ, 0x00, 0x00};
	uint8_t rx[16];

	activate();
	zassert_equal(xchg(long_read, sizeof(long_read), rx, sizeof(rx), 0, K_MSEC(20), NULL),
		      -ETIMEDOUT);
	expect_frame(long_read, sizeof(long_read));
	expect_nrt(UINT64_MAX, K_MSEC(20));
	zassert_equal(test_air_count() - xmark, 1, "a frame after the unknown command");
	zassert_equal(xchg(prop, sizeof(prop), rx, sizeof(rx), 0, K_MSEC(30), NULL), -ETIMEDOUT);
	expect_frame(prop, sizeof(prop));
	expect_nrt(UINT64_MAX, K_MSEC(30));
	zassert_equal(test_air_count() - xmark, 1, "a frame after the proprietary command");
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE whatever the result");
}

/*
 * Damaged answers, a wrong CRC_A (Digital 2.3 Reqs 6.4.1.4, 12.4.1.4) or a
 * parity error, to the READ and to its one retry (Req 12.6.1.1): -EBADMSG,
 * two READ frames and nothing else; still ACTIVE; the next READ is answered.
 */
DTEST(digital_exchange, test_damaged_answer)
{
	static const uint32_t faults[] = {NFCA_CARD_FAULT_CRC, NFCA_CARD_FAULT_PARITY};
	uint8_t rx[16];

	activate();
	for (size_t i = 0; i < ARRAY_SIZE(faults); i++) {
		test_card_fault(0, &(struct nfca_card_fault){.flags = faults[i],
							     .on = NFCA_CARD_ON_T2T,
							     .repeat = 1});
		zassert_equal(rd(0, rx, K_MSEC(100)), -EBADMSG, "fault %x", faults[i]);
		zassert_equal(test_air_count() - xmark, 1 + NFCS_DIG_T2T_RETRY_ERROR);
		zassert_equal(test_air_frames(xmark, TEST_CMD_OTHER), 1 + NFCS_DIG_T2T_RETRY_ERROR);
		zassert_equal(BE_API->presence(&test_be), -EAGAIN);
		zassert_ok(rd(0, rx, K_MSEC(100)));
	}
}

/*
 * Answers cut short: a partial last byte other than a 4-bit answer, and
 * fewer than 3 whole bytes, are -EBADMSG (each cut twice, so that the retry
 * of Digital 2.3 Req 12.6.1.1 is damaged too); a 4-bit answer, here 1h, a
 * NACK, is -EPROTO. digital_t2t.h step 3.
 */
DTEST(digital_exchange, test_short_answers)
{
	static const struct {
		uint16_t slots;
		int ret;
	} cuts[] = {{20, -EBADMSG}, {3, -EBADMSG}, {7, -EBADMSG},
		    {18, -EBADMSG}, {9, -EBADMSG}, {4, -EPROTO}};
	static const uint8_t cmd[] = {NFCS_DIG_T2T_READ, 0};
	uint8_t rx[16];
	struct nfcs_xfer x;

	activate();
	for (size_t i = 0; i < ARRAY_SIZE(cuts); i++) {
		int ret;

		test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
							     .on = NFCA_CARD_ON_T2T,
							     .cut_slots = cuts[i].slots,
							     .repeat = cuts[i].ret == -EBADMSG});
		memset(rx, 0xFF, sizeof(rx));
		ret = xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_MSEC(100), &x);
		zassert_equal(ret, cuts[i].ret, "%u bit periods: %d", cuts[i].slots, ret);
	}
	/* The 4 bits were 1h (the low nibble of byte 0 of the READ data): a NACK value. */
	zassert_equal(test_memory[0][0] & 0x0F, 0x1);
}

/*
 * The upper bound of the Type 2 wait: an answer later than FDT_T2T,x,MAX +
 * Delta T_POLL is a Timeout Error, one inside FDT_T2T,x,MAX is taken
 * (Digital 1.0 Req 9.9.1.3, Table 118: 5 ms for READ, 10 ms for WRITE, 20 ms
 * Delta T_POLL). After each Timeout Error the card, which stays in ACTIVE_A,
 * takes the ALL_REQ of the recovery as OTHER (Activity 2.3 Req 6.6.1.5); the
 * next command reaches it in IDLE and is answered after a recovery.
 */
DTEST(digital_exchange, test_t2t_upper_bound)
{
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3, 4};
	uint8_t rx[16];

	activate();
	test_cfgs[0].t2t_delay_fc = DOC_T2T_READ_FC - DOC_BD_FC;
	zassert_ok(rd(0, rx, K_MSEC(100)), "READ answered inside FDT_T2T,READ,MAX");
	test_cfgs[0].t2t_delay_fc = DOC_T2T_READ_FC + DOC_DELTA_POLL_FC + DOC_BD_FC;
	zassert_equal(rd(0, rx, K_MSEC(100)), -ETIMEDOUT, "READ answered too late");
	test_cfgs[0].t2t_delay_fc = DOC_T2T_WRITE_FC - DOC_BD_FC;
	zassert_ok(xchg(write, sizeof(write), rx, sizeof(rx), 0, K_MSEC(100), NULL),
		   "WRITE answered inside FDT_T2T,WRITE,MAX");
	test_cfgs[0].t2t_delay_fc = DOC_T2T_WRITE_FC + DOC_DELTA_POLL_FC + DOC_BD_FC;
	zassert_equal(xchg(write, sizeof(write), rx, sizeof(rx), 0, K_MSEC(100), NULL), -ETIMEDOUT,
		      "WRITE answered too late");
}

/*
 * A timeout of one tick: T is the time left of it at the start of the call
 * (digital_t2t.h step 1), one whole tick, not 0; a card answering on the
 * FDT_A,LISTEN grid inside that tick is taken. At 100 Hz the tick is 10 ms.
 */
DTEST(digital_exchange, test_timeout_one_tick)
{
	uint8_t rx[16];
	uint64_t tick_fc = ticks_fc(1);

	activate();
	zassert_ok(rd(0, rx, K_TICKS(1)), "the tick was lost");
	{
		struct st25r3916_emul_air_event ev = test_air(test_air_count() - 1);

		zassert_true(ev.nrt_fc >= MIN(tick_fc, DOC_T2T_READ_FC),
			     "no-response %u fc for a tick of %llu fc", ev.nrt_fc, tick_fc);
	}
}

/*
 * No answer: -ETIMEDOUT after the READ wait, still ACTIVE, the next command
 * answered. The card stays in ACTIVE_A after its silence, so the recovery's
 * ALL_REQ is OTHER for it (Activity 2.3 Req 6.6.1.5): no answer, the READ's
 * -ETIMEDOUT is returned, and the card is in IDLE; the next READ, which it
 * ignores there, is answered after a recovery (digital_backend.h, exchange()).
 */
DTEST(digital_exchange, test_no_answer)
{
	uint8_t rx[16];

	activate();
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						     .on = NFCA_CARD_ON_T2T});
	zassert_equal(rd(0, rx, K_MSEC(100)), -ETIMEDOUT);
	expect_t2t_wait(DOC_T2T_READ_FC);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN);
	zassert_ok(rd(0, rx, K_MSEC(100)));
}

/*
 * The card answers READ 15 ms late: after FDT_T2T,READ,MAX but inside
 * Delta T_POLL, which the contract takes (Digital 1.0 Req 9.9.1.3); with an
 * xfer timeout shorter than that, T is the wait of the READ frame and the
 * answer is missed.
 */
DTEST(digital_exchange, test_timeout_shorter_than_document)
{
	uint8_t rx[16];

	activate();
	test_cfgs[0].t2t_delay_fc = 15 * 13560;
	zassert_ok(rd(0, rx, K_MSEC(100)));
	zassert_equal(rd(0, rx, K_MSEC(5)), -ETIMEDOUT);
	expect_nrt(UINT64_MAX, K_MSEC(5));
	zassert_equal(BE_API->presence(&test_be), -EAGAIN);
}

/*
 * A timeout that has already run out (an absolute one in the past): the
 * no-response time is NFCS_DIG_T2T_NO_RX_FC, never 0 (digital_t2t.h step 1),
 * so the frame goes out and no answer fits in that time. That wait is
 * shorter than the READ's own, so the caller's timeout cut it: no Timeout
 * Error, no recovery, one frame (digital_backend.h, exchange(), "Caller's
 * timeout").
 */
DTEST(digital_exchange, test_timeout_run_out)
{
	static const uint8_t cmd[] = {NFCS_DIG_T2T_READ, 0};
	uint8_t rx[16];

	activate();
	zassert_equal(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_TIMEOUT_ABS_TICKS(1), NULL),
		      -ETIMEDOUT);
	expect_frame(cmd, sizeof(cmd));
	zassert_equal(test_air_count() - xmark, 1, "a recovery after a cut wait");
	/* 1 fc (the header's chosen value) as the chip is loaded with it: 576 fc, 9 steps. */
	zassert_equal(test_air(xmark).nrt_fc, test_chip_nrt(1));
	zassert_equal(BE_API->presence(&test_be), -EAGAIN);
}

/* The payload does not fit rx_cap: -EMSGSIZE. */
DTEST(digital_exchange, test_buffer_too_small)
{
	static const uint8_t cmd[] = {NFCS_DIG_T2T_READ, 0};
	uint8_t rx[16];

	activate();
	zassert_equal(xchg(cmd, sizeof(cmd), rx, 8, 0, K_MSEC(100), NULL), -EMSGSIZE);
	zassert_equal(xchg(cmd, sizeof(cmd), rx, 15, 0, K_MSEC(100), NULL), -EMSGSIZE);
	zassert_ok(xchg(cmd, sizeof(cmd), rx, 16, 0, K_MSEC(100), NULL));
}

/*
 * NFCS_XFER_NO_RX: the shortest wait, 0 whatever comes, rx_len and
 * rx_last_bits 0; the answer it does not wait for is no error, so nothing is
 * sent again.
 */
DTEST(digital_exchange, test_no_rx)
{
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 6, 9, 8, 7, 6};
	static const uint8_t read[] = {NFCS_DIG_T2T_READ, 0};
	struct nfcs_xfer x;

	activate();
	zassert_ok(xchg(write, sizeof(write), NULL, 0, NFCS_XFER_NO_RX, K_MSEC(100), &x));
	zassert_equal(x.rx_len, 0);
	zassert_equal(x.rx_last_bits, 0);
	/* 1 fc (the header's chosen value) as the chip is loaded with it: 576 fc, 9 steps. */
	zassert_equal(test_air(test_air_count() - 1).nrt_fc, test_chip_nrt(1));
	zassert_mem_equal(&test_memory[0][24], &write[2], 4, "the WRITE reached the card");
	zassert_equal(test_air_count() - xmark, 1);
	zassert_ok(xchg(read, sizeof(read), NULL, 0, NFCS_XFER_NO_RX, K_MSEC(100), &x));
	zassert_equal(x.rx_len, 0);
	zassert_equal(test_air_count() - xmark, 1);
}

/* Not ACTIVE: -ENOTCONN, and presence() -ENOTCONN; no frame. */
DTEST(digital_exchange, test_not_active)
{
	static const uint8_t cmd[] = {NFCS_DIG_T2T_READ, 0};
	uint8_t rx[16];

	zassert_equal(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_MSEC(10), NULL), -ENOTCONN);
	zassert_equal(BE_API->presence(&test_be), -ENOTCONN);
	test_start();
	zassert_equal(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_MSEC(10), NULL), -ENOTCONN);
	zassert_equal(BE_API->presence(&test_be), -ENOTCONN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FRAME), 0);
}

/* An answer scripted on the chip, its FIFO content as given (DS12484 2.2.13). */
static void script(const uint8_t *data, size_t len, uint8_t last_bits)
{
	const struct st25r3916_emul_answer a = {
		.delay_fc = DOC_FDT_LISTEN_1, .data = data, .len = len, .last_bits = last_bits};

	zassert_ok(st25r3916_emul_answer_push(test_emul, &a));
}

/*
 * READ, WRITE and SECTOR SELECT packet 1 are recognised only by their first
 * byte and their length, SECTOR SELECT also by its second byte FFh
 * (digital_t2t.h step 1); any other command waits T. With a timeout of
 * 100 ms, far beyond every Type 2 wait, the difference shows.
 */
DTEST(digital_exchange, test_t2t_recognition)
{
	static const uint8_t read1[] = {NFCS_DIG_T2T_READ};
	static const uint8_t read3[] = {NFCS_DIG_T2T_READ, 0, 0};
	static const uint8_t write5[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3};
	static const uint8_t write7[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3, 4, 5};
	static const uint8_t ss_fe[] = {NFCS_DIG_T2T_SECTOR_SELECT, 0xFE};
	static const uint8_t ss3[] = {NFCS_DIG_T2T_SECTOR_SELECT, 0xFF, 0x00};
	const struct {
		const uint8_t *tx;
		size_t len;
	} cases[] = {{read1, 1}, {read3, 3}, {write5, 5}, {write7, 7}, {ss_fe, 2}, {ss3, 3}};
	uint8_t rx[16];

	activate();
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		(void)xchg(cases[i].tx, cases[i].len, rx, sizeof(rx), 0, K_MSEC(100), NULL);
		expect_frame(cases[i].tx, cases[i].len);
		expect_nrt(UINT64_MAX, K_MSEC(100));
	}
}

/*
 * Each recognised command waits NFCS_DIG_T2T_WAIT_FC() of its own
 * FDT_T2T,x,MAX (5, 10 and 1 ms, Digital 1.0 Table 118), rounded up to
 * 64/fc; and the card's answer just inside one wait and just outside
 * another shows it: 28 ms is inside the WRITE wait, outside the READ one.
 * The READ's frame is the first of its exchange (a recovery follows it).
 */
DTEST(digital_exchange, test_t2t_own_waits)
{
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3, 4};
	static const uint8_t ss1[] = {NFCS_DIG_T2T_SECTOR_SELECT, NFCS_DIG_T2T_SECTOR_SELECT_2};
	uint8_t rx[16];
	struct st25r3916_emul_air_event ev;

	activate();
	zassert_ok(rd(0, rx, K_MSEC(100)));
	ev = test_air(test_air_count() - 1);
	zassert_equal(ev.nrt_fc, test_chip_nrt(NFCS_DIG_T2T_WAIT_FC(DOC_T2T_READ_FC)));
	zassert_ok(xchg(write, sizeof(write), rx, sizeof(rx), 0, K_MSEC(100), NULL));
	ev = test_air(test_air_count() - 1);
	zassert_equal(ev.nrt_fc, test_chip_nrt(NFCS_DIG_T2T_WAIT_FC(DOC_T2T_WRITE_FC)));
	zassert_ok(xchg(ss1, sizeof(ss1), rx, sizeof(rx), 0, K_MSEC(100), NULL));
	ev = test_air(test_air_count() - 1);
	zassert_equal(ev.nrt_fc, test_chip_nrt(NFCS_DIG_T2T_WAIT_FC(DOC_T2T_SL_FC)));
	/* Leave sector select: packet 2, sector 0 (passive ACK). */
	(void)xchg((const uint8_t[]){0, 0, 0, 0}, 4, rx, sizeof(rx), 0, K_MSEC(3), NULL);

	test_cfgs[0].t2t_delay_fc = 28 * 13560;
	zassert_ok(xchg(write, sizeof(write), rx, sizeof(rx), 0, K_MSEC(100), NULL),
		   "WRITE answered at 28 ms, inside FDT_T2T,WRITE,MAX + Delta T_POLL");
	zassert_equal(rd(0, rx, K_MSEC(100)), -ETIMEDOUT,
		      "READ answered at 28 ms, after FDT_T2T,READ,MAX + Delta T_POLL");
	zassert_equal(test_air(xmark).nrt_fc, test_chip_nrt(NFCS_DIG_T2T_WAIT_FC(DOC_T2T_READ_FC)));
}

/* A caller's timeout below, at and above the READ wait: the shorter of the two. */
DTEST(digital_exchange, test_t2t_timeout_around_wait)
{
	static const int ms[] = {2, 5, 23, 24, 25, 40};
	uint8_t rx[16];

	activate();
	for (size_t i = 0; i < ARRAY_SIZE(ms); i++) {
		(void)rd(0, rx, K_MSEC(ms[i]));
		expect_nrt(NFCS_DIG_T2T_WAIT_FC(DOC_T2T_READ_FC), K_MSEC(ms[i]));
	}
}

/*
 * An absolute timeout 100 ms ahead: T is its time left (step 1), not none;
 * a READ answered at 15 ms is taken.
 */
DTEST(digital_exchange, test_t2t_absolute_timeout)
{
	uint8_t rx[16];
	struct st25r3916_emul_air_event ev;

	activate();
	test_cfgs[0].t2t_delay_fc = 15 * 13560;
	zassert_ok(rd(0, rx, K_TIMEOUT_ABS_MS(k_uptime_get() + 100)));
	ev = test_air(test_air_count() - 1);
	zassert_equal(ev.nrt_fc, test_chip_nrt(NFCS_DIG_T2T_WAIT_FC(DOC_T2T_READ_FC)));
}

/*
 * A timeout beyond the chip's longest wait: T is at most
 * ST25R3916_NFCA_NO_RESPONSE_FC_MAX (step 1), 65535 x 4096/fc (DS12484
 * Tables 49 to 51); the frame goes out and its answer is taken.
 */
DTEST(digital_exchange, test_t2t_timeout_beyond_chip)
{
	static const uint8_t cmd[] = {0x60};
	uint8_t answer[3] = {0x42};
	uint16_t crc = nfca_card_crc_a(answer, 1);
	uint8_t rx[16];
	struct nfcs_xfer x;

	activate();
	answer[1] = crc & 0xFF;
	answer[2] = crc >> 8;
	script(answer, 3, 0);
	zassert_ok(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_SECONDS(3600), &x));
	zassert_equal(x.rx_len, 1);
	zassert_equal(test_air(test_air_count() - 1).nrt_fc, 65535U * 4096U);
}

/* A 4-bit ACK with its upper bits set in the FIFO byte: rx[0] holds Ah alone (step 3). */
DTEST(digital_exchange, test_four_bit_upper_bits)
{
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3, 4};
	uint8_t rx[16];
	struct nfcs_xfer x;

	activate();
	script((const uint8_t[]){0xFA}, 1, 4);
	zassert_ok(xchg(write, sizeof(write), rx, sizeof(rx), 0, K_MSEC(100), &x));
	zassert_equal(rx[0], 0x0A, "upper bits not 0: %02x", rx[0]);
}

/*
 * An answer that is only a CRC_A (of no payload, 6363h): fewer than 3 bytes,
 * -EBADMSG, also to the READ's one retry (Digital 2.3 Req 12.6.1.1).
 */
DTEST(digital_exchange, test_answer_only_crc)
{
	uint8_t rx[16];

	activate();
	script((const uint8_t[]){0x63, 0x63}, 2, 0);
	script((const uint8_t[]){0x63, 0x63}, 2, 0);
	zassert_equal(rd(0, rx, K_MSEC(100)), -EBADMSG);
	zassert_equal(test_air_count() - xmark, 2);
}

/*
 * The out fields: after a whole-byte answer rx_last_bits is 0 (step 3), and
 * with NFCS_XFER_NO_RX rx_len and rx_last_bits are 0, whatever they held.
 */
DTEST(digital_exchange, test_out_fields)
{
	static const uint8_t read[] = {NFCS_DIG_T2T_READ, 0};
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3, 4};
	uint8_t rx[16];
	struct nfcs_xfer x = {.tx = read,
			      .tx_len = 2,
			      .rx = rx,
			      .rx_cap = 16,
			      .rx_len = 99,
			      .rx_last_bits = 5,
			      .timeout = K_MSEC(100)};

	activate();
	zassert_ok(BE_API->exchange(&test_be, &x));
	zassert_equal(x.rx_len, 16);
	zassert_equal(x.rx_last_bits, 0, "rx_last_bits after a whole-byte answer");
	x = (struct nfcs_xfer){.tx = write,
			       .tx_len = 6,
			       .flags = NFCS_XFER_NO_RX,
			       .rx_len = 99,
			       .rx_last_bits = 7,
			       .timeout = K_MSEC(100)};
	zassert_ok(BE_API->exchange(&test_be, &x));
	zassert_equal(x.rx_len, 0);
	zassert_equal(x.rx_last_bits, 0);
}

/* NFCS_XFER_NO_RX when the chip fails: -EIO, not 0 (step 3). */
DTEST(digital_exchange, test_no_rx_chip_fails)
{
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 5, 1, 2, 3, 4};

	activate();
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(xchg(write, sizeof(write), NULL, 0, NFCS_XFER_NO_RX, K_MSEC(100), NULL),
		      -EIO);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "the state stays ACTIVE");
	BE_API->abort(&test_be);
	zassert_equal(xchg(write, sizeof(write), NULL, 0, NFCS_XFER_NO_RX, K_MSEC(100), NULL),
		      -ECANCELED);
}

/*
 * The exchange buffer is the FIFO, ST25R3916_FIFO_SIZE bytes (digital_backend.h,
 * buf; exchange() "with buf"): an answer of 510 bytes and CRC_A, 512 in all,
 * is taken; one byte more does not fit the FIFO, -EMSGSIZE (the chip header).
 */
DTEST(digital_exchange, test_answer_fills_fifo)
{
	static const uint8_t cmd[] = {0x60};
	static uint8_t answer[ST25R3916_FIFO_SIZE + 1];
	static uint8_t rx[ST25R3916_FIFO_SIZE];
	struct nfcs_xfer x;
	uint16_t crc;

	activate();
	for (size_t i = 0; i < sizeof(answer); i++) {
		answer[i] = (uint8_t)(i * 3);
	}
	crc = nfca_card_crc_a(answer, 510);
	answer[510] = crc & 0xFF;
	answer[511] = crc >> 8;
	script(answer, 512, 0);
	zassert_ok(xchg(cmd, sizeof(cmd), rx, 510, 0, K_MSEC(100), &x));
	zassert_equal(x.rx_len, 510);
	zassert_mem_equal(rx, answer, 510);
	crc = nfca_card_crc_a(answer, 511);
	answer[511] = crc & 0xFF;
	answer[512] = crc >> 8;
	script(answer, 513, 0);
	zassert_equal(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_MSEC(100), NULL), -EMSGSIZE);
}

/*
 * A timeout too large to turn into carrier periods in 64 bits: T is capped
 * at the chip's longest wait as for any timeout beyond it (digital_t2t.h
 * step 1).
 */
DTEST(digital_exchange, test_timeout_overflowing)
{
	static const uint8_t cmd[] = {0x60};
	uint8_t answer[3] = {0x42};
	uint16_t crc = nfca_card_crc_a(answer, 1);
	uint8_t rx[16];

	activate();
	answer[1] = crc & 0xFF;
	answer[2] = crc >> 8;
	script(answer, 3, 0);
	zassert_ok(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_TICKS(INT64_MAX / 2), NULL));
	zassert_equal(test_air(test_air_count() - 1).nrt_fc, 65535U * 4096U);
}

/*
 * Tick counts just around the one at which ticks x 13 560 000 no longer fits
 * 64 bits (the largest that fits is 1 360 379 356 468): a product taken
 * modulo 2^64 would be small above it. Each is far beyond the chip's longest
 * wait, so that wait is used (digital_t2t.h step 1).
 */
DTEST(digital_exchange, test_timeout_near_overflow)
{
	static const int64_t ticks[] = {1360379356467LL, 1360379356468LL, 1360379356469LL,
					1360379356470LL, 1360379356478LL, 1360379357468LL};
	static const uint8_t cmd[] = {0x60};
	uint8_t answer[3] = {0x42};
	uint16_t crc = nfca_card_crc_a(answer, 1);
	uint8_t rx[16];

	activate();
	answer[1] = crc & 0xFF;
	answer[2] = crc >> 8;
	for (size_t i = 0; i < ARRAY_SIZE(ticks); i++) {
		script(answer, 3, 0);
		zassert_ok(xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_TICKS(ticks[i]), NULL),
			   "%lld ticks", ticks[i]);
		zassert_equal(test_air(test_air_count() - 1).nrt_fc, 65535U * 4096U,
			      "%lld ticks: no-response %u fc", ticks[i],
			      test_air(test_air_count() - 1).nrt_fc);
	}
}

/*
 * T is never below the caller's timeout and at most one system tick above
 * (digital_t2t.h: "measured at the start of the call and never below it, at
 * most one system tick above"), then rounded up to the chip's 64/fc step.
 * Timeouts that are not whole ticks show the rounding.
 */
DTEST(digital_exchange, test_t_bounds)
{
	static const uint32_t us[] = {1234, 2000, 3333, 10050};
	static const uint8_t cmd[] = {0x60};
	uint8_t rx[16];

	activate();
	for (size_t i = 0; i < ARRAY_SIZE(us); i++) {
		uint64_t lo = DIV_ROUND_UP((uint64_t)us[i] * 13560000U, 1000000U);
		uint64_t hi =
			DIV_ROUND_UP((us[i] + (uint64_t)test_tick_us()) * 13560000U, 1000000U);
		uint32_t nrt;

		(void)xchg(cmd, sizeof(cmd), rx, sizeof(rx), 0, K_USEC(us[i]), NULL);
		nrt = test_air(test_air_count() - 1).nrt_fc;
		zassert_true(nrt >= test_chip_nrt(lo) && nrt <= test_chip_nrt(hi),
			     "%u us: no-response %u fc outside the load for %llu to %llu fc", us[i],
			     nrt, lo, hi);
	}
}

/*
 * The bound on one Type 2 exchange (digital_backend.h, exchange(); not the
 * duration rw.h states, which describes the code before the recovery): the
 * command at most four times, each frame within timeout + 500 us + (n + 2) x
 * 2048 fc + 64 fc + 1048576 fc + 20 ms + 7 system ticks (digital_t2t.h), plus
 * one ALL_REQ and three SEL_REQ, each within 500 us + B(7,
 * NFCS_DIG_NFCA_NRT_FC(1)), B as st25r3916.h gives it: (n + 2) x 2048 fc +
 * 10 ms, then the no-response time plus ST25R3916_NFCA_RX_START_DETECT_FC
 * rounded up to 64 fc + 512 x 2048 fc + 10 ms, and 6 system ticks (the SPI
 * transfers take no time on native_sim). The Type 2 frame's 64 fc of rounding
 * gets that delay too, as st25r3916.h now loads the timer.
 * Silent and answering cards, short and long timeouts, at whatever tick rate
 * the build has.
 */
DTEST(digital_exchange, test_exchange_bound)
{
	static const uint32_t ms[] = {1, 5, 30};
	static const uint8_t read[] = {NFCS_DIG_T2T_READ, 0};
	uint8_t rx[16];

	activate();
	for (int silent = 0; silent <= 1; silent++) {
		for (size_t i = 0; i < ARRAY_SIZE(ms); i++) {
			uint64_t fc = (2 + 2) * 2048U + 64U + TEST_RX_START_DETECT_FC + 1048576U;
			uint64_t fc_a = (7 + 2) * 2048U + test_chip_nrt(NFCS_DIG_NFCA_NRT_FC(1)) +
					512U * 2048U;
			int64_t one = ms[i] * 1000LL + 500 +
				      DIV_ROUND_UP(fc * 1000000U, 13560000U) + 20000 +
				      7 * test_tick_us();
			int64_t act = 500 + DIV_ROUND_UP(fc_a * 1000000U, 13560000U) + 20000 +
				      6 * test_tick_us();
			int64_t bound = 4 * one + 4 * act;
			int64_t t0;
			int64_t took;

			if (silent) {
				test_card_fault(0, &(struct nfca_card_fault){
							   .flags = NFCA_CARD_FAULT_SILENT,
							   .on = NFCA_CARD_ON_T2T});
			}
			t0 = test_now_us();
			(void)xchg(read, sizeof(read), rx, sizeof(rx), 0, K_MSEC(ms[i]), NULL);
			took = test_now_us() - t0;
			zassert_true(took <= bound, "%u ms, silent %d: %lld us, bound %lld us",
				     ms[i], silent, took, bound);
		}
	}
}
