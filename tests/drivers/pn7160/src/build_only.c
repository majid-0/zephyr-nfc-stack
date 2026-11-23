/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The build-only scenarios with a chip on one bus only: the chip part, the
 * core and the one transport build and link without the other transport.
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"

ZTEST(pn7160_build, test_build_links)
{
	const struct device *dev = DEVICE_DT_GET_ONE(nxp_pn7160);
	struct nfcs_nci_info info;
	struct pn7160_version ver;

	zassert_true(device_is_ready(dev));
	zassert_ok(nfcs_nci_init(dev, false, &info));
	zassert_ok(pn7160_version_get(dev, &ver));
}

ZTEST_SUITE(pn7160_build, NULL, NULL, NULL, NULL, NULL);
