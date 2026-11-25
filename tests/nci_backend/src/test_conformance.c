/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 5.2, 7.1 and 8.3.2, Tables 68, 78, 95, 129 and 139;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20 (SEL_RES)
 */

/*
 * The fixture of the NCI backend for the backend conformance library
 * (tests/backend/conformance/lib/be_conf.h). The cases put a Type 2 tag or an
 * ISO-DEP card in the field of the emulated PN7160, take it out, fault its
 * next answer, make the controller misbehave, and read how often the
 * backend reset it; how, is the fixture every NCI chip part shares
 * (tests/support/nci_be_conf.h). Here is what is the PN7160's: its emulator,
 * its restart, and that it can reset itself. The cases are the library's;
 * what they ask of the backend, backend.h, stack.h, xfer.h and errors.h say.
 */

#include <zephyr/devicetree.h>

#include <nfc_stack/stack.h>

#include "be_conf.h"
#include "fixture.h"
#include "nci_be_conf.h"
#include "pn7160_emul.h"

#define NODE         DT_NODELABEL(nfc)
#define NODE_BACKEND NFCS_BACKEND_DT_NAME(NODE)
extern const struct nfcs_backend NODE_BACKEND;

static void chip_reset(void)
{
	fx_conf.reset();
}

/* A CORE_RESET_NTF the controller sends on its own. */
static bool chip_self_reset(void)
{
	zassert_ok(pn7160_emul_assert_reset(fx_emul, 0x01U, 0x1234U));

	return true;
}

const struct nci_be_chip nci_be_chip = {
	.be = &NODE_BACKEND,
	.nci = fx_nci,
	.reset = chip_reset,
	.self_reset = chip_self_reset,
};

const struct be_conf_desc be_conf_target = {
	.name = "nci/pn7160",
	.be = &NODE_BACKEND,
	.t2t = conf_t2t,
	.t4t = conf_t4t,
	NCI_BE_CONF_COMMON,
};

ZTEST_SUITE(be_conf, NULL, NULL, be_conf_before, be_conf_after, NULL);
ZTEST_SUITE(be_conf_errors, NULL, NULL, be_conf_before, be_conf_after, NULL);
ZTEST_SUITE(be_conf_activation, NULL, NULL, be_conf_before, be_conf_after, NULL);
