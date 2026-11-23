/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, section 4.2.7 (B 4.2.6), Table 48; NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) sections 3.1, 6.1.1, 6.3.1, 6.3.3 and 6.10 (Figure 8,
 *          Tables 22 and 23)
 */

/*
 * The emulator's model of where the chip's timers start, through the chip
 * layer: the Mask receive and No-response timers start at the end of the EoF
 * (DS12484 section 4.2.7, DS13541 section 4.2.6), a card's answer delay is
 * FDT_A,LISTEN, counted from the end of the poller's last pause (Digital 2.3
 * Figure 8). st25r3916_emul_set_eof() sets the offset between the two (the
 * Assumptions block of st25r3916_emul.c): reading 1 or 2 and the pause. These
 * tests show the model bites: a card that answers exactly at FDT_A,LISTEN,MIN
 * is heard with a mask of 768/fc under both readings, lost with 1024/fc under
 * reading 2 only, and lost with 1088/fc under both.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/pm/device.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>
#include "test_common.h"

/* FDT_A,LISTEN,MIN, n = 9: 1172/fc after a last bit 0, 1236/fc after a 1. Digital 2.3 Table 22. */
#define FDT_0 (9 * 128 + 20)
#define FDT_1 (9 * 128 + 84)

/* One bit duration, 128/fc. Digital 2.3 section 3.1 (bd). */
#define BD_FC 128

/*
 * Pause lengths tried: 27 and 41/fc, the ends of a range CHOSEN for the
 * tests, not from a document on hand: Digital 2.3 does not give it (section
 * 6.1.1 leaves it to [ANALOG], which is not on hand).
 */
static const uint8_t pauses[] = {27, 41};

/* A no-response time far after any answer here, 1 ms. Chosen. */
#define NRT_FC 13560

/*
 * Two frames without CRC_A: the parity bit of 42h (two ones) is 1, of 43h
 * (three ones) is 0, the last bit before EoF (Digital 2.3 Req 6.3.3.1,
 * Figure 8).
 */
static const uint8_t tx_last1[] = {0x31, 0x42};
static const uint8_t tx_last0[] = {0x31, 0x43};

/* The card's answer, two bytes with their odd parity bits. */
static const uint8_t answer[] = {0x5A, 0xC3};

static uint8_t rx[8];

/* A listener that answers every frame at FDT_A,LISTEN,MIN of its last bit. */
static bool card_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		       struct st25r3916_emul_listen_frame *a)
{
	uint8_t last;

	ARG_UNUSED(ctx);
	last = (POPCOUNT(frame->data[frame->bits / 8U - 1U]) & 1) == 0 ? 1 : 0;
	a->delay_fc = last ? FDT_1 : FDT_0;
	for (size_t i = 0; i < sizeof(answer); i++) {
		for (unsigned int b = 0; b < 9U; b++) {
			bool v =
				b < 8U ? (answer[i] & BIT(b)) != 0 : (POPCOUNT(answer[i]) & 1) == 0;

			WRITE_BIT(a->sym[a->slots / 8U], a->slots % 8U, v);
			a->slots++;
		}
	}

	return true;
}

static void card_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

/* Ready, set up as a reader, field on, the card in the field. */
static void reader_with_card(const struct test_chip *chip)
{
	const struct st25r3916_emul_listener l = {.field = card_field, .frame = card_frame};

	st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
	st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
	st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON), "%s", chip->name);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s", chip->name);
	zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);
	zassert_ok(st25r3916_field_on(chip->dev), "%s", chip->name);
	zassert_ok(st25r3916_emul_listener_add(chip->emul, &l));
}

/* One frame with mask @p mask_fc: 0 with the answer, or the chip layer's code. */
static int frame(const struct test_chip *chip, const uint8_t *tx, uint32_t mask_fc)
{
	struct st25r3916_nfca_frame f = {
		.kind = ST25R3916_NFCA_TX_DATA,
		.tx = tx,
		.tx_len = 2,
		.no_response_fc = NRT_FC,
		.mask_rx_fc = mask_fc,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	int ret;

	memset(rx, 0, sizeof(rx));
	ret = st25r3916_nfca_transceive(chip->dev, &f);
	if (ret == 0) {
		zassert_equal(f.rx_len, sizeof(answer), "%s: %u bytes", chip->name, f.rx_len);
		zassert_mem_equal(rx, answer, sizeof(answer));
	}

	return ret;
}

static void eof_before(void *fixture)
{
	test_before(fixture);
}

/* Back to the emulator's defaults, which every other suite assumes. */
static void eof_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		(void)st25r3916_emul_set_eof(test_chips[i]->emul,
					     ST25R3916_EMUL_EOF_READING_DEFAULT,
					     ST25R3916_EMUL_PAUSE_FC_DEFAULT);
		st25r3916_emul_listeners_clear(test_chips[i]->emul);
	}
	test_after(fixture);
}

ZTEST_SUITE(st25r3916_eof, NULL, test_setup, eof_before, eof_after, NULL);

/*
 * The offset from the end of the last pause to the end of EoF, from the
 * patterns of Digital 2.3 (Req 6.1.1.1: X has its pause in the second half
 * of the bit, Z at the start; the EoF is a logic 0 followed by pattern Y,
 * Req 6.3.1.2). After a last bit 0 the logic 0 of the EoF is Z and carries
 * the last pause: 128 - p. After a 1 (X) it is Y: 64 - p + 128 = 192 - p.
 * Reading 1 ends the EoF there; reading 2 adds the bit duration of the
 * pattern Y that closes it. Bad arguments are refused.
 */
TEST_BUS(st25r3916_eof, test_offset_by_reading_and_pause)
{
	const struct emul *e = test_chip_a.emul;

	zassert_equal(ST25R3916_EMUL_EOF_READING_DEFAULT, 1);
	for (size_t k = 0; k < ARRAY_SIZE(pauses); k++) {
		uint32_t p = pauses[k];

		zassert_ok(st25r3916_emul_set_eof(e, 1, p));
		zassert_equal(st25r3916_emul_eof_offset_fc(e, 0), BD_FC - p);
		zassert_equal(st25r3916_emul_eof_offset_fc(e, 1), BD_FC + BD_FC / 2 - p);
		zassert_ok(st25r3916_emul_set_eof(e, 2, p));
		zassert_equal(st25r3916_emul_eof_offset_fc(e, 0), 2 * BD_FC - p);
		zassert_equal(st25r3916_emul_eof_offset_fc(e, 1), 2 * BD_FC + BD_FC / 2 - p);
		/* Whatever the last bit, an on-time answer starts 1044 + p or 916 + p after EoF. */
		zassert_equal(FDT_1 - st25r3916_emul_eof_offset_fc(e, 1),
			      FDT_0 - st25r3916_emul_eof_offset_fc(e, 0));
	}
	zassert_equal(st25r3916_emul_set_eof(e, 0, 32), -EINVAL);
	zassert_equal(st25r3916_emul_set_eof(e, 3, 32), -EINVAL);
	zassert_equal(st25r3916_emul_set_eof(e, 1, 0), -EINVAL);
	zassert_equal(st25r3916_emul_set_eof(e, 1, 64), -EINVAL);
}

/*
 * A card answering exactly at FDT_A,LISTEN,MIN, after a last bit of 0 and of
 * 1, both chips, both pauses: with a mask of 768/fc (12 steps, the
 * ST25R3916B's reset value, DS13541 Table 48) it is heard under both
 * readings; with 1024/fc it is lost under reading 2 (it starts 916 + p after
 * the timers) and heard under reading 1 (1044 + p); with 1088/fc it is lost
 * under both. A lost answer is no answer: -ETIMEDOUT.
 */
TEST_BUS(st25r3916_eof, test_mask_against_on_time_answer)
{
	static const struct {
		uint32_t mask;
		bool heard[2];
	} cases[] = {
		{768, {true, true}},
		{1024, {true, false}},
		{1088, {false, false}},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader_with_card(chip);
		for (uint8_t reading = 1; reading <= 2; reading++) {
			for (size_t k = 0; k < ARRAY_SIZE(pauses); k++) {
				zassert_ok(st25r3916_emul_set_eof(chip->emul, reading, pauses[k]));
				for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
					for (int last = 0; last <= 1; last++) {
						int ret = frame(chip, last ? tx_last1 : tx_last0,
								cases[c].mask);
						int want = cases[c].heard[reading - 1] ? 0
										       : -ETIMEDOUT;

						zassert_equal(ret, want,
							      "%s: reading %u, pause %u, mask %u, "
							      "last bit %d: %d",
							      chip->name, reading, pauses[k],
							      cases[c].mask, last, ret);
					}
				}
			}
		}
	}
}
