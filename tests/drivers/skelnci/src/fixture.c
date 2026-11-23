/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * SKELETON: what the two shared suites need from a chip part, filled for the
 * emulated skelnci (doc/porting.md, "NCI path", step 7).
 *
 * - Core suite (tests/nci/src, nci_test.h): two targets, nci_targets[], each
 *   a device, its generic emulated controller, its chip description and two
 *   hooks. Chips nci_a and nci_b.
 * - Backend conformance (tests/nci_backend/src/conformance.h): one struct
 *   conf_desc, through which the cases put tags in the field of chip nfc and
 *   reach the backend that subsys/nfc_stack/backend/nci_dt.c defines for it.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/init.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include <nfc_stack/stack.h>

#include "backend.h"
#include "conformance.h"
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

static const struct emul *const conf_emul = EMUL_DT_GET(NODE);

struct t2t_tag conf_t2t[4];
struct t4t_tag conf_t4t[4];
static struct nci_rf_t2t t2t_join[4];
static struct nci_rf_t4t t4t_join[4];

const uint8_t conf_id4[4] = {0x12, 0x34, 0x56, 0x78};
const uint8_t conf_id7[7] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
const uint8_t conf_id10[10] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99};

static struct nfcs_nci_emul *conf_nci(void)
{
	return skelnci_emul_nci(conf_emul);
}

static void conf_reset(void)
{
	(void)NODE_BACKEND.api->stop(&NODE_BACKEND);
	skelnci_emul_restart(conf_emul);
}

static int conf_add_t2t(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t2t_add(conf_nci(), slot, &t2t_join[slot], tag, id, len);
}

static int conf_add_t4t(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t4t_add(conf_nci(), slot, &t4t_join[slot], tag, id, len);
}

static void conf_remove(uint8_t slot)
{
	nfcs_nci_emul_rf_remove(conf_nci(), slot);
}

static void conf_give_back(uint8_t slot)
{
	nfcs_nci_emul_rf_return(conf_nci(), slot);
}

static void conf_fault(uint8_t slot, enum conf_fault fault)
{
	static const enum nfcs_nci_emul_rf_fault map[] = {
		[CONF_FAULT_SILENT] = NFCS_NCI_EMUL_RF_FAULT_SILENT,
		[CONF_FAULT_CORRUPT] = NFCS_NCI_EMUL_RF_FAULT_CORRUPT,
		[CONF_FAULT_HANG] = NFCS_NCI_EMUL_RF_FAULT_NO_NTF,
	};

	nfcs_nci_emul_rf_fault(conf_nci(), slot, map[fault], 0U, 1U);
}

static uint32_t conf_violations(void)
{
	struct nfcs_nci_emul_stats st;

	nfcs_nci_emul_stats_get(conf_nci(), &st);
	return st.violations;
}

static const struct conf_desc skelnci_conf = {
	.name = "nci/skelnci",
	.be = &NODE_BACKEND,
	.reset = conf_reset,
	.add_t2t = conf_add_t2t,
	.add_t4t = conf_add_t4t,
	.remove = conf_remove,
	.give_back = conf_give_back,
	.fault = conf_fault,
	.violations = conf_violations,
	.find_timeout = K_SECONDS(2),
	.quiet_timeout = K_MSEC(100),
	/* What the NCI backend documents (nci_backend.h). */
	.isodep_max_xfer = NFCS_NCI_BACKEND_APDU_MAX,
	.t2t_retries = false,
	.isodep_no_rx_einval = true,
};

const struct conf_desc *conf = &skelnci_conf;

void conf_before(void *f)
{
	ARG_UNUSED(f);

	conf->reset();
	for (size_t i = 0; i < ARRAY_SIZE(conf_t2t); i++) {
		t2t_tag_init(&conf_t2t[i], 16U);
		t2t_tag_load_b1(&conf_t2t[i]);
		t4t_tag_load(&conf_t4t[i], &t4t_spec_b, 0U);
	}
}

void conf_after(void *f)
{
	ARG_UNUSED(f);

	(void)NODE_BACKEND.api->stop(&NODE_BACKEND);
	zassert_equal(conf->violations(), 0U, "emulator: %s", nfcs_nci_emul_violation(conf_nci()));
}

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
