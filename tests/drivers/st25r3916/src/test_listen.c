/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.14 (Table 7, B Table 8), 4.4.6,
 *          Tables 21 to 27 (B 22 to 28), 32 (B 33), 36 (B 37), 64, 65, 69, 71, 80; DS13541 4.2.13;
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

/*
 * A short answer (the 4-bit ACK of a Type 2 tag) goes out: ntx 0 and nbtx 4
 * (DS13541 Tables 70, 71), the nibble in the FIFO, Transmit without CRC
 * (Table 71 note 2); the reader gets 4 bits, 0Ah, no CRC. Not with a CRC.
 */
TEST_BUS(st25r3916_listen, test_short_answer_sent_in_listen)
{
	static const uint8_t ack = 0x0A;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_emul_reader_frame f;
		uint32_t before;

		selected(chip, &id7);
		zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd, 16U,
						      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME);
		before = st25r3916_emul_reader_frame_count(chip->emul);
		zassert_equal(st25r3916_listen_send(chip->dev, &ack, 1U, 4U, true), -EINVAL);
		zassert_ok(st25r3916_listen_send(chip->dev, &ack, 1U, 4U, false), "%s", chip->name);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1),
			      0x00);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2),
			      0x04);
		zassert_equal(st25r3916_emul_reader_frame_count(chip->emul), before + 1U);
		zassert_ok(st25r3916_emul_reader_frame_get(chip->emul, before, &f));
		zassert_equal(f.bits, 4U, "%s: %u bits", chip->name, (unsigned int)f.bits);
		zassert_false(f.crc);
		zassert_equal(f.data[0] & 0x0FU, ack);
		/* The receiver is armed again: the next WRITE is heard. */
		zassert_true(st25r3916_emul_reader_rx_ready(chip->emul));
	}
}

/*
 * Selected, the passive target is in host mode: d_106_ac_a set (DS13541
 * Table 33), every frame the host's. Go to sense, Go to sleep and the loss of
 * the field each switch the automatic anticollision on again, so the card is
 * selected again by the next poll; so does a start again.
 */
TEST_BUS(st25r3916_listen, test_host_mode_while_selected)
{
	const uint8_t ptdef = ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		selected(chip, &id7);
		zassert_true((test_emul_reg(chip, ptdef) & ST25R3916_BIT_D_106_AC_A) != 0U, "%s",
			     chip->name);
		zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_RX_AGAIN));
		zassert_true((test_emul_reg(chip, ptdef) & ST25R3916_BIT_D_106_AC_A) != 0U);

		zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_SENSE));
		zassert_equal(test_emul_reg(chip, ptdef) & ST25R3916_BIT_D_106_AC_A, 0U);
		zassert_ok(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE);
		zassert_true((test_emul_reg(chip, ptdef) & ST25R3916_BIT_D_106_AC_A) != 0U);

		zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_SLEEP));
		zassert_equal(test_emul_reg(chip, ptdef) & ST25R3916_BIT_D_106_AC_A, 0U);
		zassert_ok(st25r3916_emul_reader_activate(chip->emul, true, NULL, NULL, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE_STAR);

		st25r3916_emul_reader_field(chip->emul, false);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_OFF);
		zassert_equal(test_emul_reg(chip, ptdef) & ST25R3916_BIT_D_106_AC_A, 0U);
		st25r3916_emul_reader_field(chip->emul, true);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON);
		zassert_ok(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE);

		/* A stop and a start again, set-up included, arm it and sense. */
		zassert_ok(st25r3916_listen_off(chip->dev));
		zassert_ok(st25r3916_listen_setup_a(chip->dev));
		zassert_ok(st25r3916_listen_start_a(chip->dev, &id7));
		zassert_equal(test_emul_reg(chip, ptdef) & ST25R3916_BIT_D_106_AC_A, 0U);
		zassert_equal(st25r3916_emul_pta_state(chip->emul), ST25R3916_EMUL_PTA_IDLE);
		/* The detector switched on with the field present: I_eon (the emulator's model). */
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON);
		zassert_ok(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE);
	}
}

/* The emulator takes a partial last byte in passive target mode, but not no_tx_par there. */
TEST_BUS(st25r3916_listen, test_emulator_refuses_no_tx_par_in_target_mode)
{
	static const uint8_t ack = 0x0A;
	const uint8_t ntx[2] = {0x00, 0x04};
	const struct test_chip *chip = &test_chip_b;

	selected(chip, &id7);
	zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd, 16U, ST25R3916_EMUL_READER_CRC, NULL,
					      0U, NULL));
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME);
	test_expect_violations(chip, 1U);
	zassert_ok(st25r3916_reg_write(chip->dev, ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS,
				       ST25R3916_BIT_NO_TX_PAR));
	zassert_ok(st25r3916_cmd(chip->dev, ST25R3916_CMD_CLEAR_FIFO));
	zassert_ok(st25r3916_reg_write_burst(chip->dev, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1,
					     ntx, sizeof(ntx)));
	zassert_ok(st25r3916_fifo_load(chip->dev, &ack, 1U));
	zassert_ok(st25r3916_cmd(chip->dev, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC));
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

/*
 * Damage read in the same status read as another event, before the end of its
 * frame (DS13541 section 4.2.13: an error interrupt is sent during reception;
 * Table 64): the other event is returned first, and the damage still marks the
 * frame that ends next (finding 2).
 */
TEST_BUS(st25r3916_listen, test_damage_read_with_another_event_marks_the_next_frame)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		selected(chip, &id7);
		st25r3916_emul_irq_raise(chip->emul, ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_EON) |
							     ST25R3916_IRQ_CRC);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON, "%s", chip->name);
		zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd, 16U,
						      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL),
			   "%s", chip->name);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME | ST25R3916_LISTEN_DAMAGED,
			      "%s", chip->name);

		/* Reported once: the frame after it is clean. */
		zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_RX_AGAIN));
		zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd, 16U,
						      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL),
			   "%s", chip->name);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME, "%s", chip->name);
	}
}

/*
 * Damage read alone, then an event in a later read: the damage came before
 * that event, so it is no part of the frame after it (finding 2: only damage
 * read together with an event is carried past it).
 */
TEST_BUS(st25r3916_listen, test_damage_before_an_event_does_not_mark_a_later_frame)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t ev = 0U;

		listening(chip, &id7);
		st25r3916_emul_reader_field(chip->emul, true);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON, "%s", chip->name);
		st25r3916_emul_irq_raise(chip->emul, ST25R3916_IRQ_CRC);
		zassert_equal(st25r3916_listen_wait(chip->dev, K_MSEC(10), &ev), -EAGAIN, "%s",
			      chip->name);
		zassert_ok(st25r3916_emul_reader_activate(chip->emul, false, NULL, NULL, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE, "%s", chip->name);
		zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd, 16U,
						      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL),
			   "%s", chip->name);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME, "%s", chip->name);
	}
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

/* A frame for the host, taken from the FIFO. */
static void frame_in(const struct test_chip *chip, const uint8_t *data, size_t bits)
{
	uint8_t rx[16];
	size_t len = 0U;
	uint8_t last = 0U;

	zassert_ok(st25r3916_emul_reader_send(chip->emul, data, bits, ST25R3916_EMUL_READER_CRC,
					      NULL, 0U, NULL),
		   "%s", chip->name);
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME, "%s", chip->name);
	zassert_ok(st25r3916_listen_read(chip->dev, rx, sizeof(rx), &len, &last));
}

/*
 * An answer later than CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US after its
 * frame is not sent: -ETIMEDOUT, and the receiver is armed again so that the
 * reader's retry is heard and answered.
 */
TEST_BUS(st25r3916_listen, test_late_answer_not_sent)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t before;

		selected(chip, &id7);
		frame_in(chip, cmd, 16U);
		before = st25r3916_emul_reader_frame_count(chip->emul);
		k_busy_wait(CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US + 1000U);
		zassert_equal(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true),
			      -ETIMEDOUT, "%s", chip->name);
		zassert_equal(st25r3916_emul_reader_frame_count(chip->emul), before);
		zassert_true(st25r3916_emul_reader_rx_ready(chip->emul), "%s", chip->name);

		frame_in(chip, cmd, 16U);
		zassert_ok(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true));
		zassert_equal(st25r3916_emul_reader_frame_count(chip->emul), before + 1U);
	}
}

/*
 * A newer frame came before the answer went: the answer is for a stale
 * frame and is not sent, and Clear FIFO does not wipe the newer frame, which
 * the next wait delivers.
 */
TEST_BUS(st25r3916_listen, test_answer_dropped_for_a_newer_frame)
{
	static const uint8_t cmd2[2] = {0x30, 0x08};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t rx[16];
		size_t len = 0U;
		uint8_t last = 0U;
		uint32_t before;

		selected(chip, &id7);
		frame_in(chip, cmd, 16U);
		zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_RX_AGAIN));
		zassert_ok(st25r3916_emul_reader_send(chip->emul, cmd2, 16U,
						      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
		before = st25r3916_emul_reader_frame_count(chip->emul);
		zassert_equal(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true),
			      -ETIMEDOUT, "%s", chip->name);
		zassert_equal(st25r3916_emul_reader_frame_count(chip->emul), before);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME, "%s", chip->name);
		zassert_ok(st25r3916_listen_read(chip->dev, rx, sizeof(rx), &len, &last));
		zassert_equal(len, 4U);
		zassert_mem_equal(rx, cmd2, sizeof(cmd2));
	}
}

/*
 * The field went after the frame and before the answer: nothing is sent,
 * -ETIMEDOUT, and the next wait reports the field off with the automaton
 * armed again (d_106_ac_a clear) for the next field.
 */
TEST_BUS(st25r3916_listen, test_answer_dropped_when_the_field_went)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		selected(chip, &id7);
		frame_in(chip, cmd, 16U);
		st25r3916_emul_reader_field(chip->emul, false);
		zassert_equal(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true),
			      -ETIMEDOUT, "%s", chip->name);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_OFF, "%s", chip->name);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION) &
				      ST25R3916_BIT_D_106_AC_A,
			      0U);
	}
}

static struct {
	struct k_work_delayable work;
	const struct emul *emul;
} field_drop;

static void field_drop_run(struct k_work *work)
{
	ARG_UNUSED(work);
	st25r3916_emul_reader_field(field_drop.emul, false);
}

/*
 * The field goes while the answer is on air, so no I_txe comes: field loss
 * (efd_o low, I_eof), not a chip fault. -ETIMEDOUT, the transmission is
 * stopped, and the next wait reports the field off with sensing armed again.
 * Without the field loss a lost I_txe stays -EIO.
 */
TEST_BUS(st25r3916_listen, test_lost_end_of_transmission_with_the_field_gone)
{
	const struct test_chip *chip = &test_chip_b;
	uint8_t last_cmd = 0U;

	k_work_init_delayable(&field_drop.work, field_drop_run);
	field_drop.emul = chip->emul;

	selected(chip, &id7);
	frame_in(chip, cmd, 16U);
	st25r3916_emul_rf_faults(chip->emul, ST25R3916_EMUL_RF_NO_TXE);
	zassert_equal(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true), -EIO);

	zassert_ok(st25r3916_listen_go(chip->dev, ST25R3916_LISTEN_RX_AGAIN));
	frame_in(chip, cmd, 16U);
	(void)k_work_schedule(&field_drop.work, K_MSEC(2));
	zassert_equal(st25r3916_listen_send(chip->dev, reply, sizeof(reply), 0U, true), -ETIMEDOUT);
	zassert_ok(st25r3916_emul_cmd_get(chip->emul, 0U, &last_cmd));
	zassert_equal(last_cmd, ST25R3916_CMD_STOP_ALL_ACTIVITIES, "last command %02x", last_cmd);
	zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_OFF);
	zassert_equal(test_emul_reg(chip, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION) &
			      ST25R3916_BIT_D_106_AC_A,
		      0U);
	zassert_ok(st25r3916_emul_cmd_get(chip->emul, 0U, &last_cmd));
	zassert_equal(last_cmd, ST25R3916_CMD_GO_TO_SENSE, "last command %02x", last_cmd);
	st25r3916_emul_rf_faults(chip->emul, 0U);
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

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F

/* NFC-F. */

/* The NFC-F listen interrupts: field, I_wu_f, I_sl_wl, frames, damage, end of transmission. */
#define LISTEN_IRQS_F                                                                              \
	(ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_EON | ST25R3916_BIT_I_EOF) |                      \
	 ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_F | ST25R3916_BIT_I_SL_WL) | ST25R3916_IRQ_RXE |      \
	 ST25R3916_IRQ_TXE | ST25R3916_IRQ_CRC | ST25R3916_IRQ_PAR | ST25R3916_IRQ_ERR1)

/* System Code 12FCh (NDEF), an NFCID2 of the Type 3 Tag Platform (Digital 2.3 Table 46). */
static const struct st25r3916_listen_f idf = {
	.system_code = {0x12, 0xFC},
	.nfcid2 = {0x02, 0xFE, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
	.pad = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
};

/* SENSF_REQ: LEN 06h, 00h, SC, RC, TSN 00h. Digital 2.3 Table 42. */
static void sensf_req(uint8_t req[6], uint8_t sc1, uint8_t sc2, uint8_t rc)
{
	req[0] = 0x06;
	req[1] = 0x00;
	req[2] = sc1;
	req[3] = sc2;
	req[4] = rc;
	req[5] = 0x00;
}

static void listening_f(const struct test_chip *chip, bool rate_424)
{
	power_up(chip);
	zassert_ok(st25r3916_listen_setup_f(chip->dev, rate_424), "%s", chip->name);
	zassert_ok(st25r3916_listen_start_f(chip->dev, &idf), "%s", chip->name);
}

TEST_BUS(st25r3916_listen, test_setup_f_writes_felica_passive_target_mode)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		power_up(chip);
		zassert_ok(st25r3916_listen_setup_f(chip->dev, false));
		/* targ, om 0100b FeliCa passive target (Table 24); fc/64 both ways (Table 26). */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_MODE_DEFINITION), 0xA0);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_BIT_RATE_DEFINITION), 0x11);
		/* AP2P and the NFC-A anticollision off, the automatic SENSF_RES on (Table 32). */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION),
			      0x09);
		test_expect_enabled_irqs(chip, LISTEN_IRQS_F);
		zassert_ok(st25r3916_listen_setup_f(chip->dev, true));
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_BIT_RATE_DEFINITION), 0x22);
	}
}

TEST_BUS(st25r3916_listen, test_start_f_loads_the_identity)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t pt[ST25R3916_PT_MEMORY_SIZE];

		listening_f(chip, false);
		st25r3916_emul_pt_memory_get(chip->emul, pt);
		/* NFCF_SC at 15; the SENSF_RES format at 17: 01h, NFCID2, PAD, RD (Table 7, 8). */
		zassert_mem_equal(&pt[15], idf.system_code, 2U);
		zassert_equal(pt[17], 0x01);
		zassert_mem_equal(&pt[18], idf.nfcid2, 8U);
		zassert_mem_equal(&pt[26], idf.pad, 8U);
		zassert_mem_equal(&pt[34], idf.system_code, 2U);
		/* Time slot numbers loaded, not all zero (Table 7 note 3). */
		zassert_equal(pt[36], 0x10);
		/* CRC_F is the host's: no_crc_rx (Table 36). */
		zassert_true((test_emul_reg(chip, ST25R3916_REG_AUXILIARY_DEFINITION) &
			      ST25R3916_BIT_NO_CRC_RX) != 0U);
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL),
			      ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN | 0x03);
	}
}

TEST_BUS(st25r3916_listen, test_f_sensf_res_frame_and_answer)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		static const uint8_t cmd_f[4] = {0x04, 0x06, 0xAA, 0xBB};
		static const uint8_t reply_f[3] = {0x03, 0x07, 0xCC};
		struct st25r3916_emul_reader_frame fr;
		uint8_t req[6];
		uint8_t resp[24];
		uint8_t rx[16];
		size_t n = 0U;
		uint8_t last = 0xFF;
		uint16_t crc;

		listening_f(chip, false);
		st25r3916_emul_reader_field(chip->emul, true);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FIELD_ON);

		/* Another System Code: no answer (Table 7 note 1). */
		sensf_req(req, 0x88, 0xB4, 0x00);
		zassert_ok(st25r3916_emul_reader_send_f(
			chip->emul, req, 6U, ST25R3916_EMUL_READER_CRC, resp, sizeof(resp), &n));
		zassert_equal(n, 0U);
		/* FFFFh with RC 01h: SENSF_RES with RD, LEN 14h (Digital 2.3 Table 45). */
		sensf_req(req, 0xFF, 0xFF, 0x01);
		zassert_ok(st25r3916_emul_reader_send_f(
			chip->emul, req, 6U, ST25R3916_EMUL_READER_CRC, resp, sizeof(resp), &n));
		zassert_equal(n, 20U);
		zassert_equal(resp[0], 0x14);
		zassert_equal(resp[1], 0x01);
		zassert_mem_equal(&resp[2], idf.nfcid2, 8U);
		zassert_mem_equal(&resp[10], idf.pad, 8U);
		zassert_mem_equal(&resp[18], idf.system_code, 2U);
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_ACTIVE_F, "%s", chip->name);

		zassert_ok(st25r3916_emul_reader_send_f(chip->emul, cmd_f, sizeof(cmd_f),
							ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
		zassert_equal(wait_events(chip), ST25R3916_LISTEN_FRAME);
		zassert_ok(st25r3916_listen_read(chip->dev, rx, sizeof(rx), &n, &last));
		/* LEN, the payload, CRC_F as received. */
		zassert_equal(n, 6U);
		zassert_mem_equal(rx, cmd_f, sizeof(cmd_f));
		crc = st25r3916_listen_crc_f(rx, 4U);
		zassert_equal(rx[4], (uint8_t)(crc >> 8));
		zassert_equal(rx[5], (uint8_t)crc);

		zassert_ok(st25r3916_listen_send_f(chip->dev, reply_f, sizeof(reply_f), true));
		zassert_ok(st25r3916_emul_reader_frame_get(chip->emul, 0U, &fr));
		zassert_false(fr.crc);
		zassert_equal(fr.len, 5U);
		zassert_mem_equal(fr.data, reply_f, sizeof(reply_f));
		crc = st25r3916_listen_crc_f(reply_f, sizeof(reply_f));
		zassert_equal(fr.data[3], (uint8_t)(crc >> 8));
		zassert_equal(fr.data[4], (uint8_t)crc);
		zassert_true(st25r3916_emul_reader_rx_ready(chip->emul));
	}
}

TEST_BUS(st25r3916_listen, test_f_crc_f_of_the_standard)
{
	/* CRC-16/XMODEM check value of "123456789" is 31C3h: preset 0, polynomial 1021h. */
	static const char check[] = "123456789";

	zassert_equal(st25r3916_listen_crc_f((const uint8_t *)check, sizeof(check) - 1U), 0x31C3);
}

TEST_BUS(st25r3916_listen, test_f_slots_refill)
{
	const struct test_chip *chip = &test_chip_b;
	uint8_t pt[ST25R3916_PT_MEMORY_SIZE];

	listening_f(chip, true);
	zassert_ok(st25r3916_listen_tsn_refill(chip->dev));
	st25r3916_emul_pt_memory_get(chip->emul, pt);
	zassert_equal(pt[47], 0x76);
}

#endif /* CONFIG_NFC_STACK_ST25R3916_LISTEN_F */

ZTEST_SUITE(st25r3916_listen, NULL, test_setup, test_before, test_after, NULL);
