/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 5.4.5, 5.4.9, 10.7, Tables 19, 24, 25, 98;
 *          NFC Forum NCI 2.0 section 4.1, Table 5
 */

/*
 * The chip's own notifications: the core serves them as NCI says, the chip
 * part's ntf_hook() logs their meaning (pn7160_priv.h).
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include "chip_test.h"
#include "log_capture.h"

static void before(void *f)
{
	ARG_UNUSED(f);
	chip_before();
}

static size_t chip_errors(const char *const *words)
{
	return log_capture_find(LOG_LEVEL_ERR, "nfcs_l0_pn7160", words);
}

/*
 * CORE_RESET_NTF with Reset Trigger 0xA0 (assert) and its program counter
 * (UM11495 section 5.4.9, Table 25): the core counts the chip as reset
 * (NCI 2.0 section 4.1) and returns it as it came; the chip part logs an
 * error naming the assert and the program counter.
 */
ZTEST(pn7160_hook, test_hook_assert_reset)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		static const char *const assert_word[] = {"assert", NULL};
		const uint32_t pc = 0x12345678U;
		uint8_t buf[16];
		uint8_t rsp[4];
		size_t len;
		size_t forms = 0U;
		static const char *const pc_forms[][2] = {
			{"12345678", NULL}, {"78563412", NULL}, {"78 56 34 12", NULL}};

		nci_test_init(&c->t, NULL);
		log_capture_clear();
		zassert_ok(pn7160_emul_assert_reset(c->emul, 0x01U, pc));
		nci_test_expect_ntf(&c->t, 0x0U, 0x00U, buf, sizeof(buf), &len);
		zassert_equal(len, 6U);
		zassert_equal(buf[0], 0xA0U);
		zassert_equal(nci_test_cmd(&c->t, rsp, sizeof(rsp), &len), -EIO, "%s", c->t.name);

		zassert_true(chip_errors(assert_word) >= 1U, "%s: no error naming the assert",
			     c->t.name);
		for (size_t i = 0; i < ARRAY_SIZE(pc_forms); i++) {
			forms += chip_errors(pc_forms[i]);
		}
		if (forms == 0U) {
			log_capture_dump();
		}
		zassert_true(forms >= 1U, "%s: the program counter is not in the log", c->t.name);
	}
}

/* Over temperature (0xA1) and core or watchdog reset (0xA3): an error each. UM11495 Table 24. */
ZTEST(pn7160_hook, test_hook_other_reset_reasons)
{
	static const uint8_t reasons[] = {0xA1U, 0xA3U};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		for (size_t i = 0; i < ARRAY_SIZE(reasons); i++) {
			/* Reason and Configuration Status. */
			uint8_t p[2] = {reasons[i], 0x01U};
			uint8_t buf[8];
			size_t len;

			nci_test_init(&c->t, NULL);
			log_capture_clear();
			zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x0U, 0x00U, p, sizeof(p),
							   0U));
			nci_test_expect_ntf(&c->t, 0x0U, 0x00U, buf, sizeof(buf), &len);
			zassert_true(chip_errors(NULL) >= 1U, "%s: reason 0x%02x not logged",
				     c->t.name, reasons[i]);
		}
	}
}

/*
 * RF_PLL_UNLOCKED_NTF and RF_TXLDO_ERROR_NTF (UM11495 section 10.7, Table
 * 19): returned to the caller, and an error that names what to check.
 */
ZTEST(pn7160_hook, test_hook_clock_and_supply_errors)
{
	static const char *const pll_words[] = {"nxp,clock", "WRITE_CLOCK_CFG", NULL};
	static const char *const txldo_words[] = {"nxp,txldo-config", NULL};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		uint8_t buf[4];
		size_t len;

		nci_test_init(&c->t, NULL);
		log_capture_clear();
		zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x1U, 0x21U, NULL, 0U, 0U));
		nci_test_expect_ntf(&c->t, 0x1U, 0x21U, buf, sizeof(buf), &len);
		zassert_equal(len, 0U);
		zassert_true(chip_errors(pll_words) >= 1U, "%s: PLL error not named", c->t.name);

		log_capture_clear();
		zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x1U, 0x23U, NULL, 0U, 0U));
		nci_test_expect_ntf(&c->t, 0x1U, 0x23U, buf, sizeof(buf), &len);
		zassert_true(chip_errors(txldo_words) >= 1U, "%s: TXLDO error not named",
			     c->t.name);
		/* The core goes on: these are not resets. */
		zassert_ok(nci_test_cmd(&c->t, buf, sizeof(buf), &len), "%s", c->t.name);
	}
}

/* Any other notification: nothing logged as an error by the chip part. */
ZTEST(pn7160_hook, test_hook_silent_for_others)
{
	/* CORE_GENERIC_ERROR_NTF and a standard CORE_RESET_NTF. NCI 2.0 Tables 5, 19. */
	static const uint8_t err[] = {0x03U};
	static const uint8_t reset[] = {0x00U, 0x01U, 0x20U, 0x04U, 0x00U};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		uint8_t buf[8];
		size_t len;

		nci_test_init(&c->t, NULL);
		log_capture_clear();
		zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x0U, 0x07U, err, 1U, 0U));
		zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x1U, 0x3DU, err, 1U, 0U));
		nci_test_expect_ntf(&c->t, 0x0U, 0x07U, buf, sizeof(buf), &len);
		nci_test_expect_ntf(&c->t, 0x1U, 0x3DU, buf, sizeof(buf), &len);
		zassert_equal(chip_errors(NULL), 0U, "%s: an error for a standard notification",
			      c->t.name);
		zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x0U, 0x00U, reset, sizeof(reset),
						   0U));
		nci_test_expect_ntf(&c->t, 0x0U, 0x00U, buf, sizeof(buf), &len);
		zassert_equal(chip_errors(NULL), 0U,
			      "%s: an error for a reset with a standard trigger", c->t.name);
	}
}

/*
 * CORE_GENERIC_ERROR_NTF with the proprietary Status E9h: the crystal failed
 * its start and was retried (UM11495 Table 98, ENABLE_OTHER_NTF_CFG). A
 * warning for each, naming the crystal; the core goes on.
 */
ZTEST(pn7160_hook, test_hook_xtal_retry_warns)
{
	static const uint8_t e9[] = {0xE9U};
	static const char *const words[] = {"crystal", NULL};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		uint8_t buf[4];
		size_t len;

		nci_test_init(&c->t, NULL);
		log_capture_clear();
		for (uint32_t n = 1U; n <= 2U; n++) {
			zassert_ok(nfcs_nci_emul_queue_ntf(chip_nci(c), 0x0U, 0x07U, e9, 1U, 0U));
			nci_test_expect_ntf(&c->t, 0x0U, 0x07U, buf, sizeof(buf), &len);
			zassert_equal(log_capture_find(LOG_LEVEL_WRN, "nfcs_l0_pn7160", words), n,
				      "%s: retry %u not warned", c->t.name, n);
		}
		zassert_ok(nci_test_cmd(&c->t, buf, sizeof(buf), &len), "%s", c->t.name);
	}
}

ZTEST_SUITE(pn7160_hook, NULL, NULL, before, NULL, NULL);
