/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief Puts NFC-A card models (nfca_card.h) in the field of the emulated
 *        ST25R3916, as listeners of st25r3916_emul.h.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_NFCA_CARD_EMUL_H_
#define NFC_STACK_TESTS_SUPPORT_NFCA_CARD_EMUL_H_

#include <stdbool.h>

#include <zephyr/drivers/emul.h>

#include "nfca_card.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register @p card as a listener of the emulated chip.
 *
 * The card learns the state of the field at once. It stays registered until
 * st25r3916_emul_listeners_clear() or st25r3916_emul_reset().
 *
 * @param emul The emulated chip.
 * @param card The card; must outlive the registration.
 *
 * @retval 0 on success.
 * @retval -ENOMEM if the emulator holds no more listeners.
 */
int nfca_card_emul_attach(const struct emul *emul, struct nfca_card *card);

/**
 * @brief nfca_card_set_present() with the emulator's lock held, so that a
 *        frame another thread is sending sees the card in or out, not half way.
 *
 * @param emul    The emulated chip the card is attached to.
 * @param card    The card.
 * @param present In the field.
 */
void nfca_card_emul_set_present(const struct emul *emul, struct nfca_card *card, bool present);

/**
 * @brief nfca_card_set_fault() with the emulator's lock held.
 *
 * @param emul  The emulated chip the card is attached to.
 * @param card  The card.
 * @param fault The fault; copied.
 */
void nfca_card_emul_set_fault(const struct emul *emul, struct nfca_card *card,
			      const struct nfca_card_fault *fault);

/**
 * @brief nfca_card_miss_fields() with the emulator's lock held.
 *
 * @param emul  The emulated chip the card is attached to.
 * @param card  The card.
 * @param after Field-on periods to take part in first.
 * @param count Field-on periods to miss.
 */
void nfca_card_emul_miss_fields(const struct emul *emul, struct nfca_card *card, uint32_t after,
				uint32_t count);

/**
 * @brief nfca_card_ignore_slp_req() with the emulator's lock held.
 *
 * @param emul  The emulated chip the card is attached to.
 * @param card  The card.
 * @param count SLP_REQ to ignore, or NFCA_CARD_SLP_IGNORE_ALL.
 */
void nfca_card_emul_ignore_slp_req(const struct emul *emul, struct nfca_card *card, uint32_t count);

/**
 * @brief Set the card's strength in the emulator's mix
 *        (st25r3916_emul_listener_strength()); higher is stronger.
 *
 * @param emul     The emulated chip the card is attached to.
 * @param card     The card.
 * @param strength Its strength.
 *
 * @retval 0 on success.
 * @retval -ENOENT if the card is not attached.
 */
int nfca_card_emul_strength(const struct emul *emul, struct nfca_card *card, uint8_t strength);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_NFCA_CARD_EMUL_H_ */
