/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief One command to a tag and its answer.
 *
 * The same structure is used by the public reader/writer call, by the tag
 * library and by the chip backends.
 */

#ifndef NFC_STACK_XFER_H_
#define NFC_STACK_XFER_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_xfer Exchange structure
 * @ingroup nfc_stack
 * @brief One command to a tag and its answer, and the function type that carries it.
 * @{
 */

/** No answer is expected. The call returns once the command has been sent. */
#define NFCS_XFER_NO_RX BIT(0)

/** Every defined NFCS_XFER_* flag. */
#define NFCS_XFER_FLAGS_MASK (NFCS_XFER_NO_RX)

/**
 * @brief One exchange with the active target.
 *
 * What a command is depends on the protocol of the active target. For
 * frame-level protocols @c tx is one command without its checksum and @c rx
 * is one answer without its checksum. For a transport protocol @c tx is one
 * whole command message and @c rx is one whole response message. Checksums,
 * chaining and waiting-time handling happen below this structure. An NFC-F
 * exchange is without the LEN byte: @c tx is the command from its command code
 * on, and @c rx is the answer from its response code on (Digital 2.3 section
 * 8.4, Req 8.4.1.2); the backend adds and removes the LEN byte.
 *
 * All pointers are owned by the caller and borrowed for the duration of the
 * call. The fields marked "out" are written before the call returns 0 and are
 * undefined otherwise.
 *
 * A failed exchange over a transport protocol can leave the target out of
 * step. So after an exchange with an ISO-DEP target has returned
 * @c -ETIMEDOUT, @c -EBADMSG or @c -EPROTO, release the target: until it has
 * been released and found again, every further exchange with it returns
 * @c -EPROTO and sends nothing. An answer that did not fit @c rx_cap
 * (@c -EMSGSIZE) leaves the target usable.
 */
struct nfcs_xfer {
	/** Command bytes. Must not be NULL. */
	const uint8_t *tx;
	/** Number of command bytes, at least 1. Whole bytes only. */
	size_t tx_len;
	/** Answer buffer. May be NULL only with @ref NFCS_XFER_NO_RX. */
	uint8_t *rx;
	/** Bytes available at @c rx. */
	size_t rx_cap;
	/** Out: bytes received, counting a partial last byte. */
	size_t rx_len;
	/**
	 * Out: 0 when the last received byte is whole, otherwise the number
	 * of valid bits in it (1 to 7). An answer shorter than one byte is
	 * reported as @c rx_len 1 with this field set.
	 */
	uint8_t rx_last_bits;
	/** NFCS_XFER_* flags. */
	uint32_t flags;
	/**
	 * How long to wait for the answer. The call lasts longer than this by
	 * the time the command and the answer are on air, by any error recovery
	 * the protocol asks of the backend (below), and by the backend's own
	 * overhead, which the backend's documentation bounds.
	 *
	 * For a frame-level protocol, one command and one answer: the value is
	 * the wait for each answer. When the protocol has the backend send the
	 * command again, or activate the target again after an error, the call
	 * lasts several such waits; the backend's documentation says when, and
	 * bounds the whole call. A value shorter than the time the protocol gives
	 * the target to answer cuts the wait short, so a slow but correct target
	 * may then time out. Such a timeout is the caller's, not an error of the
	 * target: the backend neither sends the command again nor recovers the
	 * target after it, and the target may still answer, or carry out the
	 * command, late. Release the target then, or wait out the protocol's
	 * time before the next command. A value longer than the time the
	 * protocol gives the target to answer a command does not lengthen the
	 * wait for that command: the backend stops waiting once that time has
	 * passed.
	 *
	 * For a transport protocol the answer is the whole response message, and
	 * the value is a budget for all its blocks and every waiting-time
	 * extension, checked between blocks: once it has run out no further
	 * block is sent and the call returns @c -ETIMEDOUT, except a block the
	 * protocol obliges the backend to send (for ISO-DEP, the answer to the
	 * first waiting-time extension request after each block of the reader).
	 * A wait for a block already begun lasts as long as the protocol
	 * requires, so a target that answers within it is not missed, and the
	 * call can overrun the value by that wait, the wait after such an
	 * obliged block, and the frame times, which the backend's documentation
	 * bounds. A value that runs out inside a message ends the session as any
	 * other @c -ETIMEDOUT does (above).
	 *
	 * K_NO_WAIT and K_FOREVER are not accepted.
	 */
	k_timeout_t timeout;
};

/**
 * @brief A function that performs one exchange.
 *
 * The tag library reaches a tag only through a function of this type, so the
 * same library code runs over the stack, over a chip backend, or over a
 * scripted exchange in a test.
 *
 * Run context. Thread only, never an interrupt, and the function blocks for
 * one exchange: it is the pump thread when it runs over the stack
 * (nfcs_rw_exchange()), and the bound of the time is the one @c timeout of
 * struct nfcs_xfer and the backend's documentation give.
 *
 * @param ctx  Context supplied together with the function.
 * @param xfer The exchange.
 *
 * @retval 0           The answer is in @c xfer.
 * @retval -EINVAL     An argument is wrong.
 * @retval -ENOTCONN   There is no active target, or the backend lost it
 *                     during the call.
 * @retval -ETIMEDOUT  The target did not answer in time.
 * @retval -EBADMSG    The answer was damaged on air.
 * @retval -EPROTO     The answer breaks the protocol, or, over a transport
 *                     protocol, an earlier exchange failed and the target
 *                     has not been released since (struct nfcs_xfer).
 * @retval -EMSGSIZE   The command is too long for the target, or the answer
 *                     does not fit @c rx_cap.
 * @retval -EPERM      Over the stack: another thread is inside the stack, so
 *                     the exchange was not sent.
 * @retval -ECANCELED  The stack was being stopped, or had been stopped, when
 *                     the exchange was due, or was stopped during it.
 * @retval -EIO        The chip did not behave.
 */
typedef int (*nfcs_exchange_fn)(void *ctx, struct nfcs_xfer *xfer);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_XFER_H_ */
