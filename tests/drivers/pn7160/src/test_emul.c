/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.2-4.2.5, 4.3.2-4.3.6, 5.4.7, 6.2, 6.3.1, 13.2.1,
 *          Tables 7, 35-38, 98; NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.1, 11.1.2.1,
 *          15.2.1, Table 36
 */

/*
 * The emulated PN7160 on its own, on its buses, with the test driving the
 * pins: its framing and timing must be the documents' before it can judge
 * the driver. Runs on the nodes whose driver is never initialised.
 */

#include <string.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/compat.h>

#include "chip_test.h"

static const struct i2c_dt_spec i2c = I2C_DT_SPEC_GET(DT_NODELABEL(pn7160_i2c_raw));
static const struct spi_dt_spec spi =
	SPI_DT_SPEC_GET(DT_NODELABEL(pn7160_spi_raw), SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8));

/* CORE_RESET_CMD Reset Configuration and its response. NCI 2.0 Table 5. */
static const uint8_t reset_cmd[] = {0x20U, 0x00U, 0x01U, 0x01U};
/* CORE_RESET_NTF: trigger 2, configuration reset, NCI 2.0, NXP 0x04, 4 bytes 61 12 50 05. */
static const uint8_t reset_ntf[] = {0x60U, 0x00U, 0x09U, 0x02U, 0x01U, 0x20U,
				    0x04U, 0x04U, 0x61U, 0x12U, 0x50U, 0x05U};

static void before(void *f)
{
	ARG_UNUSED(f);
	chip_before();
}

static void pins_setup(const struct chip *c)
{
	zassert_ok(gpio_pin_configure_dt(&c->ven, GPIO_OUTPUT_INACTIVE));
	zassert_ok(gpio_pin_configure_dt(&c->dwl, GPIO_OUTPUT_INACTIVE));
	zassert_ok(gpio_pin_configure_dt(&c->irq, GPIO_INPUT));
	pn7160_emul_restart(c->emul);
}

static void ven_pulse(const struct chip *c, uint32_t low_us)
{
	zassert_ok(gpio_pin_set_dt(&c->ven, 0));
	k_busy_wait(low_us);
	zassert_ok(gpio_pin_set_dt(&c->ven, 1));
}

static void i2c_expect(const uint8_t *want, size_t len)
{
	uint8_t buf[16];

	zassert_ok(i2c_read_dt(&i2c, buf, len));
	zassert_mem_equal(buf, want, len);
}

/* UM11495 section 4.2: I2C framing, NACK, split read, IRQ; data sheet Table 36: VEN, tboot. */
ZTEST(pn7160_emul, test_emul_i2c)
{
	static const uint8_t rsp[] = {0x40U, 0x00U, 0x01U, 0x00U};
	struct chip *c = &chip_i2c_raw;
	struct pn7160_emul_stats s;
	uint8_t buf[4];

	pins_setup(c);
	/* Hard Power Down: no answer. */
	zassert_not_equal(i2c_write_dt(&i2c, reset_cmd, sizeof(reset_cmd)), 0);
	pn7160_emul_stats_get(c->emul, &s);
	zassert_equal(s.traffic_in_hpd, 1U);
	pn7160_emul_restart(c->emul);

	ven_pulse(c, 20U);
	/* Before tboot the chip NACKs. */
	zassert_not_equal(i2c_write_dt(&i2c, reset_cmd, sizeof(reset_cmd)), 0);
	k_busy_wait(2600U);
	zassert_ok(i2c_write_dt(&i2c, reset_cmd, sizeof(reset_cmd)));
	zassert_equal(gpio_pin_get_dt(&c->irq), 1, "IRQ not active with a response waiting");
	/* Split read: header, IRQ still active, then the payload. Section 4.2.5. */
	i2c_expect(rsp, 3U);
	zassert_equal(gpio_pin_get_dt(&c->irq), 1);
	i2c_expect(&rsp[3], 1U);
	/* IRQ fell and rose again for the notification. Section 4.2.4. */
	zassert_equal(gpio_pin_get_dt(&c->irq), 1);
	i2c_expect(reset_ntf, sizeof(reset_ntf));
	zassert_equal(gpio_pin_get_dt(&c->irq), 0);
	pn7160_emul_stats_get(c->emul, &s);
	zassert_equal(s.irq_rises, 2U);
	zassert_equal(s.ven_pulses, 1U);
	zassert_true(s.ven_low_min_us >= 20U);

	/* A read with nothing waiting gives zeros, and is counted. Figure 17. */
	zassert_ok(i2c_read_dt(&i2c, buf, 3U));
	zassert_equal(buf[0], 0U);
	{
		struct nfcs_nci_emul_stats ns;

		nfcs_nci_emul_stats_get(chip_nci(c), &ns);
		zassert_equal(ns.read_while_idle, 1U);
		zassert_equal(ns.writes_not_ready, 1U);
	}

	/* A refused write is NACKed. Section 4.2.3. */
	nfcs_nci_emul_refuse(chip_nci(c), 1U);
	zassert_not_equal(i2c_write_dt(&i2c, reset_cmd, sizeof(reset_cmd)), 0);
}

/* UM11495 section 13.2.1: DWL_REQ high at a reset enters download mode; NCI is not answered. */
ZTEST(pn7160_emul, test_emul_download_mode)
{
	struct chip *c = &chip_i2c_raw;
	struct pn7160_emul_stats s;

	pins_setup(c);
	zassert_ok(gpio_pin_set_dt(&c->dwl, 1));
	ven_pulse(c, 20U);
	k_busy_wait(2600U);
	zassert_true(pn7160_emul_download(c->emul));
	zassert_ok(i2c_write_dt(&i2c, reset_cmd, sizeof(reset_cmd)));
	k_busy_wait(100U);
	zassert_equal(gpio_pin_get_dt(&c->irq), 0, "answered in download mode");
	pn7160_emul_stats_get(c->emul, &s);
	zassert_equal(s.dwl_high_at_reset, 1U);

	/* Out of it: DWL_REQ low and a VEN pulse. A short pulse is flagged. */
	zassert_ok(gpio_pin_set_dt(&c->dwl, 0));
	ven_pulse(c, 2U);
	zassert_false(pn7160_emul_download(c->emul));
	pn7160_emul_stats_get(c->emul, &s);
	zassert_equal(s.ven_short_pulses, 1U);
}

/*
 * UM11495 sections 5.4.7, 6.3.1: two-octet configuration tags with their
 * Table 98 defaults, and NCI_PROPRIETARY_ACT.
 */
ZTEST(pn7160_emul, test_emul_vendor_commands)
{
	static const uint8_t init_cmd[] = {0x20U, 0x01U, 0x02U, 0x00U, 0x00U};
	static const uint8_t prop_act[] = {0x2FU, 0x02U, 0x00U};
	static const uint8_t prop_rsp[] = {0x4FU, 0x02U, 0x05U, 0x00U, 0x01U, 0x02U, 0x03U, 0x04U};
	/* CORE_GET_CONFIG_CMD for CLOCK_SEL_CFG; its response, default 0x08. */
	static const uint8_t get_cmd[] = {0x20U, 0x03U, 0x03U, 0x01U, 0xA0U, 0x03U};
	static const uint8_t get_rsp[] = {0x40U, 0x03U, 0x06U, 0x00U, 0x01U,
					  0xA0U, 0x03U, 0x01U, 0x08U};
	/* CORE_SET_CONFIG_CMD CLOCK_SEL_CFG = 0x00, and its response. */
	static const uint8_t set_cmd[] = {0x20U, 0x02U, 0x05U, 0x01U, 0xA0U, 0x03U, 0x01U, 0x00U};
	static const uint8_t set_rsp[] = {0x40U, 0x02U, 0x02U, 0x00U, 0x00U};
	struct chip *c = &chip_i2c_raw;
	uint8_t buf[32];
	struct nfcs_nci_emul_stats s;

	pins_setup(c);
	ven_pulse(c, 20U);
	k_busy_wait(2600U);
	zassert_ok(i2c_write_dt(&i2c, reset_cmd, sizeof(reset_cmd)));
	zassert_ok(i2c_read_dt(&i2c, buf, 4U));
	zassert_ok(i2c_read_dt(&i2c, buf, sizeof(reset_ntf)));
	zassert_ok(i2c_write_dt(&i2c, init_cmd, sizeof(init_cmd)));
	zassert_ok(i2c_read_dt(&i2c, buf, 3U));
	zassert_ok(i2c_read_dt(&i2c, buf, buf[2]));
	/* Interfaces 01 02 03 80. UM11495 Table 13, Table 18. */
	zassert_equal(buf[13], 4U);
	zassert_equal(buf[20], 0x80U);

	zassert_ok(i2c_write_dt(&i2c, prop_act, sizeof(prop_act)));
	i2c_expect(prop_rsp, sizeof(prop_rsp));
	zassert_ok(i2c_write_dt(&i2c, get_cmd, sizeof(get_cmd)));
	i2c_expect(get_rsp, sizeof(get_rsp));
	zassert_ok(i2c_write_dt(&i2c, set_cmd, sizeof(set_cmd)));
	i2c_expect(set_rsp, sizeof(set_rsp));
	nfcs_nci_emul_stats_get(chip_nci(c), &s);
	zassert_equal(s.cfg_sets, 1U);
	zassert_equal(s.violations, 0U, "%s", nfcs_nci_emul_violation(chip_nci(c)));

	/* Non-volatile: kept over VEN. */
	ven_pulse(c, 20U);
	zassert_ok(nfcs_nci_emul_cfg_get(chip_nci(c), PN7160_EMUL_TAG_CLOCK_SEL, buf, sizeof(buf),
					 &(size_t){0}));
	zassert_equal(buf[0], 0x00U);
}

/* Chip select held and the bus kept, one configuration for the whole frame. */
static struct spi_config spi_held;

static int spi_xfer(const uint8_t *tx, uint8_t *rx, size_t len, bool hold)
{
	struct spi_buf txb = {.buf = (void *)tx, .len = len};
	struct spi_buf rxb = {.buf = rx, .len = len};
	struct spi_buf_set txs = {.buffers = &txb, .count = 1};
	struct spi_buf_set rxs = {.buffers = &rxb, .count = 1};

	spi_held = spi.config;
	spi_held.operation |= SPI_HOLD_ON_CS | SPI_LOCK_ON;
	return spi_transceive(spi.bus, hold ? &spi_held : &spi.config, &txs, &rxs);
}

/* The rest of a held frame, on the configuration that holds it, then the bus given back. */
static int spi_xfer_held_end(const uint8_t *tx, uint8_t *rx, size_t len)
{
	struct spi_buf txb = {.buf = (void *)tx, .len = len};
	struct spi_buf rxb = {.buf = rx, .len = len};
	struct spi_buf_set txs = {.buffers = &txb, .count = 1};
	struct spi_buf_set rxs = {.buffers = &rxb, .count = 1};
	int ret = spi_transceive(spi.bus, &spi_held, &txs, &rxs);

	(void)spi_release(spi.bus, &spi_held);
	return ret;
}

/* UM11495 section 4.3: direction byte, MISO idle, not-ready, held split read, discard. */
ZTEST(pn7160_emul, test_emul_spi)
{
	struct chip *c = &chip_spi_raw;
	struct pn7160_emul_stats s;
	uint8_t tx[16] = {0};
	uint8_t rx[16];

	pins_setup(c);
	ven_pulse(c, 20U);
	k_busy_wait(2600U);

	/* Write: a byte with bit 7 clear, then the packet; MISO 0xFF. Section 4.3.3. */
	tx[0] = 0x00U;
	memcpy(&tx[1], reset_cmd, sizeof(reset_cmd));
	zassert_ok(spi_xfer(tx, rx, 1U + sizeof(reset_cmd), false));
	zassert_equal(rx[0], 0xFFU);
	zassert_equal(gpio_pin_get_dt(&c->irq), 1);

	/* Read held over two transfers, one 0xFF direction byte. Section 4.3.5. */
	memset(tx, 0, sizeof(tx));
	tx[0] = 0xFFU;
	zassert_ok(spi_xfer(tx, rx, 4U, true));
	zassert_equal(rx[0], 0xFFU);
	zassert_equal(rx[1], 0x40U);
	zassert_equal(rx[3], 0x01U);
	zassert_equal(gpio_pin_get_dt(&c->irq), 1);
	memset(tx, 0, sizeof(tx));
	zassert_ok(spi_xfer_held_end(tx, rx, 1U));
	zassert_equal(rx[0], 0x00U, "Status byte");
	/* The notification, read whole in one frame. Section 4.3.4. */
	tx[0] = 0xFFU;
	zassert_ok(spi_xfer(tx, rx, 1U + sizeof(reset_ntf), false));
	zassert_mem_equal(&rx[1], reset_ntf, sizeof(reset_ntf));
	zassert_equal(gpio_pin_get_dt(&c->irq), 0);

	/* A refused write: the first MISO byte is not 0xFF. Section 4.3.3. */
	nfcs_nci_emul_refuse(chip_nci(c), 1U);
	tx[0] = 0x00U;
	memcpy(&tx[1], reset_cmd, sizeof(reset_cmd));
	zassert_ok(spi_xfer(tx, rx, 1U + sizeof(reset_cmd), false));
	zassert_not_equal(rx[0], 0xFFU);

	/* Any other first byte: the frame is discarded. Section 4.3.6. */
	tx[0] = 0x80U;
	zassert_ok(spi_xfer(tx, rx, 1U + sizeof(reset_cmd), false));
	pn7160_emul_stats_get(c->emul, &s);
	zassert_equal(s.spi_discarded, 1U);
	zassert_equal(s.spi_split_reads, 1U);
	zassert_equal(s.spi_bad_config, 0U);
	zassert_false(nfcs_nci_emul_pending(chip_nci(c)), "a discarded frame was taken");
}

ZTEST_SUITE(pn7160_emul, NULL, NULL, before, NULL, NULL);
