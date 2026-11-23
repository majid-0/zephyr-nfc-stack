/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.9, 14.6, 14.8 and 16 and
 *          Appendix B.7 (Tables 20, 54 to 63, 74 to 78, 114); NFC Forum Activity 2.3 sections
 *          6.6 and 6.10; ISO/IEC 14443-4:2018 sections 5.4, 5.5, 5.7.2, 7.2.2 and 7.6
 */

/* The emulated Type 4A tag, below the application: RATS, PPS, blocks, DID, S(DESELECT). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "t4t_poller.h"

static uint8_t msg[64];
static size_t msg_len;
NFCS_CE_T4T_DEFINE(iso_tag, &t4p_id, msg, sizeof(msg), &msg_len, false);

static struct t4p rd;

/* SELECT of the NDEF Tag Application (T4TOP Table 10), as one APDU. */
static const uint8_t select_app[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
				     0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

static void before(void *f)
{
	ce_before(f);
	memset(msg, 0, sizeof(msg));
	msg_len = 0U;
}

static void start(void)
{
	t4p_start(&rd, &ce_stack, &iso_tag);
}

static void start_rats(uint8_t param)
{
	start();
	(void)t4p_rats(&rd, param);
}

static void expect_silent(const uint8_t *data, size_t len)
{
	unsigned int left = rd.left;

	zassert_is_null(t4p_frame(&rd, data, len), "answered %02x", data[0]);
	zassert_equal(rd.left, left, "left the activated state");
}

static void expect_frame(const struct fake_rf_sent *s, const uint8_t *want, size_t len)
{
	zassert_not_null(s, "no answer");
	zassert_equal(s->tx_bits, len * 8U, "answer of %zu bits", s->tx_bits);
	zassert_mem_equal(s->tx, want, len);
}

/* The reader's empty I-block (presence check, ISO/IEC 14443-4 section 7.6.6.1). */
static const struct fake_rf_sent *empty_i(void)
{
	uint8_t blk[2];
	size_t n = t4p_prologue(&rd, T4P_I | rd.bn, blk);
	const struct fake_rf_sent *s = t4p_frame(&rd, blk, n);

	if (s != NULL) {
		rd.bn ^= 1U;
	}
	return s;
}

ZTEST(ce_t4t_isodep, test_rats_is_answered_with_the_ats_the_radio_allows)
{
	const size_t frame_max = MIN(CONFIG_NFC_STACK_CE_FRAME_MAX, FAKE_RF_FRAME_MAX);
	const struct fake_rf_sent *s;

	start();
	s = t4p_rats(&rd, T4P_PARAM);
	/* TL 5, T0 with TA TB TC and FSCI, TA 00h, TB FWI 3 SFGI 0, TC DID supported. */
	zassert_equal(s->tx[1], 0x70U | t4p_expected_fsci(frame_max), "T0 %02x", s->tx[1]);
	zassert_equal(s->tx[2], 0x00U, "TA(1)");
	/* Reply time 2000 us: FWT(2) = 1208 us is shorter, FWT(3) = 2416 us is not. */
	zassert_equal(s->tx[3], 0x30U, "TB(1) %02x", s->tx[3]);
	zassert_equal(s->tx[4], 0x02U, "TC(1)");
	zassert_equal(s->flags, NFCS_RF_TX_CRC, "flags %x", s->flags);
	zassert_true(rd.fsc >= 32U, "FSC %u below FSC_T4AT,MIN", rd.fsc);
	zassert_equal(rd.left, 0U);
}

ZTEST(ce_t4t_isodep, test_a_rats_with_did_15_is_other)
{
	const uint8_t rats[2] = {0xE0, 0x8F};

	start();
	zassert_is_null(t4p_frame(&rd, rats, sizeof(rats)));
	zassert_equal(rd.left, 1U);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE);
}

ZTEST(ce_t4t_isodep, test_slp_req_before_rats_puts_the_card_to_sleep)
{
	const uint8_t slp[2] = {0x50, 0x00};

	start();
	zassert_is_null(t4p_frame(&rd, slp, sizeof(slp)));
	zassert_equal(rd.left, 1U);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP);
}

ZTEST(ce_t4t_isodep, test_any_other_frame_before_rats_is_other)
{
	const uint8_t read[2] = {0x30, 0x00};
	const uint8_t iblk[1] = {0x02};

	start();
	zassert_is_null(t4p_frame(&rd, read, sizeof(read)));
	zassert_equal(rd.left, 1U);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE);
	ce_activate(&ce_stack);
	zassert_is_null(t4p_frame(&rd, iblk, sizeof(iblk)));
	zassert_equal(rd.left, 2U);
}

ZTEST(ce_t4t_isodep, test_slp_req_and_short_frames_after_rats_are_ignored)
{
	const uint8_t slp[2] = {0x50, 0x00};
	const uint8_t four = 0x0A;
	unsigned int sent;

	start_rats(T4P_PARAM);
	expect_silent(slp, sizeof(slp));
	sent = ce_fake.sent_total;
	ce_step(FAKE_RF_STEP_FRAME, &four, 4U);
	zassert_equal(nfcs_process(&ce_stack, &(struct nfcs_event){0}, K_NO_WAIT), -EAGAIN);
	zassert_equal(ce_fake.sent_total, sent);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_ACTIVE);
	/* Still in CARD_EMULATOR_4A. */
	zassert_not_null(empty_i());
}

ZTEST(ce_t4t_isodep, test_an_empty_i_block_gets_an_empty_i_block)
{
	const uint8_t want[1] = {0x02};

	start_rats(T4P_PARAM);
	expect_frame(empty_i(), want, sizeof(want));
	/* The next one carries the other block number. */
	{
		const uint8_t want1[1] = {0x03};

		expect_frame(empty_i(), want1, sizeof(want1));
	}
}

ZTEST(ce_t4t_isodep, test_r_nak_before_any_i_block_gets_r_ack_with_number_1)
{
	const uint8_t nak[1] = {T4P_R_NAK};
	const uint8_t want[1] = {T4P_R_ACK | 1U};

	start_rats(T4P_PARAM);
	expect_frame(t4p_frame(&rd, nak, sizeof(nak)), want, sizeof(want));
}

ZTEST(ce_t4t_isodep, test_an_r_block_with_number_1_before_any_block_is_ignored)
{
	const uint8_t ack[1] = {T4P_R_ACK | 1U};
	const uint8_t nak[1] = {T4P_R_NAK | 1U};

	start_rats(T4P_PARAM);
	expect_silent(ack, sizeof(ack));
	expect_silent(nak, sizeof(nak));
}

ZTEST(ce_t4t_isodep, test_r_nak_or_r_ack_with_the_card_number_gets_the_last_block_again)
{
	uint8_t rsp[8];
	size_t len;
	const struct fake_rf_sent *s;
	struct fake_rf_sent last;
	uint8_t r[1];

	start_rats(T4P_PARAM);
	zassert_equal(t4p_sw(&rd, select_app, sizeof(select_app), rsp, sizeof(rsp), &len), 0x9000U);
	last = *fake_rf_sent_frame(&ce_fake, ce_fake.sent_total - 1U);
	/* The card's number is the one the reader has just toggled away from. */
	r[0] = T4P_R_NAK | (rd.bn ^ 1U);
	s = t4p_frame(&rd, r, sizeof(r));
	expect_frame(s, last.tx, last.tx_bits / 8U);
	r[0] = T4P_R_ACK | (rd.bn ^ 1U);
	s = t4p_frame(&rd, r, sizeof(r));
	expect_frame(s, last.tx, last.tx_bits / 8U);
	/* An R(ACK) of the other number while the card is not chaining: ignored. */
	r[0] = T4P_R_ACK | rd.bn;
	expect_silent(r, sizeof(r));
}

ZTEST(ce_t4t_isodep, test_an_answer_not_sent_in_time_is_sent_on_r_nak)
{
	uint8_t blk[FAKE_RF_FRAME_MAX];
	const uint8_t nak[1] = {T4P_R_NAK};
	const struct fake_rf_sent *s;

	start_rats(T4P_PARAM);
	blk[0] = T4P_I;
	memcpy(&blk[1], select_app, sizeof(select_app));
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SEND, -ETIMEDOUT);
	zassert_is_null(t4p_frame(&rd, blk, 1U + sizeof(select_app)));
	/* The reader times out and sends R(NAK) with its number 0 (Req 16.2.6.5). */
	s = t4p_frame(&rd, nak, sizeof(nak));
	zassert_not_null(s);
	zassert_equal(s->tx[0], T4P_I, "PCB %02x", s->tx[0]);
	zassert_equal(s->tx_bits, 3U * 8U);
	zassert_equal(s->tx[1], 0x90U);
	zassert_equal(s->tx[2], 0x00U);
}

ZTEST(ce_t4t_isodep, test_blocks_that_break_the_coding_are_ignored)
{
	static const uint8_t bad[][2] = {
		{0x00, 0x00}, /* I-block with b2 clear */
		{0x22, 0x00}, /* I-block with b6 set */
		{0x06, 0x00}, /* I-block with a NAD: not supported (Req 16.1.2.18) */
		{0x03, 0x00}, /* I-block with the card's own number */
		{0x42, 0x00}, /* block type 01b */
		{0xF2, 0x01}, /* an S(WTX) response the card never asked for */
		{0xF0, 0x00}, /* S(PARAMETERS): not supported */
		{0xC3, 0x00}, /* S-block with b1 set */
	};
	static const uint8_t bad1[][1] = {
		{0x82}, /* R-block with b6 clear */
		{0xA6}, /* R-block with b3 set */
		{0xA0}, /* R-block with b2 clear */
		{0xC6}, /* S-block with b3 set */
		{0xC0}, /* S(DESELECT) with b2 clear */
	};
	const uint8_t desl_inf[2] = {0xC2, 0x00};

	start_rats(T4P_PARAM);
	for (size_t i = 0U; i < ARRAY_SIZE(bad); i++) {
		expect_silent(bad[i], (bad[i][0] == 0x42U) ? 1U : 2U);
	}
	for (size_t i = 0U; i < ARRAY_SIZE(bad1); i++) {
		expect_silent(bad1[i], 1U);
	}
	/* An R-block or S(DESELECT) with an INF field. */
	{
		const uint8_t ack_inf[2] = {0xA2, 0x00};

		expect_silent(ack_inf, sizeof(ack_inf));
	}
	expect_silent(desl_inf, sizeof(desl_inf));
	zassert_not_null(empty_i(), "a valid block after them is answered");
}

ZTEST(ce_t4t_isodep, test_s_deselect_is_answered_and_the_card_sleeps)
{
	const uint8_t desl[1] = {T4P_S_DESL};
	const uint8_t iblk[1] = {0x02};
	const struct fake_rf_sent *s;

	start_rats(T4P_PARAM);
	s = t4p_frame(&rd, desl, sizeof(desl));
	expect_frame(s, desl, sizeof(desl));
	zassert_equal(s->flags, NFCS_RF_TX_CRC | NFCS_RF_THEN_SLEEP, "flags %x", s->flags);
	zassert_equal(rd.left, 1U);
	/* Woken again, the card waits for RATS: an I-block is OTHER. */
	ce_activate(&ce_stack);
	zassert_is_null(t4p_frame(&rd, iblk, sizeof(iblk)));
	zassert_equal(rd.left, 2U);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP, "OTHER from sleep goes to sleep");
}

ZTEST(ce_t4t_isodep, test_an_ats_not_sent_in_time_is_sent_on_the_next_rats)
{
	const uint8_t rats[2] = {0xE0, T4P_PARAM};

	start();
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SEND, -ETIMEDOUT);
	zassert_is_null(t4p_frame(&rd, rats, sizeof(rats)));
	zassert_equal(rd.left, 0U);
	/* The reader sends RATS again (Digital 2.3 Req 14.7.1.1). */
	(void)t4p_rats(&rd, T4P_PARAM);
	zassert_not_null(empty_i(), "not in CARD_EMULATOR_4A");
}

ZTEST(ce_t4t_isodep, test_an_s_deselect_answer_not_sent_is_sent_on_the_next_one)
{
	const uint8_t desl[1] = {T4P_S_DESL};
	const struct fake_rf_sent *s;

	start_rats(T4P_PARAM);
	(void)empty_i();
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SEND, -ETIMEDOUT);
	zassert_is_null(t4p_frame(&rd, desl, sizeof(desl)));
	zassert_equal(rd.left, 0U);
	/* The reader sends S(DESELECT) again (Req 16.2.7.7). */
	s = t4p_frame(&rd, desl, sizeof(desl));
	expect_frame(s, desl, sizeof(desl));
	zassert_equal(s->flags, NFCS_RF_TX_CRC | NFCS_RF_THEN_SLEEP);
	zassert_equal(rd.left, 1U);
}

ZTEST(ce_t4t_isodep, test_s_deselect_ends_a_chain_of_the_reader)
{
	const uint8_t chained[3] = {T4P_I | T4P_CHAIN, 0x00, 0xD6};
	const uint8_t ack[1] = {T4P_R_ACK};
	const uint8_t desl[1] = {T4P_S_DESL};

	start_rats(T4P_PARAM);
	expect_frame(t4p_frame(&rd, chained, sizeof(chained)), ack, sizeof(ack));
	expect_frame(t4p_frame(&rd, desl, sizeof(desl)), desl, sizeof(desl));
	zassert_equal(rd.left, 1U);
}

ZTEST(ce_t4t_isodep, test_a_did_other_than_0_is_required_in_every_block)
{
	const uint8_t no_did[1] = {0x02};
	const uint8_t other_did[2] = {0x0A, 0x02};
	const uint8_t power[2] = {0x0A, 0x43};
	const uint8_t fixed[2] = {0x0A, 0x13};
	const uint8_t with_did[2] = {0x0A, 0x03};
	const uint8_t desl[2] = {0xCA, 0x03};

	start_rats(0x83);
	expect_silent(no_did, sizeof(no_did));
	expect_silent(other_did, sizeof(other_did));
	expect_silent(power, sizeof(power));
	expect_silent(fixed, sizeof(fixed));
	expect_frame(t4p_frame(&rd, with_did, sizeof(with_did)), with_did, sizeof(with_did));
	expect_frame(t4p_frame(&rd, desl, sizeof(desl)), desl, sizeof(desl));
}

ZTEST(ce_t4t_isodep, test_with_did_0_the_card_answers_in_kind)
{
	const uint8_t with_did[2] = {0x0A, 0x00};
	const uint8_t want_without[1] = {0x03};
	const uint8_t without[1] = {0x03};

	start_rats(T4P_PARAM);
	expect_frame(t4p_frame(&rd, with_did, sizeof(with_did)), with_did, sizeof(with_did));
	expect_frame(t4p_frame(&rd, without, sizeof(without)), want_without, sizeof(want_without));
}

ZTEST(ce_t4t_isodep, test_a_pps_for_106_kbits_is_answered_once)
{
	const uint8_t pps[3] = {0xD0, 0x11, 0x00};
	const uint8_t want[1] = {0xD0};

	start_rats(T4P_PARAM);
	expect_frame(t4p_frame(&rd, pps, sizeof(pps)), want, sizeof(want));
	expect_silent(pps, sizeof(pps));
	zassert_not_null(empty_i());
}

ZTEST(ce_t4t_isodep, test_a_pps_without_pps1_is_answered)
{
	const uint8_t pps[2] = {0xD0, 0x01};
	const uint8_t want[1] = {0xD0};

	start_rats(T4P_PARAM);
	expect_frame(t4p_frame(&rd, pps, sizeof(pps)), want, sizeof(want));
}

ZTEST(ce_t4t_isodep, test_a_pps_the_card_cannot_take_is_ignored_and_ends_pps)
{
	const uint8_t fast[3] = {0xD0, 0x11, 0x05};
	const uint8_t pps[3] = {0xD0, 0x11, 0x00};

	start_rats(T4P_PARAM);
	expect_silent(fast, sizeof(fast));
	expect_silent(pps, sizeof(pps));
}

ZTEST(ce_t4t_isodep, test_a_pps_with_another_cid_or_after_a_block_is_ignored)
{
	const uint8_t other_cid[3] = {0xD1, 0x11, 0x00};
	const uint8_t pps[3] = {0xD0, 0x11, 0x00};

	start_rats(T4P_PARAM);
	expect_silent(other_cid, sizeof(other_cid));
	(void)nfcs_stop(&ce_stack);
	start_rats(T4P_PARAM);
	(void)empty_i();
	expect_silent(pps, sizeof(pps));
	/* The CID of the PPS is the DID of RATS. */
	{
		const uint8_t pps3[3] = {0xD3, 0x11, 0x00};
		const uint8_t want[1] = {0xD3};

		(void)nfcs_stop(&ce_stack);
		start_rats(0x83);
		expect_frame(t4p_frame(&rd, pps3, sizeof(pps3)), want, sizeof(want));
	}
}

ZTEST(ce_t4t_isodep, test_the_card_chains_its_answer_to_a_small_fsd)
{
	/* FSDI 0: FSD 16, so a 17-byte response (CC and SW) needs two blocks. */
	const uint8_t read_cc[5] = {0x00, 0xB0, 0x00, 0x00, 0x0F};
	uint8_t rsp[32];
	size_t len;

	start_rats(0x00);
	t4p_select(&rd, 0xE103U);
	zassert_equal(t4p_sw(&rd, read_cc, sizeof(read_cc), rsp, sizeof(rsp), &len), 0x9000U);
	zassert_equal(len, 17U);
	zassert_true(rd.card_chained >= 1U, "no chained block");
}

ZTEST(ce_t4t_isodep, test_a_chained_block_lost_is_sent_again_on_the_repeated_r_ack)
{
	const uint8_t read_cc[5] = {0x00, 0xB0, 0x00, 0x00, 0x0F};
	uint8_t blk[8];
	const struct fake_rf_sent *s;
	struct fake_rf_sent second;

	start_rats(0x00);
	t4p_select(&rd, 0xE103U);
	blk[0] = T4P_I | rd.bn;
	memcpy(&blk[1], read_cc, sizeof(read_cc));
	s = t4p_frame(&rd, blk, 1U + sizeof(read_cc));
	zassert_not_null(s);
	zassert_equal(s->tx[0], T4P_I | T4P_CHAIN | rd.bn, "PCB %02x", s->tx[0]);
	rd.bn ^= 1U;
	blk[0] = T4P_R_ACK | rd.bn;
	s = t4p_frame(&rd, blk, 1U);
	zassert_not_null(s);
	second = *s;
	zassert_equal(second.tx[0] & 0xEFU, T4P_I | rd.bn, "PCB %02x", second.tx[0]);
	/* The reader lost it and sends the same R(ACK) again (Req 16.2.6.8). */
	s = t4p_frame(&rd, blk, 1U);
	expect_frame(s, second.tx, second.tx_bits / 8U);
}

ZTEST(ce_t4t_isodep, test_a_reader_that_vanishes_mid_chain_starts_again_from_rats)
{
	const uint8_t chained[3] = {T4P_I | T4P_CHAIN, 0x00, 0xD6};
	const uint8_t iblk[1] = {0x02};
	const uint8_t want[1] = {0x02};
	uint8_t rsp[8];
	size_t len;

	start_rats(T4P_PARAM);
	zassert_not_null(t4p_frame(&rd, chained, sizeof(chained)));
	ce_step(FAKE_RF_STEP_FIELD_OFF, NULL, 0U);
	ce_expect_event(&ce_stack, NFCS_EVT_CE_DEACTIVATED);
	ce_expect_event(&ce_stack, NFCS_EVT_FIELD);
	ce_step(FAKE_RF_STEP_FIELD_ON, NULL, 0U);
	ce_expect_event(&ce_stack, NFCS_EVT_FIELD);
	ce_activate(&ce_stack);
	zassert_is_null(t4p_frame(&rd, iblk, sizeof(iblk)), "an I-block before RATS");
	ce_activate(&ce_stack);
	(void)t4p_rats(&rd, T4P_PARAM);
	/* Block numbers start again, and nothing of the old chain or selection is left. */
	expect_frame(t4p_frame(&rd, iblk, sizeof(iblk)), want, sizeof(want));
	rd.bn = 1U;
	{
		const uint8_t read[5] = {0x00, 0xB0, 0x00, 0x00, 0x02};

		zassert_equal(t4p_sw(&rd, read, sizeof(read), rsp, sizeof(rsp), &len), 0x6986U);
	}
}

ZTEST_SUITE(ce_t4t_isodep, NULL, NULL, before, ce_after, NULL);
