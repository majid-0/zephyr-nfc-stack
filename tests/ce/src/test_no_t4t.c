/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* A build without Type 4 tag emulation: such a profile is defined, and refused at start. */

#include <errno.h>

#include <zephyr/ztest.h>

#include "common.h"

static const struct nfcs_listen_a id4 = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0x01, 0x02, 0x03},
};
static uint8_t msg[16];
static size_t msg_len;
NFCS_CE_T4T_DEFINE(no_t4t_tag, &id4, msg, sizeof(msg), &msg_len, false);

ZTEST(ce_no_t4t, test_a_type_4_profile_is_not_supported)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &no_t4t_tag};

	zassert_equal(nfcs_start(&ce_stack, &cfg), -ENOTSUP);
	zassert_false(ce_fake.claimed);
}

ZTEST_SUITE(ce_no_t4t, NULL, NULL, ce_before, ce_after, NULL);
