/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Without CONFIG_NFC_STACK_CE: a profile to emulate is refused before the radio is touched. */

#include <errno.h>

#include <zephyr/ztest.h>

#include "common.h"

static uint8_t mem[64];
NFCS_CE_T2T_DEFINE(no_ce_tag, &ce_id_t2t, mem, sizeof(mem), false);

ZTEST(ce_off, test_emulation_is_not_built)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &no_ce_tag};

	zassert_false(IS_ENABLED(CONFIG_NFC_STACK_CE));
	zassert_equal(nfcs_start(&ce_stack, &cfg), -ENOTSUP);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
	zassert_equal(nfcs_stop(&ce_stack), -EALREADY);
}

ZTEST_SUITE(ce_off, NULL, NULL, ce_before, ce_after, NULL);
