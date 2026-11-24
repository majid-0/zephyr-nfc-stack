/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 5.2, 7.1 and 8.3.2, Tables 68, 78, 95, 129 and 139;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20 (SEL_RES)
 */

/*
 * SKELETON: what the two shared suites need from a chip part, filled for the
 * emulated skelnci (doc/porting.md, "NCI path", step 7).
 *
 * - Core suite (tests/nci/src, nci_test.h): two targets, nci_targets[], each
 *   a device, its generic emulated controller, its chip description and two
 *   hooks. Chips nci_a and nci_b.
 * - Backend conformance (tests/backend/conformance/lib/be_conf.h): one struct
 *   be_conf_desc, be_conf_target, through which the cases put tags in the
 *   field of chip nfc and reach the backend that
 *   subsys/nfc_stack/backend/nci_dt.c defines for it.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/init.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include <nfc_stack/stack.h>

#include "backend.h"
#include "be_conf.h"
#include "log_capture.h"
#include "nci_backend.h"
#include "nci_emul.h"
#include "nci_emul_rf.h"
#include "nci_rf_tags.h"
#include "nci_test.h"
#include "skelnci_emul.h"

/* Core suite. */

struct chip {
	struct nci_target t;
	const struct emul *emul;
};

static void chip_restart(const struct nci_target *t)
{
	const struct chip *c = CONTAINER_OF(t, const struct chip, t);

	skelnci_emul_restart(c->emul);
}

static void chip_fail_next_read(const struct nci_target *t)
{
	const struct chip *c = CONTAINER_OF(t, const struct chip, t);

	/* The header goes through, the payload read fails: a fault in the middle of a packet. */
	skelnci_emul_fail_read(c->emul, 1U, 1U);
}

#define CHIP_DEFINE(var, label)                                                                    \
	static struct chip var = {                                                                 \
		.t =                                                                               \
			{                                                                          \
				.name = #label,                                                    \
				.dev = DEVICE_DT_GET(DT_NODELABEL(label)),                         \
				.restart = chip_restart,                                           \
				.fail_next_read = chip_fail_next_read,                             \
				.mfr_min = 0U,                                                     \
			},                                                                         \
		.emul = EMUL_DT_GET(DT_NODELABEL(label)),                                          \
	}

CHIP_DEFINE(chip_a, nci_a);
CHIP_DEFINE(chip_b, nci_b);

const struct nci_target *const nci_targets[NCI_TARGET_COUNT] = {&chip_a.t, &chip_b.t};
int nci_cmd_before_init[NCI_TARGET_COUNT];

static void nci_core_before(void *f)
{
	ARG_UNUSED(f);
	nci_fixture_before();
}

static void nci_core_after(void *f)
{
	ARG_UNUSED(f);
	nci_test_abort_cancel();
}

/* Declared here, under this application's src/, so that the test runner finds the suite. */
ZTEST_SUITE(nci_core, NULL, NULL, nci_core_before, nci_core_after, NULL);

/* Backend conformance. */

#define NODE DT_NODELABEL(nfc)

/* The backend nci_dt.c defines for the node. */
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

static const struct emul *const conf_emul = EMUL_DT_GET(NODE);

static struct t2t_tag conf_t2t[BE_CONF_SLOTS];
static struct t4t_tag conf_t4t[BE_CONF_SLOTS];
static struct nci_rf_t2t t2t_join[BE_CONF_SLOTS];
static struct nci_rf_t4t t4t_join[BE_CONF_SLOTS];

static struct nfcs_nci_emul *conf_nci(void)
{
	return skelnci_emul_nci(conf_emul);
}

static void conf_reset(void)
{
	(void)NODE_BACKEND.api->stop(&NODE_BACKEND);
	skelnci_emul_restart(conf_emul);
	/* An emulator restart is a power loss for the host. */
	nfcs_nci_power_lost(DEVICE_DT_GET(NODE));
}

static void conf_finish(void)
{
	struct nfcs_nci_emul_stats st;

	(void)NODE_BACKEND.api->stop(&NODE_BACKEND);
	nfcs_nci_emul_stats_get(conf_nci(), &st);
	zassert_equal(st.violations, 0U, "emulator: %s", nfcs_nci_emul_violation(conf_nci()));
}

static int conf_add_t2t(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t2t_add(conf_nci(), slot, &t2t_join[slot], tag, id, len);
}

static int conf_add_t4t(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t4t_add(conf_nci(), slot, &t4t_join[slot], tag, id, len);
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
static int conf_add_isodep(uint8_t slot, const uint8_t *id, uint8_t len, const uint8_t *ats,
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

	return nfcs_nci_emul_rf_add(conf_nci(), slot, &t);
}

static void conf_remove(uint8_t slot)
{
	nfcs_nci_emul_rf_remove(conf_nci(), slot);
}

static void conf_give_back(uint8_t slot)
{
	nfcs_nci_emul_rf_return(conf_nci(), slot);
}

static void conf_fault(uint8_t slot, enum be_conf_fault fault)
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
	nfcs_nci_emul_rf_fault(conf_nci(), slot, map[fault], 0U,
			       (fault == BE_CONF_FAULT_SILENT) ? 3U : 1U);
}

/*
 * Two faults of a controller: the Status FAILED to the command that starts
 * the discovery (NCI 2.0 Table 129, a chip fault), and a
 * CORE_INTERFACE_ERROR_NTF with a status of the chip in place of the answer of
 * the target the next exchange waits for. The emulated skelnci cannot reset
 * itself: that case is skipped.
 */
static bool conf_chip_fault(enum be_conf_chip kind)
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

		zassert_ok(nfcs_nci_emul_script(conf_nci(), &s));
		return true;
	}
	case BE_CONF_CHIP_EXCHANGE: {
		const uint8_t p[2] = {ST_CHIP_FAULT, 0x00U};

		nfcs_nci_emul_rf_fault(conf_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
		zassert_ok(nfcs_nci_emul_queue_ntf(conf_nci(), 0x0U, OID_INTF_ERROR, p, sizeof(p),
						   2000U));
		return true;
	}
	default:
		return false;
	}
}

/* A hard reset and a CORE_RESET make one reset: the controller is reset by hardware and by NCI. */
static struct nfcs_nci_emul_stats mark;

static void conf_resets_mark(void)
{
	nfcs_nci_emul_stats_get(conf_nci(), &mark);
}

static uint32_t conf_resets_seen(void)
{
	struct nfcs_nci_emul_stats now;

	nfcs_nci_emul_stats_get(conf_nci(), &now);
	zassert_equal(now.hard_resets - mark.hard_resets, now.resets - mark.resets,
		      "%u hard resets, %u CORE_RESET", now.hard_resets - mark.hard_resets,
		      now.resets - mark.resets);

	return now.resets - mark.resets;
}

const struct be_conf_desc be_conf_target = {
	.name = "nci/skelnci",
	.be = &NODE_BACKEND,
	.t2t = conf_t2t,
	.t4t = conf_t4t,
	.reset = conf_reset,
	.finish = conf_finish,
	.add_t2t = conf_add_t2t,
	.add_t4t = conf_add_t4t,
	.add_isodep = conf_add_isodep,
	.remove = conf_remove,
	.give_back = conf_give_back,
	.fault = conf_fault,
	.chip_fault = conf_chip_fault,
	.resets_mark = conf_resets_mark,
	.resets_seen = conf_resets_seen,
	.find_timeout = K_SECONDS(2),
	.quiet_timeout = K_MSEC(100),
	.recover_ms = 5000U,
	/* What the NCI backend documents (nci_backend.h). */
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

/* After every driver's init: the descriptions, and the core's answer before any init. */
static int fixture_init(void)
{
	static struct chip *const chips[] = {&chip_a, &chip_b};

	ARRAY_FOR_EACH(chips, i) {
		chips[i]->t.emul = skelnci_emul_nci(chips[i]->emul);
		chips[i]->t.desc = ((const struct nfcs_nci_config *)chips[i]->t.dev->config)->desc;
	}
	for (size_t i = 0; i < NCI_TARGET_COUNT; i++) {
		uint8_t rsp[4];
		size_t len;

		nci_cmd_before_init[i] = nci_test_cmd(nci_targets[i], rsp, sizeof(rsp), &len);
	}
#ifdef CONFIG_PM_DEVICE_RUNTIME
	/* The core suite drives its chips directly: they stay resumed under it. */
	ARRAY_FOR_EACH(chips, i) {
		(void)pm_device_runtime_get(chips[i]->t.dev);
	}
#endif
	return 0;
}

SYS_INIT(fixture_init, APPLICATION, 99);
