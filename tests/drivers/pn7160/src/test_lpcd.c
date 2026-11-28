/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 10.4.1, 10.6.1, 10.6.2, Tables 92 to 95, 99
 */

/*
 * The PN7160 with CONFIG_NFC_STACK_POLL_LPCD (pn7160_priv.h, session_state()):
 * the controller sleeps in the pauses of its own discovery loop, so Standby is
 * on while the session discovers, and off while a target or a card is active.
 * Every node declares nxp,tag-detector "on" (lpcd.overlay): the build fails
 * without it. Without the option Standby stays off while discovering
 * (test_standby.c, test_chip_session_state_modes).
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "chip_test.h"
#include "log_capture.h"

/* TAG_DETECTOR_CFG, 0x01: tag detector on, detection on the AGC. UM11495 Table 99. */
#define TAG_TAG_DETECTOR 0xA040U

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

static uint32_t power_modes(const struct chip *c)
{
	struct pn7160_emul_stats s;

	pn7160_emul_stats_get(c->emul, &s);
	return s.power_modes;
}

/* The detector is on in the chip after init: written from the devicetree, the chip's own is off. */
ZTEST(pn7160_lpcd, test_lpcd_detector_on_after_init)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];
		uint8_t got[NFCS_NCI_EMUL_CFG_VAL_MAX];
		size_t len = 0U;

		nci_test_init(&c->t, NULL);
		zassert_ok(nfcs_nci_emul_cfg_get(chip_nci(c), TAG_TAG_DETECTOR, got, sizeof(got),
						 &len));
		zassert_equal(len, 1U);
		zassert_equal(got[0], 0x01U, "%s: tag detector not on", c->t.name);
		chip_assert_clean(c);
	}
}

/* Standby on while discovering, off while a target or a card is active, and while listening. */
ZTEST(pn7160_lpcd, test_lpcd_standby_while_discovering)
{
	static const struct {
		enum nfcs_nci_session_state state;
		uint32_t modes;
		bool standby;
	} steps[] = {
		/* The chip starts with Standby on: nothing to send. */
		{NFCS_NCI_SESSION_DISCOVERING, 0U, true},
		{NFCS_NCI_SESSION_TARGET, 1U, false},
		{NFCS_NCI_SESSION_DISCOVERING, 2U, true},
		{NFCS_NCI_SESSION_DISCOVERING, 2U, true},
		{NFCS_NCI_SESSION_CARD_ACTIVE, 3U, false},
		{NFCS_NCI_SESSION_DISCOVERING, 4U, true},
		/* Listening: off, before the listen discovery (test_standby.c). */
		{NFCS_NCI_SESSION_LISTENING, 5U, false},
	};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		nci_test_init(&c->t, NULL);
		for (size_t i = 0U; i < ARRAY_SIZE(steps); i++) {
			zassert_ok(nfcs_nci_session_state(c->t.dev, steps[i].state), "%s step %zu",
				   c->t.name, i);
			zassert_equal(power_modes(c), steps[i].modes, "%s step %zu: %u commands",
				      c->t.name, i, power_modes(c));
			zassert_equal(pn7160_emul_standby(c->emul), steps[i].standby, "%s step %zu",
				      c->t.name, i);
		}
		chip_assert_clean(c);
	}
}

/*
 * nxp,standby-disable wins over the option: Standby off from the
 * initialisation on (Mode 0x00, UM11495 Table 93), and discovering sends no
 * Mode 0x01.
 */
ZTEST(pn7160_lpcd, test_lpcd_standby_disable_wins)
{
	static const enum nfcs_nci_session_state states[] = {
		NFCS_NCI_SESSION_DISCOVERING,
		NFCS_NCI_SESSION_TARGET,
		NFCS_NCI_SESSION_DISCOVERING,
	};
	struct chip *c = &chip_spi_nostby;

	nci_test_init(&c->t, NULL);
	zassert_equal(power_modes(c), 1U, "%u commands at init", power_modes(c));
	zassert_false(pn7160_emul_standby(c->emul));
	ARRAY_FOR_EACH(states, i) {
		zassert_ok(nfcs_nci_session_state(c->t.dev, states[i]), "step %zu", i);
		zassert_equal(power_modes(c), 1U, "step %zu: %u commands", i, power_modes(c));
		zassert_false(pn7160_emul_standby(c->emul), "step %zu: Standby on", i);
	}
	chip_assert_clean(c);
}

ZTEST_SUITE(pn7160_lpcd, NULL, NULL, before, after, NULL);
