/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.14 (listen mode, PT memory, Table
 *          7, B Table 8), 4.4.6, Tables 21 (B 22), 24 (B 25), 32 (B 33), 36 (B 37), 65, 69, 80;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3, 6.4, 6.6 to 6.9
 */

/*
 * Listen side of the ST25R3916 and ST25R3916B emulator: the chip as an NFC-A
 * passive target at 106 kbit/s, and a reader model on the other side of the
 * field (st25r3916_emul_listen.c).
 *
 * The reader switches its field on and off, sends frames and reads what the
 * chip sent. While the chip is in ISO14443A passive target mode (Mode
 * definition targ 1, om 0001b, DS12484 Table 24, DS13541 Table 25) and
 * listens, the emulator plays the chip's part: the automatic collision
 * resolution from the passive target memory (section 4.2.14, Table 7, B
 * Table 8) and, once the chip is in its ACTIVE or ACTIVE* state (Table 69),
 * the frames for the host in the FIFO with their interrupts.
 *
 * The calls below may come from any thread; each takes the emulator's lock.
 * None of them may come from a listener or card callback.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_LISTEN_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_LISTEN_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include "st25r3916_emul.h"

/** States of the NFC-A passive target, as the Passive target display register codes them. */
enum st25r3916_emul_pta {
	ST25R3916_EMUL_PTA_POWER_OFF = 0x0,
	ST25R3916_EMUL_PTA_IDLE = 0x1,
	ST25R3916_EMUL_PTA_READY_L1 = 0x2,
	ST25R3916_EMUL_PTA_READY_L2 = 0x3,
	ST25R3916_EMUL_PTA_ACTIVE = 0x5,
	ST25R3916_EMUL_PTA_HALT = 0x9,
	ST25R3916_EMUL_PTA_READY_L1_STAR = 0xA,
	ST25R3916_EMUL_PTA_READY_L2_STAR = 0xB,
	ST25R3916_EMUL_PTA_ACTIVE_STAR = 0xD,
};

/** @name Options of st25r3916_emul_reader_send() @{ */
/** The reader appends CRC_A (Digital 2.3 section 6.4). */
#define ST25R3916_EMUL_READER_CRC        BIT(0)
/** The CRC_A arrives damaged. */
#define ST25R3916_EMUL_READER_BAD_CRC    BIT(1)
/** A parity bit arrives wrong. */
#define ST25R3916_EMUL_READER_BAD_PARITY BIT(2)
/** @} */

/** Bytes of a frame the reader model keeps. */
#define ST25R3916_EMUL_READER_FRAME_MAX 64U

/** Frames of the chip the reader model remembers; older ones are overwritten. */
#define ST25R3916_EMUL_READER_LOG_DEPTH 8U

/** One frame the host sent in target mode, as the reader received it. */
struct st25r3916_emul_reader_frame {
	/** Data bits, bit 0 of data[0] first; the CRC_A the chip appended not included. */
	uint8_t data[ST25R3916_EMUL_READER_FRAME_MAX];
	/** Number of data bits (the frame may have been longer; see @c len). */
	size_t bits;
	/** Bytes the chip took from the FIFO. */
	size_t len;
	/** Transmit with CRC: the chip appended CRC_A. */
	bool crc;
};

/**
 * @brief The reader switches its field on or off.
 *
 * @param target The emulator.
 * @param on     The field.
 */
void st25r3916_emul_reader_field(const struct emul *target, bool on);

/**
 * @brief The reader sends a frame.
 *
 * @param target    The emulator.
 * @param data      Bits on air without SoF, EoF, parity and CRC_A, bit 0 first.
 * @param bits      Number of bits at @p data, 1 to 8 x ST25R3916_EMUL_READER_FRAME_MAX.
 * @param flags     ST25R3916_EMUL_READER_ options.
 * @param resp      Where the chip's automatic answer goes, without CRC_A; may be NULL.
 * @param resp_cap  Bytes at @p resp.
 * @param resp_bits Out: bits of that answer, 0 when the chip did not answer by itself
 *                  (a frame for the host gives 0). May be NULL.
 *
 * @retval 0        The chip heard the frame.
 * @retval -EINVAL  Bad arguments.
 * @retval -ENODEV  No field, or the chip does not listen: nobody heard it.
 * @retval -EBUSY   Selected, but the receiver is not armed: the frame is lost.
 * @retval -ENOTSUP An SDD_REQ with another NVB than 20h or 70h (not modelled).
 */
int st25r3916_emul_reader_send(const struct emul *target, const uint8_t *data, size_t bits,
			       uint32_t flags, uint8_t *resp, size_t resp_cap, size_t *resp_bits);

/**
 * @brief The reader runs collision resolution, every cascade level.
 *
 * ALL_REQ with @p wake, else SENS_REQ, then SDD_REQ and SEL_REQ per level
 * (Digital 2.3 sections 6.6 to 6.8).
 *
 * @param target     The emulator.
 * @param wake       ALL_REQ (also wakes a sleeping chip) instead of SENS_REQ.
 * @param sel_res    Out: SEL_RES of the last level; may be NULL.
 * @param nfcid1     Out: the NFCID1, room for 10 bytes; may be NULL.
 * @param nfcid1_len Out: its length; may be NULL.
 *
 * @retval 0    Selected.
 * @retval -EIO A step was not answered as Digital 2.3 expects.
 */
int st25r3916_emul_reader_activate(const struct emul *target, bool wake, uint8_t *sel_res,
				   uint8_t *nfcid1, uint8_t *nfcid1_len);

/**
 * @brief The reader sends an NFC-F frame, in FeliCa passive target mode.
 *
 * @param target   The emulator.
 * @param data     The frame, LEN first, without CRC_F.
 * @param len      Bytes at @p data, 1 to ST25R3916_EMUL_READER_FRAME_MAX.
 * @param flags    ST25R3916_EMUL_READER_CRC (CRC_F appended), _BAD_CRC.
 * @param resp     Where the chip's automatic SENSF_RES goes, LEN first, without CRC_F; may be
 *                 NULL.
 * @param resp_cap Bytes at @p resp.
 * @param resp_len Out: bytes of that answer, 0 when the chip did not answer by itself.
 *
 * @retval 0       The chip heard the frame.
 * @retval -EINVAL Bad arguments.
 * @retval -ENODEV No field, or the chip does not listen on NFC-F.
 * @retval -EBUSY  Selected, but the receiver is not armed: the frame is lost.
 */
int st25r3916_emul_reader_send_f(const struct emul *target, const uint8_t *data, size_t len,
				 uint32_t flags, uint8_t *resp, size_t resp_cap, size_t *resp_len);

/** @return true when the chip answered a SENSF_REQ and frames go to the host. */
bool st25r3916_emul_reader_f_active(const struct emul *target);

/** @return The NFC-A passive target state. */
enum st25r3916_emul_pta st25r3916_emul_pta_state(const struct emul *target);

/** @return true when a frame sent now would reach the host: selected and receiver armed. */
bool st25r3916_emul_reader_rx_ready(const struct emul *target);

/** @return Frames the host sent in target mode since the last reset. */
uint32_t st25r3916_emul_reader_frame_count(const struct emul *target);

/**
 * @brief Frame @p i of those st25r3916_emul_reader_frame_count() counts.
 *
 * @retval 0       Copied.
 * @retval -ENOENT No longer kept, or not sent yet.
 */
int st25r3916_emul_reader_frame_get(const struct emul *target, uint32_t i,
				    struct st25r3916_emul_reader_frame *out);

/** @return Frames the reader sent while the chip's receiver was not armed. */
uint32_t st25r3916_emul_reader_lost(const struct emul *target);

/*
 * Between st25r3916_emul.c and st25r3916_emul_listen.c only.
 *
 * Calls into st25r3916_emul_listen.c, made by st25r3916_emul.c with the
 * emulator's lock held (except st25r3916_emul_lt_reset()).
 */

/** Why a transmit command in a target mode may not run, or NULL. */
const char *st25r3916_emul_lt_mode_check(const uint8_t *regs);

/** The host started a transmission in a target mode. */
void st25r3916_emul_lt_sent(const struct emul *target, const struct st25r3916_emul_rf_frame *rec);

/** That transmission ended (I_txe). */
void st25r3916_emul_lt_tx_end(const struct emul *target);

/** A direct command was carried out. */
void st25r3916_emul_lt_cmd(const struct emul *target, uint8_t cmd);

/** A register of space A is about to be written over the bus with @p val. */
void st25r3916_emul_lt_reg_write(const struct emul *target, unsigned int addr, uint8_t val);

/** Registers of space A changed (a write or Set default). */
void st25r3916_emul_lt_regs_changed(const struct emul *target);

/** The emulator was reset; called without the lock. */
void st25r3916_emul_lt_reset(const struct emul *target);

/* Services of st25r3916_emul.c for st25r3916_emul_listen.c. */

/** Take the emulator's lock. */
k_spinlock_key_t st25r3916_emul_lt_lock(const struct emul *target);

/** Update the IRQ pin and give the lock back. */
void st25r3916_emul_lt_unlock(const struct emul *target, k_spinlock_key_t key);

/** Register space A; lock held. */
uint8_t *st25r3916_emul_lt_regs(const struct emul *target);

/** The passive target memory; lock held. */
const uint8_t *st25r3916_emul_lt_pt_memory(const struct emul *target);

/** A reception: the FIFO emptied, then @p len bytes with @p last_bits in fifo_lb; lock held. */
void st25r3916_emul_lt_rx(const struct emul *target, const uint8_t *bytes, size_t len,
			  uint8_t last_bits);

/** Count a violation; lock held. */
void st25r3916_emul_lt_violation(const struct emul *target, const char *reason);

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_LISTEN_H_ */
