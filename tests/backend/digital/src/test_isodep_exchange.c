/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 14.6, 14.8, 16.1, 16.2.2 to
 *          16.2.5, 16.3.2 and B.7 (Figure 38; Tables 60, 75 to 80, 114)
 */

/*
 * Exchanges without errors through the backend: sizes against FSC and FSD,
 * chaining each way, the blocks on air byte for byte (block numbers by the
 * header's INFERRED reading), S(WTX), answers at and over rx_cap, and card
 * blocks that carry a DID or a NAD field.
 */

#include <string.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id7[] = {0x04, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66};

ZTEST_SUITE(digital_isodep_exchange, NULL, NULL, iso_before, iso_after, NULL);

static uint8_t cmd[1100];
static uint8_t rx[1100];

static void fill_cmd(size_t n, uint8_t seed)
{
	for (size_t i = 0; i < n; i++) {
		cmd[i] = (uint8_t)(i * 3U + seed);
	}
}

static void expect_answer(size_t len)
{
	for (size_t i = 0; i < len; i++) {
		zassert_equal(rx[i], iso_pattern(0, i), "answer byte %u", (unsigned int)i);
	}
}

/*
 * Command and answer of 1 byte, one full block, one byte more (chaining),
 * the largest (512 for the command; 1024 for the answer), each way and
 * both, at FSC 256 and FSC 16, with FSD 256 for the card's blocks. The card
 * sees each command whole, in ceil(n / INF_MAX(FSC)) I-blocks, each chaining
 * block FSC long; the reader acknowledges every chaining card block once.
 */
DTEST(digital_isodep_exchange, test_sizes)
{
	static const uint8_t fscis[] = {8, 0};

	for (size_t f = 0; f < ARRAY_SIZE(fscis); f++) {
		uint16_t fsc = doc_frame_size[fscis[f]];
		const size_t cmd_sizes[] = {1, NFCS_DIG_ISODEP_INF_MAX(fsc),
					    NFCS_DIG_ISODEP_INF_MAX(fsc) + 1, 512};
		const size_t ans_sizes[] = {0, 1, 253, 254, 1024};

		iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
		iso_cfg[0].ats.fsci = fscis[f];
		iso_activate_be(id7, sizeof(id7));
		for (size_t c = 0; c < ARRAY_SIZE(cmd_sizes); c++) {
			for (size_t a = 0; a < ARRAY_SIZE(ans_sizes); a++) {
				size_t n = cmd_sizes[c];
				size_t got = 0;
				uint32_t i_before = iso_stats(0)->i_blocks;
				uint32_t ack_before = iso_stats(0)->r_ack;
				uint32_t ans_blocks =
					ans_sizes[a] <= 253 ? 1 : DIV_ROUND_UP(ans_sizes[a], 253);

				fill_cmd(n, (uint8_t)(c + a));
				iso_apps[0].len = ans_sizes[a];
				zassert_ok(iso_xchg(cmd, n, rx, sizeof(rx), &got, K_SECONDS(5)),
					   "FSC %u, command %u, answer %u", fsc, (unsigned int)n,
					   (unsigned int)ans_sizes[a]);
				zassert_equal(got, ans_sizes[a]);
				expect_answer(got);
				zassert_equal(iso_apps[0].cmd_len, n);
				zassert_mem_equal(iso_apps[0].cmd, cmd, n);
				zassert_equal(iso_stats(0)->i_blocks - i_before,
					      DIV_ROUND_UP(n, NFCS_DIG_ISODEP_INF_MAX(fsc)),
					      "command blocks");
				zassert_equal(iso_stats(0)->r_ack - ack_before, ans_blocks - 1,
					      "R(ACK)s for the answer");
			}
		}
		zassert_equal(iso_stats(0)->chain_len_bad, 0, "Req 16.2.3.2");
		zassert_equal(iso_stats(0)->empty_last, 0, "Req 16.2.3.4");
		zassert_equal(iso_stats(0)->fsc_over, 0, "Req 14.6.2.9");
		zassert_equal(iso_stats(0)->longest_rx, fsc);
		zassert_equal(iso_stats(0)->proto_errors + iso_stats(0)->tx_errors, 0);
		zassert_equal(iso_stats(0)->retransmits, 0);
		test_stop();
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
	}
}

/*
 * The card's blocks of other sizes: 1 INF byte each, and an empty first
 * chaining block (a card that breaks Req 16.2.3.3; the reader takes it,
 * CHOSEN).
 */
DTEST(digital_isodep_exchange, test_card_block_sizes)
{
	size_t got = 0;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].chunk = 1;
	iso_activate_be(id7, sizeof(id7));
	iso_apps[0].len = 40;
	zassert_ok(iso_xchg((const uint8_t[]){0x10}, 1, rx, sizeof(rx), &got, K_SECONDS(2)));
	zassert_equal(got, 40);
	expect_answer(40);
	zassert_equal(iso_stats(0)->r_ack, 39);
	iso_cfg[0].empty_first_chain = true;
	iso_cfg[0].chunk = 100;
	iso_apps[0].len = 150;
	zassert_ok(iso_xchg((const uint8_t[]){0x11}, 1, rx, sizeof(rx), &got, K_SECONDS(2)),
		   "an empty chaining card I-block (CHOSEN: accepted)");
	zassert_equal(got, 150);
	expect_answer(150);
}

/*
 * A short session byte for byte, FSC 16, chunk 2 in the fourth exchange:
 * the four exchanges of digital_isodep.h's block numbering (isodep_poll.md
 * section 7.4, a digest). PCBs from Tables 75 and 76; CRC_A right on every
 * frame.
 */
DTEST(digital_isodep_exchange, test_session_on_air)
{
	const struct iso_frame want[] = {
		/* 1: I(0) -> I(0). */
		ISO_R(0x02, 0xAA),
		ISO_C(0x02, 0xAA),
		/* 2: I(1) -> I(1). */
		ISO_R(0x03, 0xBB),
		ISO_C(0x03, 0xBB),
		/* 3: I(0) chaining, FSC long -> R(ACK)(0); I(1) -> I(1) with the whole echo. */
		ISO_R(0x12, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13),
		ISO_C(0xA2),
		ISO_R(0x03, 14),
		ISO_C(0x03, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14),
		/* 4: I(0) -> I(0) chaining; R(ACK)(1) -> I(1). */
		ISO_R(0x02, 0x21, 0x22, 0x23, 0x24),
		ISO_C(0x12, 0x21, 0x22),
		ISO_R(0xA3),
		ISO_C(0x03, 0x23, 0x24),
	};
	const uint8_t c3[14] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
	uint32_t from;
	uint32_t mark;
	size_t got;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = 0;
	iso_activate_be(id7, sizeof(id7));
	from = iso_log_count(0);
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0xAA}, 1, rx, sizeof(rx), &got, K_MSEC(100)));
	zassert_ok(iso_xchg((const uint8_t[]){0xBB}, 1, rx, sizeof(rx), &got, K_MSEC(100)));
	zassert_ok(iso_xchg(c3, sizeof(c3), rx, sizeof(rx), &got, K_MSEC(100)));
	zassert_equal(got, sizeof(c3));
	iso_cfg[0].chunk = 2;
	zassert_ok(iso_xchg((const uint8_t[]){0x21, 0x22, 0x23, 0x24}, 4, rx, sizeof(rx), &got,
			    K_MSEC(100)));
	zassert_equal(got, 4);
	zassert_mem_equal(rx, ((const uint8_t[]){0x21, 0x22, 0x23, 0x24}), 4);
	iso_expect_log(0, from, want, ARRAY_SIZE(want));
	/* The reader's frames on air: each with CRC_A added by the chip, FDT_A,POLL,MIN apart. */
	zassert_equal(iso_air_frames(mark), 6);
	for (uint32_t k = 0; k < 6; k++) {
		struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, k));

		zassert_true(ev.tx_crc, "frame %u", k);
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX, "frame %u", k);
	}
	test_check_timing(mark);
}

/*
 * S(WTX) once and several times before the answer, before an R(ACK), before
 * a chained block: the reader answers each with the same WTXM and power bits
 * 00b (Reqs 16.2.2.12, Table 80; the card refuses anything else, Reqs
 * 16.2.2.7, 16.2.2.13); after each response the no-response time is
 * FWT_TEMP + Delta FWT_T4AT + Delta T_T4AT,POLL - margin (Req 16.3.2.1), and
 * an answer that comes after FWT but within FWT_TEMP is taken.
 */
DTEST(digital_isodep_exchange, test_wtx)
{
	static const uint8_t runs[][3] = {{2, 0, 0}, {1, 5, 59}};
	size_t got;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = 0;
	iso_cfg[0].ats.fwi = 2;
	iso_activate_be(id7, sizeof(id7));
	for (size_t r = 0; r < ARRAY_SIZE(runs); r++) {
		uint8_t count = runs[r][1] == 0 ? 1 : 3;
		uint32_t mark = test_air_count();
		uint32_t from = iso_log_count(0);

		memset(iso_cfg[0].wtxm, 0, sizeof(iso_cfg[0].wtxm));
		memcpy(iso_cfg[0].wtxm, runs[r], count);
		iso_cfg[0].wtxm_len = count;
		iso_cfg[0].wtx_answer = count;
		/* The answer comes after FWT, inside the last FWT_TEMP. */
		iso_cfg[0].wtx_delay_fc = DOC_FWT_FC(2) * runs[r][count - 1] - 2000;
		iso_cfg[0].wtx_power = r == 1 ? 1 : 0;
		zassert_ok(iso_xchg((const uint8_t[]){0x77}, 1, rx, sizeof(rx), &got, K_SECONDS(2)),
			   "run %u", (unsigned int)r);
		zassert_equal(got, 1);
		zassert_equal(iso_stats(0)->wtx_responses, iso_stats(0)->wtx_requests);
		zassert_equal(iso_air_frames(mark), 1 + count);
		for (uint8_t w = 0; w < count; w++) {
			struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, 1 + w));
			const struct isodep_card_log_entry *e = iso_log_at(0, from + 2 + 2 * w);

			zassert_false(e->tx);
			zassert_equal(e->len, 4);
			zassert_equal(e->bytes[0], 0xF2, "S(WTX) response PCB");
			zassert_equal(e->bytes[1], runs[r][w], "WTXM %u, power 00b", e->bytes[1]);
			zassert_equal(ev.nrt_fc,
				      iso_chip_nrt(TEST_ISO_WAIT_FC(nfcs_dig_isodep_fwt_temp_fc(
					      DOC_FWT_FC(2), runs[r][w]))),
				      "WTXM %u: no-response %u", runs[r][w], ev.nrt_fc);
			iso_expect_mask(&ev, iso_last_bit(e->bytes, 2));
		}
		test_check_timing(mark);
	}
	iso_cfg[0].wtx_answer = 0;
	iso_cfg[0].wtx_delay_fc = 0;

	/* Before the R(ACK) to a chaining command block, and before a chained answer block. */
	iso_cfg[0].wtx_rack = 1;
	iso_cfg[0].wtx_next = 2;
	iso_cfg[0].wtxm[0] = 3;
	iso_cfg[0].wtxm_len = 1;
	iso_cfg[0].chunk = 10;
	fill_cmd(30, 5);
	iso_apps[0].len = 25;
	zassert_ok(iso_xchg(cmd, 30, rx, sizeof(rx), &got, K_SECONDS(2)));
	zassert_equal(got, 25);
	expect_answer(25);
	/* 2 chaining command blocks, 1 S(WTX) each; 2 further answer blocks, 2 S(WTX) each. */
	zassert_equal(iso_stats(0)->wtx_requests, 1 + 3 + 2 + 4);
	zassert_equal(iso_stats(0)->wtx_responses, iso_stats(0)->wtx_requests);
}

/* FWT_TEMP cut to 4096 x 2^14 (CHOSEN; Req 16.2.2.10): FWI 10, WTXM 59. */
DTEST(digital_isodep_exchange, test_wtx_cut)
{
	uint32_t mark;
	size_t got;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fwi = 10;
	iso_cfg[0].wtx_answer = 1;
	iso_cfg[0].wtxm[0] = 59;
	iso_cfg[0].wtxm_len = 1;
	iso_activate_be(id7, sizeof(id7));
	mark = test_air_count();
	/*
	 * A 100 ms timeout, far below the 4.97 s wait: the wait after the S(WTX)
	 * response is whole all the same (digital_isodep.h, Budget). The request
	 * comes at once, before the timeout, so the cut is all this checks.
	 */
	zassert_ok(iso_xchg((const uint8_t[]){0x01}, 1, rx, sizeof(rx), &got, K_MSEC(100)));
	zassert_equal(test_air(iso_air_frame(mark, 1)).nrt_fc,
		      iso_chip_nrt(TEST_ISO_WAIT_FC(DOC_FWT_FC(14))));
}

/*
 * An answer of exactly rx_cap is 0; one byte more is -EMSGSIZE after the
 * chain was followed to its end (every chaining block acknowledged), and the
 * next exchange is in step: -EMSGSIZE after a drained answer leaves the
 * session usable (digital_isodep.h, Session). The
 * same for a one-block answer.
 */
DTEST(digital_isodep_exchange, test_rx_cap)
{
	size_t got = 0;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].chunk = 20;
	iso_activate_be(id7, sizeof(id7));
	iso_apps[0].len = 100;
	zassert_ok(iso_xchg((const uint8_t[]){1}, 1, rx, 100, &got, K_SECONDS(2)));
	zassert_equal(got, 100);
	expect_answer(100);
	for (size_t k = 0; k < 2; k++) {
		uint32_t acks = iso_stats(0)->r_ack;
		uint32_t cmds = iso_stats(0)->commands;

		iso_apps[0].len = k == 0 ? 100 : 15;
		memset(rx, 0, sizeof(rx));
		zassert_equal(iso_xchg((const uint8_t[]){2}, 1, rx, iso_apps[0].len - 1, &got,
				       K_SECONDS(2)),
			      -EMSGSIZE);
		zassert_equal(iso_stats(0)->r_ack - acks, k == 0 ? 4 : 0, "chain followed");
		zassert_equal(rx[iso_apps[0].len - 1], 0, "a byte past rx_cap written");
		iso_apps[0].len = 7;
		zassert_ok(iso_xchg((const uint8_t[]){3}, 1, rx, sizeof(rx), &got, K_SECONDS(2)),
			   "the session ended after -EMSGSIZE");
		zassert_equal(got, 7);
		zassert_equal(iso_stats(0)->commands - cmds, 2);
		zassert_equal(iso_stats(0)->proto_errors, 0);
	}
}

/*
 * An answer longer than the 512 bytes a command may have, chained by the
 * card in blocks of FSD - 3 = 253 bytes (FSD 256): xfer.h bounds the answer
 * by rx_cap only. With rx_cap of the answer's length it arrives whole; with
 * rx_cap 512 it is -EMSGSIZE, nothing is written past rx_cap, the chain is
 * still followed to its end, and the session stays usable (xfer.h: an
 * answer that did not fit rx_cap leaves the target usable): a short
 * exchange and the long one again succeed.
 */
DTEST(digital_isodep_exchange, test_rx_cap_long)
{
	const size_t len = 700;
	/* ceil(700 / 253) = 3 card I-blocks, the first two chaining: 2 R(ACK)s. */
	const uint32_t acks_per_answer = 2;
	size_t got = 0;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_activate_be(id7, sizeof(id7));
	iso_apps[0].len = len;
	memset(rx, 0, sizeof(rx));
	zassert_ok(iso_xchg((const uint8_t[]){1}, 1, rx, len, &got, K_SECONDS(2)));
	zassert_equal(got, len);
	expect_answer(len);
	zassert_equal(iso_stats(0)->r_ack, acks_per_answer);

	memset(rx, 0, sizeof(rx));
	zassert_equal(iso_xchg((const uint8_t[]){2}, 1, rx, 512, &got, K_SECONDS(2)), -EMSGSIZE);
	zassert_equal(iso_stats(0)->r_ack, 2 * acks_per_answer, "chain not followed to its end");
	for (size_t i = 512; i < len; i++) {
		zassert_equal(rx[i], 0, "byte %u past rx_cap written", (unsigned int)i);
	}

	iso_apps[0].len = 7;
	zassert_ok(iso_xchg((const uint8_t[]){3}, 1, rx, sizeof(rx), &got, K_SECONDS(2)),
		   "the session ended after -EMSGSIZE");
	zassert_equal(got, 7);
	iso_apps[0].len = len;
	zassert_ok(iso_xchg((const uint8_t[]){4}, 1, rx, sizeof(rx), &got, K_SECONDS(2)));
	zassert_equal(got, len);
	expect_answer(len);
	zassert_equal(iso_stats(0)->commands, 4);
	zassert_equal(iso_stats(0)->proto_errors + iso_stats(0)->tx_errors, 0);
	zassert_equal(iso_stats(0)->retransmits, 0);
}

/*
 * Once a card block does not fit, nothing more is copied (digital_isodep.h,
 * nfcs_dig_isodep_exchange(), "The answer"), not even a later block that
 * would fit what is left: blocks of 10, 10 and 5 bytes into rx_cap 15. The
 * first is copied, the second does not fit, the third would; rx[10] to
 * rx[14] keep what the caller put there.
 */
DTEST(digital_isodep_exchange, test_rx_cap_nothing_after_overflow)
{
	size_t got = 0;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].chunk = 10;
	iso_activate_be(id7, sizeof(id7));
	iso_apps[0].len = 25;
	memset(rx, 0xA5, sizeof(rx));
	zassert_equal(iso_xchg((const uint8_t[]){1}, 1, rx, 15, &got, K_SECONDS(2)), -EMSGSIZE);
	zassert_equal(iso_stats(0)->r_ack, 2, "chain not followed to its end");
	expect_answer(10);
	for (size_t i = 10; i < 15; i++) {
		zassert_equal(rx[i], 0xA5, "byte %u copied after the block that did not fit",
			      (unsigned int)i);
	}
}

/*
 * A card that chains without end does not hold the reader: the blocks of one
 * answer are at most rx_cap + 1 (every chaining block carries INF, Req
 * 16.2.3.3, so an answer that fits has at most rx_cap chaining blocks and a
 * last one). The chaining block that would be the next is not acknowledged: -EMSGSIZE,
 * the session dead (the card is inside its chain), nothing past rx_cap written.
 * 1-byte blocks, an answer of 1024 bytes, rx_cap 8: 8 R(ACK)s, 9 frames of the
 * reader on air.
 */
DTEST(digital_isodep_exchange, test_endless_chain_ends_at_the_cap)
{
	const size_t cap = 8;
	size_t got = 0;
	uint32_t mark;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].chunk = 1;
	iso_activate_be(id7, sizeof(id7));
	iso_apps[0].len = 1024;
	memset(rx, 0xA5, sizeof(rx));
	mark = test_air_count();
	zassert_equal(iso_xchg((const uint8_t[]){1}, 1, rx, cap, &got, K_SECONDS(5)), -EMSGSIZE);
	zassert_equal(iso_stats(0)->r_ack, cap, "R(ACK)s of the chain");
	zassert_equal(iso_air_frames(mark), 1 + cap, "frames of the reader");
	expect_answer(cap);
	for (size_t i = cap; i < 2 * cap; i++) {
		zassert_equal(rx[i], 0xA5, "byte %u past rx_cap written", (unsigned int)i);
	}
	iso_expect_dead(0);
}

/*
 * An answer that overflows rx_cap but ends within the cap of rx_cap + 1 blocks
 * is followed to its last block as before: rx_cap 4, 1-byte blocks, 5 bytes
 * is 5 blocks, the last without chaining. -EMSGSIZE, 4 R(ACK)s, nothing past
 * rx_cap written, and the session is usable (Req 16.2.3.1: every chaining
 * block was acknowledged); one more byte is 6 blocks and ends at the cap.
 */
DTEST(digital_isodep_exchange, test_overflowing_chain_is_ended)
{
	const size_t cap = 4;
	size_t got = 0;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].chunk = 1;
	iso_activate_be(id7, sizeof(id7));
	iso_apps[0].len = cap + 1;
	memset(rx, 0xA5, sizeof(rx));
	zassert_equal(iso_xchg((const uint8_t[]){1}, 1, rx, cap, &got, K_SECONDS(2)), -EMSGSIZE);
	zassert_equal(iso_stats(0)->r_ack, cap, "chain not followed to its end");
	expect_answer(cap);
	zassert_equal(rx[cap], 0xA5, "byte past rx_cap written");
	iso_apps[0].len = 3;
	zassert_ok(iso_xchg((const uint8_t[]){2}, 1, rx, sizeof(rx), &got, K_SECONDS(2)),
		   "the session ended after -EMSGSIZE");
	zassert_equal(got, 3);

	iso_apps[0].len = cap + 2;
	zassert_equal(iso_xchg((const uint8_t[]){3}, 1, rx, cap, &got, K_SECONDS(2)), -EMSGSIZE);
	iso_expect_dead(0);
}

/*
 * On 0, rx_last_bits is 0 (digital_isodep.h; xfer.h: a whole number of
 * bytes), whatever the caller left in it.
 */
DTEST(digital_isodep_exchange, test_rx_last_bits_cleared)
{
	struct nfcs_xfer x = {
		.tx = (const uint8_t[]){0x31},
		.tx_len = 1,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
		.rx_last_bits = 5,
	};

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_activate_be(id7, sizeof(id7));
	zassert_ok(BE_API->exchange(&test_be, &x));
	zassert_equal(x.rx_len, 1);
	zassert_equal(rx[0], 0x31);
	zassert_equal(x.rx_last_bits, 0, "rx_last_bits %u left as the caller set it",
		      x.rx_last_bits);
}

/*
 * K_FOREVER and K_NO_WAIT are refused at the entry with -EINVAL, nothing
 * sent and the session as it was (digital_isodep.h, checks; ARCHITECTURE-target
 * section 5, Timing): an exchange has a finite budget, so a card that never
 * ends its answer cannot hold the reader.
 */
DTEST(digital_isodep_exchange, test_forever_timeout_is_refused)
{
	const k_timeout_t bad[] = {K_FOREVER, K_NO_WAIT};
	size_t got = 0;
	uint32_t mark;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_activate_be(id7, sizeof(id7));
	mark = test_air_count();
	for (size_t k = 0; k < ARRAY_SIZE(bad); k++) {
		zassert_equal(iso_xchg((const uint8_t[]){0x33}, 1, rx, sizeof(rx), &got, bad[k]),
			      -EINVAL, "timeout %u", (unsigned int)k);
	}
	zassert_equal(iso_air_frames(mark), 0, "a frame went out");
	zassert_ok(iso_xchg((const uint8_t[]){0x34}, 1, rx, sizeof(rx), &got, K_MSEC(100)),
		   "the session ended after the refusal");
	zassert_equal(got, 1);
	zassert_equal(rx[0], 0x34);
}

/*
 * The first I-block is always sent, whatever the budget (digital_isodep.h,
 * Budget): with a timeout of one tick, a one-block command and a one-block
 * answer is 0, with the one frame on air.
 */
DTEST(digital_isodep_exchange, test_first_block_without_budget)
{
	size_t got = 0;
	uint32_t mark;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_activate_be(id7, sizeof(id7));
	mark = test_air_count();
	zassert_ok(iso_xchg((const uint8_t[]){0x32}, 1, rx, sizeof(rx), &got, K_TICKS(1)),
		   "the first I-block was not sent");
	zassert_equal(got, 1);
	zassert_equal(rx[0], 0x32);
	zassert_equal(iso_air_frames(mark), 1);
}

/* A zero-length answer to a command (Req 16.2.5.8: empty I-block): 0, rx_len 0. */
DTEST(digital_isodep_exchange, test_empty_answer)
{
	size_t got = 99;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_activate_be(id7, sizeof(id7));
	iso_apps[0].len = 0;
	zassert_ok(iso_xchg((const uint8_t[]){1}, 1, rx, sizeof(rx), &got, K_MSEC(100)));
	zassert_equal(got, 0);
}

/* --- DID and NAD fields in the card's blocks (Digital 2.3 section 16.1.2) - */

/* A fresh card with FSCI @p fsci, activated; returns the air mark. */
static uint32_t fresh_card(uint8_t fsci)
{
	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = fsci;
	iso_activate_be(id7, sizeof(id7));

	return test_air_count();
}

/*
 * A card I-block with a NAD field (PCB b3, Req 16.1.2.7): the NAD byte is
 * taken off and INF is what follows it, in a one-block answer and in every
 * block of a chained one. Catches a reader that refuses the block (-EPROTO,
 * as under Digital 1.0) or copies the NAD byte into the answer.
 */
DTEST(digital_isodep_exchange, test_card_nad)
{
	static const size_t lens[] = {3, 30};

	for (size_t k = 0; k < ARRAY_SIZE(lens); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
						    .flags = ISODEP_CARD_F_NAD,
						    .count = 20,
						    .nad = 0x5C};
		uint32_t mark = fresh_card(8);
		size_t got = 0;

		iso_cfg[0].chunk = 10;
		iso_apps[0].len = lens[k];
		iso_fault(0, &f);
		memset(rx, 0, sizeof(rx));
		zassert_ok(iso_xchg((const uint8_t[]){0x71}, 1, rx, sizeof(rx), &got, K_SECONDS(1)),
			   "answer of %u bytes", (unsigned int)lens[k]);
		zassert_equal(got, lens[k], "%u bytes", (unsigned int)got);
		expect_answer(lens[k]);
		zassert_equal(iso_air_frames(mark), 1 + (lens[k] > 10 ? 2 : 0));
		zassert_equal(iso_log_at(0, iso_log_count(0) - 1)->bytes[0] & 0x04, 0x04,
			      "the card sent no NAD");
	}
}

/*
 * A DID field naming DID 0 in every card block (PCB b4, Reqs 16.1.2.5,
 * 16.1.2.12): the card's R(ACK)s to the reader's chain, its S(WTX) request
 * and the blocks of its chained answer. The DID byte is taken off, its power
 * level indicator ignored (Req 16.1.2.15: 00b and 11b here), and the
 * exchange runs as without it: the same frames, the whole answer. Catches a
 * reader that refuses the field, keeps the byte in INF, or checks the power
 * level.
 */
DTEST(digital_isodep_exchange, test_card_did0)
{
	static const uint8_t dids[] = {0x00, 0xC0};

	for (size_t k = 0; k < ARRAY_SIZE(dids); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
						    .flags = ISODEP_CARD_F_DID,
						    .count = 20,
						    .did = dids[k]};
		uint32_t mark = fresh_card(0);
		size_t got = 0;

		iso_cfg[0].chunk = 10;
		iso_cfg[0].wtx_answer = 1;
		iso_cfg[0].wtxm[0] = 1;
		iso_cfg[0].wtxm_len = 1;
		iso_apps[0].len = 25;
		fill_cmd(30, 9);
		iso_fault(0, &f);
		zassert_ok(iso_xchg(cmd, 30, rx, sizeof(rx), &got, K_SECONDS(2)), "DID field %02x",
			   dids[k]);
		zassert_equal(got, 25);
		expect_answer(25);
		zassert_equal(iso_apps[0].cmd_len, 30);
		zassert_mem_equal(iso_apps[0].cmd, cmd, 30);
		/* 3 I-blocks, the S(WTX) response, 2 R(ACK)s. */
		zassert_equal(iso_air_frames(mark), 6, "DID field %02x: %u frames", dids[k],
			      iso_air_frames(mark));
		zassert_equal(iso_stats(0)->wtx_responses, 1);
		zassert_equal(iso_stats(0)->proto_errors, 0, "the reader sent a DID");
	}
}

/*
 * A DID field that does not name DID 0 (Req 16.1.2.12: the DID this reader
 * negotiated), or whose Fixed Value b6 b5 is not 00b (Table 78, Req
 * 1.9.3.4), in the card's answer: -EPROTO (Req 16.2.6.4), nothing more
 * sent, the session ended.
 */
DTEST(digital_isodep_exchange, test_card_did_wrong)
{
	static const uint8_t dids[] = {0x01, 0x0E, 0x10, 0x20};

	for (size_t k = 0; k < ARRAY_SIZE(dids); k++) {
		const struct isodep_card_fault f = {
			.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_DID, .did = dids[k]};
		uint32_t mark = fresh_card(8);

		iso_apps[0].len = 2;
		iso_fault(0, &f);
		zassert_equal(
			iso_xchg((const uint8_t[]){0x72}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)),
			-EPROTO, "DID field %02x", dids[k]);
		zassert_equal(iso_air_frames(mark), 1, "DID field %02x", dids[k]);
		iso_expect_dead(0);
	}
}
