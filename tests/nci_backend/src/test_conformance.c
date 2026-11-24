/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 5.2, 7.1 and 8.3.2, Tables 68, 78, 95, 129 and 139;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20 (SEL_RES)
 */

/*
 * The fixture of the NCI backend for the backend conformance library
 * (tests/backend/conformance/lib/be_conf.h): how to put a Type 2 tag or an
 * ISO-DEP card in the field of the emulated PN7160, take it out, fault its
 * next answer, make the controller misbehave, and read how often the
 * backend reset it. The cases are the library's; what they ask of the
 * backend, backend.h, stack.h, xfer.h and errors.h say.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>

#include <nfc_stack/stack.h>

#include "be_conf.h"
#include "fixture.h"
#include "pn7160_emul.h"

#define NODE         DT_NODELABEL(nfc)
#define NODE_BACKEND NFCS_BACKEND_DT_NAME(NODE)
extern const struct nfcs_backend NODE_BACKEND;

/* Packet header of a response of the RF group and the opcodes. NCI 2.0 section 3.4, Table 139. */
#define RSP_RF          0x41U
#define OID_RF_DISCOVER 0x03U
#define OID_INTF_ERROR  0x08U
/* Status codes. NCI 2.0 Table 129: FAILED, and a status of the chip (E0h) it does not define. */
#define ST_FAILED       0x03U
#define ST_CHIP_FAULT   0xE0U
/* SEL_RES of a Type 4A device. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T4A 0x20U

static int nci_add_t2t(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t2t_add(fx_nci(), slot, &fx_t2t_join[slot], tag, id, len);
}

static int nci_add_t4t(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t4t_add(fx_nci(), slot, &fx_t4t_join[slot], tag, id, len);
}

/* A card that never answers a command: the activation data cases only activate it. */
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
static int nci_add_isodep(uint8_t slot, const uint8_t *id, uint8_t len, const uint8_t *ats,
			  size_t n, uint8_t sens_res[2])
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_ISO_DEP,
		.sens_res = {0x04, 0x03},
		.nfcid1_len = len,
		.sel_res = DOC_SEL_RES_T4A,
		.rats_res_len = (uint8_t)n,
		.frame = silent,
	};

	if ((len > sizeof(t.nfcid1)) || (n > sizeof(t.rats_res))) {
		return -EINVAL;
	}
	memcpy(t.nfcid1, id, len);
	memcpy(t.rats_res, ats, n);
	sens_res[0] = t.sens_res[0];
	sens_res[1] = t.sens_res[1];

	return nfcs_nci_emul_rf_add(fx_nci(), slot, &t);
}

static void nci_reset(void)
{
	fx_conf.reset();
}

static void nci_finish(void)
{
	(void)fx_be->api->stop(fx_be);
	zassert_equal(fx_conf.violations(), 0U, "emulator: %s", nfcs_nci_emul_violation(fx_nci()));
}

static void nci_remove(uint8_t slot)
{
	nfcs_nci_emul_rf_remove(fx_nci(), slot);
}

static void nci_give_back(uint8_t slot)
{
	nfcs_nci_emul_rf_return(fx_nci(), slot);
}

static void nci_fault(uint8_t slot, enum be_conf_fault fault)
{
	static const enum nfcs_nci_emul_rf_fault map[] = {
		[BE_CONF_FAULT_NONE] = NFCS_NCI_EMUL_RF_FAULT_NONE,
		[BE_CONF_FAULT_SILENT] = NFCS_NCI_EMUL_RF_FAULT_SILENT,
		[BE_CONF_FAULT_CORRUPT] = NFCS_NCI_EMUL_RF_FAULT_CORRUPT,
		[BE_CONF_FAULT_HANG] = NFCS_NCI_EMUL_RF_FAULT_NO_NTF,
	};

	/*
	 * A silent Type 2 tag stays silent through the backend's one new activation and
	 * resend (nci_backend.h, exchange()): the READ, the SLP_REQ of that activation and
	 * the READ again.
	 */
	nfcs_nci_emul_rf_fault(fx_nci(), slot, map[fault], 0U,
			       (fault == BE_CONF_FAULT_SILENT) ? 3U : 1U);
}

/*
 * The three faults of a controller: the Status FAILED to the command that
 * starts the discovery (NCI 2.0 Table 129, a chip fault); a
 * CORE_INTERFACE_ERROR_NTF with a status of the chip in place of the answer
 * of the target the next exchange waits for; a CORE_RESET_NTF the controller
 * sends on its own.
 */
static bool nci_chip_fault(enum be_conf_chip kind)
{
	switch (kind) {
	case BE_CONF_CHIP_DISCOVERY: {
		static const uint8_t rsp[] = {RSP_RF, OID_RF_DISCOVER, 1U, ST_FAILED};
		static const struct nfcs_nci_emul_pkt pkt[] = {{rsp, sizeof(rsp)}};
		const struct nfcs_nci_emul_script s = {
			.gid = 0x1U,
			.oid = OID_RF_DISCOVER,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = pkt,
			.raw_count = 1U,
		};

		zassert_ok(nfcs_nci_emul_script(fx_nci(), &s));
		return true;
	}
	case BE_CONF_CHIP_EXCHANGE: {
		const uint8_t p[2] = {ST_CHIP_FAULT, 0x00U};

		nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
		zassert_ok(nfcs_nci_emul_queue_ntf(fx_nci(), 0x0U, OID_INTF_ERROR, p, sizeof(p),
						   2000U));
		return true;
	}
	case BE_CONF_CHIP_SELF_RESET:
		zassert_ok(pn7160_emul_assert_reset(fx_emul, 0x01U, 0x1234U));
		return true;
	default:
		return false;
	}
}

/* A hard reset and a CORE_RESET make one reset: the controller is reset by hardware and by NCI. */
static struct nfcs_nci_emul_stats mark;

static void nci_resets_mark(void)
{
	nfcs_nci_emul_stats_get(fx_nci(), &mark);
}

static uint32_t nci_resets_seen(void)
{
	struct nfcs_nci_emul_stats now;

	nfcs_nci_emul_stats_get(fx_nci(), &now);
	zassert_equal(now.hard_resets - mark.hard_resets, now.resets - mark.resets,
		      "%u hard resets, %u CORE_RESET", now.hard_resets - mark.hard_resets,
		      now.resets - mark.resets);

	return now.resets - mark.resets;
}

const struct be_conf_desc be_conf_target = {
	.name = "nci/pn7160",
	.be = &NODE_BACKEND,
	.t2t = conf_t2t,
	.t4t = conf_t4t,
	.reset = nci_reset,
	.finish = nci_finish,
	.add_t2t = nci_add_t2t,
	.add_t4t = nci_add_t4t,
	.add_isodep = nci_add_isodep,
	.remove = nci_remove,
	.give_back = nci_give_back,
	.fault = nci_fault,
	.chip_fault = nci_chip_fault,
	.resets_mark = nci_resets_mark,
	.resets_seen = nci_resets_seen,
	.find_timeout = K_SECONDS(2),
	.quiet_timeout = K_MSEC(100),
	.recover_ms = 5000U,
	.isodep_max_xfer = NFCS_NCI_BACKEND_APDU_MAX,
	.ats_longest = NFCS_NCI_EMUL_RF_RATS_MAX,
	.presence_asks = true,
	.fault_layer = NFCS_FAULT_NCI,
	/* In the order of enum be_conf_chip: discovery, exchange, the chip resetting itself. */
	.fault_detail = {ST_FAILED, ST_CHIP_FAULT, BE_CONF_DETAIL_ANY},
	.sens_res_of_selected = true,
};

ZTEST_SUITE(be_conf, NULL, NULL, be_conf_before, be_conf_after, NULL);
ZTEST_SUITE(be_conf_errors, NULL, NULL, be_conf_before, be_conf_after, NULL);
ZTEST_SUITE(be_conf_activation, NULL, NULL, be_conf_before, be_conf_after, NULL);
