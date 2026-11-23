/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 1.11, 4.1, 6.10, 14.6.1,
 *          16.1, 16.2.2 to 16.2.6, 16.3.2 and B.9 (Figure 38; Tables 74 to 80, 116)
 */

/*
 * The decision table of nfcs_dig_isodep_exchange(), row by row, phase SEND
 * and phase RECV: for each event the card model is made to produce, the
 * frames the reader sends, how many, the code when a counter runs out, and
 * the time of the retransmission. Counts are read from the air log (what the
 * reader put on air) and from the card's log. Every exchange that fails
 * after a frame went out ends the session (digital_isodep.h, Session): the
 * next exchange is -EPROTO and sends nothing
 * (iso_expect_dead()).
 */

#include <string.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id4[] = {0x41, 0x42, 0x43, 0x44};

ZTEST_SUITE(digital_isodep_recovery, NULL, NULL, iso_before, iso_after, NULL);

static uint8_t rx[600];
static uint32_t mark;

/* A fresh card, activated, with default config (FSC 256, FWI 4); the air mark set. */
static void fresh(void)
{
	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	st25r3916_emul_air_clear(test_emul);
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
}

/* Frames since the mark whose first byte & @p mask == @p val (and of @p len bytes when not 0). */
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
#define FRAMES()  iso_air_frames(mark)

static int xchg(size_t tx_len, size_t ans_len)
{
	static uint8_t cmd[600];

	for (size_t i = 0; i < tx_len; i++) {
		cmd[i] = (uint8_t)(i + 1);
	}
	iso_apps[0].len = ans_len;

	return iso_xchg(cmd, tx_len, rx, sizeof(rx), NULL, K_SECONDS(3));
}

static void fault_on_blocks(uint32_t flags, uint32_t pattern)
{
	const struct isodep_card_fault f = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = flags, .pattern = pattern, .extra = 1};

	iso_fault(0, &f);
}

/*
 * The R-block after an error: FDT_A,POLL,MIN after the end of the frame it
 * follows (Req 6.10.3.1), before tISODEP,RETRANSMISSION at its largest (Reqs
 * 16.2.6.3, 16.2.6.5; Table 116); after a timeout, after the full wait (the
 * frame ended by I_nre, its no-response time the protocol's), so after FWT +
 * Delta FWT_T4AT (Req 16.2.6.5).
 */
static void expect_retransmissions(uint8_t pcb, uint32_t fwt)
{
	struct st25r3916_emul_air_event prev = {0};
	bool have = false;

	for (uint32_t i = mark; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		if (have && ev.len == 1 && (ev.bytes[0] & 0xFE) == pcb) {
			int64_t gap = ev.start_us - prev.end_us;

			zassert_true(gap >= DOC_FDT_POLL_US, "R-block %lld us after", gap);
			zassert_true(gap < iso_fc_us_floor(DOC_TRETRANS_MAX_FC),
				     "R-block %lld us after", gap);
			if (prev.outcome == ST25R3916_EMUL_AIR_NRE) {
				zassert_equal(prev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(fwt)),
					      "the wait before the R-block was cut: %u",
					      prev.nrt_fc);
				zassert_true(prev.end_us - prev.start_us >=
						     iso_fc_us_floor(fwt + DOC_DFWT_FC),
					     "R-block after %lld us of silence",
					     prev.end_us - prev.start_us);
			}
		}
		prev = ev;
		have = true;
	}
}

/* --- Phase SEND --------------------------------------------------------- */

/*
 * IV0/IV1 while cur.ch = 1: an I-block answering a chaining block, without
 * chaining (F_I_BLOCK) and with it (PCB 12h, the card's number). The card
 * must answer a chaining block with R(ACK) (Req 16.2.3.1), so the I-block
 * comes when it cannot be expected: a Semantic Error, hence a Protocol
 * Error (Digital 2.3 section 1.11), raised by Req 16.2.6.4: -EPROTO.
 */
DTEST(digital_isodep_recovery, test_send_i_block_to_chaining_block)
{
	static const struct {
		uint32_t flags;
		uint8_t pcb;
	} cases[] = {{ISODEP_CARD_F_I_BLOCK, 0}, {ISODEP_CARD_F_PCB, 0x12}};

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		const struct isodep_card_fault f = {
			.on = ISODEP_CARD_ON_BLOCK, .flags = cases[k].flags, .pcb = cases[k].pcb};

		fresh();
		iso_fault(0, &f);
		zassert_equal(xchg(300, 1), -EPROTO, "case %u", (unsigned int)k);
		zassert_equal(FRAMES(), 1, "a frame after the Protocol Error");
		iso_expect_dead(0);
	}
}

/*
 * IVX: an I-block with the other number comes when it cannot be expected,
 * a Semantic Error, hence a Protocol Error (section 1.11; Req 16.2.6.4):
 * -EPROTO, nothing more sent.
 */
DTEST(digital_isodep_recovery, test_send_ivx)
{
	fresh();
	fault_on_blocks(ISODEP_CARD_F_BN, BIT(0));
	zassert_equal(xchg(1, 1), -EPROTO);
	zassert_equal(FRAMES(), 1);
	iso_expect_dead(0);
}

/* AK= after an unchained I-block: a Semantic Error, -EPROTO (Req 16.2.5.5). */
DTEST(digital_isodep_recovery, test_send_ack_equal_no_chain)
{
	const struct isodep_card_fault f = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_RACK, .bn = 0};

	fresh();
	iso_fault(0, &f);
	zassert_equal(xchg(1, 1), -EPROTO);
	zassert_equal(FRAMES(), 1);
	iso_expect_dead(0);
}

/*
 * AKX after a timeout R(NAK): the I-block again, same number (Req 16.2.5.3
 * SHALL). The card lost the reader's first I-block: R(NAK)(0) gets R(ACK)(1)
 * (Req 16.2.5.10).
 */
DTEST(digital_isodep_recovery, test_send_akx_after_timeout_nak)
{
	const struct isodep_card_fault deaf = {
		.on = ISODEP_CARD_ON_RX_I, .flags = ISODEP_CARD_F_DEAF, .count = 1};
	uint32_t from;

	fresh();
	iso_fault(0, &deaf);
	from = iso_log_count(0);
	iso_apps[0].len = 1;
	zassert_ok(iso_xchg((const uint8_t[]){1}, 1, rx, sizeof(rx), NULL, K_SECONDS(3)));
	zassert_equal(iso_log_count(0) - from, 5);
	zassert_equal(iso_log_at(0, from + 1)->bytes[0], 0xB2, "R(NAK)(0)");
	zassert_equal(iso_log_at(0, from + 2)->bytes[0], 0xA3, "the card's R(ACK)(1)");
	zassert_equal(iso_log_at(0, from + 3)->bytes[0], 0x02, "I(0) again");
	zassert_equal(iso_log_at(0, from + 3)->bytes[1], 1);
	zassert_equal(iso_log_at(0, from + 4)->bytes[0], 0x02);
	expect_retransmissions(0xB2, DOC_FWT_FC(4));
}

/* AKX three times: the I-block was sent 3 times, then a Semantic Error (Req 16.2.5.4). */
DTEST(digital_isodep_recovery, test_send_akx_three_sends)
{
	const struct isodep_card_fault deaf = {
		.on = ISODEP_CARD_ON_RX_I, .flags = ISODEP_CARD_F_DEAF, .count = 3};

	fresh();
	iso_fault(0, &deaf);
	zassert_equal(xchg(1, 1), -EPROTO);
	zassert_equal(IBLOCKS(), 3, "I-block sends");
	zassert_equal(NAKS(), 3, "R(NAK) after each timeout");
	zassert_equal(FRAMES(), 6);
	iso_expect_dead(0);
}

/*
 * AKX not after a timeout R(NAK): the I-block again too (Req 16.2.5.3 MAY).
 * The card that checks numbers (check_bn) ignores the repeated I(0); the
 * timeout R(NAK)(0) then gets its I-block again (Req 16.2.5.9).
 */
DTEST(digital_isodep_recovery, test_send_akx_not_after_nak)
{
	const struct isodep_card_fault f = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_RACK, .bn = 1};
	uint32_t from;

	fresh();
	iso_cfg[0].check_bn = true;
	iso_fault(0, &f);
	from = iso_log_count(0);
	zassert_ok(xchg(1, 2));
	zassert_equal(iso_log_at(0, from + 1)->bytes[0], 0xA3, "the wrong R(ACK)");
	zassert_equal(iso_log_at(0, from + 2)->bytes[0], 0x02, "I(0) again, same number");
	zassert_equal(iso_stats(0)->bn_noncompliant, 1);
	zassert_equal(iso_log_at(0, from + 3)->bytes[0], 0xB2);
	zassert_equal(FRAMES(), 3);
}

/*
 * NAK from the card (Req 16.2.5.6), and S(DESELECT) in an exchange: the card
 * sends S(DESELECT) only as the response to the reader's request (Req
 * 16.2.7.2), so here it comes when it cannot be expected, a Semantic Error,
 * hence a Protocol Error (section 1.11; Req 16.2.6.4): -EPROTO.
 */
DTEST(digital_isodep_recovery, test_send_nak_and_deselect)
{
	fresh();
	fault_on_blocks(ISODEP_CARD_F_RNAK, BIT(0));
	zassert_equal(xchg(1, 1), -EPROTO);
	zassert_equal(FRAMES(), 1);
	iso_expect_dead(0);
	fresh();
	fault_on_blocks(ISODEP_CARD_F_DESELECT, BIT(0));
	zassert_equal(xchg(1, 1), -EPROTO);
	zassert_equal(FRAMES(), 1);
	iso_expect_dead(0);
}

/*
 * PE: coding errors of nfcs_dig_isodep_block_parse() in the card's answer
 * (Syntax Errors, Reqs 1.9.3.4, 1.9.3.6), WTXM 0 and 60 to 63 (Req
 * 16.2.2.8), a frame longer than FSD (Req 14.6.1.4): -EPROTO at once (Req
 * 16.2.6.4), nothing more sent. The S-blocks with a wrong Fixed Value
 * (Table 77) are S(WTX) requests otherwise: a reader that ignored the Fixed
 * Value would answer with an S(WTX) response.
 */
DTEST(digital_isodep_recovery, test_send_protocol_errors)
{
	static const struct {
		const char *what;
		uint32_t flags;
		uint8_t pcb;
		uint8_t wtxm;
		size_t ans;
	} cases[] = {
		/* The first INF byte, 07h, read as the DID field: DID 7. */
		{"DID bit, DID 7", ISODEP_CARD_F_PCB, 0x0A, 0, 1},
		{"DID bit, no DID field", ISODEP_CARD_F_PCB, 0x0A, 0, 0},
		{"NAD bit, no NAD field", ISODEP_CARD_F_PCB, 0x06, 0, 0},
		{"type 01b", ISODEP_CARD_F_PCB, 0x42, 0, 1},
		{"S 01b", ISODEP_CARD_F_PCB, 0xD2, 0, 0},
		{"S 10b", ISODEP_CARD_F_PCB, 0xE2, 0, 0},
		{"I b6 1", ISODEP_CARD_F_PCB, 0x22, 0, 1},
		{"I b2 0", ISODEP_CARD_F_PCB, 0x00, 0, 1},
		{"R b6 0", ISODEP_CARD_F_PCB, 0x82, 0, 0},
		{"R with INF", ISODEP_CARD_F_PCB, 0xA3, 0, 1},
		{"S(WTX) b3 1", ISODEP_CARD_F_WTX | ISODEP_CARD_F_PCB, 0xF6, 1, 1},
		{"S(WTX) b2 0", ISODEP_CARD_F_WTX | ISODEP_CARD_F_PCB, 0xF0, 1, 1},
		{"S(WTX) b1 1", ISODEP_CARD_F_WTX | ISODEP_CARD_F_PCB, 0xF3, 1, 1},
		{"S(WTX) without INF", ISODEP_CARD_F_PCB, 0xF2, 0, 0},
		/* Table 79: one INF byte. The first of the two would be WTXM 7, valid. */
		{"S(WTX) with two INF bytes", ISODEP_CARD_F_PCB, 0xF2, 0, 2},
		{"S(DESELECT) with INF", ISODEP_CARD_F_PCB, 0xC2, 0, 1},
		{"WTXM 0", ISODEP_CARD_F_WTX, 0, 0, 1},
		{"WTXM 60", ISODEP_CARD_F_WTX, 0, 60, 1},
		{"WTXM 63", ISODEP_CARD_F_WTX, 0, 63, 1},
		{"longer than FSD", ISODEP_CARD_F_LONG, 0, 0, 253},
	};

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
						    .flags = cases[k].flags,
						    .pcb = cases[k].pcb,
						    .wtxm = cases[k].wtxm,
						    .extra = 1};

		fresh();
		iso_fault(0, &f);
		zassert_equal(xchg(1, cases[k].ans), -EPROTO, "%s", cases[k].what);
		zassert_equal(FRAMES(), 1, "%s: a frame after the Protocol Error", cases[k].what);
		iso_expect_dead(0);
	}
}

/*
 * TE: R(NAK)(bn) for each (Req 16.2.6.3), at most 3 in a row, the first and
 * two more (digital_isodep.h, Retries: CHOSEN, 3 in all), then -EBADMSG,
 * the Unrecoverable Transmission Exception.
 */
DTEST(digital_isodep_recovery, test_send_transmission_errors)
{
	static const uint32_t kinds[] = {ISODEP_CARD_F_CRC, ISODEP_CARD_F_PARITY};

	for (size_t k = 0; k < ARRAY_SIZE(kinds); k++) {
		for (uint32_t n = 1; n <= 4; n++) {
			fresh();
			fault_on_blocks(kinds[k], BIT_MASK(n));
			zassert_equal(xchg(1, 3), n < 4 ? 0 : -EBADMSG, "%u damaged", n);
			zassert_equal(NAKS(), MIN(n, 3), "%u damaged: R(NAK)s", n);
			zassert_equal(count(0xFF, 0xB2, 1), MIN(n, 3), "R(NAK)(0)");
			zassert_equal(FRAMES(), 1 + MIN(n, 3));
			expect_retransmissions(0xB2, DOC_FWT_FC(4));
			if (n == 4) {
				iso_expect_dead(0);
			}
		}
	}
}

/*
 * The KNOWN DEPARTURE from Digital 2.3 Req 4.1.1.1 (digital_isodep.h, EMD):
 * a damaged frame of fewer than 4 bytes (2 bytes; 2 bytes and 3 bits; 1
 * byte; 3 bytes) is answered with R(NAK) too, where Req 4.1.1.1 has it
 * ignored. A damaged frame of 4 bytes or more gets the R(NAK) of Req
 * 16.2.6.3 (test_send_transmission_errors).
 */
DTEST(digital_isodep_recovery, test_send_short_damaged_departure)
{
	static const uint8_t cut[][2] = {{2, 0}, {2, 3}, {1, 0}, {3, 0}};

	for (size_t k = 0; k < ARRAY_SIZE(cut); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
						    .flags = ISODEP_CARD_F_SHORT,
						    .count = 1,
						    .cut_bytes = cut[k][0],
						    .cut_bits = cut[k][1]};

		fresh();
		iso_fault(0, &f);
		zassert_ok(xchg(1, 3), "cut %u+%u", cut[k][0], cut[k][1]);
		zassert_equal(NAKS(), 1, "cut %u+%u: R(NAK) (KNOWN DEPARTURE)", cut[k][0],
			      cut[k][1]);
	}
}

/*
 * TO: R(NAK) after the full wait (Req 16.2.6.5), at most 3 in a row (the
 * first and two more, CHOSEN in digital_isodep.h), then -ETIMEDOUT, the
 * Unrecoverable Timeout Exception.
 */
DTEST(digital_isodep_recovery, test_send_timeouts)
{
	for (uint32_t n = 1; n <= 4; n++) {
		fresh();
		fault_on_blocks(ISODEP_CARD_F_SILENT, BIT_MASK(n));
		zassert_equal(xchg(1, 3), n < 4 ? 0 : -ETIMEDOUT, "%u silent", n);
		zassert_equal(NAKS(), MIN(n, 3), "%u silent: R(NAK)s", n);
		zassert_equal(FRAMES(), 1 + MIN(n, 3));
		expect_retransmissions(0xB2, DOC_FWT_FC(4));
		if (n == 4) {
			iso_expect_dead(0);
		}
	}
	/* A late answer, past FWT + Delta FWT_T4AT + Delta T_T4AT,POLL: a timeout too. */
	fresh();
	{
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
						    .flags = ISODEP_CARD_F_LATE,
						    .count = 4,
						    .late_fc = DOC_FWT_FC(4) + DOC_DFWT_FC +
							       DOC_DTPOLL_FC};

		iso_fault(0, &f);
	}
	zassert_equal(xchg(1, 3), -ETIMEDOUT);
	zassert_equal(NAKS(), 3);
	iso_expect_dead(0);
}

/*
 * Mixed runs share kNAK; the code is the last error's (digital_isodep.h,
 * CHOSEN: section 16.2.6 does not say which).
 */
DTEST(digital_isodep_recovery, test_send_mixed)
{
	const struct isodep_card_fault crc03 = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_CRC, .pattern = BIT(0) | BIT(3)};
	const struct isodep_card_fault silent12 = {.on = ISODEP_CARD_ON_BLOCK,
						   .flags = ISODEP_CARD_F_SILENT,
						   .pattern = BIT(1) | BIT(2)};
	const struct isodep_card_fault crc12 = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_CRC, .pattern = BIT(1) | BIT(2)};
	const struct isodep_card_fault silent03 = {.on = ISODEP_CARD_ON_BLOCK,
						   .flags = ISODEP_CARD_F_SILENT,
						   .pattern = BIT(0) | BIT(3)};

	fresh();
	iso_fault(0, &crc03);
	iso_fault2(0, &silent12);
	zassert_equal(xchg(1, 3), -EBADMSG, "TE, TO, TO, TE");
	zassert_equal(NAKS(), 3);
	iso_expect_dead(0);
	fresh();
	iso_fault(0, &silent03);
	iso_fault2(0, &crc12);
	zassert_equal(xchg(1, 3), -ETIMEDOUT, "TO, TE, TE, TO");
	zassert_equal(NAKS(), 3);
	iso_expect_dead(0);
}

/*
 * TO after an S(WTX) response, the card's next block lost: R(NAK) (Req
 * 16.2.6.5), and the card sends its block again (Req 16.2.5.9: its last
 * block is the I-block, sent after it got the S(WTX) response).
 */
DTEST(digital_isodep_recovery, test_send_timeout_after_wtx)
{
	fresh();
	iso_cfg[0].wtx_answer = 1;
	iso_cfg[0].wtxm[0] = 2;
	iso_cfg[0].wtxm_len = 1;
	fault_on_blocks(ISODEP_CARD_F_SILENT, BIT(1));
	zassert_ok(xchg(1, 3));
	zassert_equal(NAKS(), 1);
	zassert_equal(FRAMES(), 3, "I-block, S(WTX) response, R(NAK)");
	expect_retransmissions(0xB2, nfcs_dig_isodep_fwt_temp_fc(DOC_FWT_FC(4), 2));
}

/*
 * kWTX: three Timeout Errors after S(WTX) responses, with no Valid I-block
 * or R(ACK) between, end the call with -ETIMEDOUT (Req 16.2.6.5,
 * nISODEP,RETRY,WTX = 2; digital_isodep.h counts every such Timeout Error,
 * CHOSEN), although each S(WTX) clears kNAK. The card here sends S(WTX)
 * before each retransmission (wtx_resend, a fault switch against Req
 * 16.2.5.7), so each response answers a new request.
 */
DTEST(digital_isodep_recovery, test_send_kwtx)
{
	fresh();
	iso_cfg[0].wtx_answer = 1;
	iso_cfg[0].wtx_resend = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	fault_on_blocks(ISODEP_CARD_F_SILENT, BIT(1) | BIT(3) | BIT(5));
	zassert_equal(xchg(1, 3), -ETIMEDOUT);
	zassert_equal(iso_stats(0)->wtx_responses, 3);
	zassert_equal(NAKS(), 2);
	iso_expect_dead(0);
}

/*
 * Only a Timeout Error after an S(WTX) response counts towards the three of
 * Req 16.2.6.5; one after the reader's I-block or R(NAK) does not. The card
 * (wtx_resend) sends S(WTX) before each retransmission; answers 0, 2, 4 and
 * the S(WTX) request 5 are lost: Timeout Errors after I(0), after two S(WTX)
 * responses, and after an R(NAK). Two follow S(WTX) responses: the exchange
 * goes on. The fourth R(NAK) finds the lost request still pending, its last
 * block, so it gets that S(WTX) request again (Req 16.2.5.9), and the third
 * response gets the block. The Timeout Error after the R(NAK) does not count.
 */
DTEST(digital_isodep_recovery, test_send_kwtx_counts_only_after_wtx)
{
	fresh();
	iso_cfg[0].wtx_resend = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	fault_on_blocks(ISODEP_CARD_F_SILENT, BIT(0) | BIT(2) | BIT(4) | BIT(5));
	zassert_ok(xchg(1, 3), "two Timeout Errors after S(WTX) responses ended the exchange");
	zassert_equal(NAKS(), 4, "an R(NAK) after each Timeout Error");
	zassert_equal(iso_stats(0)->wtx_responses, 3);
	zassert_equal(WTXRS(), 3);
	for (size_t i = 0; i < 3; i++) {
		zassert_equal(rx[i], iso_pattern(0, i));
	}
}

/*
 * A Valid R(ACK) between them restarts the count too (digital_isodep.h), and
 * the I-block sent again for it is an I-block, not an S(WTX) response: a
 * Timeout Error after it does not count. The card checks block numbers
 * (check_bn) and sends S(WTX) before each answer and retransmission. One
 * Timeout Error after an S(WTX) response; then R(ACK)(1) in place of the
 * answer (AKX), so I(0) again, which the card ignores (Timeout Error after
 * an I-block); then two more after S(WTX) responses: the answer comes.
 */
DTEST(digital_isodep_recovery, test_send_kwtx_cleared_by_r_block)
{
	const struct isodep_card_fault rack = {.on = ISODEP_CARD_ON_BLOCK,
					       .flags = ISODEP_CARD_F_RACK,
					       .bn = 1,
					       .pattern = BIT(3)};

	fresh();
	iso_cfg[0].check_bn = true;
	iso_cfg[0].wtx_answer = 1;
	iso_cfg[0].wtx_resend = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	fault_on_blocks(ISODEP_CARD_F_SILENT, BIT(1) | BIT(5) | BIT(7));
	iso_fault2(0, &rack);
	zassert_ok(xchg(1, 3), "the card's R(ACK) did not restart the count");
	zassert_equal(IBLOCKS(), 2, "I(0) sent again after the R(ACK)");
	zassert_equal(iso_stats(0)->bn_noncompliant, 1, "the card ignored I(0) sent again");
	zassert_equal(NAKS(), 4);
	zassert_equal(iso_stats(0)->wtx_responses, 5);
	for (size_t i = 0; i < 3; i++) {
		zassert_equal(rx[i], iso_pattern(0, i));
	}
}

/*
 * A Valid S(WTX) clears kNAK (digital_isodep.h, CHOSEN): four Transmission
 * Errors, each after an S(WTX), recover.
 */
DTEST(digital_isodep_recovery, test_send_wtx_clears_knak)
{
	fresh();
	iso_cfg[0].wtx_resend = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	fault_on_blocks(ISODEP_CARD_F_CRC, BIT(0) | BIT(2) | BIT(4) | BIT(6));
	zassert_ok(xchg(1, 3));
	zassert_equal(NAKS(), 4);
	zassert_equal(iso_stats(0)->wtx_responses, 4);
}

/* --- Phase RECV (the card's chain: chunk 10, 30 bytes, 3 blocks) ------ */

static void fresh_chain(void)
{
	fresh();
	iso_cfg[0].chunk = 10;
}

/*
 * IVX in RECV: an I-block with the other number comes when it cannot be
 * expected, a Semantic Error, hence a Protocol Error (section 1.11; Req
 * 16.2.6.7): -EPROTO.
 */
DTEST(digital_isodep_recovery, test_recv_ivx)
{
	fresh_chain();
	fault_on_blocks(ISODEP_CARD_F_BN, BIT(1));
	zassert_equal(xchg(1, 30), -EPROTO);
	zassert_equal(FRAMES(), 2, "I-block, R(ACK)");
	iso_expect_dead(0);
}

/*
 * Any R-block and S(DESELECT) in RECV: after the reader's R(ACK) for a
 * chained block the card owes its next I-block (Req 16.2.5.11), so these come
 * when they cannot be expected, a Semantic Error, hence a Protocol Error
 * (section 1.11; Req 16.2.6.7; Req 16.2.5.6 for R(NAK)): -EPROTO.
 */
DTEST(digital_isodep_recovery, test_recv_r_blocks)
{
	static const struct {
		uint32_t flags;
		uint8_t bn;
	} cases[] = {
		{ISODEP_CARD_F_RACK, 0},     {ISODEP_CARD_F_RACK, 1}, {ISODEP_CARD_F_RNAK, 0},
		{ISODEP_CARD_F_DESELECT, 0}, {ISODEP_CARD_F_PCB, 0},
	};

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
						    .flags = cases[k].flags,
						    .bn = cases[k].bn,
						    .pcb = 0x1A,
						    .pattern = BIT(1)};

		fresh_chain();
		iso_fault(0, &f);
		zassert_equal(xchg(1, 30), -EPROTO, "case %u", (unsigned int)k);
		zassert_equal(FRAMES(), 2, "case %u", (unsigned int)k);
		iso_expect_dead(0);
	}
}

/*
 * TE in RECV after the R(ACK) for a chained block: that R(ACK) again (Req
 * 16.2.6.6), at most three in a row in all (digital_isodep.h, Fixed
 * choices: the same reading as for R(NAK), CHOSEN; nISODEP,RETRY,ACK 2 or 3
 * under either reading, within the 2 to 5 of Table 116). n damaged blocks in
 * a row, n from 1 to 4: up to 3 the answer comes whole after n R(ACK)s
 * again; the fourth ends the exchange with -EBADMSG after 3. Catches a limit
 * of 2 or of 4.
 */
DTEST(digital_isodep_recovery, test_recv_transmission_errors)
{
	for (uint32_t n = 1; n <= 4; n++) {
		fresh_chain();
		fault_on_blocks(ISODEP_CARD_F_CRC, BIT_MASK(n) << 1);
		zassert_equal(xchg(1, 30), n <= 3 ? 0 : -EBADMSG, "%u damaged", n);
		/* One R(ACK) per chained block received, and one per damaged block, up to 3. */
		zassert_equal(ACKS(), n <= 3 ? 2 + n : 1 + 3, "%u damaged: R(ACK)s", n);
		expect_retransmissions(0xA2, DOC_FWT_FC(4));
		if (n <= 3) {
			for (size_t i = 0; i < 30; i++) {
				zassert_equal(rx[i], iso_pattern(0, i));
			}
		} else {
			iso_expect_dead(0);
		}
	}
}

/*
 * TO in RECV: the R(ACK) again after the full wait (Req 16.2.6.8), at most
 * three in a row in all, as for TE; the fourth Timeout Error ends the
 * exchange with -ETIMEDOUT.
 */
DTEST(digital_isodep_recovery, test_recv_timeouts)
{
	for (uint32_t n = 1; n <= 4; n++) {
		fresh_chain();
		fault_on_blocks(ISODEP_CARD_F_SILENT, BIT_MASK(n) << 1);
		zassert_equal(xchg(1, 30), n <= 3 ? 0 : -ETIMEDOUT, "%u silent", n);
		zassert_equal(ACKS(), n <= 3 ? 2 + n : 1 + 3, "%u silent: R(ACK)s", n);
		expect_retransmissions(0xA2, DOC_FWT_FC(4));
		if (n > 3) {
			iso_expect_dead(0);
		}
	}
}

/* PE in RECV: -EPROTO (Req 16.2.6.7). */
DTEST(digital_isodep_recovery, test_recv_protocol_error)
{
	const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
					    .flags = ISODEP_CARD_F_PCB,
					    .pcb = 0x1E,
					    .pattern = BIT(2)};

	fresh_chain();
	iso_fault(0, &f);
	zassert_equal(xchg(1, 30), -EPROTO);
	zassert_equal(FRAMES(), 3);
	iso_expect_dead(0);
}

/*
 * A Valid S(WTX) request in RECV (digital_isodep.h, phase RECV, row WTX).
 * The card's second block is damaged five times; the card stands an S(WTX)
 * request in front of each retransmission (wtx_resend). The first error
 * follows the reader's R(ACK): the R(ACK) again (Req 16.2.6.6). Each later
 * one follows an S(WTX) response, so a block that does not indicate
 * chaining: R(NAK) (Req 16.2.6.3). Each request clears kNAK (CHOSEN), so four
 * R(NAK)s, more than the three a run allows, still end in the whole answer.
 * Card answers: block 1, block 2 (damaged: 1), then S(WTX) and block 2 in
 * turn (damaged: 3, 5, 7, 9), block 2 at 11. Catches R(ACK) after an S(WTX)
 * response, and a kNAK that a request does not clear. (The kACK = 0 of the
 * same row is not seen on air: after an S(WTX) response the reader is back
 * on the R(ACK) rows only through a chained I-block, which clears kACK.)
 */
DTEST(digital_isodep_recovery, test_recv_errors_after_wtx)
{
	fresh_chain();
	iso_cfg[0].wtx_resend = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	iso_cfg[0].chunk = 20;
	fault_on_blocks(ISODEP_CARD_F_CRC, BIT(1) | BIT(3) | BIT(5) | BIT(7) | BIT(9));
	zassert_ok(xchg(1, 30));
	zassert_equal(ACKS(), 2, "1 for the chaining block, 1 after the first error");
	zassert_equal(NAKS(), 4, "one after each error that follows an S(WTX) response");
	zassert_equal(WTXRS(), 5);
	for (size_t i = 0; i < 30; i++) {
		zassert_equal(rx[i], iso_pattern(0, i));
	}
}

/*
 * kWTX in RECV: three timeouts after S(WTX) responses (Req 16.2.6.5). Each is
 * answered with R(NAK), not R(ACK): the S(WTX) request is a block that does
 * not indicate chaining (Req 16.2.6.5; digital_isodep.h, phase RECV).
 */
DTEST(digital_isodep_recovery, test_recv_kwtx)
{
	fresh_chain();
	iso_cfg[0].wtx_next = 1;
	iso_cfg[0].wtx_resend = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	fault_on_blocks(ISODEP_CARD_F_SILENT, BIT(2) | BIT(4) | BIT(6));
	zassert_equal(xchg(1, 30), -ETIMEDOUT);
	zassert_equal(iso_stats(0)->wtx_responses, 3);
	zassert_equal(NAKS(), 2, "an R(NAK) after each of the first two");
	zassert_equal(ACKS(), 1, "the R(ACK) for the first chained block only");
	iso_expect_dead(0);
}

/*
 * A Valid I-block between them restarts the count of Req 16.2.6.5
 * (digital_isodep.h: kWTX cleared by a Valid I-block or R(ACK)). The card's
 * chain of 3 blocks, each block after an S(WTX) request (wtx_answer,
 * wtx_next, wtx_resend): one Timeout Error after an S(WTX) response before
 * the card's first block, then two before its second. Three in all, never
 * three in a row: the answer comes whole. Each Timeout Error after an S(WTX)
 * response is answered with R(NAK), in phase RECV too (Req 16.2.6.5).
 */
DTEST(digital_isodep_recovery, test_recv_kwtx_cleared_by_i_block)
{
	fresh_chain();
	iso_cfg[0].wtx_answer = 1;
	iso_cfg[0].wtx_next = 1;
	iso_cfg[0].wtx_resend = 1;
	iso_cfg[0].wtxm[0] = 1;
	iso_cfg[0].wtxm_len = 1;
	fault_on_blocks(ISODEP_CARD_F_SILENT, BIT(1) | BIT(5) | BIT(7));
	zassert_ok(xchg(1, 30), "the card's first I-block did not restart the count");
	zassert_equal(NAKS(), 3, "one before the first block, two before the second");
	zassert_equal(ACKS(), 2, "the R(ACK)s for the two chained blocks");
	for (size_t i = 0; i < 30; i++) {
		zassert_equal(rx[i], iso_pattern(0, i));
	}
}

/*
 * Mixed TE and TO in RECV share kACK, and the code is the last error's
 * (digital_isodep.h, CHOSEN): four errors in a row after the R(ACK), the
 * R(ACK) again after each of the first three, then the code of the fourth:
 * TE, TO, TO, TE gives -EBADMSG; TO, TE, TE, TO gives -ETIMEDOUT.
 */
DTEST(digital_isodep_recovery, test_recv_mixed)
{
	static const struct {
		uint32_t crc;
		uint32_t silent;
		int code;
	} cases[] = {
		{BIT(1) | BIT(4), BIT(2) | BIT(3), -EBADMSG},
		{BIT(2) | BIT(3), BIT(1) | BIT(4), -ETIMEDOUT},
	};

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		const struct isodep_card_fault crc = {.on = ISODEP_CARD_ON_BLOCK,
						      .flags = ISODEP_CARD_F_CRC,
						      .pattern = cases[k].crc};
		const struct isodep_card_fault silent = {.on = ISODEP_CARD_ON_BLOCK,
							 .flags = ISODEP_CARD_F_SILENT,
							 .pattern = cases[k].silent};

		fresh_chain();
		iso_fault(0, &crc);
		iso_fault2(0, &silent);
		zassert_equal(xchg(1, 30), cases[k].code, "case %u", (unsigned int)k);
		zassert_equal(ACKS(), 1 + 3, "case %u", (unsigned int)k);
		iso_expect_dead(0);
	}
}

/* The reader's own chain: a timeout on the card's R(ACK) is R(NAK); the R(ACK) again continues. */
DTEST(digital_isodep_recovery, test_send_chain_ack_lost)
{
	fresh();
	iso_cfg[0].ats.fsci = 8;
	fault_on_blocks(ISODEP_CARD_F_SILENT, BIT(0));
	zassert_ok(xchg(300, 5));
	zassert_equal(NAKS(), 1);
	zassert_equal(iso_stats(0)->retransmits, 1, "the card's R(ACK) again (Req 16.2.5.9)");
	zassert_equal(iso_apps[0].cmd_len, 300);
}

/* --- S(WTX) responses lost: Req 16.2.6.5 with a card that keeps it ------ */

/* The card is deaf to the reader's blocks of @p pattern (matches count every Valid reader block).
 */
static void deaf_rx(uint32_t pattern)
{
	const struct isodep_card_fault f = {
		.on = ISODEP_CARD_ON_RX, .flags = ISODEP_CARD_F_DEAF, .pattern = pattern};

	iso_fault(0, &f);
}

/*
 * Phase SEND. The card answers the I-block with an S(WTX) request; the
 * reader's S(WTX) response is lost @c lost times. Each time the reader waits
 * FWT_TEMP + Delta FWT_T4AT + Delta T_T4AT,POLL (the card stays silent),
 * sends R(NAK) (Req 16.2.6.5), and the card, whose last block is the
 * request, sends the same S(WTX) request again (Req 16.2.5.9). The reader
 * sends the response again at most nISODEP,RETRY,WTX = 2 times; a Timeout
 * Error after the last one raises the Unrecoverable Timeout Exception (Req
 * 16.2.6.5): with 2 lost the third response gets the answer, with 3 lost the
 * call returns -ETIMEDOUT with no third R(NAK). Catches a reader that sends
 * anything but R(NAK) there, that counts the resent responses wrong, or that
 * gives up before the second resend.
 */
DTEST(digital_isodep_recovery, test_send_wtx_response_lost)
{
	/* Valid reader blocks: 0 I(0), 1 S(WTX) response, 2 R(NAK), 3 response, ... */
	static const uint32_t lost[] = {BIT(1), BIT(1) | BIT(3), BIT(1) | BIT(3) | BIT(5)};

	for (size_t k = 0; k < ARRAY_SIZE(lost); k++) {
		uint32_t n = (uint32_t)k + 1U;
		uint32_t fwt_temp = nfcs_dig_isodep_fwt_temp_fc(DOC_FWT_FC(4), 2);

		fresh();
		iso_cfg[0].wtx_answer = 1;
		iso_cfg[0].wtxm[0] = 2;
		iso_cfg[0].wtxm_len = 1;
		deaf_rx(lost[k]);
		zassert_equal(xchg(1, 3), n < 3 ? 0 : -ETIMEDOUT, "%u responses lost", n);
		zassert_equal(WTXRS(), MIN(n + 1U, 3U), "%u lost: S(WTX) responses", n);
		zassert_equal(NAKS(), MIN(n, 2U), "%u lost: R(NAK)s", n);
		zassert_equal(count(0xFF, 0xB2, 1), MIN(n, 2U), "%u lost: R(NAK)(0)", n);
		zassert_equal(FRAMES(), 1 + MIN(n + 1U, 3U) + MIN(n, 2U));
		zassert_equal(iso_stats(0)->retransmits, MIN(n, 2U),
			      "the same S(WTX) request again");
		zassert_equal(iso_stats(0)->wtx_requests, 1, "a new S(WTX) request");
		for (uint32_t f = 1; f < FRAMES(); f += 2) {
			struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, f));

			zassert_equal(ev.bytes[0], 0xF2, "frame %u", f);
			zassert_equal(ev.bytes[1], 0x02, "frame %u: WTXM", f);
			zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(fwt_temp)),
				      "frame %u: wait %u fc", f, ev.nrt_fc);
		}
		expect_retransmissions(0xB2, fwt_temp);
		if (n < 3) {
			for (size_t i = 0; i < 3; i++) {
				zassert_equal(rx[i], iso_pattern(0, i));
			}
		} else {
			iso_expect_dead(0);
		}
	}
}

/*
 * Phase RECV, Req 16.2.6.5 (digital_isodep.h, phase RECV): after the reader's
 * R(ACK) for the card's first chained block, the card sends an S(WTX)
 * request, and the reader's response is lost. The Timeout Error that follows
 * is answered with R(NAK) with the reader's number, not R(ACK): the S(WTX)
 * request is a block that does not indicate chaining. The card sends the
 * request again, the second response gets its next block, the answer comes
 * whole. Three responses lost: -ETIMEDOUT, as in phase SEND. Catches a
 * reader that still sends R(ACK) there (the reading of Digital 1.0).
 */
DTEST(digital_isodep_recovery, test_recv_wtx_response_lost)
{
	/* Valid reader blocks: 0 I(0), 1 R(ACK)(1), 2 S(WTX) response, 3 R(NAK)(1), ... */
	static const uint32_t lost[] = {BIT(2), BIT(2) | BIT(4) | BIT(6)};

	for (size_t k = 0; k < ARRAY_SIZE(lost); k++) {
		bool all = k == 1;
		struct st25r3916_emul_air_event ev;

		fresh_chain();
		iso_cfg[0].wtx_next = 1;
		iso_cfg[0].wtxm[0] = 1;
		iso_cfg[0].wtxm_len = 1;
		deaf_rx(lost[k]);
		zassert_equal(xchg(1, 30), all ? -ETIMEDOUT : 0, "case %u", (unsigned int)k);
		ev = test_air(iso_air_frame(mark, 1));
		zassert_equal(ev.bytes[0], 0xA3, "R(ACK)(1) for the first chained block");
		ev = test_air(iso_air_frame(mark, 2));
		zassert_equal(ev.bytes[0], 0xF2, "the S(WTX) response");
		ev = test_air(iso_air_frame(mark, 3));
		zassert_equal(ev.bytes[0], 0xB3, "after the Timeout Error: %02x, not R(NAK)(1)",
			      ev.bytes[0]);
		zassert_equal(count(0xFF, 0xB3, 1), all ? 2 : 1, "R(NAK)(1)s");
		zassert_equal(WTXRS(), all ? 3 : 3, "S(WTX) responses");
		expect_retransmissions(0xB2, nfcs_dig_isodep_fwt_temp_fc(DOC_FWT_FC(4), 1));
		if (all) {
			zassert_equal(ACKS(), 1);
			iso_expect_dead(0);
		} else {
			/* Blocks 2 and 3 each after an S(WTX) request: their own responses. */
			zassert_equal(ACKS(), 2, "the R(ACK)s for the two chained blocks");
			for (size_t i = 0; i < 30; i++) {
				zassert_equal(rx[i], iso_pattern(0, i));
			}
		}
	}
}

/*
 * The R(NAK)s after a Timeout Error that follows an S(WTX) response keep the
 * NAK limit (Req 16.2.6.5; at most 3 in a row, CHOSEN in digital_isodep.h),
 * in each phase: the response is lost and the card's request sent again is
 * lost after each R(NAK). Three R(NAK)s, then -ETIMEDOUT. Catches a reader
 * that sends R(ACK) in phase RECV, or that does not count these R(NAK)s.
 */
DTEST(digital_isodep_recovery, test_nak_limit_after_wtx_response)
{
	for (int recv = 0; recv <= 1; recv++) {
		/* The card's answers: in RECV the first chained block comes first. */
		const struct isodep_card_fault silent = {
			.on = ISODEP_CARD_ON_BLOCK,
			.flags = ISODEP_CARD_F_SILENT,
			.pattern = recv ? (BIT(2) | BIT(3) | BIT(4)) : (BIT(1) | BIT(2) | BIT(3))};
		uint8_t nak = recv ? 0xB3 : 0xB2;

		if (recv) {
			fresh_chain();
			iso_cfg[0].wtx_next = 1;
			deaf_rx(BIT(2));
		} else {
			fresh();
			iso_cfg[0].wtx_answer = 1;
			deaf_rx(BIT(1));
		}
		iso_cfg[0].wtxm[0] = 1;
		iso_cfg[0].wtxm_len = 1;
		iso_fault2(0, &silent);
		zassert_equal(xchg(1, recv ? 30 : 3), -ETIMEDOUT, "phase %s",
			      recv ? "RECV" : "SEND");
		zassert_equal(count(0xFF, nak, 1), 3, "phase %s: R(NAK)s", recv ? "RECV" : "SEND");
		zassert_equal(NAKS(), 3);
		zassert_equal(ACKS(), recv ? 1 : 0);
		zassert_equal(WTXRS(), 1);
		zassert_equal(FRAMES(), recv ? 6 : 5);
		iso_expect_dead(0);
	}
}

/*
 * The Fixed Values of an R-block (Table 76: b6 1, b3 0, b2 1), wrong in the
 * card's R(ACK) to the reader's first chaining block, with the reader's
 * number: a Syntax Error (Req 1.9.3.4), so -EPROTO (Req 16.2.6.4), nothing
 * more sent. A reader that ignored them would take an R(ACK) with its number
 * and send the next block of its chain.
 */
DTEST(digital_isodep_recovery, test_send_r_block_fixed_values)
{
	static const uint8_t pcbs[] = {0x82, 0xA6, 0xA0};

	for (size_t k = 0; k < ARRAY_SIZE(pcbs); k++) {
		const struct isodep_card_fault f = {
			.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_PCB, .pcb = pcbs[k]};

		fresh();
		iso_fault(0, &f);
		zassert_equal(xchg(300, 1), -EPROTO, "PCB %02x", pcbs[k]);
		zassert_equal(FRAMES(), 1, "PCB %02x: the chain went on", pcbs[k]);
		iso_expect_dead(0);
	}
}
