/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ISO/IEC 14443-3:2018 Annex B (CRC_A); NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          Tables 6, 12, 13, 18, 20 and 21
 */

/** @file A poller's side of the air, written here from the documents, for the model's cases. */

#ifndef NFC_STACK_TEST_CARD_MODEL_AIR_H_
#define NFC_STACK_TEST_CARD_MODEL_AIR_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/test/card_model.h>

/** SENS_REQ and ALL_REQ, 7-bit short frames. Digital 2.3 Table 6. */
#define AIR_SENS_REQ 0x26U
#define AIR_ALL_REQ  0x52U

/** Longest frame either way in these cases, CRC_A included. */
#define AIR_MAX (CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX + 2U)

/** The answer to the last air_send(). */
struct air_rx {
	bool answered;
	uint8_t data[AIR_MAX];
	size_t bits;
};

/** CRC_A of @p n bytes, as two bytes low first. ISO/IEC 14443-3 Annex B. */
void air_crc(const uint8_t *d, size_t n, uint8_t out[2]);

/** True when the last two of @p n bytes are the CRC_A of the others. */
bool air_crc_ok(const uint8_t *d, size_t n);

/** Send @p bits of @p d as they are. */
void air_send_bits(struct nfcs_card_model *card, const uint8_t *d, size_t bits, struct air_rx *rx);

/** Send @p n bytes with CRC_A added. */
void air_send_crc(struct nfcs_card_model *card, const uint8_t *d, size_t n, struct air_rx *rx);

/** A short frame (7 bits). */
void air_short(struct nfcs_card_model *card, uint8_t cmd, struct air_rx *rx);

/**
 * Collision resolution and selection of the one card: SENS_REQ (or ALL_REQ),
 * SDD_REQ and SEL_REQ at each cascade level, checking every answer against
 * @p a. Returns the last SEL_RES, or -1 on the first wrong answer.
 */
int air_select(struct nfcs_card_model *card, const struct nfcs_card_model_a *a, bool wake);

/** An answer of whole bytes with a correct CRC_A, @p n bytes before it. */
bool air_is_crc_answer(const struct air_rx *rx, size_t n);

#endif /* NFC_STACK_TEST_CARD_MODEL_AIR_H_ */
