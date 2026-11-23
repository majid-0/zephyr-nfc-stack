/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20 (SEL_RES of a Type 4A tag);
 *          NFC Forum NCI 2.0 section 8.3.3 (the controller runs ISO-DEP in Listen Mode)
 */

/*
 * Card emulation on a backend (ce.h): the controller answers collision
 * resolution, the activation and the ISO-DEP blocks itself, and the backend
 * hands the core one command APDU at a time (backend.h,
 * NFCS_BE_EVT_LISTEN_DATA). So only a Type 4 tag is served here, by its
 * NDEF Tag Application (ce/ce_t4t.h); ce/ce_isodep.c, the host's ISO-DEP
 * of a radio, is not used.
 *
 * It runs in the pump, between nfcs_backend_enter() and
 * nfcs_backend_leave(), as the poll path does: nfcs_stop() ends a wait with
 * the backend's abort and stops it with its stop op.
 *
 * The log module of card emulation is registered here: this file is built
 * whenever card emulation is.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/stack.h>

#include "backend.h"
#include "stack_priv.h"
#if defined(CONFIG_NFC_STACK_CE_T4T)
#include "ce_t4t.h"
#endif

LOG_MODULE_REGISTER(nfc_stack_ce, CONFIG_NFC_STACK_CE_LOG_LEVEL);

/* SEL_RES b7 and b6: 01b for a Type 4A tag. Digital 2.3 Table 20. */
#define SEL_RES_PROTOCOL GENMASK(6, 5)
#define SEL_RES_T4AT     BIT(5)

int nfcs_listen_be_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
	const struct nfcs_backend *be = stack->backend;
	const struct nfcs_ce_profile *p = cfg->listen;
	struct nfcs_backend_caps caps = {0};
	int ret;

	if (p->listen_a == NULL) {
		LOG_DBG("start: malformed profile");
		return -EINVAL;
	}
	if ((p->kind == NFCS_CE_T2T) || (p->kind == NFCS_CE_FRAME)) {
		LOG_DBG("start: a backend emulates a Type 4 tag only, not kind %d", (int)p->kind);
		return -ENOTSUP;
	}
	if (p->kind != NFCS_CE_T4T) {
		return -EINVAL;
	}
	if (!IS_ENABLED(CONFIG_NFC_STACK_CE_T4T) || (p->t4t == NULL)) {
		return -ENOTSUP;
	}
	if (((p->listen_a->sel_res & SEL_RES_PROTOCOL) != SEL_RES_T4AT) || (p->msg_len == NULL) ||
	    (p->mem == NULL)) {
		LOG_DBG("start: malformed Type 4 profile");
		return -EINVAL;
	}
	ret = be->api->get_caps(be, &caps);
	if (ret != 0) {
		return ret;
	}
	if ((caps.listen_techs & NFCS_TECH_BIT(NFCS_TECH_A)) == 0U) {
		LOG_DBG("start: the backend does not listen");
		return -ENOTSUP;
	}
#if defined(CONFIG_NFC_STACK_CE_T4T)
	ret = nfcs_ce_t4t_start(p);
	if (ret != 0) {
		return ret;
	}
#endif
	ret = be->api->discovery_start(be, cfg);
	if (ret != 0) {
		LOG_DBG("start: backend listen: %d", ret);
		return ret;
	}
	stack->ce.profile = p;
	LOG_DBG("emulating a Type 4 tag on the backend");
	return 0;
}

#if defined(CONFIG_NFC_STACK_CE_T4T)
/* One command APDU, answered. 1 when it was an NDEF write, 0, or an error. */
static int on_command(struct nfcs_stack *stack, const struct nfcs_backend_event *evt,
		      k_timepoint_t end)
{
	const struct nfcs_backend *be = stack->backend;
	const struct nfcs_ce_profile *p = stack->ce.profile;
	bool written = false;
	size_t len;
	int ret;

	len = nfcs_ce_t4t_apdu(p, MIN(evt->rx_len, sizeof(p->t4t->apdu)), evt->rx_overflow,
			       &written);
	ret = be->api->send(be, p->t4t->apdu, len, sys_timepoint_timeout(end));
	if (ret != 0) {
		LOG_DBG("send: %d", ret);
		return ret;
	}
	return written ? 1 : 0;
}
#endif

int nfcs_listen_be_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout)
{
#if defined(CONFIG_NFC_STACK_CE_T4T)
	const struct nfcs_backend *be = stack->backend;
	const struct nfcs_ce_profile *p = stack->ce.profile;
	const k_timepoint_t end = sys_timepoint_calc(timeout);
	struct nfcs_backend_event evt;
	int ret;

	while (true) {
		evt = (struct nfcs_backend_event){
			.rx = p->t4t->apdu,
			.rx_cap = sizeof(p->t4t->apdu),
		};
		ret = be->api->wait_event(be, &evt, sys_timepoint_timeout(end));
		if (ret != 0) {
			if (ret != -EAGAIN) {
				LOG_DBG("wait: %d", ret);
			}
			return ret;
		}
		switch (evt.type) {
		case NFCS_BE_EVT_LISTEN_ACTIVATED:
			nfcs_ce_t4t_reset(p);
			event->type = NFCS_EVT_CE_ACTIVATED;
			LOG_DBG("activated");
			return 0;
		case NFCS_BE_EVT_DEACTIVATED:
			event->type = NFCS_EVT_CE_DEACTIVATED;
			LOG_DBG("deactivated");
			return 0;
		case NFCS_BE_EVT_LISTEN_DATA:
			ret = on_command(stack, &evt, end);
			if (ret == -ENOTCONN) {
				/* The reader left before the answer. */
				event->type = NFCS_EVT_CE_DEACTIVATED;
				return 0;
			}
			if (ret < 0) {
				return ret;
			}
			if (ret > 0) {
				event->type = NFCS_EVT_CE_NDEF_WRITTEN;
				LOG_DBG("t4t: NDEF file written");
				return 0;
			}
			break;
		default:
			LOG_ERR("unexpected listen event %d", (int)evt.type);
			return -EIO;
		}
	}
#else
	ARG_UNUSED(stack);
	ARG_UNUSED(event);
	ARG_UNUSED(timeout);
	/* No profile starts without CONFIG_NFC_STACK_CE_T4T (nfcs_listen_be_start()). */
	return -EIO;
#endif
}
