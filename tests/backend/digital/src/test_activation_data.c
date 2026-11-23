/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Table 9),
 *          6.8.2 (SEL_RES, Table 20) and 14.6.2 (the RATS Response, Table 58, Reqs 14.6.2.4
 *          to 14.6.2.6)
 */

/*
 * The activation data the digital backend reports with ACTIVATED (backend.h,
 * stack.h): SENS_RES and SEL_RES of an NFC-A target, and the RATS Response
 * from T0 on for an ISO-DEP one, cut to NFCS_ISO_DEP_ATS_MAX bytes.
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id4[] = {0x21, 0x22, 0x23, 0x24};
static const uint8_t id7[] = {0x04, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56};

/* SEL_RES 00h: Type 2 tag. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T2T 0x00U

ZTEST_SUITE(digital_activation_data, NULL, NULL, iso_before, iso_after, NULL);

static struct nfcs_backend_event activated(void)
{
	test_start();

	return test_wait(TEST_EVENT_TIMEOUT, 0);
}

ZTEST(digital_activation_data, test_type_2_tag_has_nfca_data_and_no_ats)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T2T);
	evt = activated();
	test_expect_activated(&evt, id7, sizeof(id7));
	/* Byte 1 first, as on air: double-size NFCID1 (Table 10), byte 2 00h. */
	zassert_equal(evt.nfca.sens_res[0], TEST_SENS_RES_7, "SENS_RES %02x %02x",
		      evt.nfca.sens_res[0], evt.nfca.sens_res[1]);
	zassert_equal(evt.nfca.sens_res[1], 0x00U);
	zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T2T);
	zassert_equal(evt.iso_dep.ats_len, 0U);
}

ZTEST(digital_activation_data, test_iso_dep_card_has_its_ats_from_t0_on)
{
	/* TL 8, T0 78h (TA, TB, TC, FSCI 8), TA 80h, TB 70h, TC 02h, three historical bytes. */
	static const uint8_t ats[] = {0x08, 0x78, 0x80, 0x70, 0x02, 0x4A, 0x4B, 0x4C};
	struct nfcs_backend_event evt;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.use_raw = true;
	memcpy(iso_cfg[0].ats.raw, ats, sizeof(ats));
	iso_cfg[0].ats.raw_len = sizeof(ats);
	evt = activated();
	iso_expect_activated(&evt, id4, sizeof(id4));
	zassert_equal(evt.nfca.sens_res[0], TEST_SENS_RES_4);
	zassert_equal(evt.nfca.sens_res[1], 0x00U);
	zassert_equal(evt.nfca.sel_res, DOC_SEL_RES_T4A);
	/* TL left out (Req 14.6.2.4): seven bytes from T0 on. */
	zassert_equal(evt.iso_dep.ats_len, sizeof(ats) - 1U, "ats_len %u", evt.iso_dep.ats_len);
	zassert_mem_equal(evt.iso_dep.ats, &ats[1], sizeof(ats) - 1U);
}

ZTEST(digital_activation_data, test_an_ats_longer_than_20_bytes_is_cut)
{
	/* TL 22, above the 20 a Listener may send (Req 14.6.2.6), which a reader may take. */
	uint8_t ats[22] = {0x16, 0x78, 0x80, 0x70, 0x02};
	struct nfcs_backend_event evt;

	for (size_t i = 5U; i < sizeof(ats); i++) {
		ats[i] = (uint8_t)(0x30U + i);
	}
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.use_raw = true;
	memcpy(iso_cfg[0].ats.raw, ats, sizeof(ats));
	iso_cfg[0].ats.raw_len = sizeof(ats);
	evt = activated();
	iso_expect_activated(&evt, id4, sizeof(id4));
	zassert_equal(evt.iso_dep.ats_len, NFCS_ISO_DEP_ATS_MAX, "ats_len %u", evt.iso_dep.ats_len);
	zassert_mem_equal(evt.iso_dep.ats, &ats[1], NFCS_ISO_DEP_ATS_MAX);
}
