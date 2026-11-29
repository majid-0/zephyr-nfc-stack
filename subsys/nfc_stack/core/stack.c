/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Discovery and the stop protocol.
 *
 * Threads. The pump owns `target`. Three fields are shared with a thread that
 * calls nfcs_stop(): the atomics `flags` and `in_backend`, and `state`, which
 * only nfcs_state_set() (state.c) writes, under its lock. The pump makes its
 * transitions inside the backend, where no stop can finish; FAULT, set after
 * the backend is left, is refused once the state is STOPPING or STOPPED.
 *
 * Stopping. nfcs_stop() sets STOPPING, aborts the backend, and waits until
 * `in_backend` is zero before it calls the backend's stop op. A thread that
 * enters the backend increments `in_backend` first and reads the flags
 * second; nfcs_stop() sets the flag first and reads `in_backend` second. One
 * of the two therefore always sees the other, so the backend's stop op never
 * runs while another thread is inside the backend.
 *
 * Two kinds of run. A run on a backend polls, or emulates through a backend
 * that listens (the backend's ops). A run on a radio of rf.h emulates a card
 * (ce/ce_engine.c): on a stack with no backend, or with a backend that listens
 * on no technology beside its radio. nfcs_start() decides which, and sets
 * ON_RADIO with STARTED; the stop, the abort, the pump and the fault record
 * follow the run (nfcs_run_backend()). On a radio the pump holds the
 * radio's claim. A pump blocked in the stack stops the listener and
 * releases the radio itself once the abort ends its wait; once no thread is
 * inside the stack, the stopping thread does it, taking the claim from the
 * idle pump (rf.h, Run context; stack.h, nfcs_stop()).
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#include "ce_engine.h"
#include "stack_priv.h"

LOG_MODULE_REGISTER(nfcs_l3_core, CONFIG_NFC_STACK_LOG_LEVEL);

/* How often nfcs_stop() re-reads `in_backend` if a wake-up is missed. */
#define NFCS_STOP_POLL K_MSEC(10)

/* Serialises the writers and the readers of the fault record of every stack. */
static struct k_spinlock fault_lock;

void nfcs_fault_set(struct nfcs_stack *stack, enum nfcs_fault_layer layer, int cause,
		    uint32_t detail)
{
	k_spinlock_key_t key = k_spin_lock(&fault_lock);
	const bool first = (stack->fault.layer == NFCS_FAULT_NONE);

	if (first) {
		stack->fault.layer = layer;
		stack->fault.cause = cause;
		stack->fault.detail = detail;
	}
	k_spin_unlock(&fault_lock, key);

	if (first) {
		LOG_ERR("fault: layer %d, cause %d, detail 0x%x", (int)layer, cause,
			(unsigned int)detail);
	} else {
		LOG_DBG("fault: layer %d, cause %d, detail 0x%x, after the first of this run",
			(int)layer, cause, (unsigned int)detail);
	}
}

void nfcs_fault_clear(struct nfcs_stack *stack)
{
	k_spinlock_key_t key = k_spin_lock(&fault_lock);

	stack->fault = (struct nfcs_fault){.layer = NFCS_FAULT_NONE};
	k_spin_unlock(&fault_lock, key);
}

void nfcs_fault_from_backend(struct nfcs_stack *stack, int ret)
{
	/* A run on the radio leaves the backend alone: its fault op would make it owe a reset. */
	const struct nfcs_backend *be = nfcs_run_backend(stack);
	struct nfcs_fault rec = {.layer = NFCS_FAULT_CORE, .cause = ret, .detail = 0U};

	if (be != NULL) {
		rec.layer = NFCS_FAULT_BACKEND;
		/* Asked every time: the call is what makes the backend owe a reset (backend.h). */
		if (be->api->fault != NULL) {
			struct nfcs_fault own = {.layer = NFCS_FAULT_NONE};

			if ((be->api->fault(be, &own) == 0) && (own.layer != NFCS_FAULT_NONE)) {
				rec = own;
			}
		}
	}
	nfcs_fault_set(stack, rec.layer, rec.cause, rec.detail);
}

int nfcs_fault_on_eio(struct nfcs_stack *stack, int ret)
{
	if (ret == -EIO) {
		/* Kept only when nfcs_backend_leave() took no record of the backend's. */
		nfcs_fault_set(stack,
			       (nfcs_run_backend(stack) != NULL) ? NFCS_FAULT_BACKEND
								 : NFCS_FAULT_CORE,
			       ret, 0U);
		(void)nfcs_state_set(stack, NFCS_STATE_FAULT);
	}
	return ret;
}

int nfcs_check_context(const struct nfcs_stack *stack, bool pump_only)
{
	if (k_is_in_isr()) {
		/* No logging where an interrupt can run. */
		return -EPERM;
	}
	if (pump_only && atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) &&
	    (stack->pump != k_current_get())) {
		LOG_DBG("refused: not the pump thread");
		return -EPERM;
	}

	return 0;
}

int nfcs_last_fault(const struct nfcs_stack *stack, struct nfcs_fault *out)
{
	k_spinlock_key_t key;

	if ((stack == NULL) || (out == NULL)) {
		LOG_DBG("last_fault: no stack or no record");
		return -EINVAL;
	}
	if (k_is_in_isr()) {
		/* No logging where an interrupt can run. */
		return -EPERM;
	}

	key = k_spin_lock(&fault_lock);
	*out = stack->fault;
	k_spin_unlock(&fault_lock, key);

	return 0;
}

int nfcs_backend_enter(struct nfcs_stack *stack)
{
	if (atomic_inc(&stack->in_backend) != 0) {
		(void)atomic_dec(&stack->in_backend);
		LOG_DBG("a second thread entered the stack");
		return -EPERM;
	}

	if (!nfcs_is_running(stack)) {
		nfcs_backend_leave(stack, 0);
		LOG_DBG("a call came in after the stop");
		return -ECANCELED;
	}

	return 0;
}

void nfcs_backend_leave(struct nfcs_stack *stack, int ret)
{
	if (ret == -EIO) {
		/* Still inside: no stop() of the backend can run with its fault() op. */
		nfcs_fault_from_backend(stack, ret);
	}

	(void)atomic_dec(&stack->in_backend);

	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		k_sem_give(stack->idle);
	}
}

#if defined(CONFIG_NFC_STACK_CE) && defined(CONFIG_NFC_STACK_RF)
#define NFCS_CE_RADIO 1
#endif

#if defined(NFCS_CE_RADIO)

/*
 * A stop that could not release the radio (the release found a call in
 * progress on it, which the stop protocol rules out, and the stop returned
 * -EIO) left it claimed: release it now, from the pump. Only while the stack
 * is not started.
 *
 * 0 when the radio is released, or still held for a call in progress (tried
 * again at the next call); -EIO when the release failed, which is recorded.
 */
static int release_owed(struct nfcs_stack *stack)
{
	int ret = 0;

	if (atomic_test_bit(&stack->flags, NFCS_FLAG_RF_CLAIMED) &&
	    !atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) &&
	    (stack->pump == k_current_get())) {
		LOG_DBG("releasing the radio a stop left claimed");
		ret = nfcs_listen_release(stack);
		if (ret == -EBUSY) {
			ret = 0;
		}
	}

	return ret;
}
#else
static inline int release_owed(struct nfcs_stack *stack)
{
	ARG_UNUSED(stack);

	return 0;
}
#endif

/*
 * Whether a start with @p cfg runs on the stack's radio: a profile, on a stack
 * that has a radio, with the radio side built, and whose backend, if any,
 * listens on no technology. Any thread: get_caps() does not touch the chip
 * (backend.h). A backend whose capabilities cannot be read keeps the profile,
 * and its start reports the failure.
 */
static bool runs_on_radio(const struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
#if defined(NFCS_CE_RADIO)
	struct nfcs_backend_caps caps = {0};

	if ((cfg->listen == NULL) || (stack->rf == NULL)) {
		return false;
	}
	if (stack->backend == NULL) {
		return true;
	}
	return (stack->backend->api->get_caps(stack->backend, &caps) == 0) &&
	       (caps.listen_techs == 0U);
#else
	ARG_UNUSED(stack);
	ARG_UNUSED(cfg);

	return false;
#endif
}

/*
 * Set STARTED, and ON_RADIO to @p on_radio, in one step: a stop that sees the
 * stack started aborts and stops what the run is on. False when the stack was
 * started already, or a stop is under way: a start that failed clears STARTED
 * before that stop ends, and ON_RADIO must not change between the stop's
 * abort and its clean-up (stack.h: -EALREADY with a stop under way).
 */
static bool set_started(struct nfcs_stack *stack, bool on_radio)
{
	const atomic_val_t started = (atomic_val_t)BIT(NFCS_FLAG_STARTED);
	const atomic_val_t stopping = (atomic_val_t)BIT(NFCS_FLAG_STOPPING);
	const atomic_val_t radio = (atomic_val_t)BIT(NFCS_FLAG_ON_RADIO);
	atomic_val_t old;
	atomic_val_t next;

	do {
		old = atomic_get(&stack->flags);
		if ((old & (started | stopping)) != 0) {
			return false;
		}
		next = on_radio ? (old | started | radio) : ((old | started) & ~radio);
	} while (!atomic_cas(&stack->flags, old, next));

	return true;
}

static int start_poll(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
	const struct nfcs_backend *be = stack->backend;
	struct nfcs_backend_caps caps = {0};
	int ret;

	if (be == NULL) {
		LOG_DBG("start: a stack on a radio does not poll");
		return -ENOTSUP;
	}
	ret = be->api->get_caps(be, &caps);
	if ((ret == 0) && ((cfg->poll_techs & ~caps.poll_techs) != 0U)) {
		ret = -ENOTSUP;
	}
	if (ret == 0) {
		ret = be->api->discovery_start(be, cfg);
	}
	if (ret == 0) {
		ret = nfcs_pump_set(stack, NFCS_STATE_DISCOVERING);
	}
	if (ret == 0) {
		LOG_DBG("discovery started, poll techs 0x%x", cfg->poll_techs);
	}
	return ret;
}

static int start_listen(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
#if defined(CONFIG_NFC_STACK_CE)
	int ret;

	if (nfcs_run_backend(stack) != NULL) {
		/* A backend that listens, or that has no radio beside it: its listen side. */
		ret = nfcs_listen_be_start(stack, cfg);
	} else {
#if defined(NFCS_CE_RADIO)
		ret = nfcs_listen_start(stack, cfg->listen);
#else
		LOG_DBG("start: a stack on a radio emulates only with the radio interface");
		ret = -ENOTSUP;
#endif
	}
	if (ret == 0) {
		ret = nfcs_pump_set(stack, NFCS_STATE_LISTENING);
	}
	return ret;
#else
	ARG_UNUSED(stack);
	ARG_UNUSED(cfg);
	LOG_DBG("start: card emulation is not built");
	return -ENOTSUP;
#endif
}

/*
 * A start refused (errors.h: -EINVAL, -ENOTSUP, -EPERM, -EALREADY) keeps the
 * record of the earlier run: put back @p old, unless a record of this call
 * is there.
 */
static void fault_keep_on_refusal(struct nfcs_stack *stack, const struct nfcs_fault *old, int ret)
{
	k_spinlock_key_t key;

	if ((ret != -EINVAL) && (ret != -ENOTSUP) && (ret != -EPERM) && (ret != -EALREADY)) {
		return;
	}
	key = k_spin_lock(&fault_lock);
	if (stack->fault.layer == NFCS_FAULT_NONE) {
		stack->fault = *old;
	}
	k_spin_unlock(&fault_lock, key);
}

int nfcs_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
	struct nfcs_fault old = {.layer = NFCS_FAULT_NONE};
	k_spinlock_key_t key;
	int ret;

	if ((stack == NULL) || (cfg == NULL)) {
		LOG_DBG("start: no stack or no configuration");
		return -EINVAL;
	}

	if (((cfg->poll_techs & ~NFCS_TECH_MASK) != 0U) ||
	    ((cfg->poll_techs == 0U) && (cfg->listen == NULL))) {
		LOG_DBG("start: technologies 0x%x, or nothing to poll or listen for",
			(unsigned int)cfg->poll_techs);
		return -EINVAL;
	}

	if (((cfg->flags & ~NFCS_DISCOVERY_SELECT_MANUAL) != 0U) ||
	    ((cfg->flags != 0U) && (cfg->listen != NULL))) {
		LOG_DBG("start: unknown flags 0x%x, or flags with listen",
			(unsigned int)cfg->flags);
		return -EINVAL;
	}

	if ((cfg->poll_techs != 0U) && (cfg->listen != NULL)) {
		LOG_DBG("start: poll and listen at once is not built");
		return -ENOTSUP;
	}

	/* No pump yet: any thread, not an interrupt. */
	ret = nfcs_check_context(stack, false);
	if (ret != 0) {
		return ret;
	}

	ret = release_owed(stack);
	if (ret != 0) {
		return ret;
	}

	/* FAULT and STOPPING are started states: the call is -EALREADY there. */
	if (!nfcs_state_allows(stack, NFCS_CALL_START)) {
		LOG_DBG("start: refused in state %d", (int)nfcs_state_get(stack));
		return -EALREADY;
	}

	if (!set_started(stack, runs_on_radio(stack, cfg))) {
		LOG_DBG("start: already started");
		return -EALREADY;
	}
	/* The calling thread is the pump, and the record of an earlier run is over. */
	stack->pump = k_current_get();
	atomic_set_bit_to(&stack->flags, NFCS_FLAG_MANUAL,
			  (cfg->flags & NFCS_DISCOVERY_SELECT_MANUAL) != 0U);
	key = k_spin_lock(&fault_lock);
	old = stack->fault;
	k_spin_unlock(&fault_lock, key);
	nfcs_fault_clear(stack);

	if ((stack->backend == NULL) && (stack->rf == NULL)) {
		LOG_DBG("start: the node has neither a backend nor a radio");
		ret = -ENODEV;
		goto fail;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		goto fail;
	}

	if (cfg->listen != NULL) {
		ret = start_listen(stack, cfg);
	} else {
		ret = start_poll(stack, cfg);
	}

	nfcs_backend_leave(stack, ret);

	/* The stack is not started, so this records the fault and leaves the state alone. */
	ret = nfcs_fault_on_eio(stack, ret);
	if (ret != 0) {
		goto fail;
	}

	return 0;

fail:
	fault_keep_on_refusal(stack, &old, ret);
	/* A concurrent nfcs_stop() owns the flags once it has set STOPPING. */
	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		atomic_clear_bit(&stack->flags, NFCS_FLAG_STARTED);
	}

	return ret;
}

/* Abort what the run is on: its backend, or its radio. */
static void abort_all(struct nfcs_stack *stack)
{
	const struct nfcs_backend *be = nfcs_run_backend(stack);

	if (be != NULL) {
		be->api->abort(be);
	} else {
#if defined(NFCS_CE_RADIO)
		/* A run on a radio starts only with card emulation built. */
		if (stack->rf != NULL) {
			nfcs_rf_abort(stack->rf);
		}
#endif
	}
}

/*
 * Bring the chip to idle. 0, or the code of the step that failed: the
 * backend's stop op, or the radio's release (-EBUSY when a call on the radio
 * is in progress, which the stop protocol rules out; the radio stays claimed
 * and the pump releases it at its next call, release_owed()).
 */
static int stop_idle(struct nfcs_stack *stack)
{
	const struct nfcs_backend *be = nfcs_run_backend(stack);

	if (be != NULL) {
		return be->api->stop(be);
	}
#if defined(NFCS_CE_RADIO)
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_RF_CLAIMED)) {
		/* No thread is inside the stack: any thread may release (rf.h). */
		return nfcs_listen_release(stack);
	}
#endif
	return 0;
}

int nfcs_stop(struct nfcs_stack *stack)
{
	int ret;

	if (stack == NULL) {
		LOG_DBG("stop: no stack");
		return -EINVAL;
	}

	ret = nfcs_check_context(stack, false);
	if (ret != 0) {
		return ret;
	}

	/*
	 * The pump inside the backend (a card-emulation handler, the frame tap)
	 * would wait below for itself to leave it.
	 */
	if ((stack->pump == k_current_get()) && (atomic_get(&stack->in_backend) != 0)) {
		LOG_DBG("stop: refused, the pump is inside the backend");
		return -EPERM;
	}

	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		LOG_DBG("stop: not started");
		return -EALREADY;
	}

	if (atomic_test_and_set_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		LOG_DBG("stop: already stopping");
		return -EALREADY;
	}

	/* Refused only while a start is in progress (the state is still STOPPED). */
	(void)nfcs_state_set(stack, NFCS_STATE_STOPPING);

	abort_all(stack);

	while (atomic_get(&stack->in_backend) != 0) {
		(void)k_sem_take(stack->idle, NFCS_STOP_POLL);
	}

	/*
	 * A start that was inside the backend may have moved the state on
	 * meanwhile, and the pump can no longer enter, so this one holds. It is
	 * refused only when the state is still STOPPED: a start that failed.
	 */
	(void)nfcs_state_set(stack, NFCS_STATE_STOPPING);

	ret = stop_idle(stack);
	if (ret != 0) {
		/* The step that failed goes in the record; the call says -EIO. */
		LOG_DBG("stop: clean-up failed (%d)", ret);
		nfcs_fault_from_backend(stack, ret);
		ret = -EIO;
	}

	/* From STOPPING; a no-op when the state is STOPPED. */
	(void)nfcs_state_set(stack, NFCS_STATE_STOPPED);

	k_sem_reset(stack->idle);

	/* STARTED goes first, so no thread sees "started and not stopping". */
	atomic_clear_bit(&stack->flags, NFCS_FLAG_STARTED);
	atomic_clear_bit(&stack->flags, NFCS_FLAG_STOPPING);

	LOG_DBG("stopped");

	return ret;
}

#if defined(CONFIG_NFC_STACK_CE)
static int process_listen(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout)
{
	int ret = nfcs_backend_enter(stack);

	if (ret != 0) {
		return ret;
	}
	if (nfcs_run_backend(stack) != NULL) {
		ret = nfcs_listen_be_process(stack, event, timeout);
		nfcs_backend_leave(stack, ret);
		return ret;
	}
#if defined(NFCS_CE_RADIO)
	ret = nfcs_listen_process(stack, event, timeout);
	if ((ret == -ECANCELED) && atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		/* Released here, by the pump, before nfcs_stop() can go on. */
		const int rel = nfcs_listen_release(stack);

		/* -EBUSY: still claimed; the stop's own release takes over. */
		if ((rel != 0) && (rel != -EBUSY)) {
			ret = rel;
		}
	}
#endif
	nfcs_backend_leave(stack, ret);
	return ret;
}
#endif

int nfcs_set_event_cb(struct nfcs_stack *stack, nfcs_event_cb cb, void *user)
{
	int ret;

	if (stack == NULL) {
		LOG_DBG("event callback: no stack");
		return -EINVAL;
	}
	/* Legal while stopped: no pump yet, any thread, not an interrupt. */
	ret = nfcs_check_context(stack, false);
	if (ret != 0) {
		return ret;
	}
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ||
	    !nfcs_state_allows(stack, NFCS_CALL_CONFIG)) {
		LOG_DBG("event callback: the stack is started");
		return -EBUSY;
	}
	stack->event_cb = cb;
	stack->event_user = user;

	return 0;
}

int nfcs_set_frame_tap(struct nfcs_stack *stack, nfcs_frame_tap tap, void *user)
{
	const struct nfcs_backend *be;
	int ret;

	if (stack == NULL) {
		LOG_DBG("frame tap: no stack");
		return -EINVAL;
	}
	/* Legal while stopped: no pump yet, any thread, not an interrupt. */
	ret = nfcs_check_context(stack, false);
	if (ret != 0) {
		return ret;
	}
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ||
	    !nfcs_state_allows(stack, NFCS_CALL_CONFIG)) {
		LOG_DBG("frame tap: the stack is started");
		return -EBUSY;
	}
	be = stack->backend;
	if ((be == NULL) || (be->api->set_tap == NULL)) {
		if (tap != NULL) {
			LOG_DBG("frame tap: the stack's backend has none");
			return -ENOTSUP;
		}
		ret = 0;
	} else {
		/* Stopped: no thread is inside the backend (nfcs_stop()). */
		ret = be->api->set_tap(be, tap, user);
	}

	return ret;
}

static int process_one(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout);

/* Enter ACTIVE with the target of @p evt. Inside the backend: no stop can finish before. */
static int set_active(struct nfcs_stack *stack, const struct nfcs_backend_event *evt)
{
	int ret = nfcs_pump_set(stack, NFCS_STATE_ACTIVE);

	if (ret == 0) {
		stack->target = evt->target;
		stack->nfca = evt->nfca;
		stack->nfcb = evt->nfcb;
		stack->iso_dep = evt->iso_dep;
		stack->vendor = evt->vendor;
	} else {
		LOG_DBG("activation dropped: a stop has begun");
	}

	return ret;
}

/*
 * Automatic mode: choose candidate 0, with the lowest-numbered protocol it
 * offers. Inside the backend. The activation arrives with a later event.
 */
static int select_first(struct nfcs_stack *stack, const struct nfcs_backend *be)
{
	struct nfcs_candidate cand = {0};
	uint8_t count = 0U;
	uint8_t proto = 0U;
	int ret = be->api->candidates(be, &cand, 1U, &count);

	if (ret != 0) {
		LOG_DBG("candidates: %d", ret);
		return ret;
	}
	if (cand.protocols == 0U) {
		LOG_DBG("candidate 0 offers no protocol");
		nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, 0U);
		return -EIO;
	}
	while ((cand.protocols & BIT(proto)) == 0U) {
		proto++;
	}

	return be->api->select(be, 0U, (enum nfcs_protocol)proto);
}

/* Back to DISCOVERING after a selection that came to nothing; @p err, or the stop's code. */
static int back_to_discovery(struct nfcs_stack *stack, int err)
{
	const int ret = nfcs_pump_set(stack, NFCS_STATE_DISCOVERING);

	LOG_DBG("selection ended (%d), back to discovery", err);

	return (ret == 0) ? err : ret;
}

int nfcs_targets(struct nfcs_stack *stack, struct nfcs_candidate *out, size_t cap, size_t *count)
{
	uint8_t n = 0U;
	int ret;

	if ((stack == NULL) || (out == NULL) || (cap == 0U) || (count == NULL)) {
		LOG_DBG("targets: a missing argument or no room");
		return -EINVAL;
	}
	ret = nfcs_check_context(stack, true);
	if (ret != 0) {
		return ret;
	}
	if (!nfcs_is_running(stack)) {
		return atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ? -ECANCELED : -EBUSY;
	}
	if (!nfcs_state_allows(stack, NFCS_CALL_SELECT)) {
		LOG_DBG("targets: no candidates in state %d", (int)nfcs_state_get(stack));
		return -EBUSY;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}
	ret = stack->backend->api->candidates(stack->backend, out,
					      (uint8_t)MIN(cap, (size_t)UINT8_MAX), &n);
	nfcs_backend_leave(stack, ret);
	ret = nfcs_fault_on_eio(stack, ret);
	if (ret != 0) {
		LOG_DBG("targets: backend returned %d", ret);
		return ret;
	}

	*count = n;
	if (cap < (size_t)n) {
		LOG_DBG("targets: %u candidates, room for %zu", (unsigned int)n, cap);
		return -EMSGSIZE;
	}

	return 0;
}

int nfcs_select(struct nfcs_stack *stack, uint8_t index, enum nfcs_protocol protocol,
		k_timeout_t timeout, const struct nfcs_target **target)
{
	struct nfcs_backend_event be_evt = {0};
	const struct nfcs_backend *be;
	int ret;

	if ((stack == NULL) || (target == NULL)) {
		LOG_DBG("select: no stack or no target");
		return -EINVAL;
	}
	ret = nfcs_check_context(stack, true);
	if (ret != 0) {
		return ret;
	}
	if (!nfcs_is_running(stack)) {
		return atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ? -ECANCELED : -EBUSY;
	}
	if (!nfcs_state_allows(stack, NFCS_CALL_SELECT)) {
		LOG_DBG("select: no candidates in state %d", (int)nfcs_state_get(stack));
		return -EBUSY;
	}
	if (index >= stack->cand_count) {
		LOG_DBG("select: index %u of %u candidates", (unsigned int)index,
			(unsigned int)stack->cand_count);
		return -EINVAL;
	}

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		return ret;
	}
	be = stack->backend;

	ret = be->api->select(be, index, protocol);
	if (ret != 0) {
		/* A protocol the backend refuses (-EINVAL) leaves the candidates as they are. */
		LOG_DBG("select: backend returned %d", ret);
	} else {
		ret = be->api->wait_event(be, &be_evt, timeout);
		if (ret == -EAGAIN) {
			ret = back_to_discovery(stack, -ETIMEDOUT);
		} else if (ret == 0) {
			switch (be_evt.type) {
			case NFCS_BE_EVT_ACTIVATED:
				ret = set_active(stack, &be_evt);
				break;
			case NFCS_BE_EVT_DEACTIVATED:
			case NFCS_BE_EVT_DISCOVERED:
				ret = back_to_discovery(stack, -ENOTCONN);
				break;
			default:
				LOG_DBG("unexpected backend event %d", be_evt.type);
				nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, (uint32_t)be_evt.type);
				ret = -EIO;
				break;
			}
		} else {
			LOG_DBG("select: wait returned %d", ret);
		}
	}
	nfcs_backend_leave(stack, ret);

	ret = nfcs_fault_on_eio(stack, ret);
	if (ret == 0) {
		*target = &stack->target;
		LOG_DBG("target selected, tech %d protocol %d", stack->target.tech,
			stack->target.protocol);
	}

	return ret;
}

int nfcs_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout)
{
	int ret = nfcs_fault_on_eio(stack, process_one(stack, event, timeout));

	/* Outside the backend, in the pump, with the event as it is returned (stack.h). */
	if ((ret == 0) && (stack->event_cb != NULL)) {
		stack->event_cb(event, stack->event_user);
	}

	return ret;
}

static int process_one(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout)
{
	const struct nfcs_backend *be;
	struct nfcs_backend_event be_evt = {0};
	k_timepoint_t end;
	/* Read only where card emulation is built. */
	__maybe_unused enum nfcs_state state;
	bool manual;
	int ret;

	if ((stack == NULL) || (event == NULL)) {
		LOG_DBG("process: no stack or no event");
		return -EINVAL;
	}

	ret = nfcs_check_context(stack, true);
	if (ret != 0) {
		return ret;
	}

	ret = release_owed(stack);
	if (ret != 0) {
		return ret;
	}

	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		LOG_DBG("process: not started");
		return -EBUSY;
	}

	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		LOG_DBG("process: stopping");
		return -ECANCELED;
	}

	event->target = NULL;
	event->field_present = false;

	/* Read once: a stop may move the state on, and only a poll state has a backend to poll. */
	state = nfcs_state_get(stack);
	if (!nfcs_state_allows(stack, NFCS_CALL_PROCESS)) {
		LOG_DBG("process: refused in state %d", (int)state);
		return -EBUSY;
	}

#if defined(CONFIG_NFC_STACK_CE)
	if ((state == NFCS_STATE_LISTENING) || (state == NFCS_STATE_CE_ACTIVE)) {
		return process_listen(stack, event, timeout);
	}
#endif

	be = stack->backend;
	end = sys_timepoint_calc(timeout);
	manual = atomic_test_bit(&stack->flags, NFCS_FLAG_MANUAL);

	while (true) {
		ret = nfcs_backend_enter(stack);
		if (ret != 0) {
			return ret;
		}

		if (nfcs_state_get(stack) == NFCS_STATE_CANDIDATES) {
			/* The choice was not made: the backend drops the candidates below. */
			ret = nfcs_pump_set(stack, NFCS_STATE_DISCOVERING);
			if (ret != 0) {
				nfcs_backend_leave(stack, ret);
				return ret;
			}
		}

		ret = be->api->wait_event(be, &be_evt, sys_timepoint_timeout(end));

		if ((ret == 0) && (be_evt.type == NFCS_BE_EVT_DISCOVERED)) {
			if (be_evt.count == 0U) {
				LOG_DBG("discovered no candidates");
				nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, (uint32_t)be_evt.type);
				ret = -EIO;
			} else if (manual) {
				/* Inside the backend: no stop can finish before CANDIDATES is set.
				 */
				stack->cand_count = be_evt.count;
				ret = nfcs_pump_set(stack, NFCS_STATE_CANDIDATES);
			} else {
				ret = select_first(stack, be);
			}
		} else if ((ret == 0) && (be_evt.type == NFCS_BE_EVT_ACTIVATED)) {
			if (manual) {
				LOG_DBG("a target activated on its own in manual discovery");
				nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, (uint32_t)be_evt.type);
				ret = -EIO;
			} else {
				ret = set_active(stack, &be_evt);
			}
		} else {
			/* An error, or another event: handled below. */
		}

		nfcs_backend_leave(stack, ret);

		if (ret != 0) {
			return ret;
		}

		switch (be_evt.type) {
		case NFCS_BE_EVT_ACTIVATED:
			event->type = NFCS_EVT_TARGET_FOUND;
			event->target = &stack->target;
			LOG_DBG("target found, tech %d protocol %d", stack->target.tech,
				stack->target.protocol);
			return 0;
		case NFCS_BE_EVT_DISCOVERED:
			if (manual) {
				event->type = NFCS_EVT_TARGETS_FOUND;
				event->count = be_evt.count;
				LOG_DBG("%u targets found", (unsigned int)be_evt.count);
				return 0;
			}
			/* The first was selected; keep waiting for its activation. */
			break;
		case NFCS_BE_EVT_DEACTIVATED:
			/* Nothing to report yet; keep waiting. */
			break;
		default:
			LOG_DBG("unexpected backend event %d", be_evt.type);
			nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, (uint32_t)be_evt.type);
			return -EIO;
		}
	}
}

/* The stack whose target @p t is, when that target is active on it; else NULL. */
static const struct nfcs_stack *stack_of_target(const struct nfcs_target *t)
{
	const struct nfcs_stack *stack;

	if (t == NULL) {
		return NULL;
	}
	/* The target of an event is the stack's own (nfcs_process()); stack.h says so. */
	stack = CONTAINER_OF(t, struct nfcs_stack, target);
	/* The data is the active target's: legal in ACTIVE only (DISCOVERING has none). */
	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ||
	    (nfcs_state_get(stack) != NFCS_STATE_ACTIVE)) {
		return NULL;
	}

	return stack;
}

const struct nfcs_nfca_params *nfcs_target_nfca(const struct nfcs_target *t)
{
	const struct nfcs_stack *stack = stack_of_target(t);

	if ((stack == NULL) || (t->tech != NFCS_TECH_A)) {
		return NULL;
	}

	return &stack->nfca;
}

const struct nfcs_nfcb_params *nfcs_target_nfcb(const struct nfcs_target *t)
{
	const struct nfcs_stack *stack = stack_of_target(t);

	if ((stack == NULL) || (t->tech != NFCS_TECH_B)) {
		return NULL;
	}

	return &stack->nfcb;
}

const struct nfcs_iso_dep_params *nfcs_target_iso_dep(const struct nfcs_target *t)
{
	const struct nfcs_stack *stack = stack_of_target(t);

	if ((stack == NULL) || (t->protocol != NFCS_PROTO_ISO_DEP)) {
		return NULL;
	}

	return &stack->iso_dep;
}

const struct nfcs_vendor_params *nfcs_target_vendor(const struct nfcs_target *t)
{
	const struct nfcs_stack *stack = stack_of_target(t);

	if ((stack == NULL) || (t->protocol != NFCS_PROTO_VENDOR)) {
		return NULL;
	}

	return &stack->vendor;
}

#if !defined(CONFIG_NFC_STACK_CE)
int nfcs_ce_latency_attach(struct nfcs_stack *stack, struct nfcs_ce_latency *lat)
{
	ARG_UNUSED(stack);
	ARG_UNUSED(lat);

	return -ENOTSUP;
}
#endif
