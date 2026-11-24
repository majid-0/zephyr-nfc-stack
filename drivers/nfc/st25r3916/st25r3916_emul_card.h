/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 6.10 (FDT_A,LISTEN), Tables 22
 *          and 23; ISO/IEC 14443-3:2018 section 6.2.3.1 (odd parity)
 */

/*
 * The antenna of the emulated ST25R3916 for card models
 * (<nfc_stack/test/card_model.h>): one listener of st25r3916_emul.h, through
 * which the card on the antenna receives each frame the chip puts on air and
 * answers it with odd parity after every whole byte, at FDT_A,LISTEN with
 * n = 9 (Digital 2.3 Tables 22 and 23). The listener is registered at the
 * first placement and again at the next one after st25r3916_emul_reset() or
 * st25r3916_emul_listeners_clear(), which remove it.
 *
 * A card model of NFC-B or NFC-V goes in through the emulator's card path
 * instead (st25r3916_emul_bfv.h): the antenna adds one card there, whose
 * frames, which the emulator hands over without their EoD, it passes to
 * nfcs_card_model_rf_b() or nfcs_card_model_rf_v(). A placement replaces the
 * card on the antenna, whatever its technology, and takes every other card
 * out of the emulator's card path (st25r3916_emul_cards_clear()).
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_CARD_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_CARD_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

#include <nfc_stack/test/card_model.h>

/** One emulated chip's antenna. */
struct st25r3916_emul_antenna {
	struct nfcs_card_model_antenna ant;
	const struct emul *emul;
	/* Under the emulator's lock. */
	struct nfcs_card_model *card;
	/* The NFC-B or NFC-V card in the emulator's card path, if any. */
	struct nfcs_card_model *bv;
	bool field;
	uint8_t tx[CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX + 2U];
};

/** Register the antenna of @p emul; once, at boot (st25r3916_emul_card.c does it for every
 *  enabled chip node).
 */
int st25r3916_emul_antenna_register(struct st25r3916_emul_antenna *c, const struct emul *emul);

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_CARD_H_ */
