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

#include <errno.h>
#include <stdbool.h>

#include <nfc_stack/stack.h>

#include "backend.h"

/** Core state. Written only by nfcs_state_set(). */
enum nfcs_state {
	/** Not started (zero: a defined stack starts here). */
	NFCS_STATE_STOPPED,
	/** Polling for targets. */
	NFCS_STATE_DISCOVERING,
	/** One polled target is activated; exchanges are allowed. */
	NFCS_STATE_ACTIVE,
	/** A card is presented; no reader has activated it. */
	NFCS_STATE_LISTENING,
	/** A reader has activated the emulated card. */
	NFCS_STATE_CE_ACTIVE,
	/** The chip misbehaved (-EIO); only nfcs_stop() is legal. */
	NFCS_STATE_FAULT,
	/** nfcs_stop() is bringing the stack down. */
	NFCS_STATE_STOPPING,
	NFCS_STATE_COUNT,
};

/** Public calls, grouped by the states they are legal in (nfcs_state_allows()). */
enum nfcs_call {
	/** nfcs_start(). */
	NFCS_CALL_START,
	/**
	 * nfcs_stop(): the started states. Documentation only: nfcs_stop()
	 * itself is gated by the STARTED and STOPPING flags, because it is
	 * also legal while a start is in progress and the state is STOPPED.
	 */
	NFCS_CALL_STOP,
	/** nfcs_process(). */
	NFCS_CALL_PROCESS,
	/** Every nfcs_rw_*() call and the nfcs_target_*() accessors. */
	NFCS_CALL_RW,
	/** nfcs_set_event_cb(), nfcs_set_frame_tap(). */
	NFCS_CALL_CONFIG,
	NFCS_CALL_COUNT,
};

/**
 * @brief Move the stack to state @p to.
 *
 * The only writer of `state`. Any thread (the pump, or the thread of
 * nfcs_stop()).
 *
 * @retval 0       In state @p to (also when it already was).
 * @retval -EBUSY  The table has no transition from the current state to
 *                 @p to; nothing changed.
 * @retval -EINVAL @p to is not a state.
 */
int nfcs_state_set(struct nfcs_stack *stack, enum nfcs_state to);

/** True when @p call is legal in the stack's current state. */
bool nfcs_state_allows(const struct nfcs_stack *stack, enum nfcs_call call);

/** The stack's current state. */
static inline enum nfcs_state nfcs_state_get(const struct nfcs_stack *stack)
{
	return (enum nfcs_state)stack->state;
}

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

/**
 * @brief Make a transition for the pump. Inside nfcs_backend_enter() only.
 *
 * Inside the backend no stop can finish, so the state cannot become STOPPED
 * under the pump. The only other writer is nfcs_stop(): a refused transition
 * means that a stop has begun.
 *
 * @retval 0          In state @p to.
 * @retval -ECANCELED A stop has begun; the state is the stop's.
 */
static inline int nfcs_pump_set(struct nfcs_stack *stack, enum nfcs_state to)
{
	return (nfcs_state_set(stack, to) == 0) ? 0 : -ECANCELED;
}

/**
 * @brief Enter FAULT when @p ret is -EIO; return @p ret.
 *
 * For the result of a public call, after the backend is left. Refused, and so
 * nothing, once the state is STOPPING or STOPPED. Accepted while a stop has set
 * its flag but not yet the state: the stop then goes on from FAULT. Either way
 * the stop ends the stack.
 */
static inline int nfcs_fault_on_eio(struct nfcs_stack *stack, int ret)
{
	if (ret == -EIO) {
		(void)nfcs_state_set(stack, NFCS_STATE_FAULT);
	}
	return ret;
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
