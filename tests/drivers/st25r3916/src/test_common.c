/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.5
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/ztest.h>

#include "test_common.h"

/* Identity bytes after power-up: DS12484 Table 117 (2Ah); DS13541 Table 121 (31h). */
#define TEST_CHIP_A(node, chip_name)                                                               \
	{                                                                                          \
		.name = chip_name,                                                                 \
		.dev = DEVICE_DT_GET(node),                                                        \
		.emul = EMUL_DT_GET(node),                                                         \
		.irq = GPIO_DT_SPEC_GET(node, irq_gpios),                                          \
		.ic_type = ST25R3916_IC_TYPE_ST25R3916,                                            \
		.identity = 0x2A,                                                                  \
		.supply_3v3 = DT_ENUM_IDX(node, st_supply_mode) == 0,                              \
		.strong_io_drive = DT_PROP(node, st_strong_io_drive),                              \
	}

#define TEST_CHIP_B(node, chip_name)                                                               \
	{                                                                                          \
		.name = chip_name,                                                                 \
		.dev = DEVICE_DT_GET(node),                                                        \
		.emul = EMUL_DT_GET(node),                                                         \
		.irq = GPIO_DT_SPEC_GET(node, irq_gpios),                                          \
		.ic_type = ST25R3916_IC_TYPE_ST25R3916B,                                           \
		.identity = 0x31,                                                                  \
		.supply_3v3 = DT_ENUM_IDX(node, st_supply_mode) == 0,                              \
		.strong_io_drive = DT_PROP(node, st_strong_io_drive),                              \
	}

const struct test_chip test_chip_a = TEST_CHIP_A(DT_NODELABEL(st25r3916), "ST25R3916");
const struct test_chip test_chip_b = TEST_CHIP_B(DT_NODELABEL(st25r3916b), "ST25R3916B");
const struct test_chip test_chip_a_deferred =
	TEST_CHIP_A(DT_NODELABEL(st25r3916_deferred), "ST25R3916 (deferred init)");
const struct test_chip test_chip_b_deferred =
	TEST_CHIP_B(DT_NODELABEL(st25r3916b_deferred), "ST25R3916B (deferred init)");
const struct test_chip test_chip_a_deferred_osc =
	TEST_CHIP_A(DT_NODELABEL(st25r3916_deferred_osc), "ST25R3916 (deferred init, osc)");
const struct test_chip test_chip_b_deferred_osc =
	TEST_CHIP_B(DT_NODELABEL(st25r3916b_deferred_osc), "ST25R3916B (deferred init, osc)");

const struct test_chip *const test_chips[2] = {&test_chip_a, &test_chip_b};
const struct test_chip *const test_all_chips[6] = {
	&test_chip_a,
	&test_chip_b,
	&test_chip_a_deferred,
	&test_chip_b_deferred,
	&test_chip_a_deferred_osc,
	&test_chip_b_deferred_osc,
};

struct test_boot_state test_boot[6];

static bool boot_recorded;
static uint32_t expected_violations[ARRAY_SIZE(test_all_chips)];

uint8_t test_emul_reg(const struct test_chip *chip, uint16_t reg)
{
	uint8_t val = 0;

	zassert_ok(st25r3916_emul_reg_get(chip->emul, reg, &val));

	return val;
}

bool test_cmd_logged(const struct test_chip *chip, uint8_t cmd)
{
	uint8_t got;

	for (size_t back = 0; st25r3916_emul_cmd_get(chip->emul, back, &got) == 0; back++) {
		if (got == cmd) {
			return true;
		}
	}

	return false;
}

static void record_boot(const struct test_chip *chip, struct test_boot_state *b)
{
	const struct emul *emul = chip->emul;

	b->violations = st25r3916_emul_violations(emul);
	b->reason = st25r3916_emul_violation_reason(emul);
	b->frames = st25r3916_emul_frame_count(emul);
	b->identity = test_emul_reg(chip, ST25R3916_REG_IC_IDENTITY);
	b->operation_control = test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL);
	b->auxiliary_display = test_emul_reg(chip, ST25R3916_REG_AUXILIARY_DISPLAY);
	b->io_configuration_1 = test_emul_reg(chip, ST25R3916_REG_IO_CONFIGURATION_1);
	b->io_configuration_2 = test_emul_reg(chip, ST25R3916_REG_IO_CONFIGURATION_2);
	for (size_t i = 0; i < ARRAY_SIZE(b->masks); i++) {
		b->masks[i] = test_emul_reg(chip, ST25R3916_REG_MASK_MAIN_INTERRUPT + i);
	}
	b->regulator_display = test_emul_reg(chip, ST25R3916_REG_REGULATOR_DISPLAY);
	b->aws_time_6 = test_emul_reg(chip, ST25R3916_REG_AWS_TIME_6);
	b->power_on_test_write_done = st25r3916_emul_power_on_test_write_done(emul);
	b->adjust_regulators_seen = test_cmd_logged(chip, ST25R3916_CMD_ADJUST_REGULATORS);
	b->rc_calibration_seen = test_cmd_logged(chip, ST25R3916_CMD_TRIGGER_RC_CALIBRATION);
	b->cmd_running = st25r3916_emul_cmd_running(emul);
}

void *test_setup(void)
{
	if (!boot_recorded) {
		for (size_t i = 0; i < ARRAY_SIZE(test_all_chips); i++) {
			record_boot(test_all_chips[i], &test_boot[i]);
		}
		boot_recorded = true;
	}

	return NULL;
}

void test_before(void *fixture)
{
	ARG_UNUSED(fixture);

	memset(expected_violations, 0, sizeof(expected_violations));
	for (size_t i = 0; i < ARRAY_SIZE(test_all_chips); i++) {
		st25r3916_emul_reset(test_all_chips[i]->emul);
	}
}

void test_after(void *fixture)
{
	ARG_UNUSED(fixture);

	memset(expected_violations, 0, sizeof(expected_violations));
	for (size_t i = 0; i < ARRAY_SIZE(test_all_chips); i++) {
		st25r3916_emul_fail(test_all_chips[i]->emul, 0, 0, 0);
		st25r3916_emul_irq_pin_stuck(test_all_chips[i]->emul, false);
	}
}

void test_expect_violations(const struct test_chip *chip, uint32_t count)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_all_chips); i++) {
		if (test_all_chips[i] == chip) {
			expected_violations[i] = count;
			return;
		}
	}

	zassert_unreachable("%s is not in test_all_chips", chip->name);
}

void test_check_violations(void)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_all_chips); i++) {
		const struct emul *emul = test_all_chips[i]->emul;
		uint32_t got = st25r3916_emul_violations(emul);
		uint8_t last[16] = {0};
		int len = st25r3916_emul_frame_get(emul, 0, last, sizeof(last));

		zassert_equal(got, expected_violations[i],
			      "%s: %u violation(s), want %u, last: %s; last frame: %s",
			      test_all_chips[i]->name, got, expected_violations[i],
			      st25r3916_emul_violation_reason(emul),
			      len < 0 ? "none" : test_hex(last, MIN((size_t)len, sizeof(last))));
	}
}

const char *test_hex(const uint8_t *buf, size_t len)
{
	/* 24 bytes, then "..." */
	static char out[4][24 * 3 + 8];
	static unsigned int next;
	char *s = out[next++ % ARRAY_SIZE(out)];
	size_t pos = 0;

	s[0] = '\0';
	for (size_t i = 0; i < len && i < 24; i++) {
		pos += snprintf(&s[pos], sizeof(out[0]) - pos, "%02x ", buf[i]);
	}
	if (len > 24) {
		snprintf(&s[pos], sizeof(out[0]) - pos, "...");
	} else if (pos > 0) {
		s[pos - 1] = '\0';
	} else {
		snprintf(s, sizeof(out[0]), "(empty)");
	}

	return s;
}

void test_expect_frame(const struct test_chip *chip, size_t back, const uint8_t *expect, size_t len,
		       size_t frame_len)
{
	static uint8_t got[ST25R3916_EMUL_FRAME_LOG_BYTES];
	int n = st25r3916_emul_frame_get(chip->emul, back, got, sizeof(got));

	zassert_true(n >= 0, "%s: no frame %zu back (%u frames sent)", chip->name, back,
		     st25r3916_emul_frame_count(chip->emul));
	zassert_equal((size_t)n, frame_len,
		      "%s: frame %zu back is %d bytes, want %zu: got %s, want %s", chip->name, back,
		      n, frame_len, test_hex(got, MIN((size_t)n, sizeof(got))),
		      test_hex(expect, len));
	zassert_mem_equal(got, expect, len, "%s: frame %zu back: got %s, want %s", chip->name, back,
			  test_hex(got, MIN((size_t)n, sizeof(got))), test_hex(expect, len));
}

void test_expect_frames(const struct test_chip *chip, uint32_t count)
{
	uint8_t last[16] = {0};
	uint32_t sent = st25r3916_emul_frame_count(chip->emul);
	int len = st25r3916_emul_frame_get(chip->emul, 0, last, sizeof(last));

	zassert_equal(sent, count, "%s: %u frame(s) sent, want %u; last frame: %s", chip->name,
		      sent, count,
		      len < 0 ? "none" : test_hex(last, MIN((size_t)len, sizeof(last))));
}

void test_enable_oscillator(const struct test_chip *chip)
{
	st25r3916_emul_make_ready(chip->emul);
}

bool test_chip_is_b(const struct test_chip *chip)
{
	return chip->ic_type == ST25R3916_IC_TYPE_ST25R3916B;
}

uint32_t test_all_irqs(const struct test_chip *chip)
{
	/* RFU: bit 0 of 16h, bit 2 of 19h, and bit 0 of 18h on the ST25R3916B only. */
	uint32_t rfu = ST25R3916_IRQ_MAIN(BIT(0)) | ST25R3916_IRQ_PT(BIT(2));

	if (test_chip_is_b(chip)) {
		rfu |= ST25R3916_IRQ_ERROR_WUP(BIT(0));
	}

	return ~rfu;
}

void test_expect_enabled_irqs(const struct test_chip *chip, uint32_t enabled)
{
	uint32_t masked = test_all_irqs(chip) & ~enabled;

	for (unsigned int i = 0; i < 4; i++) {
		uint8_t want = (masked >> (8 * i)) & 0xFF;
		uint8_t got = test_emul_reg(chip, ST25R3916_REG_MASK_MAIN_INTERRUPT + i);

		zassert_equal(got, want, "%s: mask register %02xh is %02x, want %02x", chip->name,
			      ST25R3916_REG_MASK_MAIN_INTERRUPT + i, got, want);
	}
}

uint8_t test_io_configuration_2(const struct test_chip *chip)
{
	return (chip->supply_3v3 ? ST25R3916_BIT_SUP3V : 0) |
	       (chip->strong_io_drive ? ST25R3916_BIT_IO_DRV_LVL : 0);
}

void test_expect_io_configuration(const struct test_chip *chip, uint8_t io1, uint8_t io2)
{
	zassert_equal(io1 & TEST_IO_CONFIGURATION_1_CLOCK_BITS, TEST_IO_CONFIGURATION_1_CLOCKS_OFF,
		      "%s: IO configuration 1 %02x, want MCU_CLK and LF clock off", chip->name,
		      io1);
	zassert_equal(io2 & TEST_IO_CONFIGURATION_2_DT_BITS, test_io_configuration_2(chip),
		      "%s: IO configuration 2 %02x, want sup3V and io_drv_lvl as %02x", chip->name,
		      io2, test_io_configuration_2(chip));
}

static void expect_osc(const struct test_chip *chip, bool stable)
{
	uint8_t aux = test_emul_reg(chip, ST25R3916_REG_AUXILIARY_DISPLAY);

	zassert_equal((aux & ST25R3916_BIT_OSC_OK) != 0, stable, "%s: auxiliary display %02x",
		      chip->name, aux);
}

/* Power-down mode is Operation control all 0 (DS12484 4.2, Table 21; DS13541 4.2, Table 22). */
void test_expect_power_down(const struct test_chip *chip)
{
	uint8_t op = test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL);

	zassert_equal(op, 0x00, "%s: operation control %02x, want 00 (Power-down)", chip->name, op);
	expect_osc(chip, false);
	test_expect_enabled_irqs(chip, 0);
	zassert_false(st25r3916_emul_cmd_running(chip->emul), "%s: a command runs", chip->name);
}

void test_expect_turned_on(const struct test_chip *chip)
{
	uint8_t io1 = test_emul_reg(chip, ST25R3916_REG_IO_CONFIGURATION_1);
	uint8_t io2 = test_emul_reg(chip, ST25R3916_REG_IO_CONFIGURATION_2);

	/* Contract of st25r3916_pm_action(), TURN_ON: Power-down, interrupts masked and cleared. */
	test_expect_power_down(chip);
	test_expect_io_configuration(chip, io1, io2);
	for (unsigned int i = 0; i < 4; i++) {
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT + i), 0,
			      "%s: interrupt register %02xh not cleared", chip->name,
			      ST25R3916_REG_MAIN_INTERRUPT + i);
	}
	zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0, "%s: IRQ pin high", chip->name);

	if (!test_chip_is_b(chip)) {
		uint8_t val = 0;

		/* DS12484 section 4.1. */
		zassert_true(st25r3916_emul_power_on_test_write_done(chip->emul),
			     "%s: no power-on test write since power-up or Set default",
			     chip->name);
		zassert_ok(st25r3916_emul_test_reg_get(chip->emul, ST25R3916_TEST_POWER_ON_ADDR,
						       &val));
		zassert_equal(val, ST25R3916_TEST_POWER_ON_VALUE);
	}
}

void test_expect_ready_mode(const struct test_chip *chip)
{
	uint8_t op = test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL);

	/*
	 * Ready mode is en set with rx_en, tx_en and wu clear (DS12484 section
	 * 4.2, Table 21; DS13541 section 4.2, Table 22): the contract's RESUME
	 * goes to Ready mode.
	 */
	zassert_equal(op, ST25R3916_BIT_EN, "%s: operation control %02x, want 80 (Ready)",
		      chip->name, op);
	expect_osc(chip, true);
}

void test_expect_ready(const struct test_chip *chip, uint8_t regulator_display, uint8_t rc_readout)
{
	uint8_t reg = test_emul_reg(chip, ST25R3916_REG_REGULATOR_DISPLAY);

	test_expect_ready_mode(chip);
	test_expect_enabled_irqs(chip, TEST_READY_IRQS);
	zassert_false(st25r3916_emul_cmd_running(chip->emul), "%s: a command runs", chip->name);
	zassert_equal(reg, regulator_display, "%s: regulator display %02x, want %02x", chip->name,
		      reg, regulator_display);
	if (test_chip_is_b(chip)) {
		uint8_t aws6 = test_emul_reg(chip, ST25R3916_REG_AWS_TIME_6);

		zassert_equal(FIELD_GET(ST25R3916_FIELD_RC_CAL_RO, aws6), rc_readout,
			      "%s: AWS time 6 %02x, want readout %u", chip->name, aws6, rc_readout);
	}
}

int64_t test_timeout_ms(k_timeout_t timeout)
{
	return (int64_t)k_ticks_to_ms_ceil64(timeout.ticks);
}

int64_t test_tick_ms(void)
{
	return (int64_t)k_ticks_to_ms_ceil64(1);
}

void test_sleep_past(k_timeout_t delay)
{
	k_sleep(K_TICKS(delay.ticks + 1));
}
