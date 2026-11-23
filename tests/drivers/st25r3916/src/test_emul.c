/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1 to 4.5, 5.5
 */

/*
 * The emulator on its own, driven with raw SPI transfers and no driver: how
 * it splits a frame across buffers, and what it counts as a violation.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/compat.h>

#include "test_common.h"

/* 8-bit words, MSB first, CPOL 0, CPHA 1. DS12484 section 4.3.3; DS13541 section 4.3.3. */
#define CHIP_SPI_OP (SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA)

static const struct spi_dt_spec spi_a = SPI_DT_SPEC_GET(DT_NODELABEL(st25r3916), CHIP_SPI_OP);
static const struct spi_dt_spec spi_b = SPI_DT_SPEC_GET(DT_NODELABEL(st25r3916b), CHIP_SPI_OP);

/* One frame from one transmit and one receive buffer; either may be NULL. */
static void xfer(const struct spi_dt_spec *spec, const uint8_t *tx, size_t tx_len, uint8_t *rx,
		 size_t rx_len)
{
	const struct spi_buf tx_buf = {.buf = (void *)tx, .len = tx_len};
	const struct spi_buf rx_buf = {.buf = rx, .len = rx_len};
	const struct spi_buf_set tx_set = {.buffers = &tx_buf, .count = 1};
	const struct spi_buf_set rx_set = {.buffers = &rx_buf, .count = 1};

	zassert_ok(
		spi_transceive_dt(spec, tx_len > 0 ? &tx_set : NULL, rx_len > 0 ? &rx_set : NULL));
}

#define XFER(spec, ...)                                                                            \
	xfer(spec, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}), NULL, 0)

static void expect_violation(const struct test_chip *chip, const char *reason)
{
	zassert_equal(st25r3916_emul_violations(chip->emul), 1, "%s: %u violations, last: %s",
		      chip->name, st25r3916_emul_violations(chip->emul),
		      st25r3916_emul_violation_reason(chip->emul));
	zassert_str_equal(st25r3916_emul_violation_reason(chip->emul), reason);
}

static uint8_t emul_reg(const struct test_chip *chip, uint16_t reg)
{
	uint8_t val = 0;

	zassert_ok(st25r3916_emul_reg_get(chip->emul, reg, &val));

	return val;
}

TEST_BUS(st25r3916_emul, test_a_read_split_across_buffers)
{
	const uint8_t mode = ST25R3916_SPI_REG_READ | ST25R3916_REG_GENERAL_PURPOSE_TIMER_1;
	uint8_t r0[2] = {0};
	uint8_t r1[1] = {0};
	const struct spi_buf tx_bufs[] = {{.buf = (void *)&mode, .len = 1}};
	const struct spi_buf rx_bufs[] = {{.buf = NULL, .len = 1},
					  {.buf = r0, .len = 0},
					  {.buf = r0, .len = 2},
					  {.buf = r1, .len = 1}};
	const struct spi_buf_set tx = {.buffers = tx_bufs, .count = ARRAY_SIZE(tx_bufs)};
	const struct spi_buf_set rx = {.buffers = rx_bufs, .count = ARRAY_SIZE(rx_bufs)};

	zassert_ok(st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_GENERAL_PURPOSE_TIMER_1,
					  0x11));
	zassert_ok(st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_GENERAL_PURPOSE_TIMER_2,
					  0x22));
	zassert_ok(
		st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_PPON2_FIELD_WAITING, 0x33));

	/* The transmit side is one byte; the frame is as long as the receive side. */
	zassert_ok(spi_transceive_dt(&spi_b, &tx, &rx));
	zassert_mem_equal(r0, ((uint8_t[]){0x11, 0x22}), 2, "%s", test_hex(r0, 2));
	zassert_equal(r1[0], 0x33);
	TEST_EXPECT_FRAME(&test_chip_b, 0, mode, 0x00, 0x00, 0x00);
}

TEST_BUS(st25r3916_emul, test_a_write_split_across_buffers)
{
	const uint8_t mode = ST25R3916_SPI_REG_WRITE | ST25R3916_REG_GENERAL_PURPOSE_TIMER_1;
	const uint8_t vals[] = {0xA1, 0xA2};
	const struct spi_buf tx_bufs[] = {
		{.buf = (void *)&mode, .len = 1},
		{.buf = (void *)vals, .len = 0},
		{.buf = (void *)vals, .len = 2},
		{.buf = NULL, .len = 1},
	};
	const struct spi_buf_set tx = {.buffers = tx_bufs, .count = ARRAY_SIZE(tx_bufs)};

	zassert_ok(
		st25r3916_emul_reg_set(test_chip_a.emul, ST25R3916_REG_PPON2_FIELD_WAITING, 0x77));
	zassert_ok(spi_write_dt(&spi_a, &tx));
	TEST_EXPECT_FRAME(&test_chip_a, 0, mode, 0xA1, 0xA2, 0x00);
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_GENERAL_PURPOSE_TIMER_1), 0xA1);
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_GENERAL_PURPOSE_TIMER_2), 0xA2);
	/* A NULL transmit buffer sends zeros. */
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_PPON2_FIELD_WAITING), 0x00);
}

TEST_BUS(st25r3916_emul, test_space_b_read_returns_data_after_two_bytes)
{
	uint8_t rx[3] = {0xEE, 0xEE, 0xEE};
	const uint8_t tx[] = {ST25R3916_CMD_REGISTER_SPACE_B_ACCESS, ST25R3916_SPI_REG_READ | 0x0C};

	xfer(&spi_b, tx, sizeof(tx), rx, sizeof(rx));
	/* Correlator configuration 1 resets to 93h. DS13541 Table 46. */
	zassert_mem_equal(rx, ((uint8_t[]){0x00, 0x00, 0x93}), 3, "%s", test_hex(rx, 3));
	zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 0);
}

TEST_BUS(st25r3916_emul, test_setting_en_starts_the_oscillator)
{
	/* The power-on test write first. DS12484 section 4.1. */
	/*
	 * A start-up of about 5 ms, and at least 3 ticks at a coarse tick: the
	 * check two ticks early must land before it ends, whatever the rate.
	 */
	const uint32_t osc_ticks = k_ms_to_ticks_ceil32(5) + 2;

	XFER(&spi_a, ST25R3916_CMD_TEST_ACCESS, ST25R3916_SPI_REG_WRITE | 0x04, 0x10);
	st25r3916_emul_set_osc_delay(test_chip_a.emul, K_TICKS(osc_ticks));
	XFER(&spi_a, ST25R3916_SPI_REG_WRITE | ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);
	/* Still starting: no osc_ok, no I_osc. */
	zassert_equal(
		emul_reg(&test_chip_a, ST25R3916_REG_AUXILIARY_DISPLAY) & ST25R3916_BIT_OSC_OK, 0);
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_MAIN_INTERRUPT), 0x00);
	zassert_equal(st25r3916_emul_irq_pin_get(test_chip_a.emul), 0);

	/* The sleep ends at least one tick before the start-up does. */
	k_sleep(K_TICKS(osc_ticks - 2));
	zassert_equal(
		emul_reg(&test_chip_a, ST25R3916_REG_AUXILIARY_DISPLAY) & ST25R3916_BIT_OSC_OK, 0);

	/* DS12484 section 4.2.6, Tables 62 and 98. Nothing is masked, so IRQ rises. */
	test_sleep_past(K_TICKS(2));
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_AUXILIARY_DISPLAY) &
			      ST25R3916_BIT_OSC_OK,
		      ST25R3916_BIT_OSC_OK);
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_MAIN_INTERRUPT), ST25R3916_BIT_I_OSC);
	zassert_equal(st25r3916_emul_irq_pin_get(test_chip_a.emul), 1);
	zassert_equal(st25r3916_emul_frame_osc_stable(test_chip_a.emul, 0), 0);

	XFER(&spi_a, ST25R3916_SPI_REG_WRITE | ST25R3916_REG_OPERATION_CONTROL, 0x00);
	zassert_equal(st25r3916_emul_frame_osc_stable(test_chip_a.emul, 0), 1);
	zassert_equal(
		emul_reg(&test_chip_a, ST25R3916_REG_AUXILIARY_DISPLAY) & ST25R3916_BIT_OSC_OK, 0);
}

TEST_BUS(st25r3916_emul, test_power_up_resets_operation_control)
{
	/* Its default applies at power-up. DS12484 Table 21; DS13541 Table 22, footnote 1. */
	XFER(&spi_b, ST25R3916_SPI_REG_WRITE | ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);
	st25r3916_emul_reset(test_chip_b.emul);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_OPERATION_CONTROL), 0x00);
	zassert_equal(
		emul_reg(&test_chip_b, ST25R3916_REG_AUXILIARY_DISPLAY) & ST25R3916_BIT_OSC_OK, 0);
}

TEST_BUS(st25r3916_emul, test_set_default_keeps_a_stopped_oscillator_stopped)
{
	/* Operation control survives Set default; osc_ok stays in step with en. */
	XFER(&spi_a, ST25R3916_SPI_REG_WRITE | ST25R3916_REG_OPERATION_CONTROL,
	     ST25R3916_BIT_RX_EN);
	zassert_ok(st25r3916_emul_reg_set(test_chip_a.emul, ST25R3916_REG_AUXILIARY_DISPLAY,
					  ST25R3916_BIT_OSC_OK));
	XFER(&spi_a, ST25R3916_CMD_SET_DEFAULT);
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_RX_EN);
	zassert_equal(
		emul_reg(&test_chip_a, ST25R3916_REG_AUXILIARY_DISPLAY) & ST25R3916_BIT_OSC_OK, 0);
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_MAIN_INTERRUPT), 0x00);
}

TEST_BUS(st25r3916_emul, test_logs_and_injected_failures)
{
	uint8_t cmd = 0;

	st25r3916_emul_fail(test_chip_b.emul, 1, 2, -EIO);
	XFER(&spi_b, ST25R3916_CMD_MASK_RECEIVE_DATA);
	zassert_equal(spi_write_dt(&spi_b, NULL), -EIO);
	zassert_equal(spi_write_dt(&spi_b, NULL), -EIO);
	XFER(&spi_b, ST25R3916_CMD_UNMASK_RECEIVE_DATA);

	zassert_equal(st25r3916_emul_frame_count(test_chip_b.emul), 2);
	zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 2);
	zassert_ok(st25r3916_emul_cmd_get(test_chip_b.emul, 0, &cmd));
	zassert_equal(cmd, ST25R3916_CMD_UNMASK_RECEIVE_DATA);
	zassert_ok(st25r3916_emul_cmd_get(test_chip_b.emul, 1, &cmd));
	zassert_equal(cmd, ST25R3916_CMD_MASK_RECEIVE_DATA);
	zassert_equal(st25r3916_emul_cmd_get(test_chip_b.emul, 2, &cmd), -ENOENT);
	zassert_equal(st25r3916_emul_frame_get(test_chip_b.emul, 2, &cmd, 1), -ENOENT);
}

/* Violations. */

TEST_BUS(st25r3916_emul, test_violation_empty_frame)
{
	test_expect_violations(&test_chip_b, 1);
	zassert_ok(spi_write_dt(&spi_b, NULL));
	expect_violation(&test_chip_b, "empty frame");
}

TEST_BUS(st25r3916_emul, test_violation_wrong_spi_mode)
{
	static const struct {
		spi_operation_t op;
		uint32_t hz;
		const char *reason;
	} bad[] = {
		{SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8), 1000000,
		 "SPI mode is not CPOL 0, CPHA 1"},
		{SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_MODE_CPOL | SPI_MODE_CPHA, 1000000,
		 "SPI mode is not CPOL 0, CPHA 1"},
		{SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(16) | SPI_MODE_CPHA, 1000000,
		 "SPI word size is not 8 bits"},
		{SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_MODE_CPHA | SPI_TRANSFER_LSB,
		 1000000, "SPI bit order is not MSB first"},
		{CHIP_SPI_OP, 20000000, "SPI clock above 10 MHz"},
		{CHIP_SPI_OP | SPI_CS_ACTIVE_HIGH, 1000000, "SPI chip select is active high"},
		{CHIP_SPI_OP | SPI_HOLD_ON_CS, 1000000,
		 "chip select held across transfers is not modelled"},
		{CHIP_SPI_OP | SPI_HALF_DUPLEX, 1000000,
		 "half-duplex (three-wire) SPI is not modelled"},
		{CHIP_SPI_OP | SPI_FRAME_FORMAT_TI, 1000000, "SPI frame format is not Motorola"},
	};

	test_expect_violations(&test_chip_b, 1);
	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		struct spi_dt_spec spec = spi_b;
		const uint8_t tx[] = {ST25R3916_SPI_REG_WRITE | 0x05, 0x42};

		spec.config.operation = bad[i].op;
		spec.config.frequency = bad[i].hz;
		st25r3916_emul_reset(test_chip_b.emul);
		xfer(&spec, tx, sizeof(tx), NULL, 0);
		expect_violation(&test_chip_b, bad[i].reason);
		/* The chip would see noise: nothing is written. */
		zassert_equal(emul_reg(&test_chip_b, 0x05), 0x00);
	}
}

TEST_BUS(st25r3916_emul, test_violation_mode_byte_alone)
{
	test_expect_violations(&test_chip_b, 1);
	XFER(&spi_b, ST25R3916_SPI_REG_READ | 0x05);
	expect_violation(&test_chip_b, "mode byte without data");
}

TEST_BUS(st25r3916_emul, test_violation_unknown_mode_byte)
{
	test_expect_violations(&test_chip_b, 1);
	test_enable_oscillator(&test_chip_b);
	XFER(&spi_b, 0x81, 0x00);
	expect_violation(&test_chip_b, "unknown mode byte");
}

TEST_BUS(st25r3916_emul, test_violation_pt_memory_read)
{
	test_expect_violations(&test_chip_a, 1);
	test_enable_oscillator(&test_chip_a);
	XFER(&spi_a, ST25R3916_SPI_PT_MEMORY_READ, 0x00, 0x00);
	expect_violation(&test_chip_a, "passive target memory read is not modelled");
}

TEST_BUS(st25r3916_emul, test_violation_fifo_without_en)
{
	uint8_t rx[2] = {0};

	test_expect_violations(&test_chip_b, 1);
	XFER(&spi_b, ST25R3916_SPI_FIFO_LOAD, 0x01);
	expect_violation(&test_chip_b, "FIFO or passive target memory access while en is 0");
	zassert_equal(st25r3916_emul_fifo_peek(test_chip_b.emul, rx, 0), 0);

	st25r3916_emul_reset(test_chip_b.emul);
	xfer(&spi_b, (const uint8_t[]){ST25R3916_SPI_FIFO_READ}, 1, rx, sizeof(rx));
	expect_violation(&test_chip_b, "FIFO or passive target memory access while en is 0");

	st25r3916_emul_reset(test_chip_b.emul);
	XFER(&spi_b, ST25R3916_SPI_PT_MEMORY_LOAD_TSN, 0x01);
	expect_violation(&test_chip_b, "FIFO or passive target memory access while en is 0");
}

TEST_BUS(st25r3916_emul, test_violation_fifo_overflow)
{
	static uint8_t full[ST25R3916_FIFO_SIZE];

	test_expect_violations(&test_chip_a, 1);
	test_enable_oscillator(&test_chip_a);
	zassert_equal(st25r3916_emul_fifo_fill(test_chip_a.emul, full, sizeof(full)), sizeof(full));
	XFER(&spi_a, ST25R3916_SPI_FIFO_LOAD, 0x01);
	expect_violation(&test_chip_a, "FIFO load past 512 bytes");
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_FIFO_STATUS_2),
		      FIELD_PREP(ST25R3916_FIELD_FIFO_B_9_8, 2) | ST25R3916_BIT_FIFO_OVR);
}

TEST_BUS(st25r3916_emul, test_violation_pt_memory_load_past_its_area)
{
	uint8_t tx[1 + ST25R3916_PT_MEMORY_A_CONFIG_LEN + 1];
	uint8_t pt[ST25R3916_PT_MEMORY_SIZE];

	test_expect_violations(&test_chip_b, 1);
	test_enable_oscillator(&test_chip_b);
	memset(tx, 0x5A, sizeof(tx));
	tx[0] = ST25R3916_SPI_PT_MEMORY_LOAD_A_CONFIG;
	xfer(&spi_b, tx, sizeof(tx), NULL, 0);
	expect_violation(&test_chip_b, "passive target memory load past its area");

	st25r3916_emul_pt_memory_get(test_chip_b.emul, pt);
	zassert_equal(pt[ST25R3916_PT_MEMORY_A_CONFIG_LEN - 1], 0x5A);
	zassert_equal(pt[ST25R3916_PT_MEMORY_F_CONFIG_START], 0x00);
}

TEST_BUS(st25r3916_emul, test_violation_burst_past_3fh)
{
	test_expect_violations(&test_chip_a, 1);
	XFER(&spi_a, ST25R3916_SPI_REG_READ | 0x3F, 0x00, 0x00);
	expect_violation(&test_chip_a, "register burst past address 3Fh is undefined");
}

TEST_BUS(st25r3916_emul, test_violation_chained_command)
{
	/* D0h may be chained (DS13541 Table 14); the emulator does not model it. */
	test_expect_violations(&test_chip_b, 1);
	XFER(&spi_b, ST25R3916_CMD_MASK_RECEIVE_DATA, ST25R3916_SPI_REG_READ | 0x05, 0x00);
	expect_violation(&test_chip_b, "direct command chaining is not modelled");
	zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 0);
}

TEST_BUS(st25r3916_emul, test_violation_space_b_prefix_before_fifo)
{
	/* FBh may be chained (DS13541 Table 14); the emulator does not model it. */
	test_expect_violations(&test_chip_b, 1);
	test_enable_oscillator(&test_chip_b);
	XFER(&spi_b, ST25R3916_CMD_REGISTER_SPACE_B_ACCESS, ST25R3916_SPI_FIFO_LOAD, 0x01);
	expect_violation(&test_chip_b,
			 "space-B prefix chained with another access is not modelled");
}

TEST_BUS(st25r3916_emul, test_violation_command_without_en)
{
	test_expect_violations(&test_chip_a, 1);
	XFER(&spi_a, ST25R3916_CMD_CLEAR_FIFO);
	expect_violation(&test_chip_a,
			 "direct command needs operation control bits that are clear");
	zassert_equal(st25r3916_emul_cmd_count(test_chip_a.emul), 0);
}

TEST_BUS(st25r3916_emul, test_violation_rfu_command)
{
	/* FAh is printed as RFU in DS12484 Table 13. */
	test_expect_violations(&test_chip_a, 1);
	XFER(&spi_a, 0xFA);
	expect_violation(&test_chip_a, "direct command the chip does not have");
}

/* IRQ pin. DS12484 section 4.3.1; DS13541 section 4.3.1. */

#define WR(addr) (ST25R3916_SPI_REG_WRITE | (addr))
#define RD(addr) (ST25R3916_SPI_REG_READ | (addr))

static int pin_line(const struct test_chip *chip)
{
	/* What the driver sees on the GPIO line agrees with what the emulator drives. */
	int line = gpio_pin_get_dt(&chip->irq);
	int pin = st25r3916_emul_irq_pin_get(chip->emul);

	zassert_equal(line, pin, "%s: GPIO line %d, emulator drives %d", chip->name, line, pin);

	return pin;
}

TEST_BUS(st25r3916_emul, test_irq_pin_follows_status_and_masks)
{
	uint8_t rx[5] = {0};

	zassert_equal(pin_line(&test_chip_b), 0);
	st25r3916_emul_irq_raise(test_chip_b.emul, ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE));
	zassert_equal(pin_line(&test_chip_b), 1);

	/* Masking the only pending bit lowers the pin; unmasking it raises it again. */
	XFER(&spi_b, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), ST25R3916_BIT_M_RXE);
	zassert_equal(pin_line(&test_chip_b), 0);
	XFER(&spi_b, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0x00);
	zassert_equal(pin_line(&test_chip_b), 1);

	/* A pending bit in another register keeps it high while the first is read. */
	st25r3916_emul_irq_raise(test_chip_b.emul, ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_A));
	xfer(&spi_b, (const uint8_t[]){RD(ST25R3916_REG_MAIN_INTERRUPT)}, 1, rx, 2);
	zassert_equal(rx[1], ST25R3916_BIT_I_RXE);
	zassert_equal(pin_line(&test_chip_b), 1);
	xfer(&spi_b, (const uint8_t[]){RD(ST25R3916_REG_PASSIVE_TARGET_INTERRUPT)}, 1, rx, 2);
	zassert_equal(rx[1], ST25R3916_BIT_I_WU_A);
	zassert_equal(pin_line(&test_chip_b), 0);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_PASSIVE_TARGET_INTERRUPT), 0);

	/* A masked bit sets its status but not the pin, and reading clears it. */
	XFER(&spi_b, WR(ST25R3916_REG_MASK_ERROR_AND_WAKE_UP_INTERRUPT), ST25R3916_BIT_M_CRC);
	st25r3916_emul_irq_raise(test_chip_b.emul, ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_CRC));
	zassert_equal(pin_line(&test_chip_b), 0);
	xfer(&spi_b, (const uint8_t[]){RD(ST25R3916_REG_MAIN_INTERRUPT)}, 1, rx, 5);
	zassert_mem_equal(rx, ((uint8_t[]){0, 0, 0, ST25R3916_BIT_I_CRC, 0}), 5, "%s",
			  test_hex(rx, 5));
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_ERROR_AND_WAKE_UP_INTERRUPT), 0);
}

TEST_BUS(st25r3916_emul, test_set_default_and_stop_all_activities_lower_the_pin)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		const struct spi_dt_spec *spi = chip == &test_chip_a ? &spi_a : &spi_b;

		st25r3916_emul_irq_raise(chip->emul, ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_NRE));
		zassert_equal(pin_line(chip), 1);
		XFER(spi, ST25R3916_CMD_SET_DEFAULT);
		zassert_equal(pin_line(chip), 0, "%s", chip->name);

		test_enable_oscillator(chip);
		st25r3916_emul_irq_raise(chip->emul, ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_TXE));
		zassert_equal(pin_line(chip), 1);
		XFER(spi, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
		zassert_equal(pin_line(chip), 0, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_emul, test_irq_raised_during_a_read_keeps_the_pin_high)
{
	uint8_t rx[5] = {0};

	st25r3916_emul_irq_raise(test_chip_a.emul, ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE));
	st25r3916_emul_irq_raise_after_read(test_chip_a.emul,
					    ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_TXE));
	xfer(&spi_a, (const uint8_t[]){RD(ST25R3916_REG_MAIN_INTERRUPT)}, 1, rx, 5);
	zassert_mem_equal(rx, ((uint8_t[]){0, ST25R3916_BIT_I_RXE, 0, 0, 0}), 5, "%s",
			  test_hex(rx, 5));
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_MAIN_INTERRUPT), ST25R3916_BIT_I_TXE);
	zassert_equal(pin_line(&test_chip_a), 1);

	/* Armed once only. */
	xfer(&spi_a, (const uint8_t[]){RD(ST25R3916_REG_MAIN_INTERRUPT)}, 1, rx, 2);
	zassert_equal(rx[1], ST25R3916_BIT_I_TXE);
	zassert_equal(pin_line(&test_chip_a), 0);
}

TEST_BUS(st25r3916_emul, test_stuck_pin_stays_high)
{
	st25r3916_emul_irq_pin_stuck(test_chip_b.emul, true);
	zassert_equal(pin_line(&test_chip_b), 1);
	XFER(&spi_b, RD(ST25R3916_REG_MAIN_INTERRUPT), 0, 0, 0, 0);
	zassert_equal(pin_line(&test_chip_b), 1);
	st25r3916_emul_irq_pin_stuck(test_chip_b.emul, false);
	zassert_equal(pin_line(&test_chip_b), 0);
}

TEST_BUS(st25r3916_emul, test_violation_rfu_mask_bit)
{
	/* RFU bits keep their reset value 0. DS12484 section 4.5, Tables 58-61. */
	test_expect_violations(&test_chip_b, 1);
	test_expect_violations(&test_chip_a, 2);

	/* Bit 0 of 18h is M_wcap on the ST25R3916 (DS12484 Table 60), RFU on the B. */
	XFER(&spi_a, WR(ST25R3916_REG_MASK_ERROR_AND_WAKE_UP_INTERRUPT), 0xFF);
	zassert_equal(st25r3916_emul_violations(test_chip_a.emul), 0);
	XFER(&spi_b, WR(ST25R3916_REG_MASK_ERROR_AND_WAKE_UP_INTERRUPT), 0xFF);
	expect_violation(&test_chip_b, "RFU bit of a mask register written 1");

	XFER(&spi_a, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0x01);
	XFER(&spi_a, WR(ST25R3916_REG_MASK_PASSIVE_TARGET_INTERRUPT), 0x04);
	zassert_str_equal(st25r3916_emul_violation_reason(test_chip_a.emul),
			  "RFU bit of a mask register written 1");
	/* The other mask bits are all writable. */
	XFER(&spi_a, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0xFE, 0xFF, 0xFF, 0xFB);
}

/* Oscillator. DS12484 sections 4.2.6, 4.3.3; DS13541 sections 4.2.5, 4.3.3. */

TEST_BUS(st25r3916_emul, test_violation_fifo_before_the_oscillator_is_stable)
{
	test_expect_violations(&test_chip_b, 2);
	st25r3916_emul_set_osc_delay(test_chip_b.emul, K_MSEC(3));
	XFER(&spi_b, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	XFER(&spi_b, ST25R3916_SPI_FIFO_LOAD, 0x01);
	zassert_str_equal(st25r3916_emul_violation_reason(test_chip_b.emul),
			  "FIFO or passive target memory access before the oscillator is stable");
	XFER(&spi_b, ST25R3916_CMD_CLEAR_FIFO);
	zassert_str_equal(st25r3916_emul_violation_reason(test_chip_b.emul),
			  "direct command that needs en sent before the oscillator is stable");
	zassert_equal(st25r3916_emul_fifo_peek(test_chip_b.emul, NULL, 0), 0);

	test_sleep_past(K_MSEC(3));
	XFER(&spi_b, ST25R3916_SPI_FIFO_LOAD, 0x01);
	XFER(&spi_b, ST25R3916_CMD_CLEAR_FIFO);
	zassert_equal(st25r3916_emul_violations(test_chip_b.emul), 2);
}

TEST_BUS(st25r3916_emul, test_oscillator_that_never_starts)
{
	st25r3916_emul_set_osc_delay(test_chip_b.emul, K_FOREVER);
	XFER(&spi_b, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	k_sleep(K_MSEC(200));
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_AUXILIARY_DISPLAY), 0x00);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_MAIN_INTERRUPT), 0x00);
}

TEST_BUS(st25r3916_emul, test_oscillator_with_no_start_up_time)
{
	st25r3916_emul_set_osc_delay(test_chip_b.emul, K_NO_WAIT);
	XFER(&spi_b, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_AUXILIARY_DISPLAY),
		      ST25R3916_BIT_OSC_OK);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_MAIN_INTERRUPT), ST25R3916_BIT_I_OSC);
}

/* Power-on test write. DS12484 section 4.1; DS13541 has none. */

TEST_BUS(st25r3916_emul, test_violation_en_without_the_power_on_test_write)
{
	test_expect_violations(&test_chip_a, 2);

	XFER(&spi_a, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	expect_violation(&test_chip_a, "en set before the power-on test register write");

	/* With the write, no violation; after Set default it is due again. */
	XFER(&spi_a, WR(ST25R3916_REG_OPERATION_CONTROL), 0x00);
	XFER(&spi_a, ST25R3916_CMD_TEST_ACCESS, WR(ST25R3916_TEST_POWER_ON_ADDR),
	     ST25R3916_TEST_POWER_ON_VALUE);
	zassert_true(st25r3916_emul_power_on_test_write_done(test_chip_a.emul));
	XFER(&spi_a, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	XFER(&spi_a, WR(ST25R3916_REG_OPERATION_CONTROL), 0x00);
	zassert_equal(st25r3916_emul_violations(test_chip_a.emul), 1);

	XFER(&spi_a, ST25R3916_CMD_SET_DEFAULT);
	zassert_false(st25r3916_emul_power_on_test_write_done(test_chip_a.emul));
	XFER(&spi_a, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	zassert_equal(st25r3916_emul_violations(test_chip_a.emul), 2);

	/* The ST25R3916B asks for no such write. */
	st25r3916_emul_reset(test_chip_b.emul);
	XFER(&spi_b, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	zassert_equal(st25r3916_emul_violations(test_chip_b.emul), 0);
}

TEST_BUS(st25r3916_emul, test_test_access_write_is_stored)
{
	uint8_t val = 0;

	XFER(&spi_b, ST25R3916_CMD_TEST_ACCESS, WR(0x01), 0xAA, 0xBB);
	zassert_ok(st25r3916_emul_test_reg_get(test_chip_b.emul, 0x01, &val));
	zassert_equal(val, 0xAA);
	zassert_ok(st25r3916_emul_test_reg_get(test_chip_b.emul, 0x02, &val));
	zassert_equal(val, 0xBB);
	zassert_equal(st25r3916_emul_test_reg_get(test_chip_b.emul, 0x40, &val), -EINVAL);
	/* Not a direct command of its own, and the register space is untouched. */
	zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 0);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_OPERATION_CONTROL), 0x00);

	/* Set default keeps test registers; power-up clears them. DS13541 4.4.16. */
	XFER(&spi_b, ST25R3916_CMD_SET_DEFAULT);
	zassert_ok(st25r3916_emul_test_reg_get(test_chip_b.emul, 0x01, &val));
	zassert_equal(val, 0xAA);
	st25r3916_emul_reset(test_chip_b.emul);
	zassert_ok(st25r3916_emul_test_reg_get(test_chip_b.emul, 0x01, &val));
	zassert_equal(val, 0x00);
}

TEST_BUS(st25r3916_emul, test_violation_test_access_read)
{
	test_expect_violations(&test_chip_b, 1);
	XFER(&spi_b, ST25R3916_CMD_TEST_ACCESS, RD(0x01), 0x00);
	expect_violation(&test_chip_b,
			 "Test access chained with anything but a register write is not modelled");
}

/* Adjust regulators. DS12484 section 4.4.10; DS13541 section 4.4.10. */

static void toggle_reg_s(const struct spi_dt_spec *spi)
{
	XFER(spi, WR(ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL), ST25R3916_BIT_REG_S);
	XFER(spi, WR(ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL), 0x00);
}

TEST_BUS(st25r3916_emul, test_adjust_regulators_runs_after_the_reg_s_toggle)
{
	test_enable_oscillator(&test_chip_b);
	st25r3916_emul_set_adjust_regulators(test_chip_b.emul, K_MSEC(3), 0xA1);
	toggle_reg_s(&spi_b);
	XFER(&spi_b, ST25R3916_CMD_ADJUST_REGULATORS);
	zassert_true(st25r3916_emul_cmd_running(test_chip_b.emul));
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_TIMER_AND_NFC_INTERRUPT), 0x00);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_REGULATOR_DISPLAY), 0x00);

	test_sleep_past(K_MSEC(3));
	zassert_false(st25r3916_emul_cmd_running(test_chip_b.emul));
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_TIMER_AND_NFC_INTERRUPT),
		      ST25R3916_BIT_I_DCT);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_REGULATOR_DISPLAY), 0xA1);
	zassert_equal(pin_line(&test_chip_b), 1);
	zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 1);

	/* Set default loses the result. DS13541 section 4.4.1. */
	XFER(&spi_b, ST25R3916_CMD_SET_DEFAULT);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_REGULATOR_DISPLAY), 0x00);
}

TEST_BUS(st25r3916_emul, test_violation_adjust_regulators_without_the_toggle)
{
	test_expect_violations(&test_chip_a, 4);
	test_enable_oscillator(&test_chip_a);

	XFER(&spi_a, ST25R3916_CMD_ADJUST_REGULATORS);
	expect_violation(&test_chip_a,
			 "Adjust regulators without reg_s toggled 1 then 0 since the last "
			 "adjustment, power-up or Set default");

	/* Writing 0 alone, or 1 alone, is no toggle. */
	XFER(&spi_a, WR(ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL), 0x00);
	XFER(&spi_a, ST25R3916_CMD_ADJUST_REGULATORS);
	XFER(&spi_a, WR(ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL), ST25R3916_BIT_REG_S);
	XFER(&spi_a, ST25R3916_CMD_ADJUST_REGULATORS);
	zassert_str_equal(st25r3916_emul_violation_reason(test_chip_a.emul),
			  "Adjust regulators while reg_s is 1");

	/* One toggle is good for one adjustment. */
	XFER(&spi_a, WR(ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL), 0x00);
	XFER(&spi_a, ST25R3916_CMD_ADJUST_REGULATORS);
	/* The default duration after a reset is 2 ms (st25r3916_emul.h). */
	test_sleep_past(K_MSEC(2));
	XFER(&spi_a, ST25R3916_CMD_ADJUST_REGULATORS);
	zassert_equal(st25r3916_emul_violations(test_chip_a.emul), 4);
	zassert_equal(st25r3916_emul_cmd_count(test_chip_a.emul), 1);
}

TEST_BUS(st25r3916_emul, test_violation_adjust_regulators_before_the_oscillator_is_stable)
{
	test_expect_violations(&test_chip_b, 1);
	st25r3916_emul_set_osc_delay(test_chip_b.emul, K_FOREVER);
	XFER(&spi_b, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	toggle_reg_s(&spi_b);
	XFER(&spi_b, ST25R3916_CMD_ADJUST_REGULATORS);
	expect_violation(&test_chip_b,
			 "direct command that needs en sent before the oscillator is stable");
	zassert_false(st25r3916_emul_cmd_running(test_chip_b.emul));
}

TEST_BUS(st25r3916_emul, test_violation_frame_while_a_command_runs)
{
	test_expect_violations(&test_chip_b, 1);
	test_enable_oscillator(&test_chip_b);
	st25r3916_emul_set_adjust_regulators(test_chip_b.emul, K_MSEC(3), 0x55);
	toggle_reg_s(&spi_b);
	XFER(&spi_b, ST25R3916_CMD_ADJUST_REGULATORS);
	XFER(&spi_b, WR(ST25R3916_REG_GENERAL_PURPOSE_TIMER_1), 0x11);
	expect_violation(&test_chip_b, "SPI frame while a direct command runs");
	/* The frame was not decoded. */
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_GENERAL_PURPOSE_TIMER_1), 0x00);

	test_sleep_past(K_MSEC(3));
	XFER(&spi_b, WR(ST25R3916_REG_GENERAL_PURPOSE_TIMER_1), 0x11);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_GENERAL_PURPOSE_TIMER_1), 0x11);
}

TEST_BUS(st25r3916_emul, test_command_that_never_finishes)
{
	test_enable_oscillator(&test_chip_b);
	st25r3916_emul_set_adjust_regulators(test_chip_b.emul, K_FOREVER, 0x55);
	toggle_reg_s(&spi_b);
	XFER(&spi_b, ST25R3916_CMD_ADJUST_REGULATORS);
	k_sleep(K_MSEC(50));
	zassert_true(st25r3916_emul_cmd_running(test_chip_b.emul));
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_TIMER_AND_NFC_INTERRUPT), 0x00);

	/*
	 * A host that gave up may talk to it, and each frame until the one
	 * that clears en is counted apart; clearing en ends it, with no
	 * interrupt.
	 */
	zassert_equal(st25r3916_emul_hung_frame_count(test_chip_b.emul), 0);
	XFER(&spi_b, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0xFE);
	zassert_equal(st25r3916_emul_hung_frame_count(test_chip_b.emul), 1);
	XFER(&spi_b, WR(ST25R3916_REG_OPERATION_CONTROL), 0x00);
	zassert_equal(st25r3916_emul_hung_frame_count(test_chip_b.emul), 2);
	zassert_false(st25r3916_emul_cmd_running(test_chip_b.emul));
	XFER(&spi_b, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0xFE);
	zassert_equal(st25r3916_emul_hung_frame_count(test_chip_b.emul), 2);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_MASK_MAIN_INTERRUPT), 0xFE);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_REGULATOR_DISPLAY), 0x00);
}

TEST_BUS(st25r3916_emul, test_stop_commands_end_a_running_command)
{
	/*
	 * Stop all activities stops direct command execution (DS13541 Table 14,
	 * section 4.4.2), and Set default performs it (section 4.4.1). The
	 * frame itself is still forbidden while the command runs (section
	 * 4.3.3): one violation each, and the command ends without I_dct.
	 */
	static const uint8_t stops[] = {ST25R3916_CMD_STOP_ALL_ACTIVITIES,
					ST25R3916_CMD_SET_DEFAULT};

	test_expect_violations(&test_chip_b, 1);
	for (size_t i = 0; i < ARRAY_SIZE(stops); i++) {
		st25r3916_emul_reset(test_chip_b.emul);
		test_enable_oscillator(&test_chip_b);
		st25r3916_emul_set_adjust_regulators(test_chip_b.emul, K_MSEC(3), 0x55);
		toggle_reg_s(&spi_b);
		XFER(&spi_b, ST25R3916_CMD_ADJUST_REGULATORS);
		zassert_true(st25r3916_emul_cmd_running(test_chip_b.emul));

		XFER(&spi_b, stops[i]);
		expect_violation(&test_chip_b, "SPI frame while a direct command runs");
		zassert_false(st25r3916_emul_cmd_running(test_chip_b.emul), "%02x", stops[i]);
		test_sleep_past(K_MSEC(3));
		zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_TIMER_AND_NFC_INTERRUPT), 0x00,
			      "%02x", stops[i]);
		zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_REGULATOR_DISPLAY), 0x00, "%02x",
			      stops[i]);
		zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 2, "%02x", stops[i]);
	}
}

TEST_BUS(st25r3916_emul, test_stop_all_activities_ends_a_command_that_hangs)
{
	test_enable_oscillator(&test_chip_a);
	st25r3916_emul_set_adjust_regulators(test_chip_a.emul, K_FOREVER, 0x55);
	toggle_reg_s(&spi_a);
	XFER(&spi_a, ST25R3916_CMD_ADJUST_REGULATORS);
	XFER(&spi_a, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	zassert_false(st25r3916_emul_cmd_running(test_chip_a.emul));
	zassert_equal(st25r3916_emul_hung_frame_count(test_chip_a.emul), 1);
	zassert_equal(emul_reg(&test_chip_a, ST25R3916_REG_TIMER_AND_NFC_INTERRUPT), 0x00);
}

TEST_BUS(st25r3916_emul, test_back_door_register_change_moves_the_pin_at_once)
{
	zassert_equal(pin_line(&test_chip_b), 0);
	zassert_ok(st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_MAIN_INTERRUPT,
					  ST25R3916_BIT_I_RXE));
	zassert_equal(pin_line(&test_chip_b), 1);
	zassert_ok(st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_MASK_MAIN_INTERRUPT,
					  ST25R3916_BIT_M_RXE));
	zassert_equal(pin_line(&test_chip_b), 0);
	zassert_ok(st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_MASK_MAIN_INTERRUPT, 0));
	zassert_equal(pin_line(&test_chip_b), 1);
	zassert_ok(st25r3916_emul_reg_set(test_chip_b.emul, ST25R3916_REG_MAIN_INTERRUPT, 0));
	zassert_equal(pin_line(&test_chip_b), 0);
}

/* Trigger RC calibration. DS13541 section 4.4.15, Table 112. */

TEST_BUS(st25r3916_emul, test_rc_calibration_on_st25r3916b)
{
	test_enable_oscillator(&test_chip_b);
	st25r3916_emul_set_rc_calibration(test_chip_b.emul, K_MSEC(2), 0x05);
	XFER(&spi_b, ST25R3916_CMD_TRIGGER_RC_CALIBRATION);
	zassert_true(st25r3916_emul_cmd_running(test_chip_b.emul));
	test_sleep_past(K_MSEC(2));
	zassert_false(st25r3916_emul_cmd_running(test_chip_b.emul));
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_TIMER_AND_NFC_INTERRUPT),
		      ST25R3916_BIT_I_DCT);
	zassert_equal(emul_reg(&test_chip_b, ST25R3916_REG_AWS_TIME_6), 0x05);
}

ZTEST_SUITE(st25r3916_emul, NULL, test_setup, test_before, test_after, NULL);
