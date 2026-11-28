/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Fixture of the PN7160 chip suite: the emulated chips and their driver instances. */

#ifndef NFC_STACK_TEST_PN7160_CHIP_TEST_H_
#define NFC_STACK_TEST_PN7160_CHIP_TEST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"
#include "nci_emul.h"
#include "nci_test.h"
#include "pn7160_emul.h"
#include "pn7160_priv.h"

/** One emulated chip and the driver instance on it. */
struct chip {
	/** As a target of the core suite; first member. */
	struct nci_target t;
	const struct emul *emul;
	struct gpio_dt_spec irq;
	struct gpio_dt_spec ven;
	struct gpio_dt_spec dwl;
	bool spi;
	/** VEN as the emulator saw it before any test ran. */
	bool ven_at_boot;
};

/** The chip the core suite and the chip tests use, on I2C and on SPI. */
extern struct chip chip_i2c;
extern struct chip chip_spi;
/** Crystal and supply configuration 2 named in devicetree. */
extern struct chip chip_i2c_cfg;
extern struct chip chip_spi_cfg;
/** A 26 MHz PLL clock named in devicetree. */
extern struct chip chip_i2c_pll;
extern struct chip chip_spi_pll;
/** SPI only: VDD(UP) of 3.3 V named, and of 5 V named with supply configuration 2. */
extern struct chip chip_spi_3v3;
extern struct chip chip_spi_5v;
/** SPI only: 2000 ms before Standby named (TO_BEFORE_STDBY_CFG), no DWL_REQ. */
extern struct chip chip_spi_stby;
/** SPI only: the low-power card detector and its poll settings declared (UM11495 Table 99). */
extern struct chip chip_spi_det;
/** SPI only: Standby kept off (nxp,standby-disable), no DWL_REQ. */
extern struct chip chip_spi_nostby;
/** Driver never initialised: the emulated chip alone on its bus. */
extern struct chip chip_i2c_raw;
extern struct chip chip_spi_raw;

extern struct chip *const main_chips[2];
extern struct chip *const cfg_chips[2];
extern struct chip *const pll_chips[2];
extern struct chip *const all_driver_chips[6];
/**
 * The chips with a supply voltage, the time before Standby, the detector
 * settings or Standby disabled named; not in the lists above.
 */
extern struct chip *const vdd_chips[5];

/** Restart the emulators of every driver chip, clear aborts and the log capture. */
void chip_before(void);

/** The core's emulated controller of @p c. */
static inline struct nfcs_nci_emul *chip_nci(const struct chip *c)
{
	return c->t.emul;
}

/** Every detector of the chip and of its NCI controller at zero. */
void chip_assert_clean(const struct chip *c);

#endif /* NFC_STACK_TEST_PN7160_CHIP_TEST_H_ */
