/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.3, 6.1, Tables 34, 35, section 10.6.1, Tables 92 to 95,
 *          Table 98;
 *          NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.3, 11.1.2
 */

/*
 * The chip part's Standby handling (pn7160_priv.h): CORE_SET_POWER_MODE_CMD
 * follows the state of the session that nfcs_nci_session_state() reports, and
 * is sent only when the mode changes; Standby mode is switched on again when
 * the session ends (nfcs_nci_session_end()), unless runtime PM is on for the
 * device, whose suspend then takes VEN low. A reset leaves Standby mode on
 * (UM11495 section 10.6.1, note), so an initialisation sends no mode, but
 * on a node with nxp,standby-disable: there every initialisation sends Mode
 * 0x00 and nothing switches Standby on again.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include "chip_test.h"
#include "nci_emul_rf.h"

/* CORE_SET_POWER_MODE_CMD: GID 1111b, OID 0x00. UM11495 Tables 92, 93. */
#define DOC_GID_PROP        0xFU
#define DOC_OID_POWER_MODE  0x00U
/* Mode: 0x00 Standby mode disabled, 0x01 enabled. Table 93. */
#define DOC_STANDBY_OFF     0x00U
#define DOC_STANDBY_ON      0x01U
/* STATUS_SEMANTIC_ERROR. Table 95. */
#define DOC_STATUS_SEMANTIC 0x06U

static uint32_t power_modes(const struct chip *c)
{
	struct pn7160_emul_stats s;

	pn7160_emul_stats_get(c->emul, &s);
	return s.power_modes;
}

static uint8_t last_mode(const struct chip *c)
{
	struct nfcs_nci_emul_cmd cmd;
	int i = nfcs_nci_emul_cmd_find_last(chip_nci(c), DOC_GID_PROP, DOC_OID_POWER_MODE);

	zassert_true(i >= 0, "%s: no CORE_SET_POWER_MODE_CMD", c->t.name);
	zassert_ok(nfcs_nci_emul_cmd_get(chip_nci(c), (uint32_t)i, &cmd));
	zassert_equal(cmd.len, 1U);
	return cmd.payload[0];
}

/* An initialisation sends no mode: the chip starts with Standby mode on. */
ZTEST(pn7160_chip, test_chip_init_sends_no_power_mode)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		zassert_true(pn7160_emul_standby(c->emul));
		for (uint32_t n = 0U; n < 2U; n++) {
			nci_test_init(&c->t, NULL);
			zassert_equal(power_modes(c), 0U, "%s: %u commands", c->t.name,
				      power_modes(c));
			zassert_true(pn7160_emul_standby(c->emul), "%s", c->t.name);
		}
		chip_assert_clean(c);
	}
}

/*
 * One mode command per change of mode: every session state wants Standby off
 * (a reset leaves it on). Discovering, a target and an activated card, since
 * the bench found targets late or missed after Standby in a session; listening
 * too, because the chip refuses the command once a reader has activated the
 * card (STATUS_SEMANTIC_ERROR, UM11495 Table 95, seen on the bench) and may
 * NACK the host while in Standby (UM11495 section 4.2.3), so it is switched
 * off before the listen discovery, in RFST_IDLE. A state that wants the mode
 * the chip is in sends nothing.
 */
ZTEST(pn7160_chip, test_chip_session_state_modes)
{
	static const struct {
		enum nfcs_nci_session_state state;
		uint32_t modes;
		bool standby;
	} steps[] = {
		{NFCS_NCI_SESSION_LISTENING, 1U, false},   {NFCS_NCI_SESSION_LISTENING, 1U, false},
		{NFCS_NCI_SESSION_CARD_ACTIVE, 1U, false}, {NFCS_NCI_SESSION_LISTENING, 1U, false},
		{NFCS_NCI_SESSION_DISCOVERING, 1U, false}, {NFCS_NCI_SESSION_TARGET, 1U, false},
		{NFCS_NCI_SESSION_LISTENING, 1U, false},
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
		zassert_equal(last_mode(c), DOC_STANDBY_OFF);
		chip_assert_clean(c);
	}
}

/* A refused mode: -EIO, the chip keeps its mode, and the next state asks again. */
ZTEST(pn7160_chip, test_chip_session_state_refused)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		nci_test_init(&c->t, NULL);
		pn7160_emul_power_mode_status(c->emul, DOC_STATUS_SEMANTIC);
		zassert_equal(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET), -EIO, "%s",
			      c->t.name);
		zassert_equal(power_modes(c), 1U);
		zassert_true(pn7160_emul_standby(c->emul), "%s", c->t.name);
		pn7160_emul_power_mode_status(c->emul, 0x00U);
		zassert_ok(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET));
		zassert_equal(power_modes(c), 2U, "%s: not asked again", c->t.name);
		zassert_false(pn7160_emul_standby(c->emul), "%s", c->t.name);
	}
}

/* A reset puts Standby mode back on: the next target state asks for the mode off again. */
ZTEST(pn7160_chip, test_chip_session_state_after_reset)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		nci_test_init(&c->t, NULL);
		zassert_ok(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET));
		zassert_false(pn7160_emul_standby(c->emul));
		nci_test_init(&c->t, NULL);
		zassert_true(pn7160_emul_standby(c->emul), "%s: a reset leaves Standby off",
			     c->t.name);
		zassert_ok(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET));
		zassert_equal(power_modes(c), 2U, "%s: Standby mode not switched off again",
			      c->t.name);
		zassert_false(pn7160_emul_standby(c->emul), "%s", c->t.name);
	}
}

/*
 * The end of a session: Standby mode on again (Mode 0x01) when VEN stays high
 * and it is off; no command when runtime PM is on, since the put that follows
 * takes VEN low; none when it is on already.
 */
ZTEST(pn7160_chip, test_chip_session_end_standby_on)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];
		bool rpm = pm_device_runtime_is_enabled(c->t.dev);

		nci_test_init(&c->t, NULL);
		zassert_ok(nfcs_nci_session_end(c->t.dev), "%s", c->t.name);
		zassert_equal(power_modes(c), 0U, "%s: a command with Standby on", c->t.name);

		zassert_ok(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET));
		zassert_false(pn7160_emul_standby(c->emul));
		zassert_ok(nfcs_nci_session_end(c->t.dev), "%s", c->t.name);
		if (rpm) {
			zassert_equal(power_modes(c), 1U, "%s: a command with runtime PM",
				      c->t.name);
			zassert_false(pn7160_emul_standby(c->emul));
		} else {
			zassert_equal(power_modes(c), 2U, "%s", c->t.name);
			zassert_equal(last_mode(c), DOC_STANDBY_ON);
			zassert_true(pn7160_emul_standby(c->emul), "%s", c->t.name);
		}
		chip_assert_clean(c);
	}
}

/* A refused Mode 0x01: -EIO; the chip stays out of Standby. */
ZTEST(pn7160_chip, test_chip_session_end_refused)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		if (pm_device_runtime_is_enabled(c->t.dev)) {
			ztest_test_skip();
		}
		nci_test_init(&c->t, NULL);
		zassert_ok(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET));
		pn7160_emul_power_mode_status(c->emul, DOC_STATUS_SEMANTIC);
		zassert_equal(nfcs_nci_session_end(c->t.dev), -EIO, "%s", c->t.name);
		zassert_false(pn7160_emul_standby(c->emul));
		pn7160_emul_power_mode_status(c->emul, 0x00U);
	}
}

/* Not initialised (the last initialisation failed): nothing to send, 0. */
ZTEST(pn7160_chip, test_chip_session_end_not_initialised)
{
	const struct nfcs_nci_emul_script mute = {
		.gid = NFCS_NCI_EMUL_GID_CORE,
		.oid = NFCS_NCI_EMUL_OID_RESET,
		.mode = NFCS_NCI_EMUL_SILENT,
	};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		zassert_ok(nfcs_nci_emul_script(chip_nci(c), &mute));
		zassert_true(nci_test_try_init(&c->t, true, NULL) < 0, "%s", c->t.name);
		zassert_ok(nfcs_nci_session_end(c->t.dev));
		zassert_equal(power_modes(c), 0U, "%s", c->t.name);
	}
}

/*
 * nxp,standby-disable: the Standby mode is not kept over a reset (it is on
 * after every one, UM11495 section 10.6.1, note), so every initialisation ends
 * with Mode 0x00, after its last CORE_INIT_CMD.
 */
ZTEST(pn7160_chip, test_chip_standby_disable_each_init)
{
	struct chip *c = &chip_spi_nostby;

	for (uint32_t n = 1U; n <= 2U; n++) {
		nci_test_init(&c->t, NULL);
		zassert_equal(power_modes(c), n, "init %u: %u commands", n, power_modes(c));
		zassert_equal(last_mode(c), DOC_STANDBY_OFF);
		zassert_false(pn7160_emul_standby(c->emul), "init %u: Standby on", n);
	}
	chip_assert_clean(c);
}

/* TO_BEFORE_STDBY_CFG (UM11495 Table 98), which the test sets to differ from the node's. */
#define DOC_TAG_TO_BEFORE_STDBY 0xA009U

/*
 * A configuration write resets and initialises the chip again: Mode 0x00
 * comes once, after the last CORE_INIT_CMD of the second pass.
 */
ZTEST(pn7160_chip, test_chip_standby_disable_after_config_write)
{
	static const uint8_t stby_500[] = {0xF4U, 0x01U};
	struct chip *c = &chip_spi_nostby;
	int mode_at;
	int init_at;

	zassert_ok(nfcs_nci_emul_cfg_set(chip_nci(c), DOC_TAG_TO_BEFORE_STDBY, stby_500,
					 sizeof(stby_500)));
	nci_test_init(&c->t, NULL);
	zassert_equal(nfcs_nci_emul_cmd_count_of(chip_nci(c), 0x0U, 0x00U), 2U, "no second reset");
	zassert_equal(power_modes(c), 1U, "%u commands", power_modes(c));
	mode_at = nfcs_nci_emul_cmd_find_last(chip_nci(c), DOC_GID_PROP, DOC_OID_POWER_MODE);
	init_at = nfcs_nci_emul_cmd_find_last(chip_nci(c), 0x0U, 0x01U);
	zassert_true((mode_at >= 0) && (init_at >= 0));
	zassert_true(mode_at > init_at, "Mode 0x00 at %d, before the last CORE_INIT_CMD at %d",
		     mode_at, init_at);
	zassert_equal(last_mode(c), DOC_STANDBY_OFF);
	zassert_false(pn7160_emul_standby(c->emul));
}

/*
 * With nxp,standby-disable nothing switches Standby on again: not a
 * discovering session (with or without CONFIG_NFC_STACK_POLL_LPCD), not the
 * end of a session with VEN high.
 */
ZTEST(pn7160_chip, test_chip_standby_disable_session_keeps_off)
{
	static const enum nfcs_nci_session_state states[] = {
		NFCS_NCI_SESSION_DISCOVERING, NFCS_NCI_SESSION_TARGET,
		NFCS_NCI_SESSION_LISTENING,   NFCS_NCI_SESSION_CARD_ACTIVE,
		NFCS_NCI_SESSION_DISCOVERING,
	};
	struct chip *c = &chip_spi_nostby;

	nci_test_init(&c->t, NULL);
	ARRAY_FOR_EACH(states, i) {
		zassert_ok(nfcs_nci_session_state(c->t.dev, states[i]), "step %zu", i);
	}
	zassert_ok(nfcs_nci_session_end(c->t.dev));
	zassert_equal(power_modes(c), 1U, "%u commands", power_modes(c));
	zassert_equal(last_mode(c), DOC_STANDBY_OFF);
	zassert_false(pn7160_emul_standby(c->emul), "Standby on again");
	chip_assert_clean(c);
}

/*
 * A firmware that refuses Mode 0x00 at initialisation: the initialisation
 * goes on, and the next session state asks again.
 */
ZTEST(pn7160_chip, test_chip_standby_disable_refused_at_init)
{
	struct chip *c = &chip_spi_nostby;

	pn7160_emul_power_mode_status(c->emul, DOC_STATUS_SEMANTIC);
	nci_test_init(&c->t, NULL);
	zassert_equal(power_modes(c), 1U);
	zassert_true(pn7160_emul_standby(c->emul));
	pn7160_emul_power_mode_status(c->emul, 0x00U);
	zassert_ok(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET));
	zassert_equal(power_modes(c), 2U, "not asked again");
	zassert_false(pn7160_emul_standby(c->emul));
}

/* Firmware 12.50.11, the first with the crystal start-up settings. UM11495 Table 98. */
#define DOC_FW_XTAL_CFG     0x11U
/* NFC_A_PASSIVE_POLL_MODE. NCI 2.0 Table 130. */
#define DOC_MODE_A_POLL     0x00U
/* RF_DISCOVER_CMD. NCI 2.0 Table 139. */
#define DOC_OID_RF_DISCOVER 0x03U
/* A target is found in the first periods; a cold start without b4 holds it back far longer. */
#define DOC_FIRST_PERIOD_MS 50U

static enum nfcs_nci_emul_rf_result silent_frame(void *ctx, const uint8_t *cmd, size_t len,
						 uint8_t *ans, size_t cap, size_t *ans_len,
						 uint8_t *last_bits)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	ARG_UNUSED(ans);
	ARG_UNUSED(cap);
	ARG_UNUSED(ans_len);
	ARG_UNUSED(last_bits);
	return NFCS_NCI_EMUL_RF_SILENT;
}

static uint8_t clock_sel(const struct chip *c)
{
	uint8_t v[NFCS_NCI_EMUL_CFG_VAL_MAX];
	size_t n = 0U;

	zassert_ok(nfcs_nci_emul_cfg_get(chip_nci(c), PN7160_EMUL_TAG_CLOCK_SEL, v, sizeof(v), &n));
	zassert_equal(n, 1U);
	return v[0];
}

/*
 * A chip that has spent a gap with its crystal stopped (Standby, or VEN low
 * with runtime PM) starts the crystal from cold at the next RF_DISCOVER_CMD.
 * Without CLOCK_SEL_CFG b4 (the higher kick voltage) the field then does not
 * come up for many periods and a target present is not found; with it, the
 * target is found in the first period. UM11495 Table 98; data sheet 6.3, 11.1.2.
 */
ZTEST(pn7160_chip, test_chip_cold_start_target_found)
{
	static const uint8_t disc[] = {0x01U, DOC_MODE_A_POLL, 0x01U};
	static const struct nfcs_nci_emul_rf_target tag = {
		.kind = NFCS_NCI_EMUL_RF_T2T,
		.sens_res = {0x44U, 0x00U},
		.nfcid1 = {0x04U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U},
		.nfcid1_len = 7U,
		.frame = silent_frame,
	};

	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];
		struct nfcs_nci_emul_reset_info ri;
		struct nfcs_nci_msg msg;
		uint8_t rsp[8];
		uint8_t buf[32];
		size_t len = 0U;

		nfcs_nci_emul_reset_info_get(chip_nci(c), &ri);
		ri.mfr[3] = DOC_FW_XTAL_CFG;
		nfcs_nci_emul_reset_info_set(chip_nci(c), &ri);
		zassert_equal(clock_sel(c) & PN7160_CLOCK_SEL_KICK_BOOST, 0U);
		zassert_ok(nfcs_nci_emul_rf_add(chip_nci(c), 0U, &tag));

		/* The gap: Standby, or with runtime PM the chip off with VEN low. */
		nci_test_init(&c->t, NULL);
		zassert_ok(nfcs_nci_session_state(c->t.dev, NFCS_NCI_SESSION_TARGET));
		zassert_ok(nfcs_nci_session_end(c->t.dev), "%s", c->t.name);
		if (pm_device_runtime_is_enabled(c->t.dev)) {
			zassert_ok(pm_device_runtime_put(c->t.dev));
			k_sleep(K_MSEC(5));
			zassert_ok(pm_device_runtime_get(c->t.dev));
		} else {
			k_sleep(K_MSEC(5));
		}
		nci_test_init(&c->t, NULL);

		zassert_ok(nfcs_nci_cmd(c->t.dev, T_GID_RF, DOC_OID_RF_DISCOVER, disc, sizeof(disc),
					rsp, sizeof(rsp), &len),
			   "%s", c->t.name);
		zassert_true(len >= 1U && rsp[0] == 0x00U, "%s: RF_DISCOVER_RSP", c->t.name);
		msg = (struct nfcs_nci_msg){.payload = buf, .cap = sizeof(buf)};
		if (!IS_ENABLED(CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST)) {
			/* The defect: the field stays off, nothing in the first discovery. */
			zassert_equal(
				nfcs_nci_wait_msg(c->t.dev, &msg, K_MSEC(DOC_FIRST_PERIOD_MS)),
				-EAGAIN, "%s: a target without the kick boost", c->t.name);
			zassert_equal(clock_sel(c) & PN7160_CLOCK_SEL_KICK_BOOST, 0U, "%s: b4 set",
				      c->t.name);
			continue;
		}
		zassert_ok(nfcs_nci_wait_msg(c->t.dev, &msg, K_MSEC(DOC_FIRST_PERIOD_MS)),
			   "%s: no target in the first discovery", c->t.name);
		zassert_equal(msg.gid, T_GID_RF);
		zassert_equal(msg.oid, T_OID_RF_INTF_ACT, "%s: oid 0x%02x", c->t.name, msg.oid);
		zassert_not_equal(clock_sel(c) & PN7160_CLOCK_SEL_KICK_BOOST, 0U, "%s: b4 clear",
				  c->t.name);
	}
}

/*
 * The crystal start-up settings go to firmware 12.50.11 and every later one (UM11495 Table 98),
 * read as ROM code, FLASH major, FLASH minor version (UM11495 Table 35): CLOCK_SEL_CFG b4 is set
 * at initialisation from 12.50.11 on, a later major or ROM code version included, and never
 * before it.
 */
ZTEST(pn7160_chip, test_chip_xtal_cfg_by_firmware_version)
{
	static const struct {
		uint8_t fw[3];
		bool applied;
	} cases[] = {
		{{0x11U, 0xFFU, 0xFFU}, false}, {{0x12U, 0x4FU, 0xFFU}, false},
		{{0x12U, 0x50U, 0x05U}, false}, {{0x12U, 0x50U, 0x10U}, false},
		{{0x12U, 0x50U, 0x11U}, true},  {{0x12U, 0x50U, 0x12U}, true},
		{{0x12U, 0x51U, 0x00U}, true},  {{0x13U, 0x00U, 0x00U}, true},
	};

	if (!IS_ENABLED(CONFIG_NFC_STACK_PN7160_XTAL_KICK_BOOST)) {
		ztest_test_skip();
	}
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		ARRAY_FOR_EACH(cases, _i) {
			struct nfcs_nci_emul_reset_info ri;

			pn7160_emul_restart(c->emul);
			nfcs_nci_emul_reset_info_get(chip_nci(c), &ri);
			memcpy(&ri.mfr[1], cases[_i].fw, sizeof(cases[_i].fw));
			nfcs_nci_emul_reset_info_set(chip_nci(c), &ri);
			zassert_equal(clock_sel(c) & PN7160_CLOCK_SEL_KICK_BOOST, 0U);
			nci_test_init(&c->t, NULL);
			zassert_equal((clock_sel(c) & PN7160_CLOCK_SEL_KICK_BOOST) != 0U,
				      cases[_i].applied, "%s: firmware %02x.%02x.%02x", c->t.name,
				      cases[_i].fw[0], cases[_i].fw[1], cases[_i].fw[2]);
		}
	}
}
