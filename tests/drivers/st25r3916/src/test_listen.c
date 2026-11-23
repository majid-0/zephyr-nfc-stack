/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.14 (Table 7, B Table 8), 4.4.6,
 *          Tables 21 to 27 (B 22 to 28), 32 (B 33), 36 (B 37), 65, 69, 71, 80;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.4, 6.6 to 6.9, Table 20
 */

/*
 * The listen side of the chip layer (the chip header, "Listen") against the
 * emulator's passive target and its reader model, on both chips.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "st25r3916_emul_listen.h"
#include "test_common.h"

#define WAIT K_MSEC(100)

/* The listen interrupts: field, activation, frames, damage, end of transmission. */
#define LISTEN_IRQS                                                                                \
	(ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_EON | ST25R3916_BIT_I_EOF) |                      \
	 ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_A | ST25R3916_BIT_I_WU_A_STAR) | ST25R3916_IRQ_RXE |  \
	 ST25R3916_IRQ_TXE | ST25R3916_IRQ_CRC | ST25R3916_IRQ_PAR | ST25R3916_IRQ_ERR1)

/* SENS_RES 44h 00h (double size), SEL_RES 00h: a Type 2 tag. Digital 2.3 Req 6.8.2.3. */
static const struct st25r3916_listen_a id7 = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
};

/* SENS_RES 04h 00h (single size), SEL_RES 20h: ISO-DEP. Digital 2.3 Tables 10, 20. */
static const struct st25r3916_listen_a id4 = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0xA1, 0xB2, 0xC3},
};

static const uint8_t cmd[2] = {0x30, 0x04};
static const uint8_t reply[4] = {0xDE, 0xAD, 0xBE, 0xEF};

static void power_up(const struct test_chip *chip)
{
	st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
	st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
	st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON), "%s", chip->name);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s", chip->name);
}

static void listening(const struct test_chip *chip, const struct st25r3916_listen_a *id)
{
	power_up(chip);
	zassert_ok(st25r3916_listen_setup_a(chip->dev), "%s", chip->name);
	zassert_ok(st25r3916_listen_start_a(chip->dev, id), "%s", chip->name);
}

static uint32_t wait_events(const struct test_chip *chip)
{
	uint32_t ev = 0U;
	int ret = st25r3916_listen_wait(chip->dev, WAIT, &ev);

	zassert_ok(ret, "%s: wait %d", chip->name, ret);
	return ev;
}

static void selected(const struct test_chip *chip, const struct st25r3916_listen_a *id)
{
	uint8_t sel_res = 0xFF;
	uint8_t nfcid1[10];
	uint8_t len = 0U;

	listening(chip, id);
	st25r3916_emul_reader_field(chip->emul, true);
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON, "%s", chip->name);
	zassert_ok(st25r3916_emul_reader_activate(chip->emul, false, &sel_res, nfcid1, &len), "%s",
		   chip->name);
	zassert_equal(sel_res, id->sel_res, "%s: SEL_RES %02x", chip->name, sel_res);
	zassert_equal(len, id->nfcid1_len);
	zassert_mem_equal(nfcid1, id->nfcid1, len);
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE, "%s", chip->name);
	zassert_equal(st25r3916_emul_pta_state(chip->emul), ST25R3916_EMUL_PTA_ACTIVE);
}

TEST_BUS(st25r3916_listen, test_setup_writes_passive_target_mode)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t ptm = test_emul_reg(chip, ST25R3916_REG_PASSIVE_TARGET_MODULATION);

		power_up(chip);
		zassert_ok(st25r3916_listen_setup_a(chip->dev));
		/* targ, om 0001b (Table 24); fc/128 both ways; ISO14443A settings 0 (Table 27). */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_MODE_DEFINITION), 0x88);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_BIT_RATE_DEFINITION), 0x00);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS),
			      0x00);
		/* fdel 2, AP2P and automatic SENSF_RES off, NFC-A anticollision on (Table 32). */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION),
			      0x2C);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL),
			      ST25R3916_BIT_EN);
		/* The modulation register keeps its value (Table 80). */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_PASSIVE_TARGET_MODULATION), ptm);
		test_expect_enabled_irqs(chip, LISTEN_IRQS);
		/* A passive target makes no field of its own. */
		zassert_false(st25r3916_emul_field_is_on(chip->emul));
	}
}

TEST_BUS(st25r3916_listen, test_start_loads_the_identity)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t pt[ST25R3916_PT_MEMORY_SIZE];

		listening(chip, &id7);
		st25r3916_emul_pt_memory_get(chip->emul, pt);
		zassert_mem_equal(pt, id7.nfcid1, 7U);
		zassert_equal(pt[10], 0x44);
		zassert_equal(pt[11], 0x00);
		/* SELR_L1 with the cascade bit, SELR_L2 the SEL_RES (Digital 2.3 Table 20). */
		zassert_equal(pt[12], 0x04);
		zassert_equal(pt[13], 0x00);
		zassert_equal(FIELD_GET(ST25R3916_FIELD_NFC_ID,
					test_emul_reg(chip, ST25R3916_REG_AUXILIARY_DEFINITION)),
			      1U);
		/*
		 * en, rx_en and the field detector, no tx_en: target communication runs with
		 * en and rx_en (section 4.2.14), and with tx_en a passive target drives a field
		 * of its own (Table 24 note 2).
		 */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL),
			      ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN | 0x03);

		zassert_ok(st25r3916_listen_start_a(chip->dev, &id4));
		st25r3916_emul_pt_memory_get(chip->emul, pt);
		zassert_mem_equal(pt, id4.nfcid1, 4U);
		zassert_equal(pt[12], 0x20);
		zassert_equal(FIELD_GET(ST25R3916_FIELD_NFC_ID,
					test_emul_reg(chip, ST25R3916_REG_AUXILIARY_DEFINITION)),
			      0U);
	}
}

TEST_BUS(st25r3916_listen, test_start_arguments)
{
	struct st25r3916_listen_a bad = id7;

	power_up(&test_chip_b);
	zassert_ok(st25r3916_listen_setup_a(test_chip_b.dev));
	zassert_equal(st25r3916_listen_start_a(test_chip_b.dev, NULL), -EINVAL);
	bad.nfcid1_len = 10U;
	zassert_equal(st25r3916_listen_start_a(test_chip_b.dev, &bad), -EINVAL);
}

TEST_BUS(st25r3916_listen, test_selection_frame_answer_and_sleep)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_emul_reader_frame f;
		uint8_t rx[16];
		size_t len = 0U;
		uint8_t last = 0xFF;
		bool present = false;

		selected(chip, &id7);
		zassert_ok(st25r3916_listen_field(chip->dev, &present));
		zassert_true(present);

		zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd, 16U,
						      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME, "%s", chip->name);
		zassert_ok(st25r3916_listen_read(chip->dev, rx, sizeof(rx), &len, &last));
		/* The frame as received: data and CRC_A. */
		zassert_equal(len, 4U);
		zassert_equal(last, 0U);
		zassert_mem_equal(rx, cmd, 2U);

		zassert_ok(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true));
		zassert_equal(st25r3916_emul_reader_frame_count(chip->emul), 1U);
		zassert_ok(st25r3916_emul_reader_frame_get(chip->emul, 0U, &f));
		zassert_true(f.crc);
		zassert_equal(f.bits, 32U);
		zassert_mem_equal(f.data, reply, sizeof(reply));
		/* The receiver is armed again after the answer. */
		zassert_true(st25r3916_emul_reader_rx_ready(chip->emul));

		zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_SLEEP));
		zassert_equal(st25r3916_emul_pta_state(chip->emul), ST25R3916_EMUL_PTA_HALT);
		/* SENS_REQ does not wake it; ALL_REQ does, and selection ends in ACTIVE*. */
		zassert_equal(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL),
			      -EIO);
		zassert_ok(st25r3916_emul_reader_activate(chip->emul, true, NULL, NULL, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE_STAR, "%s", chip->name);
		zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_SENSE));
		zassert_equal(st25r3916_emul_pta_state(chip->emul), ST25R3916_EMUL_PTA_IDLE);
	}
}

TEST_BUS(st25r3916_listen, test_single_size_identity)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		selected(test_chips[i], &id4);
	}
}

TEST_BUS(st25r3916_listen, test_short_answer_without_crc)
{
	static const uint8_t ack = 0x0A;
	struct st25r3916_emul_reader_frame f;
	const struct test_chip *chip = &test_chip_b;

	selected(chip, &id7);
	zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd, 16U, ST25R3916_EMUL_READER_CRC, NULL,
					      0U, NULL));
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME);
	zassert_ok(st25r3916_listen_send(chip->dev, &ack, 1U, 4U, false));
	zassert_ok(st25r3916_emul_reader_frame_get(chip->emul, 0U, &f));
	zassert_false(f.crc);
	zassert_equal(f.bits, 4U);
	zassert_equal(f.data[0] & 0x0F, 0x0A);
	zassert_equal(st25r3916_listen_send(chip->dev, &ack, 1U, 4U, true), -EINVAL);
}

TEST_BUS(st25r3916_listen, test_damaged_frame_and_rearm)
{
	const struct test_chip *chip = &test_chip_a;

	selected(chip, &id7);
	zassert_ok(st25r3916_emul_reader_send(
		chip->emul, cmd, 16U, ST25R3916_EMUL_READER_CRC | ST25R3916_EMUL_READER_BAD_CRC,
		NULL, 0U, NULL));
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME | ST25R3916_LISTEN_DAMAGED);
	/* Until the receiver is armed again the next frame is lost. */
	zassert_equal(st25r3916_emul_reader_send(chip->emul, cmd, 16U, ST25R3916_EMUL_READER_CRC,
						 NULL, 0U, NULL),
		      -EBUSY);
	zassert_equal(st25r3916_emul_reader_lost(chip->emul), 1U);
	zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_RX_AGAIN));
	zassert_ok(st25r3916_emul_reader_send(
		chip->emul, cmd, 16U, ST25R3916_EMUL_READER_CRC | ST25R3916_EMUL_READER_BAD_PARITY,
		NULL, 0U, NULL));
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME | ST25R3916_LISTEN_DAMAGED);
}

TEST_BUS(st25r3916_listen, test_frame_longer_than_the_buffer)
{
	static const uint8_t big[20] = {0};
	const struct test_chip *chip = &test_chip_b;
	uint8_t rx[8];
	size_t len;
	uint8_t last;

	selected(chip, &id7);
	zassert_ok(st25r3916_emul_reader_send(chip->emul, big, 8U * sizeof(big),
					      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME);
	zassert_equal(st25r3916_listen_read(chip->dev, rx, sizeof(rx), &len, &last), -EMSGSIZE);
}

TEST_BUS(st25r3916_listen, test_field_off_and_on_again)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		bool present = true;

		selected(chip, &id7);
		st25r3916_emul_reader_field(chip->emul, false);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_OFF);
		zassert_equal(st25r3916_emul_pta_state(chip->emul), ST25R3916_EMUL_PTA_POWER_OFF);
		zassert_ok(st25r3916_listen_field(chip->dev, &present));
		zassert_false(present);
		zassert_equal(st25r3916_emul_reader_send(chip->emul, cmd, 16U, 0U, NULL, 0U, NULL),
			      -ENODEV);
		st25r3916_emul_reader_field(chip->emul, true);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON);
		zassert_ok(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE);
	}
}

TEST_BUS(st25r3916_listen, test_stop_and_nothing_heard)
{
	const struct test_chip *chip = &test_chip_a;
	uint32_t ev;

	listening(chip, &id7);
	st25r3916_emul_reader_field(chip->emul, true);
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON);
	zassert_ok(st25r3916_listen_off(chip->dev));
	zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	zassert_equal(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL), -EIO);
	zassert_equal(st25r3916_listen_wait(chip->dev, K_MSEC(5), &ev), -EAGAIN);
}

TEST_BUS(st25r3916_listen, test_abort_ends_the_wait)
{
	const struct test_chip *chip = &test_chip_b;
	static int token;
	uint32_t ev;

	listening(chip, &id7);
	zassert_ok(st25r3916_take(chip->dev, &token));
	st25r3916_abort(chip->dev, &token);
	zassert_equal(st25r3916_listen_wait(chip->dev, K_MSEC(50), &ev), -ECANCELED);
	st25r3916_give(chip->dev, &token);
}

TEST_BUS(st25r3916_listen, test_emulator_counts_target_violations)
{
	const struct test_chip *chip = &test_chip_a;

	listening(chip, &id7);
	/* Table 80: the modulation register is set before passive target mode. */
	test_expect_violations(chip, 2U);
	zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_PASSIVE_TARGET_MODULATION, 0x11));
	/* An answer with nothing received is no frame of a passive target. */
	zassert_ok(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true));
}

TEST_BUS(st25r3916_listen, test_emulator_tx_en_in_target_mode_jams_the_reader)
{
	const struct test_chip *chip = &test_chip_b;
	uint8_t op = ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN | ST25R3916_BIT_TX_EN | 0x03;

	listening(chip, &id7);
	st25r3916_emul_reader_field(chip->emul, true);
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON);
	/* Table 24 note 2: with tx_en the chip drives its own field; nothing is heard. */
	test_expect_violations(chip, 1U);
	zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_OPERATION_CONTROL, op));
	zassert_equal(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL), -EIO);
	/* Back to en and rx_en: the field is heard again and selection works. */
	zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_OPERATION_CONTROL,
				       op & ~ST25R3916_BIT_TX_EN));
	zassert_ok(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL));
}

ZTEST_SUITE(st25r3916_listen, NULL, test_setup, test_before, test_after, NULL);
