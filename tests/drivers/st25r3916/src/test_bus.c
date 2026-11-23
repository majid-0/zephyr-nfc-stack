/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.3.3, 4.4, 4.5
 */

/*
 * Register access and direct commands: the bytes on the wire, and what they
 * do to the chip.
 *
 * Frame layout, DS12484 Table 11 and section 4.3.3, DS13541 Table 12 and
 * section 4.3.3: register write 00h | address then the data; register read
 * 40h | address then one clock-only byte per register; space B is the same
 * with FBh in front; a direct command is its code alone.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "test_common.h"

#define WR(addr)       (ST25R3916_SPI_REG_WRITE | ((addr) & 0x3F))
#define RD(addr)       (ST25R3916_SPI_REG_READ | ((addr) & 0x3F))
#define SPACE_B_PREFIX ST25R3916_CMD_REGISTER_SPACE_B_ACCESS

/* Space A registers that are read/write with reset value 0 on both chips. */
#define REG_A_RW   ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS /* 05h */
#define REG_A_GPT1 ST25R3916_REG_GENERAL_PURPOSE_TIMER_1            /* 13h */
/* A space B register that is read/write on both chips. */
#define REG_B_RW   ST25R3916_REG_EMD_SUPPRESSION_CONFIGURATION /* B 05h */

static uint8_t emul_reg(const struct test_chip *chip, uint16_t reg)
{
	uint8_t val = 0;

	zassert_ok(st25r3916_emul_reg_get(chip->emul, reg, &val));

	return val;
}

static void set_emul_reg(const struct test_chip *chip, uint16_t reg, uint8_t val)
{
	zassert_ok(st25r3916_emul_reg_set(chip->emul, reg, val));
}

/* Wire bytes, space A. */

TEST_BUS(st25r3916_regs, test_read_one_register_in_space_a)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t val = 0;

		set_emul_reg(chip, REG_A_RW, 0x5A);
		zassert_ok(st25r3916_reg_read(chip->dev, REG_A_RW, &val));
		zassert_equal(val, 0x5A, "%s: read %02x", chip->name, val);
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 2, RD(0x05));
	}
}

TEST_BUS(st25r3916_regs, test_read_a_burst_in_space_a)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t buf[3] = {0};

		set_emul_reg(chip, ST25R3916_REG_GENERAL_PURPOSE_TIMER_1, 0x11);
		set_emul_reg(chip, ST25R3916_REG_GENERAL_PURPOSE_TIMER_2, 0x22);
		set_emul_reg(chip, ST25R3916_REG_PPON2_FIELD_WAITING, 0x33);
		zassert_ok(st25r3916_reg_read_burst(chip->dev, REG_A_GPT1, buf, sizeof(buf)));
		zassert_mem_equal(buf, ((uint8_t[]){0x11, 0x22, 0x33}), 3, "%s: read %s",
				  chip->name, test_hex(buf, sizeof(buf)));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 4, RD(0x13));
	}
}

TEST_BUS(st25r3916_regs, test_write_one_register_in_space_a)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		zassert_ok(st25r3916_reg_write(chip->dev, REG_A_RW, 0xA5));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, WR(0x05), 0xA5);
		zassert_equal(emul_reg(chip, REG_A_RW), 0xA5);
	}
}

TEST_BUS(st25r3916_regs, test_write_a_burst_in_space_a)
{
	static const uint8_t vals[] = {0xA1, 0xA2, 0xA3};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		zassert_ok(st25r3916_reg_write_burst(chip->dev, REG_A_GPT1, vals, sizeof(vals)));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, WR(0x13), 0xA1, 0xA2, 0xA3);

		/* Auto-increment: one register each, neighbours untouched. */
		zassert_equal(emul_reg(chip, ST25R3916_REG_TIMER_AND_EMV_CONTROL), 0x00);
		zassert_equal(emul_reg(chip, ST25R3916_REG_GENERAL_PURPOSE_TIMER_1), 0xA1);
		zassert_equal(emul_reg(chip, ST25R3916_REG_GENERAL_PURPOSE_TIMER_2), 0xA2);
		zassert_equal(emul_reg(chip, ST25R3916_REG_PPON2_FIELD_WAITING), 0xA3);
		zassert_equal(emul_reg(chip, ST25R3916_REG_MASK_MAIN_INTERRUPT), 0x00);
	}
}

/* Wire bytes, space B. */

TEST_BUS(st25r3916_regs, test_read_one_register_in_space_b)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t val = 0;

		set_emul_reg(chip, ST25R3916_REG_CORRELATOR_CONFIGURATION_1, 0x77);
		zassert_ok(st25r3916_reg_read(chip->dev, ST25R3916_REG_CORRELATOR_CONFIGURATION_1,
					      &val));
		zassert_equal(val, 0x77, "%s: read %02x", chip->name, val);
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 3, SPACE_B_PREFIX, RD(0x0C));
	}
}

TEST_BUS(st25r3916_regs, test_read_a_burst_in_space_b)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t buf[4] = {0};

		set_emul_reg(chip, ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_1, 0x81);
		set_emul_reg(chip, ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_2, 0x82);
		set_emul_reg(chip, ST25R3916_REG_UNDERSHOOT_PROTECTION_CONFIGURATION_1, 0x83);
		set_emul_reg(chip, ST25R3916_REG_UNDERSHOOT_PROTECTION_CONFIGURATION_2, 0x84);
		zassert_ok(st25r3916_reg_read_burst(
			chip->dev, ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_1, buf,
			sizeof(buf)));
		zassert_mem_equal(buf, ((uint8_t[]){0x81, 0x82, 0x83, 0x84}), 4, "%s: read %s",
				  chip->name, test_hex(buf, sizeof(buf)));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 6, SPACE_B_PREFIX, RD(0x30));
	}
}

TEST_BUS(st25r3916_regs, test_write_one_register_in_space_b)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		zassert_ok(st25r3916_reg_write(chip->dev, REG_B_RW, 0x4B));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, SPACE_B_PREFIX, WR(0x05), 0x4B);
		zassert_equal(emul_reg(chip, REG_B_RW), 0x4B);
	}
}

TEST_BUS(st25r3916_regs, test_write_a_burst_in_space_b)
{
	static const uint8_t vals[] = {0x91, 0x92, 0x93, 0x94};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		zassert_ok(st25r3916_reg_write_burst(
			chip->dev, ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_1, vals,
			sizeof(vals)));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, SPACE_B_PREFIX, WR(0x30), 0x91, 0x92, 0x93, 0x94);
		zassert_equal(emul_reg(chip, ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_1),
			      0x91);
		zassert_equal(emul_reg(chip, ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_2),
			      0x92);
		zassert_equal(emul_reg(chip, ST25R3916_REG_UNDERSHOOT_PROTECTION_CONFIGURATION_1),
			      0x93);
		zassert_equal(emul_reg(chip, ST25R3916_REG_UNDERSHOOT_PROTECTION_CONFIGURATION_2),
			      0x94);
		/* The space A registers at the same addresses are untouched. */
		zassert_equal(emul_reg(chip, 0x30), 0x00);
		zassert_equal(emul_reg(chip, ST25R3916_REG_AUXILIARY_DISPLAY), 0x00);
		zassert_equal(emul_reg(chip, ST25R3916_REG_WAKE_UP_TIMER_CONTROL), 0x00);
		zassert_equal(emul_reg(chip, ST25R3916_REG_AMPLITUDE_MEASUREMENT_CONFIGURATION),
			      0x00);
	}
}

TEST_BUS(st25r3916_regs, test_bursts_reach_the_last_address)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t all[ST25R3916_REG_COUNT];
		uint8_t two[2] = {0};

		/* The whole of space A in one burst; the identity is the last byte. */
		zassert_ok(st25r3916_reg_read_burst(chip->dev, 0x00, all, sizeof(all)));
		TEST_EXPECT_FRAME_HEAD(chip, 0, 1 + ST25R3916_REG_COUNT, RD(0x00));
		zassert_equal(all[ST25R3916_REG_IC_IDENTITY], chip->identity, "%s: read %02x",
			      chip->name, all[ST25R3916_REG_IC_IDENTITY]);

		/* Two registers ending at 3Fh in space B. */
		zassert_ok(st25r3916_reg_read_burst(chip->dev, ST25R3916_SPACE_B | 0x3E, two,
						    sizeof(two)));
		TEST_EXPECT_FRAME_HEAD(chip, 0, 4, SPACE_B_PREFIX, RD(0x3E));
		test_expect_frames(chip, 2);
	}
}

/* Read-modify-write. */

TEST_BUS(st25r3916_regs, test_update_writes_when_the_value_changes)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		set_emul_reg(chip, REG_A_RW, 0xA5);
		zassert_ok(st25r3916_reg_update(chip->dev, REG_A_RW, 0x0F, 0x03));
		test_expect_frames(chip, 2);
		TEST_EXPECT_FRAME_HEAD(chip, 1, 2, RD(0x05));
		TEST_EXPECT_FRAME(chip, 0, WR(0x05), 0xA3);
		zassert_equal(emul_reg(chip, REG_A_RW), 0xA3);
	}
}

TEST_BUS(st25r3916_regs, test_update_ignores_value_bits_outside_the_mask)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		set_emul_reg(chip, REG_A_RW, 0xA5);
		zassert_ok(st25r3916_reg_update(chip->dev, REG_A_RW, 0x0F, 0x53));
		TEST_EXPECT_FRAME(chip, 0, WR(0x05), 0xA3);
		zassert_equal(emul_reg(chip, REG_A_RW), 0xA3);
	}
}

TEST_BUS(st25r3916_regs, test_update_skips_the_write_when_nothing_changes)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		set_emul_reg(chip, REG_A_RW, 0xA5);
		zassert_ok(st25r3916_reg_update(chip->dev, REG_A_RW, 0x0F, 0x05));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 2, RD(0x05));
		zassert_equal(emul_reg(chip, REG_A_RW), 0xA5);
	}
}

TEST_BUS(st25r3916_regs, test_update_in_space_b)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		set_emul_reg(chip, ST25R3916_REG_AUXILIARY_MODULATION_SETTING, 0x10);
		zassert_ok(
			st25r3916_reg_update(chip->dev, ST25R3916_REG_AUXILIARY_MODULATION_SETTING,
					     ST25R3916_BIT_DIS_REG_AM, ST25R3916_BIT_DIS_REG_AM));
		test_expect_frames(chip, 2);
		TEST_EXPECT_FRAME_HEAD(chip, 1, 3, SPACE_B_PREFIX, RD(0x28));
		TEST_EXPECT_FRAME(chip, 0, SPACE_B_PREFIX, WR(0x28), 0x90);
		zassert_equal(emul_reg(chip, ST25R3916_REG_AUXILIARY_MODULATION_SETTING), 0x90);
	}
}

/* Behaviour of the chip model through the driver. */

TEST_BUS(st25r3916_regs, test_space_a_and_space_b_do_not_alias)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t a = 0;
		uint8_t b = 0;

		zassert_ok(st25r3916_reg_write(chip->dev, REG_A_RW, 0x11));
		zassert_ok(st25r3916_reg_write(chip->dev, REG_B_RW, 0x22));
		zassert_equal(emul_reg(chip, REG_A_RW), 0x11, "%s", chip->name);
		zassert_equal(emul_reg(chip, REG_B_RW), 0x22, "%s", chip->name);

		zassert_ok(st25r3916_reg_read(chip->dev, REG_A_RW, &a));
		zassert_ok(st25r3916_reg_read(chip->dev, REG_B_RW, &b));
		zassert_equal(a, 0x11, "%s: space A read %02x", chip->name, a);
		zassert_equal(b, 0x22, "%s: space B read %02x", chip->name, b);
	}
}

TEST_BUS(st25r3916_regs, test_a_write_to_a_read_only_register_changes_nothing)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t val = 0;

		zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_IC_IDENTITY, 0x00));
		TEST_EXPECT_FRAME(chip, 0, WR(0x3F), 0x00);
		zassert_ok(st25r3916_reg_read(chip->dev, ST25R3916_REG_IC_IDENTITY, &val));
		zassert_equal(val, chip->identity, "%s: identity now %02x", chip->name, val);

		zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_TX_DRIVER_TIMING_DISPLAY,
					       0xFF));
		zassert_equal(emul_reg(chip, ST25R3916_REG_TX_DRIVER_TIMING_DISPLAY), 0x00);
	}
}

TEST_BUS(st25r3916_regs, test_a_missing_register_reads_zero)
{
	/* Space B address 00h is not a register on either chip. DS12484 / DS13541 section 4.5. */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t val = 0xEE;

		set_emul_reg(chip, ST25R3916_SPACE_B | 0x00, 0x99);
		zassert_ok(st25r3916_reg_read(chip->dev, ST25R3916_SPACE_B | 0x00, &val));
		zassert_equal(val, 0x00, "%s: read %02x", chip->name, val);
	}
}

TEST_BUS(st25r3916_regs, test_interrupt_registers_clear_when_read)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t buf[4] = {0};

		set_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT, ST25R3916_BIT_I_RXE);
		set_emul_reg(chip, ST25R3916_REG_TIMER_AND_NFC_INTERRUPT, ST25R3916_BIT_I_NRE);
		set_emul_reg(chip, ST25R3916_REG_ERROR_AND_WAKE_UP_INTERRUPT, ST25R3916_BIT_I_CRC);
		set_emul_reg(chip, ST25R3916_REG_PASSIVE_TARGET_INTERRUPT, ST25R3916_BIT_I_WU_A);

		zassert_ok(st25r3916_reg_read_burst(chip->dev, ST25R3916_REG_MAIN_INTERRUPT, buf,
						    sizeof(buf)));
		zassert_mem_equal(buf,
				  ((uint8_t[]){ST25R3916_BIT_I_RXE, ST25R3916_BIT_I_NRE,
					       ST25R3916_BIT_I_CRC, ST25R3916_BIT_I_WU_A}),
				  4, "%s: read %s", chip->name, test_hex(buf, sizeof(buf)));
		TEST_EXPECT_FRAME_HEAD(chip, 0, 5, RD(0x1A));

		zassert_ok(st25r3916_reg_read_burst(chip->dev, ST25R3916_REG_MAIN_INTERRUPT, buf,
						    sizeof(buf)));
		zassert_mem_equal(buf, ((uint8_t[]){0, 0, 0, 0}), 4, "%s: second read %s",
				  chip->name, test_hex(buf, sizeof(buf)));
	}
}

TEST_BUS(st25r3916_regs, test_setting_en_reports_a_stable_oscillator)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t aux = 0;

		/* The ST25R3916 wants its power-on test write before en. DS12484 section 4.1. */
		zassert_ok(st25r3916_test_write(chip->dev, ST25R3916_TEST_POWER_ON_ADDR,
						ST25R3916_TEST_POWER_ON_VALUE));
		st25r3916_emul_set_osc_delay(chip->emul, K_MSEC(2));
		zassert_ok(st25r3916_reg_update(chip->dev, ST25R3916_REG_OPERATION_CONTROL,
						ST25R3916_BIT_EN, ST25R3916_BIT_EN));
		zassert_ok(st25r3916_reg_read(chip->dev, ST25R3916_REG_AUXILIARY_DISPLAY, &aux));
		zassert_true((aux & ST25R3916_BIT_OSC_OK) == 0, "%s: aux %02x at once", chip->name,
			     aux);

		/* osc_ok once the start-up is over. DS12484 Table 98; DS13541 Table 98. */
		test_sleep_past(K_MSEC(2));
		zassert_ok(st25r3916_reg_read(chip->dev, ST25R3916_REG_AUXILIARY_DISPLAY, &aux));
		zassert_true((aux & ST25R3916_BIT_OSC_OK) != 0, "%s: aux %02x", chip->name, aux);
	}
}

/* Direct commands. */

TEST_BUS(st25r3916_cmd, test_a_command_is_its_code_alone)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t cmd = 0;

		zassert_ok(st25r3916_cmd(chip->dev, ST25R3916_CMD_MASK_RECEIVE_DATA));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, ST25R3916_CMD_MASK_RECEIVE_DATA);
		zassert_equal(st25r3916_emul_cmd_count(chip->emul), 1);
		zassert_ok(st25r3916_emul_cmd_get(chip->emul, 0, &cmd));
		zassert_equal(cmd, ST25R3916_CMD_MASK_RECEIVE_DATA);
	}
}

TEST_BUS(st25r3916_cmd, test_set_default_restores_reset_values)
{
	static const uint8_t junk[] = {1, 2, 3};
	const uint8_t op = ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		zassert_ok(st25r3916_test_write(chip->dev, ST25R3916_TEST_POWER_ON_ADDR,
						ST25R3916_TEST_POWER_ON_VALUE));
		zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_OPERATION_CONTROL, op));
		/*
		 * Let the oscillator start, so that Set default finds it running:
		 * 1 ms after a reset (st25r3916_emul.h).
		 */
		test_sleep_past(K_MSEC(1));
		zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_MODE_DEFINITION, 0x00));
		zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_RECEIVER_CONFIGURATION_2,
					       0x00));
		zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_CORRELATOR_CONFIGURATION_1,
					       0x00));
		zassert_ok(st25r3916_reg_write(chip->dev, REG_A_RW, 0xFF));
		zassert_equal(st25r3916_emul_fifo_fill(chip->emul, junk, sizeof(junk)), 3);

		zassert_ok(st25r3916_cmd(chip->dev, ST25R3916_CMD_SET_DEFAULT));
		TEST_EXPECT_FRAME(chip, 0, ST25R3916_CMD_SET_DEFAULT);

		/*
		 * Operation control keeps its value and the oscillator keeps
		 * running: its default applies at power-up only (DS12484 Table 21
		 * footnote 1; DS13541 Table 22 footnote 1), although section 4.4.1
		 * of both says Set default resets all registers. The emulator
		 * follows the footnote; an assumption until checked on a chip.
		 */
		zassert_equal(emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL), op, "%s: %02x",
			      chip->name, emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL));
		zassert_equal(emul_reg(chip, ST25R3916_REG_AUXILIARY_DISPLAY) &
				      ST25R3916_BIT_OSC_OK,
			      ST25R3916_BIT_OSC_OK, "%s", chip->name);
		/* om = 0001b: DS12484 Table 22; DS13541 Table 23. */
		zassert_equal(emul_reg(chip, ST25R3916_REG_MODE_DEFINITION), 0x08);
		/* DS12484 Table 41: 2Ch; DS13541 Table 41: 2Dh (agc6_3 defaults to 1). */
		zassert_equal(emul_reg(chip, ST25R3916_REG_RECEIVER_CONFIGURATION_2),
			      chip == &test_chip_a ? 0x2C : 0x2D, "%s", chip->name);
		/* DS12484 Table 46; DS13541 Table 46. */
		zassert_equal(emul_reg(chip, ST25R3916_REG_CORRELATOR_CONFIGURATION_1), 0x93);
		zassert_equal(emul_reg(chip, REG_A_RW), 0x00);
		zassert_equal(st25r3916_emul_fifo_peek(chip->emul, NULL, 0), 0);
		zassert_equal(emul_reg(chip, ST25R3916_REG_IC_IDENTITY), chip->identity);
	}
}

TEST_BUS(st25r3916_cmd, test_stop_all_activities_clears_fifo_and_interrupts)
{
	static const uint8_t junk[] = {1, 2, 3};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		test_enable_oscillator(chip);
		set_emul_reg(chip, ST25R3916_REG_MASK_MAIN_INTERRUPT, 0xFE);
		set_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT, ST25R3916_BIT_I_TXE);
		set_emul_reg(chip, ST25R3916_REG_PASSIVE_TARGET_INTERRUPT, ST25R3916_BIT_I_APON);
		zassert_equal(st25r3916_emul_fifo_fill(chip->emul, junk, sizeof(junk)), 3);

		zassert_ok(st25r3916_cmd(chip->dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES));
		TEST_EXPECT_FRAME(chip, 0, ST25R3916_CMD_STOP_ALL_ACTIVITIES);

		zassert_equal(st25r3916_emul_fifo_peek(chip->emul, NULL, 0), 0);
		zassert_equal(emul_reg(chip, ST25R3916_REG_FIFO_STATUS_1), 0);
		zassert_equal(emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT), 0);
		zassert_equal(emul_reg(chip, ST25R3916_REG_PASSIVE_TARGET_INTERRUPT), 0);
		/* Other registers stay. DS12484 section 4.4.2; DS13541 section 4.4.2. */
		zassert_equal(emul_reg(chip, ST25R3916_REG_MASK_MAIN_INTERRUPT), 0xFE);
		zassert_equal(emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	}
}

TEST_BUS(st25r3916_cmd, test_clear_fifo_leaves_the_interrupts)
{
	static const uint8_t junk[] = {1, 2, 3};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		test_enable_oscillator(chip);
		set_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT, ST25R3916_BIT_I_TXE);
		zassert_equal(st25r3916_emul_fifo_fill(chip->emul, junk, sizeof(junk)), 3);

		zassert_ok(st25r3916_cmd(chip->dev, ST25R3916_CMD_CLEAR_FIFO));
		TEST_EXPECT_FRAME(chip, 0, ST25R3916_CMD_CLEAR_FIFO);

		zassert_equal(st25r3916_emul_fifo_peek(chip->emul, NULL, 0), 0);
		/*
		 * Section 4.4.3 of both datasheets says Clear FIFO leaves the
		 * interrupt status alone; section 4.3.1 lists Clear FIFO among the
		 * events that clear it. The emulator follows 4.4.3; an assumption
		 * until checked on a chip.
		 */
		zassert_equal(emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT), ST25R3916_BIT_I_TXE);
	}
}

/* Test register writes. */

TEST_BUS(st25r3916_cmd, test_test_write_frame)
{
	/* Test access, then a register write. DS12484 sections 4.1, 4.4.17; DS13541 4.4.16. */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t val = 0;

		zassert_ok(st25r3916_test_write(chip->dev, 0x01, 0x5A));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, ST25R3916_CMD_TEST_ACCESS, WR(0x01), 0x5A);
		zassert_ok(st25r3916_emul_test_reg_get(chip->emul, 0x01, &val));
		zassert_equal(val, 0x5A, "%s: test register 01h %02x", chip->name, val);

		zassert_ok(st25r3916_test_write(chip->dev, 0x3F, 0xC3));
		TEST_EXPECT_FRAME(chip, 0, ST25R3916_CMD_TEST_ACCESS, WR(0x3F), 0xC3);

		/* The 3-byte frame FCh / 04h / 10h of DS12484 section 4.1. */
		zassert_ok(st25r3916_test_write(chip->dev, ST25R3916_TEST_POWER_ON_ADDR,
						ST25R3916_TEST_POWER_ON_VALUE));
		TEST_EXPECT_FRAME(chip, 0, 0xFC, 0x04, 0x10);
		zassert_true(st25r3916_emul_power_on_test_write_done(chip->emul), "%s", chip->name);
		test_expect_frames(chip, 3);
		/* Register 04h of space A is a different register and stays untouched. */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_BIT_RATE_DEFINITION), 0x00);
	}
}

TEST_BUS(st25r3916_args, test_test_write_refuses_an_address_above_3fh)
{
	static const uint8_t bad[] = {0x40, 0x41, 0x80, 0xC0, 0xFF};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		for (size_t j = 0; j < ARRAY_SIZE(bad); j++) {
			zassert_equal(st25r3916_test_write(test_chips[i]->dev, bad[j], 0x10),
				      -EINVAL, "addr %02x", bad[j]);
		}
		test_expect_frames(test_chips[i], 0);
	}
}

TEST_BUS(st25r3916_errors, test_test_write_reports_a_bus_error)
{
	static const int errs[] = {-EIO, -ETIMEDOUT, -EINVAL};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		for (size_t j = 0; j < ARRAY_SIZE(errs); j++) {
			st25r3916_emul_fail(test_chips[i]->emul, 0, 1, errs[j]);
			zassert_equal(st25r3916_test_write(test_chips[i]->dev, 0x04, 0x10), -EIO,
				      "%s: bus error %d", test_chips[i]->name, errs[j]);
		}
		test_expect_frames(test_chips[i], 0);
		zassert_false(st25r3916_emul_power_on_test_write_done(test_chips[i]->emul));
	}
}

/* The two chips differ. */

TEST_BUS(st25r3916_cmd, test_capacitive_sensor_register_exists_on_st25r3916_only)
{
	uint8_t a = 0;
	uint8_t b = 0;

	/* Space A 2Fh: DS12484 Table 96; absent from DS13541 Table 18. */
	zassert_ok(st25r3916_reg_write(test_chip_a.dev, ST25R3916_REG_CAPACITIVE_SENSOR_CONTROL,
				       0x55));
	zassert_ok(st25r3916_reg_write(test_chip_b.dev, ST25R3916_REG_CAPACITIVE_SENSOR_CONTROL,
				       0x55));
	TEST_EXPECT_FRAME(&test_chip_a, 0, WR(0x2F), 0x55);
	TEST_EXPECT_FRAME(&test_chip_b, 0, WR(0x2F), 0x55);

	zassert_ok(
		st25r3916_reg_read(test_chip_a.dev, ST25R3916_REG_CAPACITIVE_SENSOR_CONTROL, &a));
	zassert_ok(
		st25r3916_reg_read(test_chip_b.dev, ST25R3916_REG_CAPACITIVE_SENSOR_CONTROL, &b));
	zassert_equal(a, 0x55, "ST25R3916 read %02x", a);
	zassert_equal(b, 0x00, "ST25R3916B read %02x", b);
}

TEST_BUS(st25r3916_cmd, test_aws_config_register_exists_on_st25r3916b_only)
{
	uint8_t a = 0;
	uint8_t b = 0;

	/* Space B 2Eh: DS13541 Table 96; not in DS12484 space B. */
	zassert_ok(st25r3916_reg_write(test_chip_a.dev, ST25R3916_REG_AWS_CONFIG_1, 0x0B));
	zassert_ok(st25r3916_reg_write(test_chip_b.dev, ST25R3916_REG_AWS_CONFIG_1, 0x0B));
	TEST_EXPECT_FRAME(&test_chip_a, 0, SPACE_B_PREFIX, WR(0x2E), 0x0B);
	TEST_EXPECT_FRAME(&test_chip_b, 0, SPACE_B_PREFIX, WR(0x2E), 0x0B);

	zassert_ok(st25r3916_reg_read(test_chip_a.dev, ST25R3916_REG_AWS_CONFIG_1, &a));
	zassert_ok(st25r3916_reg_read(test_chip_b.dev, ST25R3916_REG_AWS_CONFIG_1, &b));
	zassert_equal(a, 0x00, "ST25R3916 read %02x", a);
	zassert_equal(b, 0x0B, "ST25R3916B read %02x", b);
}

TEST_BUS(st25r3916_cmd, test_calibrate_capacitive_sensor_exists_on_st25r3916_only)
{
	/* DS12484 Table 13 lists DDh; DS13541 Table 14 does not. */
	test_expect_violations(&test_chip_b, 1);

	zassert_ok(st25r3916_cmd(test_chip_a.dev, ST25R3916_CMD_CALIBRATE_CAPACITIVE_SENSOR));
	TEST_EXPECT_FRAME(&test_chip_a, 0, ST25R3916_CMD_CALIBRATE_CAPACITIVE_SENSOR);
	zassert_equal(st25r3916_emul_cmd_count(test_chip_a.emul), 1);
	zassert_equal(st25r3916_emul_violations(test_chip_a.emul), 0, "%s",
		      st25r3916_emul_violation_reason(test_chip_a.emul));

	/* The driver does not filter: the frame goes out and the chip ignores it. */
	zassert_ok(st25r3916_cmd(test_chip_b.dev, ST25R3916_CMD_CALIBRATE_CAPACITIVE_SENSOR));
	TEST_EXPECT_FRAME(&test_chip_b, 0, ST25R3916_CMD_CALIBRATE_CAPACITIVE_SENSOR);
	zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 0);
	zassert_equal(st25r3916_emul_violations(test_chip_b.emul), 1);
}

TEST_BUS(st25r3916_cmd, test_trigger_rc_calibration_exists_on_st25r3916b_only)
{
	/* DS13541 Table 14 lists EAh, which needs en; DS12484 Table 13 does not have it. */
	test_expect_violations(&test_chip_a, 1);

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		test_enable_oscillator(test_chips[i]);
		zassert_ok(st25r3916_cmd(test_chips[i]->dev, ST25R3916_CMD_TRIGGER_RC_CALIBRATION));
		TEST_EXPECT_FRAME(test_chips[i], 0, ST25R3916_CMD_TRIGGER_RC_CALIBRATION);
	}

	zassert_equal(st25r3916_emul_cmd_count(test_chip_b.emul), 1);
	zassert_equal(st25r3916_emul_violations(test_chip_b.emul), 0, "%s",
		      st25r3916_emul_violation_reason(test_chip_b.emul));
	zassert_equal(st25r3916_emul_cmd_count(test_chip_a.emul), 0);
	zassert_equal(st25r3916_emul_violations(test_chip_a.emul), 1);
}

/* Arguments out of range: -EINVAL and nothing on the bus. */

/* Values that are not register identifiers: bits set outside SPACE_B and the address. */
static const uint16_t bad_regs[] = {
	0x0040, 0x0080, 0x00FF, ST25R3916_SPACE_B | 0x40, 0x0200, 0x8000, 0xFFFF,
};

TEST_BUS(st25r3916_args, test_register_calls_refuse_a_bad_identifier)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct device *dev = test_chips[i]->dev;

		for (size_t j = 0; j < ARRAY_SIZE(bad_regs); j++) {
			uint16_t reg = bad_regs[j];
			uint8_t buf[2] = {0};

			zassert_equal(st25r3916_reg_read(dev, reg, buf), -EINVAL, "reg %04x", reg);
			zassert_equal(st25r3916_reg_write(dev, reg, 0), -EINVAL, "reg %04x", reg);
			zassert_equal(st25r3916_reg_read_burst(dev, reg, buf, 1), -EINVAL,
				      "reg %04x", reg);
			zassert_equal(st25r3916_reg_write_burst(dev, reg, buf, 1), -EINVAL,
				      "reg %04x", reg);
			zassert_equal(st25r3916_reg_update(dev, reg, 0xFF, 0), -EINVAL, "reg %04x",
				      reg);
		}
		test_expect_frames(test_chips[i], 0);
	}
}

TEST_BUS(st25r3916_args, test_bursts_refuse_a_bad_length)
{
	static const struct {
		uint16_t reg;
		size_t len;
	} bad[] = {
		{0x00, 0},
		{ST25R3916_SPACE_B | 0x05, 0},
		{0x3F, 2},
		{0x30, 17},
		{0x00, ST25R3916_REG_COUNT + 1},
		{ST25R3916_SPACE_B | 0x3F, 2},
		{ST25R3916_SPACE_B | 0x01, ST25R3916_REG_COUNT},
	};
	uint8_t buf[ST25R3916_REG_COUNT + 1] = {0};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct device *dev = test_chips[i]->dev;

		for (size_t j = 0; j < ARRAY_SIZE(bad); j++) {
			zassert_equal(st25r3916_reg_read_burst(dev, bad[j].reg, buf, bad[j].len),
				      -EINVAL, "reg %04x len %zu", bad[j].reg, bad[j].len);
			zassert_equal(st25r3916_reg_write_burst(dev, bad[j].reg, buf, bad[j].len),
				      -EINVAL, "reg %04x len %zu", bad[j].reg, bad[j].len);
		}
		test_expect_frames(test_chips[i], 0);
	}
}

TEST_BUS(st25r3916_args, test_cmd_refuses_codes_below_c0h)
{
	static const uint8_t bad[] = {0x00, 0x3F, 0x40, 0x80, 0x9F, 0xBF};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		for (size_t j = 0; j < ARRAY_SIZE(bad); j++) {
			zassert_equal(st25r3916_cmd(test_chips[i]->dev, bad[j]), -EINVAL,
				      "cmd %02x", bad[j]);
		}
		test_expect_frames(test_chips[i], 0);
	}
}

TEST_BUS(st25r3916_args, test_cmd_sends_any_code_in_the_range)
{
	/* FFh is in the range the contract takes, but no chip command. */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		zassert_ok(st25r3916_cmd(test_chips[i]->dev, 0xFF));
		TEST_EXPECT_FRAME(test_chips[i], 0, 0xFF);
		test_expect_frames(test_chips[i], 1);
		zassert_str_equal(st25r3916_emul_violation_reason(test_chips[i]->emul),
				  "direct command the chip does not have");
		test_expect_violations(test_chips[i], 1);
	}
}

/* Bus errors: -EIO from every call. */

TEST_BUS(st25r3916_errors, test_every_call_reports_a_bus_error)
{
	static const uint8_t data[4] = {1, 2, 3, 4};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		const struct device *dev = chip->dev;
		uint8_t buf[4];

		test_enable_oscillator(chip);
		st25r3916_emul_fail(chip->emul, 0, UINT32_MAX, -EIO);

		zassert_equal(st25r3916_reg_read(dev, REG_A_RW, buf), -EIO);
		zassert_equal(st25r3916_reg_read(dev, REG_B_RW, buf), -EIO);
		zassert_equal(st25r3916_reg_write(dev, REG_A_RW, 1), -EIO);
		zassert_equal(st25r3916_reg_write(dev, REG_B_RW, 1), -EIO);
		zassert_equal(st25r3916_reg_read_burst(dev, REG_A_GPT1, buf, 3), -EIO);
		zassert_equal(st25r3916_reg_write_burst(dev, REG_A_GPT1, data, 3), -EIO);
		zassert_equal(st25r3916_reg_update(dev, REG_A_RW, 0x0F, 0x03), -EIO);
		zassert_equal(st25r3916_cmd(dev, ST25R3916_CMD_MASK_RECEIVE_DATA), -EIO);
		zassert_equal(st25r3916_fifo_load(dev, data, sizeof(data)), -EIO);
		zassert_equal(st25r3916_fifo_read(dev, buf, sizeof(buf)), -EIO);
		zassert_equal(st25r3916_pt_memory_load(dev, ST25R3916_PT_AREA_A_CONFIG, data,
						       sizeof(data)),
			      -EIO);
		zassert_equal(st25r3916_pt_memory_load(dev, ST25R3916_PT_AREA_F_CONFIG, data,
						       sizeof(data)),
			      -EIO);
		zassert_equal(
			st25r3916_pt_memory_load(dev, ST25R3916_PT_AREA_TSN, data, sizeof(data)),
			-EIO);
		zassert_equal(st25r3916_check_id(dev), -EIO);

		test_expect_frames(chip, 0);
	}
}

TEST_BUS(st25r3916_errors, test_any_controller_error_becomes_eio)
{
	/* The contract keeps -EINVAL for "nothing was sent"; a bus failure is -EIO. */
	static const int errs[] = {-EINVAL, -ETIMEDOUT, -EBUSY, -ENOTSUP, -EAGAIN};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct device *dev = test_chips[i]->dev;
		uint8_t val;

		for (size_t j = 0; j < ARRAY_SIZE(errs); j++) {
			st25r3916_emul_fail(test_chips[i]->emul, 0, 1, errs[j]);
			zassert_equal(st25r3916_reg_read(dev, REG_A_RW, &val), -EIO,
				      "%s: bus error %d", test_chips[i]->name, errs[j]);
			st25r3916_emul_fail(test_chips[i]->emul, 0, 1, errs[j]);
			zassert_equal(st25r3916_cmd(dev, ST25R3916_CMD_MASK_RECEIVE_DATA), -EIO,
				      "%s: bus error %d", test_chips[i]->name, errs[j]);
		}
	}
}

TEST_BUS(st25r3916_errors, test_update_reports_a_failed_write)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		set_emul_reg(chip, REG_A_RW, 0xA5);
		st25r3916_emul_fail(chip->emul, 1, 1, -EIO);
		zassert_equal(st25r3916_reg_update(chip->dev, REG_A_RW, 0x0F, 0x03), -EIO);
		/* The read went through, the write did not. */
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 2, RD(0x05));
		zassert_equal(emul_reg(chip, REG_A_RW), 0xA5);
	}
}

ZTEST_SUITE(st25r3916_regs, NULL, test_setup, test_before, test_after, NULL);
ZTEST_SUITE(st25r3916_cmd, NULL, test_setup, test_before, test_after, NULL);
ZTEST_SUITE(st25r3916_args, NULL, test_setup, test_before, test_after, NULL);
ZTEST_SUITE(st25r3916_errors, NULL, test_setup, test_before, test_after, NULL);
