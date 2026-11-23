/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 to 7.9 (Listen Mode
 *          columns), 15.6 (Listen Mode columns); ISO/IEC 14443-3:2018 clauses 7.4 (PICC
 *          states), 7.6 (anticollision response rules), 7.7 to 7.12
 */

/**
 * @file
 * @brief A modelled NFC-B card, written from the Listener's side.
 *
 * States of ISO/IEC 14443-3 clause 7.4: IDLE, READY-REQUESTED,
 * READY-DECLARED, ACTIVE (PROTOCOL) and HALT (SLEEP_B in Digital 2.3). On
 * ALLB_REQ (any state but ACTIVE) or SENSB_REQ (IDLE and READY), with AFI
 * 00h or its own, it takes slot R = (@c slot_pick mod N) + 1 of the N slots
 * PARAM names (an RFU NI is 16, Req 7.6.1.9; the pick is fixed by the test
 * instead of random, clause 7.6) and answers SENSB_RES at once in slot 1,
 * else on the SLOT_MARKER of slot R. SLPB_REQ with its NFCID0 in READY or
 * ACTIVE: SLPB_RES and HALT. ATTRIB with its NFCID0 in READY-DECLARED: the
 * ATTRIB Response (MBLI, the DID received) and ACTIVE. Every other frame is
 * ignored. Field off: back to IDLE.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_NFCB_CARD_H_
#define NFC_STACK_TESTS_SUPPORT_NFCB_CARD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bf_field.h"

enum nfcb_card_state {
	NFCB_CARD_IDLE,
	NFCB_CARD_READY_REQ,
	NFCB_CARD_READY_DECL,
	NFCB_CARD_ACTIVE,
	NFCB_CARD_HALT,
};

struct nfcb_card {
	/** Must be first: the field calls through it. */
	struct bf_card base;
	/** Bytes 2 to 13 of SENSB_RES: NFCID0, Application Data, Protocol Info (3 or 4). */
	uint8_t nfcid0[4];
	uint8_t app[4];
	uint8_t proto[4];
	/** Protocol Info has the fourth byte: sent only when PARAM b5 asks (Req 7.6.1.11). */
	bool ext;
	/** AFI of the card's application; it also answers AFI 00h (Req 7.6.1.4). */
	uint8_t afi;
	/** Fixed pick for the slot choice. */
	uint8_t slot_pick;
	/** MBLI in the ATTRIB Response. */
	uint8_t mbli;
	/** Answer ATTRIB with this DID instead of the one received (when set). */
	bool wrong_did;
	/** Stay silent on SLPB_REQ. */
	bool no_sleep;
	/** Stay silent on ATTRIB. */
	bool no_attrib;

	/* State the model keeps. */
	enum nfcb_card_state state;
	uint8_t slot;
	uint8_t did;
	uint8_t fsdi;
	uint8_t param1;
	uint8_t param3;
	unsigned int sensb_sent;
	unsigned int attribs;
	unsigned int slpbs;
};

/** Ready @p card for the field: callbacks set, state IDLE, counters 0. */
void nfcb_card_init(struct nfcb_card *card);

#endif /* NFC_STACK_TESTS_SUPPORT_NFCB_CARD_H_ */
