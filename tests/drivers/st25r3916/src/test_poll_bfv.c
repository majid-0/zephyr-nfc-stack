/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, Tables 23, 25, 33 to 35 (DS13541 Tables 24, 26,
 *          34 to 36), section 4.4.4;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.4, 8.4, 9.1 to 9.4, 9.6
 */

/*
 * st25r3916_poll_setup() and st25r3916_poll_transceive() against the
 * emulated chip with modelled NFC-B, NFC-F and NFC-V cards
 * (st25r3916_emul_bfv.h).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "st25r3916_emul_bfv.h"
#include "test_common.h"

/* A wait well above every default answer delay of the emulated cards. */
#define WAIT_FC 20000U

/* What a card saw last and how it answers. */
struct card {
	struct st25r3916_emul_card_rx last;
	uint8_t seen[64];
	uint32_t frames;
	uint32_t fields;
	uint8_t answer[32];
	size_t answer_len;
	uint32_t delay_fc;
	bool bad_eod;
	bool silent;
};

static struct card cards[2];

static void card_field(void *ctx, bool on)
{
	struct card *c = ctx;

	if (on) {
		c->fields++;
	}
}

static bool card_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
		       struct st25r3916_emul_card_tx *tx)
{
	struct card *c = ctx;

	c->frames++;
	c->last = *rx;
	if ((rx->data != NULL) && (rx->len <= sizeof(c->seen))) {
		memcpy(c->seen, rx->data, rx->len);
	}
	if (c->silent || (c->answer_len == 0U)) {
		return false;
	}
	memcpy(tx->data, c->answer, c->answer_len);
	tx->len = c->answer_len;
	tx->delay_fc = c->delay_fc;
	tx->bad_eod = c->bad_eod;

	return true;
}

static void card_in(const struct test_chip *chip, enum st25r3916_emul_card_tech tech, size_t i)
{
	const struct st25r3916_emul_card card = {
		.tech = tech, .field = card_field, .frame = card_frame, .ctx = &cards[i]};

	zassert_ok(st25r3916_emul_card_add(chip->emul, &card));
}

static void reader(const struct test_chip *chip, enum st25r3916_poll_tech tech)
{
	st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
	st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
	st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON));
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME));
	zassert_ok(st25r3916_poll_setup(chip->dev, tech), "%s", chip->name);
	zassert_ok(st25r3916_field_on(chip->dev));
}

static int send(const struct test_chip *chip, uint32_t flags, const uint8_t *tx, size_t tx_len,
		uint8_t *rx, size_t rx_cap, struct st25r3916_poll_frame *f)
{
	*f = (struct st25r3916_poll_frame){
		.flags = flags,
		.tx = tx,
		.tx_len = tx_len,
		.no_response_fc = WAIT_FC,
		.rx = rx,
		.rx_cap = rx_cap,
	};

	return st25r3916_poll_transceive(chip->dev, f);
}

static void bfv_before(void *fixture)
{
	test_before(fixture);
	memset(cards, 0, sizeof(cards));
}

static void bfv_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_emul_cards_clear(test_chips[i]->emul);
	}
	test_after(fixture);
}

ZTEST_SUITE(st25r3916_poll_bfv, NULL, test_setup, bfv_before, bfv_after, NULL);

/* Mode, bit rate and stream mode registers per technology (DS12484 Tables 23, 25, 33). */
ZTEST(st25r3916_poll_bfv, test_setup_registers)
{
	static const struct {
		enum st25r3916_poll_tech tech;
		uint8_t mode;
		uint8_t rate;
	} rows[] = {
		/* om 0010b, tr_am; fc/128 */
		{ST25R3916_POLL_B, (2U << 3) | BIT(2), 0x00},
		/* om 0011b, tr_am; fc/64, fc/32 */
		{ST25R3916_POLL_F212, (3U << 3) | BIT(2), 0x11},
		{ST25R3916_POLL_F424, (3U << 3) | BIT(2), 0x22},
		/* om 1110b, OOK */
		{ST25R3916_POLL_V, 14U << 3, 0x00},
	};

	for (size_t c = 0; c < ARRAY_SIZE(test_chips); c++) {
		const struct test_chip *chip = test_chips[c];

		for (size_t i = 0; i < ARRAY_SIZE(rows); i++) {
			reader(chip, rows[i].tech);
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_MODE_DEFINITION),
				      rows[i].mode, "%s row %u", chip->name, i);
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_BIT_RATE_DEFINITION),
				      rows[i].rate, "%s row %u", chip->name, i);
		}
		/* scf 01b, scp 11b, stx 000b (DS12484 Tables 33 to 35). */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_STREAM_MODE_DEFINITION), 0x38);
		zassert_equal(st25r3916_poll_setup(chip->dev, (enum st25r3916_poll_tech)9),
			      -EINVAL);
	}
}

/* A frame needs a B, F or V mode: after st25r3916_nfca_setup() it is refused. */
ZTEST(st25r3916_poll_bfv, test_needs_poll_setup)
{
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_poll_frame f;
	uint8_t rx[8];

	reader(chip, ST25R3916_POLL_B);
	zassert_ok(st25r3916_nfca_setup(chip->dev));
	zassert_equal(send(chip, 0, (const uint8_t[]){0x05}, 1, rx, sizeof(rx), &f), -EINVAL);
}

ZTEST(st25r3916_poll_bfv, test_b_frame_and_answer)
{
	static const uint8_t req[] = {0x05, 0x00, 0x00};
	static const uint8_t res[] = {0x50, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

	for (size_t c = 0; c < ARRAY_SIZE(test_chips); c++) {
		const struct test_chip *chip = test_chips[c];
		struct st25r3916_poll_frame f;
		uint8_t rx[16];

		memset(cards, 0, sizeof(cards));
		memcpy(cards[0].answer, res, sizeof(res));
		cards[0].answer_len = sizeof(res);
		card_in(chip, ST25R3916_EMUL_CARD_B, 0);
		reader(chip, ST25R3916_POLL_B);
		zassert_equal(cards[0].fields, 1);

		zassert_ok(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				sizeof(req), rx, sizeof(rx), &f),
			   "%s", chip->name);
		zassert_true(cards[0].last.eod_ok, "the chip's CRC_B is right");
		zassert_equal(cards[0].last.len, sizeof(req));
		zassert_mem_equal(cards[0].seen, req, sizeof(req));
		zassert_equal(f.rx_len, sizeof(res));
		zassert_mem_equal(rx, res, sizeof(res));

		/* Without RX_CRC the EoD stays in the answer. */
		zassert_ok(send(chip, ST25R3916_POLL_TX_CRC, req, sizeof(req), rx, sizeof(rx), &f));
		zassert_equal(f.rx_len, sizeof(res) + 2U);

		/* A wrong EoD is a CRC error. */
		cards[0].bad_eod = true;
		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				   sizeof(req), rx, sizeof(rx), &f),
			      -EBADMSG);
		zassert_true((f.damage & ST25R3916_NFCA_DAMAGE_CRC) != 0U);
		cards[0].bad_eod = false;

		/* No room. */
		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				   sizeof(req), rx, 4, &f),
			      -EMSGSIZE);

		/* Silence. */
		cards[0].silent = true;
		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				   sizeof(req), rx, sizeof(rx), &f),
			      -ETIMEDOUT);
		st25r3916_emul_cards_clear(chip->emul);
	}
}

/* Two NFC-B cards answering at once: one damaged frame. */
ZTEST(st25r3916_poll_bfv, test_b_two_cards)
{
	const struct test_chip *chip = &test_chip_b;
	struct st25r3916_poll_frame f;
	uint8_t rx[16];

	for (size_t i = 0; i < 2; i++) {
		cards[i].answer[0] = 0x50;
		cards[i].answer[1] = (uint8_t)(0x10 + i);
		cards[i].answer_len = 12;
		card_in(chip, ST25R3916_EMUL_CARD_B, i);
	}
	reader(chip, ST25R3916_POLL_B);
	zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC,
			   (const uint8_t[]){0x05, 0x00, 0x00}, 3, rx, sizeof(rx), &f),
		      -EBADMSG);
}

/*
 * A SENSB_RES whose SoS starts at the latest a listener may start it, TR0B,MAX + TR1B,MAX =
 * 4096 + 3200 = 7296/fc (listen values, Digital 2.3 Table 110), is received with the wait set to
 * FWTB,SENSB, 7680/fc (Req 7.9.1.5, Table 110): the wait covers the SoS the chip receives before
 * it counts the answer as started (st25r3916_emul_bfv.c, BFV_B_SOS_ETU). Seen on the bench with
 * a PN7160 card: with 512/fc on top of the wait, no SENSB_RES was ever received.
 */
ZTEST(st25r3916_poll_bfv, test_b_sensb_res_at_the_latest_sos)
{
	static const uint8_t req[] = {0x05, 0x00, 0x08};
	static const uint8_t res[] = {0x50, 0x08, 0x11, 0x22, 0x33, 0x5A,
				      0x6B, 0x7C, 0x8D, 0x00, 0x81, 0x70};

	for (size_t c = 0; c < ARRAY_SIZE(test_chips); c++) {
		const struct test_chip *chip = test_chips[c];
		struct st25r3916_poll_frame f;
		uint8_t rx[16];

		memset(cards, 0, sizeof(cards));
		memcpy(cards[0].answer, res, sizeof(res));
		cards[0].answer_len = sizeof(res);
		cards[0].delay_fc = 4096U + 3200U;
		card_in(chip, ST25R3916_EMUL_CARD_B, 0);
		reader(chip, ST25R3916_POLL_B);
		f = (struct st25r3916_poll_frame){
			.flags = ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC,
			.tx = req,
			.tx_len = sizeof(req),
			.no_response_fc = 7680U,
			.rx = rx,
			.rx_cap = sizeof(rx),
		};
		zassert_ok(st25r3916_poll_transceive(chip->dev, &f), "%s", chip->name);
		zassert_equal(f.rx_len, sizeof(res));
		zassert_mem_equal(rx, res, sizeof(res));
		st25r3916_emul_cards_clear(chip->emul);
	}
}

/*
 * An NFC-B answer whose SoS ends after the wait plus the longest SoS, FWTB,SENSB + 1424 + 400 =
 * 9504/fc (Table 110, poll values of tB,LISTEN,S,1 and S,2; the No-response timer's 64/fc step
 * makes it 9536/fc), is not received: the chip layer does not wait for it.
 */
ZTEST(st25r3916_poll_bfv, test_b_answer_after_the_wait)
{
	static const uint8_t req[] = {0x05, 0x00, 0x08};
	const struct test_chip *chip = &test_chip_b;
	struct st25r3916_poll_frame f = {
		.flags = ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC,
		.tx = req,
		.tx_len = sizeof(req),
		.no_response_fc = 7680U,
	};
	uint8_t rx[16];

	f.rx = rx;
	f.rx_cap = sizeof(rx);
	cards[0].answer[0] = 0x50;
	cards[0].answer_len = 12U;
	/* SoS start 8064/fc, its end (12 etu, 1536/fc) at 9600/fc. */
	cards[0].delay_fc = 8064U;
	card_in(chip, ST25R3916_EMUL_CARD_B, 0);
	reader(chip, ST25R3916_POLL_B);
	zassert_equal(st25r3916_poll_transceive(chip->dev, &f), -ETIMEDOUT);
}

/* NFC-F: LEN first both ways (Digital 2.3 section 8.4); CRC_F of the chip layer. */
ZTEST(st25r3916_poll_bfv, test_f_frame_and_answer)
{
	static const uint8_t req[] = {0x06, 0x00, 0xFF, 0xFF, 0x00, 0x00};
	static const uint8_t res[] = {0x12, 0x01, 1,  2,  3,  4,  5,  6,  7,
				      8,    9,    10, 11, 12, 13, 14, 15, 16};

	for (size_t r = 0; r < 2; r++) {
		const struct test_chip *chip = test_chips[r];
		struct st25r3916_poll_frame f;
		uint8_t rx[32];

		memset(cards, 0, sizeof(cards));
		memcpy(cards[0].answer, res, sizeof(res));
		cards[0].answer_len = sizeof(res);
		card_in(chip, ST25R3916_EMUL_CARD_F, 0);
		reader(chip, (r == 0U) ? ST25R3916_POLL_F212 : ST25R3916_POLL_F424);

		zassert_ok(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				sizeof(req), rx, sizeof(rx), &f));
		zassert_true(cards[0].last.eod_ok);
		zassert_equal(cards[0].last.len, sizeof(req));
		zassert_mem_equal(cards[0].seen, req, sizeof(req), "LEN first, as sent");
		zassert_equal(f.rx_len, sizeof(res));
		zassert_mem_equal(rx, res, sizeof(res));

		/* LEN goes out as given; the card judges it. */
		cards[0].silent = true;
		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC, (const uint8_t[]){0x05, 0x00}, 2,
				   rx, sizeof(rx), &f),
			      -ETIMEDOUT);
		zassert_true(cards[0].last.eod_ok);
		zassert_equal(cards[0].seen[0], 0x05);
		zassert_equal(cards[0].last.len, 2);
		cards[0].silent = false;

		/* A wrong CRC_F. */
		cards[0].bad_eod = true;
		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				   sizeof(req), rx, sizeof(rx), &f),
			      -EBADMSG);
		zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_CRC);
		cards[0].bad_eod = false;
		st25r3916_emul_cards_clear(chip->emul);
	}
}

/* An answer whose LEN does not match what came is a framing error. */
ZTEST(st25r3916_poll_bfv, test_f_wrong_len)
{
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_poll_frame f;
	uint8_t rx[32];

	cards[0].answer[0] = 0x05;
	cards[0].answer_len = 3;
	card_in(chip, ST25R3916_EMUL_CARD_F, 0);
	reader(chip, ST25R3916_POLL_F212);
	zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC,
			   (const uint8_t[]){0x02, 0x00}, 2, rx, sizeof(rx), &f),
		      -EBADMSG);
	zassert_true((f.damage & ST25R3916_NFCA_DAMAGE_FRAMING) != 0U);
}

/*
 * The coded NFC-V frame of one byte 26h, in steps of 128/fc from bit 0 of
 * the FIFO: SoF pauses at 0 and 5; couples 10b, 01b, 10b, 00b (bit 0 first)
 * with pauses at 8 + 5, 16 + 3, 24 + 5, 32 + 1; EoF pause at 40 + 2. 44 steps.
 */
ZTEST(st25r3916_poll_bfv, test_v_coding)
{
	static const uint8_t expect[] = {0x21, 0x20, 0x08, 0x20, 0x02, 0x04};
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_emul_rf_frame rec;
	struct st25r3916_poll_frame f;

	cards[0].silent = true;
	card_in(chip, ST25R3916_EMUL_CARD_V, 0);
	reader(chip, ST25R3916_POLL_V);
	zassert_equal(send(chip, ST25R3916_POLL_NO_RX, (const uint8_t[]){0x26}, 1, NULL, 0, &f), 0);
	zassert_ok(st25r3916_emul_rf_frame_get(chip->emul, 0, &rec));
	zassert_equal(rec.cmd, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
	zassert_equal(rec.ntx, 5);
	zassert_equal(rec.last_bits, 4);
	zassert_mem_equal(rec.bytes, expect, sizeof(expect), "%s", test_hex(rec.bytes, 6));
	zassert_equal(cards[0].frames, 1);
	zassert_false(cards[0].last.coding_error);
	zassert_false(cards[0].last.eod_ok, "sent without CRC_V");
	zassert_equal(cards[0].last.len, 1);
	zassert_equal(cards[0].seen[0], 0x26);
}

/* INVENTORY_REQ in 1 slot mode and INVENTORY_RES (Digital 2.3 Tables 50, 52). */
ZTEST(st25r3916_poll_bfv, test_v_inventory)
{
	static const uint8_t req[] = {0x26, 0x01, 0x00};
	static const uint8_t res[] = {0x00, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x04, 0xE0};

	for (size_t c = 0; c < ARRAY_SIZE(test_chips); c++) {
		const struct test_chip *chip = test_chips[c];
		struct st25r3916_poll_frame f;
		uint8_t rx[16];

		memset(cards, 0, sizeof(cards));
		memcpy(cards[0].answer, res, sizeof(res));
		cards[0].answer_len = sizeof(res);
		card_in(chip, ST25R3916_EMUL_CARD_V, 0);
		reader(chip, ST25R3916_POLL_V);
		zassert_ok(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				sizeof(req), rx, sizeof(rx), &f),
			   "%s", chip->name);
		zassert_true(cards[0].last.eod_ok, "CRC_V of the chip layer");
		zassert_equal(cards[0].last.len, sizeof(req));
		zassert_mem_equal(cards[0].seen, req, sizeof(req));
		zassert_equal(f.rx_len, sizeof(res));
		zassert_mem_equal(rx, res, sizeof(res));

		cards[0].bad_eod = true;
		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				   sizeof(req), rx, sizeof(rx), &f),
			      -EBADMSG);
		zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_CRC);

		/* Without RX_CRC the CRC_V stays. */
		zassert_ok(send(chip, ST25R3916_POLL_TX_CRC, req, sizeof(req), rx, sizeof(rx), &f));
		zassert_equal(f.rx_len, sizeof(res) + 2U);
		cards[0].bad_eod = false;

		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				   sizeof(req), rx, 9, &f),
			      -EMSGSIZE);
		cards[0].silent = true;
		zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC, req,
				   sizeof(req), rx, sizeof(rx), &f),
			      -ETIMEDOUT);
		st25r3916_emul_cards_clear(chip->emul);
	}
}

/*
 * Two tags in one slot whose UIDs first differ in bit 3 of UID byte 1: a
 * collision at data bit 2 x 8 + 3 = 19 of the answer (Activity 2.3 section
 * 9.3.7, Symbol 2).
 */
ZTEST(st25r3916_poll_bfv, test_v_collision)
{
	const struct test_chip *chip = &test_chip_b;
	struct st25r3916_poll_frame f;
	uint8_t rx[16];

	for (size_t i = 0; i < 2; i++) {
		static const uint8_t res[] = {0x00, 0x00, 0x01, 0x22, 0x33,
					      0x44, 0x55, 0x66, 0x04, 0xE0};

		memcpy(cards[i].answer, res, sizeof(res));
		cards[i].answer[2] |= (uint8_t)(i << 3);
		cards[i].answer_len = sizeof(res);
		card_in(chip, ST25R3916_EMUL_CARD_V, i);
	}
	reader(chip, ST25R3916_POLL_V);
	zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC,
			   (const uint8_t[]){0x26, 0x01, 0x00}, 3, rx, sizeof(rx), &f),
		      -EBADMSG);
	zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_COLLISION);
	zassert_equal(f.coll_bit, 19);
}

/* The Isolated EoF Frame: four steps, a pause in step 2 (Digital 2.3 Req 9.1.1.11). */
ZTEST(st25r3916_poll_bfv, test_v_isolated_eof)
{
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_emul_rf_frame rec;
	struct st25r3916_poll_frame f;
	uint8_t rx[16];

	cards[0].answer[0] = 0x00;
	cards[0].answer_len = 10;
	card_in(chip, ST25R3916_EMUL_CARD_V, 0);
	reader(chip, ST25R3916_POLL_V);
	zassert_ok(send(chip, ST25R3916_POLL_V_EOF_ONLY | ST25R3916_POLL_RX_CRC, NULL, 0, rx,
			sizeof(rx), &f));
	zassert_ok(st25r3916_emul_rf_frame_get(chip->emul, 0, &rec));
	zassert_equal(rec.ntx, 0);
	zassert_equal(rec.last_bits, 4);
	zassert_equal(rec.bytes[0], 0x04);
	zassert_true(cards[0].last.eof_only);
	zassert_equal(f.rx_len, 10);

	/* Only NFC-V, and never with TX_CRC. */
	zassert_equal(send(chip, ST25R3916_POLL_V_EOF_ONLY | ST25R3916_POLL_TX_CRC, NULL, 0, rx,
			   sizeof(rx), &f),
		      -EINVAL);
	zassert_ok(st25r3916_poll_setup(chip->dev, ST25R3916_POLL_B));
	zassert_equal(send(chip, ST25R3916_POLL_V_EOF_ONLY, NULL, 0, rx, sizeof(rx), &f), -EINVAL);
}

/* The longest NFC-V frame fits; one byte more does not (ST25R3916_POLL_V_FRAME_MAX). */
ZTEST(st25r3916_poll_bfv, test_v_frame_limit)
{
	static uint8_t big[ST25R3916_POLL_V_FRAME_MAX + 1];
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_poll_frame f;

	cards[0].silent = true;
	card_in(chip, ST25R3916_EMUL_CARD_V, 0);
	reader(chip, ST25R3916_POLL_V);
	memset(big, 0xA5, sizeof(big));
	zassert_ok(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_NO_RX, big,
			ST25R3916_POLL_V_FRAME_MAX - 2U, NULL, 0, &f));
	zassert_true(cards[0].last.eod_ok);
	zassert_equal(cards[0].last.len, ST25R3916_POLL_V_FRAME_MAX - 2U);
	zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_NO_RX, big,
			   ST25R3916_POLL_V_FRAME_MAX - 1U, NULL, 0, &f),
		      -EMSGSIZE);
	zassert_ok(send(chip, ST25R3916_POLL_NO_RX, big, ST25R3916_POLL_V_FRAME_MAX, NULL, 0, &f));
}

/* An abort set before the frame ends it with -ECANCELED. */
ZTEST(st25r3916_poll_bfv, test_abort)
{
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_poll_frame f;
	uint8_t rx[16];
	int who;

	cards[0].silent = true;
	card_in(chip, ST25R3916_EMUL_CARD_V, 0);
	reader(chip, ST25R3916_POLL_V);
	zassert_ok(st25r3916_take(chip->dev, &who));
	st25r3916_abort(chip->dev, &who);
	zassert_equal(send(chip, ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC,
			   (const uint8_t[]){0x26, 0x01, 0x00}, 3, rx, sizeof(rx), &f),
		      -ECANCELED);
	st25r3916_give(chip->dev, &who);
}

/*
 * An answer at t1 max, 4384/fc after the rising edge of the EoF (ISO/IEC
 * 15693-3:2019 clause 9.1), is received with the frame wait set to
 * FDTV,LISTEN,MAX1, 4394/fc (Digital 2.3 Table 112): the wait covers the
 * answer's unloaded SoF head and the chip's detection.
 */
ZTEST(st25r3916_poll_bfv, test_v_answer_at_t1_max)
{
	static const uint8_t req[] = {0x26, 0x01, 0x00};
	static const uint8_t res[] = {0x00, 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x04, 0xE0};
	const struct test_chip *chip = &test_chip_b;
	struct st25r3916_poll_frame f = {
		.flags = ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC,
		.tx = req,
		.tx_len = sizeof(req),
		.no_response_fc = 4394U,
	};
	uint8_t rx[16];

	f.rx = rx;
	f.rx_cap = sizeof(rx);
	memcpy(cards[0].answer, res, sizeof(res));
	cards[0].answer_len = sizeof(res);
	cards[0].delay_fc = 4384U;
	card_in(chip, ST25R3916_EMUL_CARD_V, 0);
	reader(chip, ST25R3916_POLL_V);
	zassert_ok(st25r3916_poll_transceive(chip->dev, &f));
	zassert_equal(f.rx_len, sizeof(res));
	zassert_mem_equal(rx, res, sizeof(res));
}

/*
 * corr_s8 is 1 in Sub-carrier stream mode at 424 kHz only, 0 for every other
 * standard (DS12484 and DS13541 Table 47): set by the NFC-V set-up, cleared
 * again by NFC-B, NFC-F and NFC-A.
 */
ZTEST(st25r3916_poll_bfv, test_corr_s8_per_technology)
{
	static const enum st25r3916_poll_tech others[] = {ST25R3916_POLL_B, ST25R3916_POLL_F212,
							  ST25R3916_POLL_F424};

	for (size_t c = 0; c < ARRAY_SIZE(test_chips); c++) {
		const struct test_chip *chip = test_chips[c];

		for (size_t i = 0; i < ARRAY_SIZE(others); i++) {
			reader(chip, ST25R3916_POLL_V);
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_CORRELATOR_CONFIGURATION_2),
				      ST25R3916_BIT_CORR_S8, "%s", chip->name);
			zassert_ok(st25r3916_poll_setup(chip->dev, others[i]));
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_CORRELATOR_CONFIGURATION_2),
				      0U, "%s row %u", chip->name, i);
		}
		reader(chip, ST25R3916_POLL_V);
		zassert_ok(st25r3916_nfca_setup(chip->dev));
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_CORRELATOR_CONFIGURATION_2), 0U,
			      "%s", chip->name);
	}
}
