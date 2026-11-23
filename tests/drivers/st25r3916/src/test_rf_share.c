/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.7 (B 4.2.6), 4.4.2, Tables 62 to 68;
 *          NFC Forum Digital Protocol 2.3 section 6.4 (CRC_A after whole bytes only)
 */

/*
 * The chip layer's sharing and abort entries (st25r3916_take(),
 * st25r3916_give(), st25r3916_abort(), st25r3916_abort_clear()), the
 * ST25R3916_NFCA_RX_SHORT option and the damage causes of -EBADMSG, all from
 * the chip header's contract.
 */

#include <errno.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>
#include "test_common.h"

/* When the scripted card starts to answer, after MASK_FC. Chosen. */
#define ANSWER_DELAY_FC 2000
/* A no-response time well after it: 1 ms. Chosen. */
#define NRT_FC          13560
/* A mask receive time of 8 steps of 64/fc, inside DS12484 Table 48's range. Chosen. */
#define MASK_FC         512
/* When the abort comes, and the bound rf.h gives a blocked call to end after it. */
#define ABORT_AFTER_MS  20
#define ABORT_BOUND_MS  30

static uint8_t rx[16];
static const uint8_t tx[] = {0x31, 0x42};
static int user_a;
static int user_b;

static void reader(const struct test_chip *chip)
{
	st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
	st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
	st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON));
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME));
	zassert_ok(st25r3916_nfca_setup(chip->dev));
	zassert_ok(st25r3916_field_on(chip->dev));
}

static struct st25r3916_nfca_frame frame(uint32_t flags)
{
	return (struct st25r3916_nfca_frame){
		.kind = ST25R3916_NFCA_TX_DATA,
		.flags = flags,
		.tx = tx,
		.tx_len = sizeof(tx),
		.no_response_fc = NRT_FC,
		.mask_rx_fc = MASK_FC,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.damage = 0xFF,
	};
}

static void script(const struct test_chip *chip, const uint8_t *data, size_t len, uint8_t last,
		   uint32_t flags, uint8_t col)
{
	const struct st25r3916_emul_answer a = {
		.delay_fc = ANSWER_DELAY_FC,
		.data = data,
		.len = len,
		.last_bits = last,
		.flags = flags,
		.collision_display = col,
	};

	zassert_ok(st25r3916_emul_answer_push(chip->emul, &a));
}

static void share_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_give(test_chips[i]->dev, &user_a);
		st25r3916_give(test_chips[i]->dev, &user_b);
		st25r3916_emul_rf_faults(test_chips[i]->emul, 0);
	}
	test_after(fixture);
}

TEST_BUS(st25r3916_share, test_take_and_give)
{
	const struct device *dev = test_chip_b.dev;

	zassert_equal(st25r3916_take(dev, NULL), -EINVAL);
	zassert_ok(st25r3916_take(dev, &user_a));
	zassert_ok(st25r3916_take(dev, &user_a), "the holder takes it again");
	zassert_equal(st25r3916_take(dev, &user_b), -EBUSY);
	st25r3916_give(dev, &user_b);
	zassert_equal(st25r3916_take(dev, &user_b), -EBUSY, "a give by a non-holder counts");
	st25r3916_give(dev, &user_a);
	zassert_ok(st25r3916_take(dev, &user_b));
	st25r3916_give(dev, &user_b);
}

/* A card that starts to answer and whose answer never ends: the call blocks until the bound. */
static void hang(const struct test_chip *chip)
{
	static const uint8_t answer[] = {0x11, 0x22};

	st25r3916_emul_rf_faults(chip->emul, ST25R3916_EMUL_RF_NO_RXE);
	script(chip, answer, sizeof(answer), 0, 0, 0);
}

static const struct device *timer_dev;
static bool timer_in_isr;

static void abort_timer_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	timer_in_isr = k_is_in_isr();
	st25r3916_abort(timer_dev, &user_a);
}

K_TIMER_DEFINE(abort_timer, abort_timer_fn, NULL);

TEST_BUS(st25r3916_share, test_abort_from_an_interrupt_ends_a_blocked_frame)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = frame(ST25R3916_NFCA_TX_CRC);
		int64_t start;
		int64_t took;

		reader(chip);
		zassert_ok(st25r3916_take(chip->dev, &user_a));
		hang(chip);
		timer_dev = chip->dev;
		timer_in_isr = false;
		start = k_uptime_get();
		k_timer_start(&abort_timer, K_MSEC(ABORT_AFTER_MS), K_NO_WAIT);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ECANCELED, "%s",
			      chip->name);
		took = k_uptime_get() - start;
		zassert_true(timer_in_isr, "the timer did not run in an interrupt");
		zassert_true(took >= ABORT_AFTER_MS - 1 && took <= ABORT_AFTER_MS + ABORT_BOUND_MS,
			     "%s: returned after %lld ms", chip->name, took);
		/* Stop all activities ended the reception; the field stays on. */
		zassert_false(st25r3916_emul_rf_busy(chip->emul), "%s", chip->name);
		zassert_true(st25r3916_emul_field_is_on(chip->emul), "%s", chip->name);
		zassert_equal(f.damage, 0xFF, "out fields written");

		/* Sticky: the next frame is cut short too, until cleared. */
		st25r3916_emul_rf_faults(chip->emul, 0);
		f = frame(ST25R3916_NFCA_TX_CRC);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ECANCELED);
		st25r3916_abort_clear(chip->dev, &user_a);
		script(chip, tx, sizeof(tx), 0, 0, 0);
		f = frame(ST25R3916_NFCA_TX_CRC);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		st25r3916_give(chip->dev, &user_a);
	}
}

TEST_BUS(st25r3916_share, test_abort_belongs_to_the_holder)
{
	const struct test_chip *chip = &test_chip_b;
	static const uint8_t answer[] = {0x5A};
	struct st25r3916_nfca_frame f = frame(ST25R3916_NFCA_TX_CRC);

	reader(chip);

	/* Nobody holds the chip: an abort changes nothing. */
	st25r3916_abort(chip->dev, &user_a);
	script(chip, answer, sizeof(answer), 0, 0, 0);
	zassert_ok(st25r3916_nfca_transceive(chip->dev, &f));

	/* Another user holds it: nothing either. */
	zassert_ok(st25r3916_take(chip->dev, &user_b));
	st25r3916_abort(chip->dev, &user_a);
	st25r3916_abort_clear(chip->dev, &user_a);
	script(chip, answer, sizeof(answer), 0, 0, 0);
	f = frame(ST25R3916_NFCA_TX_CRC);
	zassert_ok(st25r3916_nfca_transceive(chip->dev, &f));

	/* The holder's mark goes with a give, and a new take starts without it. */
	st25r3916_abort(chip->dev, &user_b);
	st25r3916_give(chip->dev, &user_b);
	zassert_ok(st25r3916_take(chip->dev, &user_a));
	script(chip, answer, sizeof(answer), 0, 0, 0);
	f = frame(ST25R3916_NFCA_TX_CRC);
	zassert_ok(st25r3916_nfca_transceive(chip->dev, &f));

	/* A clear by a non-holder leaves the holder's mark. */
	st25r3916_abort(chip->dev, &user_a);
	st25r3916_abort_clear(chip->dev, &user_b);
	f = frame(ST25R3916_NFCA_TX_CRC);
	zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ECANCELED);
}

TEST_BUS(st25r3916_share, test_rx_short_returns_an_answer_below_8_bits)
{
	static const uint8_t ack[] = {0x0A};
	static const uint8_t answer[] = {0x01, 0x02, 0x03, 0x04};
	const uint32_t crc = ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC;
	const struct test_chip *chip = &test_chip_b;
	struct st25r3916_nfca_frame f;

	reader(chip);

	/* Without RX_CRC it is malformed. */
	f = frame(ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_SHORT);
	zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EINVAL);

	/* A 4-bit answer, for which the chip reports a CRC error (Digital 2.3 6.4: it has none). */
	script(chip, ack, sizeof(ack), 4, ST25R3916_EMUL_ANSWER_CRC_ERROR, 0);
	f = frame(crc | ST25R3916_NFCA_RX_SHORT);
	zassert_ok(st25r3916_nfca_transceive(chip->dev, &f));
	zassert_equal(f.rx_len, 1U);
	zassert_equal(f.rx_last_bits, 4U);
	zassert_equal(rx[0] & 0x0FU, 0x0AU);

	/* Without the option the same answer is damage. */
	script(chip, ack, sizeof(ack), 4, ST25R3916_EMUL_ANSWER_CRC_ERROR, 0);
	f = frame(crc);
	zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG);
	zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_CRC | ST25R3916_NFCA_DAMAGE_FRAMING);

	/* A longer answer is checked as ever: data and CRC, the CRC taken off. */
	script(chip, answer, sizeof(answer), 0, 0, 0);
	f = frame(crc | ST25R3916_NFCA_RX_SHORT);
	zassert_ok(st25r3916_nfca_transceive(chip->dev, &f));
	zassert_equal(f.rx_len, 2U);
	script(chip, answer, sizeof(answer), 4, 0, 0);
	f = frame(crc | ST25R3916_NFCA_RX_SHORT);
	zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG);
	zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_FRAMING);
}

TEST_BUS(st25r3916_share, test_damage_names_every_cause)
{
	static const uint8_t answer[] = {0x01, 0x02, 0x03, 0x04};
	const uint32_t crc = ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC;
	const struct test_chip *chip = &test_chip_a;
	static const struct {
		uint32_t frame_flags;
		uint32_t answer_flags;
		uint8_t damage;
	} cases[] = {
		{crc, ST25R3916_EMUL_ANSWER_CRC_ERROR, ST25R3916_NFCA_DAMAGE_CRC},
		{ST25R3916_NFCA_TX_CRC, ST25R3916_EMUL_ANSWER_PARITY_ERROR,
		 ST25R3916_NFCA_DAMAGE_PARITY},
		{crc, ST25R3916_EMUL_ANSWER_CRC_ERROR | ST25R3916_EMUL_ANSWER_PARITY_ERROR,
		 ST25R3916_NFCA_DAMAGE_CRC | ST25R3916_NFCA_DAMAGE_PARITY},
		{ST25R3916_NFCA_TX_CRC, ST25R3916_EMUL_ANSWER_HARD_ERROR,
		 ST25R3916_NFCA_DAMAGE_FRAMING},
		{ST25R3916_NFCA_TX_CRC, ST25R3916_EMUL_ANSWER_NO_PARITY_LAST,
		 ST25R3916_NFCA_DAMAGE_FRAMING},
		{ST25R3916_NFCA_TX_CRC, ST25R3916_EMUL_ANSWER_COLLISION,
		 ST25R3916_NFCA_DAMAGE_COLLISION},
	};

	reader(chip);
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		struct st25r3916_nfca_frame f = frame(cases[i].frame_flags);

		script(chip, answer, sizeof(answer), 0, cases[i].answer_flags, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "case %u", i);
		zassert_equal(f.damage, cases[i].damage, "case %u: damage 0x%02x", i, f.damage);
	}

	/* A first collision in a parity bit of an anticollision frame (Table 68, c_pb). */
	{
		static const uint8_t sdd[] = {0x93, 0x20};
		struct st25r3916_nfca_frame f = frame(ST25R3916_NFCA_ANTICOLLISION);

		f.tx = sdd;
		script(chip, answer, sizeof(answer), 0, ST25R3916_EMUL_ANSWER_COLLISION,
		       ST25R3916_BIT_C_PB | FIELD_PREP(ST25R3916_FIELD_C_BYTE, 3));
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG);
		zassert_equal(f.damage, ST25R3916_NFCA_DAMAGE_PARITY, "damage 0x%02x", f.damage);
	}

	/* No damage written on success. */
	{
		struct st25r3916_nfca_frame f = frame(ST25R3916_NFCA_TX_CRC);

		script(chip, answer, sizeof(answer), 0, 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f));
		zassert_equal(f.damage, 0xFF);
	}
}

ZTEST_SUITE(st25r3916_share, NULL, test_setup, test_before, share_after, NULL);
