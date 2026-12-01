/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.2-4.2.5, 4.3.2-4.3.5, 6.2, 6.3.1, 13.2.1,
 *          Tables 7, 35-38; NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.1, 11.5.4,
 *          15.2.1, Tables 36, 39
 */

/* What the PN7160 chip part adds to the core: pins, framing, vendor steps. */

#include <string.h>

#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "chip_test.h"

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

/* NCI_PROPRIETARY_ACT_CMD: GID 1111b, OID 0x02, no payload. UM11495 section 6.3.1, Table 36. */
static const uint8_t nci_prop_act[] = {0x2FU, 0x02U, 0x00U};

/*
 * Data sheet Table 36: VEN low at least tWL(VEN) = 10 us resets the chip;
 * host traffic only after tboot = 2.5 ms.
 */
ZTEST(pn7160_chip, test_chip_hard_reset_timing)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct pn7160_emul_stats s;

		nci_test_init(&c->t, NULL);
		pn7160_emul_stats_get(c->emul, &s);
		zassert_equal(s.ven_pulses, 1U, "%s: %u VEN pulses", c->t.name, s.ven_pulses);
		zassert_true(s.ven_low_min_us >= 10U, "%s: VEN low %u us", c->t.name,
			     s.ven_low_min_us);
		zassert_true(s.first_traffic_us >= 2500U && s.first_traffic_us != UINT32_MAX,
			     "%s: first transfer %u us after VEN rose", c->t.name,
			     s.first_traffic_us);
		zassert_true(pn7160_emul_ven(c->emul));
		chip_assert_clean(c);
	}
}

/*
 * UM11495 section 13.2.1, data sheet section 11.5.4: DWL_REQ high at a reset
 * (VEN or CORE_RESET_CMD) enters download mode; the driver drives it inactive
 * before VEN rises (data sheet Table 39) and keeps it so.
 */
ZTEST(pn7160_chip, test_chip_dwl_req_inactive_at_reset)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct pn7160_emul_stats s;

		nci_test_init(&c->t, NULL);
		/* Something left DWL_REQ active. */
		zassert_ok(gpio_pin_set_dt(&c->dwl, 1));
		nci_test_init(&c->t, NULL);
		pn7160_emul_stats_get(c->emul, &s);
		zassert_equal(s.dwl_high_at_reset, 0U, "%s: reset with DWL_REQ high", c->t.name);
		zassert_false(pn7160_emul_download(c->emul));
		zassert_equal(gpio_emul_output_get(c->dwl.port, c->dwl.pin), 0, "%s: DWL_REQ high",
			      c->t.name);
		chip_assert_clean(c);
	}
}

/*
 * UM11495 section 6.3, Figures 34 and 35: CORE_RESET, CORE_INIT, then
 * NCI_PROPRIETARY_ACT in both the Reset and the Keep Configuration flow;
 * the model and firmware from CORE_RESET_NTF (Table 35; data sheet 6.1).
 */
ZTEST(pn7160_chip, test_chip_init_sequence_and_version)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		for (int keep = 0; keep < 2; keep++) {
			uint8_t pkt[8];
			size_t len;
			struct pn7160_version ver;
			struct pn7160_emul_stats s;
			uint32_t n0 = nfcs_nci_emul_pkt_count(chip_nci(c));

			zassert_ok(nci_test_try_init(&c->t, keep != 0, NULL), "%s", c->t.name);
			/*
			 * After those, CORE_GET_CONFIG_CMD of TO_BEFORE_STDBY_CFG, no mode,
			 * and one for each of the 7 contactless interface blocks (UM11495
			 * Table 101). The packets counted are the host's.
			 */
			zassert_equal(nfcs_nci_emul_pkt_count(chip_nci(c)), n0 + 4U + 7U,
				      "%s: %u packets in init", c->t.name,
				      nfcs_nci_emul_pkt_count(chip_nci(c)) - n0);
			zassert_ok(nfcs_nci_emul_pkt_get(chip_nci(c), n0 + 2U, pkt, sizeof(pkt),
							 &len, NULL));
			zassert_equal(len, sizeof(nci_prop_act));
			zassert_mem_equal(pkt, nci_prop_act, sizeof(nci_prop_act));
			pn7160_emul_stats_get(c->emul, &s);
			zassert_equal(s.prop_acts, (uint32_t)keep + 1U);

			zassert_ok(pn7160_version_get(c->t.dev, &ver));
			zassert_equal(ver.model_id, PN7160_MODEL_ID_PN7160);
			zassert_equal(ver.fw[0], 0x12U);
			zassert_equal(ver.fw[1], 0x50U);
			zassert_equal(ver.fw[2], 0x05U);
		}
		/*
		 * A configuration that names no clock or supply reads only the time
		 * before Standby, and the 7 contactless interface blocks: 8 commands per
		 * initialisation, none written.
		 */
		zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x03U), 2U * 8U,
			      "%s: CORE_GET_CONFIG_CMD without nxp,clock or nxp,txldo-config",
			      c->t.name);
		chip_assert_clean(c);
	}
}

/* Data sheet section 6.1: model ID 0x71 is a PN7161. */
ZTEST(pn7160_chip, test_chip_version_pn7161)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct nfcs_nci_emul_reset_info ri;
		struct pn7160_version ver;

		nfcs_nci_emul_reset_info_get(chip_nci(c), &ri);
		ri.mfr[0] = 0x71U;
		ri.mfr[3] = 0x0AU;
		nfcs_nci_emul_reset_info_set(chip_nci(c), &ri);
		nci_test_init(&c->t, NULL);
		zassert_ok(pn7160_version_get(c->t.dev, &ver));
		zassert_equal(ver.model_id, PN7160_MODEL_ID_PN7161);
		zassert_equal(ver.fw[2], 0x0AU);
	}
}

/* UM11495 Table 35: four bytes of manufacturer information; fewer is -EIO. */
ZTEST(pn7160_chip, test_chip_manufacturer_info_short)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct nfcs_nci_emul_reset_info ri;
		struct pn7160_version ver;

		nfcs_nci_emul_reset_info_get(chip_nci(c), &ri);
		ri.mfr_len = 3U;
		ri.mfr_sent = 3U;
		nfcs_nci_emul_reset_info_set(chip_nci(c), &ri);
		zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO, "%s", c->t.name);
		zassert_equal(pn7160_version_get(c->t.dev, &ver), -EBUSY);
	}
}

/* UM11495 Table 38: NCI_PROPRIETARY_ACT_RSP with STATUS_FAILED is -EIO. */
ZTEST(pn7160_chip, test_chip_prop_act_failed)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		pn7160_emul_prop_act_status(c->emul, 0x03U);
		zassert_equal(nci_test_try_init(&c->t, false, NULL), -EIO, "%s", c->t.name);
		pn7160_emul_prop_act_status(c->emul, 0x00U);
		nci_test_init(&c->t, NULL);
	}
}

/*
 * UM11495 sections 4.2.4, 4.3.4: IRQ falls after each packet and rises again
 * for the next; both packets are read, none while IRQ is inactive.
 */
ZTEST(pn7160_chip, test_chip_irq_drop_and_rise)
{
	static const uint8_t a[] = {0x0AU};
	static const uint8_t b[] = {0x0BU};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct pn7160_emul_stats s0;
		struct pn7160_emul_stats s1;
		uint8_t buf[4];
		size_t len;

		nci_test_init(&c->t, NULL);
		pn7160_emul_stats_get(c->emul, &s0);
		zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x1U, 0x3DU, a, 1U, 0U));
		zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x1U, 0x3DU, b, 1U, 0U));
		zassert_true(pn7160_emul_irq_active(c->emul));
		zassert_equal(gpio_pin_get_dt(&c->irq), 1, "%s: IRQ pin inactive", c->t.name);
		nci_test_expect_ntf(&c->t, 0x1U, 0x3DU, buf, sizeof(buf), &len);
		zassert_equal(buf[0], 0x0AU);
		nci_test_expect_ntf(&c->t, 0x1U, 0x3DU, buf, sizeof(buf), &len);
		zassert_equal(buf[0], 0x0BU);
		pn7160_emul_stats_get(c->emul, &s1);
		zassert_equal(s1.irq_rises - s0.irq_rises, 2U, "%s: IRQ rose %u times", c->t.name,
			      s1.irq_rises - s0.irq_rises);
		zassert_false(pn7160_emul_irq_active(c->emul));
		zassert_equal(gpio_pin_get_dt(&c->irq), 0);
		chip_assert_clean(c);
	}
}

/*
 * UM11495 sections 4.2.2, 4.2.5: on I2C the packet goes as it is, and a read
 * is the 3 header bytes, then the payload in a second transfer when it is not
 * empty.
 */
ZTEST(pn7160_chip, test_chip_i2c_framing)
{
	struct chip *c = &chip_i2c;
	uint16_t lens[PN7160_EMUL_READ_LOG];
	uint8_t rsp[4];
	size_t len;
	size_t n;

	nci_test_init(&c->t, NULL);
	zassert_ok(nci_test_cmd(&c->t, rsp, sizeof(rsp), &len));
	/* The command of nci_test_cmd(): 3 header bytes and 2 of payload. */
	zassert_equal(pn7160_emul_last_write_len(c->emul), 5U);
	/* Its response: header, then 1 payload byte. */
	n = pn7160_emul_read_lens(c->emul, lens, ARRAY_SIZE(lens));
	zassert_true(n >= 2U);
	zassert_equal(lens[n - 2U], 3U, "header read of %u bytes", lens[n - 2U]);
	zassert_equal(lens[n - 1U], 1U, "payload read of %u bytes", lens[n - 1U]);

	/* An empty notification: the header only. */
	zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x1U, 0x3DU, NULL, 0U, 0U));
	nci_test_expect_ntf(&c->t, 0x1U, 0x3DU, rsp, sizeof(rsp), &len);
	n = pn7160_emul_read_lens(c->emul, lens, ARRAY_SIZE(lens));
	zassert_equal(lens[n - 1U], 3U);
	zassert_equal(lens[n - 2U], 1U, "a read after the empty packet's header");
	chip_assert_clean(c);
}

/*
 * UM11495 sections 4.3.2-4.3.5: on SPI a write starts with a byte with bit 7
 * clear; a read is one frame, chip select held, with one 0xFF direction
 * byte, the header, then the payload.
 */
ZTEST(pn7160_chip, test_chip_spi_framing)
{
	struct chip *c = &chip_spi;
	struct pn7160_emul_stats s0;
	struct pn7160_emul_stats s1;
	uint16_t lens[PN7160_EMUL_READ_LOG];
	uint8_t rsp[4];
	size_t len;
	size_t n;

	nci_test_init(&c->t, NULL);
	pn7160_emul_stats_get(c->emul, &s0);
	zassert_ok(nci_test_cmd(&c->t, rsp, sizeof(rsp), &len));
	zassert_equal(pn7160_emul_spi_last_write_dir(c->emul) & 0x80U, 0U);
	zassert_equal(pn7160_emul_last_write_len(c->emul), 5U);
	n = pn7160_emul_read_lens(c->emul, lens, ARRAY_SIZE(lens));
	zassert_true(n >= 2U);
	/* Direction byte and header with chip select held, then the payload. */
	zassert_equal(lens[n - 2U], 4U, "first part of %u bytes", lens[n - 2U]);
	zassert_equal(lens[n - 1U], 1U, "second part of %u bytes", lens[n - 1U]);
	pn7160_emul_stats_get(c->emul, &s1);
	zassert_equal(s1.spi_split_reads - s0.spi_split_reads, 1U, "held split read frames");
	zassert_equal(s1.spi_read_frames - s0.spi_read_frames, 1U);
	chip_assert_clean(c);
}

/* pn7160_version_get() arguments and state (pn7160.h). */
ZTEST(pn7160_chip, test_chip_version_get_arguments)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct pn7160_version ver;

		nci_test_init(&c->t, NULL);
		zassert_equal(pn7160_version_get(c->t.dev, NULL), -EINVAL);
		zassert_ok(pn7160_version_get(c->t.dev, &ver), "%s", c->t.name);
	}
}

/*
 * The description of the chip for the core (pn7160_priv.h): data sheet
 * Table 36 for the boot time, UM11495 section 4.3.3 for the 5 ms resend
 * delay, UM11495 chapter 11 preamble for non-volatile configuration; the
 * other bounds are chosen.
 */
ZTEST(pn7160_chip, test_chip_description)
{
	ARRAY_FOR_EACH(all_driver_chips, _k) {
		struct chip *c = all_driver_chips[_k];

		const struct nfcs_nci_config *nci = c->t.dev->config;

		zassert_equal_ptr(nci->desc, &pn7160_desc, "%s", c->t.name);
	}
	zassert_equal(pn7160_desc.boot_time_us, 2500U);
	zassert_equal(pn7160_desc.write_retry_delay_ms, 5U);
	zassert_true(pn7160_desc.config_nonvolatile);
	zassert_equal(pn7160_desc.rsp_timeout_ms, PN7160_RSP_TIMEOUT_MS);
	zassert_equal(pn7160_desc.config_rsp_timeout_ms, PN7160_CONFIG_RSP_TIMEOUT_MS);
	zassert_equal(pn7160_desc.credit_timeout_ms, PN7160_CREDIT_TIMEOUT_MS);
	zassert_equal(pn7160_desc.write_retries, PN7160_WRITE_RETRIES);
	zassert_true(pn7160_desc.config_rsp_timeout_ms > pn7160_desc.rsp_timeout_ms);
}

/* Every CORE_SET_CONFIG_CMD of the PN7160 is an EEPROM write: the core waits the longer bound. */
ZTEST(pn7160_chip, test_chip_set_config_longer_bound)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		/* A one-octet NCI parameter of the test table. NCI 2.0 Table 11. */
		static const uint8_t p[] = {0x01U, 0x30U, 0x01U, 0x5AU};
		static const uint8_t def[] = {0x00U};
		struct nfcs_nci_emul_script late = {
			.gid = 0x0U,
			.oid = 0x02U,
			.delay_us = (PN7160_RSP_TIMEOUT_MS + PN7160_CONFIG_RSP_TIMEOUT_MS) * 500U,
		};
		uint8_t rsp[4];
		size_t len;

		nci_test_init(&c->t, NULL);
		zassert_ok(nfcs_nci_emul_cfg_define(chip_nci(c), 0x30U, def, 1U, false));
		zassert_ok(nfcs_nci_emul_script(chip_nci(c), &late));
		zassert_ok(
			nfcs_nci_cmd(c->t.dev, 0x0U, 0x02U, p, sizeof(p), rsp, sizeof(rsp), &len),
			"%s", c->t.name);
		chip_assert_clean(c);
	}
}

ZTEST_SUITE(pn7160_chip, NULL, NULL, before, after, NULL);
