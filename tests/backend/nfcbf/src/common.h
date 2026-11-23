/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/** @file Fixture of the NFC-B and NFC-F poll suite: the radio of tests/support/bf_field.h. */

#ifndef NFC_STACK_TEST_NFCBF_COMMON_H_
#define NFC_STACK_TEST_NFCBF_COMMON_H_

#include <nfc_stack/rf.h>

#include "bf_field.h"
#include "nfcb_card.h"
#include "nfcf_card.h"

/** Reset the field, claim the radio. */
void bf_before(void *fixture);

/** Release the radio. */
void bf_after(void *fixture);

/** Set @p tech at @p rate and switch the field on. */
void bf_start(enum nfcs_tech tech, enum nfcs_bitrate rate);

/** A Type 4B card with NFCID0 @p id0 and slot pick @p pick: FSCI 8, FWI 4, DID supported. */
void bf_card_b(struct nfcb_card *card, uint8_t id0, uint8_t pick);

/** A Type 3 card with NFCID2 byte 8 @p id and slot pick @p pick, SC 12FCh. */
void bf_card_f(struct nfcf_card *card, uint8_t id, uint8_t pick);

#endif /* NFC_STACK_TEST_NFCBF_COMMON_H_ */
