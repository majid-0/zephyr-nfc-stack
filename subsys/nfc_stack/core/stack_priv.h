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
	/** Card emulation is running (core/listen.c). */
	NFCS_STATE_LISTEN,
};

/** Bit numbers in `struct nfcs_stack.flags`. */
enum nfcs_flag {
	/** Set by nfcs_start(), cleared by nfcs_stop(). */
	NFCS_FLAG_STARTED,
	/** Set while nfcs_stop() is bringing the stack down. */
	NFCS_FLAG_STOPPING,
	/**
	 * Card emulation: the pump holds the claim of the stack's radio. Set
	 * and cleared by the pump only; read by nfcs_stop() once no thread is
	 * inside the stack.
	 */
	NFCS_FLAG_RF_CLAIMED,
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

#if defined(CONFIG_NFC_STACK_CE)

/**
 * @brief Start emulating @c cfg->listen on the stack's backend (core/listen_be.c).
 *
 * Pump thread, inside nfcs_backend_enter().
 *
 * @retval 0 Emulating. Other codes: those of nfcs_start() for card emulation.
 */
int nfcs_listen_be_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg);

/**
 * @brief Emulate on the backend until one event; see nfcs_process().
 *
 * Pump thread, inside nfcs_backend_enter().
 */
int nfcs_listen_be_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout);

/**
 * @brief Claim the stack's radio for the calling thread and start emulating @p p.
 *
 * Pump thread, inside nfcs_backend_enter(). On failure the radio is released.
 *
 * @retval 0 Emulating. Other codes: those of nfcs_start() for card emulation.
 */
int nfcs_listen_start(struct nfcs_stack *stack, const struct nfcs_ce_profile *p);

/**
 * @brief Emulate until one event; see nfcs_process().
 *
 * Pump thread, inside nfcs_backend_enter().
 */
int nfcs_listen_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout);

/**
 * @brief Stop listening and release the radio.
 *
 * Pump thread, or the thread of nfcs_stop() once no thread is inside the
 * stack, which then takes the claim from the idle pump (rf.h, Run context).
 * Works with an abort pending, and clears it (rf.h, nfcs_rf_release()).
 *
 * @retval 0      Released.
 * @retval -EBUSY A call on the radio is in progress; still claimed.
 * @retval -EIO   The chip did not behave; released all the same.
 */
int nfcs_listen_release(struct nfcs_stack *stack);

/**
 * @brief Record an answer about to be sent, @p us after its frame (ce.h, Latency).
 *
 * Pump thread. Nothing when no record is attached.
 */
void nfcs_listen_latency_sent(struct nfcs_stack *stack, uint32_t us);

/** @brief Count an answer not sent for being late. Pump thread. */
void nfcs_listen_latency_missed(struct nfcs_stack *stack);

#endif /* CONFIG_NFC_STACK_CE */

#endif /* NFC_STACK_STACK_PRIV_H_ */
