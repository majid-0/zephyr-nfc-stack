/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* With the chip layer off, the stack builds although the devicetree has an NFCT node. */

#include <zephyr/devicetree.h>
#include <zephyr/ztest.h>

ZTEST_SUITE(nfct_off, NULL, NULL, NULL, NULL, NULL);

ZTEST(nfct_off, test_node_without_chip_layer)
{
	zassert_true(DT_NODE_HAS_STATUS_OKAY(DT_NODELABEL(nfct)));
	zassert_false(IS_ENABLED(CONFIG_NFC_STACK_NFCT));
}
