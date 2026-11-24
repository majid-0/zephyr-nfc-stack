/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Table 9),
 *          6.8.2 (SEL_RES, Table 20) and 14.6.2 (the RATS Response, Table 58, Req 14.6.2.6);
 *          include/nfc_stack/stack.h (struct nfcs_backend_event, the activation data)
 */

/*
 * The activation data a backend reports with ACTIVATED (backend.h, stack.h):
 * SENS_RES and SEL_RES of an NFC-A target, and for an ISO-DEP one the RATS
 * Response from T0 on, cut to NFCS_ISO_DEP_ATS_MAX bytes.
 */

#include <string.h>

#include "be_conf.h"

/* SEL_RES 00h: Type 2 tag; 20h: Type 4A. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T2T 0x00U
#define DOC_SEL_RES_T4A 0x20U

/* The SENS_RES of a double-size NFCID1 with bit frame SDD in b1, then 00h. Digital 2.3 Table 9. */
#define DOC_SENS_RES_7_0 0x41U
#define DOC_SENS_RES_7_1 0x00U

static struct nfcs_backend_event wait_activated(void)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(BE_CONF_API->wait_event(BE_CONF_BE, &evt, be_conf_target.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED, "event %d", evt.type);

	return evt;
}

ZTEST(be_conf_activation, test_type_2_tag_has_nfca_data_and_no_ats)
{
	struct nfcs_backend_event evt;

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id7,
					  sizeof(be_conf_id7)));
	be_conf_start();
	evt = wait_activated();
	zassert_equal(evt.target.protocol, NFCS_PROTO_T2T);
	zassert_equal(evt.nfca.sens_res[0], DOC_SENS_RES_7_0, "SENS_RES %02x %02x",
		      evt.nfca.sens_res[0], evt.nfca.sens_res[1]);
	zassert_equal(evt.nfca.sens_res[1], DOC_SENS_RES_7_1);
	zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T2T);
	zassert_equal(evt.iso_dep.ats_len, 0U);
}

ZTEST(be_conf_activation, test_iso_dep_card_has_its_ats_from_t0_on)
{
	/* T0 78h, TA 80h, TB 70h, TC 02h, three historical bytes: TL would be 8. */
	static const uint8_t ats[] = {0x78, 0x80, 0x70, 0x02, 0x4A, 0x4B, 0x4C};
	struct nfcs_backend_event evt;
	uint8_t sens_res[2] = {0};

	BE_CONF_NEED(be_conf_target.add_isodep != NULL);
	zassert_ok(be_conf_target.add_isodep(0, be_conf_id4, sizeof(be_conf_id4), ats, sizeof(ats),
					     sens_res));
	be_conf_start();
	evt = wait_activated();
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	/* Byte 1 first, as on air; the fixture gave the two bytes unlike each other. */
	zassert_equal(evt.nfca.sens_res[0], sens_res[0], "SENS_RES %02x %02x", evt.nfca.sens_res[0],
		      evt.nfca.sens_res[1]);
	zassert_equal(evt.nfca.sens_res[1], sens_res[1]);
	zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T4A);
	zassert_equal(evt.iso_dep.ats_len, sizeof(ats), "ats_len %u", evt.iso_dep.ats_len);
	zassert_mem_equal(evt.iso_dep.ats, ats, sizeof(ats));
}

ZTEST(be_conf_activation, test_an_ats_longer_than_the_most_is_cut)
{
	/* The longest the fixture's card sends from T0 on: TL above Req 14.6.2.6's 20. */
	uint8_t ats[32] = {0x78, 0x80, 0x70, 0x02};
	struct nfcs_backend_event evt;
	uint8_t sens_res[2] = {0};
	size_t n = be_conf_target.ats_longest;

	BE_CONF_NEED(be_conf_target.add_isodep != NULL);
	zassert_true(n > NFCS_ISO_DEP_ATS_MAX && n <= sizeof(ats), "ats_longest %zu", n);
	for (size_t i = 4U; i < n; i++) {
		ats[i] = (uint8_t)(0x30U + i);
	}
	zassert_ok(
		be_conf_target.add_isodep(0, be_conf_id4, sizeof(be_conf_id4), ats, n, sens_res));
	be_conf_start();
	evt = wait_activated();
	zassert_equal(evt.iso_dep.ats_len, NFCS_ISO_DEP_ATS_MAX, "ats_len %u", evt.iso_dep.ats_len);
	zassert_mem_equal(evt.iso_dep.ats, ats, NFCS_ISO_DEP_ATS_MAX);
}

ZTEST(be_conf_activation, test_the_selected_one_of_two_has_its_own_data)
{
	static const uint8_t ats[] = {0x78, 0x80, 0x70, 0x02, 0x5A};
	struct nfcs_backend_event evt = {0};
	uint8_t sens_res[2] = {0};

	BE_CONF_NEED(be_conf_target.add_isodep != NULL);
	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id7,
					  sizeof(be_conf_id7)));
	zassert_ok(be_conf_target.add_isodep(1, be_conf_id4, sizeof(be_conf_id4), ats, sizeof(ats),
					     sens_res));
	be_conf_start();
	zassert_ok(BE_CONF_API->wait_event(BE_CONF_BE, &evt, be_conf_target.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
	zassert_equal(evt.count, 2U);
	for (uint8_t i = 0U; i < 2U; i++) {
		zassert_ok(BE_CONF_API->select(BE_CONF_BE, i, test_cand_proto(BE_CONF_BE, i)));
		evt = wait_activated();
		if (evt.target.protocol == NFCS_PROTO_ISO_DEP) {
			zassert_mem_equal(evt.target.id, be_conf_id4, sizeof(be_conf_id4));
			if (be_conf_target.sens_res_of_selected) {
				zassert_equal(evt.nfca.sens_res[0], sens_res[0]);
				zassert_equal(evt.nfca.sens_res[1], sens_res[1]);
			}
			zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T4A);
			zassert_equal(evt.iso_dep.ats_len, sizeof(ats));
			zassert_mem_equal(evt.iso_dep.ats, ats, sizeof(ats));
		} else {
			zassert_mem_equal(evt.target.id, be_conf_id7, sizeof(be_conf_id7));
			if (be_conf_target.sens_res_of_selected) {
				zassert_equal(evt.nfca.sens_res[0], DOC_SENS_RES_7_0);
				zassert_equal(evt.nfca.sens_res[1], DOC_SENS_RES_7_1);
			}
			zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T2T);
			zassert_equal(evt.iso_dep.ats_len, 0U);
		}
		if (i == 0U) {
			/* Back to the two candidates: drop it, then take the other. */
			zassert_ok(BE_CONF_API->deactivate(BE_CONF_BE, NFCS_RELEASE_DROP));
			zassert_ok(BE_CONF_API->wait_event(BE_CONF_BE, &evt,
							   be_conf_target.find_timeout));
			zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
		}
	}
}
