/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.1 and 8.13.2 (disabled state,
 *          crystal oscillator)
 */

/* Device PM: without it, with it and with runtime PM (the scenarios of testcase.yaml). */

#include <errno.h>

#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>

#include "common.h"

ZTEST(nfct, test_power_closed_is_disabled_and_clock_off)
{
	t_listen(&t_id4);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_true(nfct_model_clock_on());
	zassert_equal(nfct_close(t_dev), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
	zassert_false(nfct_model_clock_on());
	zassert_equal(nfct_model_reg(NFCT_INTEN), 0U);
}

ZTEST(nfct, test_power_device_pm)
{
#if defined(CONFIG_PM_DEVICE)
	enum pm_device_state state;

	t_open();
	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_action_run(t_dev, PM_DEVICE_ACTION_SUSPEND), -EBUSY);
	}
	zassert_equal(nfct_close(t_dev), 0);
	zassert_equal(pm_device_state_get(t_dev, &state), 0);
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		/* The reference of nfct_open() is given back: suspended again. */
		zassert_equal(state, PM_DEVICE_STATE_SUSPENDED);
		t_open();
		zassert_equal(pm_device_state_get(t_dev, &state), 0);
		zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
	} else {
		zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
		zassert_equal(pm_device_action_run(t_dev, PM_DEVICE_ACTION_SUSPEND), 0);
		zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
		zassert_equal(pm_device_action_run(t_dev, PM_DEVICE_ACTION_RESUME), 0);
		t_listen(&t_id4);
	}
#else
	ztest_test_skip();
#endif
}
