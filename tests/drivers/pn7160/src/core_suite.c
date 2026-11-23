/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The core suite on the PN7160, on I2C and on SPI. Its cases are the shared
 * files of tests/nci/src, built in by CMakeLists.txt; the suite itself is
 * declared here, under this application's src/, so that the test runner
 * finds every suite the application prints.
 */

#include <zephyr/ztest.h>

#include "nci_test.h"

static void nci_core_before(void *f)
{
	ARG_UNUSED(f);
	nci_fixture_before();
}

static void nci_core_after(void *f)
{
	ARG_UNUSED(f);
	nci_test_abort_cancel();
}

ZTEST_SUITE(nci_core, NULL, NULL, nci_core_before, nci_core_after, NULL);
