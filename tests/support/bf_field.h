/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 3.1 (bit duration), 7.1 to
 *          7.3 (NFC-B frame: SoS, characters of 10 etu, EoS), 8.1 to 8.3 (NFC-F frame:
 *          preamble, SoF B24Dh), Appendix B.4; NFC Forum Activity 2.3 (2023-02-03) section 3
 *          (a collision is a superposition of Responses, NFC-B and NFC-F)
 */

/**
 * @file
 * @brief A radio whose far end is a set of modelled NFC-B and NFC-F cards.
 *
 * A test provider behind rf.h (rf_provider.h): poll NFC-B at 106 kbit/s and
 * NFC-F at 212 and 424 kbit/s, RF tier, direct claim. Each frame sent is
 * handed to every card in the field; each card answers or stays silent and
 * says when its answer starts. The radio plays what a receiver would see:
 * the earliest answer that starts within the frame's wait; -EBADMSG with
 * NFCS_RF_RX_CRC_ERR when a second answer starts before the earliest one has
 * ended (two answers on air at once do not decode, chosen as a bad EoD);
 * -ETIMEDOUT when none starts in time. The EoD is the radio's: cards answer
 * without CRC, and a frame without both CRC flags is counted as a misuse.
 * Answer lengths on air are modelled from the frame formats of Digital 2.3
 * (sources above) only to order and overlap answers.
 *
 * Everything is static; one field per test image.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_BF_FIELD_H_
#define NFC_STACK_TESTS_SUPPORT_BF_FIELD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/rf.h>

#include "rf_provider.h"

/** Bytes a card answer or a recorded frame may hold. */
#define BF_FRAME_MAX 64U
/** Cards in the field at once. */
#define BF_CARDS_MAX 6U
/** Frames recorded. */
#define BF_LOG_LEN   64U

/** A card model. */
struct bf_card {
	/**
	 * A frame on air. Returns the answer length (0 for silence) and sets
	 * @p start_fc, the time from the end of the frame to the start of the
	 * answer.
	 */
	size_t (*frame)(struct bf_card *card, enum nfcs_tech tech, enum nfcs_bitrate rate,
			const uint8_t *tx, size_t len, uint8_t *ans, uint32_t *start_fc);
	/** The field went on or off. */
	void (*field)(struct bf_card *card, bool on);
};

/** What the next frame gets instead of the cards' answers. */
enum bf_fault {
	BF_FAULT_NONE,
	/** Nothing answers. */
	BF_FAULT_SILENT,
	/** The answer arrives with a bad EoD. */
	BF_FAULT_CRC,
	/** The answer arrives with a partial last byte. */
	BF_FAULT_ODD_BITS,
	/** The answer is the bytes given with bf_field_fault_raw(). */
	BF_FAULT_RAW,
	/** The radio fails with -EIO. */
	BF_FAULT_EIO,
};

/** One frame the radio sent. */
struct bf_sent {
	enum nfcs_tech tech;
	enum nfcs_bitrate rate;
	uint32_t flags;
	uint32_t fwt_fc;
	uint8_t tx[BF_FRAME_MAX];
	size_t len;
};

/** The radio, NFCS_RF_ROLE_POLL for NFC-B and NFC-F. */
extern const struct nfcs_rf bf_radio;

/** Back to the start: no cards, no faults, nothing recorded, not claimed. */
void bf_field_reset(void);

/** Put @p card in the field. */
void bf_field_add(struct bf_card *card);

/** The next frame gets @p fault; with @p count > 1, so do the following ones. */
void bf_field_fault(enum bf_fault fault, unsigned int count);

/** BF_FAULT_RAW with these bytes, for the next frame. */
void bf_field_fault_raw(const uint8_t *data, size_t len);

/** Frames sent since the reset. */
size_t bf_field_sent_count(void);

/** Frame @p i since the reset, or NULL. */
const struct bf_sent *bf_field_sent(size_t i);

/** Frames sent without NFCS_RF_TX_CRC and NFCS_RF_RX_CRC both. */
unsigned int bf_field_misuse(void);

#endif /* NFC_STACK_TESTS_SUPPORT_BF_FIELD_H_ */
