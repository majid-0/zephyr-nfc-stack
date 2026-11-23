/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The antenna of each emulated PN7160 for card models (<nfc_stack/test/card_model.h>): the
 * generic emulated NCI controller behind the chip (pn7160_emul_nci()) takes the card as a
 * target (nci_emul_card.h). Registered at boot, one per enabled nxp,pn7160 node.
 */

#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/init.h>

#include "nci_emul_card.h"
#include "pn7160_emul.h"

#define CARD_DEFINE(node) static struct nfcs_nci_emul_card card_##node;
#define CARD_REGISTER(node)                                                                        \
	ret = nfcs_nci_emul_card_register(&card_##node, DEVICE_DT_GET(node),                       \
					  pn7160_emul_nci(EMUL_DT_GET(node)));                     \
	if (ret != 0) {                                                                            \
		return ret;                                                                        \
	}

DT_FOREACH_STATUS_OKAY(nxp_pn7160, CARD_DEFINE)

static int cards_init(void)
{
	int ret = 0;

	DT_FOREACH_STATUS_OKAY(nxp_pn7160, CARD_REGISTER)
	return ret;
}

SYS_INIT(cards_init, APPLICATION, 0);
