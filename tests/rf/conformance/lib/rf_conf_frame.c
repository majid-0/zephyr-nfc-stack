/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.3.2 (Short Frame), 6.3.3 (Standard
 *          Frame), 6.3.4 (Bit Oriented SDD Frame), 6.4 (CRC_A), 6.6.1 and 6.6.2 (Tables 7
 *          and 8, ALL_REQ and SENS_REQ; Table 6, short frame values), 6.7.1 (Tables 14 and
 *          15, SEL_PAR), 8.4 (NFC-F LEN), 9.3 (NFC-V frames);
 *          ISO/IEC 15693-3:2019, sections 7.3.2 (Tables 5 and 6, request flags), 9.6
 *          (Option_flag), 10.4.2 (Table 25, Write single block) and Table 18 (command codes);
 *          NFC Forum Activity 2.3, section 3.3 (initial RF collision avoidance);
 *          NFC Forum NCI 2.0, section 8.2.1 (frame RF interface)
 */

/* Frame options of nfcs_rf_transceive() and the field. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"

/* ALL_REQ and SENS_REQ, 7-bit short frames (Digital 2.3 Tables 7 and 8). */
#define ALL_REQ       0x52U
#define SENS_REQ      0x26U
/* SEL_CMD and SEL_PAR of an SDD_REQ, then 4 bytes of NFCID1 and BCC: 7 bytes (Digital 2.3
 * section 6.7, Bit Oriented SDD Frame of section 6.3.4).
 */
#define SDD_BITS_FULL 56U
#define SDD_BITS_MIN  16U
#define SDD_BITS_MAX  48U
/* SEL_CMD of cascade level 1 (Digital 2.3 section 6.7.1). */
#define SEL_CMD_CL1   0x93U
/*
 * SEL_PAR for @p bits sent: byte count (SEL_CMD and SEL_PAR included) in the
 * upper 4 bits, bit count modulo 8 in the lower 4 (Digital 2.3 section 6.7.1,
 * Tables 14 and 15); 20h for 16 bits.
 */
#define SEL_PAR(bits) ((uint8_t)((((bits) / 8U) << 4) | ((bits) % 8U)))

/* A transmit buffer larger than any frame the suite expects a radio to take. */
#define TX_BIG 260U

static uint8_t rx[16];
static uint8_t rx_par[4];
static const uint8_t tx2[2] = {0x30, 0x00};
static const uint8_t ans2[2] = {0x5A, 0xA5};

static struct nfcs_rf_frame frame;

/*
 * A wait for an NFC-V answer: above FDTV,LISTEN,MIN 4310/fc and below
 * FDTV,LISTEN,MAX1 + its tolerance (Digital 2.3 Appendix B.5, Table 112),
 * with room for a radio's start detection.
 */
#define V_FWT_FC 8192U

static int xfer(void)
{
	return nfcs_rf_transceive(rf_conf_rf(), &frame);
}

static void std_frame(void)
{
	rf_conf_frame(&frame, tx2, sizeof(tx2), rx, sizeof(rx));
}

static bool tier_rf(enum nfcs_tech tech)
{
	return (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, tech) & NFCS_TIER_RF) != 0U;
}

static const struct rf_conf_sent *last_sent(struct rf_conf_sent *s)
{
	size_t n;

	RF_CONF_NEED_PEER(sent_count);
	RF_CONF_NEED_PEER(sent);
	n = rf_conf_peer()->sent_count();
	zassert_true(n > 0U, "nothing was sent");
	zassert_true(rf_conf_peer()->sent(n - 1U, s));
	return s;
}

static size_t sent_count(void)
{
	return (rf_conf_peer()->sent_count != NULL) ? rf_conf_peer()->sent_count() : 0U;
}

ZTEST(rf_conf, test_frame_unknown_flag_is_einval)
{
	rf_conf_poll(NFCS_TECH_A);
	std_frame();
	frame.flags |= RF_CONF_UNKNOWN_FLAG;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC | BIT(31);
	zassert_equal(xfer(), -EINVAL);
	zassert_equal(sent_count(), 0U);
}

ZTEST(rf_conf, test_frame_listen_send_options_are_einval_in_transceive)
{
	static const uint32_t opts[3] = {NFCS_RF_THEN_SLEEP, NFCS_RF_THEN_IDLE,
					 NFCS_RF_THEN_SLEEP | NFCS_RF_THEN_IDLE};

	rf_conf_poll(NFCS_TECH_A);
	for (size_t i = 0; i < ARRAY_SIZE(opts); i++) {
		std_frame();
		frame.flags |= opts[i];
		zassert_equal(xfer(), -EINVAL, "options 0x%x", opts[i]);
	}
	zassert_equal(sent_count(), 0U);
}

ZTEST(rf_conf, test_frame_short_frame_rules)
{
	static const uint8_t req[1] = {SENS_REQ};

	rf_conf_poll(NFCS_TECH_A);
	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_SHORT_FRAME,
				       .tx = req,
				       .fwt_fc = rf_conf_fwt(),
				       .rx = rx,
				       .rx_cap = sizeof(rx)};
	frame.tx_bits = 0U;
	zassert_equal(xfer(), -EINVAL);
	frame.tx_bits = 8U;
	zassert_equal(xfer(), -EINVAL);
	frame.tx_bits = 7U;
	frame.flags = NFCS_RF_SHORT_FRAME | NFCS_RF_TX_CRC;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_SHORT_FRAME | NFCS_RF_RX_CRC;
	zassert_equal(xfer(), -EINVAL);
	zassert_equal(sent_count(), 0U);
}

ZTEST(rf_conf, test_frame_short_frame_wake_up_commands)
{
	static const uint8_t sens_res[2] = {0x04, 0x00};
	static const uint8_t reqs[2] = {SENS_REQ, ALL_REQ};
	struct rf_conf_sent s;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	for (size_t i = 0; i < ARRAY_SIZE(reqs); i++) {
		frame = (struct nfcs_rf_frame){.flags = NFCS_RF_SHORT_FRAME,
					       .tx = &reqs[i],
					       .tx_bits = 7U,
					       .fwt_fc = rf_conf_fwt(),
					       .rx = rx,
					       .rx_cap = sizeof(rx)};
		rf_conf_answer(RF_CONF_ANS_OK, sens_res, 16U);
		zassert_equal(xfer(), 0);
		zassert_equal(frame.rx_bits, 16U);
		zassert_mem_equal(rx, sens_res, 2);
		if (rf_conf_peer()->sent != NULL) {
			(void)last_sent(&s);
			zassert_equal(s.tx_bits, 7U);
			zassert_equal(s.tx[0] & 0x7FU, reqs[i]);
		}
	}
}

ZTEST(rf_conf, test_frame_short_frame_other_values)
{
	/*
	 * Outside the NFC Forum profile: 0110101b is RFU in Digital 2.3 Table 6,
	 * and its shorter prefixes are no command at all. rf.h lets a radio
	 * refuse any short frame but SENS_REQ and ALL_REQ, so 0 or -ENOTSUP;
	 * a target that declares RF_CONF_SHORT_ANY sends every one.
	 */
	static const uint8_t val[1] = {0x35};

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	for (size_t bits = 1U; bits <= 7U; bits++) {
		int ret;

		frame = (struct nfcs_rf_frame){
			.flags = NFCS_RF_SHORT_FRAME | NFCS_RF_NO_RX, .tx = val, .tx_bits = bits};
		ret = xfer();
		zassert_true(ret == 0 || ret == -ENOTSUP, "%u bits: %d", bits, ret);
		if ((rf_conf_target.flags & RF_CONF_SHORT_ANY) != 0U) {
			zassert_equal(ret, 0, "%u bits: %d", bits, ret);
		}
	}
}

ZTEST(rf_conf, test_frame_short_frame_not_on_nfc_b)
{
	static const uint8_t req[1] = {SENS_REQ};

	rf_conf_poll(NFCS_TECH_B);
	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_SHORT_FRAME,
				       .tx = req,
				       .tx_bits = 7U,
				       .fwt_fc = rf_conf_fwt(),
				       .rx = rx,
				       .rx_cap = sizeof(rx)};
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_SDD_FRAME;
	frame.tx_bits = 16U;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_CALLER_PARITY;
	frame.tx_par = rx_par;
	frame.rx_par = rx_par;
	zassert_equal(xfer(), -EINVAL);
}

static void sdd_frame(size_t bits)
{
	static uint8_t sdd_req[6] = {SEL_CMD_CL1, 0x00, 0x11, 0x22, 0x33, 0x44};

	/* SEL_PAR consistent with the bits sent; outside 16 to 48 the frame is refused anyway. */
	sdd_req[1] = SEL_PAR(bits);

	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_SDD_FRAME,
				       .tx = sdd_req,
				       .tx_bits = bits,
				       .fwt_fc = rf_conf_fwt(),
				       .rx = rx,
				       .rx_cap = sizeof(rx)};
}

ZTEST(rf_conf, test_frame_sdd_frame_rules)
{
	static const uint8_t ans[5] = {0x01, 0x02, 0x03, 0x04, 0x04};

	rf_conf_poll(NFCS_TECH_A);
	sdd_frame(SDD_BITS_MIN - 1U);
	zassert_equal(xfer(), -EINVAL);
	sdd_frame(SDD_BITS_MAX + 1U);
	zassert_equal(xfer(), -EINVAL);
	sdd_frame(SDD_BITS_MIN);
	frame.flags |= NFCS_RF_TX_CRC;
	zassert_equal(xfer(), -EINVAL);
	sdd_frame(SDD_BITS_MIN);
	frame.flags |= NFCS_RF_RX_CRC;
	zassert_equal(xfer(), -EINVAL);
	sdd_frame(SDD_BITS_MIN);
	frame.flags |= NFCS_RF_NO_RX;
	zassert_equal(xfer(), -EINVAL);
	zassert_equal(sent_count(), 0U);

	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	sdd_frame(SDD_BITS_MIN);
	rf_conf_answer(RF_CONF_ANS_OK, ans, SDD_BITS_FULL - SDD_BITS_MIN);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, SDD_BITS_FULL - SDD_BITS_MIN);
	zassert_mem_equal(rx, ans, sizeof(ans));
	sdd_frame(SDD_BITS_MAX);
	rf_conf_answer(RF_CONF_ANS_OK, ans, SDD_BITS_FULL - SDD_BITS_MAX);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, SDD_BITS_FULL - SDD_BITS_MAX);
}

ZTEST(rf_conf, test_frame_sdd_split_byte_answer_from_bit_0)
{
	/* 21 bits sent: SEL_CMD, SEL_PAR and 5 bits of nfcid10; 35 bits come back. */
	static const uint8_t ans[5] = {0x07, 0x22, 0x33, 0x44, 0x05};
	struct rf_conf_sent s;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	sdd_frame(21U);
	rf_conf_answer(RF_CONF_ANS_OK, ans, SDD_BITS_FULL - 21U);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, SDD_BITS_FULL - 21U);
	zassert_mem_equal(rx, ans, 4);
	zassert_equal(rx[4] & 0x07U, ans[4] & 0x07U);
	if (rf_conf_peer()->sent != NULL) {
		(void)last_sent(&s);
		zassert_equal(s.tx_bits, 21U);
		zassert_equal(s.flags & NFCS_RF_SDD_FRAME, NFCS_RF_SDD_FRAME);
	}
}

ZTEST(rf_conf, test_frame_sdd_collision)
{
	static const uint8_t ans[5] = {0x1F, 0x00, 0x00, 0x00, 0x00};
	const struct rf_conf_answer a = {.kind = RF_CONF_ANS_COLLISION,
					 .data = ans,
					 .bits = SDD_BITS_FULL - SDD_BITS_MIN,
					 .coll_bit = 5U};

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	RF_CONF_NEED_PEER(answer);
	sdd_frame(SDD_BITS_MIN);
	rf_conf_peer()->answer(&a);
	zassert_equal(xfer(), -EBADMSG);
	zassert_true((frame.rx_status & NFCS_RF_RX_COLLISION) != 0U);
	if (nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_COLLISION_POS)) {
		zassert_equal(frame.coll_bit, 5U);
		/* Bits before the collision are valid. */
		zassert_equal(rx[0] & 0x1FU, 0x1FU);
	}
}

ZTEST(rf_conf, test_frame_caller_parity_rules)
{
	rf_conf_poll(NFCS_TECH_A);
	std_frame();
	frame.flags = NFCS_RF_CALLER_PARITY;
	frame.tx_par = rx_par;
	frame.rx_par = rx_par;

	frame.tx_par = NULL;
	zassert_equal(xfer(), -EINVAL);
	frame.tx_par = rx_par;
	frame.rx_par = NULL;
	zassert_equal(xfer(), -EINVAL);
	frame.rx_par = rx_par;
	frame.flags = NFCS_RF_CALLER_PARITY | NFCS_RF_TX_CRC;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_CALLER_PARITY | NFCS_RF_RX_CRC;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_CALLER_PARITY;
	frame.tx_bits = 12U;
	zassert_equal(xfer(), -EINVAL);
	frame.tx_bits = 0U;
	zassert_equal(xfer(), -EINVAL);
	zassert_equal(sent_count(), 0U);
}

ZTEST(rf_conf, test_frame_caller_parity_passes_bits_through)
{
	/* Parity bits 1, 0 for the two bytes sent; 0, 1, 1 for the three received. */
	static const uint8_t tx_par[1] = {0x01};
	static const uint8_t ans[3] = {0x10, 0x20, 0x30};
	static const uint8_t ans_par[1] = {0x06};
	const struct rf_conf_answer a = {
		.kind = RF_CONF_ANS_PARITY_BAD, .data = ans, .bits = 24U, .par = ans_par};
	struct rf_conf_sent s;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_POLL_CALLER_PARITY));
	RF_CONF_NEED_PEER(answer);
	std_frame();
	frame.flags = NFCS_RF_CALLER_PARITY;
	frame.tx_par = tx_par;
	frame.rx_par = rx_par;
	frame.rx_status = 0xFFU;
	memset(rx_par, 0, sizeof(rx_par));

	/* A parity bit that is "wrong" by the odd parity rule is returned, not judged. */
	rf_conf_peer()->answer(&a);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_status, 0U);
	zassert_equal(frame.rx_bits, 24U);
	zassert_mem_equal(rx, ans, sizeof(ans));
	zassert_equal(rx_par[0] & 0x07U, ans_par[0]);
	if (rf_conf_peer()->sent != NULL) {
		(void)last_sent(&s);
		zassert_equal(s.tx_bits, 16U);
		zassert_equal(s.tx_par[0] & 0x03U, tx_par[0]);
	}

	/* With NO_RX, rx_par may be NULL. */
	frame.flags = NFCS_RF_CALLER_PARITY | NFCS_RF_NO_RX;
	frame.rx_par = NULL;
	frame.rx = NULL;
	zassert_equal(xfer(), 0);

	/* Fewer than 8 bits: not with caller parity, but as a short frame without parity. */
	frame.flags = NFCS_RF_CALLER_PARITY | NFCS_RF_NO_RX;
	frame.tx_bits = 4U;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_SHORT_FRAME | NFCS_RF_CALLER_PARITY | NFCS_RF_NO_RX;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_SHORT_FRAME | NFCS_RF_NO_RX;
	frame.tx_par = NULL;
	{
		int ret = xfer();

		zassert_true(ret == 0 || ret == -ENOTSUP, "4-bit short frame: %d", ret);
	}
}

/* A transmit buffer larger than any caller-parity frame the suite expects a radio to take. */
#define TX_BIG_CP 512U

/*
 * The caller-parity limit: a frame of NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY
 * bytes goes, one byte more is -EMSGSIZE and is not sent, also with NO_RX.
 */
ZTEST(rf_conf, test_frame_caller_parity_frame_limit)
{
	static uint8_t big[TX_BIG_CP];
	static uint8_t big_par[TX_BIG_CP / 8U];
	uint32_t max =
		nfcs_rf_limit(rf_conf_rf(), NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY, NFCS_TECH_A);
	size_t before;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_POLL_CALLER_PARITY));
	zassert_true((max > 0U) && (max < sizeof(big)), "limit %u", max);
	std_frame();
	frame.flags = NFCS_RF_CALLER_PARITY | NFCS_RF_NO_RX;
	frame.tx = big;
	frame.tx_par = big_par;
	frame.rx = NULL;
	frame.rx_par = NULL;
	before = sent_count();
	frame.tx_bits = 8U * (max + 1U);
	zassert_equal(xfer(), -EMSGSIZE);
	zassert_equal(sent_count(), before);
	frame.tx_bits = 8U * max;
	zassert_equal(xfer(), 0);
}

ZTEST(rf_conf, test_frame_caller_parity_needs_feature_and_106)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint32_t mask;

	rf_conf_poll(NFCS_TECH_A);
	std_frame();
	frame.flags = NFCS_RF_CALLER_PARITY;
	frame.tx_par = rx_par;
	frame.rx_par = rx_par;
	if (!nfcs_rf_has(rf, NFCS_RF_FEAT_POLL_CALLER_PARITY) || !tier_rf(NFCS_TECH_A)) {
		zassert_equal(xfer(), -ENOTSUP);
		return;
	}
	mask = nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, NFCS_TECH_A);
	RF_CONF_NEED((mask & BIT(NFCS_BITRATE_212)) != 0U);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_212,
				       NFCS_BITRATE_212),
		      0);
	zassert_equal(xfer(), -ENOTSUP);
	if (nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
			     NFCS_BITRATE_212) == 0) {
		zassert_equal(xfer(), -ENOTSUP);
	}
	zassert_equal(sent_count(), 0U);
}

ZTEST(rf_conf, test_frame_two_bit_options_is_einval)
{
	static const uint32_t pairs[3] = {
		NFCS_RF_SHORT_FRAME | NFCS_RF_SDD_FRAME,
		NFCS_RF_SHORT_FRAME | NFCS_RF_CALLER_PARITY,
		NFCS_RF_SDD_FRAME | NFCS_RF_CALLER_PARITY,
	};
	static const size_t bits[3] = {7U, 16U, 16U};

	rf_conf_poll(NFCS_TECH_A);
	for (size_t i = 0; i < ARRAY_SIZE(pairs); i++) {
		std_frame();
		frame.flags = pairs[i];
		frame.tx_bits = bits[i];
		frame.tx_par = rx_par;
		frame.rx_par = rx_par;
		zassert_equal(xfer(), -EINVAL, "pair %u", i);
	}
	zassert_equal(sent_count(), 0U);
}

ZTEST(rf_conf, test_frame_partial_bytes_need_short_or_sdd)
{
	static const size_t bad[4] = {0U, 4U, 12U, 17U};

	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, t) == 0U) {
			continue;
		}
		rf_conf_poll(t);
		for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
			std_frame();
			frame.tx_bits = bad[i];
			zassert_equal(xfer(), -EINVAL, "tech %d bits %u", t, bad[i]);
			frame.flags = 0U;
			zassert_equal(xfer(), -EINVAL, "tech %d bits %u", t, bad[i]);
		}
	}
	zassert_equal(sent_count(), 0U);
}

ZTEST(rf_conf, test_frame_tier_frame_only)
{
	static const uint8_t req[1] = {SENS_REQ};
	const struct nfcs_rf *rf = rf_conf_rf();
	uint8_t tiers = nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A);

	RF_CONF_NEED((tiers & NFCS_TIER_FRAME) != 0U && (tiers & NFCS_TIER_RF) == 0U);
	rf_conf_poll(NFCS_TECH_A);

	std_frame();
	frame.flags = 0U;
	zassert_equal(xfer(), -ENOTSUP);
	frame.flags = NFCS_RF_TX_CRC;
	zassert_equal(xfer(), -ENOTSUP);
	frame.flags = NFCS_RF_RX_CRC;
	zassert_equal(xfer(), -ENOTSUP);
	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_SHORT_FRAME,
				       .tx = req,
				       .tx_bits = 7U,
				       .fwt_fc = rf_conf_fwt(),
				       .rx = rx,
				       .rx_cap = sizeof(rx)};
	zassert_equal(xfer(), -ENOTSUP);
	sdd_frame(SDD_BITS_MIN);
	zassert_equal(xfer(), -ENOTSUP);
	std_frame();
	frame.flags = NFCS_RF_CALLER_PARITY;
	frame.tx_par = rx_par;
	frame.rx_par = rx_par;
	zassert_equal(xfer(), -ENOTSUP);
	zassert_equal(sent_count(), 0U);

	/* Whole bytes with both CRC flags, or TX_CRC with NO_RX, go through. */
	std_frame();
	rf_conf_answer(RF_CONF_ANS_OK, ans2, 16U);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, 16U);
	frame.flags = NFCS_RF_TX_CRC | NFCS_RF_NO_RX;
	zassert_equal(xfer(), 0);
	frame.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC | NFCS_RF_NO_RX;
	zassert_equal(xfer(), 0);
}

ZTEST(rf_conf, test_frame_rx_crc_short_answer_and_damage)
{
	static const uint8_t ack[1] = {0x0A};

	rf_conf_poll(NFCS_TECH_A);

	/* A 4-bit answer has no EoD: 0, four bits, also with RX_CRC. */
	std_frame();
	rf_conf_answer(RF_CONF_ANS_OK, ack, 4U);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, 4U);
	zassert_equal(rx[0] & 0x0FU, 0x0AU);

	std_frame();
	rf_conf_answer(RF_CONF_ANS_CRC_BAD, ans2, 16U);
	zassert_equal(xfer(), -EBADMSG);
	zassert_true((frame.rx_status & NFCS_RF_RX_CRC_ERR) != 0U);
}

ZTEST(rf_conf, test_frame_answer_below_8_bits_without_crc)
{
	static const uint8_t bits_ans[1] = {0x55};

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	for (size_t n = 1U; n <= 7U; n++) {
		std_frame();
		frame.flags = NFCS_RF_TX_CRC;
		rf_conf_answer(RF_CONF_ANS_OK, bits_ans, n);
		zassert_equal(xfer(), 0);
		zassert_equal(frame.rx_bits, n);
		zassert_equal(rx[0] & BIT_MASK(n), bits_ans[0] & BIT_MASK(n));
	}
}

ZTEST(rf_conf, test_frame_no_rx)
{
	rf_conf_poll(NFCS_TECH_A);
	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC | NFCS_RF_NO_RX,
				       .tx = tx2,
				       .tx_bits = 16U,
				       .fwt_fc = 0U,
				       .rx = NULL,
				       .rx_cap = 0U,
				       .rx_bits = 99U,
				       .rx_status = 0xFFU};
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, 0U);
	zassert_equal(frame.rx_status, 0U);
	/* fwt_fc is not read: beyond the limit is fine too. */
	frame.fwt_fc = UINT32_MAX;
	zassert_equal(xfer(), 0);
	if (rf_conf_peer()->sent_count != NULL) {
		zassert_equal(rf_conf_peer()->sent_count(), 2U);
	}
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_frame_buffer_and_fwt_arguments)
{
	uint32_t fwt_max = nfcs_rf_limit(rf_conf_rf(), NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_A);

	rf_conf_poll(NFCS_TECH_A);
	std_frame();
	frame.rx = NULL;
	zassert_equal(xfer(), -EINVAL);
	std_frame();
	frame.rx_cap = 0U;
	zassert_equal(xfer(), -EINVAL);
	std_frame();
	frame.tx = NULL;
	zassert_equal(xfer(), -EINVAL);
	std_frame();
	frame.fwt_fc = 0U;
	zassert_equal(xfer(), -EINVAL);
	std_frame();
	frame.fwt_fc = fwt_max + 1U;
	zassert_equal(xfer(), -EINVAL);
	zassert_equal(sent_count(), 0U);

	/* Both ends of the range are accepted. */
	std_frame();
	frame.fwt_fc = fwt_max;
	rf_conf_answer(RF_CONF_ANS_OK, ans2, 16U);
	zassert_equal(xfer(), 0);
	std_frame();
	frame.fwt_fc = 1U;
	rf_conf_answer(RF_CONF_ANS_OK, ans2, 16U);
	zassert_equal(xfer(), 0);
}

ZTEST(rf_conf, test_frame_too_long_is_emsgsize)
{
	static uint8_t big[TX_BIG];
	static const uint8_t long_ans[8] = {1, 2, 3, 4, 5, 6, 7, 8};

	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		uint32_t max = nfcs_rf_limit(rf_conf_rf(), NFCS_RF_LIMIT_MAX_FRAME, t);

		if (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, t) == 0U) {
			continue;
		}
		size_t before;

		rf_conf_poll(t);
		before = sent_count();
		std_frame();
		frame.tx = big;
		frame.tx_bits = 8U * (max + 1U);
		zassert_equal(xfer(), -EMSGSIZE, "tech %d", t);
		zassert_equal(sent_count(), before);
		/* The largest frame is sent. */
		if (max <= sizeof(big)) {
			frame.tx_bits = 8U * max;
			frame.flags |= NFCS_RF_NO_RX;
			zassert_equal(xfer(), 0, "tech %d", t);
		}
		zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	}

	/* An answer longer than rx_cap. */
	rf_conf_poll(NFCS_TECH_A);
	std_frame();
	frame.rx_cap = 4U;
	rf_conf_answer(RF_CONF_ANS_OK, long_ans, 64U);
	zassert_equal(xfer(), -EMSGSIZE);
}

ZTEST(rf_conf, test_frame_no_answer_and_late_answer)
{
	rf_conf_poll(NFCS_TECH_A);
	std_frame();
	frame.rx_bits = 99U;
	rf_conf_answer(RF_CONF_ANS_NONE, NULL, 0U);
	zassert_equal(xfer(), -ETIMEDOUT);
	zassert_equal(frame.rx_bits, 0U);

	/* The late answer to one frame is not the answer to the next. */
	std_frame();
	rf_conf_answer(RF_CONF_ANS_LATE, ans2, 16U);
	rf_conf_answer(RF_CONF_ANS_OK, tx2, 16U);
	zassert_equal(xfer(), -ETIMEDOUT);
	zassert_equal(frame.rx_bits, 0U);
	memset(rx, 0, sizeof(rx));
	zassert_equal(xfer(), 0);
	zassert_mem_equal(rx, tx2, sizeof(tx2));
}

ZTEST(rf_conf, test_frame_damage_sets_status_and_bits)
{
	static const uint8_t ans3[3] = {0x01, 0x02, 0x03};

	rf_conf_poll(NFCS_TECH_A);

	std_frame();
	rf_conf_answer(RF_CONF_ANS_FRAMING_BAD, ans3, 24U);
	zassert_equal(xfer(), -EBADMSG);
	zassert_true((frame.rx_status & NFCS_RF_RX_FRAMING_ERR) != 0U);
	zassert_true(frame.rx_bits <= 24U);

	/* After success, rx_status is 0. */
	std_frame();
	frame.rx_status = 0xFFU;
	rf_conf_answer(RF_CONF_ANS_OK, ans2, 16U);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_status, 0U);

	/* Parity is the radio's to judge only below the frame tier's own checks. */
	RF_CONF_NEED(tier_rf(NFCS_TECH_A));
	std_frame();
	frame.flags = NFCS_RF_TX_CRC;
	rf_conf_answer(RF_CONF_ANS_PARITY_BAD, ans3, 24U);
	zassert_equal(xfer(), -EBADMSG);
	zassert_true((frame.rx_status & NFCS_RF_RX_PARITY_ERR) != 0U);
	zassert_true(frame.rx_bits <= 24U);
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_frame_nfc_f_carries_len)
{
	/* LEN 06h, then the command code and four bytes (Digital 2.3 section 8.4). */
	static const uint8_t cmd[6] = {0x06, 0x00, 0xFF, 0xFF, 0x01, 0x00};
	static const uint8_t res[4] = {0x04, 0x01, 0xAA, 0xBB};
	struct rf_conf_sent s;

	rf_conf_poll(NFCS_TECH_F);
	rf_conf_frame(&frame, cmd, sizeof(cmd), rx, sizeof(rx));
	rf_conf_answer(RF_CONF_ANS_OK, res, 32U);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, 32U);
	zassert_mem_equal(rx, res, sizeof(res));
	if (rf_conf_peer()->sent != NULL) {
		(void)last_sent(&s);
		zassert_equal(s.tx_bits, 48U);
		zassert_mem_equal(s.tx, cmd, sizeof(cmd));
	}
}

ZTEST(rf_conf, test_frame_sent_as_given)
{
	struct rf_conf_sent s;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED_PEER(sent);
	std_frame();
	rf_conf_answer(RF_CONF_ANS_OK, ans2, 16U);
	zassert_equal(xfer(), 0);
	(void)last_sent(&s);
	zassert_false(s.listen);
	zassert_equal(s.tx_bits, 16U);
	zassert_mem_equal(s.tx, tx2, sizeof(tx2));
	zassert_equal(s.flags & (NFCS_RF_TX_CRC | NFCS_RF_RX_CRC), NFCS_RF_TX_CRC | NFCS_RF_RX_CRC);
}

ZTEST(rf_conf, test_frame_nfc_v_special_frame_rules)
{
	/*
	 * An NFC-V Write single block request, non-addressed: flags 42h
	 * (Data_rate_flag b2 and Option_flag b7, Address_flag b6 clear, so no
	 * UID; ISO/IEC 15693-3:2019 7.3.2, Tables 5 and 6, and 9.6), command
	 * 21h (Table 18, 10.4.2), block number 00h and 4 data bytes (Table
	 * 25). Sent as Digital 2.3 section 9.3 frames.
	 */
	static const uint8_t cmd[7] = {0x42, 0x21, 0x00, 0x11, 0x22, 0x33, 0x44};
	bool poll_a = nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U;

	/* Not on NFC-A. */
	if (poll_a) {
		rf_conf_poll(NFCS_TECH_A);
		rf_conf_frame(&frame, cmd, sizeof(cmd), rx, sizeof(rx));
		frame.flags |= NFCS_RF_SPECIAL_FRAME;
		zassert_equal(xfer(), -EINVAL);
		frame.flags = NFCS_RF_ISOLATED_EOF;
		zassert_equal(xfer(), -EINVAL);
		zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	}

	rf_conf_poll(NFCS_TECH_V);
	/* Malformed on NFC-V too. */
	rf_conf_frame(&frame, cmd, sizeof(cmd), rx, sizeof(rx));
	frame.flags |= NFCS_RF_SPECIAL_FRAME | NFCS_RF_NO_RX;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_ISOLATED_EOF | NFCS_RF_TX_CRC;
	zassert_equal(xfer(), -EINVAL);
	frame.flags = NFCS_RF_ISOLATED_EOF | NFCS_RF_SPECIAL_FRAME;
	zassert_equal(xfer(), -EINVAL);

	/* Well formed: no radio sends a Special Frame yet. */
	rf_conf_frame(&frame, cmd, sizeof(cmd), rx, sizeof(rx));
	frame.flags |= NFCS_RF_SPECIAL_FRAME;
	zassert_equal(xfer(), -ENOTSUP);
	zassert_equal(sent_count(), 0U);
	/* An Isolated EoF Frame goes out at the RF tier only (rf.h). */
	frame.flags = NFCS_RF_ISOLATED_EOF | NFCS_RF_RX_CRC;
	frame.tx = NULL;
	frame.tx_bits = 0U;
	frame.fwt_fc = V_FWT_FC;
	if (tier_rf(NFCS_TECH_V)) {
		rf_conf_answer(RF_CONF_ANS_NONE, NULL, 0U);
		zassert_equal(xfer(), -ETIMEDOUT);
		zassert_true(rf_conf_peer()->sent == NULL || sent_count() == 1U);
	} else {
		zassert_equal(xfer(), -ENOTSUP);
		zassert_equal(sent_count(), 0U);
	}
}

/*
 * NFC-B: a SENSB_REQ (APf 05h, AFI 00h, PARAM 00h; Digital 2.3 section
 * 7.6.1, Tables 25 and 26) and a 12-byte SENSB_RES (50h, NFCID0, Application
 * Data, Protocol Info; Table 28), the EoD (CRC_B, section 7.4) the radio's.
 */
ZTEST(rf_conf, test_frame_nfc_b_answer_and_damage)
{
	static const uint8_t req[3] = {0x05, 0x00, 0x00};
	static const uint8_t res[12] = {0x50, 0x11, 0x22, 0x33, 0x44, 0x00,
					0x00, 0x00, 0x00, 0x00, 0x71, 0x71};
	struct rf_conf_sent s;

	RF_CONF_NEED(tier_rf(NFCS_TECH_B));
	rf_conf_poll(NFCS_TECH_B);
	rf_conf_frame(&frame, req, sizeof(req), rx, sizeof(rx));
	rf_conf_answer(RF_CONF_ANS_OK, res, 96U);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, 96U);
	zassert_mem_equal(rx, res, sizeof(res));
	if (rf_conf_peer()->sent != NULL) {
		(void)last_sent(&s);
		zassert_equal(s.tx_bits, 24U);
		zassert_mem_equal(s.tx, req, sizeof(req));
	}

	rf_conf_frame(&frame, req, sizeof(req), rx, sizeof(rx));
	rf_conf_answer(RF_CONF_ANS_CRC_BAD, res, 96U);
	zassert_equal(xfer(), -EBADMSG);
	zassert_true((frame.rx_status & NFCS_RF_RX_CRC_ERR) != 0U);

	rf_conf_frame(&frame, req, sizeof(req), rx, sizeof(rx));
	rf_conf_answer(RF_CONF_ANS_NONE, NULL, 0U);
	zassert_equal(xfer(), -ETIMEDOUT);
	rf_conf_no_violations();
}

/*
 * NFC-V: INVENTORY_REQ in 1 slot mode (INV_FLAG 26h, 01h, MASK_LEN 0;
 * Digital 2.3 Tables 50, 51) and INVENTORY_RES (RES_FLAG 00h, DSFID, the UID
 * least significant byte first with E0h last; Table 52, Figure 34), the
 * wait above FDTV,LISTEN,MIN (Table 112). Two tags that differ in one bit of
 * the UID collide.
 */
ZTEST(rf_conf, test_frame_nfc_v_inventory_and_collision)
{
	static const uint8_t req[3] = {0x26, 0x01, 0x00};
	static const uint8_t res[10] = {0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x04, 0xE0};
	struct rf_conf_sent s;

	RF_CONF_NEED(tier_rf(NFCS_TECH_V));
	rf_conf_poll(NFCS_TECH_V);
	rf_conf_frame(&frame, req, sizeof(req), rx, sizeof(rx));
	frame.fwt_fc = V_FWT_FC;
	rf_conf_answer(RF_CONF_ANS_OK, res, 80U);
	zassert_equal(xfer(), 0);
	zassert_equal(frame.rx_bits, 80U);
	zassert_mem_equal(rx, res, sizeof(res));
	if (rf_conf_peer()->sent != NULL) {
		(void)last_sent(&s);
		zassert_equal(s.tx_bits, 24U);
		zassert_mem_equal(s.tx, req, sizeof(req));
	}

	/* The next slot: an Isolated EoF Frame, answered. */
	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_ISOLATED_EOF | NFCS_RF_RX_CRC,
				       .fwt_fc = V_FWT_FC,
				       .rx = rx,
				       .rx_cap = sizeof(rx)};
	rf_conf_answer(RF_CONF_ANS_OK, res, 80U);
	zassert_equal(xfer(), 0);
	zassert_mem_equal(rx, res, sizeof(res));

	rf_conf_frame(&frame, req, sizeof(req), rx, sizeof(rx));
	frame.fwt_fc = V_FWT_FC;
	{
		const struct rf_conf_answer a = {
			.kind = RF_CONF_ANS_COLLISION, .data = res, .bits = 80U, .coll_bit = 27U};

		RF_CONF_NEED_PEER(answer);
		rf_conf_peer()->answer(&a);
	}
	zassert_equal(xfer(), -EBADMSG);
	zassert_true((frame.rx_status & NFCS_RF_RX_COLLISION) != 0U);

	rf_conf_frame(&frame, req, sizeof(req), rx, sizeof(rx));
	frame.fwt_fc = V_FWT_FC;
	rf_conf_answer(RF_CONF_ANS_CRC_BAD, res, 80U);
	zassert_equal(xfer(), -EBADMSG);
	zassert_true((frame.rx_status & NFCS_RF_RX_CRC_ERR) != 0U);
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_field_on_off_idempotent_and_collision_avoidance)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	rf_conf_poll(NFCS_TECH_A);
	zassert_equal(nfcs_rf_field(rf, true), 0);
	zassert_equal(nfcs_rf_field(rf, false), 0);
	zassert_equal(nfcs_rf_field(rf, false), 0);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}
	zassert_equal(nfcs_rf_field(rf, true), 0);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_true(rf_conf_peer()->field_on());
	}

	/* Another device's field: the radio does not switch its own on (Activity 2.3 3.3). */
	RF_CONF_NEED_PEER(external_field);
	zassert_equal(nfcs_rf_field(rf, false), 0);
	rf_conf_peer()->external_field(true);
	zassert_equal(nfcs_rf_field(rf, true), -EAGAIN);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}
	std_frame();
	zassert_equal(xfer(), -EBUSY);
	rf_conf_peer()->external_field(false);
	zassert_equal(nfcs_rf_field(rf, true), 0);
	rf_conf_no_violations();
}
