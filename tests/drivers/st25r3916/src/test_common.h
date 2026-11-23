/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.5
 */

/** @file Fixture shared by the ST25R3916 chip layer suites. */

#ifndef NFC_STACK_TEST_ST25R3916_COMMON_H_
#define NFC_STACK_TEST_ST25R3916_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/ztest.h>

#include "st25r3916_bus.h"
#include "st25r3916_emul.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

/** One emulated chip and the driver instance on it. */
struct test_chip {
	const char *name;
	const struct device *dev;
	const struct emul *emul;
	/** The node's IRQ pin, from devicetree. */
	struct gpio_dt_spec irq;
	/** IC type code the chip reports. */
	uint8_t ic_type;
	/** Whole IC identity byte after power-up. */
	uint8_t identity;
	/** The node says st,supply-mode = "3v3". */
	bool supply_3v3;
	/** The node has st,strong-io-drive. */
	bool strong_io_drive;
};

/** The ST25R3916 (DS12484), initialised at boot. */
extern const struct test_chip test_chip_a;
/** The ST25R3916B (DS13541), initialised at boot. */
extern const struct test_chip test_chip_b;
/** A ST25R3916 whose device init is deferred: tests run it with device_init(). */
extern const struct test_chip test_chip_a_deferred;
/** A ST25R3916B whose device init is deferred. */
extern const struct test_chip test_chip_b_deferred;
/** A ST25R3916 whose deferred init is run with an oscillator that never starts. */
extern const struct test_chip test_chip_a_deferred_osc;
/** A ST25R3916B whose deferred init is run with an oscillator that never starts. */
extern const struct test_chip test_chip_b_deferred_osc;

/** The two chips initialised at boot, for tests that run the same steps on each. */
extern const struct test_chip *const test_chips[2];
/** Every emulated chip: test_chips first, in the same order, then the deferred ones. */
extern const struct test_chip *const test_all_chips[6];

/** What an emulator held when the first suite started, before any test ran. */
struct test_boot_state {
	uint32_t violations;
	const char *reason;
	uint32_t frames;
	uint8_t identity;
	uint8_t operation_control;
	uint8_t auxiliary_display;
	uint8_t io_configuration_1;
	uint8_t io_configuration_2;
	/** Mask registers 16h to 19h. */
	uint8_t masks[4];
	uint8_t regulator_display;
	uint8_t aws_time_6;
	bool power_on_test_write_done;
	/** Adjust regulators and Trigger RC calibration are in the command log. */
	bool adjust_regulators_seen;
	bool rc_calibration_seen;
	bool cmd_running;
};

/** Per entry of test_all_chips: the state the boot left behind. */
extern struct test_boot_state test_boot[6];

/** Suite setup: records the state the boot left behind, once. */
void *test_setup(void);
/** Before each test: every emulator back to power-up state, no violation expected. */
void test_before(void *fixture);
/** After each test: clears the expectations and any injected bus failure. */
void test_after(void *fixture);

/**
 * The running test causes exactly @p count violations on @p chip on purpose.
 * Every chip not named expects none.
 */
void test_expect_violations(const struct test_chip *chip, uint32_t count);

/**
 * Checks that every emulator counted exactly the violations the test
 * expects: zero unless test_expect_violations() said otherwise. TEST_BUS()
 * calls it at the end of every test body: a ztest after-hook cannot fail a
 * test.
 */
void test_check_violations(void);

/** Formats bytes as hex for a failure message; four results stay valid at once. */
const char *test_hex(const uint8_t *buf, size_t len);

/**
 * Asserts one logged frame: it is @p frame_len bytes long and starts with the
 * @p len bytes of @p expect. Bytes past @p len are clock-only and not checked.
 */
void test_expect_frame(const struct test_chip *chip, size_t back, const uint8_t *expect, size_t len,
		       size_t frame_len);

/** Asserts how many frames the chip has received since the test started. */
void test_expect_frames(const struct test_chip *chip, uint32_t count);

/** Puts the emulated chip in Ready mode directly, so FIFO and PT memory frames are legal. */
void test_enable_oscillator(const struct test_chip *chip);

/** Reads a register of the emulator through the back door, without side effects. */
uint8_t test_emul_reg(const struct test_chip *chip, uint16_t reg);

/** Whether the chip is the ST25R3916B. */
bool test_chip_is_b(const struct test_chip *chip);

/**
 * Interrupt word of every mask bit the chip has: the bits that are not RFU in
 * mask registers 16h to 19h. DS12484 Tables 58-61; DS13541 Tables 58-61.
 */
uint32_t test_all_irqs(const struct test_chip *chip);

/** Asserts that exactly the interrupts of @p enabled are unmasked, and RFU mask bits are 0. */
void test_expect_enabled_irqs(const struct test_chip *chip, uint32_t enabled);

/**
 * Bits of IO configuration register 2 the contract of st25r3916_pm_action()
 * sets from devicetree: the supply mode (sup3V) and the I/O drive strength
 * (io_drv_lvl). DS12484 Table 20; DS13541 Table 21. The contract says nothing
 * about the other bits, so the tests do not check them.
 */
#define TEST_IO_CONFIGURATION_2_DT_BITS (ST25R3916_BIT_SUP3V | ST25R3916_BIT_IO_DRV_LVL)

/**
 * Value of the TEST_IO_CONFIGURATION_2_DT_BITS the node's devicetree asks for:
 * sup3V for "3v3" and io_drv_lvl for st,strong-io-drive.
 */
uint8_t test_io_configuration_2(const struct test_chip *chip);

/**
 * Bits of IO configuration register 1 the contract switches off: the MCU_CLK
 * output (out_cl) and its low-frequency clock (lf_clk_off). DS12484 Table 19;
 * DS13541 Table 20. The other bits are not in the contract and not checked.
 */
#define TEST_IO_CONFIGURATION_1_CLOCK_BITS (ST25R3916_FIELD_OUT_CL | ST25R3916_BIT_LF_CLK_OFF)

/**
 * Value of TEST_IO_CONFIGURATION_1_CLOCK_BITS with MCU_CLK off (out_cl = 11b)
 * and no low-frequency clock (lf_clk_off = 1). DS12484 Table 19; DS13541
 * Table 20.
 */
#define TEST_IO_CONFIGURATION_1_CLOCKS_OFF                                                         \
	(FIELD_PREP(ST25R3916_FIELD_OUT_CL, 3) | ST25R3916_BIT_LF_CLK_OFF)

/**
 * Asserts the bits of IO configuration registers 1 and 2 the contract sets in
 * TURN_ON: clocks off, and the supply mode and drive strength from devicetree.
 */
void test_expect_io_configuration(const struct test_chip *chip, uint8_t io1, uint8_t io2);

/**
 * Interrupts RESUME leaves enabled. The contract of st25r3916_pm_action() in
 * st25r3916_priv.h: RESUME "enables the oscillator-stable and command-finished
 * interrupts only".
 */
#define TEST_READY_IRQS (ST25R3916_IRQ_OSC | ST25R3916_IRQ_DCT)

/**
 * Asserts the state PM_DEVICE_ACTION_TURN_ON leaves: Power-down, IO
 * configuration from devicetree, every interrupt masked and none pending, and
 * on the ST25R3916 the power-on test write done.
 */
void test_expect_turned_on(const struct test_chip *chip);

/** Asserts Power-down mode with every interrupt masked: after SUSPEND or a failed RESUME. */
void test_expect_power_down(const struct test_chip *chip);

/**
 * Asserts Ready mode, nothing more: en alone in Operation control and the
 * oscillator stable. Where a failed SUSPEND must leave the chip.
 */
void test_expect_ready_mode(const struct test_chip *chip);

/**
 * Asserts Ready mode as RESUME leaves it: en alone in Operation control, the
 * oscillator stable, the two bring-up interrupts enabled and no other, no
 * command running, the Regulator display register at @p regulator_display
 * and, on the ST25R3916B, the RC calibration readout at @p rc_readout.
 */
void test_expect_ready(const struct test_chip *chip, uint8_t regulator_display, uint8_t rc_readout);

/** Whether @p cmd is among the commands the emulator logged since its reset. */
bool test_cmd_logged(const struct test_chip *chip, uint8_t cmd);

/** Milliseconds a k_timeout_t stands for. */
int64_t test_timeout_ms(k_timeout_t timeout);

/**
 * Length of one system tick in milliseconds, rounded up. Every timeout and
 * every k_uptime_get() reading is a whole number of ticks, so a measured time
 * may be off by up to this much each way from the real one.
 */
int64_t test_tick_ms(void);

/**
 * Sleeps until an emulator timer started just before with @p delay has
 * expired, whatever the tick rate: one tick more than @p delay. A relative
 * timeout expires on the tick after it has run its ticks, and so does the
 * sleep, so the extra tick puts the wake-up after the expiry.
 */
void test_sleep_past(k_timeout_t delay);

/** A frame that must be exactly these bytes. */
#define TEST_EXPECT_FRAME(chip, back, ...)                                                         \
	test_expect_frame(chip, back, (const uint8_t[]){__VA_ARGS__},                              \
			  sizeof((const uint8_t[]){__VA_ARGS__}),                                  \
			  sizeof((const uint8_t[]){__VA_ARGS__}))

/** A frame of @p frame_len bytes that starts with these bytes. */
#define TEST_EXPECT_FRAME_HEAD(chip, back, frame_len, ...)                                         \
	test_expect_frame(chip, back, (const uint8_t[]){__VA_ARGS__},                              \
			  sizeof((const uint8_t[]){__VA_ARGS__}), frame_len)

/** A ztest case that ends by checking the violation counters. */
#define TEST_BUS(suite, name)                                                                      \
	static void name##_body(void);                                                             \
	ZTEST(suite, name)                                                                         \
	{                                                                                          \
		name##_body();                                                                     \
		test_check_violations();                                                           \
	}                                                                                          \
	static void name##_body(void)

#endif /* NFC_STACK_TEST_ST25R3916_COMMON_H_ */
