/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.3.2, 9.5.2, 9.6 (Listen Mode
 *          requirements), Appendix B.5 (Table 112);
 *          ISO/IEC 15693-3:2019 clauses 4.1 and 8 (anticollision, slots)
 */

/**
 * @file
 * @brief An NFC-V tag in the field of the emulated ST25R3916, for tests.
 *
 * Written from the listener's side: it answers INVENTORY_REQ in 1 slot mode
 * when the MASK_LEN least significant bits of its UID equal the mask, and in
 * 16 slot mode in the slot given by the 4 UID bits after them, the slots
 * counted by the Isolated EoF Frames that follow (Digital 2.3 Reqs 9.6.1.9,
 * 9.6.2.2, 9.6.2.4, 9.6.2.6; ISO/IEC 15693-3:2019 clause 8). Every other
 * request goes to a Type 5 memory model (t5t_tag.h) when it has one. Frames
 * without a correct CRC_V or with a coding error are not answered.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_NFCV_TAG_H_
#define NFC_STACK_TESTS_SUPPORT_NFCV_TAG_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

#include "t5t_tag.h"

struct nfcv_tag {
	/** UID, least significant byte first, E0h last. */
	uint8_t uid[8];
	uint8_t dsfid;
	/** The memory behind the other commands, or NULL. */
	struct t5t_tag *mem;
	/** Requests other than INVENTORY_REQ to ignore before answering again. */
	unsigned int drop;
	/** Out: INVENTORY_REQs, Isolated EoFs and other requests received. */
	unsigned int inventories;
	unsigned int eofs;
	unsigned int requests;
	/** Out: INVENTORY_RES sent. */
	unsigned int answers;
	/* The 16 slot round: the slot now and the tag's own, or none. */
	bool in_round;
	uint8_t slot;
	uint8_t my_slot;
};

/** Set the tag up; @p mem may be NULL. */
void nfcv_tag_init(struct nfcv_tag *tag, const uint8_t uid[8], struct t5t_tag *mem);

/** Put the tag in the field of @p target (st25r3916_emul_card_add()). */
int nfcv_tag_add(const struct emul *target, struct nfcv_tag *tag);

#endif /* NFC_STACK_TESTS_SUPPORT_NFCV_TAG_H_ */
