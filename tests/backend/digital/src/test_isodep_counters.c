/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 16.2.2 to 16.2.6, 16.3.2
 *          and B.9 (Tables 75 to 80, 116)
 */

/*
 * The counters of the decision table of nfcs_dig_isodep_exchange() (kNAK,
 * kACK, kWTX, kI), each against its requirement, in sequences where a
 * counter that is not restarted when the requirement restarts it, or that
 * counts what the requirement does not count, ends the exchange too early
 * (digital_isodep.h, Decision table). Then a damaged block right after an
 * S(WTX) response in each phase, and an I-block with chaining that answers
 * the reader's chaining block.
 *
 * Fault patterns count the card's answers (ISODEP_CARD_ON_BLOCK): every
 * block it sends, retransmissions and S(WTX) requests included; or the
 * reader's I-blocks it receives (ISODEP_CARD_ON_RX_I).
 */

#include <string.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id4[] = {0xA1, 0xA2, 0xA3, 0xA4};

ZTEST_SUITE(digital_isodep_counters, NULL, NULL, iso_before, iso_after, NULL);

static uint8_t cmd[600];
static uint8_t rx[600];
static uint32_t mark;

/* A fresh card with FSC from @p fsci, activated; the air mark set. */
static void fresh(uint8_t fsci)
{
	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	st25r3916_emul_air_clear(test_emul);
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = fsci;
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
}

/* Reader frames since the mark whose first byte & @p mask == @p val, of @p len bytes (0: any). */
static uint32_t count(uint8_t mask, uint8_t val, uint16_t len)
{
	uint32_t n = 0;

	for (uint32_t i = mark; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && (ev.bytes[0] & mask) == val &&
		    (len == 0 || ev.len == len)) {
			n++;
		}
	}

	return n;
}

/* R(NAK), R(ACK), I-blocks and S(WTX) responses the reader sent (Tables 75 to 77). */
#define NAKS()    count(0xFE, 0xB2, 1)
#define ACKS()    count(0xFE, 0xA2, 1)
#define IBLOCKS() count(0xC0, 0x00, 0)
#define WTXRS()   count(0xFF, 0xF2, 2)

static int xchg(size_t tx_len, size_t ans_len)
{
	for (size_t i = 0; i < tx_len; i++) {
		cmd[i] = (uint8_t)(i * 7U + 3U);
	}
	iso_apps[0].len = ans_len;

	return iso_xchg(cmd, tx_len, rx, sizeof(rx), NULL, K_SECONDS(5));
}

static void on_blocks(uint32_t flags, uint32_t pattern)
{
	const struct isodep_card_fault f = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = flags, .pattern = pattern};

	iso_fault(0, &f);
}

static void expect_answer(size_t len)
{
	for (size_t i = 0; i < len; i++) {
		zassert_equal(rx[i], iso_pattern(0, i), "answer byte %u", (unsigned int)i);
	}
}

/* Error kinds the counters see: Transmission Errors (CRC_A) and Timeout Errors (silence). */
static const uint32_t kinds[] = {ISODEP_CARD_F_CRC, ISODEP_CARD_F_SILENT};

/*
 * D1. Reqs 16.2.6.3 and 16.2.6.5 count the error recovery R(NAK) blocks
 * sent until a Valid Response is received: the count restarts when a Valid
 * block moves the exchange on. The reader's chained command at FSC 16, six
 * blocks of 13 INF bytes. The card's R(ACK) to block 1 is lost or damaged
 * three times (three R(NAK)s, the most digital_isodep.h allows), blocks 2 to
 * 4 go through clean, and the R(ACK) to block 5 is lost or damaged three
 * times again: it must get all three R(NAK)s again. Card answers: 0, 1, 2
 * (block 1), 3 (block 1's R(ACK) again), 4, 5, 6 (blocks 2 to 4), 7, 8, 9
 * (block 5), 10, then the answer.
 */
DTEST(digital_isodep_counters, test_knak_restarts_when_chain_moves_on)
{
	for (size_t k = 0; k < ARRAY_SIZE(kinds); k++) {
		fresh(0);
		on_blocks(kinds[k], BIT(0) | BIT(1) | BIT(2) | BIT(7) | BIT(8) | BIT(9));
		zassert_ok(xchg(78, 2), "kind %u", (unsigned int)k);
		zassert_equal(NAKS(), 6, "kind %u: R(NAK)s", (unsigned int)k);
		zassert_equal(IBLOCKS(), 6, "kind %u: I-blocks", (unsigned int)k);
		zassert_equal(iso_apps[0].cmd_len, 78);
		zassert_mem_equal(iso_apps[0].cmd, cmd, 78);
		expect_answer(2);
	}
}

/*
 * D2. Reqs 16.2.6.6 and 16.2.6.8 allow nISODEP,RETRY,ACK = 2 error recovery
 * R(ACK) blocks after the first, 3 for one chained card block: the count
 * restarts for each block. The card's
 * chained answer, six blocks of 10 bytes; blocks 1 to 3 clean, block 4
 * damaged or lost twice (its R(ACK) and two more, three for that block).
 * Card answers: 0, 1, 2 (blocks 1 to 3), 3, 4 (block 4), 5 (block 4
 * resent), 6, 7 (blocks 5 and 6).
 */
DTEST(digital_isodep_counters, test_kack_restarts_for_each_card_block)
{
	for (size_t k = 0; k < ARRAY_SIZE(kinds); k++) {
		fresh(8);
		iso_cfg[0].chunk = 10;
		on_blocks(kinds[k], BIT(3) | BIT(4));
		zassert_ok(xchg(1, 60), "kind %u", (unsigned int)k);
		/* One R(ACK) per chaining block received (5), two more for block 4. */
		zassert_equal(ACKS(), 7, "kind %u: R(ACK)s", (unsigned int)k);
		expect_answer(60);
	}
}

/*
 * D3. digital_isodep.h ends the exchange after three Timeout Errors following
 * S(WTX) responses (Req 16.2.6.5) unless a Valid I-block or R(ACK) came
 * between them (CHOSEN, a KNOWN DEPARTURE from Req 16.2.6.5 that the header
 * states): a card R(ACK) clears the count as an I-block does. The reader's chained command
 * at FSC 16, three chaining blocks and a last one; the card answers each
 * chaining block with S(WTX) first, then its R(ACK) is lost once and comes
 * on the R(NAK). Three Timeout Errors after S(WTX) responses in all, each
 * followed by a Valid R(ACK). Card answers per chaining block: S(WTX), the
 * R(ACK) (lost: 1, 4, 7), the R(ACK) again.
 */
DTEST(digital_isodep_counters, test_kwtx_cleared_by_card_r_ack)
{
	fresh(0);
	iso_cfg[0].wtx_rack = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	on_blocks(ISODEP_CARD_F_SILENT, BIT(1) | BIT(4) | BIT(7));
	zassert_ok(xchg(40, 3));
	zassert_equal(WTXRS(), 3);
	zassert_equal(NAKS(), 3);
	zassert_equal(iso_apps[0].cmd_len, 40);
	expect_answer(3);
}

/*
 * D4. The count of Req 16.2.6.5 counts Timeout Errors after S(WTX)
 * responses only. The card stands an S(WTX) request in front of its answer
 * and of each retransmission (wtx_resend, a fault switch, isodep_card.h), and the block
 * after each response is damaged three times (CRC_A): three Transmission
 * Errors after S(WTX) responses, which must not end the exchange. Then two
 * Timeout Errors and one Transmission Error after S(WTX) responses: two
 * count, the exchange goes on. Card answers: S(WTX) 0, block 1, S(WTX) 2,
 * block 3, S(WTX) 4, block 5, S(WTX) 6, block 7.
 */
DTEST(digital_isodep_counters, test_kwtx_counts_timeouts_only)
{
	const struct isodep_card_fault crc = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_CRC, .pattern = BIT(3)};
	const struct isodep_card_fault silent = {.on = ISODEP_CARD_ON_BLOCK,
						 .flags = ISODEP_CARD_F_SILENT,
						 .pattern = BIT(1) | BIT(5)};

	for (int mixed = 0; mixed <= 1; mixed++) {
		fresh(8);
		iso_cfg[0].wtx_answer = 1;
		iso_cfg[0].wtx_resend = 1;
		iso_cfg[0].wtxm[0] = 1;
		iso_cfg[0].wtxm_len = 1;
		if (mixed == 0) {
			on_blocks(ISODEP_CARD_F_CRC, BIT(1) | BIT(3) | BIT(5));
		} else {
			iso_fault(0, &silent);
			iso_fault2(0, &crc);
		}
		zassert_ok(xchg(1, 4), "%s", mixed ? "TO, TE, TO" : "TE, TE, TE");
		zassert_equal(WTXRS(), 4);
		zassert_equal(NAKS(), 3);
		expect_answer(4);
	}
}

/*
 * D5. Req 16.2.5.4 counts the sends of "the same I-block": the count
 * restarts for the next block of the reader's chain. FSC 16, a command of
 * three blocks. The card does not receive block 1 twice (each time the
 * timeout's R(NAK) gets the card's R(ACK) with the other number, and the
 * reader sends the block again, Req 16.2.5.3), so block 1 goes out three
 * times, the most; then block 2 is lost once: it must be sent again. I-blocks
 * the card receives: 0, 1 (block 1, lost), 2 (block 1), 3 (block 2, lost),
 * 4 (block 2), 5 (block 3).
 */
DTEST(digital_isodep_counters, test_ki_restarts_for_next_i_block)
{
	const struct isodep_card_fault deaf = {.on = ISODEP_CARD_ON_RX_I,
					       .flags = ISODEP_CARD_F_DEAF,
					       .pattern = BIT(0) | BIT(1) | BIT(3)};

	fresh(0);
	iso_fault(0, &deaf);
	zassert_ok(xchg(27, 2));
	zassert_equal(IBLOCKS(), 6, "block 1 three times, block 2 twice, block 3 once");
	zassert_equal(NAKS(), 3);
	zassert_equal(iso_stats(0)->deaf, 3);
	zassert_equal(iso_apps[0].cmd_len, 27);
	zassert_mem_equal(iso_apps[0].cmd, cmd, 27);
}

/*
 * Reqs 16.2.6.6 and 16.2.6.8 count the error
 * recovery R(ACK) blocks until a Valid Response, so the count starts again
 * at each card block (digital_isodep.h, phase RECV, row IV1: kACK = 0). The
 * card's chained answer, six blocks of 10 bytes; block 2 and block 3 each
 * damaged or lost twice, two R(ACK)s sent again for each, which only a count
 * restarted at block 3 allows. Card answers: 0 (block 1), 1, 2, 3 (block 2),
 * 4, 5, 6 (block 3), 7, 8, 9 (blocks 4 to 6).
 */
DTEST(digital_isodep_counters, test_kack_restarts_after_errors_on_two_blocks)
{
	for (size_t k = 0; k < ARRAY_SIZE(kinds); k++) {
		fresh(8);
		iso_cfg[0].chunk = 10;
		on_blocks(kinds[k], BIT(1) | BIT(2) | BIT(4) | BIT(5));
		zassert_ok(xchg(1, 60), "kind %u", (unsigned int)k);
		/* One R(ACK) per chaining block received (5), two more for each of blocks 2, 3. */
		zassert_equal(ACKS(), 9, "kind %u: R(ACK)s", (unsigned int)k);
		zassert_equal(NAKS(), 0, "kind %u: R(NAK)s", (unsigned int)k);
		expect_answer(60);
	}
}

/*
 * Reqs 16.2.6.3 and 16.2.6.5 count the R(NAK)
 * blocks until a Valid Response; the card's R(ACK) that makes the reader
 * send its I-block again (Req 16.2.5.3) is one, so the count starts again
 * (digital_isodep.h, phase SEND, row AKX: kNAK = 0). A one-block command:
 * the card does not receive the I-block (deaf), the reader's R(NAK) gets the
 * card's R(ACK) with the other number (Req 16.2.5.10), the I-block goes out
 * again, and its answer is lost or damaged three times: three more R(NAK)s,
 * the most, and the answer on the third. Card blocks: 0 (the R(ACK)), 1, 2,
 * 3 (the answer, lost or damaged), 4 (the answer).
 */
DTEST(digital_isodep_counters, test_knak_restarts_after_resent_i_block)
{
	const struct isodep_card_fault deaf = {
		.on = ISODEP_CARD_ON_RX_I, .flags = ISODEP_CARD_F_DEAF, .pattern = BIT(0)};

	for (size_t k = 0; k < ARRAY_SIZE(kinds); k++) {
		const struct isodep_card_fault lost = {.on = ISODEP_CARD_ON_BLOCK,
						       .flags = kinds[k],
						       .pattern = BIT(1) | BIT(2) | BIT(3)};

		fresh(8);
		iso_fault(0, &deaf);
		iso_fault2(0, &lost);
		zassert_ok(xchg(1, 4), "kind %u", (unsigned int)k);
		zassert_equal(IBLOCKS(), 2, "kind %u: I-blocks", (unsigned int)k);
		zassert_equal(NAKS(), 4, "kind %u: R(NAK)s", (unsigned int)k);
		zassert_equal(iso_stats(0)->deaf, 1);
		expect_answer(4);
	}
}

/*
 * Phase RECV after an S(WTX) response: a run of
 * errors is answered with R(NAK) (Reqs 16.2.6.3, 16.2.6.5), three of them,
 * and the error after the third ends the call with the code of that last
 * error (digital_isodep.h, phase RECV, row TE or TO with kNAK = 3, and "the
 * code returned is that of the last error"): -EBADMSG when it is a
 * Transmission Error (Req 16.2.6.3, Unrecoverable Transmission Exception),
 * -ETIMEDOUT when it is a Timeout Error (Req 16.2.6.5). The card's chained
 * answer, blocks of 10 bytes, an S(WTX) request before block 2. Card
 * answers: 0 (block 1), 1 (S(WTX)), 2 (block 2), 3, 4, 5 (block 2 again):
 * 2 to 4 of one kind, 5 of the other. The session is dead after either.
 * Catches the last code fixed to -ETIMEDOUT.
 */
DTEST(digital_isodep_counters, test_recv_nak_run_returns_last_error)
{
	static const struct {
		uint32_t run;
		uint32_t last;
		int ret;
	} cases[] = {
		{ISODEP_CARD_F_SILENT, ISODEP_CARD_F_CRC, -EBADMSG},
		{ISODEP_CARD_F_CRC, ISODEP_CARD_F_SILENT, -ETIMEDOUT},
	};

	for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
		const struct isodep_card_fault run = {.on = ISODEP_CARD_ON_BLOCK,
						      .flags = cases[c].run,
						      .pattern = BIT(2) | BIT(3) | BIT(4)};
		const struct isodep_card_fault last = {
			.on = ISODEP_CARD_ON_BLOCK, .flags = cases[c].last, .pattern = BIT(5)};
		int ret;

		fresh(8);
		iso_cfg[0].chunk = 10;
		iso_cfg[0].wtx_next = 1;
		iso_cfg[0].wtxm[0] = 1;
		iso_cfg[0].wtxm_len = 1;
		iso_fault(0, &run);
		iso_fault2(0, &last);
		ret = xchg(1, 30);
		zassert_equal(ret, cases[c].ret, "case %u: %d", (unsigned int)c, ret);
		zassert_equal(WTXRS(), 1, "case %u: S(WTX) responses", (unsigned int)c);
		zassert_equal(NAKS(), 3, "case %u: R(NAK)s", (unsigned int)c);
		zassert_equal(ACKS(), 1, "case %u: R(ACK)s", (unsigned int)c);
		iso_expect_dead(0);
	}
}

/*
 * Phase SEND: the card's block right after the reader's S(WTX) response is
 * damaged (CRC_A, parity): R(NAK) with the reader's number (Req 16.2.6.3),
 * and the card's block again (Req 16.2.5.9). The S(WTX) response waits
 * FWT_TEMP (Req 16.3.2.1); the R(NAK) waits FWT again (Req 16.3.2.3 ends
 * FWT_TEMP with the next block).
 */
DTEST(digital_isodep_counters, test_send_damaged_after_wtx_response)
{
	static const uint32_t damage[] = {ISODEP_CARD_F_CRC, ISODEP_CARD_F_PARITY};

	for (size_t k = 0; k < ARRAY_SIZE(damage); k++) {
		fresh(8);
		iso_cfg[0].wtx_answer = 1;
		iso_cfg[0].wtxm[0] = 3;
		iso_cfg[0].wtxm_len = 1;
		on_blocks(damage[k], BIT(1));
		zassert_ok(xchg(1, 5), "damage %u", (unsigned int)k);
		expect_answer(5);
		zassert_equal(iso_air_frames(mark), 3, "I-block, S(WTX) response, R(NAK)");
		zassert_equal(test_air(iso_air_frame(mark, 1)).bytes[0], 0xF2);
		zassert_equal(test_air(iso_air_frame(mark, 1)).nrt_fc,
			      iso_chip_nrt(TEST_ISO_WAIT_FC(3U * DOC_FWT_FC(4))));
		zassert_equal(test_air(iso_air_frame(mark, 2)).bytes[0], 0xB2, "R(NAK)(0)");
		zassert_equal(test_air(iso_air_frame(mark, 2)).nrt_fc,
			      iso_chip_nrt(TEST_ISO_WAIT_FC(DOC_FWT_FC(4))));
		zassert_equal(iso_stats(0)->retransmits, 1);
	}
}

/*
 * Phase RECV: the card's chained block right after the reader's S(WTX)
 * response is damaged. The last block the reader received is the S(WTX)
 * request, which does not indicate chaining, so the reader sends R(NAK)
 * with its number (Digital 2.3 Req 16.2.6.3; digital_isodep.h, phase RECV,
 * row TE after WTX), not R(ACK), and the card sends its block again (Req
 * 16.2.5.9). The R(NAK) waits FWT. Card answers: block 1, S(WTX) 1, block 2
 * (damaged: 2), block 2 again, S(WTX) 4, block 3. Catches an R(ACK) there.
 */
DTEST(digital_isodep_counters, test_recv_damaged_after_wtx_response)
{
	static const uint32_t damage[] = {ISODEP_CARD_F_CRC, ISODEP_CARD_F_PARITY};

	for (size_t k = 0; k < ARRAY_SIZE(damage); k++) {
		uint32_t f;

		fresh(8);
		iso_cfg[0].chunk = 10;
		iso_cfg[0].wtx_next = 1;
		iso_cfg[0].wtxm[0] = 2;
		iso_cfg[0].wtxm_len = 1;
		on_blocks(damage[k], BIT(2));
		zassert_ok(xchg(1, 30), "damage %u", (unsigned int)k);
		expect_answer(30);
		zassert_equal(ACKS(), 2, "one R(ACK) per chained block, none again");
		zassert_equal(NAKS(), 1, "no R(NAK) after the S(WTX) response");
		/* I-block, R(ACK)(1), S(WTX) response, R(NAK)(1). */
		f = iso_air_frame(mark, 3);
		zassert_equal(test_air(iso_air_frame(mark, 2)).bytes[0], 0xF2);
		zassert_equal(test_air(f).bytes[0], 0xB3, "not R(NAK)(1): %02x",
			      test_air(f).bytes[0]);
		zassert_equal(test_air(f).nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(DOC_FWT_FC(4))));
		zassert_equal(iso_stats(0)->retransmits, 1);
	}
}

/*
 * The reader's chaining block answered by an I-block with chaining and the
 * card's number (PCB 12h): the card must answer with R(ACK) (Req 16.2.3.1),
 * so this block comes when it cannot be expected, a Semantic Error, hence a
 * Protocol Error (section 1.11; Req 16.2.6.4): -EPROTO, nothing more
 * sent, the session ended. Also with the other number (13h).
 */
DTEST(digital_isodep_counters, test_chained_i_block_answers_chaining_block)
{
	static const uint8_t pcbs[] = {0x12, 0x13};

	for (size_t k = 0; k < ARRAY_SIZE(pcbs); k++) {
		const struct isodep_card_fault f = {
			.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_PCB, .pcb = pcbs[k]};

		fresh(8);
		iso_fault(0, &f);
		zassert_equal(xchg(300, 4), -EPROTO, "PCB %02x", pcbs[k]);
		zassert_equal(iso_air_frames(mark), 1);
		iso_expect_dead(0);
	}
}
