/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2.1 (RFST_IDLE: no field), 5.2.4, 5.2.5, 7.2 and 7.3
 *          (Table 80, Deactivation Types), Table 139 (OIDs); NFC Forum Activity 2.3
 *          (2023-02-03) Req 7.1.1.1 and Appendix C Table 26 (tFIELD_OFF); NFC Forum Type 2
 *          Tag Operation 1.1 (2011-05-31) section 5; NFC Forum Type 4 Tag Operation 3.0
 *          (2014-01-23) section 5.4.2
 */

/*
 * nfcs_rw_reactivate() and NFCS_RELEASE_FIELD_RESET on the NCI backend: a
 * card that went silent comes back through Sleep Mode and
 * RF_DISCOVER_SELECT_CMD without a new discovery; a field reset keeps the
 * controller in RFST_IDLE for tFIELD_OFF.
 */

#include <errno.h>
#include <string.h>

#include "fixture.h"

ZTEST_SUITE(direct_nci_reactivate, NULL, NULL, dn_before, dn_after, NULL);

/* A command no Type 2 tag knows (T2TOP 1.1 section 5): the tag falls back to IDLE. */
#define NOT_T2T_CMD      0x60U
/* RF_DEACTIVATE_CMD and RF_DISCOVER_CMD, RF group. NCI 2.0 Table 139. */
#define DOC_GID_RF       0x1U
#define DOC_OID_DISCOVER 0x03U
#define DOC_OID_DEACT    0x06U
/* Deactivation Types. NCI 2.0 Table 80. */
#define DOC_DEACT_IDLE   0U
#define DOC_DEACT_SLEEP  1U
/* tFIELD_OFF, 5.1 ms. Activity 2.3 Appendix C, Table 26. */
#define DOC_FIELD_OFF_US 5100U

static int unknown_command(void)
{
	const uint8_t cmd[] = {NOT_T2T_CMD};
	uint8_t rx[16];
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(30),
	};

	return nfcs_rw_exchange(&dn_stack, &xfer);
}

static struct nfcs_nci_emul_rf_stats rf_stats(void)
{
	struct nfcs_nci_emul_rf_stats st;

	nfcs_nci_emul_rf_stats_get(dn_nci(), &st);
	return st;
}

/* A Type 2 tag that fell silent: Sleep Mode, select, active again, no new poll. */
ZTEST(direct_nci_reactivate, test_silent_tag_woken_in_place)
{
	const struct nfcs_target *t;
	struct nfcs_nci_emul_rf_stats a;
	struct nfcs_nci_emul_rf_stats b;
	uint8_t rx[16];
	uint32_t acts;

	dn_t2t_add();
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	t = dn_find();
	zassert_ok(dn_read(4, rx));
	zassert_equal(unknown_command(), -ETIMEDOUT);
	/* Not a READ or WRITE: the backend does not activate the tag again by itself. */
	zassert_equal(unknown_command(), -ETIMEDOUT, "the tag did not fall silent");

	acts = dn_t2t_join.activations;
	a = rf_stats();
	zassert_ok(nfcs_rw_reactivate(&dn_stack));
	b = rf_stats();
	zassert_equal(b.deactivate_cmds[DOC_DEACT_SLEEP], a.deactivate_cmds[DOC_DEACT_SLEEP] + 1U);
	zassert_equal(b.select_cmds, a.select_cmds + 1U);
	zassert_equal(b.polls, a.polls, "a new poll ran");
	zassert_equal(b.discover_cmds, a.discover_cmds, "discovery was started again");
	zassert_equal(dn_t2t_join.activations, acts + 1U);

	zassert_equal(t->id_len, 7U);
	zassert_mem_equal(t->id, dn_id_t2t, 7);
	zassert_ok(dn_read(4, rx));
	zassert_mem_equal(rx, &dn_t2t.mem[16], 16);

	/* Released later with SLEEP, it is remembered as ever. */
	zassert_ok(nfcs_rw_release(&dn_stack, NFCS_RELEASE_SLEEP));
}

/* An ISO-DEP session that failed takes APDUs again after the reactivation. */
ZTEST(direct_nci_reactivate, test_isodep_session_restarted)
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
	const struct nfcs_target *t;
	uint32_t acts;

	dn_t4t_add();
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	t = dn_find();
	zassert_equal(t->protocol, NFCS_PROTO_ISO_DEP);
	nfcs_nci_emul_rf_fault(dn_nci(), 1, NFCS_NCI_EMUL_RF_FAULT_SILENT, 0U, 1U);
	zassert_equal(nfcs_rw_exchange(&dn_stack, &xfer), -ETIMEDOUT);
	zassert_equal(nfcs_rw_exchange(&dn_stack, &xfer), -EPROTO);
	acts = dn_t4t_join.activations;
	zassert_ok(nfcs_rw_reactivate(&dn_stack));
	zassert_equal(dn_t4t_join.activations, acts + 1U);
	zassert_not_null(nfcs_target_iso_dep(t));
	zassert_ok(nfcs_rw_exchange(&dn_stack, &xfer));
}

/* A tag that left: -ENOTCONN, released; found again once it is back. */
ZTEST(direct_nci_reactivate, test_gone_tag_released)
{
	uint8_t rx[16];
	struct nfcs_event evt;

	dn_t2t_add();
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dn_find();
	nfcs_nci_emul_rf_remove(dn_nci(), 0);
	zassert_equal(nfcs_rw_reactivate(&dn_stack), -ENOTCONN);
	zassert_equal(dn_read(4, rx), -ENOTCONN);
	zassert_equal(nfcs_process(&dn_stack, &evt, K_MSEC(50)), -EAGAIN);
	nfcs_nci_emul_rf_return(dn_nci(), 0);
	(void)dn_find();
	zassert_ok(dn_read(4, rx));
}

ZTEST(direct_nci_reactivate, test_reactivate_arguments)
{
	zassert_equal(nfcs_rw_reactivate(NULL), -EINVAL);
	zassert_equal(nfcs_rw_reactivate(&dn_stack), -EBUSY);
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	zassert_equal(nfcs_rw_reactivate(&dn_stack), -ENOTCONN);
}

/* NFCS_RELEASE_FIELD_RESET: Idle Mode, tFIELD_OFF without a field, discovery again. */
ZTEST(direct_nci_reactivate, test_field_reset)
{
	struct nfcs_nci_emul_cmd deact;
	struct nfcs_nci_emul_cmd disc;
	struct nfcs_nci_emul_rf_stats a;
	struct nfcs_nci_emul_rf_stats b;
	int i_deact;
	int i_disc;

	dn_t2t_add();
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dn_find();
	a = rf_stats();
	zassert_ok(nfcs_rw_release(&dn_stack, NFCS_RELEASE_FIELD_RESET));
	b = rf_stats();
	zassert_equal(b.deactivate_cmds[DOC_DEACT_IDLE], a.deactivate_cmds[DOC_DEACT_IDLE] + 1U);
	zassert_equal(b.discover_cmds, a.discover_cmds + 1U);
	zassert_equal(b.slp_reqs, a.slp_reqs, "an SLP_REQ before the field reset");

	i_deact = nfcs_nci_emul_cmd_find_last(dn_nci(), DOC_GID_RF, DOC_OID_DEACT);
	i_disc = nfcs_nci_emul_cmd_find_last(dn_nci(), DOC_GID_RF, DOC_OID_DISCOVER);
	zassert_true((i_deact >= 0) && (i_disc > i_deact));
	zassert_ok(nfcs_nci_emul_cmd_get(dn_nci(), (uint32_t)i_deact, &deact));
	zassert_ok(nfcs_nci_emul_cmd_get(dn_nci(), (uint32_t)i_disc, &disc));
	zassert_equal(deact.payload[0], DOC_DEACT_IDLE);
	zassert_true(k_cyc_to_us_floor32(disc.cyc - deact.cyc) >= DOC_FIELD_OFF_US,
		     "RFST_IDLE for %u us", k_cyc_to_us_floor32(disc.cyc - deact.cyc));

	/* Not remembered: found again at the next poll. */
	(void)dn_find();
}
