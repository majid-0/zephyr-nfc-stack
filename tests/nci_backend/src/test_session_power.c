/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 section 6.1, Table 34, section 10.6.1, Tables 92 to 95; NXP
 *          PN7160/PN7161 data sheet Rev 4.2 section 11.1.2.1; NFC Forum NCI 2.0 Tables 12, 139;
 *          Zephyr device runtime power management (pm_device_runtime_get(),
 *          pm_device_runtime_put())
 */

/*
 * nci_backend.h, Power: the controller's power across a session, from
 * discovery_start() to stop(). The PN7160's Standby mode follows the state of
 * the session through CORE_SET_POWER_MODE_CMD (Mode 0x00 Standby off, 0x01 on):
 * off while discovering, while a target is a candidate or active, while
 * listening and while a reader has the emulated card (test_listen.c,
 * test_session_power). The chip's default is
 * Standby on, so a poll start sends one command, Mode 0x00. When the session ends, the device is
 * given back through runtime PM: with runtime PM on the node it is suspended (VEN low) and no
 * command is sent; without it VEN stays high and the controller stays initialised, in RF idle, so
 * that the next start needs no reset (UM11495 Table 34: a CORE_RESET_CMD reboots the chip).
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>
/* The PM states, also without CONFIG_PM_DEVICE. */
#include <zephyr/pm/device.h>

#include "fixture.h"
#include "pm_fault.h"
#include "pn7160_emul.h"

/* CORE_SET_POWER_MODE_CMD: GID 1111b, OID 0x00; Mode 0x00 disabled, 0x01 enabled. Table 93. */
#define DOC_OID_POWER_MODE  0x00U
#define DOC_STANDBY_OFF     0x00U
#define DOC_STANDBY_ON      0x01U
/* NCI_PROPRIETARY_ACT_CMD: GID 1111b, OID 0x02. UM11495 Table 36. */
#define DOC_OID_PROP_ACT    0x02U
/* RF_DISCOVER_MAP_CMD and RF_DISCOVER_CMD. NCI 2.0 Table 139. */
#define DOC_OID_RF_MAP      0x00U
#define DOC_OID_RF_DISCOVER 0x03U
/* STATUS_FAILED. NCI 2.0 Table 140. */
#define DOC_STATUS_FAILED   0x03U

static bool runtime_pm(void)
{
	return pm_device_runtime_is_enabled(fx_dev);
}

static uint32_t power_modes(void)
{
	struct pn7160_emul_stats s;

	pn7160_emul_stats_get(fx_emul, &s);
	return s.power_modes;
}

/* The device's PM state is @p want; true without CONFIG_PM_DEVICE, which keeps none. */
static void pm_state_is(enum pm_device_state want)
{
#if defined(CONFIG_PM_DEVICE)
	enum pm_device_state s;

	zassert_ok(pm_device_state_get(fx_dev, &s));
	zassert_equal(s, want, "PM state %s, wanted %s", pm_device_state_str(s),
		      pm_device_state_str(want));
#else
	ARG_UNUSED(want);
#endif
}

static int cmd_last(uint8_t gid, uint8_t oid)
{
	int i = nfcs_nci_emul_cmd_find_last(fx_nci(), gid, oid);

	zassert_true(i >= 0, "no command %u/0x%02x", gid, oid);
	return i;
}

static uint8_t last_power_mode(void)
{
	struct nfcs_nci_emul_cmd c;

	zassert_ok(nfcs_nci_emul_cmd_get(
		fx_nci(), (uint32_t)cmd_last(NFCS_NCI_EMUL_GID_PROP, DOC_OID_POWER_MODE), &c));
	zassert_equal(c.len, 1U);
	return c.payload[0];
}

static struct nfcs_nci_emul_stats nci_stats(void)
{
	struct nfcs_nci_emul_stats s;

	nfcs_nci_emul_stats_get(fx_nci(), &s);
	return s;
}

/*
 * The session is over: suspended with runtime PM, no command to a chip that
 * VEN cuts; without it Standby on again, the mode it was left in.
 */
static void session_ended(uint32_t modes_before_end)
{
	if (runtime_pm()) {
		zassert_false(pn7160_emul_ven(fx_emul), "VEN high after the session");
		pm_state_is(PM_DEVICE_STATE_SUSPENDED);
		zassert_equal(power_modes(), modes_before_end, "a command to a chip that VEN cuts");
	} else {
		zassert_true(pn7160_emul_ven(fx_emul));
		zassert_true(pn7160_emul_standby(fx_emul), "Standby mode still off");
	}
}

/*
 * Standby mode follows the state of the session: the start switches it off
 * once (the chip's default is on; the bench found targets late or missed after
 * Standby in a polling session); the target phase, whatever the candidate,
 * select and activation steps, and the release send nothing more.
 */
ZTEST(nci_backend, test_session_standby_follows_state)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	if (runtime_pm()) {
		pm_state_is(PM_DEVICE_STATE_SUSPENDED);
		zassert_false(pn7160_emul_ven(fx_emul));
	}
	fx_start();
	pm_state_is(PM_DEVICE_STATE_ACTIVE);
	zassert_true(pn7160_emul_ven(fx_emul));
	zassert_false(pn7160_emul_standby(fx_emul), "Standby mode on while discovering");
	zassert_equal(power_modes(), 1U, "not one mode command at the start");
	zassert_equal(last_power_mode(), DOC_STANDBY_OFF);

	(void)fx_find();
	zassert_false(pn7160_emul_standby(fx_emul), "Standby mode on with a target");
	zassert_equal(power_modes(), 1U, "a mode command for the target phase");

	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	zassert_false(pn7160_emul_standby(fx_emul), "Standby mode on after the release");
	zassert_equal(power_modes(), 1U, "a mode command after the release");
}

/* stop(): suspended with runtime PM; without, Standby on and the chip left as it is. */
ZTEST(nci_backend, test_session_end)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_equal(power_modes(), 1U);
	zassert_ok(fx_be->api->stop(fx_be));
	if (!runtime_pm()) {
		/* From ACTIVE the stop turns Standby on again: one more command. */
		zassert_equal(power_modes(), 2U);
		zassert_equal(last_power_mode(), DOC_STANDBY_ON);
	}
	session_ended(1U);
	/* A second stop sends nothing. */
	zassert_ok(fx_be->api->stop(fx_be));
	session_ended(1U);
}

/*
 * After a power loss (with runtime PM, every stop) the next start brings the
 * chip up from a reset: VEN pulsed high, CORE_RESET_CMD, CORE_INIT_CMD,
 * NCI_PROPRIETARY_ACT_CMD, then RF_DISCOVER_MAP_CMD and RF_DISCOVER_CMD, and one
 * mode command, Standby off, for discovering.
 */
ZTEST(nci_backend, test_session_resume_bring_up)
{
	struct pn7160_emul_stats s;
	uint32_t pulses;
	uint32_t modes;
	int reset;
	int init;
	int act;
	int map;
	int disc;

	fx_start();
	zassert_ok(fx_be->api->stop(fx_be));
	nfcs_nci_power_lost(fx_dev);
	pn7160_emul_stats_get(fx_emul, &s);
	pulses = s.ven_pulses;
	modes = power_modes();

	fx_start();
	pm_state_is(PM_DEVICE_STATE_ACTIVE);
	pn7160_emul_stats_get(fx_emul, &s);
	zassert_equal(s.ven_pulses, pulses + 1U, "no VEN rise for the bring-up");
	reset = cmd_last(NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_RESET);
	init = cmd_last(NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_INIT);
	act = cmd_last(NFCS_NCI_EMUL_GID_PROP, DOC_OID_PROP_ACT);
	map = cmd_last(NFCS_NCI_EMUL_GID_RF, DOC_OID_RF_MAP);
	disc = cmd_last(NFCS_NCI_EMUL_GID_RF, DOC_OID_RF_DISCOVER);
	zassert_true((reset < init) && (init < act) && (act < map) && (map < disc),
		     "order: reset %d init %d act %d map %d discover %d", reset, init, act, map,
		     disc);
	zassert_equal(power_modes(), modes + 1U, "Standby mode switched off once, for discovering");
	zassert_false(pn7160_emul_standby(fx_emul));
}

/*
 * The controller still initialised after a stop (no runtime PM, VEN high, Standby
 * state of the chip kept): the next poll start needs no hard reset and no
 * CORE_RESET_CMD, and finds a target as after a cold start.
 */
ZTEST(nci_backend, test_session_warm_start)
{
	struct nfcs_nci_emul_stats before;
	struct pn7160_emul_stats chip;
	uint32_t pulses;

	if (runtime_pm()) {
		ztest_test_skip();
	}
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->stop(fx_be));
	before = nci_stats();
	pn7160_emul_stats_get(fx_emul, &chip);
	pulses = chip.ven_pulses;

	fx_start();
	zassert_equal(nci_stats().hard_resets, before.hard_resets, "a hard reset on a warm start");
	zassert_equal(nci_stats().resets, before.resets, "a CORE_RESET_CMD on a warm start");
	pn7160_emul_stats_get(fx_emul, &chip);
	zassert_equal(chip.ven_pulses, pulses, "VEN pulsed on a warm start");
	(void)fx_find();
	zassert_ok(fx_be->api->stop(fx_be));
}

/*
 * A controller that lost its state with no word to the host (the emulator
 * restarted on purpose without nfcs_nci_power_lost()) refuses the first
 * command of a warm start with a Status. The start returns -EIO as any start
 * does, and the next start is a full one: one CORE_RESET_CMD.
 */
ZTEST(nci_backend, test_session_warm_start_failure_is_returned)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	if (runtime_pm()) {
		ztest_test_skip();
	}
	fx_start();
	zassert_ok(fx_be->api->stop(fx_be));
	pn7160_emul_restart(fx_emul);

	zassert_equal(fx_be->api->discovery_start(fx_be, &cfg), -EIO);
	/* The refused command is the one breach the emulator counts; the restart clears it. */
	zassert_equal(nci_stats().violations, 1U);
	pn7160_emul_restart(fx_emul);
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));

	fx_start();
	zassert_equal(nci_stats().resets, 1U, "the next start is not a full one");
	(void)fx_find();
}

/*
 * A stop from ACTIVE whose RF_DEACTIVATE_NTF never comes: the stop succeeds as
 * before (the response said so), but the RF state is not confirmed idle, so the
 * next start is a full one: one CORE_RESET_CMD and one hard reset.
 */
ZTEST(nci_backend, test_session_cold_start_after_unconfirmed_deactivation)
{
	/* RF_DEACTIVATE_RSP, STATUS_OK, and no notification after it. NCI 2.0 Tables 79, 129. */
	static const uint8_t rsp[] = {0x41U, 0x06U, 0x01U, 0x00U};
	const struct nfcs_nci_emul_pkt pkt = {.data = rsp, .len = sizeof(rsp)};
	const struct nfcs_nci_emul_script script = {
		.gid = NFCS_NCI_EMUL_GID_RF,
		.oid = 0x06U,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};
	struct nfcs_nci_emul_stats before;

	if (runtime_pm()) {
		ztest_test_skip();
	}
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &script));
	zassert_ok(fx_be->api->stop(fx_be));
	before = nci_stats();

	fx_start();
	zassert_equal(nci_stats().hard_resets, before.hard_resets + 1U, "no full start after it");
	zassert_equal(nci_stats().resets, before.resets + 1U);
}

/* A power loss makes the start after it a full one, whatever the last stop was. */
ZTEST(nci_backend, test_session_cold_start_after_power_loss)
{
	struct nfcs_nci_emul_stats before;

	if (runtime_pm()) {
		ztest_test_skip();
	}
	fx_start();
	zassert_ok(fx_be->api->stop(fx_be));
	before = nci_stats();
	nfcs_nci_power_lost(fx_dev);

	fx_start();
	zassert_equal(nci_stats().hard_resets, before.hard_resets + 1U);
	zassert_equal(nci_stats().resets, before.resets + 1U);
}

/* A start that failed leaves the RF state unknown: the next start is a full one. */
ZTEST(nci_backend, test_session_cold_start_after_failed_start)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	/* RF_DISCOVER_MAP_RSP, STATUS_FAILED. NCI 2.0 Tables 41, 140. */
	static const uint8_t failed[] = {0x41U, DOC_OID_RF_MAP, 0x01U, DOC_STATUS_FAILED};
	const struct nfcs_nci_emul_pkt pkt = {.data = failed, .len = sizeof(failed)};
	const struct nfcs_nci_emul_script fail = {
		.gid = NFCS_NCI_EMUL_GID_RF,
		.oid = DOC_OID_RF_MAP,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};
	struct nfcs_nci_emul_stats before;

	if (runtime_pm()) {
		ztest_test_skip();
	}
	fx_start();
	zassert_ok(fx_be->api->stop(fx_be));
	before = nci_stats();
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &fail));
	zassert_true(fx_be->api->discovery_start(fx_be, &cfg) < 0);

	fx_start();
	zassert_equal(nci_stats().hard_resets, before.hard_resets + 1U, "no full start after it");
	zassert_equal(nci_stats().resets, before.resets + 1U);
}

/* A start that fails after the bring-up ends the session as stop() does. */
ZTEST(nci_backend, test_session_end_after_failed_start)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	/* RF_DISCOVER_MAP_RSP, STATUS_FAILED. NCI 2.0 Tables 41, 140. */
	static const uint8_t failed[] = {0x41U, DOC_OID_RF_MAP, 0x01U, DOC_STATUS_FAILED};
	const struct nfcs_nci_emul_pkt pkt = {.data = failed, .len = sizeof(failed)};
	const struct nfcs_nci_emul_script fail = {
		.gid = NFCS_NCI_EMUL_GID_RF,
		.oid = DOC_OID_RF_MAP,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};

	zassert_ok(nfcs_nci_emul_script(fx_nci(), &fail));
	zassert_true(fx_be->api->discovery_start(fx_be, &cfg) < 0);
	/* The mode for discovering went out before the refused mapping: one command. */
	session_ended(1U);
	/* The backend is idle and starts again. */
	fx_start();
	zassert_false(pn7160_emul_standby(fx_emul));
}

/* A session that fails before the controller is initialised sends no power command. */
ZTEST(nci_backend, test_session_no_power_command_without_init)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	const struct nfcs_nci_emul_script mute = {
		.gid = NFCS_NCI_EMUL_GID_CORE,
		.oid = NFCS_NCI_EMUL_OID_RESET,
		.mode = NFCS_NCI_EMUL_SILENT,
	};

	zassert_ok(nfcs_nci_emul_script(fx_nci(), &mute));
	zassert_true(fx_be->api->discovery_start(fx_be, &cfg) < 0);
	zassert_equal(power_modes(), 0U);
	if (runtime_pm()) {
		pm_state_is(PM_DEVICE_STATE_SUSPENDED);
		zassert_false(pn7160_emul_ven(fx_emul));
	}
}

/*
 * Runtime PM on, but another user holds the device too: the put does not
 * suspend it, VEN stays high, so Standby mode is switched back on.
 */
ZTEST(nci_backend, test_session_end_with_another_holder)
{
	bool ven;
	bool standby;
	uint32_t modes;

	if (!runtime_pm()) {
		ztest_test_skip();
	}
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(pm_device_runtime_get(fx_dev));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->stop(fx_be));
	ven = pn7160_emul_ven(fx_emul);
	standby = pn7160_emul_standby(fx_emul);
	modes = power_modes();
	/* The other user gives its reference back before anything is asserted. */
	zassert_ok(pm_device_runtime_put(fx_dev));
	zassert_true(ven, "VEN low with the device still held");
	zassert_true(standby, "Standby mode off with the device still held");
	zassert_equal(modes, 2U);
	zassert_equal(last_power_mode(), DOC_STANDBY_ON);
	pm_state_is(PM_DEVICE_STATE_SUSPENDED);
	zassert_false(pn7160_emul_ven(fx_emul));
}

/*
 * A stop whose runtime PM put fails returns -EIO and the device stays active: Zephyr keeps the
 * usage count after a failed suspend, so the backend keeps its record too. The next start takes
 * no second reference, and the stop after it suspends the device (no leaked count).
 */
#if defined(CONFIG_PM_DEVICE)
ZTEST(nci_backend, test_session_failed_put_keeps_the_reference)
{
	int ret;

	if (!runtime_pm()) {
		ztest_test_skip();
	}
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	pm_fault_arm(fx_dev);
	ret = fx_be->api->stop(fx_be);
	pm_fault_clear();
	zassert_equal(ret, -EIO);
	pm_state_is(PM_DEVICE_STATE_ACTIVE);
	zassert_equal(pm_device_runtime_usage(fx_dev), 1);

	fx_start();
	zassert_equal(pm_device_runtime_usage(fx_dev), 1, "a second reference was taken");
	zassert_ok(fx_be->api->stop(fx_be));
	zassert_equal(pm_device_runtime_usage(fx_dev), 0);
	pm_state_is(PM_DEVICE_STATE_SUSPENDED);
	zassert_false(pn7160_emul_ven(fx_emul));
}
#endif
