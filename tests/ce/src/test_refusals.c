/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20 (SEL_RES of a Type 4A tag)
 */

/*
 * Which kind starts on which radio, decided from the radio's capability
 * table: the listen sides of rf_st25r3916 and rf_nfct as their tables state
 * them, the fake that listens on every technology, and a backend.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static enum nfcs_ce_action frame_fn(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				    size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_cap);
	*rsp_bits = 0U;
	return NFCS_CE_SILENT;
}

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

static enum nfcs_ce_action raw_fn(void *user, const uint8_t *cmd, const uint8_t *cmd_par,
				  size_t cmd_bits, uint8_t *rsp, uint8_t *rsp_par, size_t rsp_cap,
				  size_t *rsp_bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_par);
	ARG_UNUSED(cmd_bits);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_par);
	ARG_UNUSED(rsp_cap);
	*rsp_bits = 0U;
	return NFCS_CE_SILENT;
}

/* SEL_RES 20h: Type 4A (Digital 2.3 Table 20). */
static const struct nfcs_listen_a id_4a = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0x01, 0x02, 0x03},
};
static const struct nfcs_listen_b id_b = {.nfcid0 = {1, 2, 3, 4}};
static const struct nfcs_listen_f id_f = {.system_code = {0xFF, 0xFF}, .nfcid2 = {0x02, 0xFE}};
static const struct nfcs_listen_v id_v = {.uid = {1, 2, 3, 4, 5, 6, 7, 0xE0}};
static uint8_t mem[64];

NFCS_CE_T2T_DEFINE(ref_t2t, &ce_id_t2t, mem, sizeof(mem), true);
NFCS_CE_FRAME_A_DEFINE(ref_frame_a, &ce_id_t2t, frame_fn, NULL);
NFCS_CE_FRAME_B_DEFINE(ref_frame_b, &id_b, frame_fn, NULL);
NFCS_CE_FRAME_F_DEFINE(ref_frame_f, &id_f, frame_fn, NULL);
NFCS_CE_FRAME_V_DEFINE(ref_frame_v, &id_v, frame_fn, NULL);
NFCS_CE_RAW_A_DEFINE(ref_raw_a, &ce_id_t2t, raw_fn, NULL);
NFCS_CE_APDU_A_DEFINE(ref_apdu_a, &id_4a, NULL, 0U, apdu_fn, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b, &id_b, apdu_fn, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b_no_id, NULL, apdu_fn, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b_no_fn, &id_b, NULL, NULL);

static int start_on(struct nfcs_stack *stack, const struct nfcs_ce_profile *p)
{
	const struct nfcs_discovery_cfg cfg = {.listen = p};
	int ret = nfcs_start(stack, &cfg);

	if (ret == 0) {
		zassert_equal(nfcs_stop(stack), 0);
	}
	return ret;
}

/* What the APDU kind gives on a radio that can carry ISO-DEP on NFC-A. */
static int apdu_a_expected(void)
{
	return IS_ENABLED(CONFIG_NFC_STACK_CE_APDU) ? 0 : -ENOTSUP;
}

ZTEST(ce_refusals, test_st25r3916_listens_on_nfc_a_only)
{
	zassert_equal(start_on(&ce_st25r_stack, &ref_t2t), 0);
	zassert_equal(start_on(&ce_st25r_stack, &ref_frame_a), 0);
	zassert_equal(start_on(&ce_st25r_stack, &ref_apdu_a), apdu_a_expected());
	/* No caller parity in listen (rf_st25r3916.c). */
	zassert_equal(start_on(&ce_st25r_stack, &ref_raw_a), -ENOTSUP);
	zassert_equal(start_on(&ce_st25r_stack, &ref_frame_b), -ENOTSUP);
	zassert_equal(start_on(&ce_st25r_stack, &ref_frame_f), -ENOTSUP);
	zassert_equal(start_on(&ce_st25r_stack, &ref_frame_v), -ENOTSUP);
	zassert_equal(start_on(&ce_st25r_stack, &ref_apdu_b), -ENOTSUP);
}

ZTEST(ce_refusals, test_nfct_listens_on_nfc_a_only)
{
	zassert_equal(start_on(&ce_nfct_stack, &ref_t2t), 0);
	zassert_equal(start_on(&ce_nfct_stack, &ref_frame_a), 0);
	zassert_equal(start_on(&ce_nfct_stack, &ref_apdu_a), apdu_a_expected());
	zassert_equal(start_on(&ce_nfct_stack, &ref_raw_a), 0);
	zassert_equal(start_on(&ce_nfct_stack, &ref_frame_b), -ENOTSUP);
	zassert_equal(start_on(&ce_nfct_stack, &ref_frame_f), -ENOTSUP);
	zassert_equal(start_on(&ce_nfct_stack, &ref_frame_v), -ENOTSUP);
	zassert_equal(start_on(&ce_nfct_stack, &ref_apdu_b), -ENOTSUP);
}

ZTEST(ce_refusals, test_the_fake_listens_on_every_technology_but_not_apdu_on_b)
{
	zassert_equal(start_on(&ce_bfv_stack, &ref_frame_a), 0);
	zassert_equal(start_on(&ce_bfv_stack, &ref_frame_b), 0);
	zassert_equal(start_on(&ce_bfv_stack, &ref_frame_f), 0);
	zassert_equal(start_on(&ce_bfv_stack, &ref_frame_v), 0);
	zassert_equal(start_on(&ce_bfv_stack, &ref_apdu_a), apdu_a_expected());
	/* ATTRIB is not answered by the stack on a radio (ce.h). */
	zassert_equal(start_on(&ce_bfv_stack, &ref_apdu_b), -ENOTSUP);
}

ZTEST(ce_refusals, test_a_malformed_nfc_b_apdu_profile_is_einval_first)
{
	zassert_equal(start_on(&ce_bfv_stack, &ref_apdu_b_no_id), -EINVAL);
	zassert_equal(start_on(&ce_bfv_stack, &ref_apdu_b_no_fn), -EINVAL);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b_no_fn), -EINVAL);
}

ZTEST(ce_refusals, test_a_backend_refuses_every_kind_but_iso_dep_on_nfc_a)
{
	zassert_equal(start_on(&ce_both_stack, &ref_frame_a), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_b), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_f), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_v), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_raw_a), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b), -ENOTSUP);
	/* The fake backend states no listen technology: refused from its capabilities. */
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_a), -ENOTSUP);
	zassert_equal(ce_both_fake->discovery_starts, 0U);
}

ZTEST_SUITE(ce_refusals, NULL, NULL, ce_before, ce_after, NULL);
