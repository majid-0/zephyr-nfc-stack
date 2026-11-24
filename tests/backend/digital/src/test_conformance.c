/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 10, 20 and 54 to 56; NFC Forum
 *          Type 2 Tag Operation 1.1 (2011-05-31) Appendix B.1; NFC Forum Type 4 Tag Operation
 *          3.0 (2014-01-23) Appendix C; ST DS12484 Rev 8 and DS13541 Rev 11 section 4.4.10
 *          (Adjust regulators, run by a resume of the chip)
 */

/*
 * The fixture of the digital backend for the backend conformance library
 * (tests/backend/conformance/lib/be_conf.h): how to put a Type 2 tag or an
 * ISO-DEP card in the field of the emulated ST25R3916, take it out, fault its
 * next answer, make the chip misbehave, and read how often the backend reset
 * it. The cases are the library's; what they ask of the backend, backend.h,
 * stack.h, xfer.h and errors.h say.
 */

#include <errno.h>
#include <string.h>

#include "be_conf.h"
#include "isodep_fixture.h"
#include "st25r3916_reg.h"
#include "t2t_card.h"
#include "t4t_isodep_app.h"

#ifdef CONFIG_NFC_STACK_DIGITAL_ISODEP
#include "digital_isodep.h"
#endif

/* What each slot holds. */
enum dig_kind {
	DIG_NONE,
	DIG_T2T,
	DIG_ISO,
};

static struct t2t_tag dig_t2t[BE_CONF_SLOTS];
static struct t4t_tag dig_t4t[BE_CONF_SLOTS];
static struct t2t_card dig_t2t_cards[BE_CONF_SLOTS];
static struct t4t_isodep_app dig_apps[ISO_CARDS];
static enum dig_kind dig_kinds[BE_CONF_SLOTS];

/*
 * The faults last through every try the backend makes on its own for one
 * command: a Type 2 READ or WRITE is sent twice and, after a recovery, twice
 * again; an ISO-DEP block is sent again after an R(NAK).
 */
#define DIG_T2T_REPEAT  1U
#define DIG_ISO_REPEAT  64U
#define DIG_HANG_REPEAT 8U

/* The longest RATS Response, from T0 on, of the ISO-DEP card model: TL 22 (a Listener may send 20).
 */
#define DIG_ATS_LONGEST 21U

static void dig_reset(void)
{
	/* Skips the case in a short poll period; the backends stopped, the field empty. */
	iso_before(NULL);
	memset(dig_kinds, 0, sizeof(dig_kinds));
}

static void dig_finish(void)
{
	test_after(NULL);
	test_check_violations();
}

static int dig_add_t2t(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len)
{
	if (slot >= BE_CONF_SLOTS) {
		return -EINVAL;
	}
	dig_kinds[slot] = DIG_T2T;

	return t2t_card_attach(test_emul, &dig_t2t_cards[slot], id, len, tag);
}

static int dig_add_t4t(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len)
{
	if (slot >= ISO_CARDS) {
		return -EINVAL;
	}
	dig_kinds[slot] = DIG_ISO;
	iso_card_add(slot, id, len, DOC_SEL_RES_T4A);
	t4t_isodep_app_init(&dig_apps[slot], tag, &iso_cfg[slot]);
	iso_cfg[slot].app = t4t_isodep_app;
	iso_cfg[slot].app_ctx = &dig_apps[slot];

	return 0;
}

/* The card answers no command; its ATS is TL, then the @p n bytes from T0 on. */
static int dig_add_isodep(uint8_t slot, const uint8_t *id, uint8_t len, const uint8_t *ats,
			  size_t n, uint8_t sens_res[2])
{
	if ((slot >= ISO_CARDS) || ((n + 1U) > sizeof(iso_cfg[slot].ats.raw))) {
		return -EINVAL;
	}
	dig_kinds[slot] = DIG_ISO;
	iso_card_add(slot, id, len, DOC_SEL_RES_T4A);
	iso_cfg[slot].ats.use_raw = true;
	iso_cfg[slot].ats.raw[0] = (uint8_t)(n + 1U);
	memcpy(&iso_cfg[slot].ats.raw[1], ats, n);
	iso_cfg[slot].ats.raw_len = (uint16_t)(n + 1U);
	sens_res[0] = iso_ncfg[slot].sens_res[0];
	sens_res[1] = iso_ncfg[slot].sens_res[1];

	return 0;
}

static void dig_present(uint8_t slot, bool present)
{
	if (dig_kinds[slot] == DIG_ISO) {
		iso_present(slot, present);
	} else {
		nfca_card_emul_set_present(test_emul, &dig_t2t_cards[slot].card, present);
	}
}

static void dig_remove(uint8_t slot)
{
	dig_present(slot, false);
}

static void dig_give_back(uint8_t slot)
{
	dig_present(slot, true);
}

static void dig_fault(uint8_t slot, enum be_conf_fault fault)
{
	if (dig_kinds[slot] == DIG_ISO) {
		struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK, .count = DIG_ISO_REPEAT};

		switch (fault) {
		case BE_CONF_FAULT_SILENT:
		case BE_CONF_FAULT_HANG:
			f.flags = ISODEP_CARD_F_SILENT;
			break;
		case BE_CONF_FAULT_CORRUPT:
			f.flags = ISODEP_CARD_F_CRC;
			break;
		default:
			f.flags = 0U;
			break;
		}
		iso_fault(slot, &f);
	} else {
		struct nfca_card_fault f = {.on = NFCA_CARD_ON_T2T, .repeat = DIG_T2T_REPEAT};

		switch (fault) {
		case BE_CONF_FAULT_SILENT:
			f.flags = NFCA_CARD_FAULT_SILENT;
			break;
		case BE_CONF_FAULT_HANG:
			f.flags = NFCA_CARD_FAULT_SILENT;
			f.repeat = DIG_HANG_REPEAT;
			break;
		case BE_CONF_FAULT_CORRUPT:
			f.flags = NFCA_CARD_FAULT_CRC;
			break;
		default:
			f.flags = 0U;
			break;
		}
		nfca_card_emul_set_fault(test_emul, &dig_t2t_cards[slot].card, &f);
	}
}

/*
 * The chip fails one direct command, once: REQA, which starts the first poll,
 * or the next transmission with CRC, which the next exchange is. Nothing the
 * emulated ST25R3916 does makes it reset itself, so that fault is not armed.
 */
static bool dig_chip_fault(enum be_conf_chip kind)
{
	switch (kind) {
	case BE_CONF_CHIP_DISCOVERY:
		st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_REQA, 0, 1);
		return true;
	case BE_CONF_CHIP_EXCHANGE:
		st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
		return true;
	default:
		return false;
	}
}

/*
 * The radio's chip_reset suspends the chip and resumes it, and a resume runs
 * Adjust regulators, a direct command the emulator logs. With runtime PM the
 * stop claims the radio first, which resumes it too: two Adjust regulators
 * make one reset there. Without device PM a reset leaves nothing to see.
 */
static uint32_t cmd_mark;

static void dig_resets_mark(void)
{
	cmd_mark = st25r3916_emul_cmd_count(test_emul);
}

static uint32_t dig_resets_seen(void)
{
	const uint32_t per_reset = IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? 2U : 1U;
	uint32_t n = st25r3916_emul_cmd_count(test_emul) - cmd_mark;
	uint32_t adjusts = 0U;

	zassert_true(n <= ST25R3916_EMUL_CMD_LOG_DEPTH,
		     "%u commands since the mark, the log holds %d", n,
		     ST25R3916_EMUL_CMD_LOG_DEPTH);
	for (size_t back = 0U; back < n; back++) {
		uint8_t cmd = 0U;

		zassert_ok(st25r3916_emul_cmd_get(test_emul, back, &cmd));
		if (cmd == ST25R3916_CMD_ADJUST_REGULATORS) {
			adjusts++;
		}
	}
	zassert_equal(adjusts % per_reset, 0U, "%u Adjust regulators, %u make a reset", adjusts,
		      per_reset);

	return adjusts / per_reset;
}

const struct be_conf_desc be_conf_target = {
	.name = "digital/st25r3916",
	.be = &test_be,
	.t2t = dig_t2t,
	.t4t = IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ? dig_t4t : NULL,
	.reset = dig_reset,
	.finish = dig_finish,
	.add_t2t = dig_add_t2t,
	.add_t4t = IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ? dig_add_t4t : NULL,
	.add_isodep = IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ? dig_add_isodep : NULL,
	.remove = dig_remove,
	.give_back = dig_give_back,
	.fault = dig_fault,
	.chip_fault = dig_chip_fault,
	.resets_mark = IS_ENABLED(CONFIG_PM_DEVICE) ? dig_resets_mark : NULL,
	.resets_seen = IS_ENABLED(CONFIG_PM_DEVICE) ? dig_resets_seen : NULL,
	.find_timeout = TEST_EVENT_TIMEOUT,
	.quiet_timeout = K_MSEC(TEST_PERIOD_MS / 2),
	.recover_ms = 5000U,
#ifdef CONFIG_NFC_STACK_DIGITAL_ISODEP
	.isodep_max_xfer = NFCS_DIG_ISODEP_MAX_XFER,
	.ats_longest = DIG_ATS_LONGEST,
#endif
	.presence_asks = false,
	.fault_layer = NFCS_FAULT_RADIO,
	/* In the order of enum be_conf_chip: discovery, exchange, the chip resetting itself. */
	.fault_detail = {0U, 0U, BE_CONF_DETAIL_ANY},
	.sens_res_of_selected = false,
};

ZTEST_SUITE(be_conf, NULL, NULL, be_conf_before, be_conf_after, NULL);
ZTEST_SUITE(be_conf_errors, NULL, NULL, be_conf_before, be_conf_after, NULL);
ZTEST_SUITE(be_conf_activation, NULL, NULL, be_conf_before, be_conf_after, NULL);
