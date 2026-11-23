/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 7.1 (Table 68), 7.3 (Table 78) and 8.3.2 (Table 95);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Table 9),
 *          6.8.2 (SEL_RES, Table 20) and 14.6.2 (the RATS Response, Table 58, Req 14.6.2.6)
 */

/*
 * The activation data the NCI backend reports with ACTIVATED (backend.h,
 * stack.h), taken from RF_INTF_ACTIVATED_NTF: SENS_RES and SEL_RES from the
 * NFC-A Poll Mode parameters, and the RATS Response from the ISO-DEP
 * activation parameters, cut to NFCS_ISO_DEP_ATS_MAX bytes.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "fixture.h"

static const uint8_t id4[] = {0x31, 0x42, 0x53, 0x64};
static const uint8_t id7[] = {0x04, 0x51, 0x62, 0x73, 0x84, 0x95, 0xA6};

/* SEL_RES of a Type 4A device. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T4A 0x20U

/* A card that never answers a command: these cases only activate it. */
static enum nfcs_nci_emul_rf_result silent(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans,
					   size_t cap, size_t *ans_len, uint8_t *last_bits)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	ARG_UNUSED(ans);
	ARG_UNUSED(cap);
	ARG_UNUSED(ans_len);
	ARG_UNUSED(last_bits);

	return NFCS_NCI_EMUL_RF_SILENT;
}

/*
 * An ISO-DEP card with SENS_RES 04h 03h (byte 1 single-size NFCID1 and bit
 * frame SDD, byte 2 a value unlike byte 1, so that the order shows) and a
 * RATS Response of @p n bytes from T0 on.
 */
static void add_card(uint8_t slot, const uint8_t *rats, size_t n)
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_ISO_DEP,
		.sens_res = {0x04, 0x03},
		.nfcid1_len = sizeof(id4),
		.sel_res = DOC_SEL_RES_T4A,
		.rats_res_len = (uint8_t)n,
		.frame = silent,
	};

	memcpy(t.nfcid1, id4, sizeof(id4));
	memcpy(t.rats_res, rats, n);
	zassert_ok(nfcs_nci_emul_rf_add(fx_nci(), slot, &t));
}

static struct nfcs_backend_event wait_activated(void)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(fx_be->api->wait_event(fx_be, &evt, fx_conf.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED, "event %d", evt.type);

	return evt;
}

ZTEST(nci_activation_data, test_type_2_tag_has_nfca_data_and_no_ats)
{
	struct nfcs_backend_event evt;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], id7, sizeof(id7)));
	fx_start();
	evt = wait_activated();
	zassert_equal(evt.target.protocol, NFCS_PROTO_T2T);
	/* What the tag model answers: 41h 00h for a double-size NFCID1, SEL_RES 00h. */
	zassert_equal(evt.nfca.sens_res[0], 0x41U, "SENS_RES %02x %02x", evt.nfca.sens_res[0],
		      evt.nfca.sens_res[1]);
	zassert_equal(evt.nfca.sens_res[1], 0x00U);
	zassert_equal(evt.nfca.sel_res, NCI_RF_SEL_RES_T2T);
	zassert_equal(evt.iso_dep.ats_len, 0U);
}

ZTEST(nci_activation_data, test_iso_dep_card_has_its_ats_from_t0_on)
{
	/* T0 78h, TA 80h, TB 70h, TC 02h, three historical bytes: TL would be 8. */
	static const uint8_t rats[] = {0x78, 0x80, 0x70, 0x02, 0x4A, 0x4B, 0x4C};
	struct nfcs_backend_event evt;

	add_card(0, rats, sizeof(rats));
	fx_start();
	evt = wait_activated();
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(evt.nfca.sens_res[0], 0x04U, "SENS_RES %02x %02x", evt.nfca.sens_res[0],
		      evt.nfca.sens_res[1]);
	zassert_equal(evt.nfca.sens_res[1], 0x03U);
	zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T4A);
	zassert_equal(evt.iso_dep.ats_len, sizeof(rats), "ats_len %u", evt.iso_dep.ats_len);
	zassert_mem_equal(evt.iso_dep.ats, rats, sizeof(rats));
}

ZTEST(nci_activation_data, test_an_ats_longer_than_20_bytes_is_cut)
{
	/* 20 bytes from T0 on: TL would be 21, above Req 14.6.2.6. */
	uint8_t rats[NFCS_NCI_EMUL_RF_RATS_MAX] = {0x78, 0x80, 0x70, 0x02};
	struct nfcs_backend_event evt;

	for (size_t i = 4U; i < sizeof(rats); i++) {
		rats[i] = (uint8_t)(0x30U + i);
	}
	add_card(0, rats, sizeof(rats));
	fx_start();
	evt = wait_activated();
	zassert_equal(evt.iso_dep.ats_len, NFCS_ISO_DEP_ATS_MAX, "ats_len %u", evt.iso_dep.ats_len);
	zassert_mem_equal(evt.iso_dep.ats, rats, NFCS_ISO_DEP_ATS_MAX);
}

ZTEST(nci_activation_data, test_the_selected_one_of_two_has_its_own_data)
{
	static const uint8_t rats[] = {0x78, 0x80, 0x70, 0x02, 0x5A};
	struct nfcs_backend_event evt = {0};

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], id7, sizeof(id7)));
	add_card(1, rats, sizeof(rats));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, fx_conf.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
	zassert_equal(evt.count, 2U);
	for (uint8_t i = 0U; i < 2U; i++) {
		zassert_ok(fx_be->api->select(fx_be, i));
		evt = wait_activated();
		if (evt.target.protocol == NFCS_PROTO_ISO_DEP) {
			zassert_mem_equal(evt.target.id, id4, sizeof(id4));
			zassert_equal(evt.nfca.sens_res[0], 0x04U);
			zassert_equal(evt.nfca.sens_res[1], 0x03U);
			zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T4A);
			zassert_equal(evt.iso_dep.ats_len, sizeof(rats));
			zassert_mem_equal(evt.iso_dep.ats, rats, sizeof(rats));
		} else {
			zassert_mem_equal(evt.target.id, id7, sizeof(id7));
			zassert_equal(evt.nfca.sens_res[0], 0x41U);
			zassert_equal(evt.nfca.sel_res, NCI_RF_SEL_RES_T2T);
			zassert_equal(evt.iso_dep.ats_len, 0U);
		}
		if (i == 0U) {
			/* Back to the two candidates: drop it, then take the other. */
			zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
			zassert_ok(fx_be->api->wait_event(fx_be, &evt, fx_conf.find_timeout));
			zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
		}
	}
}

ZTEST_SUITE(nci_activation_data, NULL, NULL, conf_before, conf_after, NULL);
