/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 6.3, 6.10, 14.6, 16.1,
 *          16.2 (Figure 38; Tables 22, 23, 54 to 63, 74 to 80); NFC Forum Activity 2.3
 *          (2023-02-03) sections 6.6 and 6.10
 */

/*
 * Self-tests of the Type 4A card model (tests/support/isodep_card.h), with
 * no reader and no chip: frames go in as bytes, the answers are checked
 * against the listen side of the documents. The reader tests rest on this
 * model, so a wrong card would hide a wrong reader.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "isodep_card.h"
#include "nfca_card.h"

static struct isodep_card card;
static struct isodep_card_config cfg;
static struct isodep_card_tx tx;

static enum isodep_card_result frame_raw(const uint8_t *b, size_t n, bool parity)
{
	static uint8_t buf[ISODEP_CARD_FRAME_MAX + 2];

	memcpy(buf, b, n);

	return isodep_card_frame(&card, buf, (uint16_t)(n * 8U), parity, &tx);
}

/* A reader block with its CRC_A. */
static enum isodep_card_result frame(const uint8_t *b, size_t n)
{
	uint8_t buf[ISODEP_CARD_FRAME_MAX + 2];
	uint16_t crc = nfca_card_crc_a(b, n);

	memcpy(buf, b, n);
	buf[n] = crc & 0xFF;
	buf[n + 1] = crc >> 8;

	return frame_raw(buf, n + 2, true);
}

#define BLK(...) frame((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static void expect_tx_bytes(const uint8_t *b, size_t n)
{
	uint16_t crc = nfca_card_crc_a(b, n);

	zassert_equal(tx.len, n + 2, "answer of %u bytes, %u expected", tx.len,
		      (unsigned int)n + 2);
	zassert_mem_equal(tx.bytes, b, n, "answer %02x ... differs", tx.bytes[0]);
	zassert_equal(tx.bytes[n], crc & 0xFF, "CRC_A1");
	zassert_equal(tx.bytes[n + 1], crc >> 8, "CRC_A2");
	zassert_equal(tx.bits, 0);
	zassert_false(tx.bad_parity);
}

#define EXPECT(r, ...)                                                                             \
	do {                                                                                       \
		zassert_equal((r), ISODEP_CARD_ANSWER, "no answer");                               \
		expect_tx_bytes((const uint8_t[]){__VA_ARGS__},                                    \
				sizeof((const uint8_t[]){__VA_ARGS__}));                           \
	} while (0)

/* RATS with FSDI 8h, DID 0: E0h 80h. Digital 2.3 Tables 54 and 55. */
static enum isodep_card_result rats(void)
{
	return BLK(0xE0, 0x80);
}

static void card_before(void *f)
{
	ARG_UNUSED(f);
	memset(&cfg, 0, sizeof(cfg));
	isodep_card_ats_default(&cfg.ats);
	isodep_card_init(&card, &cfg);
}

ZTEST_SUITE(isodep_card_model, NULL, NULL, card_before, NULL, NULL);

/*
 * The default ATS: TL 5, T0 78h (TA, TB, TC flagged, FSCI 8), TA(1) 00h,
 * TB(1) 40h (FWI 4, SFGI 0), TC(1) 00h. Digital 2.3 Tables 58 to 63. The
 * card's block number starts at 1 (Req 16.2.4.2); FSD 256 (Table 56).
 */
ZTEST(isodep_card_model, test_rats_default_ats)
{
	EXPECT(rats(), 0x05, 0x78, 0x00, 0x40, 0x00);
	zassert_true(isodep_card_active(&card));
	zassert_equal(isodep_card_bn(&card), 1);
	zassert_equal(isodep_card_fsd(&card), 256);
	zassert_equal(card.stats.fsdi, 8);
	zassert_equal(card.stats.did, 0);
	/* n = 9 grid point after the parity bit of CRC_A2 (Tables 22, 23). */
	{
		uint8_t b[2] = {0xE0, 0x80};
		uint16_t crc = nfca_card_crc_a(b, 2);
		bool last = (POPCOUNT(crc >> 8) & 1) == 0;

		zassert_equal(tx.delay_fc, 9 * 128 + (last ? 84 : 20));
	}
}

/* Not a Valid RATS: left to the NFC-A model (Activity 2.3 Req 6.6.1.5). */
ZTEST(isodep_card_model, test_rats_invalid)
{
	uint8_t bad_crc[] = {0xE0, 0x80, 0x00, 0x00};

	zassert_equal(BLK(0xE0, 0x8F), ISODEP_CARD_PASS, "DID 15, Req 14.6.1.13");
	zassert_equal(frame_raw(bad_crc, 4, true), ISODEP_CARD_PASS, "wrong CRC_A");
	zassert_equal(BLK(0xE0, 0x80, 0x00), ISODEP_CARD_PASS, "three bytes");
	zassert_equal(BLK(0xE1, 0x80), ISODEP_CARD_PASS, "not E0h");
	zassert_false(isodep_card_active(&card));
	/*
	 * FSDI Ah is 1024 (Table 56), held to 256 by the model (isodep_card.h);
	 * FSDI 0h is 16.
	 */
	zassert_equal(BLK(0xE0, 0xA0), ISODEP_CARD_ANSWER);
	zassert_equal(isodep_card_fsd(&card), 256);
	isodep_card_reset(&card);
	zassert_equal(BLK(0xE0, 0x03), ISODEP_CARD_ANSWER);
	zassert_equal(isodep_card_fsd(&card), 16);
	zassert_equal(card.stats.did, 3);
}

/* ATS variations of the builder. */
ZTEST(isodep_card_model, test_ats_builder)
{
	cfg.ats.t0 = false;
	EXPECT(rats(), 0x01);
	isodep_card_reset(&card);
	isodep_card_ats_default(&cfg.ats);
	cfg.ats.ta = cfg.ats.tb = cfg.ats.tc = false;
	cfg.ats.fsci = 3;
	EXPECT(rats(), 0x02, 0x03);
	isodep_card_reset(&card);
	isodep_card_ats_default(&cfg.ats);
	cfg.ats.tc = false;
	cfg.ats.fwi = 14;
	cfg.ats.sfgi = 15;
	cfg.ats.ta1 = 0x80;
	cfg.ats.hist_len = 2;
	cfg.ats.hist[0] = 0x11;
	cfg.ats.hist[1] = 0x22;
	cfg.ats.t0_b8 = true;
	EXPECT(rats(), 0x06, 0xB8, 0x80, 0xEF, 0x11, 0x22);
	isodep_card_reset(&card);
	cfg.ats.tl_delta = -1;
	EXPECT(rats(), 0x05, 0xB8, 0x80, 0xEF, 0x11, 0x22);
	isodep_card_reset(&card);
	cfg.ats.use_raw = true;
	cfg.ats.raw[0] = 0x03;
	cfg.ats.raw[1] = 0x70;
	cfg.ats.raw[2] = 0x00;
	cfg.ats.raw_len = 3;
	EXPECT(rats(), 0x03, 0x70, 0x00);
}

/*
 * The four exchanges of the short session, with the block numbers the
 * reader's reading gives (digital_isodep.h "Block numbers"; isodep_poll.md
 * section 7.4), FSC 16 so that the reader's chaining block is 16 bytes.
 */
ZTEST(isodep_card_model, test_short_session_numbers)
{
	cfg.ats.fsci = 0;
	cfg.chunk = 2;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	/* 1: I(0) -> I(0). */
	EXPECT(BLK(0x02, 0xAA), 0x02, 0xAA);
	/* 2: I(1) -> I(1). */
	EXPECT(BLK(0x03, 0xBB), 0x03, 0xBB);
	/* 3: I(0) chaining, 16 bytes with CRC_A -> R(ACK)(0); I(1) -> I(1) with the whole command.
	 */
	EXPECT(BLK(0x12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13), 0xA2);
	zassert_equal(card.stats.chain_len_bad, 0);
	EXPECT(BLK(0x03, 14), 0x13, 1, 2);
	/* The card's chain: R(ACK)(0) continues it (number != card's 1). */
	EXPECT(BLK(0xA2), 0x12, 3, 4);
	EXPECT(BLK(0xA3), 0x13, 5, 6);
	zassert_equal(card.stats.commands, 3);
	zassert_equal(card.stats.chain_len_bad, 0);
}

/*
 * A chaining block shorter than FSC is counted (Req 16.2.3.2); an empty last
 * one too (Req 16.2.3.4). FSC 16: below FSC_T4AT,MIN of a listener (Req
 * 14.6.2.13), the smallest a reader must send by (Req 14.6.2.11).
 */
ZTEST(isodep_card_model, test_chain_checks)
{
	cfg.ats.fsci = 0;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	EXPECT(BLK(0x12, 1, 2), 0xA2);
	zassert_equal(card.stats.chain_len_bad, 1);
	EXPECT(BLK(0x03), 0x03, 1, 2);
	zassert_equal(card.stats.empty_last, 1);
	cfg.empty_last_pe = true;
	EXPECT(BLK(0x12, 1, 2), 0xA2);
	zassert_equal(BLK(0x03), ISODEP_CARD_QUIET, "empty_last_pe, against Req 16.2.3.5");
	/* Longer than FSC (16): a Protocol Error (Req 14.6.2.10 MAY). */
	zassert_equal(BLK(0x03, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14), ISODEP_CARD_QUIET);
	zassert_equal(card.stats.fsc_over, 1);
}

/* Reqs 16.2.5.9 and 16.2.5.10: R(NAK) with the card's number repeats; another number R(ACK). */
ZTEST(isodep_card_model, test_r_nak)
{
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	/* The reader's first I-block lost: R(NAK)(0) with the card at 1 gets R(ACK)(1). */
	EXPECT(BLK(0xB2), 0xA3);
	EXPECT(BLK(0x02, 0x55), 0x02, 0x55);
	EXPECT(BLK(0xB2), 0x02, 0x55);
	zassert_equal(card.stats.retransmits, 1);
	/* R(ACK) with the card's number after an unchained I-block: the block again. */
	EXPECT(BLK(0xA2), 0x02, 0x55);
	/* R(ACK) with another number, no chain: a Protocol Error (NOTE after Req 16.2.5.11). */
	zassert_equal(BLK(0xA3), ISODEP_CARD_QUIET);
}

/*
 * S(WTX) runs (Req 16.2.5.7), the response checks (Reqs 16.2.2.7, 16.2.2.13),
 * an R-block while a request is pending: the request again (Req 16.2.5.9).
 */
ZTEST(isodep_card_model, test_wtx)
{
	cfg.wtx_answer = 2;
	cfg.wtxm[0] = 3;
	cfg.wtxm[1] = 5;
	cfg.wtxm_len = 2;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	EXPECT(BLK(0x02, 0x01), 0xF2, 0x03);
	zassert_equal(BLK(0xF2, 0x04), ISODEP_CARD_QUIET, "another WTXM");
	zassert_equal(BLK(0xF2, 0x43), ISODEP_CARD_QUIET, "power bits");
	EXPECT(BLK(0xF2, 0x03), 0xF2, 0x05);
	EXPECT(BLK(0xF2, 0x05), 0x02, 0x01);
	zassert_equal(card.stats.wtx_requests, 2);
	/* An R(NAK) with the card's number after an S(WTX) request: the request again. */
	EXPECT(BLK(0x03, 0x02), 0xF2, 0x03);
	EXPECT(BLK(0xB3), 0xF2, 0x03);
	zassert_equal(card.stats.retransmits, 1);
	zassert_equal(card.stats.wtx_requests, 3, "the request sent again is no new request");
	EXPECT(BLK(0xF2, 0x03), 0xF2, 0x05);
	EXPECT(BLK(0xF2, 0x05), 0x03, 0x02);
	/* A retransmission of the block is never an S(WTX) (Req 16.2.5.7). */
	EXPECT(BLK(0xB3), 0x03, 0x02);
	cfg.wtx_power = 1;
	EXPECT(BLK(0x02, 0x03), 0xF2, 0x43);
}

/*
 * wtx_rblock_next, the reading of the first version of this model: while an
 * S(WTX) request is pending, the block before it was acknowledged, so an
 * R(ACK) or R(NAK) with the card's number gets the next block, the one the
 * S(WTX) stood for (Req 16.2.5.9 read as its second case): the answer to a
 * command, and the next block of the card's chain.
 */
ZTEST(isodep_card_model, test_r_block_during_wtx_next_block)
{
	cfg.wtx_rblock_next = true;
	cfg.wtx_answer = 1;
	cfg.wtxm[0] = 2;
	cfg.wtxm_len = 1;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	EXPECT(BLK(0x02, 0x31), 0xF2, 0x02);
	EXPECT(BLK(0xA2), 0x02, 0x31);
	zassert_equal(card.stats.retransmits, 0, "the next block, not a retransmission");
	/* The card's chain: R(ACK)(0) acknowledges I(1) chaining; S(WTX) stands for the next. */
	cfg.wtx_answer = 0;
	cfg.wtx_next = 1;
	cfg.chunk = 1;
	EXPECT(BLK(0x03, 0x41, 0x42), 0x13, 0x41);
	EXPECT(BLK(0xA2), 0xF2, 0x02);
	EXPECT(BLK(0xB2), 0x02, 0x42);
	zassert_equal(card.stats.retransmits, 0);
}

/*
 * The default: while an S(WTX) request is pending, the request is the card's
 * last block, not acknowledged, so an R(ACK) or R(NAK) with the card's number
 * gets the same request again (Req 16.2.5.9, first case), as Req 16.2.6.5
 * expects after the reader's R(NAK); the response then gets the block. For
 * the answer to a command, and for the next block of the card's chain.
 */
ZTEST(isodep_card_model, test_r_block_during_wtx_request_again)
{
	cfg.wtx_answer = 1;
	cfg.wtxm[0] = 2;
	cfg.wtxm_len = 1;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	EXPECT(BLK(0x02, 0x31), 0xF2, 0x02);
	EXPECT(BLK(0xB2), 0xF2, 0x02);
	EXPECT(BLK(0xA2), 0xF2, 0x02);
	zassert_equal(card.stats.retransmits, 2);
	zassert_equal(card.stats.wtx_requests, 1);
	EXPECT(BLK(0xF2, 0x02), 0x02, 0x31);
	/* The card's chain: R(ACK)(0) acknowledges I(1) chaining; S(WTX) stands for the next. */
	cfg.wtx_answer = 0;
	cfg.wtx_next = 1;
	cfg.chunk = 1;
	EXPECT(BLK(0x03, 0x41, 0x42), 0x13, 0x41);
	EXPECT(BLK(0xA2), 0xF2, 0x02);
	EXPECT(BLK(0xB2), 0xF2, 0x02);
	EXPECT(BLK(0xF2, 0x02), 0x02, 0x42);
	zassert_equal(card.stats.retransmits, 3);
}

/*
 * Req 16.2.5.10 while an S(WTX) request is pending: an R(NAK) with the other
 * number gets R(ACK) with the card's number, and the request stays pending;
 * with wtx_wait_nak_quiet, silence (the first version of the model).
 */
ZTEST(isodep_card_model, test_r_nak_other_number_during_wtx)
{
	cfg.wtx_answer = 1;
	cfg.wtxm[0] = 4;
	cfg.wtxm_len = 1;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	EXPECT(BLK(0x02, 0x51), 0xF2, 0x04);
	zassert_equal(isodep_card_bn(&card), 0);
	EXPECT(BLK(0xB3), 0xA2);
	zassert_equal(card.stats.proto_errors, 0);
	/* Still pending: the response gets the block. */
	EXPECT(BLK(0xF2, 0x04), 0x02, 0x51);

	cfg.wtx_wait_nak_quiet = true;
	EXPECT(BLK(0x03, 0x52), 0xF2, 0x04);
	zassert_equal(BLK(0xB2), ISODEP_CARD_QUIET);
	zassert_equal(card.stats.proto_errors, 1);
	EXPECT(BLK(0xF2, 0x04), 0x03, 0x52);
}

/* S(DESELECT): C2h back, then SLEEP_A (Req 16.2.7.2; Activity 2.3 Req 6.10.1.2). */
ZTEST(isodep_card_model, test_deselect)
{
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	zassert_equal(BLK(0xC2), ISODEP_CARD_ANSWER_SLEEP);
	expect_tx_bytes((const uint8_t[]){0xC2}, 1);
	zassert_false(isodep_card_active(&card));
	zassert_equal(BLK(0x02), ISODEP_CARD_PASS);
}

/*
 * Transmission and Protocol Errors: silence, state kept (Reqs 16.2.6.1,
 * 16.2.6.2). A wrong Fixed Value of a reader PCB (Tables 75 to 77) is a
 * Syntax Error (Req 1.9.3.4).
 */
ZTEST(isodep_card_model, test_errors_silent)
{
	uint8_t blk[] = {0x02, 0x01, 0x00, 0x00};

	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	zassert_equal(frame_raw(blk, sizeof(blk), true), ISODEP_CARD_QUIET, "CRC");
	zassert_equal(card.stats.tx_errors, 1);
	{
		uint16_t crc = nfca_card_crc_a(blk, 2);

		blk[2] = crc & 0xFF;
		blk[3] = crc >> 8;
	}
	zassert_equal(frame_raw(blk, sizeof(blk), false), ISODEP_CARD_QUIET, "parity");
	zassert_equal(BLK(0x0A, 0x00), ISODEP_CARD_QUIET, "DID bit");
	zassert_equal(BLK(0x06), ISODEP_CARD_QUIET, "NAD bit");
	zassert_equal(BLK(0x00), ISODEP_CARD_QUIET, "I-block b2 0");
	zassert_equal(BLK(0x22, 0x00), ISODEP_CARD_QUIET, "I-block b6 1");
	zassert_equal(BLK(0x82), ISODEP_CARD_QUIET, "R-block b6 0");
	zassert_equal(BLK(0xA0), ISODEP_CARD_QUIET, "R-block b2 0");
	zassert_equal(BLK(0xC0), ISODEP_CARD_QUIET, "S(DESELECT) b2 0");
	zassert_equal(BLK(0xC3), ISODEP_CARD_QUIET, "S(DESELECT) b1 1");
	zassert_true(isodep_card_active(&card), "a wrong S(DESELECT) taken");
	zassert_equal(BLK(0xE2), ISODEP_CARD_QUIET, "S-block 10b");
	zassert_equal(BLK(0x42), ISODEP_CARD_QUIET, "type 01b");
	zassert_equal(BLK(0xE0, 0x80), ISODEP_CARD_QUIET, "a second RATS");
	zassert_equal(BLK(0xF2, 0x01), ISODEP_CARD_QUIET, "an S(WTX) response unasked");
	zassert_equal(isodep_card_bn(&card), 1, "no toggle");
	EXPECT(BLK(0x02, 0x09), 0x02, 0x09);
}

/* check_bn: an I-block with the card's number is ignored (a card choice; isodep_card.h). */
ZTEST(isodep_card_model, test_check_bn)
{
	cfg.check_bn = true;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	zassert_equal(BLK(0x03, 0x01), ISODEP_CARD_QUIET);
	zassert_equal(card.stats.bn_noncompliant, 1);
	EXPECT(BLK(0x02, 0x01), 0x02, 0x01);
}

/* Faults on blocks. */
ZTEST(isodep_card_model, test_faults)
{
	struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK};

	zassert_equal(rats(), ISODEP_CARD_ANSWER);

	f.flags = ISODEP_CARD_F_SILENT;
	f.count = 2;
	isodep_card_set_fault(&card, &f);
	zassert_equal(BLK(0x02, 0x01), ISODEP_CARD_QUIET);
	zassert_equal(BLK(0xB2), ISODEP_CARD_QUIET);
	EXPECT(BLK(0xB2), 0x02, 0x01);

	f.count = 0;
	f.flags = ISODEP_CARD_F_BN;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x03, 0x01), 0x02, 0x01);
	EXPECT(BLK(0xB3), 0x03, 0x01);

	f.flags = ISODEP_CARD_F_CRC;
	isodep_card_set_fault(&card, &f);
	zassert_equal(BLK(0x02), ISODEP_CARD_ANSWER);
	zassert_equal(tx.len, 3);
	zassert_not_equal(tx.bytes[2], nfca_card_crc_a(tx.bytes, 1) >> 8);

	f.flags = ISODEP_CARD_F_PCB;
	f.pcb = 0x0A;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x03), 0x0A);

	f.flags = ISODEP_CARD_F_LONG;
	f.extra = 2;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x02), 0x02, 0x5A, 0x5A);

	f.flags = ISODEP_CARD_F_SHORT;
	f.cut_bytes = 2;
	f.cut_bits = 3;
	isodep_card_set_fault(&card, &f);
	zassert_equal(BLK(0x03, 0x77), ISODEP_CARD_ANSWER);
	zassert_equal(tx.len, 2);
	zassert_equal(tx.bits, 3);

	f.flags = ISODEP_CARD_F_RNAK;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x02), 0xB2);
	f.flags = ISODEP_CARD_F_RACK;
	f.bn = 1;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x03), 0xA3);
	f.flags = ISODEP_CARD_F_DESELECT;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x02), 0xC2);
	f.flags = ISODEP_CARD_F_I_BLOCK;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x03), 0x03, 0x5A);
	f.flags = ISODEP_CARD_F_WTX;
	f.wtxm = 60;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x02, 0x44), 0xF2, 60);
	EXPECT(BLK(0xF2, 60), 0x02, 0x44);

	f.flags = ISODEP_CARD_F_PARITY | ISODEP_CARD_F_LATE;
	f.late_fc = 1000;
	isodep_card_set_fault(&card, &f);
	zassert_equal(BLK(0x03), ISODEP_CARD_ANSWER);
	zassert_true(tx.bad_parity);
	zassert_true(tx.delay_fc == 9 * 128 + 84 + 1000 || tx.delay_fc == 9 * 128 + 20 + 1000);

	f.skip = 1;
	f.flags = ISODEP_CARD_F_SILENT;
	isodep_card_set_fault(&card, &f);
	zassert_equal(BLK(0x02), ISODEP_CARD_ANSWER, "skipped");
	zassert_equal(BLK(0x03), ISODEP_CARD_QUIET);
	zassert_equal(BLK(0x02), ISODEP_CARD_ANSWER, "used up");

	/* DID and NAD fields after the PCB, in the order of Figure 38. */
	f.skip = 0;
	f.flags = ISODEP_CARD_F_DID;
	f.did = 0xC0;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x03, 0x66), 0x0B, 0xC0, 0x66);
	f.flags = ISODEP_CARD_F_NAD;
	f.nad = 0x12;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x02, 0x67), 0x06, 0x12, 0x67);
	f.flags = ISODEP_CARD_F_DID | ISODEP_CARD_F_NAD;
	f.did = 0x00;
	f.nad = 0x34;
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x03, 0x68), 0x0F, 0x00, 0x34, 0x68);
	/* The block kept for a retransmission has no such field. */
	EXPECT(BLK(0xB3), 0x03, 0x68);
}

/* A chained answer cut off: the second block goes out without chaining. */
ZTEST(isodep_card_model, test_chain_end)
{
	struct isodep_card_fault f = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_CHAIN_END, .skip = 1};

	cfg.chunk = 1;
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	isodep_card_set_fault(&card, &f);
	EXPECT(BLK(0x02, 1, 2, 3), 0x12, 1);
	EXPECT(BLK(0xA3), 0x03, 2);
	zassert_equal(BLK(0xA2), ISODEP_CARD_QUIET, "nothing more to send");
	cfg.empty_first_chain = true;
	cfg.chunk = 0;
	EXPECT(BLK(0x02, 1), 0x02, 1);
	cfg.chunk = 1;
	EXPECT(BLK(0x03, 1, 2), 0x13);
	EXPECT(BLK(0xA2), 0x12, 1);
	EXPECT(BLK(0xA3), 0x03, 2);
}

/* Timing: the first FDT_A,LISTEN grid point not before the configured delay (Tables 22, 23). */
ZTEST(isodep_card_model, test_grid)
{
	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	cfg.delay_fc = 5000;
	zassert_equal(BLK(0x02), ISODEP_CARD_ANSWER);
	zassert_true((tx.delay_fc - 84) % 128 == 0 || (tx.delay_fc - 20) % 128 == 0);
	zassert_true(tx.delay_fc >= 5000 && tx.delay_fc < 5000 + 128, "%u", tx.delay_fc);
}

/* Bit periods: data b1 first, odd parity after each byte (Digital 2.3 Req 6.3.3.1). */
ZTEST(isodep_card_model, test_slots)
{
	struct isodep_card_tx t = {.len = 2, .bits = 3, .bytes = {0x01, 0x03, 0x05}};
	uint8_t sym[8];
	uint16_t n = isodep_card_slots(&t, sym, sizeof(sym));

	zassert_equal(n, 21);
	/* 0x01: one 1, parity 0. 0x03: two 1s, parity 1. Then 1, 0, 1. */
	zassert_equal(sym[0], 0x01);
	zassert_equal(sym[1], 0x06);
	zassert_equal(sym[2], 0x16);
	t.bad_parity = true;
	n = isodep_card_slots(&t, sym, sizeof(sym));
	zassert_equal(sym[1], 0x07, "first parity inverted");
}

/* A reader block lost on the way; patterns; two slots; S(WTX) before a resend. */
ZTEST(isodep_card_model, test_deaf_pattern_resend)
{
	struct isodep_card_fault deaf = {
		.on = ISODEP_CARD_ON_RX_I, .flags = ISODEP_CARD_F_DEAF, .count = 1};
	struct isodep_card_fault crc = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_CRC, .pattern = BIT(1)};

	zassert_equal(rats(), ISODEP_CARD_ANSWER);
	isodep_card_set_fault(&card, &deaf);
	zassert_equal(BLK(0x02, 0x01), ISODEP_CARD_QUIET);
	zassert_equal(isodep_card_bn(&card), 1, "not received");
	/* R-blocks are not I-blocks: received. Req 16.2.5.10: R(ACK) with the card's number. */
	EXPECT(BLK(0xB2), 0xA3);
	isodep_card_set_fault2(&card, &crc);
	EXPECT(BLK(0x02, 0x01), 0x02, 0x01);
	zassert_equal(BLK(0xB2), ISODEP_CARD_ANSWER);
	zassert_not_equal(tx.bytes[3], nfca_card_crc_a(tx.bytes, 2) >> 8, "match 1 damaged");
	EXPECT(BLK(0xB2), 0x02, 0x01);
	cfg.wtx_resend = 1;
	cfg.wtxm[0] = 2;
	cfg.wtxm_len = 1;
	EXPECT(BLK(0xB2), 0xF2, 0x02);
	EXPECT(BLK(0xF2, 0x02), 0x02, 0x01);
	zassert_equal(card.stats.deaf, 1);
}
