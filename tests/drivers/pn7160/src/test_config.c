/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 5.4.7, 6.4, 6.5, 11 (preamble), 11.2.1, Tables 97, 98, 99;
 * NXP PN7160 data sheet Rev 4.2 Table 20; NXP AN12988 Rev 1.6 section 7.5; NFC Forum NCI 2.0
 *          sections 1.11, 4.3, 7.1, Tables 11, 12
 */

/*
 * The clock and supply configuration of vendor_init() (pn7160_priv.h): read,
 * compare, write only what differs, then reset and initialise again (UM11495
 * chapter 11 preamble); the clock only with
 * CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include "chip_test.h"
#include "log_capture.h"

/* PMU_CFG default. UM11495 Table 98. */
static const uint8_t pmu_default[] = {0x11U, 0x01U, 0xC2U, 0xB2U, 0x00U, 0xDAU,
				      0x1EU, 0x14U, 0x00U, 0xD0U, 0x0CU};
/*
 * PLL_SETTING and DPLL_SETTING for a 26 MHz clock, UM11495 Table 98
 * (0x82A2520802E10130 and 0x01A3412002E20188), little endian on the wire
 * (NCI 2.0 section 1.11).
 */
static const uint8_t pll_26[] = {0x30U, 0x01U, 0xE1U, 0x02U, 0x08U, 0x52U, 0xA2U, 0x82U};
static const uint8_t dpll_26[] = {0x88U, 0x01U, 0xE2U, 0x02U, 0x20U, 0x41U, 0xA3U, 0x01U};
/* CLOCK_SEL_CFG bit 3: 1 XTAL, 0 PLL. UM11495 Table 98. */
#define CLOCK_SEL_XTAL 0x08U

/*
 * The contactless interface blocks of UM11495 Table 101 that CORE_GET_CONFIG_CMD
 * reads (DLMA_CTRL, DLMA_RSSI, DLMA_TX, REXT_RSSI_CFG, RFLD_CFG, NFCLD,
 * DPC_CONFIG), one command each at every initialisation. RF_TRANSITION_CFG (A00Dh)
 * is not one: the chip does not answer CORE_GET_CONFIG_CMD for it (Table 101, Note).
 */
#define RF_BLOCKS 7U

static void before(void *f)
{
	ARG_UNUSED(f);
	chip_before();
}

static void after(void *f)
{
	ARG_UNUSED(f);
	nci_test_abort_cancel();
}

static uint32_t cfg_sets(const struct chip *c)
{
	struct nfcs_nci_emul_stats s;

	nfcs_nci_emul_stats_get(chip_nci(c), &s);

	return s.cfg_sets;
}

static void get_param(const struct chip *c, uint16_t tag, uint8_t *buf, size_t cap, size_t *len)
{
	zassert_ok(nfcs_nci_emul_cfg_get(chip_nci(c), tag, buf, cap, len));
}

static size_t chip_warnings_with(const char *word)
{
	const char *const words[] = {word, NULL};

	return log_capture_find(LOG_LEVEL_WRN, "nfcs_l0_pn7160", word != NULL ? words : NULL);
}

/* Supply configuration 2 and a crystal, as the chip holds them by default: nothing written. */
ZTEST(pn7160_config, test_config_equal_nothing_written)
{
	ARRAY_FOR_EACH(cfg_chips, _k) {
		struct chip *c = cfg_chips[_k];

		nci_test_init(&c->t, NULL);
		zassert_equal(cfg_sets(c), 0U, "%s: %u configuration writes", c->t.name,
			      cfg_sets(c));
		/* One read per pass, and one for each contactless interface block. */
		zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x03U), 1U + RF_BLOCKS,
			      "%s: CORE_GET_CONFIG_CMD count", c->t.name);
		zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 1U,
			      "%s: a second reset with nothing written", c->t.name);
		chip_assert_clean(c);
	}
}

/*
 * PMU_CFG VUP field (bytes 2 and 3, bits 1-0) different: PMU_CFG written back
 * as read with only those fields changed, one CORE_SET_CONFIG_CMD, then reset,
 * initialisation and a check.
 */
ZTEST(pn7160_config, test_config_txldo_differs)
{
	ARRAY_FOR_EACH(cfg_chips, _k) {
		struct chip *c = cfg_chips[_k];

		uint8_t pmu[sizeof(pmu_default)];
		uint8_t want[sizeof(pmu_default)];
		uint8_t got[16];
		size_t len;

		memcpy(pmu, pmu_default, sizeof(pmu));
		/* Configuration 1 on and off, another DC/DC choice, another voltage code.
		 */
		pmu[2] = 0x41U;
		pmu[3] = 0xB1U;
		pmu[7] = 0x33U;
		zassert_ok(
			nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PMU, pmu, sizeof(pmu)));
		memcpy(want, pmu, sizeof(want));
		want[2] = 0x42U;
		want[3] = 0xB2U;

		nci_test_init(&c->t, NULL);
		zassert_equal(cfg_sets(c), 1U, "%s: %u configuration writes", c->t.name,
			      cfg_sets(c));
		get_param(c, PN7160_EMUL_TAG_PMU, got, sizeof(got), &len);
		zassert_equal(len, sizeof(want));
		zassert_mem_equal(got, want, sizeof(want), "%s: PMU_CFG written wrong", c->t.name);
		zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), PN7160_EMUL_TAG_CLOCK_SEL), 0U,
			      "%s: the clock was written with the supply", c->t.name);
		/* Second pass: reset, init, activation again, and the check. */
		zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U);
		zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x01U), 2U);
		zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0xFU, 0x02U), 2U);
		zassert_true(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x03U) >= 2U);
		/* Logged by name. */
		zassert_true(chip_warnings_with("PMU") >= 1U, "%s: write not logged by name",
			     c->t.name);
		chip_assert_clean(c);

		/* Once written, the next init writes nothing. */
		pn7160_emul_restart(c->emul);
		zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PMU, want,
						 sizeof(want)));
		nci_test_init(&c->t, NULL);
		zassert_equal(cfg_sets(c), 0U);
	}
}

/* The value does not stick: -EIO after the check of the second pass, one write only. */
ZTEST(pn7160_config, test_config_txldo_does_not_stick)
{
	ARRAY_FOR_EACH(cfg_chips, _k) {
		struct chip *c = cfg_chips[_k];

		uint8_t pmu[sizeof(pmu_default)];

		memcpy(pmu, pmu_default, sizeof(pmu));
		pmu[2] = 0xC1U;
		zassert_ok(
			nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PMU, pmu, sizeof(pmu)));
		zassert_ok(nfcs_nci_emul_cfg_freeze(chip_nci(c), PN7160_EMUL_TAG_PMU, true));
		zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO, "%s", c->t.name);
		zassert_equal(cfg_sets(c), 1U, "%s: %u writes", c->t.name, cfg_sets(c));
	}
}

/* A CORE_GET_CONFIG_RSP or CORE_SET_CONFIG_RSP with a Status other than OK: -EIO. */
ZTEST(pn7160_config, test_config_status_not_ok)
{
	/* STATUS_REJECTED, no parameters. NCI 2.0 Tables 11, 12, 129. */
	static const uint8_t get_rej[] = {0x40U, 0x03U, 0x02U, 0x01U, 0x00U};
	static const uint8_t set_rej[] = {0x40U, 0x02U, 0x02U, 0x01U, 0x00U};
	static const struct nfcs_nci_emul_pkt get_raw[] = {{get_rej, sizeof(get_rej)}};
	static const struct nfcs_nci_emul_pkt set_raw[] = {{set_rej, sizeof(set_rej)}};

	ARRAY_FOR_EACH(cfg_chips, _k) {
		struct chip *c = cfg_chips[_k];

		struct nfcs_nci_emul_script g = {
			.gid = 0x0U,
			.oid = 0x03U,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = get_raw,
			.raw_count = 1U,
		};
		struct nfcs_nci_emul_script s = {
			.gid = 0x0U,
			.oid = 0x02U,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = set_raw,
			.raw_count = 1U,
		};
		uint8_t pmu[sizeof(pmu_default)];

		zassert_ok(nfcs_nci_emul_script(chip_nci(c), &g));
		zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO, "%s: GET", c->t.name);

		memcpy(pmu, pmu_default, sizeof(pmu));
		pmu[2] = 0xC1U;
		zassert_ok(
			nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PMU, pmu, sizeof(pmu)));
		zassert_ok(nfcs_nci_emul_script(chip_nci(c), &s));
		zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO, "%s: SET", c->t.name);
	}
}

/*
 * pn7160_priv.h, vendor_init(): "-EIO if ... CORE_GET_CONFIG_RSP ... is
 * malformed". Responses with Status OK cut short (NCI 2.0 Table 12; two-octet
 * tags, UM11495 section 5.4.7): no parameter count, a tag cut after its first
 * octet, a parameter whose value is missing. Init fails and nothing is
 * written.
 */
ZTEST(pn7160_config, test_config_get_rsp_short)
{
	/* Status OK and nothing else. */
	static const uint8_t no_count[] = {0x40U, 0x03U, 0x01U, 0x00U};
	/* One parameter: its tag cut after 0xA0. */
	static const uint8_t cut_tag[] = {0x40U, 0x03U, 0x03U, 0x00U, 0x01U, 0xA0U};
	/* CLOCK_SEL_CFG whole, then PMU_CFG with its 11 octets missing. UM11495 Table 98. */
	static const uint8_t cut_value[] = {0x40U, 0x03U, 0x09U, 0x00U, 0x02U, 0xA0U,
					    0x03U, 0x01U, 0x08U, 0xA0U, 0x0EU, 0x0BU};
	static const struct nfcs_nci_emul_pkt raws[][1] = {
		{{no_count, sizeof(no_count)}},
		{{cut_tag, sizeof(cut_tag)}},
		{{cut_value, sizeof(cut_value)}},
	};

	ARRAY_FOR_EACH(cfg_chips, _k) {
		struct chip *c = cfg_chips[_k];

		for (size_t i = 0; i < ARRAY_SIZE(raws); i++) {
			struct nfcs_nci_emul_script g = {
				.gid = 0x0U,
				.oid = 0x03U,
				.mode = NFCS_NCI_EMUL_RAW,
				.raw = raws[i],
				.raw_count = 1U,
			};
			int ret;

			pn7160_emul_restart(c->emul);
			zassert_ok(nfcs_nci_emul_script(chip_nci(c), &g));
			ret = nci_test_try_init(&c->t, false, NULL);
			zassert_equal(ret, -EIO, "%s: response %u gave %d", c->t.name, i, ret);
			zassert_equal(cfg_sets(c), 0U, "%s: response %u: written", c->t.name, i);
		}
		pn7160_emul_restart(c->emul);
		nci_test_init(&c->t, NULL);
		chip_assert_clean(c);
	}
}

/*
 * A PLL clock of 26 MHz named, the chip in XTAL mode with the 19.2 MHz PLL
 * values (UM11495 Table 98 defaults): with the option, CLOCK_SEL_CFG to PLL
 * mode and the 26 MHz values written in one go; without it, nothing written
 * and a warning that names the option; init succeeds either way.
 */
ZTEST(pn7160_config, test_config_clock_differs)
{
	ARRAY_FOR_EACH(pll_chips, _k) {
		struct chip *c = pll_chips[_k];

		uint8_t got[16];
		size_t len;

		nci_test_init(&c->t, NULL);
		/* One read naming the clock parameters. */
		{
			struct nfcs_nci_emul_cmd cmd;
			bool pll = false;
			bool dpll = false;

			/* The reads of the contactless interface blocks come after it. */
			for (int i = nfcs_nci_emul_cmd_find_last(chip_nci(c), 0x0U, 0x03U); i >= 0;
			     i--) {
				if ((nfcs_nci_emul_cmd_get(chip_nci(c), (uint32_t)i, &cmd) != 0) ||
				    (cmd.gid != 0x0U) || (cmd.oid != 0x03U)) {
					continue;
				}
				for (size_t k = 0; k + 1U < cmd.len; k++) {
					pll |= cmd.payload[k] == 0xA0U &&
					       cmd.payload[k + 1U] == 0x20U;
					dpll |= cmd.payload[k] == 0xA0U &&
						cmd.payload[k + 1U] == 0x26U;
				}
			}
			zassert_true(pll && dpll, "%s: PLL values not read", c->t.name);
		}
		get_param(c, PN7160_EMUL_TAG_CLOCK_SEL, got, sizeof(got), &len);
		if (IS_ENABLED(CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG)) {
			zassert_equal(cfg_sets(c), 1U, "%s: %u writes", c->t.name, cfg_sets(c));
			zassert_equal(got[0] & CLOCK_SEL_XTAL, 0U, "%s: still XTAL mode",
				      c->t.name);
			get_param(c, PN7160_EMUL_TAG_PLL, got, sizeof(got), &len);
			zassert_equal(len, sizeof(pll_26));
			zassert_mem_equal(got, pll_26, sizeof(pll_26), "%s: PLL_SETTING",
					  c->t.name);
			get_param(c, PN7160_EMUL_TAG_DPLL, got, sizeof(got), &len);
			zassert_mem_equal(got, dpll_26, sizeof(dpll_26), "%s: DPLL_SETTING",
					  c->t.name);
			zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U);
			zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), PN7160_EMUL_TAG_PMU),
				      0U, "%s: the supply was written with the clock", c->t.name);
		} else {
			zassert_equal(cfg_sets(c), 0U, "%s: %u writes without the option",
				      c->t.name, cfg_sets(c));
			zassert_equal(got[0], CLOCK_SEL_XTAL);
			zassert_true(chip_warnings_with("WRITE_CLOCK_CFG") >= 1U,
				     "%s: no warning naming the option", c->t.name);
			zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 1U);
		}
		chip_assert_clean(c);
	}
}

/* The chip already holds the 26 MHz PLL configuration: nothing written, no warning. */
ZTEST(pn7160_config, test_config_clock_equal)
{
	static const uint8_t pll_mode[] = {0x00U};

	ARRAY_FOR_EACH(pll_chips, _k) {
		struct chip *c = pll_chips[_k];

		zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_CLOCK_SEL, pll_mode,
						 1U));
		zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PLL, pll_26,
						 sizeof(pll_26)));
		zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_DPLL, dpll_26,
						 sizeof(dpll_26)));
		nci_test_init(&c->t, NULL);
		zassert_equal(cfg_sets(c), 0U, "%s: %u writes", c->t.name, cfg_sets(c));
		zassert_equal(chip_warnings_with("WRITE_CLOCK_CFG"), 0U);
		/* No supply named: PMU_CFG not touched. */
		zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), PN7160_EMUL_TAG_PMU), 0U);
		chip_assert_clean(c);
	}
}

/*
 * A board's VDD(UP) named, not the TXLDO configuration: the driver derives the
 * TX output voltage (PMU_CFG byte 7) and the TXLDO check (byte 9) from it, and
 * writes both in one CORE_SET_CONFIG_CMD. @p want is what the chip must hold
 * after init; nothing is written on the next start with it.
 */
static void vdd_derives(struct chip *c, const uint8_t *want)
{
	uint8_t got[16];
	size_t len;

	nci_test_init(&c->t, NULL);
	zassert_equal(cfg_sets(c), 1U, "%s: %u configuration writes", c->t.name, cfg_sets(c));
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x02U), 1U,
		      "%s: CORE_SET_CONFIG_CMD count", c->t.name);
	get_param(c, PN7160_EMUL_TAG_PMU, got, sizeof(got), &len);
	zassert_equal(len, sizeof(pmu_default));
	zassert_mem_equal(got, want, sizeof(pmu_default), "%s: PMU_CFG written wrong", c->t.name);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), PN7160_EMUL_TAG_CLOCK_SEL), 0U,
		      "%s: the clock was written with the supply", c->t.name);
	/* Second pass: reset, init, activation again, and the check. */
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U);
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x01U), 2U);
	zassert_true(chip_warnings_with("PMU") >= 1U, "%s: write not logged by name", c->t.name);
	chip_assert_clean(c);

	/* Once written, the next init writes nothing. */
	pn7160_emul_restart(c->emul);
	zassert_ok(
		nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PMU, want, sizeof(pmu_default)));
	nci_test_init(&c->t, NULL);
	zassert_equal(cfg_sets(c), 0U, "%s: written again", c->t.name);
}

/*
 * 3.3 V, no nxp,txldo-config, from the default PMU_CFG. Byte 7 0x14 -> 0x10:
 * the DC/DC code (bits 3-0, byte 2 bit 6 is set) 0x4 -> 0x0, 3.0 V, the
 * highest output at least 0.3 V below 3.3 V (UM11495 Table 98; data sheet
 * Table 20 note 1). Byte 9 0xD0 -> 0x10: the TXLDO check off, as AN12988
 * section 7.5 requires at a VDD(UP) other than 3.6 V or 5 V.
 */
ZTEST(pn7160_config, test_config_vdd_3v3_derives)
{
	static const uint8_t want[] = {0x11U, 0x01U, 0xC2U, 0xB2U, 0x00U, 0xDAU,
				       0x1EU, 0x10U, 0x00U, 0x10U, 0x0CU};

	vdd_derives(&chip_spi_3v3, want);
}

/*
 * 5 V with supply configuration 2. Byte 7 0x14 -> 0x1B: DC/DC code 0xB, 4.7 V
 * (UM11495 Table 98; data sheet Table 20 note 1). Byte 9 stays 0xD0: the
 * check is for 5 V (AN12988 section 7.5).
 */
ZTEST(pn7160_config, test_config_vdd_5v_derives)
{
	static const uint8_t want[] = {0x11U, 0x01U, 0xC2U, 0xB2U, 0x00U, 0xDAU,
				       0x1EU, 0x1BU, 0x00U, 0xD0U, 0x0CU};

	vdd_derives(&chip_spi_5v, want);
}

/* RF_DISCOVER_CMD: one configuration, NFC-A Poll Mode, every period. NCI 2.0 section 7.1. */
static void rf_discover(const struct chip *c)
{
	static const uint8_t cmd[] = {0x01U, 0x00U, 0x01U};
	uint8_t rsp[4];
	size_t len;

	zassert_ok(
		nfcs_nci_cmd(c->t.dev, T_GID_RF, 0x03U, cmd, sizeof(cmd), rsp, sizeof(rsp), &len),
		"%s", c->t.name);
	zassert_equal(len, 1U);
	zassert_equal(rsp[0], 0x00U, "%s: discovery refused", c->t.name);
}

/* After the driver's init on a 3.3 V board the transmitter starts: no RF_TXLDO_ERROR_NTF. */
ZTEST(pn7160_config, test_config_vdd_3v3_field_starts)
{
	struct chip *c = &chip_spi_3v3;

	nci_test_init(&c->t, NULL);
	rf_discover(c);
	nci_test_expect_no_msg(&c->t, 50U);
}

/*
 * The chip on its own: the TXLDO check on (the default PMU_CFG, byte 9 0xD0)
 * at 3.3 V, so the transmitter does not start and RF_TXLDO_ERROR_NTF follows
 * the response. UM11495 Tables 97, 98; AN12988 section 7.5.
 */
ZTEST(pn7160_config, test_config_txldo_check_refuses)
{
	struct chip *c = &chip_spi_3v3;
	uint8_t buf[4];
	size_t len;

	nci_test_init(&c->t, NULL);
	zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PMU, pmu_default,
					 sizeof(pmu_default)));
	rf_discover(c);
	nci_test_expect_ntf(&c->t, T_GID_RF, 0x23U, buf, sizeof(buf), &len);
	zassert_equal(len, 0U);
}

/* With the option, a clock value that does not stick: -EIO after the check. */
ZTEST(pn7160_config, test_config_clock_does_not_stick)
{
	if (!IS_ENABLED(CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG)) {
		ztest_test_skip();
	}
	ARRAY_FOR_EACH(pll_chips, _k) {
		struct chip *c = pll_chips[_k];

		zassert_ok(nfcs_nci_emul_cfg_freeze(chip_nci(c), PN7160_EMUL_TAG_CLOCK_SEL, true));
		zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO, "%s", c->t.name);
		zassert_equal(cfg_sets(c), 1U);
	}
}

/*
 * TO_BEFORE_STDBY_CFG (UM11495 Table 98): 2 octets, default 0x03E8, 1000 ms,
 * little endian on the wire as NCI 2.0 section 1.11 orders a multi-octet value.
 */
#define DOC_TAG_TO_BEFORE_STDBY 0xA009U

static void stby_set(const struct chip *c, uint16_t ms)
{
	uint8_t v[2] = {(uint8_t)(ms & 0xFFU), (uint8_t)(ms >> 8)};

	zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), DOC_TAG_TO_BEFORE_STDBY, v, sizeof(v)));
}

static uint16_t stby_get(const struct chip *c)
{
	uint8_t v[NFCS_NCI_EMUL_CFG_VAL_MAX];
	size_t n = 0U;

	zassert_ok(nfcs_nci_emul_cfg_get(chip_nci(c), DOC_TAG_TO_BEFORE_STDBY, v, sizeof(v), &n));
	zassert_equal(n, 2U);
	return (uint16_t)(v[0] | (v[1] << 8));
}

/*
 * nxp,standby-timeout-ms 2000 against the chip's 1000 ms: TO_BEFORE_STDBY_CFG
 * is written with 2000 and nothing else is, then the chip is reset and
 * initialised again and the value is checked, and the write is logged by name.
 */
ZTEST(pn7160_config, test_config_standby_timeout_differs)
{
	struct chip *c = &chip_spi_stby;

	zassert_equal(stby_get(c), 1000U);
	nci_test_init(&c->t, NULL);
	zassert_equal(stby_get(c), 2000U, "written wrong");
	zassert_equal(cfg_sets(c), 1U, "%u configuration writes", cfg_sets(c));
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), DOC_TAG_TO_BEFORE_STDBY), 1U);
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U, "no second reset");
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x01U), 2U);
	zassert_true(chip_warnings_with("TO_BEFORE_STDBY") >= 1U, "write not logged by name");
	chip_assert_clean(c);
}

/* The chip holds the value already: read, compared, nothing written, one reset. */
ZTEST(pn7160_config, test_config_standby_timeout_equal)
{
	struct chip *c = &chip_spi_stby;

	stby_set(c, 2000U);
	nci_test_init(&c->t, NULL);
	zassert_equal(cfg_sets(c), 0U, "%u configuration writes", cfg_sets(c));
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 1U);
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x03U), 1U + RF_BLOCKS,
		      "CORE_GET_CONFIG_CMD count");
	chip_assert_clean(c);
}

/*
 * A board that names nothing asks for the chip's own 1000 ms, which the
 * binding gives as the default: equal, nothing written; another stored value
 * is written back to it.
 */
ZTEST(pn7160_config, test_config_standby_timeout_default)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		nci_test_init(&c->t, NULL);
		zassert_equal(cfg_sets(c), 0U, "%s: %u configuration writes", c->t.name,
			      cfg_sets(c));
		zassert_true(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x03U) >= 1U,
			     "%s: TO_BEFORE_STDBY_CFG not read", c->t.name);

		pn7160_emul_restart(c->emul);
		stby_set(c, 500U);
		nci_test_init(&c->t, NULL);
		zassert_equal(stby_get(c), 1000U, "%s: not written back", c->t.name);
		zassert_equal(cfg_sets(c), 1U, "%s", c->t.name);
	}
}

/* The value does not stick: -EIO after the check of the second pass, one write only. */
ZTEST(pn7160_config, test_config_standby_timeout_does_not_stick)
{
	struct chip *c = &chip_spi_stby;

	zassert_ok(nfcs_nci_emul_cfg_freeze(chip_nci(c), DOC_TAG_TO_BEFORE_STDBY, true));
	zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO);
	zassert_equal(cfg_sets(c), 1U, "%u writes", cfg_sets(c));
}

/* Tags of the blocks the tests below define in the emulated chip. UM11495 Table 101. */
#define TAG_DLMA_CTRL 0xA0AFU
#define TAG_REXT_RSSI 0xA0AAU
#define TAG_RFLD      0xA01FU
#define TAG_NFCLD     0xA038U

/* What overlay boards/mps2_an385.overlay declares for pn7160_spi_3v3. */
static const uint8_t dlma_ctrl[] = {0xA1U, 0xA2U, 0xA3U, 0xA4U, 0xA5U, 0xA6U,
				    0xA7U, 0xA8U, 0xA9U, 0xAAU, 0xABU, 0xACU};
static const uint8_t rfld[] = {0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U};
static const uint8_t nfcld[] = {0x14U, 0x0BU, 0x0BU, 0x00U};
/* Not declared by anybody. */
static const uint8_t rext_rssi[] = {0x04U, 0x30U, 0x02U, 0x00U};

/* The log's checksum of a block: Fletcher-16, the first sum in the low octet. */
static uint16_t fletcher16(const uint8_t *p, size_t n)
{
	uint32_t a = 0U;
	uint32_t b = 0U;

	for (size_t i = 0U; i < n; i++) {
		a = (a + p[i]) % 255U;
		b = (b + a) % 255U;
	}

	return (uint16_t)((b << 8) | a);
}

/*
 * PMU_CFG as the driver derives it for the 3.3 V board of test_config_vdd_3v3_derives,
 * stored already: the supply is not under test here, and writes nothing.
 */
static void vdd_stored(const struct chip *c)
{
	static const uint8_t want[] = {0x11U, 0x01U, 0xC2U, 0xB2U, 0x00U, 0xDAU,
				       0x1EU, 0x10U, 0x00U, 0x10U, 0x0CU};

	zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), PN7160_EMUL_TAG_PMU, want, sizeof(want)));
}

static void rf_define(const struct chip *c, uint16_t tag, const uint8_t *v, uint8_t n)
{
	zassert_ok(nfcs_nci_emul_cfg_define(chip_nci(c), tag, v, n, true));
}

/* The info line that gives the length and checksum of block @p name holding @p v. */
static bool rf_logged(const char *name, const uint8_t *v, size_t n)
{
	char len[16];
	char sum[24];
	const char *const words[] = {name, len, sum, NULL};

	snprintk(len, sizeof(len), "%zu octets", n);
	snprintk(sum, sizeof(sum), "checksum 0x%04x", fletcher16(v, n));

	return log_capture_find(LOG_LEVEL_INF, "nfcs_l0_pn7160", words) >= 1U;
}

/* A block nobody declares is read and logged, never written: length and checksum. */
ZTEST(pn7160_config, test_rf_blocks_read_and_logged)
{
	struct chip *c = &chip_spi;

	rf_define(c, TAG_DLMA_CTRL, dlma_ctrl, sizeof(dlma_ctrl));
	rf_define(c, TAG_REXT_RSSI, rext_rssi, sizeof(rext_rssi));
	nci_test_init(&c->t, NULL);
	zassert_true(rf_logged("DLMA_CTRL", dlma_ctrl, sizeof(dlma_ctrl)), "DLMA_CTRL not logged");
	zassert_true(rf_logged("REXT_RSSI_CFG", rext_rssi, sizeof(rext_rssi)),
		     "REXT_RSSI_CFG not logged");
	zassert_equal(cfg_sets(c), 0U, "%u configuration writes", cfg_sets(c));
	/* Nothing declared: the log says whose values are in use. */
	zassert_equal(log_capture_find(LOG_LEVEL_INF, "nfcs_l0_pn7160",
				       (const char *const[]){"no RF setting declared",
							     "stored values", NULL}),
		      1U);
	/* The blocks the chip does not give are not an error. */
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x03U), 1U + RF_BLOCKS);
	chip_assert_clean(c);
}

/* A declared block equal to the stored one: read, compared, nothing written. */
ZTEST(pn7160_config, test_rf_declared_equal_nothing_written)
{
	struct chip *c = &chip_spi_3v3;

	vdd_stored(c);
	rf_define(c, TAG_DLMA_CTRL, dlma_ctrl, sizeof(dlma_ctrl));
	rf_define(c, TAG_RFLD, rfld, sizeof(rfld));
	rf_define(c, TAG_NFCLD, nfcld, sizeof(nfcld));
	nci_test_init(&c->t, NULL);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_DLMA_CTRL), 0U);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_RFLD), 0U);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_NFCLD), 0U);
	zassert_true(rf_logged("RFLD_CFG", rfld, sizeof(rfld)));
	zassert_equal(chip_warnings_with("EEPROM"), 0U, "a write was logged");
	chip_assert_clean(c);
}

/* A declared block that differs: written as declared, logged by name, checked after the reset. */
ZTEST(pn7160_config, test_rf_declared_differs_written)
{
	static const uint8_t zeros[sizeof(dlma_ctrl)];
	struct chip *c = &chip_spi_3v3;
	uint8_t got[sizeof(dlma_ctrl)];
	size_t len;

	vdd_stored(c);
	rf_define(c, TAG_DLMA_CTRL, zeros, sizeof(dlma_ctrl));
	rf_define(c, TAG_RFLD, rfld, sizeof(rfld));
	rf_define(c, TAG_NFCLD, nfcld, sizeof(nfcld));
	nci_test_init(&c->t, NULL);
	get_param(c, TAG_DLMA_CTRL, got, sizeof(got), &len);
	zassert_equal(len, sizeof(dlma_ctrl));
	zassert_mem_equal(got, dlma_ctrl, sizeof(dlma_ctrl), "DLMA_CTRL written wrong");
	/* One write of the one that differs; the equal ones are not written. */
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_DLMA_CTRL), 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_RFLD), 0U);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_NFCLD), 0U);
	zassert_true(chip_warnings_with("DLMA_CTRL") >= 1U, "write not logged by name");
	/* Takes effect after a reset and init (UM11495 chapter 11). */
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U);
	chip_assert_clean(c);
}

/* The declared value does not stick: -EIO after the check of the second pass, one write only. */
ZTEST(pn7160_config, test_rf_declared_does_not_stick)
{
	static const uint8_t zeros[sizeof(dlma_ctrl)];
	struct chip *c = &chip_spi_3v3;

	vdd_stored(c);
	rf_define(c, TAG_DLMA_CTRL, zeros, sizeof(dlma_ctrl));
	zassert_ok(nfcs_nci_emul_cfg_freeze(chip_nci(c), TAG_DLMA_CTRL, true));
	zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_DLMA_CTRL), 1U);
}

/* A declared block the chip does not give cannot be compared: not written, and init succeeds. */
ZTEST(pn7160_config, test_rf_declared_not_readable)
{
	struct chip *c = &chip_spi_3v3;

	vdd_stored(c);
	nci_test_init(&c->t, NULL);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_DLMA_CTRL), 0U);
	zassert_true(chip_warnings_with("DLMA_CTRL") >= 1U, "no warning naming the block");
	chip_assert_clean(c);
}

/*
 * The low-power card detector and the poll settings of UM11495 Table 99 that
 * the devicetree declares: Poll Mode configuration, proprietary tags A040h,
 * A041h, A043h, A061h, A044h and A047h (two octets, little endian as NCI 2.0
 * section 1.11 orders them).
 */
#define TAG_TAG_DETECTOR  0xA040U
#define TAG_TD_THRESHOLD  0xA041U
#define TAG_TD_FALLBACK   0xA043U
#define TAG_POLL_PROFILE  0xA044U
#define TAG_GT_NFCA       0xA047U
#define TAG_TECHDET_AFTER 0xA061U

static const struct {
	uint16_t tag;
	const char *name;
	uint8_t len;
	/* What overlay boards/mps2_an385.overlay declares for pn7160_spi_det. */
	uint8_t declared[2];
} det_param[] = {
	{TAG_TAG_DETECTOR, "TAG_DETECTOR_CFG", 1U, {0x01U, 0x00U}},
	{TAG_TD_THRESHOLD, "TAG_DETECTOR_THRESHOLD_CFG", 1U, {0x06U, 0x00U}},
	{TAG_TD_FALLBACK, "TAG_DETECTOR_FALLBACK_CNT_CFG", 1U, {0x10U, 0x00U}},
	{TAG_TECHDET_AFTER, "TechDet_AFTER_LPCD_CFG", 1U, {0x23U, 0x00U}},
	{TAG_POLL_PROFILE, "POLL_PROFILE_SEL_CFG", 1U, {0x00U, 0x00U}},
	{TAG_GT_NFCA, "GT_NFC-AP_CFG", 2U, {0x00U, 0x10U}},
};

/* The chip holds the declared value of every setting but the one at @p except, or none (-1). */
static void det_stored(const struct chip *c, int except)
{
	for (size_t i = 0U; i < ARRAY_SIZE(det_param); i++) {
		if ((int)i != except) {
			zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), det_param[i].tag,
							 det_param[i].declared, det_param[i].len));
		}
	}
}

static void det_assert_in_place(const struct chip *c)
{
	for (size_t i = 0U; i < ARRAY_SIZE(det_param); i++) {
		uint8_t got[NFCS_NCI_EMUL_CFG_VAL_MAX];
		size_t len = 0U;

		get_param(c, det_param[i].tag, got, sizeof(got), &len);
		zassert_equal(len, det_param[i].len, "%s", det_param[i].name);
		zassert_mem_equal(got, det_param[i].declared, len, "%s not in place",
				  det_param[i].name);
	}
}

static size_t det_writes(const struct chip *c)
{
	size_t n = 0U;

	for (size_t i = 0U; i < ARRAY_SIZE(det_param); i++) {
		n += nfcs_nci_emul_cfg_writes(chip_nci(c), det_param[i].tag);
	}

	return n;
}

static bool det_logged(const char *name)
{
	const char *const words[] = {name, "stored", "wanted", NULL};

	return log_capture_find(LOG_LEVEL_INF, "nfcs_l0_pn7160", words) >= 1U;
}

/* Every declared setting equal to the chip's: read, logged, compared, nothing written. */
ZTEST(pn7160_config, test_det_equal_nothing_written)
{
	struct chip *c = &chip_spi_det;

	det_stored(c, -1);
	nci_test_init(&c->t, NULL);
	zassert_equal(cfg_sets(c), 0U, "%u configuration writes", cfg_sets(c));
	zassert_equal(det_writes(c), 0U);
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 1U, "a second reset");
	/* One read for the time before Standby and the detector settings, one for each block. */
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x03U), 1U + RF_BLOCKS);
	for (size_t i = 0U; i < ARRAY_SIZE(det_param); i++) {
		zassert_true(det_logged(det_param[i].name), "%s not logged", det_param[i].name);
	}
	zassert_equal(chip_warnings_with("EEPROM"), 0U, "a write was logged");
	chip_assert_clean(c);
}

/* One differs: only that one is written, once, then reset, init again, and the check. */
ZTEST(pn7160_config, test_det_one_differs)
{
	struct chip *c = &chip_spi_det;
	const size_t k = 1U;
	static const uint8_t other[] = {0x04U};

	det_stored(c, (int)k);
	zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), det_param[k].tag, other, sizeof(other)));
	nci_test_init(&c->t, NULL);
	zassert_equal(cfg_sets(c), 1U, "%u configuration writes", cfg_sets(c));
	zassert_equal(det_writes(c), 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), det_param[k].tag), 1U);
	det_assert_in_place(c);
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U, "no second reset");
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x01U), 2U);
	zassert_true(chip_warnings_with(det_param[k].name) >= 1U, "write not logged by name");
	chip_assert_clean(c);
}

/* The chip's own values: all of them but the profile, which is the chip's, in one command. */
ZTEST(pn7160_config, test_det_all_differ_one_write)
{
	struct chip *c = &chip_spi_det;

	nci_test_init(&c->t, NULL);
	zassert_equal(cfg_sets(c), 1U, "%u configuration writes", cfg_sets(c));
	zassert_equal(det_writes(c), ARRAY_SIZE(det_param) - 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_POLL_PROFILE), 0U);
	det_assert_in_place(c);
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U);
	chip_assert_clean(c);

	/* Once written, the next init writes nothing. */
	pn7160_emul_restart(c->emul);
	det_stored(c, -1);
	nci_test_init(&c->t, NULL);
	zassert_equal(cfg_sets(c), 0U);
}

/* The value does not stick: -EIO after the check of the second pass, one write only. */
ZTEST(pn7160_config, test_det_does_not_stick)
{
	struct chip *c = &chip_spi_det;
	static const uint8_t other[] = {0x04U};

	det_stored(c, 1);
	zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), TAG_TD_THRESHOLD, other, sizeof(other)));
	zassert_ok(nfcs_nci_emul_cfg_freeze(chip_nci(c), TAG_TD_THRESHOLD, true));
	zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO);
	zassert_equal(cfg_sets(c), 1U, "%u writes", cfg_sets(c));
	zassert_equal(nfcs_nci_emul_cfg_writes(chip_nci(c), TAG_TD_THRESHOLD), 1U);
}

/* A chip that does not return a declared setting: -EIO, nothing written. */
ZTEST(pn7160_config, test_det_not_returned)
{
	struct chip *c = &chip_spi_det;
	/*
	 * Status OK and six of the seven parameters asked for, as tag, Len, Val (NCI 2.0
	 * Table 13, UM11495 Tables 98, 99): TO_BEFORE_STDBY_CFG and five detector settings;
	 * TAG_DETECTOR_CFG (A040h), which the node declares, is left out.
	 */
	static const uint8_t six[] = {
		0x40U, 0x03U, 0x1CU, 0x00U, 0x06U, 0xA0U, 0x09U, 0x02U, 0xE8U, 0x03U, 0xA0U,
		0x41U, 0x01U, 0x06U, 0xA0U, 0x43U, 0x01U, 0x10U, 0xA0U, 0x61U, 0x01U, 0x23U,
		0xA0U, 0x44U, 0x01U, 0x00U, 0xA0U, 0x47U, 0x02U, 0x00U, 0x10U,
	};
	static const struct nfcs_nci_emul_pkt raw[] = {{six, sizeof(six)}};
	struct nfcs_nci_emul_script g = {
		.gid = 0x0U,
		.oid = 0x03U,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = raw,
		.raw_count = 1U,
	};

	zassert_ok(nfcs_nci_emul_script(chip_nci(c), &g));
	zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO);
	zassert_equal(cfg_sets(c), 0U);
}

/* Nothing declared: the detector settings are neither compared nor written. */
ZTEST(pn7160_config, test_det_undeclared_nothing_written)
{
	struct chip *const undeclared[] = {&chip_i2c,     &chip_spi,     &chip_i2c_cfg,
					   &chip_spi_cfg, &chip_i2c_pll, &chip_spi_pll,
					   &chip_spi_3v3, &chip_spi_5v,  &chip_spi_stby};

	ARRAY_FOR_EACH(undeclared, _k) {
		struct chip *c = undeclared[_k];

		nci_test_init(&c->t, NULL);
		zassert_equal(det_writes(c), 0U, "%s: a detector setting written", c->t.name);
		for (size_t i = 0U; i < ARRAY_SIZE(det_param); i++) {
			zassert_false(det_logged(det_param[i].name), "%s: %s compared", c->t.name,
				      det_param[i].name);
		}
	}
}

ZTEST_SUITE(pn7160_config, NULL, NULL, before, after, NULL);
