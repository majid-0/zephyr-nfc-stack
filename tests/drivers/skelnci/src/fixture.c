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
 *   subsys/nfc_stack/backend/nci_dt.c defines for it. The cases' fixture is
 *   the one every NCI chip part shares (tests/support/nci_be_conf.h); here is
 *   what is the chip's: its emulator, its restart, and that it cannot reset
 *   itself.
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/init.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include <nfc_stack/stack.h>

#include "backend.h"
#include "be_conf.h"
#include "nci_backend.h"
#include "nci_be_conf.h"
#include "nci_emul.h"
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

static struct t2t_tag conf_t2t[BE_CONF_SLOTS];
static struct t4t_tag conf_t4t[BE_CONF_SLOTS];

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

/* The emulated skelnci cannot reset itself: self_reset is NULL and that case is skipped. */
const struct nci_be_chip nci_be_chip = {
	.be = &NODE_BACKEND,
	.nci = conf_nci,
	.reset = conf_reset,
	.self_reset = NULL,
};

const struct be_conf_desc be_conf_target = {
	.name = "nci/skelnci",
	.be = &NODE_BACKEND,
	.t2t = conf_t2t,
	.t4t = conf_t4t,
	NCI_BE_CONF_COMMON,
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
