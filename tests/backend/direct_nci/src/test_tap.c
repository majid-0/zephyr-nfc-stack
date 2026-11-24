/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 8.2.1.1, 8.2.1.2 (Frame RF Interface data) and 8.3
 *          (ISO-DEP RF Interface); NFC Forum Digital Protocol 2.3 (2021-08-03) Table 21
 *          (SLP_REQ); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ);
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 5.4.2 (SELECT)
 */

/*
 * The frame tap on the NCI backend: each data message to the target and
 * each answer, in order, in the pump thread; the SLP_REQ the host sends.
 */

#include <errno.h>
#include <string.h>

#include <nfc_stack/rf.h>

#include "fixture.h"

ZTEST_SUITE(direct_nci_tap, NULL, NULL, dn_before, dn_after, NULL);

/* SLP_REQ: 50h 00h. Digital 2.3 Table 21. */
static const uint8_t doc_slp_req[] = {0x50, 0x00};

/* A Type 2 session: READ and its 16 bytes, Status octet taken off; SLP_REQ at the release. */
ZTEST(direct_nci_tap, test_tap_frame_interface)
{
	uint8_t rx[16];

	dn_t2t_add();
	zassert_ok(nfcs_set_frame_tap(&dn_stack, dn_tap, NULL));
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dn_find();
	zassert_ok(dn_read(4, rx));
	zassert_ok(dn_read(8, rx));
	zassert_ok(nfcs_rw_release(&dn_stack, NFCS_RELEASE_SLEEP));
	zassert_ok(nfcs_stop(&dn_stack));

	zassert_equal(dn_tap_count, 5U, "%zu frames", dn_tap_count);
	for (size_t k = 0U; k < 2U; k++) {
		const struct dn_frame *c = &dn_tap_log[2U * k];
		const struct dn_frame *a = &dn_tap_log[2U * k + 1U];

		zassert_true(c->tx);
		zassert_equal(c->bits, 16U);
		zassert_equal(c->data[0], DN_T2T_READ);
		zassert_equal(c->data[1], (k == 0U) ? 4U : 8U);
		zassert_false(a->tx);
		zassert_equal(a->bits, 128U);
		zassert_equal(a->rx_status, 0U);
		zassert_mem_equal(a->data, &dn_t2t.mem[(k == 0U) ? 16U : 32U], 16);
	}
	zassert_true(dn_tap_log[4].tx);
	zassert_equal(dn_tap_log[4].bits, 16U);
	zassert_mem_equal(dn_tap_log[4].data, doc_slp_req, sizeof(doc_slp_req));
	zassert_equal(dn_t2t_join.frames, 3U, "the tag got %u frames", dn_t2t_join.frames);
	for (size_t i = 0U; i < dn_tap_count; i++) {
		zassert_equal_ptr(dn_tap_log[i].thread, k_current_get());
	}
}

/* A damaged answer: seen, with its status; silence: no answer in the tap. */
ZTEST(direct_nci_tap, test_tap_damaged_and_silent)
{
	uint8_t rx[16];

	dn_t2t_add();
	zassert_ok(nfcs_set_frame_tap(&dn_stack, dn_tap, NULL));
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dn_find();
	nfcs_nci_emul_rf_fault(dn_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_CORRUPT, 0U, 1U);
	zassert_equal(dn_read(4, rx), -EBADMSG);
	/*
	 * Silence to a command that is no READ or WRITE: the backend does not send it again
	 * (a READ would be, after a new activation: nci_backend.h, exchange()).
	 */
	nfcs_nci_emul_rf_fault(dn_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_SILENT, 0U, 1U);
	{
		const uint8_t other[] = {0x60U};
		struct nfcs_xfer xfer = {
			.tx = other,
			.tx_len = sizeof(other),
			.rx = rx,
			.rx_cap = sizeof(rx),
			.timeout = K_MSEC(30),
		};

		zassert_equal(nfcs_rw_exchange(&dn_stack, &xfer), -ETIMEDOUT);
	}
	zassert_ok(nfcs_stop(&dn_stack));

	zassert_equal(dn_tap_count, 3U, "%zu frames", dn_tap_count);
	zassert_true(dn_tap_log[0].tx);
	zassert_false(dn_tap_log[1].tx);
	zassert_equal(dn_tap_log[1].rx_status, NFCS_RF_RX_CRC_ERR);
	zassert_true(dn_tap_log[2].tx);
}

/* The ISO-DEP RF Interface: one APDU each way. */
ZTEST(direct_nci_tap, test_tap_isodep_interface)
{
	/* SELECT by name of the NDEF application. T4TOP 3.0 section 5.4.2. */
	static const uint8_t select[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
					 0x00, 0x00, 0x85, 0x01, 0x01, 0x00};
	uint8_t rx[32];
	struct nfcs_xfer xfer = {
		.tx = select,
		.tx_len = sizeof(select),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(200),
	};

	dn_t4t_add();
	zassert_ok(nfcs_set_frame_tap(&dn_stack, dn_tap, NULL));
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	zassert_equal(dn_find()->protocol, NFCS_PROTO_ISO_DEP);
	zassert_ok(nfcs_rw_exchange(&dn_stack, &xfer));
	zassert_ok(nfcs_stop(&dn_stack));

	zassert_equal(dn_tap_count, 2U, "%zu frames", dn_tap_count);
	zassert_true(dn_tap_log[0].tx);
	zassert_equal(dn_tap_log[0].bits, sizeof(select) * 8U);
	zassert_mem_equal(dn_tap_log[0].data, select, sizeof(select));
	zassert_false(dn_tap_log[1].tx);
	zassert_equal(dn_tap_log[1].bits, xfer.rx_len * 8U);
	zassert_mem_equal(dn_tap_log[1].data, rx, xfer.rx_len);
}

/* Cleared: nothing is seen. */
ZTEST(direct_nci_tap, test_tap_cleared)
{
	uint8_t rx[16];

	dn_t2t_add();
	zassert_ok(nfcs_set_frame_tap(&dn_stack, dn_tap, NULL));
	zassert_ok(nfcs_set_frame_tap(&dn_stack, NULL, NULL));
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dn_find();
	zassert_ok(dn_read(4, rx));
	zassert_ok(nfcs_stop(&dn_stack));
	zassert_equal(dn_tap_count, 0U);
}
