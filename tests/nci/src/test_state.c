/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.1, 4.2, 4.4.4
 */

/* State of an instance (nci.h, State), abort, and the core's own interrupt entries. */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "nci_test.h"

/* Every call but init and abort needs an initialised controller: -EBUSY before (nci.h). */
ZTEST(nci_core, test_state_before_init)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		zassert_equal(nci_cmd_before_init[_i], -EBUSY,
			      "%s: nfcs_nci_cmd() before any init gave %d", t->name,
			      nci_cmd_before_init[_i]);
	}
}

/* After nfcs_nci_power_lost() every call but init and abort returns -EBUSY (nci.h). */
ZTEST(nci_core, test_state_power_lost)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t data[1] = {0};
		uint8_t buf[4];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		uint8_t rsp[4];
		size_t len;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, 1U);
		nfcs_nci_power_lost(t->dev);
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EBUSY, "%s", t->name);
		zassert_equal(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(10)), -EBUSY, "%s", t->name);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, data, 1U, K_MSEC(10)), -EBUSY, "%s",
			      t->name);
		nfcs_nci_abort_clear(t->dev);
		nci_test_init(t, NULL);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		/* Initialised again with the Static RF Connection closed (nci.h). */
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, data, 1U, K_MSEC(10)), -ENOTCONN);
	}
}

/* Argument check of nfcs_nci_init(): nothing touched (nci.h). */
ZTEST(nci_core, test_state_init_arguments)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_stats s;

		zassert_equal(nfcs_nci_init(t->dev, false, NULL), -EINVAL);
		nfcs_nci_emul_stats_get(t->emul, &s);
		zassert_equal(s.hard_resets, 0U, "%s: reset with no info", t->name);
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), 0U);
	}
}

static void expect_canceled_within(const struct nci_target *t, int ret, int64_t t0, uint32_t at_ms,
				   const char *what)
{
	uint32_t us = nci_test_us_since(t0);

	zassert_equal(ret, -ECANCELED, "%s: %s gave %d", t->name, what, ret);
	zassert_true(us <= at_ms * 1000U + NCI_TEST_SLACK_US, "%s: %s ended after %u us", t->name,
		     what, us);
}

/*
 * nfcs_nci_abort() from an interrupt ends every wait with -ECANCELED, and
 * every later blocking call until nfcs_nci_abort_clear() (nci.h).
 */
ZTEST(nci_core, test_state_abort_ends_every_wait)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script silent = {
			.mode = NFCS_NCI_EMUL_SILENT,
		};
		/* After the boot time, so that the init waits for its first response. */
		uint32_t at_ms = t->desc->boot_time_us / 1000U + 20U;
		uint8_t data[30] = {0};
		uint8_t buf[4];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		uint8_t rsp[4];
		size_t len;
		int64_t t0;
		int ret;

		/* Response wait of the init. */
		silent.gid = T_GID_CORE;
		silent.oid = T_OID_RESET;
		zassert_ok(nfcs_nci_emul_script(t->emul, &silent));
		nci_test_abort_after(t->dev, at_ms);
		t0 = k_uptime_ticks();
		ret = nci_test_try_init(t, false, NULL);
		expect_canceled_within(t, ret, t0, at_ms, "init");
		zassert_equal(nfcs_nci_emul_scripts_left(t->emul), 0U,
			      "%s: CORE_RESET_CMD not sent before the abort", t->name);
		nfcs_nci_abort_clear(t->dev);

		/* Response wait of a command. */
		nci_test_init(t, NULL);
		silent.gid = T_GID_ANY;
		silent.oid = T_OID_ANY;
		zassert_ok(nfcs_nci_emul_script(t->emul, &silent));
		nci_test_abort_after(t->dev, 20U);
		t0 = k_uptime_ticks();
		ret = nci_test_cmd(t, rsp, sizeof(rsp), &len);
		expect_canceled_within(t, ret, t0, 20U, "cmd");
		zassert_true(nci_test_isr_ran_in_isr());

		/* Sticky: every blocking call, at once. */
		t0 = k_uptime_ticks();
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -ECANCELED);
		zassert_equal(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)), -ECANCELED);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, data, 1U, K_MSEC(100)), -ECANCELED);
		zassert_equal(nci_test_try_init(t, false, NULL), -ECANCELED);
		zassert_true(nci_test_us_since(t0) <= NCI_TEST_SLACK_US);
		nfcs_nci_abort_clear(t->dev);

		/* Message wait. */
		nci_test_init(t, NULL);
		nci_test_abort_after(t->dev, 20U);
		t0 = k_uptime_ticks();
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_SECONDS(2));
		expect_canceled_within(t, ret, t0, 20U, "wait_msg");
		nfcs_nci_abort_clear(t->dev);

		/* Credit wait. */
		nci_test_init(t, NULL);
		nfcs_nci_emul_credit_mode(t->emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
		nci_test_activate(t, 10U, 1U);
		nci_test_abort_after(t->dev, 20U);
		t0 = k_uptime_ticks();
		ret = NCI_TEST_DATA_SEND(t->dev, data, sizeof(data), K_SECONDS(2));
		expect_canceled_within(t, ret, t0, 20U, "data_send");
		nfcs_nci_abort_clear(t->dev);
		nci_test_init(t, NULL);
	}
}

/* The boot wait of the init ends on abort too (nci.h, nfcs_nci_init() bound). */
ZTEST(nci_core, test_state_abort_ends_boot_wait)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t at_ms = t->desc->boot_time_us / 2000U;
		int64_t t0;
		int ret;

		if (at_ms == 0U) {
			continue;
		}
		nci_test_abort_after(t->dev, at_ms);
		t0 = k_uptime_ticks();
		ret = nci_test_try_init(t, false, NULL);
		expect_canceled_within(t, ret, t0, at_ms, "boot wait");
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), 0U, "%s: sent during the boot time",
			      t->name);
		nfcs_nci_abort_clear(t->dev);
		nci_test_init(t, NULL);
	}
}

/*
 * A response owed after an abort stays owed over nfcs_nci_abort_clear(): the
 * next command waits for it first (NCI 2.0 section 3.2.1).
 */
ZTEST(nci_core, test_state_owed_response_after_abort)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script late = {
			.gid = T_GID_ANY,
			.oid = T_OID_ANY,
			.delay_us = 40000U,
		};
		uint8_t rsp[4];
		size_t len;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &late));
		nci_test_abort_after(t->dev, 10U);
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -ECANCELED, "%s", t->name);
		nfcs_nci_abort_clear(t->dev);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		zassert_equal(nfcs_nci_emul_cmd_count_of(t->emul, T_GID_ANY, T_OID_ANY), 2U);
		nci_test_assert_clean(t);
	}
}
