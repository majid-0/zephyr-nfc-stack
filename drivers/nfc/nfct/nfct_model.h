/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.2, 8.13.4 to 8.13.8 (NFCT);
 *          NFC Forum Digital Protocol 2.3, sections 6.3 and 6.4 (frames, CRC_A), 6.6 to 6.9
 *          (SENS_REQ, ALL_REQ, SDD_REQ, SEL_REQ, SLP_REQ), 6.10.1 (Table 22)
 */

/**
 * @file
 * @brief Test back door of the NFCT peripheral model.
 *
 * The model (nfct_model.c) stands behind nfct_hw.h where a board has no NFCT.
 * It keeps the registers, the states of section 8.13.2 (disabled, sense,
 * and, activated, the IDLE, READY_A, ACTIVE_A, SLEEP_A and READY_A* states of
 * collision resolution), answers collision resolution from the identity
 * registers (section 8.13.8), moves frames through PACKETPTR and MAXLEN with
 * their bit counts, parity and CRC_A status (sections 8.13.4 to 8.13.6),
 * counts the frame delay timer in carrier periods that a test hands it
 * (section 8.13.7), and raises events, pending the peripheral's interrupt
 * line in the NVIC when its interrupt is enabled.
 *
 * Air side. Between the reader and the model every frame is the bit
 * stream between SoF and EoF, as on air: for a Standard Frame each byte's 8
 * data bits, least significant first, then its odd parity bit (Digital 2.3
 * section 6.3.3), CRC_A bytes included. The frame assembler and disassembler
 * of the model go from and to that stream as TXD.FRAMECONFIG and
 * RXD.FRAMECONFIG say (sections 8.13.5, 8.13.6): with parity off the stream
 * is the data, 9 bits per byte when the driver packs a parity bit with each.
 * A test checks the exact stream in struct nfct_model_frame and sends one
 * with nfct_model_reader_send_air().
 *
 * The calls below play the reader and look inside. Each takes the model's
 * lock; any thread may call them, and nfct_model_field() also an interrupt.
 *
 * Where the datasheet leaves the behaviour open the model makes a choice and
 * says so at the place; each such choice is a question for the bench.
 *
 * A "violation" is something the driver did that the datasheet forbids or
 * calls unpredictable; the model counts them and keeps the last reason.
 */

#ifndef NFC_STACK_DRIVERS_NFC_NFCT_MODEL_H_
#define NFC_STACK_DRIVERS_NFC_NFCT_MODEL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nfct_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Where the model is. */
enum nfct_model_state {
	/** Disabled (TASKS_DISABLE or reset). */
	NFCT_MODEL_DISABLED,
	/** Sense mode: waits for a field. */
	NFCT_MODEL_SENSE,
	/**
	 * IDLERU (Figure 69), NFCTAGSTATE RampUp: activated with no field. Left only when a
	 * field comes, to IDLE; TASKS_DISABLE, TASKS_SENSE and TASKS_GOIDLE do nothing here
	 * (doc/status.md, "NFCT without a field": the bench). Not activated for the reader.
	 */
	NFCT_MODEL_RAMPUP,
	/** Activated, IDLE. */
	NFCT_MODEL_IDLE,
	/** Activated, READY_A: collision resolution under way. */
	NFCT_MODEL_READY,
	/** Activated, ACTIVE_A: selected. */
	NFCT_MODEL_ACTIVE,
	/** Activated, SLEEP_A. */
	NFCT_MODEL_SLEEP,
	/** Activated, READY_A*: woken from SLEEP_A by ALL_REQ. */
	NFCT_MODEL_READY_SLEEP,
};

/** @name Options of nfct_model_reader_send() @{ */
/** The reader appends CRC_A (Digital 2.3 section 6.4). */
#define NFCT_MODEL_CRC        BIT(0)
/** The CRC_A arrives damaged. */
#define NFCT_MODEL_BAD_CRC    BIT(1)
/** A parity bit arrives wrong. */
#define NFCT_MODEL_BAD_PARITY BIT(2)
/** @} */

/** Faults the next matching action of the driver meets once. */
enum nfct_model_fault {
	/** The next TASKS_DISABLE leaves NFCTAGSTATE at RampUp until the one after. */
	NFCT_MODEL_FAULT_STUCK_DISABLE,
	/** The next nfct_hw_clock_ready() says no. */
	NFCT_MODEL_FAULT_CLOCK_NOT_READY,
	/** The next nfct_hw_clock_on() fails. */
	NFCT_MODEL_FAULT_CLOCK_FAIL,
	/** The next TASKS_STARTTX is ignored: no STARTED, nothing sent. */
	NFCT_MODEL_FAULT_NO_STARTED,
	/** The next transmission starts (STARTED) but never ends. */
	NFCT_MODEL_FAULT_NO_TXEND,
	NFCT_MODEL_FAULT_COUNT,
};

/** Largest frame the model keeps, in bytes: MAXLEN (section 8.13.14.60). */
#define NFCT_MODEL_FRAME_MAX NFCT_MAXLEN_MAX

/** Bytes of the longest bit stream on air: MAXLEN bytes and CRC_A, 9 bits each. */
#define NFCT_MODEL_AIR_MAX DIV_ROUND_UP((NFCT_MODEL_FRAME_MAX + 2U) * 9U, 8U)

/** Frames the model remembers; older ones are overwritten. */
#define NFCT_MODEL_LOG_LEN 8U

/** One frame the listener sent with TASKS_STARTTX, as the reader received it. */
struct nfct_model_frame {
	/** Data bits read from RAM, without CRC_A, bit 0 of byte 0 first on air. */
	uint8_t data[NFCT_MODEL_FRAME_MAX];
	/** Number of data bits. */
	size_t bits;
	/** CRC_A appended (CRCMODETX). */
	bool crc;
	/** Parity bits added (PARITY), after whole bytes only. */
	bool parity;
	/** SoF added. */
	bool sof;
	/**
	 * The bits on air between SoF and EoF, bit i of the stream at bit
	 * (i % 8) of air[i / 8]: data, parity bits and CRC_A as assembled.
	 */
	uint8_t air[NFCT_MODEL_AIR_MAX];
	/** Number of bits at @c air. */
	size_t air_bits;
	/** Carrier periods from the end of the frame received to the start of this one. */
	uint32_t start_fc;
};

/** Back to the power-up state: registers at their reset values, no field, logs and faults cleared.
 */
void nfct_model_reset(void);

/**
 * @brief The reader switches its field on or off.
 *
 * @param on The field.
 */
void nfct_model_field(bool on);

/**
 * @brief The reader sends a frame.
 *
 * @param data      Bits on air without SoF, EoF, parity and CRC_A.
 * @param bits      Number of bits at @p data.
 * @param flags     NFCT_MODEL_* options.
 * @param resp      Where the answer of collision resolution goes, if any.
 * @param resp_cap  Bytes at @p resp.
 * @param resp_bits Out: bits of that answer, 0 when collision resolution did
 *                  not answer (a frame for the driver gives 0).
 *
 * @retval 0       The listener received the frame.
 * @retval -ENODEV No field, or the peripheral is not activated: nobody heard it.
 */
int nfct_model_reader_send(const uint8_t *data, size_t bits, uint32_t flags, uint8_t *resp,
			   size_t resp_cap, size_t *resp_bits);

/**
 * @brief The reader sends an exact bit stream after selection.
 *
 * The bits between SoF and EoF, as struct nfct_model_frame lays out @c air:
 * whatever parity bits and CRC the reader chose. The frame disassembler
 * takes it as RXD.FRAMECONFIG says. Model choice: only a selected listener
 * (ACTIVE_A) takes such a stream; in any other state it is lost (counted by
 * nfct_model_frames_lost()). With collision resolution on, a stream that is
 * not a Standard Frame with valid parity, or whose last two bytes are not
 * its CRC_A, counts as damaged (section 8.13.8).
 *
 * @param air      The stream.
 * @param air_bits Its bits, 1 to 8 x @ref NFCT_MODEL_AIR_MAX.
 *
 * @retval 0       Sent.
 * @retval -ENODEV No field, or the peripheral is not activated.
 * @retval -EINVAL @p air_bits out of range.
 */
int nfct_model_reader_send_air(const uint8_t *air, size_t air_bits);

/**
 * @brief The reader runs collision resolution with ALL_REQ, every cascade level.
 *
 * @retval 0    The listener is selected; SEL_RES of the last level in @p sel_res.
 * @retval -EIO A step was not answered as Digital 2.3 sections 6.6 to 6.8 expect.
 */
int nfct_model_reader_activate(uint8_t *sel_res);

/**
 * @brief Let @p fc carrier periods pass on the frame delay timer.
 *
 * @param fc Carrier periods.
 */
void nfct_model_advance_fc(uint32_t fc);

/** @return The state. */
enum nfct_model_state nfct_model_state(void);

/** @return true when a frame now would reach the driver: selected, receiver armed. */
bool nfct_model_rx_ready(void);

/** @return true while the crystal oscillator is requested. */
bool nfct_model_clock_on(void);

/** @return Frames sent with TASKS_STARTTX since the reset. */
size_t nfct_model_sent_count(void);

/**
 * @brief Frame @p i of those counted by nfct_model_sent_count().
 *
 * @param i   Its index.
 * @param out Where it goes.
 *
 * @return false if it is no longer kept.
 */
bool nfct_model_sent(size_t i, struct nfct_model_frame *out);

/** @return Frames the reader sent that the driver never got: receiver not armed. */
unsigned int nfct_model_frames_lost(void);

/**
 * @brief Call @p hook whenever a transmission raises STARTED.
 *
 * It runs with the model's lock held, before the peripheral's interrupt
 * handler, and may only give a semaphore or set a flag. NULL removes it.
 * nfct_model_reset() removes it.
 *
 * @param hook The function, or NULL.
 */
void nfct_model_tx_started_hook(void (*hook)(void));

/**
 * @brief Call @p hook after every write of SHORTS, with the value written.
 *
 * It runs in the writer's context (the driver's thread or its interrupt
 * handler), after the write and without the model's lock, so it may change
 * the field with nfct_model_field(). NULL removes it. nfct_model_reset()
 * removes it.
 *
 * @param hook The function, or NULL.
 */
void nfct_model_shorts_hook(void (*hook)(uint32_t val));

/**
 * @brief Test option: ignore a TASKS_ACTIVATE that comes less than @p us after the field came on.
 *
 * An ignored one changes nothing and is counted by
 * nfct_model_activations_ignored(). 0 (the reset value) ignores none.
 * The behaviour stands for the activation delay of
 * CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US, a bench candidate.
 *
 * @param us Microseconds.
 */
void nfct_model_activate_delay(uint32_t us);

/** @return TASKS_ACTIVATE triggers ignored under nfct_model_activate_delay(). */
unsigned int nfct_model_activations_ignored(void);

/** Arm @p fault for once. */
void nfct_model_fault(enum nfct_model_fault fault);

/** @return Violations since the reset. */
unsigned int nfct_model_violations(void);

/** @return The reason of the last violation, or "". */
const char *nfct_model_violation_reason(void);

/** @return Register accesses of the driver since the reset. */
unsigned int nfct_model_accesses(void);

/**
 * @brief The stored value of a register, without side effects.
 *
 * @param off Offset, as in nfct_hw.h.
 *
 * @return Its value.
 */
uint32_t nfct_model_reg(uint32_t off);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_NFC_NFCT_MODEL_H_ */
