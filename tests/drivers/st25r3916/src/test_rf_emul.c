/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.7 (B 4.2.6), 4.2.13, 4.3.1, 4.4, 4.5
 */

/*
 * The emulator's RF side on its own, driven with raw SPI frames and no
 * driver: what it does on the transmit commands, the timers and a scripted
 * answer, and what it counts as a violation. Written from the datasheets,
 * so that test_rf.c can rely on the emulator.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/compat.h>

#include "test_common.h"

/* 8-bit words, MSB first, CPOL 0, CPHA 1. DS12484 section 4.3.3; DS13541 section 4.3.3. */
#define CHIP_SPI_OP (SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA)

static const struct spi_dt_spec spi_a = SPI_DT_SPEC_GET(DT_NODELABEL(st25r3916), CHIP_SPI_OP);
static const struct spi_dt_spec spi_b = SPI_DT_SPEC_GET(DT_NODELABEL(st25r3916b), CHIP_SPI_OP);

#define WR(addr) (ST25R3916_SPI_REG_WRITE | ((addr) & ST25R3916_SPI_ADDR_MASK))

/* Main, Timer and NFC, Error interrupt bits in the interrupt word. DS12484 Tables 62-64. */
#define I_TXE ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_TXE)
#define I_RXS ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXS)
#define I_RXE ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE)
#define I_COL ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_COL)
#define I_NRE ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_NRE)
#define I_CRC ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_CRC)
#define I_PAR ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_PAR)
#define I_ERR ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_ERR1 | ST25R3916_BIT_I_ERR2)

/* After the Mask receive time of both chips at reset (DS12484 Table 48; DS13541 Table 48). */
#define DELAY_FC 2000

/* Long enough for any frame here to have ended, at any tick rate. */
#define SETTLE_MS 60

static struct st25r3916_emul_rf_frame rec;
static uint8_t big[ST25R3916_FIFO_SIZE + 1];

static const struct spi_dt_spec *spi_of(const struct test_chip *chip)
{
	return chip == &test_chip_a ? &spi_a : &spi_b;
}

static void xfer(const struct test_chip *chip, const uint8_t *tx, size_t len)
{
	const struct spi_buf buf = {.buf = (void *)tx, .len = len};
	const struct spi_buf_set set = {.buffers = &buf, .count = 1};

	zassert_ok(spi_write_dt(spi_of(chip), &set));
}

#define XFER(chip, ...)                                                                            \
	xfer(chip, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static void fifo_load(const struct test_chip *chip, const uint8_t *bytes, size_t len)
{
	static uint8_t frame[1 + ST25R3916_FIFO_SIZE];

	frame[0] = ST25R3916_SPI_FIFO_LOAD;
	memcpy(&frame[1], bytes, len);
	xfer(chip, frame, 1 + len);
}

static uint8_t reg(const struct test_chip *chip, uint16_t r)
{
	return test_emul_reg(chip, r);
}

/* The four interrupt status registers as an interrupt word, without clearing them. */
static uint32_t status(const struct test_chip *chip)
{
	uint32_t word = 0;

	for (unsigned int i = 0; i < 4; i++) {
		word |= (uint32_t)reg(chip, ST25R3916_REG_MAIN_INTERRUPT + i) << (8 * i);
	}

	return word;
}

/* Waits up to @p ms for one of @p irqs to be set. */
static bool wait_irq(const struct test_chip *chip, uint32_t irqs, int64_t ms)
{
	int64_t end = k_uptime_get() + ms + 2 * test_tick_ms();

	while ((status(chip) & irqs) == 0) {
		if (k_uptime_get() > end) {
			return false;
		}
		k_sleep(K_TICKS(1));
	}

	return true;
}

static void settle(void)
{
	k_sleep(K_MSEC(SETTLE_MS));
}

/* Ready mode, field and receiver on; mode and bit rate at reset are ISO14443A at fc/128. */
static void ready(const struct test_chip *chip)
{
	test_enable_oscillator(chip);
	XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL),
	     ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN | ST25R3916_BIT_TX_EN);
}

/* No-response timer: nrt steps of 64/fc, not EMV. DS12484 Tables 49-51. */
static void set_nrt(const struct test_chip *chip, uint16_t nrt)
{
	XFER(chip, WR(ST25R3916_REG_NO_RESPONSE_TIMER_1), nrt >> 8, nrt & 0xFF, 0x00);
}

/* The documented preparation and a FIFO transmit command. DS12484 4.2.13, 4.4.4. */
static void send(const struct test_chip *chip, uint8_t cmd, const uint8_t *bytes, size_t len,
		 uint8_t nbtx)
{
	size_t whole = nbtx != 0 ? len - 1 : len;

	XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	XFER(chip, ST25R3916_CMD_CLEAR_FIFO);
	XFER(chip, WR(ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1), (whole >> 5) & 0xFF,
	     FIELD_PREP(ST25R3916_FIELD_NTX, whole & 0x1F) |
		     FIELD_PREP(ST25R3916_FIELD_NBTX, nbtx));
	fifo_load(chip, bytes, len);
	XFER(chip, cmd);
}

static void send_short(const struct test_chip *chip, uint8_t cmd)
{
	XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	XFER(chip, cmd);
}

static void push(const struct test_chip *chip, uint32_t delay_fc, const uint8_t *data, size_t len,
		 uint8_t last_bits, uint32_t flags, uint8_t collision)
{
	const struct st25r3916_emul_answer a = {
		.delay_fc = delay_fc,
		.data = data,
		.len = len,
		.last_bits = last_bits,
		.flags = flags,
		.collision_display = collision,
	};

	zassert_ok(st25r3916_emul_answer_push(chip->emul, &a));
}

static void expect_violation(const struct test_chip *chip, const char *reason)
{
	zassert_equal(st25r3916_emul_violations(chip->emul), 1, "%s: %u violations, last: %s",
		      chip->name, st25r3916_emul_violations(chip->emul),
		      st25r3916_emul_violation_reason(chip->emul));
	zassert_str_equal(st25r3916_emul_violation_reason(chip->emul), reason);
	/* Not carried out. */
	zassert_equal(st25r3916_emul_rf_frame_count(chip->emul), 0, "%s", chip->name);
	zassert_false(st25r3916_emul_rf_busy(chip->emul));
	st25r3916_emul_reset(chip->emul);
}

static const struct st25r3916_emul_rf_frame *last_frame(const struct test_chip *chip)
{
	zassert_ok(st25r3916_emul_rf_frame_get(chip->emul, 0, &rec));

	return &rec;
}

static void rf_emul_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_emul_rf_faults(test_chips[i]->emul, 0);
	}
	test_after(fixture);
}

TEST_BUS(st25r3916_rf_emul, test_frame_and_answer)
{
	static const uint8_t tx[] = {0x31, 0x42, 0x53};
	static const uint8_t answer[] = {0xA1, 0xB2, 0x0C};
	uint8_t got[4] = {0};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t rd[1 + sizeof(answer)] = {ST25R3916_SPI_FIFO_READ};

		ready(chip);
		set_nrt(chip, 1000);
		push(chip, DELAY_FC, answer, sizeof(answer), 4, 0, 0);
		send(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, tx, sizeof(tx), 0);
		zassert_true(st25r3916_emul_rf_busy(chip->emul));
		zassert_equal(st25r3916_emul_answers_queued(chip->emul), 0);
		/* The bytes left the FIFO. */
		zassert_equal(st25r3916_emul_fifo_peek(chip->emul, got, sizeof(got)), 0);

		zassert_true(wait_irq(chip, I_RXE, SETTLE_MS), "%s", chip->name);
		zassert_equal(status(chip) & (I_TXE | I_RXS | I_RXE | I_NRE), I_TXE | I_RXS | I_RXE,
			      "%s: %08x", chip->name, status(chip));
		zassert_false(st25r3916_emul_rf_busy(chip->emul));

		/* Three bytes, four bits in the last one. DS12484 Tables 66, 67. */
		zassert_equal(reg(chip, ST25R3916_REG_FIFO_STATUS_1), 3);
		zassert_equal(reg(chip, ST25R3916_REG_FIFO_STATUS_2),
			      FIELD_PREP(ST25R3916_FIELD_FIFO_LB, 4));
		xfer(chip, rd, sizeof(rd));
		zassert_equal(st25r3916_emul_fifo_peek(chip->emul, NULL, 0), 0);

		last_frame(chip);
		zassert_equal(rec.cmd, ST25R3916_CMD_TRANSMIT_WITH_CRC);
		zassert_true(rec.tx_crc);
		zassert_equal(rec.len, 3);
		zassert_equal(rec.ntx, 3);
		zassert_mem_equal(rec.bytes, tx, sizeof(tx));
		zassert_true(rec.crc_check);
		zassert_true(rec.rx_en);
		zassert_true(rec.stop_before);
		zassert_equal(rec.nrt, 1000);
		zassert_equal(rec.nrt_fc, 1000 * ST25R3916_NRT_STEP_FC);
		zassert_equal(rec.mrt, test_chip_is_b(chip) ? 0x0C : 0x08);
		zassert_equal(rec.mrt_fc, rec.mrt * 64);

		/* No I_nre afterwards: the answer stopped the timer. DS12484 4.2.7. */
		k_sleep(K_MSEC(10));
		zassert_equal(status(chip) & I_NRE, 0, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_rf_emul, test_length_registers_and_partial_byte)
{
	static const uint8_t tx[] = {0x31, 0x42, 0x05};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		XFER(chip, WR(ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS),
		     ST25R3916_BIT_ANTCL);
		send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, tx, sizeof(tx), 3);
		last_frame(chip);
		zassert_equal(rec.ntx, 2);
		zassert_equal(rec.last_bits, 3);
		zassert_equal(rec.len, 3);
		zassert_true(rec.antcl);
		zassert_false(rec.crc_check);
		zassert_true(wait_irq(chip, I_TXE, SETTLE_MS));
	}
}

TEST_BUS(st25r3916_rf_emul, test_no_answer_and_the_no_response_timer)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		int64_t start;

		ready(chip);
		/* 200 x 64/fc, about 0.94 ms. */
		set_nrt(chip, 200);
		start = k_uptime_get();
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_NRE, SETTLE_MS), "%s", chip->name);
		zassert_true(k_uptime_get() - start >= 1 - test_tick_ms());
		zassert_equal(status(chip) & (I_RXS | I_RXE), 0);
		zassert_false(st25r3916_emul_rf_busy(chip->emul));

		/* nrt = 0: "No-response timer is not started" (DS12484 Table 49). */
		XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
		set_nrt(chip, 0);
		send_short(chip, ST25R3916_CMD_TRANSMIT_WUPA);
		settle();
		zassert_equal(status(chip), I_TXE, "%s: %08x", chip->name, status(chip));
		zassert_true(st25r3916_emul_rf_busy(chip->emul));
		/* Still waiting: a new frame needs Stop all activities (4.2.13). */
		XFER(chip, ST25R3916_CMD_TRANSMIT_WUPA);
		zassert_str_equal(st25r3916_emul_violation_reason(chip->emul),
				  "transmit command while the previous frame is in progress");
		test_expect_violations(chip, 1);
	}
}

TEST_BUS(st25r3916_rf_emul, test_answer_after_the_no_response_time_is_lost)
{
	static const uint8_t answer[] = {0xA1, 0xB2};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		/* 64 x 64/fc = 4096 fc, before an answer at 5000 fc. */
		set_nrt(chip, 64);
		push(chip, 5000, answer, sizeof(answer), 0, 0, 0);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_NRE, SETTLE_MS), "%s", chip->name);
		settle();
		zassert_equal(status(chip) & (I_RXS | I_RXE), 0, "%s", chip->name);

		/* And one inside the Mask receive time (DS12484 Table 48). */
		XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
		set_nrt(chip, 1000);
		push(chip, 100, answer, sizeof(answer), 0, 0, 0);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_NRE, SETTLE_MS + 10), "%s", chip->name);
		zassert_equal(status(chip) & (I_RXS | I_RXE), 0, "%s", chip->name);
	}
}

/* Sends one frame and returns the interrupts its scripted answer raised. */
static uint32_t answer_irqs(const struct test_chip *chip, uint8_t cmd, uint32_t flags)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3};

	push(chip, DELAY_FC, answer, sizeof(answer), 0, flags, 0x52);
	if (cmd == ST25R3916_CMD_TRANSMIT_REQA || cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
		send_short(chip, cmd);
	} else {
		send(chip, cmd, tx, sizeof(tx), 0);
	}
	zassert_true(wait_irq(chip, I_RXE, SETTLE_MS), "%s", chip->name);

	return status(chip);
}

TEST_BUS(st25r3916_rf_emul, test_crc_error_only_while_the_crc_is_checked)
{
	const uint8_t aux_reg = WR(ST25R3916_REG_AUXILIARY_DEFINITION);
	const uint8_t iso_reg = WR(ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		const uint32_t crc = ST25R3916_EMUL_ANSWER_CRC_ERROR;

		ready(chip);
		set_nrt(chip, 1000);

		/* no_crc_rx 0: checked. DS12484 Table 36. */
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, crc) & I_CRC,
			      I_CRC);
		/* no_crc_rx 1: not checked. */
		XFER(chip, aux_reg, ST25R3916_BIT_NO_CRC_RX);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, crc) & I_CRC, 0);
		XFER(chip, aux_reg, 0x00);

		/* Not after REQA, until Transmit with CRC (DS12484 4.4.4). */
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_REQA, crc) & I_CRC, 0);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, crc) & I_CRC,
			      0);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, crc) & I_CRC,
			      I_CRC);
		/* Mask receive data switches it on again too. */
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WUPA, crc) & I_CRC, 0);
		XFER(chip, ST25R3916_CMD_MASK_RECEIVE_DATA);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, crc) & I_CRC,
			      I_CRC);

		/* Not with antcl (Table 36 fn1), not with no_rx_par (Table 27). */
		XFER(chip, iso_reg, ST25R3916_BIT_ANTCL);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, crc) & I_CRC,
			      0);
		XFER(chip, iso_reg, ST25R3916_BIT_NO_RX_PAR);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC,
					  crc | ST25R3916_EMUL_ANSWER_PARITY_ERROR) &
				      (I_CRC | I_PAR),
			      0);
		XFER(chip, iso_reg, 0x00);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC,
					  ST25R3916_EMUL_ANSWER_PARITY_ERROR) &
				      I_PAR,
			      I_PAR);
	}
}

TEST_BUS(st25r3916_rf_emul, test_crc_check_comes_back_when_the_no_response_timer_expires)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		set_nrt(chip, 100);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_NRE, SETTLE_MS));
		set_nrt(chip, 1000);
		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC,
					  ST25R3916_EMUL_ANSWER_CRC_ERROR) &
				      I_CRC,
			      I_CRC, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_rf_emul, test_scripted_errors_collision_and_fifo_status)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t irqs;

		ready(chip);
		set_nrt(chip, 1000);
		irqs = answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC,
				   ST25R3916_EMUL_ANSWER_COLLISION |
					   ST25R3916_EMUL_ANSWER_SOFT_ERROR |
					   ST25R3916_EMUL_ANSWER_HARD_ERROR |
					   ST25R3916_EMUL_ANSWER_NO_PARITY_LAST |
					   ST25R3916_EMUL_ANSWER_FIFO_OVERFLOW);
		zassert_equal(irqs & (I_COL | I_ERR), I_COL | I_ERR, "%s: %08x", chip->name, irqs);
		zassert_equal(reg(chip, ST25R3916_REG_COLLISION_DISPLAY), 0x52);
		zassert_equal(reg(chip, ST25R3916_REG_FIFO_STATUS_2),
			      ST25R3916_BIT_FIFO_OVR | ST25R3916_BIT_NP_LB);

		/* Without a collision the display keeps its value; I_rxs reset the FIFO status. */
		irqs = answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0);
		zassert_equal(irqs & (I_COL | I_ERR | I_CRC | I_PAR), 0, "%s", chip->name);
		zassert_equal(reg(chip, ST25R3916_REG_COLLISION_DISPLAY), 0x52);
		zassert_equal(reg(chip, ST25R3916_REG_FIFO_STATUS_2), 0x00);
		zassert_equal(reg(chip, ST25R3916_REG_FIFO_STATUS_1), 3);

		zassert_equal(answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC,
					  ST25R3916_EMUL_ANSWER_WITH_NRE) &
				      (I_RXE | I_NRE),
			      I_RXE | I_NRE);
		(void)answer_irqs(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC,
				  ST25R3916_EMUL_ANSWER_FIFO_UNDERFLOW);
		zassert_equal(reg(chip, ST25R3916_REG_FIFO_STATUS_2), ST25R3916_BIT_FIFO_UNF);
	}
}

TEST_BUS(st25r3916_rf_emul, test_errors_first_come_before_the_end)
{
	static const uint8_t tx[] = {0x31};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		set_nrt(chip, 1000);
		/* Long enough for the two halves to fall on different ticks at 100 Hz. */
		push(chip, DELAY_FC, big, sizeof(big) - 1, 0,
		     ST25R3916_EMUL_ANSWER_HARD_ERROR | ST25R3916_EMUL_ANSWER_ERRORS_FIRST, 0);
		send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, tx, sizeof(tx), 0);
		zassert_true(wait_irq(chip, I_ERR, SETTLE_MS));
		zassert_equal(status(chip) & I_RXE, 0, "%s: I_rxe with the error", chip->name);
		zassert_true(wait_irq(chip, I_RXE, SETTLE_MS));
	}
}

TEST_BUS(st25r3916_rf_emul, test_stop_all_activities_ends_the_frame)
{
	static const uint8_t answer[] = {0xA1, 0xB2};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		/* An answer 5 ms away and a 300 ms No-response time. */
		set_nrt(chip, 0xFFFF);
		push(chip, 67800, answer, sizeof(answer), 0, 0, 0);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_TXE, SETTLE_MS));
		zassert_true(st25r3916_emul_rf_busy(chip->emul));

		/* DS12484 4.4.2: stops reception and timers, clears the interrupt status. */
		XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
		zassert_equal(status(chip), 0);
		zassert_false(st25r3916_emul_rf_busy(chip->emul), "%s", chip->name);
		/* The field stays on. */
		zassert_equal(reg(chip, ST25R3916_REG_OPERATION_CONTROL) & ST25R3916_BIT_TX_EN,
			      ST25R3916_BIT_TX_EN);
		settle();
		zassert_equal(status(chip), 0, "%s: %08x", chip->name, status(chip));
		/* The timer registers may be written again. */
		set_nrt(chip, 10);
	}
}

TEST_BUS(st25r3916_rf_emul, test_clear_fifo_aborts_a_transmission)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		set_nrt(chip, 10);
		/* 512 bytes last about 43 ms on air. */
		send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, big, ST25R3916_FIFO_SIZE, 0);
		zassert_true(st25r3916_emul_rf_busy(chip->emul));
		XFER(chip, ST25R3916_CMD_CLEAR_FIFO);
		zassert_false(st25r3916_emul_rf_busy(chip->emul), "%s", chip->name);
		settle();
		zassert_equal(status(chip) & (I_TXE | I_NRE), 0, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_rf_emul, test_power_down_and_field_off_end_the_frame)
{
	static const uint8_t ops[] = {0x00, ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		for (size_t o = 0; o < ARRAY_SIZE(ops); o++) {
			st25r3916_emul_reset(chip->emul);
			ready(chip);
			set_nrt(chip, 10);
			send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, big, ST25R3916_FIFO_SIZE, 0);
			XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL), ops[o]);
			zassert_false(st25r3916_emul_rf_busy(chip->emul), "%s", chip->name);
			settle();
			zassert_equal(status(chip) & (I_TXE | I_NRE), 0, "%s: op %02x", chip->name,
				      ops[o]);
			zassert_equal(st25r3916_emul_violations(chip->emul), 0, "%s: %s",
				      chip->name, st25r3916_emul_violation_reason(chip->emul));
		}
	}
}

TEST_BUS(st25r3916_rf_emul, test_faults_never_end_the_transmission_or_the_reception)
{
	static const uint8_t answer[] = {0xA1, 0xB2};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		ready(chip);
		set_nrt(chip, 100);
		st25r3916_emul_rf_faults(chip->emul, ST25R3916_EMUL_RF_NO_TXE);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		settle();
		zassert_equal(status(chip), 0, "%s: %08x", chip->name, status(chip));
		/* Talking to a chip that never reports is no violation... */
		XFER(chip, WR(ST25R3916_REG_AUXILIARY_DEFINITION), 0x00);
		zassert_equal(st25r3916_emul_violations(chip->emul), 0);
		/* ...until it is stopped. */
		st25r3916_emul_rf_faults(chip->emul, ST25R3916_EMUL_RF_NO_RXE);
		push(chip, DELAY_FC, answer, sizeof(answer), 0, ST25R3916_EMUL_ANSWER_HARD_ERROR,
		     0);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_RXS, SETTLE_MS));
		settle();
		zassert_equal(status(chip) & (I_RXE | I_ERR | I_NRE), 0, "%s: %08x", chip->name,
			      status(chip));
		zassert_true(st25r3916_emul_rf_busy(chip->emul));

		/* Half-way errors still come; I_rxe does not. */
		push(chip, DELAY_FC, answer, sizeof(answer), 0,
		     ST25R3916_EMUL_ANSWER_HARD_ERROR | ST25R3916_EMUL_ANSWER_ERRORS_FIRST, 0);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_ERR, SETTLE_MS), "%s", chip->name);
		settle();
		zassert_equal(status(chip) & (I_RXE | I_NRE), 0, "%s: %08x", chip->name,
			      status(chip));
		zassert_equal(reg(chip, ST25R3916_REG_FIFO_STATUS_1), 0, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_rf_emul, test_violations_of_the_transmit_commands)
{
	static const uint8_t tx[] = {0x31, 0x42, 0x53};
	const uint8_t len1 = WR(ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		/* No Clear FIFO since the previous frame (4.4.4). */
		ready(chip);
		XFER(chip, len1, 0x00, FIELD_PREP(ST25R3916_FIELD_NTX, 3));
		fifo_load(chip, tx, sizeof(tx));
		XFER(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
		expect_violation(chip, "Transmit with or without CRC without Clear FIFO since the "
				       "previous frame");

		/* The FIFO before the length (4.4.4). */
		ready(chip);
		XFER(chip, ST25R3916_CMD_CLEAR_FIFO);
		fifo_load(chip, tx, sizeof(tx));
		XFER(chip, len1, 0x00, FIELD_PREP(ST25R3916_FIELD_NTX, 3));
		XFER(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
		expect_violation(chip, "FIFO loaded before the number of transmitted bytes was "
				       "written");

		/* No length after the clear. */
		ready(chip);
		XFER(chip, ST25R3916_CMD_CLEAR_FIFO);
		XFER(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
		expect_violation(chip, "Transmit with or without CRC without the number of bytes "
				       "written after Clear FIFO");

		/* The FIFO does not hold what ntx and nbtx announce (Tables 70, 71). */
		ready(chip);
		XFER(chip, ST25R3916_CMD_CLEAR_FIFO);
		XFER(chip, len1, 0x00, FIELD_PREP(ST25R3916_FIELD_NTX, 2));
		fifo_load(chip, tx, sizeof(tx));
		XFER(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
		expect_violation(chip,
				 "FIFO holds another number of bytes than ntx and nbtx announce");

		ready(chip);
		XFER(chip, ST25R3916_CMD_CLEAR_FIFO);
		XFER(chip, len1, 0x00,
		     FIELD_PREP(ST25R3916_FIELD_NTX, 3) | FIELD_PREP(ST25R3916_FIELD_NBTX, 2));
		fifo_load(chip, tx, sizeof(tx));
		XFER(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
		expect_violation(chip,
				 "FIFO holds another number of bytes than ntx and nbtx announce");

		/* A partial byte only with Transmit without CRC (Table 71 fn2). */
		ready(chip);
		send(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, tx, sizeof(tx), 2);
		expect_violation(chip, "partial last byte with Transmit with CRC");

		/* REQA with antcl and nbtx not 0 (4.4.4). */
		ready(chip);
		XFER(chip, WR(ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS),
		     ST25R3916_BIT_ANTCL);
		XFER(chip, WR(ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2),
		     FIELD_PREP(ST25R3916_FIELD_NBTX, 1));
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		expect_violation(chip, "Transmit REQA or WUPA with antcl set and nbtx not 0");

		/* tx_en 0 (4.2.13). */
		test_enable_oscillator(chip);
		XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL),
		     ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN);
		send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, tx, sizeof(tx), 0);
		expect_violation(chip, "Transmit with or without CRC while tx_en is 0");

		/* REQA outside ISO14443A mode (Table 13); om = 2 is ISO14443B (Table 23). */
		ready(chip);
		XFER(chip, WR(ST25R3916_REG_MODE_DEFINITION), FIELD_PREP(ST25R3916_FIELD_OM, 2));
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		expect_violation(chip, "Transmit REQA or WUPA outside ISO14443A mode");

		/* An om the chip does not have (Table 23 fn1). */
		ready(chip);
		XFER(chip, WR(ST25R3916_REG_MODE_DEFINITION), FIELD_PREP(ST25R3916_FIELD_OM, 5));
		send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, tx, sizeof(tx), 0);
		expect_violation(chip, "transmit command in an operation mode the chip does not "
				       "have");

		/* Another bit rate (Table 26). */
		ready(chip);
		XFER(chip, WR(ST25R3916_REG_BIT_RATE_DEFINITION),
		     FIELD_PREP(ST25R3916_FIELD_RX_RATE, 1));
		send_short(chip, ST25R3916_CMD_TRANSMIT_WUPA);
		expect_violation(chip, "bit rate other than fc/128 both ways is not modelled");
	}
}

TEST_BUS(st25r3916_rf_emul, test_violations_of_registers_and_frames)
{
	static const uint8_t tx[] = {0x31, 0x42, 0x53};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		/* Mode definition before the oscillator is stable (Table 22 fn1). */
		XFER(chip, WR(ST25R3916_REG_MODE_DEFINITION), 0x10);
		zassert_equal(reg(chip, ST25R3916_REG_MODE_DEFINITION), 0x08, "%s", chip->name);
		expect_violation(chip, "Mode definition written before the oscillator is stable");

		/* A register write while the chip transmits. */
		ready(chip);
		send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, big, ST25R3916_FIFO_SIZE, 0);
		XFER(chip, WR(ST25R3916_REG_AUXILIARY_DEFINITION), 0x00);
		zassert_str_equal(st25r3916_emul_violation_reason(chip->emul),
				  "register write during a transmission");
		zassert_equal(st25r3916_emul_violations(chip->emul), 1);
		/* A direct command too. */
		XFER(chip, ST25R3916_CMD_RESET_RX_GAIN);
		zassert_str_equal(st25r3916_emul_violation_reason(chip->emul),
				  "direct command during a transmission");
		st25r3916_emul_reset(chip->emul);

		/* A timer register while the No-response timer runs (4.2.7). */
		ready(chip);
		set_nrt(chip, 0xFFFF);
		send(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, tx, sizeof(tx), 0);
		zassert_true(wait_irq(chip, I_TXE, SETTLE_MS));
		XFER(chip, WR(ST25R3916_REG_NO_RESPONSE_TIMER_2), 0x10);
		zassert_str_equal(st25r3916_emul_violation_reason(chip->emul),
				  "No-response timer register written while it runs");
		st25r3916_emul_reset(chip->emul);
	}
}

ZTEST_SUITE(st25r3916_rf_emul, NULL, test_setup, test_before, rf_emul_after, NULL);
