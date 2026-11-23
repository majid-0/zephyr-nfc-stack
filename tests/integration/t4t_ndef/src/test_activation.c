/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Table 9),
 *          6.8.2 (SEL_RES, Table 20) and 14.6.2 (the RATS Response, Tables 58 to 60)
 */

/*
 * nfcs_target_nfca() and nfcs_target_iso_dep() of stack.h on a Type 4A card
 * found through the digital backend and the emulated chip.
 */

#include <zephyr/ztest.h>

#include "itest.h"

ZTEST(it_activation, test_activation_data_of_a_type_4a_card)
{
	/*
	 * The default ATS of the card model from T0 on: T0 78h (TA, TB, TC,
	 * FSCI 8), TA(1) 00h, TB(1) 40h (FWI 4, SFGI 0), TC(1) 00h.
	 */
	static const uint8_t ats[] = {0x78, 0x00, 0x40, 0x00};
	const struct nfcs_nfca_params *a;
	const struct nfcs_iso_dep_params *d;
	const struct nfcs_target *t;

	t4t_tag_load_b(&it_tag);
	it_pristine = it_tag;
	it_card_add();
	it_start();
	t = it_find();

	a = nfcs_target_nfca(t);
	zassert_not_null(a);
	zassert_equal(a->sens_res[0], DOC_SENS_RES_1, "SENS_RES %02x %02x", a->sens_res[0],
		      a->sens_res[1]);
	zassert_equal(a->sens_res[1], 0x00U);
	zassert_equal(a->sel_res, DOC_SEL_RES_T4A);
	d = nfcs_target_iso_dep(t);
	zassert_not_null(d);
	zassert_equal(d->ats_len, sizeof(ats), "ats_len %u", d->ats_len);
	zassert_mem_equal(d->ats, ats, sizeof(ats));

	/* Released: the target and its data are gone. */
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	zassert_is_null(nfcs_target_nfca(t));
	zassert_is_null(nfcs_target_iso_dep(t));
	zassert_is_null(nfcs_target_nfca(NULL));
	zassert_is_null(nfcs_target_iso_dep(NULL));
}

ZTEST_SUITE(it_activation, NULL, NULL, it_before, it_after, NULL);
