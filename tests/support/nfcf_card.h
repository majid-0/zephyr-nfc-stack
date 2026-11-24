/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.4, 8.6 and 8.7.1 (Listen
 *          Mode columns), Appendix B.4
 */

/**
 * @file
 * @brief A modelled NFC-F card, written from the Listener's side.
 *
 * Answers a SENSF_REQ whose LEN is right, at 212 or 424 kbit/s as it is
 * set to accept (Req 8.6.1.4), whose SC is FFFFh or (Type 3 Tag Platform
 * only) its own (Req 8.6.1.6), in the time slot (@c slot_pick mod (TSN + 1))
 * (Req 8.6.1.13, fixed by the test instead of random), starting at TDELAY +
 * n x TTIMESLOT (section 8.7.1). An NFC-DEP card answers only SC FFFFh with
 * RC 00h (Req 8.6.2.7). RD: the System Code for RC 01h on a Type 3 card
 * (Req 8.6.2.17), @c rd_adv for RC 02h when set (Req 8.6.2.19), nothing for
 * RC 00h (Req 8.6.2.15). A second system, when the card has one (@c has_sys2),
 * answers for its own System Code.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_NFCF_CARD_H_
#define NFC_STACK_TESTS_SUPPORT_NFCF_CARD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bf_field.h"

struct nfcf_card {
	/** Must be first. */
	struct bf_card base;
	uint8_t nfcid2[8];
	/** PAD0, PAD1, MRTICHECK, MRTIUPDATE, PAD2. */
	uint8_t pad[8];
	/** System Code, most significant byte first. */
	uint8_t sc[2];
	/** NFC-DEP (NFCID2 01FEh...) rather than Type 3. */
	bool nfc_dep;
	/** RD for RC 02h; sent only when @c adv. */
	bool adv;
	uint8_t rd_adv[2];
	/** Also answer at 424 kbit/s (it always answers at 212). */
	bool at_424;
	uint8_t slot_pick;
	unsigned int answers;
	/**
	 * A second system on the card (Type 3 only), answered when a
	 * SENSF_REQ names its System Code @c sc2: with its own NFCID2
	 * @c nfcid2_2 and, for RC 01h, @c sc2 as RD. CHOSEN: Digital 2.3 Req
	 * 8.6.1.6 lets a Type 3 Listener accept System Codes other than FFFFh
	 * by JIS X 6319-4, which is not on hand; a card holding two systems is
	 * modelled as answering for the one named, SC FFFFh for the first.
	 */
	bool has_sys2;
	uint8_t sc2[2];
	uint8_t nfcid2_2[8];
};

/**
 * @brief The SENSF_RES @p card gives to the SENSF_REQ @p req of @p len bytes
 *        (LEN first), into @p ans (LEN first, no CRC); 0 for none. No bit
 *        rate or slot: the caller places it (the bf_card frame hook, or an
 *        emulated controller). Counts the answer in @c answers.
 */
size_t nfcf_card_sensf(struct nfcf_card *card, const uint8_t *req, size_t len, uint8_t *ans);

/** Ready @p card for the field. */
void nfcf_card_init(struct nfcf_card *card);

#endif /* NFC_STACK_TESTS_SUPPORT_NFCF_CARD_H_ */
