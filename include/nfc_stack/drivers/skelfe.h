/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is drivers/nfc/skelfe/skelfe_reg.h)
 */

/**
 * @file
 * @brief SKELETON: chip layer of "skelfe", an invented NFC front end.
 *
 * The starting point for a register-level front end (doc/porting.md,
 * "Front-end path"). The chip layer moves one frame at a time and knows nothing of
 * the stack; the radio provider subsys/nfc_stack/rf/rf_skelfe.c puts it
 * behind <nfc_stack/rf.h>, and includes this header and no other chip's.
 * A port copies the files of the skeleton, renames skelfe to its chip, and
 * replaces what the comments marked PORT name with its chip's data sheet.
 *
 * Context. Every call but skelfe_wake() is for one thread at a time, the
 * provider's owner thread; the provider's dispatch layer (rf.c) guarantees
 * that. skelfe_wake() may be called from any thread or interrupt.
 *
 * Abort. skelfe_open() takes a function that tells whether an abort is
 * pending. Every wait of skelfe_field() and skelfe_transceive() ends when
 * skelfe_wake() is called or the chip interrupts; it then asks that
 * function, and if an abort is pending it stops the chip's command, clears
 * the receiver and returns -ECANCELED. A wake with no abort pending is
 * spurious: the wait goes on for the time left. The chip layer keeps no
 * abort mark of its own, so an abort that was cleared can never cancel a
 * later call.
 */

#ifndef NFC_STACK_DRIVERS_SKELFE_H_
#define NFC_STACK_DRIVERS_SKELFE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_drivers_skelfe Skeleton front end
 * @ingroup nfc_stack_drivers
 * @brief The skeleton of a register-level chip layer, for a port to start from.
 * @{
 */

/** Longest frame and longest answer, in bytes: the FIFO. */
#define SKELFE_MAX_FRAME 64U

/** Longest frame waiting time, in carrier periods. */
#define SKELFE_FWT_FC_MAX (0xFFFFU * 128U)

/**
 * Bound of every call beyond the frame waiting time, in milliseconds: the
 * longest answer the chip receives (50 ms, skelfe_reg.h) and 10 ms for the
 * bus transfers and the system tick (chosen).
 */
#define SKELFE_TRANSPORT_MS 60U

/**
 * @name Frame options of struct skelfe_frame.
 * @{
 */
/** Append CRC_A. */
#define SKELFE_TX_CRC BIT(0)
/** Check and remove the CRC_A of the answer. */
#define SKELFE_RX_CRC BIT(1)
/** Short frame of 1 to 7 bits. */
#define SKELFE_SHORT  BIT(2)
/** Bit oriented SDD frame of 16 to 48 bits. */
#define SKELFE_SDD    BIT(3)
/** Send only. */
#define SKELFE_NO_RX  BIT(4)
/** @} */

/**
 * @name Damage bits of skelfe_frame.rx_status.
 * @{
 */
/** A parity error. */
#define SKELFE_RX_PARITY  BIT(0)
/** A CRC error. */
#define SKELFE_RX_CRC_ERR BIT(1)
/** A framing error. */
#define SKELFE_RX_FRAMING BIT(2)
/** A collision. */
#define SKELFE_RX_COLL    BIT(3)
/** @} */

/** One frame and its answer. */
struct skelfe_frame {
	/** SKELFE_TX_CRC, SKELFE_RX_CRC, SKELFE_SHORT, SKELFE_SDD, SKELFE_NO_RX. */
	uint8_t flags;
	/** Bits to send, bit 0 of tx[0] first. */
	const uint8_t *tx;
	/** 1 to 7 with SKELFE_SHORT, 16 to 48 with SKELFE_SDD, else whole bytes. */
	size_t tx_bits;
	/** Frame waiting time in carrier periods, 1 to SKELFE_FWT_FC_MAX. */
	uint32_t fwt_fc;
	/** Answer buffer; not read with SKELFE_NO_RX. */
	uint8_t *rx;
	/** Bytes at @c rx. */
	size_t rx_cap;
	/** Out: bits received. */
	size_t rx_bits;
	/** Out: SKELFE_RX_* bits, with -EBADMSG. */
	uint8_t rx_status;
	/** Out: first collided bit, with SKELFE_RX_COLL. */
	uint16_t coll_pos;
};

/**
 * @brief Take the chip: start its oscillator, check its identity.
 *
 * Takes no runtime PM reference: the caller (the radio provider) holds one
 * from before this call to after skelfe_close(). Runs to its end: at most
 * SKELFE_OSC_START_US plus four bus transfers.
 *
 * @param dev     The chip.
 * @param aborted Tells whether an abort is pending; called with @p ctx.
 * @param ctx     Passed to @p aborted.
 *
 * @retval 0       The chip is up, field off, no mode.
 * @retval -ENODEV The chip is not ready.
 * @retval -EIO    The bus failed, or the chip did not start.
 */
int skelfe_open(const struct device *dev, bool (*aborted)(const void *ctx), const void *ctx);

/**
 * @brief Give the chip back: field off, oscillator off.
 *
 * Runs to its end: four bus transfers.
 *
 * @param dev      The chip.
 *
 * @retval 0    Done.
 * @retval -EIO The bus failed; the chip is given back all the same.
 */
int skelfe_close(const struct device *dev);

/**
 * @brief Reset the chip's state: field off, no mode, receiver cleared.
 *
 * Runs to its end: two bus transfers.
 *
 * @param dev      The chip.
 *
 * @retval 0    Done.
 * @retval -EIO The bus failed.
 */
int skelfe_reset(const struct device *dev);

/**
 * @brief Poll NFC-A at 106 kbit/s. The field is left as it is.
 *
 * @param dev      The chip.
 *
 * @retval 0    Done.
 * @retval -EIO The bus failed.
 */
int skelfe_mode_poll_a(const struct device *dev);

/**
 * @brief Switch the field on, after collision avoidance, or off.
 *
 * On blocks for at most SKELFE_FIELD_ON_MS plus the system tick; off does
 * not block.
 *
 * @param dev      The chip.
 * @param on       true for the field on, false for off.
 *
 * @retval 0          The field is as asked.
 * @retval -EAGAIN    On: another field is present; the field stays off.
 * @retval -ECANCELED On: aborted; the field stays off.
 * @retval -EIO       The bus failed or the chip did not answer.
 */
int skelfe_field(const struct device *dev, bool on);

/**
 * @brief Send one frame and receive its answer.
 *
 * The field must be on and the mode set. Blocks for at most the frame
 * waiting time plus SKELFE_TRANSPORT_MS. The receiver is cleared before the
 * frame is sent and on every error return.
 *
 * @param dev      The chip.
 * @param frame    The frame to send; its answer is written back into it.
 *
 * @retval 0          Sent; the answer, unless SKELFE_NO_RX, is at @c rx.
 * @retval -ETIMEDOUT No answer started within the frame waiting time.
 * @retval -EBADMSG   The answer was damaged; @c rx_status says how.
 * @retval -EMSGSIZE  The answer did not fit @c rx_cap or the FIFO.
 * @retval -ECANCELED Aborted.
 * @retval -EIO       The bus failed or the chip did not answer in time.
 */
int skelfe_transceive(const struct device *dev, struct skelfe_frame *frame);

/**
 * @brief Wake a blocked call so that it asks whether an abort is pending.
 *
 * Any thread or interrupt; no bus access; does not block.
 *
 * @param dev      The chip.
 */
void skelfe_wake(const struct device *dev);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_SKELFE_H_ */
