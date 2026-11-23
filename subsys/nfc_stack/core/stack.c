/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Discovery and the stop protocol.
 *
 * Threads. The pump thread owns `state` and `target`. Two atomics are shared
 * with a thread that calls nfcs_stop(): `flags` and `in_backend`.
 *
 * Stopping. nfcs_stop() sets STOPPING, aborts the backend, and waits until
 * `in_backend` is zero before it calls the backend's stop op. A thread that
 * enters the backend increments `in_backend` first and reads the flags
 * second; nfcs_stop() sets the flag first and reads `in_backend` second. One
 * of the two therefore always sees the other, so the backend's stop op never
 * runs while another thread is inside the backend.
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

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

int nfcs_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
	const struct nfcs_backend *be;
	struct nfcs_backend_caps caps = {0};
	int ret;

	if ((stack == NULL) || (cfg == NULL)) {
		return -EINVAL;
	}

	if ((cfg->poll_techs == 0U) || ((cfg->poll_techs & ~NFCS_TECH_MASK) != 0U)) {
		return -EINVAL;
	}

	if (atomic_test_and_set_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		return -EALREADY;
	}

	be = stack->backend;

	ret = nfcs_backend_enter(stack);
	if (ret != 0) {
		goto fail;
	}

	ret = be->api->get_caps(be, &caps);
	if ((ret == 0) && ((cfg->poll_techs & ~caps.poll_techs) != 0U)) {
		ret = -ENOTSUP;
	}

	if (ret == 0) {
		ret = be->api->discovery_start(be, cfg);
	}

	nfcs_backend_leave(stack);

	if (ret != 0) {
		goto fail;
	}

	stack->state = NFCS_STATE_DISCOVERY;
	LOG_DBG("discovery started, poll techs 0x%x", cfg->poll_techs);

	return 0;

fail:
	/* A concurrent nfcs_stop() owns the flags once it has set STOPPING. */
	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		atomic_clear_bit(&stack->flags, NFCS_FLAG_STARTED);
	}

	return ret;
}

int nfcs_stop(struct nfcs_stack *stack)
{
	const struct nfcs_backend *be;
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

	be = stack->backend;
	be->api->abort(be);

	while (atomic_get(&stack->in_backend) != 0) {
		(void)k_sem_take(stack->idle, NFCS_STOP_POLL);
	}

	ret = be->api->stop(be);
	if (ret != 0) {
		LOG_ERR("backend stop failed (%d)", ret);
	}

	k_sem_reset(stack->idle);

	/* STARTED goes first, so no thread sees "started and not stopping". */
	atomic_clear_bit(&stack->flags, NFCS_FLAG_STARTED);
	atomic_clear_bit(&stack->flags, NFCS_FLAG_STOPPING);

	LOG_DBG("stopped");

	return ret;
}

int nfcs_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout)
{
	const struct nfcs_backend *be;
	struct nfcs_backend_event be_evt = {0};
	k_timepoint_t end;
	int ret;

	if ((stack == NULL) || (event == NULL)) {
		return -EINVAL;
	}

	if (!atomic_test_bit(&stack->flags, NFCS_FLAG_STARTED)) {
		return -EBUSY;
	}

	if (atomic_test_bit(&stack->flags, NFCS_FLAG_STOPPING)) {
		return -ECANCELED;
	}

	if (stack->state != NFCS_STATE_DISCOVERY) {
		return -EBUSY;
	}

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

		nfcs_backend_leave(stack);

		if (ret != 0) {
			return ret;
		}

		switch (be_evt.type) {
		case NFCS_BE_EVT_ACTIVATED:
			stack->target = be_evt.target;
			stack->state = NFCS_STATE_POLL_ACTIVE;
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
