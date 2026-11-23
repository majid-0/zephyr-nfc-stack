/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 7.1 (Table 68) and 8.3.2 (Table 95); NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Table 9), 6.8.2
 *          (SEL_RES, Table 20) and 14.6.2 (the RATS Response, Table 58)
 */

/*
 * nfcs_target_nfca() and nfcs_target_iso_dep() of stack.h on targets found
 * through the NCI backend and the emulated PN7160.
 */

#include <zephyr/ztest.h>

#include "itest.h"
#include "nci_rf_tags.h"

ZTEST(pn7160_activation, test_activation_data_of_an_iso_dep_card)
{
	/* The RATS Response of the card model of nci_rf_tags.c, from T0 on. */
	static const uint8_t ats[] = {0x78, 0x00, 0x80, 0x02};
	static const uint8_t msg[] = {0xD0, 0x00, 0x00};
	const struct nfcs_nfca_params *a;
	const struct nfcs_iso_dep_params *d;
	const struct nfcs_target *t;

	it_t4t_add(0x0400U, msg, sizeof(msg));
	it_start();
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_ISO_DEP);

	a = nfcs_target_nfca(t);
	zassert_not_null(a);
	/* Single-size NFCID1: 01h 00h from the model (Digital 2.3 Table 10). */
	zassert_equal(a->sens_res[0], 0x01U, "SENS_RES %02x %02x", a->sens_res[0], a->sens_res[1]);
	zassert_equal(a->sens_res[1], 0x00U);
	zassert_equal(a->sel_res, NCI_RF_SEL_RES_ISO_DEP);
	d = nfcs_target_iso_dep(t);
	zassert_not_null(d);
	zassert_equal(d->ats_len, sizeof(ats), "ats_len %u", d->ats_len);
	zassert_mem_equal(d->ats, ats, sizeof(ats));

	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	zassert_is_null(nfcs_target_nfca(t));
	zassert_is_null(nfcs_target_iso_dep(t));
}

ZTEST(pn7160_activation, test_a_type_2_tag_has_no_iso_dep_data)
{
	static const uint8_t msg[] = {0xD0, 0x00, 0x00};
	const struct nfcs_nfca_params *a;
	const struct nfcs_target *t;

	it_t2t_add(64U, msg, sizeof(msg));
	it_start();
	t = it_find();
	zassert_equal(t->protocol, NFCS_PROTO_T2T);
	a = nfcs_target_nfca(t);
	zassert_not_null(a);
	/* Double-size NFCID1: 41h 00h from the model; SEL_RES 00h, Type 2. */
	zassert_equal(a->sens_res[0], 0x41U, "SENS_RES %02x %02x", a->sens_res[0], a->sens_res[1]);
	zassert_equal(a->sel_res, NCI_RF_SEL_RES_T2T);
	zassert_is_null(nfcs_target_iso_dep(t));
	zassert_is_null(nfcs_target_nfca(NULL));
}

ZTEST_SUITE(pn7160_activation, NULL, NULL, it_before, it_after, NULL);
