/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 section 10.6.1, Tables 92 to 95
 */

/*
 * CONFIG_NFC_STACK_PN7160_STANDBY_OFF: CORE_SET_POWER_MODE_CMD with Standby
 * mode disabled at each initialisation, and no such command without it.
 */

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "chip_test.h"

/* CORE_SET_POWER_MODE_CMD, Mode 0x00: GID 1111b, OID 0x00. UM11495 Tables 92, 93. */
static const uint8_t standby_off_cmd[] = {0x2FU, 0x00U, 0x01U, 0x00U};

#define DOC_GID_PROP       0xFU
#define DOC_OID_POWER_MODE 0x00U

/* How many the option makes one initialisation send. */
#define PER_INIT (IS_ENABLED(CONFIG_NFC_STACK_PN7160_STANDBY_OFF) ? 1U : 0U)

/* Each initialisation: the command once with the option, the chip then out of Standby. */
ZTEST(pn7160_chip, test_chip_standby_off_each_init)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];
		struct pn7160_emul_stats s;
		struct nfcs_nci_emul_cmd cmd;
		int i;

		zassert_true(pn7160_emul_standby(c->emul));
		for (uint32_t n = 1U; n <= 2U; n++) {
			nci_test_init(&c->t, NULL);
			pn7160_emul_stats_get(c->emul, &s);
			zassert_equal(s.power_modes, n * PER_INIT, "%s: %u commands", c->t.name,
				      s.power_modes);
			zassert_equal(pn7160_emul_standby(c->emul), PER_INIT == 0U, "%s",
				      c->t.name);
		}
		if (PER_INIT > 0U) {
			i = nfcs_nci_emul_cmd_find_last(chip_nci(c), DOC_GID_PROP,
							DOC_OID_POWER_MODE);
			zassert_true(i >= 0);
			zassert_ok(nfcs_nci_emul_cmd_get(chip_nci(c), (uint32_t)i, &cmd));
			zassert_equal(cmd.len, sizeof(standby_off_cmd) - 3U);
			zassert_equal(cmd.payload[0], standby_off_cmd[3]);
		}
		chip_assert_clean(c);
	}
}

/* UM11495 Table 95: a Status other than STATUS_OK. Initialisation goes on, Standby stays. */
ZTEST(pn7160_chip, test_chip_standby_off_refused)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];
		struct pn7160_emul_stats s;

		pn7160_emul_power_mode_status(c->emul, 0x06U);
		nci_test_init(&c->t, NULL);
		pn7160_emul_stats_get(c->emul, &s);
		zassert_equal(s.power_modes, PER_INIT);
		zassert_true(pn7160_emul_standby(c->emul));
		pn7160_emul_power_mode_status(c->emul, 0x00U);
	}
}
