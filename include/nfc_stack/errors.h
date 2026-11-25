/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (2006-07-24), Text RTD 1.0 and URI RTD 1.0
 *          (2006-07-24), Type 2 Tag Operation 1.1 and Type 4 Tag Operation 3.0, only as
 *          the notes on the codes below state them
 */

/**
 * @file
 * @brief The error codes of the stack, and the fault record behind @c -EIO.
 *
 * Every function of the stack returns 0 or a negative errno. Each code below
 * has one meaning in every layer: no layer invents a code or uses one for
 * another condition. The function that returns a code says in its own
 * documentation when it does.
 *
 * Each entry reads: the code, what it means, what the caller does.
 *
 * - @c -EINVAL: an argument is wrong. Fix the call.
 * - @c -ENOTSUP: this build, backend, radio or tag does not do that. Change
 *   the build, or skip the tag.
 * - @c -EMSGSIZE: a command, an answer or a message does not fit a buffer.
 *   Give a larger buffer.
 * - @c -EALREADY: the stack is already in the state the call asks for (start
 *   when started, FAULT included; stop when stopped or being stopped). Do
 *   nothing.
 * - @c -EBUSY: the state does not allow the call, or the radio is held;
 *   nothing was done. Call in the right state.
 * - @c -EPERM: the calling context may not make this call: not the pump
 *   thread, an interrupt, or a stop from inside a handler or from inside the
 *   backend. Call from the right context.
 * - @c -ENOTCONN: the session the call addresses does not exist: no active
 *   target, the target is lost, the reader is gone. Wait for the next event.
 * - @c -EAGAIN: a wait ended with nothing to report; state unchanged. Wait
 *   again.
 * - @c -ETIMEDOUT: the target did not answer in time. Retry, or release the
 *   target.
 * - @c -EBADMSG: the answer was damaged on air. Retry.
 * - @c -EPROTO: the answer breaks the protocol, or the tag refused the
 *   command. Release the target.
 * - @c -ENOENT: the tag holds no NDEF data. Format the tag, or skip it.
 * - @c -ENOSPC: the message does not fit the tag. Shorten the message.
 * - @c -EACCES: the tag does not grant the access. Skip the tag.
 * - @c -ECANCELED: nfcs_stop() ended the call. Leave the pump loop.
 * - @c -EIO: the chip misbehaved and the stack is in FAULT, or a clean-up
 *   step of a stop failed. Call nfcs_stop(), then nfcs_start().
 * - @c -ENODEV: the device is not ready. Fix the devicetree or the board.
 *
 * Notes on codes, beyond the table:
 *
 * - @c -EINVAL, NDEF codec: also a record to add that NDEF 1.0 does not
 *   allow, a Text or URI payload to build that Text RTD 1.0 or URI RTD 1.0
 *   does not allow, or one longer than a record's PAYLOAD_LENGTH holds.
 * - @c -ENOTSUP, tag layers: a Type 2 tag with a mapping major version other
 *   than 1 or more than four lock or reserved areas; a Type 4 tag with a
 *   mapping major version other than 2, an MLc of 1, or a message or range
 *   that file offsets up to 7FFFh do not reach in pieces of at most 255
 *   bytes; a Type 5 tag with a mapping major version other than 1 or a write
 *   that needs the Special Frame; a target that takes commands too short for
 *   its tag layer (an ISO-DEP target whose max_xfer is below 260 bytes, an
 *   NFC-V target whose identifier is not 8 bytes or whose max_xfer is below
 *   44 bytes). rw.h states these limits.
 * - @c -EPROTO: the tag refused a command (any command of
 *   nfcs_rw_exchange(); a READ, a file select or a ReadBinary of the NDEF
 *   calls), the tag's memory structure breaks its mapping, a message given
 *   to the NDEF codec breaks NFC Forum NDEF 1.0, or a payload given to
 *   ndef_wkt.h breaks Text RTD 1.0 or URI RTD 1.0. On an ISO-DEP target it
 *   also means that an earlier exchange failed and the target has not been
 *   released since; on a target on a vendor interface it also means that an
 *   earlier request is still unanswered. A refused WRITE or UpdateBinary of
 *   nfcs_rw_write_ndef() is @c -EACCES instead.
 * - @c -EACCES: the tag does not grant write access, or refused a write of
 *   nfcs_rw_write_ndef(); or the controller refused a vendor primitive of
 *   nfcs_rw_vendor().
 * - @c -ENOENT: the tag holds no NDEF data, or no NDEF message.
 *
 * Order of the checks in every call of stack.h, rw.h and ce.h that has them:
 * arguments (@c -EINVAL), then the calling context (@c -EPERM), then the
 * state the call is legal in (@c -EBUSY; @c -EALREADY where the call asks for
 * the state the stack is already in; @c -ECANCELED once a stop is under way),
 * then the session (@c -ENOTCONN: the call addresses a target and none is
 * active).
 *
 * The causes of @c -EIO. The layer that raises @c -EIO stores a fault record
 * in the stack instance and logs it once at error level; nfcs_last_fault()
 * returns it. A call that cannot return the failure of a clean-up step (the
 * radio's release, or the backend's stop, during a stop) stores it in the
 * record and returns @c -EIO.
 */

#ifndef NFC_STACK_ERRORS_H_
#define NFC_STACK_ERRORS_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nfcs_stack;

/**
 * @defgroup nfc_stack_errors Error codes and fault record
 * @ingroup nfc_stack
 * @brief What each negative errno means across the stack, and the record behind @c -EIO.
 * @{
 */

/** The layer that first saw a fault. */
enum nfcs_fault_layer {
	/** No fault: the record is empty. */
	NFCS_FAULT_NONE,
	/** The core itself: it saw a state or an event that cannot be. */
	NFCS_FAULT_CORE,
	/** A backend, or the chip layer under it, when it cannot say more. */
	NFCS_FAULT_BACKEND,
	/** An NCI controller: a Status it sent, or a failure of the NCI core under the backend. */
	NFCS_FAULT_NCI,
	/** A radio of the digital backend: a result its interface (rf.h) returned. */
	NFCS_FAULT_RADIO,
};

/**
 * @brief What went wrong when the stack returned @c -EIO.
 *
 * Read with nfcs_last_fault().
 */
struct nfcs_fault {
	/** The layer that first saw the fault; @ref NFCS_FAULT_NONE for none. */
	enum nfcs_fault_layer layer;
	/** The negative errno or the lower layer's code that showed it. */
	int cause;
	/** The NCI status, or the chip's register value, that showed it; 0 when there is none. */
	uint32_t detail;
};

/**
 * @brief Read the fault record of a stack.
 *
 * The record holds the first fault since nfcs_start(): the later faults of
 * the same run, such as the failure of a clean-up step during the stop that
 * follows a chip fault, do not replace it. It is set where a call returns
 * @c -EIO, stays after nfcs_stop(), and is cleared by the next nfcs_start()
 * that is accepted (not refused with @c -EINVAL, @c -ENOTSUP, @c -EPERM
 * or @c -EALREADY). A start that fails with @c -EIO leaves its record in place
 * until the next start.
 *
 * Any thread, not an interrupt; never blocks. A record is read as a whole,
 * never half written.
 *
 * @param stack The stack.
 * @param out   Where to store the record; layer @ref NFCS_FAULT_NONE with
 *              both other fields 0 when there is no fault.
 *
 * @retval 0       @p out holds the record.
 * @retval -EINVAL @p stack or @p out is NULL.
 * @retval -EPERM  Called from an interrupt.
 */
int nfcs_last_fault(const struct nfcs_stack *stack, struct nfcs_fault *out);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_ERRORS_H_ */
