/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 5.2, 7.1 and 8.3.2, Tables 68, 78, 95, 129 and 139;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20 (SEL_RES)
 */

/* The fixture of the backend conformance library for the NCI backend: nci_be_conf.h. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "nci_be_conf.h"
#include "nci_rf_tags.h"

/* Packet header of a response of the RF group and the opcodes. NCI 2.0 section 3.4, Table 139. */
#define RSP_RF          0x41U
#define OID_RF_DISCOVER 0x03U
#define OID_INTF_ERROR  0x08U
/* SEL_RES of a Type 4A device. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T4A 0x20U

static struct nci_rf_t2t t2t_join[BE_CONF_SLOTS];
static struct nci_rf_t4t t4t_join[BE_CONF_SLOTS];

int nci_be_add_t2t(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t2t_add(nci_be_chip.nci(), slot, &t2t_join[slot], tag, id, len);
}

int nci_be_add_t4t(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t4t_add(nci_be_chip.nci(), slot, &t4t_join[slot], tag, id, len);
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
int nci_be_add_isodep(uint8_t slot, const uint8_t *id, uint8_t len, const uint8_t *ats, size_t n,
		      uint8_t sens_res[2])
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

	return nfcs_nci_emul_rf_add(nci_be_chip.nci(), slot, &t);
}

void nci_be_reset(void)
{
	nci_be_chip.reset();
}

void nci_be_finish(void)
{
	struct nfcs_nci_emul_stats st;

	(void)nci_be_chip.be->api->stop(nci_be_chip.be);
	nfcs_nci_emul_stats_get(nci_be_chip.nci(), &st);
	zassert_equal(st.violations, 0U, "emulator: %s",
		      nfcs_nci_emul_violation(nci_be_chip.nci()));
}

void nci_be_remove(uint8_t slot)
{
	nfcs_nci_emul_rf_remove(nci_be_chip.nci(), slot);
}

void nci_be_give_back(uint8_t slot)
{
	nfcs_nci_emul_rf_return(nci_be_chip.nci(), slot);
}

void nci_be_fault(uint8_t slot, enum be_conf_fault fault)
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
	nfcs_nci_emul_rf_fault(nci_be_chip.nci(), slot, map[fault], 0U,
			       (fault == BE_CONF_FAULT_SILENT) ? 3U : 1U);
}

/*
 * The faults of a controller: the Status FAILED to the command that starts
 * the discovery (NCI 2.0 Table 129, a chip fault); a CORE_INTERFACE_ERROR_NTF
 * with a status of the chip in place of the answer of the target the next
 * exchange waits for; and, where the emulator can, a CORE_RESET_NTF the
 * controller sends on its own.
 */
bool nci_be_chip_fault(enum be_conf_chip kind)
{
	struct nfcs_nci_emul *nci = nci_be_chip.nci();

	switch (kind) {
	case BE_CONF_CHIP_DISCOVERY: {
		static const uint8_t rsp[] = {RSP_RF, OID_RF_DISCOVER, 1U, NCI_BE_ST_FAILED};
		static const struct nfcs_nci_emul_pkt pkt[] = {{rsp, sizeof(rsp)}};
		const struct nfcs_nci_emul_script s = {
			.gid = 0x1U,
			.oid = OID_RF_DISCOVER,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = pkt,
			.raw_count = 1U,
		};

		zassert_ok(nfcs_nci_emul_script(nci, &s));
		return true;
	}
	case BE_CONF_CHIP_EXCHANGE: {
		const uint8_t p[2] = {NCI_BE_ST_CHIP_FAULT, 0x00U};

		nfcs_nci_emul_rf_fault(nci, 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
		zassert_ok(nfcs_nci_emul_queue_ntf(nci, 0x0U, OID_INTF_ERROR, p, sizeof(p), 2000U));
		return true;
	}
	case BE_CONF_CHIP_SELF_RESET:
		return (nci_be_chip.self_reset != NULL) && nci_be_chip.self_reset();
	default:
		return false;
	}
}

/* A hard reset and a CORE_RESET make one reset: the controller is reset by hardware and by NCI. */
static struct nfcs_nci_emul_stats mark;

void nci_be_resets_mark(void)
{
	nfcs_nci_emul_stats_get(nci_be_chip.nci(), &mark);
}

uint32_t nci_be_resets_seen(void)
{
	struct nfcs_nci_emul_stats now;

	nfcs_nci_emul_stats_get(nci_be_chip.nci(), &now);
	zassert_equal(now.hard_resets - mark.hard_resets, now.resets - mark.resets,
		      "%u hard resets, %u CORE_RESET", now.hard_resets - mark.hard_resets,
		      now.resets - mark.resets);

	return now.resets - mark.resets;
}
