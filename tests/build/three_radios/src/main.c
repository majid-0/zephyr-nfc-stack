/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Three stacks at once, each defined on its radio's devicetree node with
 * NFCS_STACK_DT_DEFINE() and nothing else: an ST25R3916B (it polls on the
 * digital backend), a PN7160 (it polls on the NCI backend) and the NFCT
 * (it emulates a card on its radio of rf.h). Built, not run;
 * src/providers.c makes the link fail when one of the three providers is
 * missing.
 */

#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

NFCS_STACK_DT_DEFINE(st_stack, DT_NODELABEL(nfc_st));
NFCS_STACK_DT_DEFINE(nci_stack, DT_NODELABEL(nfc_nci));
NFCS_STACK_DT_DEFINE(nfct_stack, DT_NODELABEL(nfct));

/* SENS_RES 44h 00h: double-size NFCID1; SEL_RES 00h: Type 2 tag. Digital 2.3 Req 6.8.2.3. */
static const struct nfcs_listen_a card_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
};

static uint8_t card_mem[64];

NFCS_CE_T2T_DEFINE(card, &card_id, card_mem, sizeof(card_mem), false);

int main(void)
{
	const struct nfcs_discovery_cfg poll = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	const struct nfcs_discovery_cfg listen = {.listen = &card};
	struct nfcs_event evt;
	int ret;

	ret = nfcs_start(&st_stack, &poll);
	if (ret == 0) {
		ret = nfcs_start(&nci_stack, &poll);
	}
	if (ret == 0) {
		ret = nfcs_start(&nfct_stack, &listen);
	}
	if (ret == 0) {
		(void)nfcs_process(&st_stack, &evt, K_NO_WAIT);
		(void)nfcs_process(&nci_stack, &evt, K_NO_WAIT);
		(void)nfcs_process(&nfct_stack, &evt, K_NO_WAIT);
	}
	(void)nfcs_stop(&nfct_stack);
	(void)nfcs_stop(&nci_stack);
	(void)nfcs_stop(&st_stack);

	return ret;
}
