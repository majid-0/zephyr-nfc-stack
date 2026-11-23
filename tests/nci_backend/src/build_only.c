/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* A build without CONFIG_NFC_STACK_NCI_BACKEND: the chip part and the NCI core link on their own.
 */

#include <zephyr/device.h>
#include <zephyr/ztest.h>

ZTEST(nci_backend_off, test_chip_ready)
{
	zassert_true(device_is_ready(DEVICE_DT_GET(DT_NODELABEL(nfc))));
}

ZTEST_SUITE(nci_backend_off, NULL, NULL, NULL, NULL, NULL);
