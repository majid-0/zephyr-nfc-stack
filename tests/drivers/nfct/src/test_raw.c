/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.3.2 (Short Frame), 6.3.3 (Standard Frame:
 *          8 data bits lsb first, then the odd parity bit), 6.4 (CRC_A), 6.6.2 (ALL_REQ), 6.9.1
 *          (Table 21, SLP_REQ) and 6.10.1 (Table 22, FDTA,LISTEN);
 *          Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.4 to 8.13.7 and 8.13.14.61 to
 *          8.13.14.64
 */

/*
 * Listening with caller parity: the exact bits on air both ways. Each vector
 * below is written out by hand from Digital 2.3 section 6.3.3: per byte its
 * 8 data bits, least significant first, then its parity bit; the stream is
 * stored least significant bit first, bit i at bit (i % 8) of byte i / 8.
 */

#include <errno.h>
#include <string.h>

#include "common.h"

/*
 * FF 00 A5 with the odd parity of each (1, 1, 1: 8, 0 and 4 ones): bits 0-7
 * of FF, P at 8, 00 at 9-16, P at 17, A5 at 18-25, P at 26; 27 bits.
 */
static const uint8_t v3[3] = {0xFF, 0x00, 0xA5};
static const uint8_t v3_par_ok = 0x07;
static const uint8_t v3_air_ok[4] = {0xFF, 0x01, 0x96, 0x06};
/* The same with every parity bit inverted: bits 8, 17 and 26 cleared. */
static const uint8_t v3_air_inv[4] = {0xFF, 0x00, 0x94, 0x02};
#define V3_AIR_BITS 27U

/* 01 80: odd parity 0 and 0 (one 1 each): 1 at bit 0, P at 8, 1 at bit 16, P at 17; 18 bits. */
static const uint8_t v2[2] = {0x01, 0x80};
static const uint8_t v2_air_ok[3] = {0x01, 0x00, 0x01};
static const uint8_t v2_air_inv[3] = {0x01, 0x01, 0x03};
#define V2_AIR_BITS 18U

/* 30 04 and its CRC_A 26 EE (Digital 2.3 section 6.4); odd parity 1, 0, 0, 1. */
static const uint8_t cmd[2] = {0x30, 0x04};
static const uint8_t cmd_crc[4] = {0x30, 0x04, 0x26, 0xEE};
static const uint8_t cmd_crc_par = 0x09;

static uint8_t rx_par[DIV_ROUND_UP(sizeof(t_rx), 8U)];

static int raw_wait(k_timeout_t timeout)
{
	memset(&t_evt, 0, sizeof(t_evt));
	memset(t_rx, 0xCC, sizeof(t_rx));
	memset(rx_par, 0xCC, sizeof(rx_par));
	return nfct_wait_par(t_dev, &t_evt, t_rx, rx_par, sizeof(t_rx), timeout);
}

static void raw_expect_frame(size_t bits)
{
	int ret = raw_wait(T_WAIT);

	zassert_equal(ret, 0, "wait: %d", ret);
	zassert_equal(t_evt.type, NFCT_EVT_FRAME, "event %d", t_evt.type);
	zassert_equal(t_evt.rx_bits, bits, "%zu bits", t_evt.rx_bits);
}

static void raw_selected(const struct nfct_id *id)
{
	uint8_t sel_res = 0xFF;
	int ret;

	(void)nfct_open(t_dev, NULL, NULL);
	zassert_equal(nfct_listen_start_opts(t_dev, id, NFCT_LISTEN_CALLER_PARITY), 0);
	/* Collision resolution runs with the standard configuration. */
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_RESET);
	nfct_model_field(true);
	ret = raw_wait(T_WAIT);
	zassert_equal(ret, 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(sel_res, id->sel_res);
	ret = raw_wait(T_WAIT);
	zassert_equal(ret, 0);
	zassert_equal(t_evt.type, NFCT_EVT_SELECTED);
	/* From SELECTED on: SoF, no parity, no CRC (RXD.FRAMECONFIG, section 8.13.14.63). */
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_SOF);
	zassert_true(nfct_model_rx_ready());
}

static void reader_air(const uint8_t *air, size_t bits)
{
	zassert_equal(nfct_model_reader_send_air(air, bits), 0);
}

static void last_sent(struct nfct_model_frame *f)
{
	zassert_true(nfct_model_sent_count() > 0U);
	zassert_true(nfct_model_sent(nfct_model_sent_count() - 1U, f));
}

ZTEST(nfct, test_raw_options_and_calls_of_the_other_mode)
{
	t_open();
	zassert_equal(nfct_listen_start_opts(t_dev, &t_id4, BIT(1)), -EINVAL);
	zassert_equal(nfct_listen_start_opts(t_dev, &t_id4, 0U), 0);
	zassert_equal(nfct_listen_stop(t_dev), 0);

	raw_selected(&t_id4);
	/* nfct_wait() has nowhere to put parity bits. */
	zassert_equal(t_wait(K_NO_WAIT), -EINVAL);
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	/* Whole bytes go with their parity bits; CRC_A is not the peripheral's here. */
	zassert_equal(nfct_send(t_dev, v3, 24U, 0U), -EINVAL);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, NFCT_SEND_CRC), -EINVAL);
	zassert_equal(nfct_send_par(t_dev, v3, NULL, 24U, 0U), -EINVAL);
	zassert_equal(nfct_send_par(t_dev, NULL, &v3_par_ok, 24U, 0U), -EINVAL);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 0U, 0U), -EINVAL);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 12U, 0U), -EINVAL);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U,
				    NFCT_SEND_THEN_IDLE | NFCT_SEND_THEN_SLEEP),
		      -EINVAL);
	zassert_equal(nfct_model_sent_count(), 0U, "nothing was sent");
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, 0U), 0);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, 0U), -EBUSY, "no frame waits");
	zassert_equal(nfct_listen_stop(t_dev), 0);

	/* Without caller parity, nfct_send_par() is not the call; a new field for the new listen.
	 */
	zassert_equal(nfct_close(t_dev), 0);
	nfct_model_field(false);
	t_selected(&t_id4);
	t_frame(cmd, sizeof(cmd));
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, 0U), -EINVAL);
	zassert_equal(nfct_send(t_dev, v3, 24U, NFCT_SEND_CRC), 0);
}

ZTEST(nfct, test_raw_frame_with_correct_parity)
{
	struct nfct_model_frame f;

	raw_selected(&t_id4);
	/* In: the reader's stream, parity bits as data. */
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	zassert_mem_equal(t_rx, v3, sizeof(v3));
	zassert_equal(rx_par[0], v3_par_ok);
	/* Out: the same bytes and parity bits, 9 bits each, no CRC_A. */
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, 0U), 0);
	last_sent(&f);
	zassert_false(f.parity);
	zassert_false(f.crc);
	zassert_true(f.sof);
	zassert_equal(f.air_bits, V3_AIR_BITS);
	zassert_mem_equal(f.air, v3_air_ok, sizeof(v3_air_ok));
	/* TXD.AMOUNT counts all 27: 3 bytes and 3 bits (section 8.13.14.62). */
	zassert_equal(nfct_model_reg(NFCT_TXD_AMOUNT), (3U << NFCT_AMOUNT_DATABYTES_SHIFT) | 3U);
	zassert_equal(nfct_model_reg(NFCT_TXD_FRAMECONFIG), NFCT_TXD_FRAMECONFIG_SOF);

	/* A standard frame from the reader comes with its CRC_A as data. */
	t_send(cmd, 16U, NFCT_MODEL_CRC);
	raw_expect_frame(32U);
	zassert_mem_equal(t_rx, cmd_crc, sizeof(cmd_crc));
	zassert_equal(rx_par[0], cmd_crc_par);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
}

ZTEST(nfct, test_raw_frame_with_every_parity_bit_inverted)
{
	struct nfct_model_frame f;
	const uint8_t inv = (uint8_t)~v3_par_ok & 0x07U;

	raw_selected(&t_id4);
	reader_air(v3_air_inv, V3_AIR_BITS);
	/* Nothing is checked: delivered as received, not dropped. */
	raw_expect_frame(24U);
	zassert_mem_equal(t_rx, v3, sizeof(v3));
	zassert_equal(rx_par[0], 0x00);
	zassert_equal(nfct_send_par(t_dev, v3, &inv, 24U, 0U), 0);
	last_sent(&f);
	zassert_equal(f.air_bits, V3_AIR_BITS);
	zassert_mem_equal(f.air, v3_air_inv, sizeof(v3_air_inv));

	/* A two-byte frame both ways, then its inverse. */
	reader_air(v2_air_ok, V2_AIR_BITS);
	raw_expect_frame(16U);
	zassert_mem_equal(t_rx, v2, sizeof(v2));
	zassert_equal(rx_par[0], 0x00);
	zassert_equal(nfct_send_par(t_dev, v2, (const uint8_t[]){0x03}, 16U, 0U), 0);
	last_sent(&f);
	zassert_equal(f.air_bits, V2_AIR_BITS);
	zassert_mem_equal(f.air, v2_air_inv, sizeof(v2_air_inv));
	/* A standard frame whose first parity bit the reader got wrong comes as it was. */
	t_send(cmd, 16U, NFCT_MODEL_CRC | NFCT_MODEL_BAD_PARITY);
	raw_expect_frame(32U);
	zassert_equal(rx_par[0], cmd_crc_par ^ 0x01U);
	zassert_equal(nfct_model_state(), NFCT_MODEL_ACTIVE);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
}

ZTEST(nfct, test_raw_four_bit_answer)
{
	struct nfct_model_frame f;
	static const uint8_t ack = 0x0A;

	raw_selected(&t_id4);
	reader_air(v2_air_ok, V2_AIR_BITS);
	raw_expect_frame(16U);
	/* Fewer than 8 bits: no parity bit (Digital 2.3 section 6.3.2), tx_par not read. */
	zassert_equal(nfct_send_par(t_dev, &ack, NULL, 4U, 0U), 0);
	last_sent(&f);
	zassert_equal(f.air_bits, 4U);
	zassert_equal(f.air[0] & 0x0FU, 0x0AU);
	zassert_equal(nfct_model_reg(NFCT_TXD_AMOUNT), 4U);
	/* nfct_send() takes it too. */
	reader_air(v2_air_ok, V2_AIR_BITS);
	raw_expect_frame(16U);
	zassert_equal(nfct_send(t_dev, &ack, 4U, 0U), 0);
	last_sent(&f);
	zassert_equal(f.air_bits, 4U);
	zassert_equal(f.air[0] & 0x0FU, 0x0AU);
}

ZTEST(nfct, test_raw_odd_bit_counts)
{
	/* 2 whole groups and 3 bits: 01 80 with parity, then 101b (bits 18-20). */
	static const uint8_t air21[3] = {0x01, 0x00, 0x15};
	/* 1 whole group and 8 bits: FF with its parity, then A5 without one (bits 9-16). */
	static const uint8_t air17[3] = {0xFF, 0x4B, 0x01};

	raw_selected(&t_id4);
	/* A 7-bit short frame, ALL_REQ 52h (Digital 2.3 section 6.6.2): no parity bit. */
	reader_air((const uint8_t[]){0x52}, 7U);
	raw_expect_frame(7U);
	zassert_equal(t_rx[0] & 0x7FU, 0x52U);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);

	reader_air(air21, 21U);
	raw_expect_frame(19U);
	zassert_mem_equal(t_rx, v2, sizeof(v2));
	zassert_equal(t_rx[2] & 0x07U, 0x05U);
	zassert_equal(rx_par[0] & 0x03U, 0x00U);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);

	/* Chosen: 8 bits after the last group are a byte whose parity bit reads 0. */
	reader_air(air17, 17U);
	raw_expect_frame(16U);
	zassert_equal(t_rx[0], 0xFF);
	zassert_equal(t_rx[1], 0xA5);
	zassert_equal(rx_par[0] & 0x03U, 0x01U);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);

	/* A 9-bit frame: one byte and its parity bit. */
	reader_air((const uint8_t[]){0x00, 0x01}, 9U);
	raw_expect_frame(8U);
	zassert_equal(t_rx[0], 0x00);
	zassert_equal(rx_par[0] & 0x01U, 0x01U);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
}

ZTEST(nfct, test_raw_answer_on_the_bit_grid)
{
	struct nfct_model_frame f;

	raw_selected(&t_id4);
	/* The last bit on air is the parity bit of A5, 1: n x 128 + 84 (Table 22). */
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	zassert_equal(nfct_model_reg(NFCT_FRAMEDELAYMODE), NFCT_FRAMEDELAYMODE_WINDOWGRID);
	zassert_equal(nfct_send_par(t_dev, v2, (const uint8_t[]){0x00}, 16U, 0U), 0);
	last_sent(&f);
	zassert_equal(f.start_fc, (9U * 128U) + 84U, "start %u", f.start_fc);
	/* Inverted, it is 0: + 20; later on the timer, a later grid point. */
	reader_air(v3_air_inv, V3_AIR_BITS);
	raw_expect_frame(24U);
	nfct_model_advance_fc(12U * 128U);
	zassert_equal(nfct_send_par(t_dev, v2, (const uint8_t[]){0x00}, 16U, 0U), 0);
	last_sent(&f);
	zassert_equal(f.start_fc, (12U * 128U) + 20U, "start %u", f.start_fc);
}

ZTEST(nfct, test_raw_largest_frame)
{
	static uint8_t big[NFCT_RAW_MAX_FRAME + 1U];
	static uint8_t par[DIV_ROUND_UP(NFCT_RAW_MAX_FRAME + 1U, 8U)];
	static uint8_t air[NFCT_MODEL_AIR_MAX];
	struct nfct_model_frame f;
	size_t n = (NFCT_RAW_MAX_FRAME + 1U) * 9U;

	for (size_t i = 0; i < sizeof(big); i++) {
		big[i] = (uint8_t)i;
	}
	memset(par, 0x5A, sizeof(par));
	memset(air, 0x3C, sizeof(air));
	raw_selected(&t_id4);
	/* One byte more than fits MAXLEN with its parity bits: OVERRUN. */
	reader_air(air, n);
	zassert_equal(raw_wait(T_WAIT), -EMSGSIZE);
	/* The largest fits: 228 x 9 = 2052 bits in 257 bytes. */
	reader_air(air, n - 9U);
	raw_expect_frame(8U * NFCT_RAW_MAX_FRAME);
	zassert_equal(nfct_send_par(t_dev, big, par, 8U * (NFCT_RAW_MAX_FRAME + 1U), 0U),
		      -EMSGSIZE);
	zassert_equal(nfct_send_par(t_dev, big, par, 8U * NFCT_RAW_MAX_FRAME, 0U), 0);
	last_sent(&f);
	zassert_equal(f.air_bits, 9U * NFCT_RAW_MAX_FRAME);
	zassert_equal(nfct_model_reg(NFCT_TXD_AMOUNT), (256U << NFCT_AMOUNT_DATABYTES_SHIFT) | 4U);
	/* Room for fewer bytes than the frame holds: dropped. */
	reader_air(v3_air_ok, V3_AIR_BITS);
	zassert_equal(nfct_wait_par(t_dev, &t_evt, t_rx, rx_par, 2U, T_WAIT), -EMSGSIZE);
}

/* The FIELDDETECTED_ACTIVATE shortcut is used: the crystal held, no activation delay (8.13.1). */
#define RAW_ACT_SHORT                                                                              \
	(!IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD) &&                                     \
	 (CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US == 0))

/*
 * The way back of a raw listen ends in the sense mode: collision resolution switched off at
 * SELECTED (CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n) and the shortcut used.
 */
#define RAW_BACK_SENSE (RAW_ACT_SHORT && !IS_ENABLED(CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON))

/*
 * After a way back to @p st with the field on. With RAW_BACK_SENSE it ends in the sense mode and
 * is reported as a field loss, and the reader switches the field off and on (test below);
 * otherwise the peripheral is in @p st and answers collision resolution at once.
 */
static void raw_back(enum nfct_model_state st)
{
	if (!RAW_BACK_SENSE) {
		zassert_equal(nfct_model_state(), st, "state %d", nfct_model_state());
		return;
	}
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE, "state %d", nfct_model_state());
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_OFF);
	nfct_model_field(false);
	nfct_model_field(true);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
}

ZTEST(nfct, test_raw_sleep_and_collision_resolution_again)
{
	/* SLP_REQ 50 00, CRC_A 57 CD, odd parity 1, 1, 0, 0 (Table 21; section 6.4). */
	static const uint8_t slp[4] = {0x50, 0x00, 0x57, 0xCD};
	static const uint8_t slp_par_ok = 0x03;
	uint8_t air[5] = {0};
	uint8_t sel_res;
	size_t n = 0U;

	for (size_t i = 0; i < 4U; i++) {
		for (size_t b = 0; b < 9U; b++) {
			uint32_t v = (b < 8U) ? ((slp[i] >> b) & 1U) : ((slp_par_ok >> i) & 1U);

			air[n / 8U] |= (uint8_t)(v << (n % 8U));
			n++;
		}
	}
	raw_selected(&t_id4);
	/* With a wrong parity bit it is no SLP_REQ: the caller's frame. */
	air[1] ^= 0x01U;
	reader_air(air, n);
	raw_expect_frame(32U);
	zassert_mem_equal(t_rx, slp, sizeof(slp));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
	air[1] ^= 0x01U;
	reader_air(air, n);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_SLEEP);
	/* Both configurations back to the reset values for collision resolution. */
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_RESET);
	zassert_equal(nfct_model_reg(NFCT_TXD_FRAMECONFIG), NFCT_TXD_FRAMECONFIG_RESET);
	raw_back(NFCT_MODEL_SLEEP);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_SELECTED);
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_SOF);

	/* Then idle after an answer, and the field lost: back each time. */
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, NFCT_SEND_THEN_IDLE), 0);
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_RESET);
	raw_back(NFCT_MODEL_IDLE);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_SELECTED);
	nfct_model_field(false);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_DESELECTED);
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_RESET);
	zassert_equal(nfct_model_reg(NFCT_TXD_FRAMECONFIG), NFCT_TXD_FRAMECONFIG_RESET);

	/* Stopped while selected after a raw answer: the next start restores both. */
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_OFF);
	nfct_model_field(true);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_SELECTED);
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, 0U), 0);
	zassert_equal(nfct_model_reg(NFCT_TXD_FRAMECONFIG), NFCT_TXD_FRAMECONFIG_SOF);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_listen_start(t_dev, &t_id4), 0);
	zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_RESET);
	zassert_equal(nfct_model_reg(NFCT_TXD_FRAMECONFIG), NFCT_TXD_FRAMECONFIG_RESET);
}

/*
 * With CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n and the shortcut, the way back to sleep or
 * idle with collision resolution off triggers no TASKS_ACTIVATE: TASKS_ACTIVATE right after
 * TASKS_SENSE with a field present is the suspected way into a RampUp that lasted on the bench
 * (doc/status.md, "NFCT without a field"). It ends in the sense mode with collision resolution on
 * and the shortcut armed, and is reported as a field loss; the reader's next field activates the
 * peripheral, which is selected again. The same after an answer sent with NFCT_SEND_THEN_IDLE.
 */
ZTEST(nfct, test_raw_way_back_ends_in_the_sense_mode)
{
	uint8_t sel_res;

	if (!RAW_BACK_SENSE) {
		ztest_test_skip();
	}
	raw_selected(&t_id4);
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_SLEEP), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE, "state %d", nfct_model_state());
	zassert_equal(nfct_model_reg(NFCT_SHORTS) & NFCT_SHORTS_FIELDDETECTED_ACTIVATE,
		      NFCT_SHORTS_FIELDDETECTED_ACTIVATE);
	zassert_equal(nfct_model_reg(NFCT_AUTOCOLRESCONFIG), NFCT_AUTOCOLRESCONFIG_BIT1);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_OFF);
	nfct_model_field(false);
	nfct_model_field(true);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_SELECTED);
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, NFCT_SEND_THEN_IDLE), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE, "state %d", nfct_model_state());
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_OFF);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
}

/*
 * SLP_REQ 50 00, CRC_A 57 CD, odd parity 1, 1, 0, 0, 36 bits on air (Table 21; section 6.4), as
 * in the case above.
 */
static size_t slp_req_air(uint8_t air[5])
{
	static const uint8_t slp[4] = {0x50, 0x00, 0x57, 0xCD};
	static const uint8_t slp_par_ok = 0x03;
	size_t n = 0U;

	memset(air, 0, 5U);
	for (size_t i = 0; i < 4U; i++) {
		for (size_t b = 0; b < 9U; b++) {
			uint32_t v = (b < 8U) ? ((slp[i] >> b) & 1U) : ((slp_par_ok >> i) & 1U);

			air[n / 8U] |= (uint8_t)(v << (n % 8U));
			n++;
		}
	}
	return n;
}

/*
 * The poll of an NFC-A reader that resolves each card, puts it to sleep with SLP_REQ and then, in
 * the same field, wakes it with ALL_REQ and selects it (Activity 2.3 sections 9.3 and 9.4; the
 * ST25R3916 with the digital backend on the bench, doc/status.md). A raw card must answer that
 * ALL_REQ and be selected again with no field off and on, as many times as the reader does it,
 * and then exchange frames with caller parity. Not with RAW_BACK_SENSE, whose way back needs the
 * field off and on (the case above).
 */
ZTEST(nfct, test_raw_woken_from_sleep_in_the_same_field)
{
	uint8_t air[5];
	size_t n = slp_req_air(air);
	uint8_t sel_res = 0xFF;

	if (RAW_BACK_SENSE) {
		ztest_test_skip();
	}
	raw_selected(&t_id4);
	for (int round = 0; round < 3; round++) {
		reader_air(air, n);
		zassert_equal(raw_wait(T_WAIT), 0, "round %d", round);
		zassert_equal(t_evt.type, NFCT_EVT_SLEEP, "round %d: event %d", round, t_evt.type);
		zassert_equal(nfct_model_state(), NFCT_MODEL_SLEEP, "round %d: state %d", round,
			      nfct_model_state());
		zassert_equal(nfct_model_reader_activate(&sel_res), 0, "round %d", round);
		zassert_equal(sel_res, t_id4.sel_res);
		zassert_equal(raw_wait(T_WAIT), 0, "round %d", round);
		zassert_equal(t_evt.type, NFCT_EVT_SELECTED, "round %d: event %d", round,
			      t_evt.type);
		zassert_equal(nfct_model_reg(NFCT_RXD_FRAMECONFIG), NFCT_RXD_FRAMECONFIG_SOF);
		if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON)) {
			/* Kept on while selected, with caller parity too. */
			zassert_equal(nfct_model_reg(NFCT_AUTOCOLRESCONFIG),
				      NFCT_AUTOCOLRESCONFIG_BIT1);
		}
		reader_air(v3_air_ok, V3_AIR_BITS);
		raw_expect_frame(24U);
		zassert_mem_equal(t_rx, v3, sizeof(v3));
		zassert_equal(nfct_send_par(t_dev, v3, &v3_par_ok, 24U, 0U), 0);
	}
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
}

/*
 * The field goes before the way back to sleep: the way back is not activated without it (an
 * activation without a field cannot be stopped, doc/status.md, "NFCT without a field"). It
 * ends in the sense mode and is reported as a field loss; the listen stops with 0, and the next
 * field is reported and selected.
 */
ZTEST(nfct, test_raw_way_back_without_a_field)
{
	uint8_t sel_res;

	raw_selected(&t_id4);
	reader_air(v3_air_ok, V3_AIR_BITS);
	raw_expect_frame(24U);
	nfct_model_field(false);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_SLEEP), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SENSE);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_OFF);
	zassert_equal(raw_wait(K_NO_WAIT), -EAGAIN);
	nfct_model_field(true);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(raw_wait(T_WAIT), 0);
	zassert_equal(t_evt.type, NFCT_EVT_SELECTED);
	zassert_equal(nfct_listen_stop(t_dev), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
}
