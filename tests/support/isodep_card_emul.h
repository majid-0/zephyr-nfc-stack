/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20; NFC Forum Activity 2.3
 *          (2023-02-03) sections 6.6 and 6.10
 */

/**
 * @file
 * @brief A Type 4A card in the field of the emulated ST25R3916: an NFC-A
 *        card model (nfca_card.h) with the ISO-DEP layer of isodep_card.h
 *        above it.
 *
 * The NFC-A model does detection, collision resolution, selection, SLP_REQ
 * before RATS, and the one-shot faults of nfca_card.h on those answers. Its
 * SEL_RES must name ISO-DEP (b6 set, Digital 2.3 Table 20); once it is in
 * ACTIVE_A (ACTIVE_A*) its ISO-DEP hook (nfca_card_isodep_fn) hands every
 * frame to the ISO-DEP model: a Valid RATS moves it to CARD_EMULATOR_4A
 * (Activity 2.3 Req 6.6.1.3), and from there every frame is its, until
 * S(DESELECT) puts the card in SLEEP_A (Req 6.10.1.2) or the field goes off.
 * A frame that is not a Valid RATS in ACTIVE_A goes back to the NFC-A model,
 * which takes it as OTHER (Req 6.6.1.5) or as SLP_REQ.
 *
 * The card registers its own listener with the emulator, as t2t_card.h
 * does, because an ISO-DEP answer can be longer than an nfca_card answer
 * holds; nfca_card_emul.h's set_present() and set_fault() work on @c card as
 * for any card.
 *
 * Not thread-safe by itself: the emulator calls it with its lock held; the
 * calls below that change it take that lock.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_ISODEP_CARD_EMUL_H_
#define NFC_STACK_TESTS_SUPPORT_ISODEP_CARD_EMUL_H_

#include <stdbool.h>

#include <zephyr/drivers/emul.h>

#include "isodep_card.h"
#include "nfca_card.h"

#ifdef __cplusplus
extern "C" {
#endif

/** One Type 4A card. Set up with isodep_card_emul_attach(). */
struct isodep_emul_card {
	/** The NFC-A side. */
	struct nfca_card card;
	/** The ISO-DEP side; its stats and log are read by tests. */
	struct isodep_card iso;
	/** @cond INTERNAL_HIDDEN */
	struct isodep_card_tx tx;
	bool answer;
	bool leave;
	/** @endcond */
};

/**
 * @brief Put a Type 4A card in the field of the emulated chip.
 *
 * Sets @p ncfg's ISO-DEP hook, sets both models up (nfca_card_init(),
 * isodep_card_init()) and registers the listener; the card learns the state
 * of the field at once. It stays registered until
 * st25r3916_emul_listeners_clear() or st25r3916_emul_reset().
 *
 * Thread only, with no frame on air.
 *
 * @param emul The emulated chip.
 * @param c    The card; must outlive the registration.
 * @param ncfg Its NFC-A side; its SEL_RES should have b6 set. Borrowed.
 * @param icfg Its ISO-DEP side. Borrowed.
 *
 * @retval 0       on success.
 * @retval -ENOMEM if the emulator holds no more listeners.
 */
int isodep_card_emul_attach(const struct emul *emul, struct isodep_emul_card *c,
			    struct nfca_card_config *ncfg, const struct isodep_card_config *icfg);

/**
 * @brief isodep_card_set_fault() with the emulator's lock held.
 *
 * @param emul  The emulated chip the card is attached to.
 * @param c     The card.
 * @param fault The fault; copied.
 */
void isodep_card_emul_set_fault(const struct emul *emul, struct isodep_emul_card *c,
				const struct isodep_card_fault *fault);

/**
 * @brief isodep_card_set_fault2() with the emulator's lock held.
 *
 * @param emul  The emulated chip the card is attached to.
 * @param c     The card.
 * @param fault The fault; copied.
 */
void isodep_card_emul_set_fault2(const struct emul *emul, struct isodep_emul_card *c,
				 const struct isodep_card_fault *fault);

/**
 * @brief isodep_card_stats_clear() with the emulator's lock held.
 *
 * @param emul The emulated chip the card is attached to.
 * @param c    The card.
 */
void isodep_card_emul_stats_clear(const struct emul *emul, struct isodep_emul_card *c);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_ISODEP_CARD_EMUL_H_ */
