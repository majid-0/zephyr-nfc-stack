/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 6.10 (FDT_A,LISTEN), Tables 22
 *          and 23; ISO/IEC 14443-3:2018 section 6.2.3.1 (odd parity); section 8.7.1 (SENSF_RES
 *          time slots)
 */

/*
 * The antenna of the emulated ST25R3916 for card models
 * (<nfc_stack/test/card_model.h>). Each NFC-A card has a listener of
 * st25r3916_emul.h of its own, through which it receives each frame the chip
 * puts on air and answers it with odd parity after every whole byte, at
 * FDT_A,LISTEN with n = 9 (Digital 2.3 Tables 22 and 23); the emulator
 * superposes the answers of the cards, so that a collision shows (the card
 * model answers split SDD_REQ frames for the reader to resolve it). A listener
 * is registered when a card first needs one and stays when its card is taken
 * away (it then answers nothing and the next card takes it); it is registered
 * anew by the next placement after st25r3916_emul_reset() or
 * st25r3916_emul_listeners_clear(), which remove every listener.
 *
 * A card model of NFC-B, NFC-F or NFC-V goes in through the emulator's card
 * path instead (st25r3916_emul_bfv.h): the antenna adds one card there for
 * each, whose frames, which the emulator hands over without their EoD, it
 * passes to nfcs_card_model_rf_b(), nfcs_card_model_rf_f() or
 * nfcs_card_model_rf_v(). A SENSF_RES goes out in the time slot the model
 * names (Digital 2.3 section 8.7.1); every other answer at the emulator's
 * default delay. Adding one leaves the
 * others as they are; taking one away clears the card path
 * (st25r3916_emul_cards_clear()) and adds the others again, which power up.
 * A placement takes every card off the antenna first.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_CARD_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_CARD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

#include <nfc_stack/test/card_model.h>

struct st25r3916_emul_antenna;

/** The listener of one NFC-A card. */
struct st25r3916_emul_slot {
	struct st25r3916_emul_antenna *c;
	/* Under the emulator's lock: the card in it, or NULL. */
	struct nfcs_card_model *card;
	/* The listener is registered with the emulator. */
	bool registered;
};

/** One emulated chip's antenna. */
struct st25r3916_emul_antenna {
	struct nfcs_card_model_antenna ant;
	const struct emul *emul;
	struct st25r3916_emul_slot a[NFCS_CARD_MODEL_CARDS_];
	/* The NFC-B, NFC-F and NFC-V cards in the emulator's card path, the oldest first. */
	struct nfcs_card_model *bv[NFCS_CARD_MODEL_CARDS_];
	size_t bv_count;
	/* Under the emulator's lock. */
	bool field;
	uint8_t tx[(size_t)CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX + 2U];
};

/** Register the antenna of @p emul; once, at boot (st25r3916_emul_card.c does it for every
 *  enabled chip node).
 */
int st25r3916_emul_antenna_register(struct st25r3916_emul_antenna *c, const struct emul *emul);

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_CARD_H_ */
