/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2.12, 2.2.13, 4.4.4, Tables 23 and 33
 *          to 35 (DS13541 Tables 24, 34 to 36);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.4, 8.4, 9.1 to 9.4, Appendix B.5
 */

/*
 * Cards of NFC-B, NFC-F and NFC-V for the emulated ST25R3916, the test back
 * door (st25r3916_emul_bfv.c).
 *
 * While the chip is set up as a reader of one of these (Mode definition
 * om ISO14443B, FeliCa or Sub-carrier stream) and the field is on, every
 * transmit command hands the frame, as a card of that technology receives
 * it, to each card of that technology. The cards' answers become the
 * reception: for NFC-B and NFC-F the bytes as the chip stores them, for
 * NFC-V the sub-carrier stream as the chip stores it in Sub-carrier stream
 * mode. NFC-A frames still go to the listeners of st25r3916_emul.h. A
 * scripted answer (st25r3916_emul_answer_push()) still takes precedence.
 *
 * What a card sees and gives is the frame's Data without SoF and EoF and
 * without the EoD, as rf.h counts it: for NFC-F the LEN byte first.
 *
 * The emulator's reading of the stream mode is the chip layer's
 * (st25r3916_poll.c, the CHOSEN points there); the two were written from the
 * same datasheet pages, so their agreement does not show the reading right.
 *
 * Callbacks run with the emulator's lock held; they must not block or call
 * back into the emulator.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_BFV_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_BFV_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

/** Cards the emulator holds at once. */
#define ST25R3916_EMUL_CARDS_MAX 6U

/** Bytes a card's answer may hold, EoD not counted. */
#define ST25R3916_EMUL_CARD_ANSWER_MAX 256U

/** Technologies of a card. */
enum st25r3916_emul_card_tech {
	ST25R3916_EMUL_CARD_B,
	ST25R3916_EMUL_CARD_F,
	ST25R3916_EMUL_CARD_V,
};

/** A frame as a card receives it. */
struct st25r3916_emul_card_rx {
	/** Data without the EoD (NFC-F: LEN first); NULL for an Isolated EoF Frame. */
	const uint8_t *data;
	/** Bytes at @c data. */
	size_t len;
	/**
	 * The frame ended with a correct EoD. A frame without one (or with a
	 * wrong one) is given whole in @c data, its last two bytes included.
	 */
	bool eod_ok;
	/** NFC-V: an Isolated EoF Frame (Digital 2.3 section 9.3.2). */
	bool eof_only;
	/** NFC-V: the coded frame broke Digital 2.3 section 9.1.1; @c data is not valid. */
	bool coding_error;
};

/** A card's answer. */
struct st25r3916_emul_card_tx {
	/** Data without the EoD (NFC-F: LEN first). */
	uint8_t data[ST25R3916_EMUL_CARD_ANSWER_MAX];
	/** Bytes at @c data, 1 to ST25R3916_EMUL_CARD_ANSWER_MAX. */
	size_t len;
	/**
	 * From the end of the frame received to the start of the answer, in
	 * carrier periods; 0 for the technology's default (st25r3916_emul_bfv.c).
	 * NFC-B: to the start of the answer's SoS (FDTB,LISTEN, Digital 2.3
	 * section 7.9.1). NFC-V: from the rising edge of the poller's EoF to the start of the
	 * answer's SoF, its unloaded part included (t1).
	 */
	uint32_t delay_fc;
	/** Send a wrong EoD. */
	bool bad_eod;
};

/** One card: its callbacks and their context. */
struct st25r3916_emul_card {
	enum st25r3916_emul_card_tech tech;
	/** The field went on (@p on true) or off. May be NULL. */
	void (*field)(void *ctx, bool on);
	/**
	 * A frame on air. Return true and fill @p tx to answer, false to stay
	 * silent. @p tx is zeroed before the call.
	 */
	bool (*frame)(void *ctx, const struct st25r3916_emul_card_rx *rx,
		      struct st25r3916_emul_card_tx *tx);
	void *ctx;
};

/**
 * @brief Put a card in the field.
 *
 * The card is copied; its field callback is told the present state at once.
 * st25r3916_emul_reset() and st25r3916_emul_cards_clear() remove every card.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @c frame is NULL or the technology is unknown.
 * @retval -ENOMEM if ST25R3916_EMUL_CARDS_MAX cards are in.
 */
int st25r3916_emul_card_add(const struct emul *target, const struct st25r3916_emul_card *card);

/** @brief Take every card out of the field. They are not told anything. */
void st25r3916_emul_cards_clear(const struct emul *target);

/** @brief Frames handed to cards since the last reset or clear. */
uint32_t st25r3916_emul_card_frames(const struct emul *target);

/*
 * Between st25r3916_emul.c and st25r3916_emul_bfv.c only, with the
 * emulator's lock held.
 */

/** What the chip receives from the cards. */
struct st25r3916_emul_bfv_answer {
	/** From the end of the transmission to the answer's first edge, carrier periods. */
	uint32_t delay_fc;
	/** The answer's time on air, carrier periods. */
	uint32_t air_fc;
	/**
	 * From the answer's first edge to the start the chip detects, carrier
	 * periods; 0 for the emulator's default (four bit periods). NFC-B: the
	 * end of the answer's SoS.
	 */
	uint32_t start_fc;
	/** FIFO bytes, counting a partial last byte. */
	uint16_t len;
	/** Valid bits of a partial last byte, or 0. */
	uint8_t last_bits;
	/** ST25R3916_EMUL_ANSWER_ flags. */
	uint32_t flags;
	/** The FIFO bytes; room for ST25R3916_FIFO_SIZE. */
	uint8_t *data;
};

/** Why the mode registers in space A do not make a modelled B, F or V reader, or NULL. */
const char *st25r3916_emul_bfv_mode_check(const uint8_t *regs);

/**
 * A transmit command in a B, F or V reader mode with the field on: the
 * frame's @p fifo_len bytes (@p bits bits) and the command. Returns true and
 * fills @p answer when a card answers.
 */
bool st25r3916_emul_bfv_frame(const struct emul *target, const uint8_t *regs, uint8_t cmd,
			      const uint8_t *fifo, size_t bits,
			      struct st25r3916_emul_bfv_answer *answer);

/** The field went on or off. */
void st25r3916_emul_bfv_field(const struct emul *target, bool on);

/** The emulator was reset. */
void st25r3916_emul_bfv_reset(const struct emul *target);

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_BFV_H_ */
