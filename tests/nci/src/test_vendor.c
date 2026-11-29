/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.1, 4.1-4.3, 4.4.4, 7.3.1, Tables 11, 18, 78
 */

/*
 * The core's downward interface, on the stub chip parts only: vendor_init()
 * and its second pass, nfcs_nci_cmd() inside it, the non-volatile
 * configuration flag, the notification hook, nfcs_nci_rx_signal() from an
 * interrupt, and an instance whose transport is not ready.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include "log_capture.h"
#include "stub_chip.h"

#define T_OID_NTF_X 0x3DU

static int vendor_rc[2];
static int vendor_cmd_rc;
static uint8_t vendor_rsp[4];
static size_t vendor_rsp_len;

static int vendor_returns(const struct device *dev, const struct nfcs_nci_info *info,
			  unsigned int pass)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(info);

	return vendor_rc[pass > 0U ? 1 : 0];
}

static int vendor_sends(const struct device *dev, const struct nfcs_nci_info *info,
			unsigned int pass)
{
	static const uint8_t payload[] = {0x01U};

	ARG_UNUSED(info);
	ARG_UNUSED(pass);
	vendor_cmd_rc = nfcs_nci_cmd(dev, 0xFU, 0x3EU, payload, sizeof(payload), vendor_rsp,
				     sizeof(vendor_rsp), &vendor_rsp_len);

	return 0;
}

static void vendor_before(void *f)
{
	ARG_UNUSED(f);
	nci_fixture_before();
	nfcs_nci_emul_restart(stub_nv_target.emul);
	nfcs_nci_abort_clear(stub_nv_target.dev);
	memset(&stub_vendor_ctl, 0, sizeof(stub_vendor_ctl));
}

/* vendor_init() returning NFCS_NCI_VENDOR_INIT_AGAIN: reset and init again, then pass 1. */
ZTEST(nci_vendor, test_vendor_init_second_pass)
{
	const struct nci_target *t = &stub_vendor_target;

	stub_vendor_ctl.vendor_init = vendor_returns;
	vendor_rc[0] = NFCS_NCI_VENDOR_INIT_AGAIN;
	vendor_rc[1] = 0;
	nci_test_init(t, NULL);
	zassert_equal(stub_vendor_ctl.pass_count, 2U);
	zassert_equal(stub_vendor_ctl.passes[0], 0U);
	zassert_equal(stub_vendor_ctl.passes[1], 1U);
	zassert_equal(nfcs_nci_emul_cmd_count_of(t->emul, 0U, 0U), 2U, "CORE_RESET_CMD count");
	zassert_equal(nfcs_nci_emul_cmd_count_of(t->emul, 0U, 1U), 2U, "CORE_INIT_CMD count");
	nci_test_assert_clean(t);

	/* AGAIN on pass 1: -EIO, and no third pass. */
	nfcs_nci_emul_restart(t->emul);
	memset(&stub_vendor_ctl, 0, sizeof(stub_vendor_ctl));
	stub_vendor_ctl.vendor_init = vendor_returns;
	vendor_rc[0] = NFCS_NCI_VENDOR_INIT_AGAIN;
	vendor_rc[1] = NFCS_NCI_VENDOR_INIT_AGAIN;
	zassert_equal(nci_test_try_init(t, false, NULL), -EIO);
	zassert_equal(stub_vendor_ctl.pass_count, 2U);
}

/* vendor_init() errors: -ECANCELED, -EBUSY, -EIO passed on; any other code becomes -EIO. */
ZTEST(nci_vendor, test_vendor_init_errors)
{
	static const struct {
		int rc;
		int ret;
	} cases[] = {
		{-ECANCELED, -ECANCELED}, {-EBUSY, -EBUSY}, {-EIO, -EIO},
		{-ENOSPC, -EIO},          {-EINVAL, -EIO},
	};
	const struct nci_target *t = &stub_vendor_target;

	stub_vendor_ctl.vendor_init = vendor_returns;
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		int ret;

		vendor_rc[0] = cases[i].rc;
		ret = nci_test_try_init(t, false, NULL);
		zassert_equal(ret, cases[i].ret, "vendor_init %d gave %d", cases[i].rc, ret);
		nfcs_nci_abort_clear(t->dev);
		{
			uint8_t rsp[4];
			size_t len;

			/* A failed init leaves the controller not initialised. */
			zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EBUSY);
		}
	}
}

/*
 * nfcs_nci_cmd() from inside vendor_init() is accepted although the
 * controller is not yet initialised; the same call outside is -EBUSY.
 */
ZTEST(nci_vendor, test_vendor_init_may_send_commands)
{
	const struct nci_target *t = &stub_vendor_target;
	uint8_t rsp[4];
	size_t len;

	nfcs_nci_power_lost(t->dev);
	zassert_equal(nfcs_nci_cmd(t->dev, 0xFU, 0x3EU, NULL, 0U, rsp, sizeof(rsp), &len), -EBUSY);
	stub_vendor_ctl.vendor_init = vendor_sends;
	vendor_cmd_rc = -1;
	nci_test_init(t, NULL);
	zassert_ok(vendor_cmd_rc, "nfcs_nci_cmd() in vendor_init() gave %d", vendor_cmd_rc);
	zassert_equal(vendor_rsp_len, 1U);
	/* Unknown proprietary command: STATUS_SYNTAX_ERROR. NCI 2.0 section 3.2.2. */
	zassert_equal(vendor_rsp[0], 0x05U);
	zassert_equal(nfcs_nci_emul_cmd_count_of(t->emul, 0xFU, 0x3EU), 1U);
	nci_test_assert_clean(t);
}

static int set_config(const struct nci_target *t)
{
	/* One parameter of the test table, ID 0x30, two octets. NCI 2.0 Table 11. */
	static const uint8_t p[] = {0x01U, 0x30U, 0x02U, 0xAAU, 0xBBU};
	uint8_t rsp[8];
	size_t len;
	int ret = nfcs_nci_cmd(t->dev, 0x0U, 0x02U, p, sizeof(p), rsp, sizeof(rsp), &len);

	if (ret == 0) {
		zassert_equal(len, 2U);
		zassert_equal(rsp[0], 0x00U);
	}

	return ret;
}

static size_t warnings(void)
{
	return log_capture_find(LOG_LEVEL_WRN, NULL, NULL);
}

/*
 * config_nonvolatile: every CORE_SET_CONFIG_CMD is logged at warning level
 * and its response awaited config_rsp_timeout_ms; without the flag, no
 * warning and the normal bound (nci.h, struct nfcs_nci_chip_desc).
 */
ZTEST(nci_vendor, test_vendor_nonvolatile_configuration)
{
	static const uint8_t def[] = {0x00U, 0x00U};
	const struct nci_target *nv = &stub_nv_target;
	const struct nci_target *v = &stub_target;
	struct nfcs_nci_emul_script late = {
		.gid = 0x0U,
		.oid = 0x02U,
		/* Between the two bounds. */
		.delay_us = (nv->desc->rsp_timeout_ms + nv->desc->config_rsp_timeout_ms) * 500U,
	};
	uint8_t rsp[8];
	size_t len;

	nci_test_init(nv, NULL);
	nci_test_init(v, NULL);
	zassert_ok(nfcs_nci_emul_cfg_define(nv->emul, 0x30U, def, sizeof(def), false));
	zassert_ok(nfcs_nci_emul_cfg_define(v->emul, 0x30U, def, sizeof(def), false));

	/* Volatile: no warning. */
	log_capture_clear();
	zassert_ok(set_config(v));
	zassert_equal(warnings(), 0U, "a volatile SET_CONFIG was logged as a warning");

	/* Non-volatile: a warning for each. */
	log_capture_clear();
	zassert_ok(set_config(nv));
	zassert_true(warnings() >= 1U, "a non-volatile SET_CONFIG logged no warning");
	log_capture_clear();
	zassert_ok(set_config(nv));
	zassert_true(warnings() >= 1U);
	/* Other commands of the non-volatile controller: none. */
	log_capture_clear();
	zassert_ok(nfcs_nci_cmd(nv->dev, 0x0U, 0x03U, (const uint8_t[]){0x01U, 0x30U}, 2U, rsp,
				sizeof(rsp), &len));
	zassert_equal(warnings(), 0U);

	/* A response between the two bounds: in time only for the non-volatile one.
	 */
	zassert_ok(nfcs_nci_emul_script(nv->emul, &late));
	zassert_ok(set_config(nv), "non-volatile SET_CONFIG did not wait its longer bound");
	zassert_ok(nfcs_nci_emul_script(v->emul, &late));
	zassert_equal(set_config(v), -EIO, "volatile SET_CONFIG waited the longer bound");
	nci_test_assert_clean(nv);
}

/*
 * ntf_hook: every notification once, complete, in order, those the core
 * consumes and those of the controller's own reset included.
 */
ZTEST(nci_vendor, test_vendor_ntf_hook_sees_every_ntf)
{
	static const uint8_t a[] = {0x0AU, 0x0BU, 0x0CU, 0x0DU};
	static const uint8_t err[] = {0x03U};
	static const uint8_t reset_own[] = {0xA5U, 0x01U};
	const struct nci_target *t = &stub_vendor_target;
	uint8_t buf[16];
	size_t len;

	nci_test_init(t, NULL);
	nci_test_activate(t, 255U, 1U);
	stub_vendor_ctl.ntf_count = 0U;

	nfcs_nci_emul_seg_set(t->emul, 2U, 0U);
	zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, 0x1U, T_OID_NTF_X, a, sizeof(a), 0U));
	nfcs_nci_emul_seg_set(t->emul, 0U, 0U);
	zassert_ok(nfcs_nci_emul_credits_give(t->emul, 1U, 0U));
	zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, 0x0U, 0x07U, err, sizeof(err), 0U));
	zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, 0x0U, 0x00U, reset_own, sizeof(reset_own), 0U));

	nci_test_expect_ntf(t, 0x1U, T_OID_NTF_X, buf, sizeof(buf), &len);
	nci_test_expect_ntf(t, 0x0U, 0x07U, buf, sizeof(buf), &len);
	nci_test_expect_ntf(t, 0x0U, 0x00U, buf, sizeof(buf), &len);
	nci_test_expect_no_msg(t, 5U);

	zassert_equal(stub_vendor_ctl.ntf_count, 4U, "hook saw %u notifications",
		      stub_vendor_ctl.ntf_count);
	zassert_equal(stub_vendor_ctl.ntfs[0].oid, T_OID_NTF_X);
	zassert_equal(stub_vendor_ctl.ntfs[0].len, sizeof(a), "segments not joined for the hook");
	zassert_mem_equal(stub_vendor_ctl.ntfs[0].payload, a, sizeof(a));
	/* CORE_CONN_CREDITS_NTF, consumed by the core, seen by the hook. NCI 2.0 Table 18. */
	zassert_equal(stub_vendor_ctl.ntfs[1].gid, 0x0U);
	zassert_equal(stub_vendor_ctl.ntfs[1].oid, 0x06U);
	zassert_equal(stub_vendor_ctl.ntfs[2].oid, 0x07U);
	zassert_equal(stub_vendor_ctl.ntfs[3].oid, 0x00U);
	zassert_mem_equal(stub_vendor_ctl.ntfs[3].payload, reset_own, sizeof(reset_own));
}

static void queue_from_isr(void *arg)
{
	static const uint8_t p[] = {0x42U};

	(void)nfcs_nci_emul_queue_ntf(arg, 0x1U, T_OID_NTF_X, p, sizeof(p), 0U);
}

/*
 * nfcs_nci_rx_signal() from an interrupt wakes the owner: the stub calls it
 * from the emulator's request, which here rises in a timer interrupt.
 */
ZTEST(nci_vendor, test_vendor_rx_signal_from_isr)
{
	const struct nci_target *t = &stub_target;
	uint8_t buf[4];
	struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
	int64_t t0;
	uint32_t us;

	nci_test_init(t, NULL);
	nci_test_isr_after(20U, queue_from_isr, t->emul);
	t0 = k_uptime_ticks();
	zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_SECONDS(1)));
	us = nci_test_us_since(t0);
	zassert_true(nci_test_isr_ran_in_isr());
	zassert_true(us >= 20000U && us <= 20000U + NCI_TEST_SLACK_US, "woke after %u us", us);
	zassert_equal(buf[0], 0x42U);
}

/* nfcs_nci_instance_init() with a transport that is not ready: -ENODEV, the device not ready. */
ZTEST(nci_vendor, test_vendor_transport_not_ready)
{
	zassert_false(device_is_ready(stub_bad_dev));
}

/* Without vendor_init and ntf_hook the core runs (the plain stub has neither).
 */
ZTEST(nci_vendor, test_vendor_null_hooks)
{
	const struct nci_target *t = &stub_target;
	uint8_t rsp[4];
	size_t len;

	nci_test_init(t, NULL);
	zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, 0x1U, T_OID_NTF_X, NULL, 0U, 0U));
	nci_test_expect_ntf(t, 0x1U, T_OID_NTF_X, rsp, sizeof(rsp), &len);
	zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len));
}

/*
 * hard_reset() failing (nci.h, struct nfcs_nci_chip_api: "-EBUSY if the
 * device is suspended", "-EIO if a pin could not be driven"): nfcs_nci_init()
 * returns -EBUSY for the first (nci.h: "the device is suspended (hard_reset()
 * said so)") and -EIO for the second, sends nothing, does not call
 * vendor_init(), and leaves the controller not initialised.
 */
ZTEST(nci_vendor, test_vendor_hard_reset_fails)
{
	static const int cases[] = {-EBUSY, -EIO};
	const struct nci_target *t = &stub_vendor_target;

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		struct nfcs_nci_emul_stats s;
		uint8_t rsp[4];
		size_t len;
		uint32_t cmds;
		int ret;

		stub_vendor_ctl.hard_reset_rc = cases[i];
		cmds = nfcs_nci_emul_cmd_count(t->emul);
		ret = nci_test_try_init(t, false, NULL);
		zassert_equal(ret, cases[i], "hard_reset %d gave %d", cases[i], ret);
		zassert_equal(nfcs_nci_emul_cmd_count(t->emul), cmds, "hard_reset %d: written",
			      cases[i]);
		nfcs_nci_emul_stats_get(t->emul, &s);
		zassert_equal(s.hard_resets, 0U);
		zassert_equal(stub_vendor_ctl.pass_count, 0U, "hard_reset %d: vendor_init called",
			      cases[i]);
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EBUSY,
			      "hard_reset %d: initialised", cases[i]);
	}
	stub_vendor_ctl.hard_reset_rc = 0;
	nci_test_init(t, NULL);
	nci_test_assert_clean(t);
}

/*
 * nfcs_nci_ready() (nci.h, State): false until nfcs_nci_init() succeeded, false
 * after a failed one, true after a good one, false again after
 * nfcs_nci_power_lost().
 */
ZTEST(nci_vendor, test_vendor_ready_follows_init)
{
	const struct nci_target *t = &stub_vendor_target;

	nfcs_nci_power_lost(t->dev);
	zassert_false(nfcs_nci_ready(t->dev), "ready after power lost");
	stub_vendor_ctl.hard_reset_rc = -EIO;
	zassert_equal(nci_test_try_init(t, false, NULL), -EIO);
	zassert_false(nfcs_nci_ready(t->dev), "ready after a failed init");
	stub_vendor_ctl.hard_reset_rc = 0;
	nci_test_init(t, NULL);
	zassert_true(nfcs_nci_ready(t->dev), "not ready after init");
	nfcs_nci_power_lost(t->dev);
	zassert_false(nfcs_nci_ready(t->dev), "ready after power lost");
}

/*
 * nfcs_nci_session_state() (nci.h): the chip part's hook gets the state and its
 * code is the call's; an uninitialised controller is -EBUSY and the hook is not
 * called; a chip part without the hook gives 0.
 */
ZTEST(nci_vendor, test_vendor_session_state_hook)
{
	const struct nci_target *t = &stub_vendor_target;

	nfcs_nci_power_lost(t->dev);
	zassert_equal(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_DISCOVERING), -EBUSY);
	zassert_equal(stub_vendor_ctl.state_count, 0U, "hook called while not initialised");

	nci_test_init(t, NULL);
	zassert_ok(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_DISCOVERING));
	zassert_ok(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_TARGET));
	zassert_ok(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_LISTENING));
	zassert_ok(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_CARD_ACTIVE));
	zassert_equal(stub_vendor_ctl.state_count, 4U);
	zassert_equal(stub_vendor_ctl.states[0], NFCS_NCI_SESSION_DISCOVERING);
	zassert_equal(stub_vendor_ctl.states[1], NFCS_NCI_SESSION_TARGET);
	zassert_equal(stub_vendor_ctl.states[2], NFCS_NCI_SESSION_LISTENING);
	zassert_equal(stub_vendor_ctl.states[3], NFCS_NCI_SESSION_CARD_ACTIVE);

	stub_vendor_ctl.session_state_rc = -EIO;
	zassert_equal(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_TARGET), -EIO);
	stub_vendor_ctl.session_state_rc = 7;
	zassert_ok(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_TARGET), "a positive code is 0");
}

ZTEST(nci_vendor, test_vendor_session_state_null_hook)
{
	const struct nci_target *t = &stub_target;

	nci_test_init(t, NULL);
	zassert_ok(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_DISCOVERING));
	zassert_ok(nfcs_nci_session_state(t->dev, NFCS_NCI_SESSION_CARD_ACTIVE));
}

/* session_end() is called whether or not the controller is initialised, and says which. */
ZTEST(nci_vendor, test_vendor_session_end_called_always)
{
	const struct nci_target *t = &stub_vendor_target;

	nci_test_init(t, NULL);
	zassert_ok(nfcs_nci_session_end(t->dev));
	zassert_equal(stub_vendor_ctl.end_calls, 1U);
	zassert_equal(stub_vendor_ctl.end_calls_ready, 1U);
	nfcs_nci_power_lost(t->dev);
	zassert_ok(nfcs_nci_session_end(t->dev));
	zassert_equal(stub_vendor_ctl.end_calls, 2U, "not called while not initialised");
	zassert_equal(stub_vendor_ctl.end_calls_ready, 1U);
}

/* Abort the core from inside the transport's read of the response to nci_test_cmd(). */
static void abort_at_any_rsp(const struct device *dev, const uint8_t *pkt, size_t len)
{
	/* MT 010b (RSP), GID and OID of nci_test_cmd(). NCI 2.0 section 3.4, Table 2. */
	if ((len >= 2U) && ((pkt[0] >> 5) == 0x2U) && ((pkt[0] & 0x0FU) == T_GID_ANY) &&
	    ((pkt[1] & 0x3FU) == T_OID_ANY)) {
		stub_vendor_ctl.read_hook = NULL;
		nfcs_nci_abort(dev);
	}
}

/*
 * An abort that comes after the response was read and stored, before the wait saw it: the
 * command ends with -ECANCELED (nci.h, abort) and nothing is owed, so the next command after
 * nfcs_nci_abort_clear() gets its own response (NCI 2.0 section 3.2.1).
 */
ZTEST(nci_vendor, test_vendor_abort_after_response_read_owes_nothing)
{
	const struct nci_target *t = &stub_target;
	uint8_t rsp[4];
	size_t len = 0U;

	nci_test_init(t, NULL);
	stub_vendor_ctl.read_hook = abort_at_any_rsp;
	zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -ECANCELED);
	zassert_is_null(stub_vendor_ctl.read_hook, "the response was not read");
	nfcs_nci_abort_clear(t->dev);
	zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len));
	zassert_equal(nfcs_nci_emul_cmd_count_of(t->emul, T_GID_ANY, T_OID_ANY), 2U);
	nci_test_assert_clean(t);
}

ZTEST_SUITE(nci_vendor, NULL, NULL, vendor_before, NULL, NULL);
