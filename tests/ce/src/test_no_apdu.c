/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* A build without the APDU handler kind: such a profile is defined, and refused at start. */

#include <errno.h>

#include <zephyr/ztest.h>

#include "common.h"

static enum nfcs_ce_action apdu_fn(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_cap);
	*rsp_len = 0U;
	return NFCS_CE_SILENT;
}

static const struct nfcs_listen_a id4 = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0x01, 0x02, 0x03},
};
NFCS_CE_APDU_A_DEFINE(no_apdu_card, &id4, NULL, 0U, apdu_fn, NULL);

ZTEST(ce_no_apdu, test_an_apdu_profile_is_not_supported)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &no_apdu_card};

	zassert_equal(nfcs_start(&ce_stack, &cfg), -ENOTSUP);
	zassert_false(ce_fake.claimed);
}

ZTEST_SUITE(ce_no_apdu, NULL, NULL, ce_before, ce_after, NULL);
