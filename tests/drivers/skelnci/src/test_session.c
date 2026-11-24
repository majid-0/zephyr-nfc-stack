/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (the emulated skelnci; the rule is that of nci.h, session_state() and
 *          session_end(), and of the device PM of Zephyr, pm_device_action_run())
 */

/*
 * SKELETON: what the chip part shows of the session hooks and of the rule that
 * a device in use is not suspended. A port copies it with the chip part.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/pm/device.h>
#include <zephyr/ztest.h>

#include "nci.h"
#include "nci_test.h"

static void before(void *f)
{
	ARG_UNUSED(f);
	nci_fixture_before();
}

static void after(void *f)
{
	ARG_UNUSED(f);
	nci_test_abort_cancel();
}

/* The hook takes every state of a session and no other. */
ZTEST(skelnci_session, test_session_state_hook)
{
	const struct device *dev = nci_targets[0]->dev;

	nci_test_init(nci_targets[0], NULL);
	zassert_ok(nfcs_nci_session_state(dev, NFCS_NCI_SESSION_DISCOVERING));
	zassert_ok(nfcs_nci_session_state(dev, NFCS_NCI_SESSION_TARGET));
	zassert_ok(nfcs_nci_session_state(dev, NFCS_NCI_SESSION_LISTENING));
	zassert_ok(nfcs_nci_session_state(dev, NFCS_NCI_SESSION_CARD_ACTIVE));
	zassert_true(nfcs_nci_session_state(dev, (enum nfcs_nci_session_state)99) < 0);
	zassert_ok(nfcs_nci_session_end(dev));
}

/*
 * A device in use is not suspended: -EBUSY while a session is open (without
 * runtime PM) or a reference is held (with it, which the fixture holds), and
 * after the session's end, a suspend without runtime PM.
 */
ZTEST(skelnci_session, test_suspend_refused_while_in_use)
{
	const struct device *dev = nci_targets[0]->dev;

	if (!IS_ENABLED(CONFIG_PM_DEVICE)) {
		ztest_test_skip();
		return;
	}
	nci_test_init(nci_targets[0], NULL);
	zassert_equal(pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND), -EBUSY);
	zassert_ok(nfcs_nci_session_end(dev));
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		/* The reference the fixture holds still holds it. */
		zassert_equal(pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND), -EBUSY);
		return;
	}
	zassert_ok(pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND));
	zassert_ok(pm_device_action_run(dev, PM_DEVICE_ACTION_RESUME));
}

ZTEST_SUITE(skelnci_session, NULL, NULL, before, after, NULL);
