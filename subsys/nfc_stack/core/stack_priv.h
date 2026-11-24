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

/* enum nfcs_state is in stack.h, with the stack instance that holds it. */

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
	/**
	 * Every nfcs_rw_*() call: legal in ACTIVE, and in DISCOVERING and
	 * CANDIDATES, where the call fails for want of a session (-ENOTCONN,
	 * not -EBUSY).
	 */
	NFCS_CALL_RW,
	/** nfcs_set_event_cb(), nfcs_set_frame_tap(). */
	NFCS_CALL_CONFIG,
	/** nfcs_targets(), nfcs_select(): legal in CANDIDATES only. */
	NFCS_CALL_SELECT,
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
	return stack->state;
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
	/** The run polls in manual mode (NFCS_DISCOVERY_SELECT_MANUAL); set by nfcs_start(). */
	NFCS_FLAG_MANUAL,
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
 * @retval -EPERM      Another thread is already inside the backend: a
 *                     context error.
 * @retval -ECANCELED  The stack is being stopped, or has been stopped.
 */
int nfcs_backend_enter(struct nfcs_stack *stack);

/**
 * @brief Mark the calling thread as having left the backend.
 *
 * @p ret is what the bracketed calls returned. On -EIO the backend's record is
 * taken here (nfcs_fault_from_backend()), while the thread is still inside the
 * backend, so that no stop() of the backend runs at the same time as its
 * fault() op.
 */
void nfcs_backend_leave(struct nfcs_stack *stack, int ret);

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
 * @brief Store a fault record unless the run has one already.
 *
 * Only the first fault since nfcs_start() is kept. Logs once at error level
 * when it stores the record, at debug level when it does not. Any thread.
 *
 * @param stack  The stack.
 * @param layer  The layer that first saw the fault.
 * @param cause  The negative errno or lower layer's code that showed it.
 * @param detail The NCI status or chip register that showed it, or 0.
 */
void nfcs_fault_set(struct nfcs_stack *stack, enum nfcs_fault_layer layer, int cause,
		    uint32_t detail);

/**
 * @brief Take the fault record of a failed backend op, and store it.
 *
 * Calls the backend's fault op every time, also when the run has a record
 * already, since that call is what makes the backend owe the chip a reset
 * (backend.h). The record is the op's; without one, layer BACKEND with cause
 * @p ret. A stack on a radio has no backend: layer CORE with cause @p ret.
 * Inside the backend (nfcs_backend_leave()), or in nfcs_stop() once no thread
 * is inside it.
 *
 * @param stack The stack.
 * @param ret   The code the op returned.
 */
void nfcs_fault_from_backend(struct nfcs_stack *stack, int ret);

/** Clear the fault record. nfcs_start() only. */
void nfcs_fault_clear(struct nfcs_stack *stack);

/**
 * @brief Store the fault record and enter FAULT when @p ret is -EIO; return @p ret.
 *
 * For the result of a public call, after the backend is left: the backend's own
 * record was taken by nfcs_backend_leave(); an -EIO no backend op returned (the
 * core's or a tag layer's) is recorded here, layer BACKEND, or CORE on a stack
 * with no backend. Only the first record of a run is kept. The state change is refused, and so
 * nothing, once the state is STOPPING or STOPPED; it is accepted while a stop
 * has set its flag but not yet the state, and the stop then goes on from FAULT.
 * Either way the stop ends the stack. The record is stored in every case.
 */
int nfcs_fault_on_eio(struct nfcs_stack *stack, int ret);

/**
 * @brief Check the calling context of a public call.
 *
 * @param stack     The stack.
 * @param pump_only The call belongs to the pump: a thread other than the pump
 *                  of a started stack is refused. False for the calls that are
 *                  legal while stopped, and for nfcs_stop().
 *
 * @retval 0      The context may make the call.
 * @retval -EPERM An interrupt, or not the pump thread. Logs nothing in an
 *                interrupt.
 */
int nfcs_check_context(const struct nfcs_stack *stack, bool pump_only);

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
 * @retval -EIO   The chip did not behave; released all the same. The failure
 *                is in the fault record (layer CORE, cause the radio's code).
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
