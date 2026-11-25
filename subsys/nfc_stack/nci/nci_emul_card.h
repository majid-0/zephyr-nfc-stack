/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 7, 8.2 and 8.3, Tables 68 and 95
 */

/*
 * A card model (<nfc_stack/test/card_model.h>) as a remote target of the
 * generic emulated NCI controller (nci_emul_rf.h), for tests. The first card
 * takes the last slot of the field, the next one the slot before it, and so on
 * (up to NFCS_NCI_EMUL_RF_TARGETS_MAX cards), out of the way of a test that
 * fills the field from slot 0. The controller resolves collisions and selects
 * from each card's identity (NCI 2.0 Table 68) and, for an APDU card, sends the
 * card's ATS as its RATS response (Table 95) and hands over whole APDUs; a
 * Type 2 or frame card gets each frame of the Frame RF Interface. A poll
 * powers the card up; an activation selects it; a deactivation puts it to
 * sleep.
 *
 * A chip's emulator registers one struct nfcs_nci_emul_card per controller
 * as an antenna (nfcs_nci_emul_card_register()).
 */

#ifndef NFC_STACK_NCI_EMUL_CARD_H_
#define NFC_STACK_NCI_EMUL_CARD_H_

#include <zephyr/device.h>

#include <nfc_stack/test/card_model.h>

#include "nci_emul.h"
#include "nci_emul_rf.h"

/** One controller's antenna. */
struct nfcs_nci_emul_card {
	struct nfcs_card_model_antenna ant;
	struct nfcs_nci_emul *nci;
	/* The card at each slot of the controller's field, or NULL. */
	struct nfcs_card_model *by_slot[NFCS_NCI_EMUL_RF_TARGETS_MAX];
};

/**
 * @brief Register the antenna of the controller @p nci, which emulates the
 *        chip of device @p reader. At boot, once per controller.
 *
 * @retval 0 or the error of nfcs_card_model_antenna_register().
 */
int nfcs_nci_emul_card_register(struct nfcs_nci_emul_card *c, const struct device *reader,
				struct nfcs_nci_emul *nci);

#endif /* NFC_STACK_NCI_EMUL_CARD_H_ */
