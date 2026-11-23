/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.3.1 (FIFO), 4.4.4 (Transmit without
 *          CRC), DS12484 Table 27 and DS13541 Table 28 (no_tx_par, no_rx_par), Tables 36/37, 67,
 *          68 and 71; NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3.2 (Short Frame)
 *          and 6.3.3 (Standard Frame, odd parity)
 */

/*
 * Caller parity in the chip layer (ST25R3916_NFCA_CALLER_PARITY), on both
 * chips: the stream the FIFO gets, the registers the frame is sent with, and
 * how the answer's stream comes back as bytes and parity bits.
 *
 * Every stream below is worked out by hand from Digital 2.3 section 6.3.3:
 * each byte least significant bit first, then its parity bit, the whole
 * stream put in the FIFO bit 0 of byte 0 first (DS12484 and DS13541 Table 71,
 * "Bit transmission starts from LSB"). The odd parity bit of a byte makes the
 * count of ones in the byte and the bit odd (Req 6.3.3.1):
 *
 *   30h = 0011 0000b, two ones   -> P = 1
 *   00h,              no one     -> P = 1
 *   A5h = 1010 0101b, four ones  -> P = 1
 *   3Ch = 0011 1100b, four ones  -> P = 1
 *   55h = 0101 0101b, four ones  -> P = 1
 *   FFh,              eight ones -> P = 1
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>
#include "test_common.h"

/* After the mask, before the No-response time below. Chosen. */
#define ANSWER_DELAY_FC 2000
#define NRT_FC          13560
#define MASK_FC         512

/* FDT_A,LISTEN,MIN after a last bit 1, 9 x 128/fc + 84/fc: Digital 2.3 Tables 22, 23. */
#define CARD_DELAY_FC (9 * 128 + 84)

static struct st25r3916_emul_rf_frame rec;
static uint8_t rx[ST25R3916_FIFO_SIZE];
static uint8_t rx_par[ST25R3916_FIFO_SIZE / 8];
static uint8_t big[ST25R3916_FIFO_SIZE];
static uint8_t big_par[ST25R3916_FIFO_SIZE / 8];

static void reader(const struct test_chip *chip)
{
	st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
	st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
	st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON), "%s", chip->name);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s", chip->name);
	zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);
	zassert_ok(st25r3916_field_on(chip->dev), "%s", chip->name);
}

static struct st25r3916_nfca_frame parity_frame(const uint8_t *tx, size_t tx_len,
						const uint8_t *tx_par)
{
	struct st25r3916_nfca_frame f = {
		.kind = ST25R3916_NFCA_TX_DATA,
		.flags = ST25R3916_NFCA_CALLER_PARITY,
		.tx = tx,
		.tx_len = tx_len,
		.tx_par = tx_par,
		.no_response_fc = NRT_FC,
		.mask_rx_fc = MASK_FC,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.rx_par = rx_par,
	};

	memset(rx, 0, sizeof(rx));
	memset(rx_par, 0, sizeof(rx_par));
	return f;
}

/* The FIFO the card's answer leaves: @p len bytes, @p last_bits in the last. */
static void script(const struct test_chip *chip, const uint8_t *fifo, size_t len, uint8_t last_bits,
		   uint32_t flags)
{
	const struct st25r3916_emul_answer a = {
		.delay_fc = ANSWER_DELAY_FC,
		.data = fifo,
		.len = len,
		.last_bits = last_bits,
		.flags = flags,
	};

	zassert_ok(st25r3916_emul_answer_push(chip->emul, &a), "%s", chip->name);
}

static const struct st25r3916_emul_rf_frame *last_sent(const struct test_chip *chip)
{
	zassert_ok(st25r3916_emul_rf_frame_get(chip->emul, 0, &rec), "%s", chip->name);
	return &rec;
}

/* The ISO14443A settings register is back to standard frames, parity on both ways. */
static void expect_restored(const struct test_chip *chip)
{
	uint8_t iso = test_emul_reg(chip, ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS);

	zassert_equal(iso & (ST25R3916_BIT_NO_TX_PAR | ST25R3916_BIT_NO_RX_PAR), 0U,
		      "%s: ISO14443A settings %02x after the frame", chip->name, iso);
}

/* The frame went with no_tx_par, no_rx_par, no CRC either way, Transmit without CRC. */
static void expect_raw(const struct test_chip *chip, const struct st25r3916_emul_rf_frame *r,
		       uint16_t ntx, uint8_t nbtx)
{
	zassert_equal(r->cmd, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, "%s: cmd %02x", chip->name,
		      r->cmd);
	zassert_true(r->no_tx_par, "%s: no_tx_par clear", chip->name);
	zassert_true(r->no_rx_par, "%s: no_rx_par clear", chip->name);
	zassert_false(r->antcl, "%s", chip->name);
	zassert_false(r->tx_crc, "%s", chip->name);
	zassert_false(r->crc_check, "%s", chip->name);
	zassert_equal(r->ntx, ntx, "%s: ntx %u, want %u", chip->name, r->ntx, ntx);
	zassert_equal(r->last_bits, nbtx, "%s: nbtx %u, want %u", chip->name, r->last_bits, nbtx);
}

TEST_BUS(st25r3916_parity, test_two_bytes_with_correct_parity_make_an_18_bit_stream)
{
	/* 30h P=1, 00h P=1: stream 0000 1100 1 0000 0000 1 -> FIFO 30h 01h 02h, 18 bits. */
	static const uint8_t tx[2] = {0x30, 0x00};
	static const uint8_t par[1] = {0x03};
	static const uint8_t want[3] = {0x30, 0x01, 0x02};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
			      chip->name);
		expect_raw(chip, last_sent(chip), 2, 2);
		zassert_equal(rec.len, sizeof(want), "%s", chip->name);
		zassert_mem_equal(rec.bytes, want, sizeof(want), "%s: FIFO %s", chip->name,
				  test_hex(rec.bytes, rec.len));
		expect_restored(chip);
	}
}

TEST_BUS(st25r3916_parity, test_every_parity_bit_inverted_is_sent_as_given)
{
	/* 30h P=0, 00h P=0: the parity bits are data here and go out wrong. */
	static const uint8_t tx[2] = {0x30, 0x00};
	static const uint8_t par[1] = {0x00};
	static const uint8_t want[3] = {0x30, 0x00, 0x00};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT);
		expect_raw(chip, last_sent(chip), 2, 2);
		zassert_mem_equal(rec.bytes, want, sizeof(want), "%s: FIFO %s", chip->name,
				  test_hex(rec.bytes, rec.len));
	}
}

TEST_BUS(st25r3916_parity, test_one_byte_and_a_partial_byte)
{
	/* FFh P=1 then 3 bits 101b: 1111 1111 1 101 -> FIFO FFh 0Bh, 12 bits. */
	static const uint8_t tx[2] = {0xFF, 0x05};
	static const uint8_t par[1] = {0x01};
	static const uint8_t want[2] = {0xFF, 0x0B};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		f = parity_frame(tx, sizeof(tx), par);
		f.tx_last_bits = 3;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT);
		expect_raw(chip, last_sent(chip), 1, 4);
		zassert_mem_equal(rec.bytes, want, sizeof(want), "%s: FIFO %s", chip->name,
				  test_hex(rec.bytes, rec.len));
	}
}

TEST_BUS(st25r3916_parity, test_fewer_than_8_bits_go_without_a_parity_bit)
{
	/* A 4-bit Short Frame (Digital 2.3 section 6.3.2): 0101b alone, no parity. */
	static const uint8_t tx[1] = {0x0A};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		f = parity_frame(tx, sizeof(tx), NULL);
		f.tx_last_bits = 4;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT);
		expect_raw(chip, last_sent(chip), 0, 4);
		zassert_equal(rec.len, 1, "%s", chip->name);
		zassert_equal(rec.bytes[0] & 0x0F, 0x0A, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_parity, test_answer_comes_back_as_bytes_and_parity_bits)
{
	/* A5h P=1, 3Ch P=1: 1010 0101 1 0011 1100 1 -> FIFO A5h 79h 02h, fifo_lb 2. */
	static const uint8_t fifo[3] = {0xA5, 0x79, 0x02};
	static const uint8_t want[2] = {0xA5, 0x3C};
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		script(chip, fifo, sizeof(fifo), 2, 0);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_equal(f.rx_len, 2, "%s: rx_len %zu", chip->name, f.rx_len);
		zassert_equal(f.rx_last_bits, 0, "%s", chip->name);
		zassert_mem_equal(rx, want, sizeof(want), "%s: %s", chip->name, test_hex(rx, 2));
		zassert_equal(rx_par[0], 0x03, "%s: parity %02x", chip->name, rx_par[0]);
		expect_restored(chip);
	}
}

TEST_BUS(st25r3916_parity, test_wrong_parity_bits_are_returned_unchecked)
{
	/* A5h P=0, 3Ch P=0, and the chip told to raise I_par: no damage in this mode. */
	static const uint8_t fifo[3] = {0xA5, 0x78, 0x00};
	static const uint8_t want[2] = {0xA5, 0x3C};
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		script(chip, fifo, sizeof(fifo), 2,
		       ST25R3916_EMUL_ANSWER_PARITY_ERROR | ST25R3916_EMUL_ANSWER_CRC_ERROR |
			       ST25R3916_EMUL_ANSWER_NO_PARITY_LAST);
		f = parity_frame(tx, sizeof(tx), par);
		rx_par[0] = 0xFF;
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_equal(f.rx_len, 2, "%s", chip->name);
		zassert_mem_equal(rx, want, sizeof(want), "%s", chip->name);
		zassert_equal(rx_par[0] & 0x03, 0x00, "%s: parity %02x", chip->name, rx_par[0]);
	}
}

TEST_BUS(st25r3916_parity, test_a_4_bit_answer_has_no_parity_bit)
{
	/* 4 bits 1010b, fifo_lb 4: rx_len 1, rx_last_bits 4. */
	static const uint8_t fifo[1] = {0x0A};
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		script(chip, fifo, sizeof(fifo), 4, 0);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_equal(f.rx_len, 1, "%s", chip->name);
		zassert_equal(f.rx_last_bits, 4, "%s", chip->name);
		zassert_equal(rx[0] & 0x0F, 0x0A, "%s", chip->name);
		zassert_equal(rx_par[0], 0x00, "%s: a parity bit for no byte", chip->name);
	}
}

TEST_BUS(st25r3916_parity, test_odd_answer_lengths)
{
	/* 55h P=1, then 3 bits 101b: 1010 1010 1 101 -> FIFO 55h 0Bh, fifo_lb 4, 12 bits. */
	static const uint8_t fifo12[2] = {0x55, 0x0B};
	/* 55h P=1, then 7 bits 0000000b: 16 bits, FIFO 55h 01h, whole. */
	static const uint8_t fifo16[2] = {0x55, 0x01};
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		script(chip, fifo12, sizeof(fifo12), 4, 0);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_equal(f.rx_len, 2, "%s", chip->name);
		zassert_equal(f.rx_last_bits, 3, "%s", chip->name);
		zassert_equal(rx[0], 0x55, "%s", chip->name);
		zassert_equal(rx[1] & 0x07, 0x05, "%s", chip->name);
		zassert_equal(rx_par[0], 0x01, "%s", chip->name);

		script(chip, fifo16, sizeof(fifo16), 0, 0);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_equal(f.rx_len, 2, "%s", chip->name);
		zassert_equal(f.rx_last_bits, 7, "%s", chip->name);
		zassert_equal(rx[0], 0x55, "%s", chip->name);
		zassert_equal(rx[1] & 0x7F, 0x00, "%s", chip->name);
		zassert_equal(rx_par[0], 0x01, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_parity, test_a_byte_without_its_parity_bit_is_framing_damage)
{
	/* 55h P=1, then FFh and no parity bit: 17 bits, FIFO 55h FFh 01h, fifo_lb 1. */
	static const uint8_t fifo[3] = {0x55, 0xFF, 0x01};
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		script(chip, fifo, sizeof(fifo), 1, 0);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_FRAMING, "%s: damage %02x",
			      chip->name, f.damage);
		expect_restored(chip);
	}
}

TEST_BUS(st25r3916_parity, test_collision_and_hard_error_are_damage)
{
	static const uint8_t fifo[3] = {0xA5, 0x79, 0x02};
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		script(chip, fifo, sizeof(fifo), 2, ST25R3916_EMUL_ANSWER_COLLISION);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_COLLISION, "%s: %02x", chip->name,
			      f.damage);

		script(chip, fifo, sizeof(fifo), 2, ST25R3916_EMUL_ANSWER_HARD_ERROR);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_FRAMING, "%s: %02x", chip->name,
			      f.damage);
		expect_restored(chip);
	}
}

TEST_BUS(st25r3916_parity, test_silence_times_out_and_restores_the_settings)
{
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};
	static const uint8_t std[1] = {0x30};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
			      chip->name);
		expect_restored(chip);

		/* The next standard frame has parity made and checked by the chip again. */
		f = (struct st25r3916_nfca_frame){
			.kind = ST25R3916_NFCA_TX_DATA,
			.tx = std,
			.tx_len = sizeof(std),
			.no_response_fc = NRT_FC,
			.mask_rx_fc = MASK_FC,
			.rx = rx,
			.rx_cap = sizeof(rx),
		};
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT);
		zassert_false(last_sent(chip)->no_tx_par, "%s", chip->name);
		zassert_false(rec.no_rx_par, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_parity, test_malformed_frames_are_einval)
{
	static const uint8_t tx[2] = {0x30, 0x00};
	static const uint8_t par[1] = {0x03};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		struct st25r3916_nfca_frame f;

		reader(chip);
		base = st25r3916_emul_rf_frame_count(chip->emul);
		f = parity_frame(tx, sizeof(tx), NULL);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EINVAL, "%s: no tx_par",
			      chip->name);
		f = parity_frame(tx, sizeof(tx), par);
		f.rx_par = NULL;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EINVAL, "%s: no rx_par",
			      chip->name);
		f = parity_frame(tx, sizeof(tx), par);
		f.flags |= ST25R3916_NFCA_TX_CRC;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EINVAL, "%s: with CRC",
			      chip->name);
		f = parity_frame(tx, sizeof(tx), par);
		f.flags |= ST25R3916_NFCA_ANTICOLLISION;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EINVAL, "%s: with antcl",
			      chip->name);
		f = parity_frame(tx, sizeof(tx), par);
		f.kind = ST25R3916_NFCA_TX_REQA;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EINVAL, "%s: REQA",
			      chip->name);
		zassert_equal(st25r3916_emul_rf_frame_count(chip->emul), base, "%s", chip->name);
	}
}

/* Stream bit j of @p n bytes of 00h each followed by P = 1: 1 at every ninth bit. */
static uint8_t zeros_stream_bit(size_t j)
{
	return (j % 9U) == 8U ? 1U : 0U;
}

TEST_BUS(st25r3916_parity, test_largest_frame_fills_the_fifo)
{
	/* 455 bytes: 4095 bits, 511 whole FIFO bytes and 7 bits. 456 do not fit. */
	BUILD_ASSERT(ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES == 455);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		struct st25r3916_nfca_frame f;

		reader(chip);
		memset(big, 0, sizeof(big));
		memset(big_par, 0xFF, sizeof(big_par));
		f = parity_frame(big, 455, big_par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
			      chip->name);
		expect_raw(chip, last_sent(chip), 511, 7);
		zassert_equal(rec.len, 512, "%s", chip->name);
		for (size_t j = 0; j < 4095; j++) {
			zassert_equal((rec.bytes[j / 8] >> (j % 8)) & 1U, zeros_stream_bit(j),
				      "%s: stream bit %zu", chip->name, j);
		}

		base = st25r3916_emul_rf_frame_count(chip->emul);
		f = parity_frame(big, 456, big_par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);
		/* 455 bytes and 1 bit would fill 4096 bits, but count 456 bytes. */
		f = parity_frame(big, 456, big_par);
		f.tx_last_bits = 1;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);
		zassert_equal(st25r3916_emul_rf_frame_count(chip->emul), base, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_parity, test_largest_answer_fills_the_fifo)
{
	/* 455 bytes FFh with P = 0 each: 4095 bits, a 0 at every ninth. */
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};

	for (size_t j = 0; j < 4096; j++) {
		if (j % 8U == 0U) {
			big[j / 8] = 0;
		}
		if ((j % 9U) != 8U) {
			big[j / 8] |= (uint8_t)BIT(j % 8U);
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		script(chip, big, 512, 7, 0);
		f = parity_frame(tx, sizeof(tx), par);
		memset(rx_par, 0xFF, sizeof(rx_par));
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_equal(f.rx_len, 455, "%s: rx_len %zu", chip->name, f.rx_len);
		zassert_equal(f.rx_last_bits, 0, "%s", chip->name);
		for (size_t k = 0; k < 455; k++) {
			zassert_equal(rx[k], 0xFF, "%s: byte %zu", chip->name, k);
			zassert_equal((rx_par[k / 8] >> (k % 8)) & 1U, 0U, "%s: parity %zu",
				      chip->name, k);
		}

		/* One byte of room short. */
		script(chip, big, 512, 7, 0);
		f = parity_frame(tx, sizeof(tx), par);
		f.rx_cap = 454;
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);

		/* The whole FIFO, 4096 bits: 455 bytes and 1 bit, 456 bytes, above the limit. */
		script(chip, big, 512, 0, 0);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);

		/* Longer than the FIFO. */
		script(chip, big, 512, 0, ST25R3916_EMUL_ANSWER_FIFO_OVERFLOW);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);
		expect_restored(chip);
	}
}

/*
 * A card model in the field that answers a caller-parity frame with the
 * stream it is given, its parity bits chosen by the test, and records the
 * stream it received.
 */
static struct {
	uint8_t got[8];
	uint16_t got_bits;
	bool got_parity;
	const uint8_t *answer;
	uint16_t answer_bits;
} card[2];

static bool card_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		       struct st25r3916_emul_listen_frame *answer)
{
	size_t n = (uintptr_t)ctx;

	card[n].got_bits = frame->bits;
	card[n].got_parity = frame->parity;
	memcpy(card[n].got, frame->data, MIN(sizeof(card[n].got), DIV_ROUND_UP(frame->bits, 8)));
	if (card[n].answer == NULL) {
		return false;
	}
	answer->delay_fc = CARD_DELAY_FC;
	answer->slots = card[n].answer_bits;
	memcpy(answer->sym, card[n].answer, DIV_ROUND_UP(card[n].answer_bits, 8));
	return true;
}

static void card_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

static void cards(const struct test_chip *chip, size_t count)
{
	for (uintptr_t n = 0; n < count; n++) {
		const struct st25r3916_emul_listener l = {
			.field = card_field, .frame = card_frame, .ctx = (void *)n};

		zassert_ok(st25r3916_emul_listener_add(chip->emul, &l));
	}
}

TEST_BUS(st25r3916_parity, test_card_model_sees_the_air_bits_and_answers_wrong_parity)
{
	/* Sent: 30h P=1, 00h P=0 -> air 30h 01h 00h, 18 bits. */
	static const uint8_t tx[2] = {0x30, 0x00};
	static const uint8_t par[1] = {0x01};
	static const uint8_t air[3] = {0x30, 0x01, 0x00};
	/* Answer on air: A5h P=0, 3Ch P=1 -> 1010 0101 0 0011 1100 1: A5h 78h 02h, 18 bits. */
	static const uint8_t ans[3] = {0xA5, 0x78, 0x02};
	static const uint8_t want[2] = {0xA5, 0x3C};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		memset(card, 0, sizeof(card));
		card[0].answer = ans;
		card[0].answer_bits = 18;
		cards(chip, 1);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_false(card[0].got_parity, "%s: the chip added parity", chip->name);
		zassert_equal(card[0].got_bits, 18, "%s: %u bits on air", chip->name,
			      card[0].got_bits);
		zassert_mem_equal(card[0].got, air, 2, "%s", chip->name);
		zassert_equal(card[0].got[2] & 0x03, air[2], "%s", chip->name);
		zassert_equal(f.rx_len, 2, "%s", chip->name);
		zassert_mem_equal(rx, want, sizeof(want), "%s: %s", chip->name, test_hex(rx, 2));
		zassert_equal(rx_par[0] & 0x03, 0x02, "%s: parity %02x", chip->name, rx_par[0]);
		st25r3916_emul_listeners_clear(chip->emul);
	}
}

TEST_BUS(st25r3916_parity, test_two_card_models_that_differ_collide)
{
	static const uint8_t tx[1] = {0x30};
	static const uint8_t par[1] = {0x01};
	static const uint8_t ans_a[3] = {0xA5, 0x79, 0x02};
	static const uint8_t ans_b[3] = {0xAD, 0x79, 0x02};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		memset(card, 0, sizeof(card));
		card[0].answer = ans_a;
		card[0].answer_bits = 18;
		card[1].answer = ans_b;
		card[1].answer_bits = 18;
		cards(chip, 2);
		f = parity_frame(tx, sizeof(tx), par);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_COLLISION, "%s: %02x", chip->name,
			      f.damage);
		st25r3916_emul_listeners_clear(chip->emul);
	}
}

static void parity_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_emul_listeners_clear(test_chips[i]->emul);
	}
	test_after(fixture);
}

ZTEST_SUITE(st25r3916_parity, NULL, test_setup, test_before, parity_after, NULL);
