/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 section 10.6.1, Tables 92 to 95; NFC Forum NCI 2.0 Tables 12,
 *          139; Zephyr device runtime power management (pm_device_runtime_get(),
 *          pm_device_runtime_put())
 */

/*
 * nci_backend.h, Power: the controller's power across a session, from
 * discovery_start() to stop(). While a session runs the PN7160's Standby
 * mode is off (CORE_SET_POWER_MODE_CMD, Mode 0x00, after the chip's bring-up
 * and before RF_DISCOVER_MAP_CMD). When it ends, the device is given back
 * through runtime PM: with runtime PM on the node it is suspended (VEN low)
 * and no command is sent; without it VEN stays high and Standby mode is
 * switched on again (Mode 0x01), also after a start that failed.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>
/* The PM states, also without CONFIG_PM_DEVICE. */
#include <zephyr/pm/device.h>

#include "fixture.h"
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

/* The session is over: suspended with runtime PM, Standby on again (one more command) without. */
static void session_ended(uint32_t modes_before_end)
{
	if (runtime_pm()) {
		zassert_false(pn7160_emul_ven(fx_emul), "VEN high after the session");
		pm_state_is(PM_DEVICE_STATE_SUSPENDED);
		zassert_equal(power_modes(), modes_before_end, "a command to a chip that VEN cuts");
	} else {
		zassert_true(pn7160_emul_ven(fx_emul));
		zassert_true(pn7160_emul_standby(fx_emul), "Standby mode still off");
		zassert_equal(power_modes(), modes_before_end + 1U);
		zassert_equal(last_power_mode(), DOC_STANDBY_ON);
	}
}

/* A session: Standby off from the start, through the activation, while it runs. */
ZTEST(nci_backend, test_session_standby_off_while_started)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	if (runtime_pm()) {
		pm_state_is(PM_DEVICE_STATE_SUSPENDED);
		zassert_false(pn7160_emul_ven(fx_emul));
	}
	fx_start();
	pm_state_is(PM_DEVICE_STATE_ACTIVE);
	zassert_true(pn7160_emul_ven(fx_emul));
	zassert_false(pn7160_emul_standby(fx_emul), "Standby mode on during the session");
	zassert_equal(power_modes(), 1U);
	zassert_equal(last_power_mode(), DOC_STANDBY_OFF);
	(void)fx_find();
	zassert_false(pn7160_emul_standby(fx_emul));
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	zassert_false(pn7160_emul_standby(fx_emul), "Standby mode on between two polls");
	zassert_equal(power_modes(), 1U, "a second command within the session");
}

/* stop(): suspended with runtime PM, Standby mode on again without. */
ZTEST(nci_backend, test_session_end)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->stop(fx_be));
	session_ended(1U);
	/* A second stop sends nothing. */
	zassert_ok(fx_be->api->stop(fx_be));
	session_ended(1U);
}

/*
 * The next start after a stop brings the chip up again, whatever the stop
 * left: VEN pulsed high, CORE_RESET_CMD, CORE_INIT_CMD,
 * NCI_PROPRIETARY_ACT_CMD, CORE_SET_POWER_MODE_CMD with Standby off, then
 * RF_DISCOVER_MAP_CMD and RF_DISCOVER_CMD.
 */
ZTEST(nci_backend, test_session_resume_bring_up)
{
	struct pn7160_emul_stats s;
	uint32_t pulses;
	int reset;
	int init;
	int act;
	int mode;
	int map;
	int disc;

	fx_start();
	zassert_ok(fx_be->api->stop(fx_be));
	pn7160_emul_stats_get(fx_emul, &s);
	pulses = s.ven_pulses;

	fx_start();
	pm_state_is(PM_DEVICE_STATE_ACTIVE);
	pn7160_emul_stats_get(fx_emul, &s);
	zassert_equal(s.ven_pulses, pulses + 1U, "no VEN rise for the bring-up");
	reset = cmd_last(NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_RESET);
	init = cmd_last(NFCS_NCI_EMUL_GID_CORE, NFCS_NCI_EMUL_OID_INIT);
	act = cmd_last(NFCS_NCI_EMUL_GID_PROP, DOC_OID_PROP_ACT);
	mode = cmd_last(NFCS_NCI_EMUL_GID_PROP, DOC_OID_POWER_MODE);
	map = cmd_last(NFCS_NCI_EMUL_GID_RF, DOC_OID_RF_MAP);
	disc = cmd_last(NFCS_NCI_EMUL_GID_RF, DOC_OID_RF_DISCOVER);
	zassert_true((reset < init) && (init < act) && (act < mode) && (mode < map) && (map < disc),
		     "order: reset %d init %d act %d mode %d map %d discover %d", reset, init, act,
		     mode, map, disc);
	zassert_equal(last_power_mode(), DOC_STANDBY_OFF);
	zassert_false(pn7160_emul_standby(fx_emul));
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
	zassert_ok(pm_device_runtime_get(fx_dev));
	fx_start();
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
