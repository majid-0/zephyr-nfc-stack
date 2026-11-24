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
 * Two kinds of stack. One on a backend polls (the backend's ops). One on a
 * radio of rf.h emulates a card (core/listen.c): there the pump holds the
 * radio's claim. A pump blocked in the stack stops the listener and
 * releases the radio itself once the abort ends its wait; once no thread is
 * inside the stack, the stopping thread does it, taking the claim from the
 * idle pump (rf.h, Run context; stack.h, nfcs_stop()).
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#include "stack_priv.h"

LOG_MODULE_REGISTER(nfc_stack, CONFIG_NFC_STACK_LOG_LEVEL);

/* How often nfcs_stop() re-reads `in_backend` if a wake-up is missed. */
#define NFCS_STOP_POLL K_MSEC(10)

int nfcs_backend_enter(struct nfcs_stack *stack)
{
	if (atomic_inc(&stack->in_backend) != 0) {
		(void)atomic_dec(&stack->in_backend);
		LOG_ERR("a second thread entered the stack");
		return -EBUSY;
	}

	if (!nfcs_is_running(stack)) {
		nfcs_backend_leave(stack);
		return -ECANCELED;
	}

	return 0;
}

void nfcs_backend_leave(struct nfcs_stack *stack)
{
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
 * progress on it, which the stop protocol rules out) left it claimed:
 * release it now, from the pump. Only while the stack is not started.
 */
static void release_owed(struct nfcs_stack *stack)
{
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_RF_CLAIMED) &&
	    !atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) &&
	    (stack->ce.pump == k_current_get())) {
		LOG_DBG("releasing the radio a stop left claimed");
		(void)nfcs_listen_release(stack);
	}
}
#endif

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

	if (stack->backend != NULL) {
		/* The controller runs the protocol: the backend's listen side. */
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

int nfcs_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
	int ret;

	if ((stack == NULL) || (cfg == NULL)) {
		return -EINVAL;
	}

	if (((cfg->poll_techs & ~NFCS_TECH_MASK) != 0U) ||
	    ((cfg->poll_techs == 0U) && (cfg->listen == NULL))) {
		return -EINVAL;
	}

	if ((cfg->poll_techs != 0U) && (cfg->listen != NULL)) {
		LOG_DBG("start: poll and listen at once is not built");
		return -ENOTSUP;
	}

#if defined(NFCS_CE_RADIO)
	release_owed(stack);
#endif

	/* FAULT and STOPPING are started states: the call is -EALREADY there. */
	if (!nfcs_state_allows(stack, NFCS_CALL_START)) {
		return -EALREADY;
	}

	if (atomic_test_and_set_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		return -EALREADY;
	}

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

	nfcs_backend_leave(stack);

	if (ret != 0) {
		goto fail;
	}

	return 0;

fail:
	/* A concurrent nfcs_stop() owns the flags once it has set STOPPING. */
	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		atomic_clear_bit(&stack->flags, NFCS_FLAG_STARTED);
	}

	return ret;
}

static void abort_all(struct nfcs_stack *stack)
{
	if (stack->backend != NULL) {
		stack->backend->api->abort(stack->backend);
	} else {
#if defined(NFCS_CE_RADIO)
		/* A stack on a radio runs only with card emulation built. */
		nfcs_rf_abort(stack->rf);
#endif
	}
}

static int stop_idle(struct nfcs_stack *stack)
{
	if (stack->backend != NULL) {
		return stack->backend->api->stop(stack->backend);
	}
#if defined(NFCS_CE_RADIO)
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_RF_CLAIMED)) {
		/* No thread is inside the stack: any thread may release (rf.h). */
		int ret = nfcs_listen_release(stack);

		if (ret == -EBUSY) {
			LOG_DBG("stop: the pump releases the radio at its next call");
			ret = 0;
		}
		return ret;
	}
#endif
	return 0;
}

int nfcs_stop(struct nfcs_stack *stack)
{
	int ret;

	if (stack == NULL) {
		return -EINVAL;
	}

	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		return -EALREADY;
	}

	if (atomic_test_and_set_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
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
		LOG_ERR("backend stop failed (%d)", ret);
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
	if (stack->backend != NULL) {
		ret = nfcs_listen_be_process(stack, event, timeout);
		nfcs_backend_leave(stack);
		return ret;
	}
#if defined(NFCS_CE_RADIO)
	ret = nfcs_listen_process(stack, event, timeout);
	if ((ret == -ECANCELED) && atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		/* Released here, by the pump, before nfcs_stop() can go on. */
		(void)nfcs_listen_release(stack);
	}
#endif
	nfcs_backend_leave(stack);
	return ret;
}
#endif

int nfcs_set_event_cb(struct nfcs_stack *stack, nfcs_event_cb cb, void *user)
{
	if (stack == NULL) {
		return -EINVAL;
	}
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ||
	    !nfcs_state_allows(stack, NFCS_CALL_CONFIG)) {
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
		return -EINVAL;
	}
	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ||
	    !nfcs_state_allows(stack, NFCS_CALL_CONFIG)) {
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
	int ret;

	if ((stack == NULL) || (event == NULL)) {
		return -EINVAL;
	}

#if defined(NFCS_CE_RADIO)
	release_owed(stack);
#endif

	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		return -EBUSY;
	}

	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		return -ECANCELED;
	}

	event->target = NULL;
	event->field_present = false;

	/* Read once: a stop may move the state on, and only a poll state has a backend to poll. */
	state = nfcs_state_get(stack);
	if (!nfcs_state_allows(stack, NFCS_CALL_PROCESS)) {
		return -EBUSY;
	}

#if defined(CONFIG_NFC_STACK_CE)
	if ((state == NFCS_STATE_LISTENING) || (state == NFCS_STATE_CE_ACTIVE)) {
		return process_listen(stack, event, timeout);
	}
#endif

	be = stack->backend;
	end = sys_timepoint_calc(timeout);

	while (true) {
		ret = nfcs_backend_enter(stack);
		if (ret != 0) {
			return ret;
		}

		ret = be->api->wait_event(be, &be_evt, sys_timepoint_timeout(end));

		if ((ret == 0) && (be_evt.type == NFCS_BE_EVT_DISCOVERED)) {
			/* Several targets answered: take the first. */
			ret = (be_evt.count > 0U) ? be->api->select(be, 0U) : -EIO;
		}

		if ((ret == 0) && (be_evt.type == NFCS_BE_EVT_ACTIVATED)) {
			/* Inside the backend: no stop can finish before ACTIVE is set. */
			ret = nfcs_pump_set(stack, NFCS_STATE_ACTIVE);
			if (ret == 0) {
				stack->target = be_evt.target;
				stack->nfca = be_evt.nfca;
				stack->iso_dep = be_evt.iso_dep;
				stack->vendor = be_evt.vendor;
			}
		}

		nfcs_backend_leave(stack);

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
		case NFCS_BE_EVT_DEACTIVATED:
			/* Nothing to report yet; keep waiting. */
			break;
		default:
			LOG_ERR("unexpected backend event %d", be_evt.type);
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
	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED) ||
	    !nfcs_state_allows(stack, NFCS_CALL_RW)) {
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
