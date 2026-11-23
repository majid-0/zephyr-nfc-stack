/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.4 (MAXLEN), 8.13.7 (frame timing
 *          controller), 8.13.8 (collision resolution), 8.13.14.57 (FRAMEDELAYMAX), 8.13.14.72 and
 *          8.13.14.73 (SENSRES, SELRES);
 *          NFC Forum Digital Protocol 2.3, sections 6.6.3 (SENS_RES), 6.7.2 (NFCID1),
 *          6.8.2 (SEL_RES), 6.9 (SLP_REQ), 1.11 (RF carrier 13.56 MHz)
 */

/**
 * @file
 * @brief Chip layer of the NFCT peripheral of the nRF54 series: an NFC-A
 *        listener at 106 kbit/s.
 *
 * The peripheral answers collision resolution itself from the identity given
 * to nfct_listen_start() (datasheet section 8.13.8); from the moment the
 * reader has selected it, every frame is the caller's. One thread owns the
 * device from nfct_open() to nfct_close() and makes every call but
 * nfct_wake(). Ownership may pass to another thread between two calls, never
 * during one: the radio interface lets another thread stop or release an
 * idle radio (rf.h); the driver records no thread. The interrupt handler
 * clears and records the events that fired, notes the time of the end of a
 * received frame and wakes that thread. It also makes the register writes
 * that cannot wait for the thread, because the reader's next frame may start
 * 86 us after the one before (section 8.13.6): at SELECTED it arms the
 * receiver for the reader's first command, and at the start of an answer it
 * sets the receive length back for the frame after it. Every other register
 * access for frames happens in the owner thread.
 *
 * The driver keeps one frame buffer of its own in RAM, which the peripheral's
 * EasyDMA reads and writes (section 8.13.4): the receiver has to be armed
 * before a frame arrives, when no call lends a buffer, and the peripheral
 * writes the two CRC_A bytes of a frame there too.
 *
 * Power: the peripheral is disabled, its lowest-power state, whenever it does
 * not listen. While it listens without a field it waits in its sense mode
 * with the crystal oscillator off; the oscillator runs from a field detected
 * to that field lost (section 8.13.1).
 */

#ifndef NFC_STACK_DRIVERS_NFCT_H_
#define NFC_STACK_DRIVERS_NFCT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Largest frame, in bytes, either way, without its CRC_A: MAXLEN takes at
 * most 257 bytes, and a received frame brings its two CRC bytes into them
 * (datasheet sections 8.13.4, 8.13.14.60).
 */
#define NFCT_MAX_FRAME 255U

/**
 * FRAMEDELAYMAX the driver programs while the listener is selected, in carrier
 * periods: the largest value of the 20-bit register (section 8.13.14.57), so
 * that software has the most time to answer (chosen).
 */
#define NFCT_FRAME_DELAY_MAX_FC 0xFFFFFU

/**
 * FRAMEDELAYMAX the driver programs while the listener is not selected, in
 * carrier periods: the register's reset value (section 8.13.14.57). The
 * peripheral answers collision resolution itself at FRAMEDELAYMIN, and with
 * this value the frame delay timer of a command it does not answer, such as a
 * SLP_REQ, ends in the FRAMEDELAYTIMEOUT that section 8.13.8 describes before
 * the reader's next command.
 */
#define NFCT_FRAME_DELAY_COLRES_FC 0x1000U

/**
 * Latest entry of nfct_send() after the end of the received frame, in
 * microseconds: FRAMEDELAYMAX at fc = 13.56 MHz (Digital 2.3 section 1.11,
 * Technology: the RF carrier), rounded down. The peripheral's frame delay
 * timer is the judge: the answer goes out when STARTTX comes before the timer
 * reaches FRAMEDELAYMAX (section 8.13.7). nfct_send() triggers it after
 * copying the answer and five register writes, so an entry in the last
 * microseconds before this limit can still end in @c -ETIMEDOUT.
 */
#define NFCT_REPLY_US ((uint32_t)(((uint64_t)NFCT_FRAME_DELAY_MAX_FC * 100U) / 1356U))

/**
 * Longest time, in milliseconds, between an event on air and nfct_wait()
 * returning it. It covers the start of the crystal oscillator, which the
 * driver waits for when a field is detected, and the wake-up of the owner
 * thread (chosen; to be measured on a board).
 */
#define NFCT_TRANSPORT_MS 15U

/** NFC-A identity, as the peripheral's registers present it. */
struct nfct_id {
	/**
	 * SENS_RES, byte 1 first, as on air (Digital 2.3 section 6.6.3). The
	 * peripheral presents b5-b1 (bit frame SDD, one of 00000b, 00001b,
	 * 00010b, 00100b, 01000b, 10000b) and b8-b7 (NFCID1 size, not 11b) of
	 * byte 1 and b4-b1 (platform configuration) of byte 2; every other bit
	 * must be 0 (SENSRES, section 8.13.14.72).
	 */
	uint8_t sens_res[2];
	/**
	 * SEL_RES of the last cascade level (Digital 2.3 section 6.8.2). The
	 * peripheral presents b7-b6 (protocol); every other bit must be 0, the
	 * cascade bit included, which it sets itself (SELRES, section
	 * 8.13.14.73).
	 */
	uint8_t sel_res;
	/** 4, 7 or 10, matching the size bits of @c sens_res. */
	uint8_t nfcid1_len;
	/** NFCID1, nfcid10 first (Digital 2.3 section 6.7.2). */
	uint8_t nfcid1[10];
};

/** What nfct_wait() reports. */
enum nfct_evt_type {
	/** A field was detected. */
	NFCT_EVT_FIELD_ON,
	/** The field was lost while the reader had not selected the listener. */
	NFCT_EVT_FIELD_OFF,
	/** The reader selected the listener; frames are the caller's from now on. */
	NFCT_EVT_SELECTED,
	/** A frame arrived and waits for nfct_send() or nfct_skip(). */
	NFCT_EVT_FRAME,
	/**
	 * The reader sent SLP_REQ (Digital 2.3 section 6.9) after selection;
	 * the listener is in its sleep state. The frame is not delivered.
	 */
	NFCT_EVT_SLEEP,
	/**
	 * The field was lost after selection. An NFCT_EVT_FIELD_OFF follows
	 * at the next nfct_wait().
	 */
	NFCT_EVT_DESELECTED,
};

/** One event of nfct_wait(). */
struct nfct_evt {
	/** What happened. */
	enum nfct_evt_type type;
	/** NFCT_EVT_FRAME only: bits at the caller's buffer, CRC_A removed. */
	size_t rx_bits;
};

/** @name Options of nfct_send() @{ */
/** The peripheral appends CRC_A. */
#define NFCT_SEND_CRC        BIT(0)
/** After the answer the listener goes to its sleep state. */
#define NFCT_SEND_THEN_SLEEP BIT(1)
/** After the answer the listener goes to its idle state. */
#define NFCT_SEND_THEN_IDLE  BIT(2)
/** @} */

/** Where the listener goes after a frame left unanswered. */
enum nfct_next {
	/** Stays selected and receives the next frame. */
	NFCT_NEXT_KEEP,
	/** Idle state: the reader must select it again. */
	NFCT_NEXT_IDLE,
	/** Sleep state: the reader must wake it and select it again. */
	NFCT_NEXT_SLEEP,
};

/**
 * @brief Tells whether the owner asked a blocked call to give up.
 *
 * Called by the driver from the owner thread after every wake-up.
 *
 * @param ctx The context given to nfct_open().
 *
 * @return true to make the blocked call return @c -ECANCELED.
 */
typedef bool (*nfct_cancel_fn)(const void *ctx);

/**
 * @brief Take the peripheral for the calling thread.
 *
 * Thread only; blocks for at most 1 ms. Disables the peripheral and checks
 * that it reached its disabled state. With runtime device PM it takes a
 * reference on the device.
 *
 * @param dev    The NFCT device.
 * @param cancel Asked after every wake-up of a blocking call; may be NULL.
 * @param ctx    Passed to @p cancel.
 *
 * @retval 0        Open; the caller is the owner.
 * @retval -EINVAL  @p dev is NULL.
 * @retval -EALREADY Open already.
 * @retval -ENODEV  The device or the clock controller of its crystal
 *                  oscillator is not ready.
 * @retval -EIO     The peripheral did not reach its disabled state; not open.
 */
int nfct_open(const struct device *dev, nfct_cancel_fn cancel, const void *ctx);

/**
 * @brief Give the peripheral back: listener stopped, peripheral disabled.
 *
 * Owner thread; blocks for at most 1 ms. Closed on every return but
 * @c -EALREADY.
 *
 * @param dev The NFCT device.
 *
 * @retval 0         Closed.
 * @retval -EALREADY Not open.
 * @retval -EIO      The peripheral did not reach its disabled state.
 */
int nfct_close(const struct device *dev);

/**
 * @brief Stop listening and disable the peripheral; stays open.
 *
 * Owner thread; blocks for at most 1 ms. Every event not yet reported is
 * dropped. Not listening on every return.
 *
 * @param dev The NFCT device.
 *
 * @retval 0      Done.
 * @retval -EBUSY Not open.
 * @retval -EIO   The peripheral did not reach its disabled state.
 */
int nfct_reset(const struct device *dev);

/**
 * @brief Whether the registers can present @p id.
 *
 * Any context; touches nothing.
 *
 * @param id The identity.
 *
 * @retval 0        It can.
 * @retval -EINVAL  @p id is NULL, @c nfcid1_len is not 4, 7 or 10 or does not
 *                  match the size bits, or the bit frame SDD value is not one
 *                  the register takes.
 * @retval -ENOTSUP A bit the registers cannot present is set (struct nfct_id).
 */
int nfct_check_id(const struct nfct_id *id);

/**
 * @brief Start listening with @p id.
 *
 * Owner thread; blocks for at most 1 ms plus the start of the crystal
 * oscillator (@ref NFCT_TRANSPORT_MS). Programs the identity, the frame
 * timing (window on the bit grid between FRAMEDELAYMIN and
 * @ref NFCT_FRAME_DELAY_COLRES_FC until selected, @ref NFCT_FRAME_DELAY_MAX_FC
 * while selected) and activates the peripheral, so that a
 * field already present is seen (section 8.13.2: the sense mode reports no
 * field that is present when it starts); without a field the peripheral goes
 * on to its sense mode.
 *
 * @param dev The NFCT device.
 * @param id  The identity; read during the call only.
 *
 * @retval 0         Listening.
 * @retval -EBUSY    Not open.
 * @retval -EALREADY Listening already.
 * @retval -EINVAL   As nfct_check_id().
 * @retval -ENOTSUP  As nfct_check_id().
 * @retval -EIO      The peripheral did not reach its disabled state first,
 *                   or the oscillator did not start; not listening.
 */
int nfct_listen_start(const struct device *dev, const struct nfct_id *id);

/**
 * @brief Stop listening; the peripheral is disabled.
 *
 * Owner thread; blocks for at most 1 ms. Not listening on every return but
 * @c -EBUSY.
 *
 * @param dev The NFCT device.
 *
 * @retval 0         Stopped.
 * @retval -EBUSY    Not open.
 * @retval -EALREADY Not listening.
 * @retval -EIO      The peripheral did not reach its disabled state.
 */
int nfct_listen_stop(const struct device *dev);

/**
 * @brief Wait for one event.
 *
 * Owner thread; blocks for up to @p timeout plus @ref NFCT_TRANSPORT_MS. A
 * damaged frame (CRC_A or parity error) is dropped, the receiver armed again
 * and the wait goes on. A frame of fewer than 8 bits has no CRC_A and is
 * delivered as received.
 *
 * @param dev     The NFCT device.
 * @param evt     Out: the event.
 * @param rx      Buffer for a received frame, without its CRC_A.
 * @param rx_cap  Bytes at @p rx, at least 1.
 * @param timeout How long to wait; K_NO_WAIT and K_FOREVER are allowed.
 *
 * @retval 0           @p evt holds one event.
 * @retval -EINVAL     A NULL pointer or @p rx_cap 0.
 * @retval -EBUSY      Not open or not listening, or a frame still waits
 *                     for nfct_send() or nfct_skip().
 * @retval -EAGAIN     Nothing within @p timeout.
 * @retval -EMSGSIZE   A frame did not fit @p rx_cap or the driver's buffer;
 *                     it is dropped and the receiver armed again.
 * @retval -ECANCELED  The cancel function said so after a wake-up.
 * @retval -EIO        The crystal oscillator did not start for a field.
 */
int nfct_wait(const struct device *dev, struct nfct_evt *evt, uint8_t *rx, size_t rx_cap,
	      k_timeout_t timeout);

/**
 * @brief Answer the frame of the last NFCT_EVT_FRAME.
 *
 * Owner thread; blocks until the frame is sent, at most FRAMEDELAYMIN, its
 * air time and @ref NFCT_TRANSPORT_MS. The peripheral starts it on the bit
 * grid of NFC-A between FRAMEDELAYMIN and FRAMEDELAYMAX (section 8.13.7).
 * Whole bytes get parity bits; a frame of 1 to 7 bits (a 4-bit ACK or NACK)
 * gets none (section 8.13.5) and no CRC_A. The receiver is armed again
 * when the frame ends.
 *
 * @param dev     The NFCT device.
 * @param tx      The frame; copied to the driver's buffer.
 * @param tx_bits Its length in bits: a multiple of 8 from 8 to
 *                8 x @ref NFCT_MAX_FRAME, or 1 to 7.
 * @param flags   NFCT_SEND_* options; @ref NFCT_SEND_CRC only with whole
 *                bytes, at most one of the other two.
 *
 * @retval 0           Sent.
 * @retval -EINVAL     A NULL @p tx, a length or a combination of options not
 *                     allowed above.
 * @retval -EBUSY      Not open, not listening, or no frame waits.
 * @retval -ETIMEDOUT  @ref NFCT_REPLY_US had passed since the end of the
 *                     frame, the peripheral reported its frame delay timeout,
 *                     or the field went away: nothing was sent, the frame no
 *                     longer waits and the receiver is armed again.
 * @retval -ECANCELED  The cancel function said so; a transmission under way
 *                     is stopped.
 * @retval -EIO        The peripheral did not start or end the frame in time.
 */
int nfct_send(const struct device *dev, const uint8_t *tx, size_t tx_bits, uint32_t flags);

/**
 * @brief Leave the frame of the last NFCT_EVT_FRAME unanswered.
 *
 * Owner thread; does not block.
 *
 * @param dev  The NFCT device.
 * @param next Where the listener goes.
 *
 * @retval 0       Done.
 * @retval -EINVAL @p next is unknown.
 * @retval -EBUSY  Not open, not listening, or no frame waits.
 */
int nfct_skip(const struct device *dev, enum nfct_next next);

/**
 * @brief Wake a blocked call of the owner thread.
 *
 * Any thread or interrupt, at any time, also before nfct_open(); does not
 * block and touches no register. The woken call asks the cancel function of
 * nfct_open() and, if it says no, goes on waiting.
 *
 * @param dev The NFCT device.
 */
void nfct_wake(const struct device *dev);

/**
 * @brief Print the peripheral's state for the bench.
 *
 * At info level: NFCTAGSTATE, SLEEPSTATE, FIELDPRESENT, ERRORSTATUS,
 * FRAMESTATUS, INTEN, SHORTS, AUTOCOLRESCONFIG, SENSRES, SELRES, the frame
 * delay registers, PADCONFIG (NFC pads as antenna or as GPIO), MODULATIONCTRL
 * and MODULATIONPSEL, and the driver's own state flags. No identity or frame
 * bytes. Owner thread; reads registers only.
 *
 * @param dev The NFCT device.
 */
void nfct_dump(const struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_NFCT_H_ */
