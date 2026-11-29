/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The core state machine.
 *
 * One constant table holds the states, shaped like the state table of
 * Zephyr's SMF: per state a name, an entry action, an exit action, and the
 * set of states it may go to (the exit action is `leave` in the code). One setter,
 * nfcs_state_set(), makes every transition, shaped like bt_conn_set_state() of the Bluetooth host:
 * it checks the transition, runs the exit action of the old state and the entry action of the new
 * one, and logs old and new, all in one place. No other code writes `state`.
 *
 * Why not SMF itself: the stack is driven by blocking calls on the caller's
 * thread and has no run-to-completion loop for SMF to run; it has eight
 * states and no hierarchy; and a constant table costs no RAM.
 *
 * nfcs_stop() writes the state from another thread than the pump, so one
 * spinlock serialises the writers.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include "stack_priv.h"

LOG_MODULE_DECLARE(nfcs_l3_core, CONFIG_NFC_STACK_LOG_LEVEL);

BUILD_ASSERT(NFCS_STATE_COUNT <= 8, "state masks are uint8_t");

/* The bit of a state in a mask of states. */
#define ST_BIT(s) ((uint8_t)BIT((uint32_t)(s)))
#define ST(s)     ST_BIT(NFCS_STATE_##s)

struct state_def {
	const char *name;
	void (*entry)(struct nfcs_stack *stack);
	void (*leave)(struct nfcs_stack *stack);
	/* The states this one may go to. */
	uint8_t to;
};

/*
 * No state has an entry or exit action yet: the target is not cleared on
 * entry to STOPPED, because the stopping thread would then write `target`,
 * which the pump reads outside the backend (rw.c). The members keep the one
 * place where actions run, as in bt_conn_set_state().
 */
static const struct state_def states[NFCS_STATE_COUNT] = {
	[NFCS_STATE_STOPPED] = {.name = "STOPPED", .to = ST(DISCOVERING) | ST(LISTENING)},
	[NFCS_STATE_DISCOVERING] = {.name = "DISCOVERING",
				    .to = ST(CANDIDATES) | ST(ACTIVE) | ST(FAULT) | ST(STOPPING)},
	[NFCS_STATE_CANDIDATES] = {.name = "CANDIDATES",
				   .to = ST(ACTIVE) | ST(DISCOVERING) | ST(FAULT) | ST(STOPPING)},
	[NFCS_STATE_ACTIVE] = {.name = "ACTIVE", .to = ST(DISCOVERING) | ST(FAULT) | ST(STOPPING)},
	[NFCS_STATE_LISTENING] = {.name = "LISTENING",
				  .to = ST(CE_ACTIVE) | ST(FAULT) | ST(STOPPING)},
	[NFCS_STATE_CE_ACTIVE] = {.name = "CE_ACTIVE",
				  .to = ST(LISTENING) | ST(FAULT) | ST(STOPPING)},
	[NFCS_STATE_FAULT] = {.name = "FAULT", .to = ST(STOPPING)},
	[NFCS_STATE_STOPPING] = {.name = "STOPPING", .to = ST(STOPPED)},
};

/* The states each public call is legal in. */
static const uint8_t allowed_in[NFCS_CALL_COUNT] = {
	[NFCS_CALL_START] = ST(STOPPED),
	[NFCS_CALL_STOP] = ST(DISCOVERING) | ST(CANDIDATES) | ST(ACTIVE) | ST(LISTENING) |
			   ST(CE_ACTIVE) | ST(FAULT),
	[NFCS_CALL_PROCESS] = ST(DISCOVERING) | ST(CANDIDATES) | ST(LISTENING) | ST(CE_ACTIVE),
	[NFCS_CALL_SELECT] = ST(CANDIDATES),
	[NFCS_CALL_RW] = ST(DISCOVERING) | ST(CANDIDATES) | ST(ACTIVE),
	[NFCS_CALL_CONFIG] = ST(STOPPED),
};

static struct k_spinlock state_lock;

int nfcs_state_set(struct nfcs_stack *stack, enum nfcs_state to)
{
	const struct state_def *from_def;
	const struct state_def *to_def;
	enum nfcs_state from;
	k_spinlock_key_t key;

	if ((uint32_t)to >= (uint32_t)NFCS_STATE_COUNT) {
		LOG_DBG("state: target state %d does not exist", (int)to);
		return -EINVAL;
	}
	to_def = &states[to];

	key = k_spin_lock(&state_lock);
	from = nfcs_state_get(stack);
	if (from == to) {
		k_spin_unlock(&state_lock, key);
		return 0;
	}
	if ((uint32_t)from >= (uint32_t)NFCS_STATE_COUNT) {
		k_spin_unlock(&state_lock, key);
		LOG_DBG("state: the current state %d does not exist", (int)from);
		return -EINVAL;
	}
	from_def = &states[from];
	if ((from_def->to & ST_BIT(to)) == 0U) {
		k_spin_unlock(&state_lock, key);
		LOG_DBG("state %s -> %s refused", from_def->name, to_def->name);
		return -EBUSY;
	}

	if (from_def->leave != NULL) {
		from_def->leave(stack);
	}
	stack->state = to;
	if (to_def->entry != NULL) {
		to_def->entry(stack);
	}
	k_spin_unlock(&state_lock, key);

	LOG_DBG("state %s -> %s", from_def->name, to_def->name);

	return 0;
}

bool nfcs_state_allows(const struct nfcs_stack *stack, enum nfcs_call call)
{
	const enum nfcs_state state = nfcs_state_get(stack);

	if (((uint32_t)call >= (uint32_t)NFCS_CALL_COUNT) ||
	    ((uint32_t)state >= (uint32_t)NFCS_STATE_COUNT)) {
		return false;
	}

	return (allowed_in[call] & ST_BIT(state)) != 0U;
}
