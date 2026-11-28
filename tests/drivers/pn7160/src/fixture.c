/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 section 6.2, Table 35
 */

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>

#include "chip_test.h"
#include "log_capture.h"

static void chip_restart(const struct nci_target *t)
{
	const struct chip *c = CONTAINER_OF(t, const struct chip, t);

	pn7160_emul_restart(c->emul);
}

static void chip_fail_next_read(const struct nci_target *t)
{
	const struct chip *c = CONTAINER_OF(t, const struct chip, t);

	/* The header goes through, the payload read fails: a fault in the middle of a packet. */
	pn7160_emul_fail_read(c->emul, 1U, 1U);
}

#define CHIP_DEFINE(var, label, on_spi)                                                            \
	struct chip var = {                                                                        \
		.t =                                                                               \
			{                                                                          \
				.name = #label,                                                    \
				.dev = DEVICE_DT_GET(DT_NODELABEL(label)),                         \
				.desc = &pn7160_desc,                                              \
				.restart = chip_restart,                                           \
				.fail_next_read = chip_fail_next_read,                             \
				.mfr_min = PN7160_MFR_INFO_LEN,                                    \
			},                                                                         \
		.emul = EMUL_DT_GET(DT_NODELABEL(label)),                                          \
		.irq = GPIO_DT_SPEC_GET(DT_NODELABEL(label), irq_gpios),                           \
		.ven = GPIO_DT_SPEC_GET(DT_NODELABEL(label), ven_gpios),                           \
		.dwl = GPIO_DT_SPEC_GET_OR(DT_NODELABEL(label), dwl_req_gpios, {0}),               \
		.spi = (on_spi),                                                                   \
	}

CHIP_DEFINE(chip_i2c, pn7160_i2c, false);
CHIP_DEFINE(chip_spi, pn7160_spi, true);
CHIP_DEFINE(chip_i2c_cfg, pn7160_i2c_cfg, false);
CHIP_DEFINE(chip_spi_cfg, pn7160_spi_cfg, true);
CHIP_DEFINE(chip_i2c_pll, pn7160_i2c_pll, false);
CHIP_DEFINE(chip_spi_pll, pn7160_spi_pll, true);
CHIP_DEFINE(chip_spi_3v3, pn7160_spi_3v3, true);
CHIP_DEFINE(chip_spi_5v, pn7160_spi_5v, true);
CHIP_DEFINE(chip_spi_stby, pn7160_spi_stby, true);
CHIP_DEFINE(chip_spi_det, pn7160_spi_det, true);
CHIP_DEFINE(chip_spi_nostby, pn7160_spi_nostby, true);
CHIP_DEFINE(chip_i2c_raw, pn7160_i2c_raw, false);
CHIP_DEFINE(chip_spi_raw, pn7160_spi_raw, true);

struct chip *const main_chips[2] = {&chip_i2c, &chip_spi};
struct chip *const cfg_chips[2] = {&chip_i2c_cfg, &chip_spi_cfg};
struct chip *const pll_chips[2] = {&chip_i2c_pll, &chip_spi_pll};
struct chip *const all_driver_chips[6] = {&chip_i2c,     &chip_spi,     &chip_i2c_cfg,
					  &chip_spi_cfg, &chip_i2c_pll, &chip_spi_pll};
struct chip *const vdd_chips[5] = {&chip_spi_3v3, &chip_spi_5v, &chip_spi_stby, &chip_spi_det,
				   &chip_spi_nostby};
static struct chip *const raw_chips[2] = {&chip_i2c_raw, &chip_spi_raw};

/* The core suite runs on the PN7160 on each bus. */
const struct nci_target *const nci_targets[NCI_TARGET_COUNT] = {&chip_i2c.t, &chip_spi.t};
int nci_cmd_before_init[NCI_TARGET_COUNT];

void chip_before(void)
{
	nci_fixture_before();
	ARRAY_FOR_EACH(all_driver_chips, _k) {
		struct chip *c = all_driver_chips[_k];

		pn7160_emul_restart(c->emul);
		nfcs_nci_abort_clear(c->t.dev);
	}
	ARRAY_FOR_EACH(vdd_chips, _k) {
		struct chip *c = vdd_chips[_k];

		pn7160_emul_restart(c->emul);
		nfcs_nci_abort_clear(c->t.dev);
	}
	ARRAY_FOR_EACH(raw_chips, _k) {
		struct chip *c = raw_chips[_k];

		pn7160_emul_restart(c->emul);
	}
	log_capture_clear();
}

void chip_assert_clean(const struct chip *c)
{
	struct pn7160_emul_stats s;

	nci_test_assert_clean(&c->t);
	pn7160_emul_stats_get(c->emul, &s);
	zassert_equal(s.traffic_in_hpd, 0U, "%s: %u transfers in Hard Power Down", c->t.name,
		      s.traffic_in_hpd);
	zassert_equal(s.ven_short_pulses, 0U, "%s: VEN pulse shorter than 10 us", c->t.name);
	zassert_equal(s.dwl_high_at_reset, 0U, "%s: reset with DWL_REQ high", c->t.name);
	zassert_equal(s.i2c_mixed, 0U);
	zassert_equal(s.spi_bad_config, 0U, "%s: SPI configuration not the chip's", c->t.name);
	zassert_equal(s.spi_discarded, 0U, "%s: SPI frames discarded", c->t.name);
	zassert_equal(s.spi_read_cut, 0U, "%s: SPI read frames cut", c->t.name);
	zassert_equal(s.spi_hold_unlocked, 0U, "%s: SPI chip select held without the bus lock",
		      c->t.name);
	zassert_equal(s.overreads, 0U, "%s: %u bytes read past a packet", c->t.name, s.overreads);
}

/*
 * Before the first test, after every driver's init: the emulators' view of
 * VEN at boot, the core's answer before any init; with runtime PM, the
 * references the tests run under.
 */
static int fixture_init(void)
{
	ARRAY_FOR_EACH(all_driver_chips, _k) {
		struct chip *c = all_driver_chips[_k];

		c->t.emul = pn7160_emul_nci(c->emul);
		c->ven_at_boot = pn7160_emul_ven(c->emul);
	}
	ARRAY_FOR_EACH(vdd_chips, _k) {
		struct chip *c = vdd_chips[_k];

		c->t.emul = pn7160_emul_nci(c->emul);
		c->ven_at_boot = pn7160_emul_ven(c->emul);
	}
	ARRAY_FOR_EACH(raw_chips, _k) {
		struct chip *c = raw_chips[_k];

		c->t.emul = pn7160_emul_nci(c->emul);
	}
	for (size_t i = 0; i < NCI_TARGET_COUNT; i++) {
		uint8_t rsp[4];
		size_t len;

		nci_cmd_before_init[i] = nci_test_cmd(nci_targets[i], rsp, sizeof(rsp), &len);
	}
#ifdef CONFIG_PM_DEVICE_RUNTIME
	ARRAY_FOR_EACH(all_driver_chips, _k) {
		struct chip *c = all_driver_chips[_k];

		(void)pm_device_runtime_get(c->t.dev);
	}
	ARRAY_FOR_EACH(vdd_chips, _k) {
		struct chip *c = vdd_chips[_k];

		(void)pm_device_runtime_get(c->t.dev);
	}
#endif

	return 0;
}

SYS_INIT(fixture_init, APPLICATION, 99);
