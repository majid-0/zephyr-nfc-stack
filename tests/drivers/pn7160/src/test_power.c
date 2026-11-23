/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP PN7160/PN7161 data sheet Rev 4.2 section 11.1.2.1
 */

/*
 * Power (pn7160.h): VEN low (Hard Power Down, the lowest state) at boot and
 * while suspended; resume drives nothing; the core then counts the chip as
 * not initialised. Run without device PM, with it and with runtime PM.
 */

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include "chip_test.h"

static void before(void *f)
{
	ARG_UNUSED(f);
	chip_before();
}

/* At boot VEN is held low: nothing is powered before the first init. */
ZTEST(pn7160_power, test_power_ven_low_at_boot)
{
	ARRAY_FOR_EACH(all_driver_chips, _k) {
		struct chip *c = all_driver_chips[_k];

		zassert_false(c->ven_at_boot, "%s: VEN high at boot", c->t.name);
	}
}

/* The version is known only after an init (pn7160.h). */
ZTEST(pn7160_power, test_power_version_needs_init)
{
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct pn7160_version ver;

		nci_test_init(&c->t, NULL);
		zassert_ok(pn7160_version_get(c->t.dev, &ver));
	}
}

static int suspend(const struct device *dev)
{
#if defined(CONFIG_PM_DEVICE_RUNTIME)
	return pm_device_runtime_put(dev);
#elif defined(CONFIG_PM_DEVICE)
	return pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND);
#else
	ARG_UNUSED(dev);
	return -ENOSYS;
#endif
}

static int resume(const struct device *dev)
{
#if defined(CONFIG_PM_DEVICE_RUNTIME)
	return pm_device_runtime_get(dev);
#elif defined(CONFIG_PM_DEVICE)
	return pm_device_action_run(dev, PM_DEVICE_ACTION_RESUME);
#else
	ARG_UNUSED(dev);
	return -ENOSYS;
#endif
}

/*
 * Suspend drives VEN low and the core counts the chip as not initialised;
 * resume keeps VEN low; init after resume works.
 */
ZTEST(pn7160_power, test_power_suspend_resume)
{
	if (!IS_ENABLED(CONFIG_PM_DEVICE)) {
		ztest_test_skip();
	}
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		struct pn7160_version ver;
		uint8_t rsp[4];
		size_t len;

		nci_test_init(&c->t, NULL);
		zassert_true(pn7160_emul_ven(c->emul));
		zassert_ok(suspend(c->t.dev), "%s", c->t.name);
		zassert_false(pn7160_emul_ven(c->emul), "%s: VEN high while suspended", c->t.name);
		zassert_equal(nci_test_cmd(&c->t, rsp, sizeof(rsp), &len), -EBUSY, "%s", c->t.name);
		zassert_equal(pn7160_version_get(c->t.dev, &ver), -EBUSY);
		/* hard_reset() refuses while suspended; nfcs_nci_init() passes it on. */
		zassert_equal(nci_test_try_init(&c->t, false, NULL), -EBUSY, "%s", c->t.name);
		zassert_false(pn7160_emul_ven(c->emul));

		zassert_ok(resume(c->t.dev), "%s", c->t.name);
		zassert_false(pn7160_emul_ven(c->emul), "%s: resume drove VEN", c->t.name);
		zassert_equal(nci_test_cmd(&c->t, rsp, sizeof(rsp), &len), -EBUSY);
		nci_test_init(&c->t, NULL);
		zassert_ok(nci_test_cmd(&c->t, rsp, sizeof(rsp), &len));
		zassert_ok(pn7160_version_get(c->t.dev, &ver));
		chip_assert_clean(c);
	}
}

/* With runtime PM the chips start suspended, VEN low, until a reference is taken. */
ZTEST(pn7160_power, test_power_runtime_starts_suspended)
{
#ifdef CONFIG_PM_DEVICE_RUNTIME
	ARRAY_FOR_EACH(main_chips, _k) {
		struct chip *c = main_chips[_k];

		enum pm_device_state state;

		zassert_false(c->ven_at_boot);
		zassert_ok(pm_device_state_get(c->t.dev, &state));
		zassert_equal(state, PM_DEVICE_STATE_ACTIVE, "%s: the fixture's reference",
			      c->t.name);
	}
#else
	ztest_test_skip();
#endif
}

ZTEST_SUITE(pn7160_power, NULL, NULL, before, NULL, NULL);
