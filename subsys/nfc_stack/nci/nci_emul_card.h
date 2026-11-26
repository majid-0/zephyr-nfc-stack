/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 7, 8.2 and 8.3, Tables 68 and 95; NCI 2.0 section
 *          8.2.2.2, Tables 70, 72, 74 and 96 (NFC-B, NFC-F and NFC-V targets)
 */

/*
 * A card model (<nfc_stack/test/card_model.h>) as a remote target of the
 * generic emulated NCI controller (nci_emul_rf.h), for tests. The first card
 * takes the last slot of the field, the next one the slot before it, and so on
 * (up to NFCS_NCI_EMUL_RF_TARGETS_MAX cards), out of the way of a test that
 * fills the field from slot 0. The controller resolves collisions and selects
 * from each card's identity (NCI 2.0 Table 68) and, for an APDU card, sends the
 * card's ATS as its RATS response (Table 95) and hands over whole APDUs; a
 * Type 2 or frame card gets each frame of the Frame RF Interface. An NFC-B,
 * NFC-F or NFC-V card becomes the target of its kind (nci_emul_rf.h: an NFC-B
 * ISO-DEP card NFCS_NCI_EMUL_RF_ISO_DEP_B with ATTRIB Response 00h, an NFC-B
 * frame card NFCS_NCI_EMUL_RF_FRAME_B, NFC-F NFCS_NCI_EMUL_RF_T3T, NFC-V
 * NFCS_NCI_EMUL_RF_T5T) with the parameters of Tables 70, 72 and 74 from
 * nfcs_card_model_poll_res(); its frames go to the model as on air without
 * the CRC (nfcs_card_model_rf_b(), _rf_f() with LEN first, _rf_v()), and an
 * RF_T3T_POLLING_CMD reaches an NFC-F card as a SENSF_REQ. A poll powers the
 * card up; an activation selects it; a deactivation puts it to sleep.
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
