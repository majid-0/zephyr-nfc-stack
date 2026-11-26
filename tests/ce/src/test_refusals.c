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

/* SEL_RES 20h: Type 4A (Digital 2.3 Table 20). */
static const struct nfcs_listen_a id_4a = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0x01, 0x02, 0x03},
};
static const struct nfcs_listen_b id_b = {.nfcid0 = {1, 2, 3, 4}};
/* Protocol_Type b1 0b: not configured for Type 4B (Digital 2.3 Table 33). */
static const struct nfcs_listen_b id_b_no_isodep = {
	.nfcid0 = {1, 2, 3, 4},
	.protocol_info = {0x00, 0x80, 0x71},
	.protocol_info_len = 3U,
};
/* A Protocol Info of 2 bytes (Table 28 allows 3 or 4). */
static const struct nfcs_listen_b id_b_pi_short = {
	.nfcid0 = {1, 2, 3, 4},
	.protocol_info = {0x00, 0x81},
	.protocol_info_len = 2U,
};
static const struct nfcs_listen_f id_f = {.system_code = {0xFF, 0xFF}, .nfcid2 = {0x02, 0xFE}};
static const struct nfcs_listen_v id_v = {.uid = {1, 2, 3, 4, 5, 6, 7, 0xE0}};
static uint8_t mem[64];

NFCS_CE_T2T_DEFINE(ref_t2t, &ce_id_t2t, mem, sizeof(mem), true);
NFCS_CE_FRAME_A_DEFINE(ref_frame_a, &ce_id_t2t, ce_silent_frame, NULL);
NFCS_CE_FRAME_B_DEFINE(ref_frame_b, &id_b, ce_silent_frame, NULL);
NFCS_CE_FRAME_F_DEFINE(ref_frame_f, &id_f, ce_silent_frame, NULL);
NFCS_CE_FRAME_V_DEFINE(ref_frame_v, &id_v, ce_silent_frame, NULL);
NFCS_CE_RAW_A_DEFINE(ref_raw_a, &ce_id_t2t, ce_silent_raw, NULL);
NFCS_CE_APDU_A_DEFINE(ref_apdu_a, &id_4a, NULL, 0U, ce_silent_apdu, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b, &id_b, ce_silent_apdu, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b_no_id, NULL, ce_silent_apdu, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b_no_fn, &id_b, NULL, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b_no_isodep, &id_b_no_isodep, ce_silent_apdu, NULL);
NFCS_CE_APDU_B_DEFINE(ref_apdu_b_pi_short, &id_b_pi_short, ce_silent_apdu, NULL);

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

/*
 * ce.h, NFCS_CE_APDU_B_DEFINE(): a stated Protocol Info must say Type 4B, ISO-DEP (Digital 2.3
 * Table 33, Req 7.6.2.22), and be 3 or 4 bytes (Table 28): -EINVAL before any -ENOTSUP, on a
 * radio and on a backend alike.
 */
ZTEST(ce_refusals, test_an_nfc_b_apdu_profile_must_state_iso_dep)
{
	zassert_equal(start_on(&ce_bfv_stack, &ref_apdu_b_no_isodep), -EINVAL);
	zassert_equal(start_on(&ce_bfv_stack, &ref_apdu_b_pi_short), -EINVAL);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b_no_isodep), -EINVAL);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b_pi_short), -EINVAL);
	zassert_equal(ce_both_fake->discovery_starts, 0U);
}

/*
 * backend.h listen_techs: a backend serves the NFC-B APDU kind when it listens on NFC-B, and
 * refuses it with -ENOTSUP, before discovery, when it does not.
 */
ZTEST(ce_refusals, test_a_backend_serves_apdu_on_b_as_its_listen_techs_say)
{
	ce_both_fake->caps.listen_techs = NFCS_TECH_BIT(NFCS_TECH_A);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b), -ENOTSUP);
	zassert_equal(ce_both_fake->discovery_starts, 0U);
	ce_both_fake->caps.listen_techs = NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b), apdu_a_expected());
	zassert_equal(ce_both_fake->discovery_starts,
		      IS_ENABLED(CONFIG_NFC_STACK_CE_APDU) ? 1U : 0U);
}

/*
 * A backend that listens on any technology gets every profile (stack.h, nfcs_start()), and serves
 * the ISO-DEP kinds only, on the technologies it listens on (core/listen_be.c): the frame and raw
 * kinds are refused whatever it listens on, and the radio of the node is not asked.
 */
ZTEST(ce_refusals, test_a_backend_refuses_every_kind_but_iso_dep)
{
	ce_both_fake->caps.listen_techs = NFCS_TECH_BIT(NFCS_TECH_A);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_a), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_b), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_f), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_v), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_raw_a), -ENOTSUP);
	/* NFC-A only: the NFC-B APDU kind is refused from listen_techs; NFC-A is served. */
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_a), apdu_a_expected());
	zassert_equal(ce_both_fake->discovery_starts,
		      IS_ENABLED(CONFIG_NFC_STACK_CE_APDU) ? 1U : 0U);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

/*
 * A backend that listens on no technology (the fake's default): the profile goes to the node's
 * radio, a fake that listens on NFC-A (caps_full of common.c), which answers as ce_stack does.
 */
ZTEST(ce_refusals, test_a_backend_that_does_not_listen_leaves_the_profile_to_the_radio)
{
	zassert_equal(start_on(&ce_both_stack, &ref_t2t), 0);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_a), 0);
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_a), apdu_a_expected());
	zassert_equal(start_on(&ce_both_stack, &ref_frame_b), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_f), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_frame_v), -ENOTSUP);
	zassert_equal(start_on(&ce_both_stack, &ref_raw_a), -ENOTSUP);
	/* ATTRIB is not answered by the stack on a radio (ce.h). */
	zassert_equal(start_on(&ce_both_stack, &ref_apdu_b), -ENOTSUP);
	zassert_equal(ce_both_fake->discovery_starts, 0U);
}

ZTEST_SUITE(ce_refusals, NULL, NULL, ce_before, ce_after, NULL);
