/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief State shared between the core's source files.
 */

#ifndef NFC_STACK_STACK_PRIV_H_
#define NFC_STACK_STACK_PRIV_H_

#include <nfc_stack/stack.h>

#include "backend.h"

/** Core state. Written by the pump thread only. */
enum nfcs_state {
	/** Not started, or stopped. */
	NFCS_STATE_STOPPED,
	/** Discovery is running; no target is active. */
	NFCS_STATE_DISCOVERY,
	/** A polled target is active. */
	NFCS_STATE_POLL_ACTIVE,
};

/** Bit numbers in `struct nfcs_stack.flags`. */
enum nfcs_flag {
	/** Set by nfcs_start(), cleared by nfcs_stop(). */
	NFCS_FLAG_STARTED,
	/** Set while nfcs_stop() is bringing the stack down. */
	NFCS_FLAG_STOPPING,
};

/**
 * @brief Mark the calling thread as inside the backend.
 *
 * Every backend call made on behalf of the pump thread is bracketed by
 * nfcs_backend_enter() and nfcs_backend_leave(). That is what lets
 * nfcs_stop() wait until the backend is free, and what detects a second
 * thread.
 *
 * @retval 0           The caller may call the backend, then must leave.
 * @retval -EBUSY      Another thread is already inside the backend.
 * @retval -ECANCELED  The stack is being stopped, or has been stopped.
 */
int nfcs_backend_enter(struct nfcs_stack *stack);

/** Mark the calling thread as having left the backend. */
void nfcs_backend_leave(struct nfcs_stack *stack);

/** True when the stack is started and not being stopped. */
static inline bool nfcs_is_running(struct nfcs_stack *stack)
{
	return atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) &&
	       !atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING);
}

#endif /* NFC_STACK_STACK_PRIV_H_ */
