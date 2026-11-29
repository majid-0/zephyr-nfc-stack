/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.3.1, 4.3.3, 4.5 (Tables 58 to 65)
 */

/*
 * The interrupt service, from st25r3916_irq.h.
 *
 * The mask registers are 16h to 19h and the status registers 1Ah to 1Dh, in
 * the same order as the bytes of the interrupt word (DS12484 Table 17 and
 * Tables 58-65; DS13541 Table 18 and Tables 58-65). The IRQ pin is high while
 * a status bit is set whose mask bit is 0, and reading a status register
 * clears it (DS12484 section 4.3.1; DS13541 section 4.3.1).
 *
 * The driver's own collected interrupts survive from test to test, so each
 * test starts with st25r3916_irq_clear(), which drops them.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "test_common.h"

#define WR(addr) (ST25R3916_SPI_REG_WRITE | ((addr) & 0x3F))
#define RD(addr) (ST25R3916_SPI_REG_READ | ((addr) & 0x3F))

/* Interrupts in each of the four registers. DS12484 Tables 62-65; DS13541 Tables 62-65. */
#define IRQ_RXE  ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE)
#define IRQ_TXE  ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_TXE)
#define IRQ_NRE  ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_NRE)
#define IRQ_GPE  ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_GPE)
#define IRQ_CRC  ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_CRC)
#define IRQ_WU_A ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_A)

/* A value wait() must leave alone when it fails. */
#define UNTOUCHED 0xDEADBEEF

/* Raises interrupts on an emulated chip from a timer, while the test thread waits. */
struct raise_later {
	struct k_timer timer;
	const struct emul *emul;
	uint32_t irqs;
};

static struct raise_later later[2];

static void raise_expired(struct k_timer *timer)
{
	struct raise_later *r = CONTAINER_OF(timer, struct raise_later, timer);

	st25r3916_emul_irq_raise(r->emul, r->irqs);
}

static void raise_in(size_t slot, const struct test_chip *chip, uint32_t irqs, k_timeout_t delay)
{
	struct raise_later *r = &later[slot];

	k_timer_init(&r->timer, raise_expired, NULL);
	r->emul = chip->emul;
	r->irqs = irqs;
	k_timer_start(&r->timer, delay, K_NO_WAIT);
}

/* Raises one interrupt per expiry of a periodic timer, then a last one and stops. */
static struct {
	const struct emul *emul;
	uint32_t each;
	uint32_t last;
	unsigned int left;
} series;

static void series_expired(struct k_timer *timer)
{
	if (series.left > 0) {
		series.left--;
		st25r3916_emul_irq_raise(series.emul, series.each);
	} else {
		k_timer_stop(timer);
		st25r3916_emul_irq_raise(series.emul, series.last);
	}
}

static K_TIMER_DEFINE(series_timer, series_expired, NULL);

/* Pulses the IRQ pin: an edge for the driver, and the pin low again before it reads. */
static void pin_pulse(const struct emul *emul)
{
	st25r3916_emul_irq_pin_stuck(emul, true);
	st25r3916_emul_irq_pin_stuck(emul, false);
}

/* The emulator whose pin pulse_timer pulses. */
static const struct emul *pulse_emul;

static void pulse_expired(struct k_timer *timer)
{
	ARG_UNUSED(timer);

	pin_pulse(pulse_emul);
}

static K_TIMER_DEFINE(pulse_timer, pulse_expired, NULL);

static void irq_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(later); i++) {
		k_timer_stop(&later[i].timer);
	}
	k_timer_stop(&series_timer);
	k_timer_stop(&pulse_timer);
	test_after(fixture);
}

/* Drops what the driver collected in earlier tests, then enables @p irqs. */
static uint32_t irq_start(const struct test_chip *chip, uint32_t irqs)
{
	zassert_ok(st25r3916_irq_clear(chip->dev));
	zassert_ok(st25r3916_irq_set_enabled(chip->dev, irqs));
	test_expect_enabled_irqs(chip, irqs);

	return st25r3916_emul_frame_count(chip->emul);
}

static uint32_t frames_since(const struct test_chip *chip, uint32_t base)
{
	return st25r3916_emul_frame_count(chip->emul) - base;
}

/* Masks. */

TEST_BUS(st25r3916_irq, test_set_enabled_writes_the_four_masks_in_one_frame)
{
	const uint32_t irqs = IRQ_RXE | IRQ_NRE | IRQ_CRC | IRQ_WU_A;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		/* Bit 0 of 18h is M_wcap on the ST25R3916 (DS12484 Table 60), RFU on the B. */
		const uint8_t err_all = test_chip_is_b(chip) ? 0xFE : 0xFF;

		/* One bit unmasked in each register; RFU bits 0. */
		zassert_ok(st25r3916_irq_set_enabled(chip->dev, irqs));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME(chip, 0, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT),
				  0xFE & ~ST25R3916_BIT_M_RXE, 0xFF & ~ST25R3916_BIT_M_NRE,
				  err_all & ~ST25R3916_BIT_M_CRC, 0xFB & ~ST25R3916_BIT_M_WU_A);

		/* 0 masks everything the chip has. */
		zassert_ok(st25r3916_irq_set_enabled(chip->dev, 0));
		TEST_EXPECT_FRAME(chip, 0, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0xFE, 0xFF,
				  err_all, 0xFB);

		/* Everything enabled, RFU bits named too: all mask bits 0. */
		zassert_ok(st25r3916_irq_set_enabled(chip->dev, UINT32_MAX));
		TEST_EXPECT_FRAME(chip, 0, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0x00, 0x00, 0x00,
				  0x00);

		/* The two bring-up interrupts. */
		zassert_ok(st25r3916_irq_set_enabled(chip->dev, TEST_READY_IRQS));
		TEST_EXPECT_FRAME(chip, 0, WR(ST25R3916_REG_MASK_MAIN_INTERRUPT), 0x7E, 0x7F,
				  err_all, 0xFB);
		test_expect_frames(chip, 4);
	}
}

TEST_BUS(st25r3916_irq, test_set_enabled_raises_the_pin_for_a_pending_interrupt)
{
	const struct test_chip *chip = &test_chip_b;
	uint32_t seen = 0;

	irq_start(chip, 0);
	st25r3916_emul_irq_raise(chip->emul, IRQ_GPE);
	zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0);

	/* Status bits already set are kept; unmasking one raises the pin. */
	zassert_ok(st25r3916_irq_set_enabled(chip->dev, IRQ_GPE));
	zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 1);
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_GPE, K_NO_WAIT, &seen));
	zassert_equal(seen, IRQ_GPE, "seen %08x", seen);
}

TEST_BUS(st25r3916_irq, test_set_enabled_reports_a_bus_error)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_emul_fail(test_chips[i]->emul, 0, 1, -EIO);
		zassert_equal(st25r3916_irq_set_enabled(test_chips[i]->dev, IRQ_RXE), -EIO);
		test_expect_frames(test_chips[i], 0);
	}
}

/* Clear. */

TEST_BUS(st25r3916_irq, test_clear_reads_the_four_status_registers)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;

		st25r3916_emul_irq_raise(chip->emul, IRQ_TXE | IRQ_NRE | IRQ_CRC | IRQ_WU_A);
		zassert_ok(st25r3916_irq_clear(chip->dev));
		test_expect_frames(chip, 1);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 5, RD(ST25R3916_REG_MAIN_INTERRUPT));
		for (unsigned int r = 0; r < 4; r++) {
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT + r), 0);
		}

		/* Nothing of that is left for a wait. */
		zassert_ok(st25r3916_irq_set_enabled(chip->dev, UINT32_MAX));
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_TXE | IRQ_NRE | IRQ_CRC | IRQ_WU_A,
						 K_NO_WAIT, &seen),
			      -EAGAIN, "%s", chip->name);
		zassert_equal(seen, UNTOUCHED);
	}
}

TEST_BUS(st25r3916_irq, test_clear_drops_collected_interrupts)
{
	const struct test_chip *chip = &test_chip_a;
	uint32_t seen = 0;
	uint32_t base;

	irq_start(chip, IRQ_RXE | IRQ_NRE);
	/* A wait for one leaves the other collected. */
	st25r3916_emul_irq_raise(chip->emul, IRQ_RXE | IRQ_NRE);
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(100), &seen));
	zassert_equal(seen, IRQ_RXE, "seen %08x", seen);

	zassert_ok(st25r3916_irq_clear(chip->dev));
	base = st25r3916_emul_frame_count(chip->emul);
	seen = UNTOUCHED;
	zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_NRE, K_NO_WAIT, &seen), -EAGAIN);
	zassert_equal(seen, UNTOUCHED);
	zassert_equal(frames_since(chip, base), 0, "pin low: K_NO_WAIT reads nothing");
}

TEST_BUS(st25r3916_irq, test_clear_reports_a_bus_error)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_emul_fail(test_chips[i]->emul, 0, 1, -EIO);
		zassert_equal(st25r3916_irq_clear(test_chips[i]->dev), -EIO);
	}
}

/* Wait. */

TEST_BUS(st25r3916_irq, test_wait_returns_an_interrupt_pending_before_the_call)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;
		int64_t start;

		irq_start(chip, IRQ_RXE);
		st25r3916_emul_irq_raise(chip->emul, IRQ_RXE);
		start = k_uptime_get();
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(500), &seen));
		zassert_true(k_uptime_get() - start < 10 + test_tick_ms(), "%s: waited",
			     chip->name);
		zassert_equal(seen, IRQ_RXE, "%s: seen %08x", chip->name, seen);
		/* Read and so cleared in the chip: the pin is low again. */
		TEST_EXPECT_FRAME_HEAD(chip, 0, 5, RD(ST25R3916_REG_MAIN_INTERRUPT));
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT), 0);
		zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0);

		/* Consumed: not seen a second time. */
		seen = UNTOUCHED;
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_NO_WAIT, &seen), -EAGAIN);
		zassert_equal(seen, UNTOUCHED);
	}
}

TEST_BUS(st25r3916_irq, test_wait_returns_an_interrupt_arriving_during_the_wait)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;
		int64_t start;
		int64_t took;

		irq_start(chip, IRQ_NRE);
		raise_in(0, chip, IRQ_NRE, K_MSEC(20));
		start = k_uptime_get();
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_NRE, K_MSEC(500), &seen));
		took = k_uptime_get() - start;
		zassert_equal(seen, IRQ_NRE, "%s: seen %08x", chip->name, seen);
		/* The raise may come up to a tick late, and k_uptime_get() counts in ticks. */
		zassert_true(took >= 20 - test_tick_ms() && took < 40 + 2 * test_tick_ms(),
			     "%s: returned after %lld ms", chip->name, took);
	}
}

TEST_BUS(st25r3916_irq, test_wait_for_one_keeps_another_that_came_first)
{
	const struct test_chip *chip = &test_chip_b;
	uint32_t seen = 0;
	uint32_t base;

	irq_start(chip, IRQ_RXE | IRQ_GPE);
	raise_in(0, chip, IRQ_GPE, K_MSEC(5));
	raise_in(1, chip, IRQ_RXE, K_MSEC(20));
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(500), &seen));
	zassert_equal(seen, IRQ_RXE, "seen %08x", seen);

	/* GPE was read on the way and stays collected: no frame needed. */
	base = st25r3916_emul_frame_count(chip->emul);
	seen = 0;
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_GPE, K_MSEC(500), &seen));
	zassert_equal(seen, IRQ_GPE, "seen %08x", seen);
	zassert_equal(frames_since(chip, base), 0);

	/* And only once. */
	seen = UNTOUCHED;
	zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_GPE, K_NO_WAIT, &seen), -EAGAIN);
	zassert_equal(seen, UNTOUCHED);
}

TEST_BUS(st25r3916_irq, test_wait_reports_several_from_one_read)
{
	const uint32_t all = IRQ_TXE | IRQ_NRE | IRQ_CRC | IRQ_WU_A;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;
		uint32_t base = irq_start(chip, all);

		/* One bit in each register, so a misplaced byte shows. */
		st25r3916_emul_irq_raise(chip->emul, all);
		zassert_ok(st25r3916_irq_wait(chip->dev, all, K_MSEC(100), &seen));
		zassert_equal(seen, all, "%s: seen %08x", chip->name, seen);
		zassert_true(frames_since(chip, base) >= 1);
		for (unsigned int r = 0; r < 4; r++) {
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT + r), 0);
		}
	}
}

TEST_BUS(st25r3916_irq, test_wait_returns_only_what_was_asked_for)
{
	const struct test_chip *chip = &test_chip_a;
	uint32_t seen = 0;
	uint32_t base;

	irq_start(chip, IRQ_TXE | IRQ_CRC);
	st25r3916_emul_irq_raise(chip->emul, IRQ_TXE | IRQ_CRC);
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_TXE | IRQ_RXE, K_MSEC(100), &seen));
	zassert_equal(seen, IRQ_TXE, "seen %08x", seen);

	base = st25r3916_emul_frame_count(chip->emul);
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_CRC, K_NO_WAIT, &seen));
	zassert_equal(seen, IRQ_CRC, "seen %08x", seen);
	zassert_equal(frames_since(chip, base), 0);
}

TEST_BUS(st25r3916_irq, test_wait_sees_a_masked_interrupt_read_with_an_enabled_one)
{
	const struct test_chip *chip = &test_chip_b;
	uint32_t seen = 0;
	uint32_t base;

	/* CRC is masked: its status bit sets but the pin stays low. */
	irq_start(chip, IRQ_RXE);
	st25r3916_emul_irq_raise(chip->emul, IRQ_CRC);
	zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0);

	/* RXE makes the service read, and the read brings CRC along. */
	raise_in(0, chip, IRQ_RXE, K_MSEC(10));
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_CRC, K_MSEC(500), &seen));
	zassert_equal(seen, IRQ_CRC, "seen %08x", seen);

	base = st25r3916_emul_frame_count(chip->emul);
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_NO_WAIT, &seen));
	zassert_equal(seen, IRQ_RXE, "seen %08x", seen);
	zassert_equal(frames_since(chip, base), 0);
}

TEST_BUS(st25r3916_irq, test_wait_with_no_wait)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;
		uint32_t base = irq_start(chip, IRQ_WU_A);
		int64_t start = k_uptime_get();

		/* Pin low: nothing to read. */
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_WU_A, K_NO_WAIT, &seen), -EAGAIN);
		zassert_equal(seen, UNTOUCHED);
		zassert_equal(frames_since(chip, base), 0, "%s", chip->name);

		/* Pin high: one read. */
		st25r3916_emul_irq_raise(chip->emul, IRQ_WU_A);
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_WU_A, K_NO_WAIT, &seen));
		zassert_equal(seen, IRQ_WU_A, "%s: seen %08x", chip->name, seen);
		zassert_equal(frames_since(chip, base), 1, "%s", chip->name);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 5, RD(ST25R3916_REG_MAIN_INTERRUPT));
		zassert_true(k_uptime_get() - start < 2 + test_tick_ms(), "%s: waited", chip->name);
	}
}

TEST_BUS(st25r3916_irq, test_wait_times_out_and_consumes_nothing)
{
	const struct test_chip *chip = &test_chip_a;
	uint32_t seen = 0;
	int64_t start;
	int64_t took;
	uint32_t base;

	irq_start(chip, IRQ_RXE | IRQ_NRE | IRQ_GPE);
	/* NRE collected along with RXE. */
	st25r3916_emul_irq_raise(chip->emul, IRQ_RXE | IRQ_NRE);
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(100), &seen));

	seen = UNTOUCHED;
	start = k_uptime_get();
	zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_GPE, K_MSEC(50), &seen), -EAGAIN);
	took = k_uptime_get() - start;
	zassert_equal(seen, UNTOUCHED);
	/*
	 * Never early. Late by at most the driver's extra tick and the tick the
	 * timeout itself rounds up to, plus the measurement's own tick.
	 */
	zassert_true(took >= 50 && took < 60 + 3 * test_tick_ms(), "timed out after %lld ms", took);

	/* NRE is still there. */
	base = st25r3916_emul_frame_count(chip->emul);
	zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_NRE, K_NO_WAIT, &seen));
	zassert_equal(seen, IRQ_NRE, "seen %08x", seen);
	zassert_equal(frames_since(chip, base), 0);
}

/*
 * st25r3916_irq_poll(), one test per rule of its header. The interrupts are
 * left masked, so the IRQ pin stays low: the status registers hold masked
 * interrupts too (section 4.3.1).
 */

/* It returns only the interrupts asked for, of all it read. */
TEST_BUS(st25r3916_irq, test_poll_reports_only_what_was_asked_for)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;

		irq_start(chip, 0);
		st25r3916_emul_irq_raise(chip->emul, IRQ_TXE | IRQ_CRC | IRQ_NRE);
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_TXE | IRQ_RXE, &seen));
		zassert_equal(seen, IRQ_TXE, "%s: seen %08x", chip->name, seen);

		/* None of those asked for: 0, and still success. */
		seen = UNTOUCHED;
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_RXE | IRQ_GPE, &seen));
		zassert_equal(seen, 0, "%s: seen %08x", chip->name, seen);
	}
}

/* What it returns is consumed: a second poll for the same finds nothing. */
TEST_BUS(st25r3916_irq, test_poll_consumes_what_it_returns)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;

		irq_start(chip, 0);
		st25r3916_emul_irq_raise(chip->emul, IRQ_TXE | IRQ_CRC);
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_TXE, &seen));
		zassert_equal(seen, IRQ_TXE, "%s: seen %08x", chip->name, seen);
		seen = UNTOUCHED;
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_TXE, &seen));
		zassert_equal(seen, 0, "%s: TXE taken twice, seen %08x", chip->name, seen);
		seen = UNTOUCHED;
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_TXE, K_NO_WAIT, &seen), -EAGAIN,
			      "%s", chip->name);
		zassert_equal(seen, UNTOUCHED);
	}
}

/*
 * The others stay collected for a later wait, which then needs no read; and
 * what was collected before the poll joins what it reads.
 */
TEST_BUS(st25r3916_irq, test_poll_keeps_the_others_for_the_next_wait)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;
		uint32_t base;

		irq_start(chip, IRQ_RXE);
		/* NRE is collected by this wait without being returned. */
		st25r3916_emul_irq_raise(chip->emul, IRQ_RXE | IRQ_NRE);
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(100), &seen));

		st25r3916_emul_irq_raise(chip->emul, IRQ_TXE | IRQ_CRC | IRQ_GPE);
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_TXE | IRQ_NRE, &seen));
		zassert_equal(seen, IRQ_TXE | IRQ_NRE, "%s: seen %08x", chip->name, seen);

		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_CRC, K_NO_WAIT, &seen), "%s",
			   chip->name);
		zassert_equal(seen, IRQ_CRC, "%s: seen %08x", chip->name, seen);
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_GPE, K_NO_WAIT, &seen), "%s",
			   chip->name);
		zassert_equal(seen, IRQ_GPE, "%s: seen %08x", chip->name, seen);
		zassert_equal(frames_since(chip, base), 0, "%s", chip->name);
	}
}

/*
 * It reads the four status registers once, in one frame, whatever the pin
 * shows: low with nothing pending, low with a masked interrupt pending, high
 * with an enabled one. A bus error leaves @p seen alone.
 */
TEST_BUS(st25r3916_irq, test_poll_reads_whatever_the_pin_shows)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;
		uint32_t base = irq_start(chip, IRQ_RXE);

		zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0);
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_CRC, &seen));
		zassert_equal(seen, 0, "%s: seen %08x", chip->name, seen);
		zassert_equal(frames_since(chip, base), 1, "%s", chip->name);
		TEST_EXPECT_FRAME_HEAD(chip, 0, 5, RD(ST25R3916_REG_MAIN_INTERRUPT));

		st25r3916_emul_irq_raise(chip->emul, IRQ_CRC);
		zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0);
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_CRC, &seen));
		zassert_equal(seen, IRQ_CRC, "%s: seen %08x", chip->name, seen);
		zassert_equal(frames_since(chip, base), 2, "%s", chip->name);

		st25r3916_emul_irq_raise(chip->emul, IRQ_RXE);
		zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 1);
		zassert_ok(st25r3916_irq_poll(chip->dev, IRQ_RXE, &seen));
		zassert_equal(seen, IRQ_RXE, "%s: seen %08x", chip->name, seen);
		zassert_equal(frames_since(chip, base), 3, "%s", chip->name);

		seen = UNTOUCHED;
		st25r3916_emul_irq_raise(chip->emul, IRQ_CRC);
		st25r3916_emul_fail(chip->emul, 0, 1, -EIO);
		zassert_equal(st25r3916_irq_poll(chip->dev, IRQ_CRC, &seen), -EIO, "%s",
			      chip->name);
		zassert_equal(seen, UNTOUCHED, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_irq, test_wait_refuses_no_interrupt)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;

		st25r3916_emul_irq_raise(chip->emul, IRQ_RXE);
		zassert_equal(st25r3916_irq_wait(chip->dev, 0, K_MSEC(100), &seen), -EINVAL);
		zassert_equal(seen, UNTOUCHED);
		test_expect_frames(chip, 0);
	}
}

TEST_BUS(st25r3916_irq, test_wait_reports_a_bus_error)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;

		irq_start(chip, IRQ_RXE);
		st25r3916_emul_irq_raise(chip->emul, IRQ_RXE);
		st25r3916_emul_fail(chip->emul, 0, 1, -EIO);
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(100), &seen), -EIO,
			      "%s", chip->name);
		zassert_equal(seen, UNTOUCHED);
	}
}

TEST_BUS(st25r3916_irq, test_wait_rereads_while_the_pin_stays_high)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;
		uint32_t base = irq_start(chip, IRQ_RXE | IRQ_TXE);
		int64_t start = k_uptime_get();

		/*
		 * TXE arrives just after the Main interrupt register is read: the
		 * pin stays high and gives no new edge. Only a read made because
		 * the level is still high finds it.
		 */
		st25r3916_emul_irq_raise(chip->emul, IRQ_RXE);
		st25r3916_emul_irq_raise_after_read(chip->emul, IRQ_TXE);
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_TXE, K_MSEC(200), &seen));
		zassert_equal(seen, IRQ_TXE, "%s: seen %08x", chip->name, seen);
		zassert_true(k_uptime_get() - start < 10 + test_tick_ms(),
			     "%s: waited for the timeout", chip->name);
		zassert_equal(frames_since(chip, base), 2, "%s", chip->name);
		zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0);

		/* RXE from the first read stays collected. */
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_NO_WAIT, &seen));
		zassert_equal(seen, IRQ_RXE, "%s: seen %08x", chip->name, seen);
		zassert_equal(frames_since(chip, base), 0);
	}
}

/*
 * A pin high with nothing new in the status registers (R-9): the wait reads it
 * ST25R3916_IRQ_MAX_READS times in a row, then reads again at a bounded rate
 * until its deadline. It ends with -EAGAIN, as any wait that saw nothing does,
 * not with -EIO, and it does not spin: the reads are bounded by the time.
 */
TEST_BUS(st25r3916_irq, test_wait_rides_out_a_stuck_pin)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;
		uint32_t base = irq_start(chip, IRQ_RXE);
		int64_t start = k_uptime_get();
		uint32_t reads;

		st25r3916_emul_irq_pin_stuck(chip->emul, true);
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(50), &seen), -EAGAIN,
			      "%s", chip->name);
		zassert_equal(seen, UNTOUCHED);
		zassert_true(k_uptime_get() - start >= 50, "%s: ended early", chip->name);
		zassert_true(k_uptime_get() - start < 50 + 10 + test_tick_ms(), "%s: waited",
			     chip->name);
		reads = frames_since(chip, base);
		zassert_true(reads > ST25R3916_IRQ_MAX_READS, "%s: %u reads", chip->name, reads);
		zassert_true(reads <= ST25R3916_IRQ_MAX_READS +
					      (50U * USEC_PER_MSEC / ST25R3916_IRQ_REREAD_US) + 2U,
			     "%s: %u reads, a spin", chip->name, reads);
		for (size_t back = 0; back < MIN(reads, 16U); back++) {
			TEST_EXPECT_FRAME_HEAD(chip, back, 5, RD(ST25R3916_REG_MAIN_INTERRUPT));
		}

		/* K_NO_WAIT still returns at once. */
		base = st25r3916_emul_frame_count(chip->emul);
		start = k_uptime_get();
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_NO_WAIT, &seen), -EAGAIN,
			      "%s", chip->name);
		zassert_true(k_uptime_get() - start <= test_tick_ms(), "%s: waited", chip->name);
		zassert_true(frames_since(chip, base) <= ST25R3916_IRQ_MAX_READS + 1U, "%s",
			     chip->name);
		st25r3916_emul_irq_pin_stuck(chip->emul, false);
	}
}

/*
 * A pin stuck high with nothing in the status registers, on a long wait: the
 * reads that find nothing come less and less often, up to one every
 * ST25R3916_IRQ_REREAD_MAX_US, so that a K_FOREVER wait does not keep the
 * bus busy at the rate of ST25R3916_IRQ_REREAD_US.
 */
TEST_BUS(st25r3916_irq, test_wait_reads_a_silent_stuck_pin_less_often)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;
		uint32_t base = irq_start(chip, IRQ_RXE);
		uint32_t reads;

		st25r3916_emul_irq_pin_stuck(chip->emul, true);
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(200), &seen), -EAGAIN,
			      "%s", chip->name);
		reads = frames_since(chip, base);
		/* At the full rate it would be 2000; at the slowest 200, and a few on the way. */
		zassert_true(reads <= ST25R3916_IRQ_MAX_READS + 16U +
					      (200U * USEC_PER_MSEC / ST25R3916_IRQ_REREAD_MAX_US),
			     "%s: %u reads", chip->name, reads);
		st25r3916_emul_irq_pin_stuck(chip->emul, false);
	}
}

/* An interrupt that comes while the pin is stuck high, so with no edge, is still found. */
TEST_BUS(st25r3916_irq, test_wait_finds_an_interrupt_behind_a_stuck_pin)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;
		int64_t start;

		irq_start(chip, IRQ_RXE);
		st25r3916_emul_irq_pin_stuck(chip->emul, true);
		raise_in(0, chip, IRQ_RXE, K_MSEC(20));
		start = k_uptime_get();
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(500), &seen), "%s",
			   chip->name);
		zassert_equal(seen, IRQ_RXE, "%s: seen %08x", chip->name, seen);
		/* The timer may fire a tick late, and a read follows within the slowest re-read. */
		zassert_true(k_uptime_get() - start <
				     20 + 2 + 2 * test_tick_ms() +
					     ST25R3916_IRQ_REREAD_MAX_US / USEC_PER_MSEC,
			     "%s: found late", chip->name);
		st25r3916_emul_irq_pin_stuck(chip->emul, false);
	}
}

/*
 * An unmasked source the caller does not wait for sets again at every read
 * (R-9: the pin stays high across more than ST25R3916_IRQ_MAX_READS reads):
 * the wanted interrupt is still returned, and with none the wait times out
 * with -EAGAIN, never -EIO.
 */
TEST_BUS(st25r3916_irq, test_wait_past_a_source_that_sets_again_at_every_read)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;
		uint32_t base = irq_start(chip, IRQ_RXE | IRQ_TXE);
		uint32_t reads;

		st25r3916_emul_irq_raise(chip->emul, IRQ_TXE);
		st25r3916_emul_irq_reassert(chip->emul, IRQ_TXE, 4U * ST25R3916_IRQ_MAX_READS);
		raise_in(0, chip, IRQ_RXE, K_MSEC(10));
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(500), &seen), "%s",
			   chip->name);
		zassert_equal(seen, IRQ_RXE, "%s: seen %08x", chip->name, seen);
		zassert_true(frames_since(chip, base) > ST25R3916_IRQ_MAX_READS, "%s", chip->name);

		/* Without the wanted one: a timeout, not a fault; the reads stay bounded. */
		zassert_ok(st25r3916_irq_clear(chip->dev));
		base = st25r3916_emul_frame_count(chip->emul);
		st25r3916_emul_irq_raise(chip->emul, IRQ_TXE);
		st25r3916_emul_irq_reassert(chip->emul, IRQ_TXE, UINT32_MAX);
		seen = UNTOUCHED;
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(30), &seen), -EAGAIN,
			      "%s", chip->name);
		zassert_equal(seen, UNTOUCHED);
		reads = frames_since(chip, base);
		zassert_true(reads <= ST25R3916_IRQ_MAX_READS +
					      (30U * USEC_PER_MSEC / ST25R3916_IRQ_REREAD_US) + 2U,
			     "%s: %u reads, a spin", chip->name, reads);
		st25r3916_emul_irq_reassert(chip->emul, 0U, 0U);
		zassert_ok(st25r3916_irq_clear(chip->dev));
		zassert_equal(st25r3916_emul_irq_pin_get(chip->emul), 0);
	}
}

/*
 * A pin that stays high while every read of the status registers finds
 * nothing does not follow the chip: the pin goes low once the bits that raised
 * it are read (DS13541 section 4.3.1). After ST25R3916_IRQ_STUCK_MS of that
 * the wait reports -EIO, also when the time is spread over many short waits,
 * as a listen loop makes them (finding 16).
 */
TEST_BUS(st25r3916_irq, test_wait_fails_on_a_pin_high_with_nothing_read)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = UNTOUCHED;
		int64_t start;
		int64_t took;
		int ret;

		irq_start(chip, IRQ_RXE);
		st25r3916_emul_irq_pin_stuck(chip->emul, true);
		start = k_uptime_get();
		ret = st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(ST25R3916_IRQ_STUCK_MS + 500),
					 &seen);
		took = k_uptime_get() - start;
		zassert_equal(ret, -EIO, "%s: %d", chip->name, ret);
		zassert_equal(seen, UNTOUCHED);
		zassert_true(took >= ST25R3916_IRQ_STUCK_MS, "%s: after %lld ms", chip->name, took);
		zassert_true(took < ST25R3916_IRQ_STUCK_MS + 10 + 2 * test_tick_ms(),
			     "%s: after %lld ms", chip->name, took);
		st25r3916_emul_irq_pin_stuck(chip->emul, false);

		/* The pin low again ends the episode: the next wait is a plain timeout. */
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(5), &seen), -EAGAIN,
			      "%s", chip->name);

		/* The same time in short waits, each a timeout until the episode is long enough. */
		st25r3916_emul_irq_pin_stuck(chip->emul, true);
		start = k_uptime_get();
		do {
			ret = st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(100), &seen);
		} while ((ret == -EAGAIN) && (k_uptime_get() - start < 2 * ST25R3916_IRQ_STUCK_MS));
		took = k_uptime_get() - start;
		zassert_equal(ret, -EIO, "%s: %d after %lld ms", chip->name, ret, took);
		zassert_true(took < ST25R3916_IRQ_STUCK_MS + 10 + 2 * test_tick_ms(),
			     "%s: after %lld ms", chip->name, took);
		st25r3916_emul_irq_pin_stuck(chip->emul, false);
		zassert_equal(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(5), &seen), -EAGAIN);
	}
}

/*
 * A source that sets again at every read keeps the pin high with bits found:
 * the chip behaves (DS13541 section 4.3.1), so past ST25R3916_IRQ_STUCK_MS the
 * wait still reads on and ends with -EAGAIN (R-9).
 */
TEST_BUS(st25r3916_irq, test_wait_reads_on_past_the_cap_while_bits_are_found)
{
	const struct test_chip *chip = &test_chip_b;
	uint32_t seen = UNTOUCHED;

	irq_start(chip, IRQ_RXE | IRQ_TXE);
	st25r3916_emul_irq_raise(chip->emul, IRQ_TXE);
	st25r3916_emul_irq_reassert(chip->emul, IRQ_TXE, UINT32_MAX);
	zassert_equal(
		st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(ST25R3916_IRQ_STUCK_MS + 200), &seen),
		-EAGAIN);
	zassert_equal(seen, UNTOUCHED);
	st25r3916_emul_irq_reassert(chip->emul, 0U, 0U);
	zassert_ok(st25r3916_irq_clear(chip->dev));
}

TEST_BUS(st25r3916_irq, test_wait_with_k_forever)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;

		irq_start(chip, IRQ_GPE);
		raise_in(0, chip, IRQ_GPE, K_MSEC(20));
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_GPE, K_FOREVER, &seen), "%s",
			   chip->name);
		zassert_equal(seen, IRQ_GPE, "%s: seen %08x", chip->name, seen);
	}
}

TEST_BUS(st25r3916_irq, test_wait_survives_many_separate_unrelated_interrupts)
{
	/*
	 * The limit of ST25R3916_IRQ_MAX_READS is on reads in a row with the
	 * pin still high (st25r3916_irq.h). Separate episodes of an interrupt
	 * nobody waits for, each read once and gone, are no stuck pin.
	 */
	const unsigned int episodes = ST25R3916_IRQ_MAX_READS + 2;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t seen = 0;
		uint32_t base = irq_start(chip, IRQ_RXE | IRQ_TXE);

		series.emul = chip->emul;
		series.each = IRQ_RXE;
		series.last = IRQ_TXE;
		series.left = episodes;
		k_timer_start(&series_timer, K_MSEC(1), K_MSEC(1));

		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_TXE, K_MSEC(2000), &seen), "%s",
			   chip->name);
		k_timer_stop(&series_timer);
		zassert_equal(seen, IRQ_TXE, "%s: seen %08x", chip->name, seen);
		zassert_true(frames_since(chip, base) > ST25R3916_IRQ_MAX_READS,
			     "%s: only %u reads", chip->name, frames_since(chip, base));
		/* The unrelated one stays collected. */
		zassert_ok(st25r3916_irq_wait(chip->dev, IRQ_RXE, K_NO_WAIT, &seen));
	}
}

TEST_BUS(st25r3916_irq, test_wait_never_returns_a_reserved_bit)
{
	/*
	 * Reserved: bit 0 of the Main and bit 2 of the Passive target interrupt
	 * registers on both chips, bit 0 of Error and wake-up on the ST25R3916B
	 * (DS12484 and DS13541 Tables 62, 64, 65). Set in the chip, they are
	 * never reported, even to a wait that names every bit.
	 */
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		const uint32_t reserved = ~test_all_irqs(chip);
		uint32_t seen = UNTOUCHED;
		uint32_t base = irq_start(chip, UINT32_MAX);

		/* Alone: read (the pin goes high for them), dropped, nothing to return. */
		st25r3916_emul_irq_raise(chip->emul, reserved);
		zassert_equal(st25r3916_irq_wait(chip->dev, UINT32_MAX, K_MSEC(20), &seen), -EAGAIN,
			      "%s: seen %08x", chip->name, seen);
		zassert_equal(seen, UNTOUCHED);
		zassert_true(frames_since(chip, base) >= 1, "%s: not read", chip->name);

		/* With a real one: only the real one. */
		st25r3916_emul_irq_raise(chip->emul, reserved | IRQ_GPE);
		zassert_ok(st25r3916_irq_wait(chip->dev, UINT32_MAX, K_MSEC(100), &seen));
		zassert_equal(seen, IRQ_GPE, "%s: seen %08x", chip->name, seen);
		zassert_equal(st25r3916_irq_wait(chip->dev, UINT32_MAX, K_NO_WAIT, &seen), -EAGAIN,
			      "%s: seen %08x", chip->name, seen);
	}
}

TEST_BUS(st25r3916_irq, test_wait_never_times_out_early)
{
	/*
	 * A wait of N ms returns -EAGAIN only after N ms (st25r3916_irq.h). The
	 * call starts just before a tick boundary, so a deadline counted from
	 * the last tick would be almost a tick short. Variants: a semaphore
	 * left given by an edge before the call, and an edge whose wake-up
	 * lands on the tick the short deadline would end on.
	 */
	const uint32_t wait_ms = 20;
	const uint32_t wait_ticks = k_ms_to_ticks_ceil32(wait_ms);
	const uint32_t tick_us = k_ticks_to_us_floor32(1);

	zassert_true(wait_ticks >= 2, "the edge needs a tick before the deadline");

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		for (unsigned int variant = 0; variant < 4; variant++) {
			const bool stale = (variant & 1U) != 0;
			const bool edge_at_deadline = (variant & 2U) != 0;
			uint32_t seen = UNTOUCHED;
			uint32_t start;
			uint64_t took_us;

			irq_start(chip, IRQ_RXE);
			if (stale) {
				pin_pulse(chip->emul);
			}

			/* On a tick boundary, then to just before the next one. */
			k_sleep(K_TICKS(1));
			k_busy_wait(tick_us - 1);

			if (edge_at_deadline) {
				pulse_emul = chip->emul;
				k_timer_start(&pulse_timer, K_TICKS(wait_ticks - 1), K_NO_WAIT);
			}

			start = k_cycle_get_32();
			zassert_equal(
				st25r3916_irq_wait(chip->dev, IRQ_RXE, K_MSEC(wait_ms), &seen),
				-EAGAIN, "%s, variant %u", chip->name, variant);
			took_us = k_cyc_to_us_floor64(k_cycle_get_32() - start);
			k_timer_stop(&pulse_timer);

			zassert_equal(seen, UNTOUCHED);
			zassert_true(took_us >= wait_ms * 1000U,
				     "%s, variant %u: -EAGAIN after %llu us, want %u ms",
				     chip->name, variant, took_us, wait_ms);
		}
	}
}

ZTEST_SUITE(st25r3916_irq, NULL, test_setup, test_before, irq_after, NULL);
