/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 10, 11 and 20, Req 12.6.1.2;
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) Table 3, RQ_T2T_CSE_017; NFC Forum
 * Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK)
 */

/**
 * @file
 * @brief A Type 2 tag in the field of the emulated ST25R3916: an NFC-A card
 *        model (nfca_card.h) whose memory is a Type 2 tag model (t2t_tag.h).
 *
 * The card model does the NFC-A side: field, detection, collision
 * resolution, activation, SLP_REQ, CRC_A and the time of each answer. Every
 * command it receives once active, other than SLP_REQ, goes through its
 * Type 2 hook (nfca_card_t2t_fn) to t2t_tag_exchange(), and the tag model's
 * result goes back on air:
 *
 * | t2t_tag_exchange()                  | On air                          |
 * |-------------------------------------|---------------------------------|
 * | 0, 16 whole bytes (READ)            | the 16 bytes and CRC_A          |
 * | 0, rx_len 1, rx_last_bits 4 (ACK)   | 4 bits, the low nibble of rx[0] |
 * | -EPROTO (NACK)                      | 4 bits, NACK 0h                 |
 * | anything else                       | nothing                         |
 *
 * NACK 0h is one of the four NACK values of Digital Protocol 1.0 Table 53
 * (ACK is Table 55): later versions of Digital Protocol moved the Type 2 Tag
 * platform to the Type 2 Tag specification, whose version after 1.1 is not
 * on hand. The tag model does not say which NACK it means, so the first is
 * taken.
 *
 * After a NACK or no answer to READ, WRITE or SECTOR SELECT packet 1, and
 * after any answer to packet 2, the card leaves ACTIVE_A for IDLE (ACTIVE_A*
 * for SLEEP_A), as the NOTE to Digital 2.3 Req 12.6.1.2 says a Type 2 tag
 * does (nfca_card_config, t2t_error_idle); a reader then has to activate it
 * again. No answer to packet 2 is its passive ACK, not an error, and makes
 * no fall (the tag model returns -ETIMEDOUT for it, which goes on air as
 * nothing).
 *
 * The sectors are the tag model's (t2t_tag.h; attach sets its @c air). The
 * card tells it of every fall from ACTIVE_A (ACTIVE_A*) to another state,
 * by a fall-back, OTHER or SLP_REQ (t2t_tag_fall_back(), which keeps or
 * resets the sector by the model's @c after), and of every change of the
 * field and every leaving of it (t2t_tag_power_up(), sector 0, T2TOP 1.1
 * RQ_T2T_CSE_017). For the reading in which the tag stays active after a
 * refusal (t2t_tag.h, T2T_AFTER_STAYS) a test also clears
 * @c cfg.t2t_error_idle.
 *
 * The card registers its own listener with the emulator instead of
 * nfca_card_emul_attach(), so that it can log the time of each Type 2
 * answer and leave the field in the middle of a call; nfca_card_emul.h's
 * set_present() and set_fault() work on @c card as for any card.
 *
 * Not thread-safe by itself: the emulator calls it with its lock held, and
 * the calls below that change it take that lock.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_T2T_CARD_H_
#define NFC_STACK_TESTS_SUPPORT_T2T_CARD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

#include "nfca_card.h"
#include "t2t_tag.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Type 2 commands whose answer the card logs; later ones are counted only. */
#define T2T_CARD_LOG_MAX 512U

/** NACK as the card sends it: 0h. Digital 1.0 Table 53 (file comment). */
#define T2T_CARD_NACK 0x0U

/** One Type 2 command the card received, and what it sent back. */
struct t2t_card_entry {
	/** The command's first byte. */
	uint8_t cmd;
	/** Its BNo, the second byte, or 0 for a 1-byte command. */
	uint8_t bno;
	/** The card answered (the hook gave an answer and no fault silenced it). */
	bool answered;
	/** From the end of the command to the start of the answer, in carrier periods. */
	uint32_t delay_fc;
};

/** One card. Set up with t2t_card_attach(); fields are read by tests. */
struct t2t_card {
	/** The NFC-A side. */
	struct nfca_card card;
	/** Its configuration: NFCID1, SENS_RES, SEL_RES, the hook. */
	struct nfca_card_config cfg;
	/** The memory side; borrowed. */
	struct t2t_tag *tag;
	/** Type 2 commands received since attach or the last t2t_card_log_clear(). */
	uint32_t count;
	/** The first T2T_CARD_LOG_MAX of them. */
	struct t2t_card_entry log[T2T_CARD_LOG_MAX];
	/** @cond INTERNAL_HIDDEN */
	bool leave_armed;
	uint32_t leave_left;
	bool hooked;
	/** @endcond */
};

/**
 * @brief Put a Type 2 tag in the field of the emulated chip.
 *
 * The card is set up in the field (nfca_card_init()) with @p nfcid1, the
 * SENS_RES of its size with bit frame SDD in b1 (Digital 2.3 Tables 10 and
 * 11), a Type 2 SEL_RES (Table 20) and t2t_error_idle set; it learns the
 * state of the field at once. It stays registered until st25r3916_emul_listeners_clear() or
 * st25r3916_emul_reset().
 *
 * Thread only, with no frame on air (the emulator's listeners are not
 * locked against a frame in progress while one is added).
 *
 * @param emul   The emulated chip.
 * @param c      The card; must outlive the registration.
 * @param nfcid1 Its NFCID1, nfcid1_0 first.
 * @param len    4, 7 or 10.
 * @param tag    Its memory; must outlive the registration.
 *
 * @retval 0       on success.
 * @retval -EINVAL if @p len is not 4, 7 or 10.
 * @retval -ENOMEM if the emulator holds no more listeners.
 */
int t2t_card_attach(const struct emul *emul, struct t2t_card *c, const uint8_t *nfcid1, uint8_t len,
		    struct t2t_tag *tag);

/**
 * @brief Make the card leave the field after @p n more Type 2 commands.
 *
 * The card answers the next @p n frames it receives while active, then
 * leaves the field (nfca_card_set_present() false) just before the next one,
 * which therefore gets no answer. With the emulator's lock held.
 *
 * Thread only; does not block.
 *
 * @param emul The emulated chip the card is attached to.
 * @param c    The card.
 * @param n    Frames still answered.
 */
void t2t_card_leave_after(const struct emul *emul, struct t2t_card *c, uint32_t n);

/**
 * @brief Empty the card's log of Type 2 commands. With the emulator's lock held.
 *
 * Thread only; does not block.
 *
 * @param emul The emulated chip the card is attached to.
 * @param c    The card.
 */
void t2t_card_log_clear(const struct emul *emul, struct t2t_card *c);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TESTS_SUPPORT_T2T_CARD_H_ */
