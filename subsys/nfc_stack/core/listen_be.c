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
 * NFCS_BE_EVT_LISTEN_DATA). So only ISO-DEP cards are served here: a Type 4
 * tag, by its NDEF Tag Application (ce/ce_t4t.h), and an APDU profile on
 * NFC-A or NFC-B, by its handler, each on a backend that listens on the
 * profile's technology (backend.h, listen_techs); ce/ce_isodep.c, the host's
 * ISO-DEP of a radio, is not used.
 *
 * It runs in the pump, between nfcs_backend_enter() and
 * nfcs_backend_leave(), as the poll path does: nfcs_stop() ends a wait with
 * the backend's abort and stops it with its stop op.
 *
 * The stack's state follows activation and deactivation through
 * nfcs_state_set(): CE_ACTIVE once a reader activates the card, LISTENING
 * once it leaves.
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
#include "ce_engine.h"
#include "stack_priv.h"

/* Wrong length: no further indication. ISO/IEC 7816-4 section 5.6, Table 6. */
#define SW_WRONG_LENGTH_1 0x67U
#define SW_WRONG_LENGTH_2 0x00U

LOG_MODULE_REGISTER(nfcs_l4_ce, CONFIG_NFC_STACK_CE_LOG_LEVEL);

/* SEL_RES b7 and b6: 01b for a Type 4A tag. Digital 2.3 Table 20. */
#define SEL_RES_PROTOCOL GENMASK(6, 5)
#define SEL_RES_T4AT     BIT(5)

int nfcs_listen_be_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg)
{
	const struct nfcs_backend *be = stack->backend;
	const struct nfcs_ce_profile *p = cfg->listen;
	struct nfcs_backend_caps caps = {0};
	int ret;

	if ((p->kind != NFCS_CE_T4T) && (p->kind != NFCS_CE_APDU)) {
		LOG_DBG("start: a backend emulates ISO-DEP cards only, not kind %d", (int)p->kind);
		return ((p->kind == NFCS_CE_T2T) || (p->kind == NFCS_CE_FRAME) ||
			(p->kind == NFCS_CE_RAW_A))
			       ? -ENOTSUP
			       : -EINVAL;
	}
	if (p->kind == NFCS_CE_APDU) {
		uint8_t ta1;
		const uint8_t *hist;
		size_t hist_len;

		if ((p->apdu_fn == NULL) || (nfcs_ce_ats_of(p, &ta1, &hist, &hist_len) != 0) ||
		    ((p->tech == (uint8_t)NFCS_TECH_B) &&
		     ((p->listen_b == NULL) || (nfcs_ce_listen_b_check(p->listen_b, true) != 0)))) {
			LOG_DBG("start: malformed APDU profile");
			return -EINVAL;
		}
		if (!IS_ENABLED(CONFIG_NFC_STACK_CE_APDU) || (p->apdu == NULL) ||
		    ((p->tech != (uint8_t)NFCS_TECH_A) && (p->tech != (uint8_t)NFCS_TECH_B))) {
			LOG_DBG("start: APDU card on technology %u not served", p->tech);
			return -ENOTSUP;
		}
	}
	if ((p->tech == (uint8_t)NFCS_TECH_A) && (p->listen_a == NULL)) {
		LOG_DBG("start: malformed profile");
		return -EINVAL;
	}
	if ((p->kind == NFCS_CE_T4T) &&
	    (!IS_ENABLED(CONFIG_NFC_STACK_CE_T4T) || (p->t4t == NULL))) {
		LOG_DBG("start: Type 4 tag emulation is not built or the profile has no tag");
		return -ENOTSUP;
	}
	if (((p->tech == (uint8_t)NFCS_TECH_A) &&
	     ((p->listen_a->sel_res & SEL_RES_PROTOCOL) != SEL_RES_T4AT)) ||
	    ((p->kind == NFCS_CE_T4T) && ((p->msg_len == NULL) || (p->mem == NULL)))) {
		LOG_DBG("start: malformed ISO-DEP profile");
		return -EINVAL;
	}
	ret = be->api->get_caps(be, &caps);
	if (ret != 0) {
		LOG_DBG("start: backend capabilities: %d", ret);
		return ret;
	}
	if ((caps.listen_techs & NFCS_TECH_BIT((enum nfcs_tech)p->tech)) == 0U) {
		LOG_DBG("start: the backend does not listen on technology %u", p->tech);
		return -ENOTSUP;
	}
#if defined(CONFIG_NFC_STACK_CE_T4T)
	if (p->kind == NFCS_CE_T4T) {
		ret = nfcs_ce_t4t_start(p);
		if (ret != 0) {
			LOG_DBG("start: Type 4 tag: %d", ret);
			return ret;
		}
	}
#endif
	ret = be->api->discovery_start(be, cfg);
	if (ret != 0) {
		LOG_DBG("start: backend listen: %d", ret);
		return ret;
	}
	stack->ce.profile = p;
	LOG_DBG("emulating kind %d on the backend", (int)p->kind);
	return 0;
}

int nfcs_ce_latency_attach(struct nfcs_stack *stack, struct nfcs_ce_latency *lat)
{
	if ((stack == NULL) ||
	    ((lat != NULL) && (lat->samples == NULL) && (lat->samples_cap != 0U))) {
		LOG_DBG("latency: no stack, or samples missing for a capacity");
		return -EINVAL;
	}
	if (lat != NULL) {
		lat->count = 0U;
		lat->missed = 0U;
		lat->min_us = 0U;
		lat->max_us = 0U;
		lat->sum_us = 0U;
		lat->last_us = 0U;
	}
	stack->ce.latency = lat;
	return 0;
}

void nfcs_listen_latency_sent(struct nfcs_stack *stack, uint32_t us)
{
	struct nfcs_ce_latency *lat = stack->ce.latency;

	if (lat == NULL) {
		return;
	}
	if ((lat->samples != NULL) && (lat->samples_cap != 0U)) {
		lat->samples[lat->count % lat->samples_cap] = us;
	}
	lat->min_us = ((lat->count == 0U) || (us < lat->min_us)) ? us : lat->min_us;
	lat->max_us = MAX(lat->max_us, us);
	lat->sum_us += us;
	lat->last_us = us;
	lat->count++;
}

void nfcs_listen_latency_missed(struct nfcs_stack *stack)
{
	if (stack->ce.latency != NULL) {
		stack->ce.latency->missed++;
	}
}

#if defined(CONFIG_NFC_STACK_CE_ISODEP)
/* The command buffer of an ISO-DEP profile, and its size. */
static uint8_t *cmd_buf(const struct nfcs_ce_profile *p, size_t *cap)
{
#if defined(CONFIG_NFC_STACK_CE_APDU)
	if (p->kind == NFCS_CE_APDU) {
		*cap = sizeof(p->apdu->cmd);
		return p->apdu->cmd;
	}
#endif
#if defined(CONFIG_NFC_STACK_CE_T4T)
	*cap = sizeof(p->t4t->apdu);
	return p->t4t->apdu;
#else
	*cap = 0U;
	return NULL;
#endif
}

/*
 * The response to one command: at *rsp, *len bytes; false for none. Sets
 * *written for an NDEF write of a Type 4 tag.
 */
static bool response(const struct nfcs_ce_profile *p, const struct nfcs_backend_event *evt,
		     const uint8_t **rsp, size_t *len, bool *written)
{
#if defined(CONFIG_NFC_STACK_CE_APDU)
	if (p->kind == NFCS_CE_APDU) {
		enum nfcs_ce_action action = NFCS_CE_SEND;
		size_t n = 2U;

		if (evt->rx_overflow) {
			/* Longer than the buffer: 6700h without the handler (ce.h). */
			p->apdu->rsp[0] = SW_WRONG_LENGTH_1;
			p->apdu->rsp[1] = SW_WRONG_LENGTH_2;
		} else {
			n = 0U;
			action = p->apdu_fn(p->user, p->apdu->cmd, evt->rx_len, p->apdu->rsp,
					    sizeof(p->apdu->rsp), &n);
		}
		*rsp = p->apdu->rsp;
		*len = n;
		if ((action != NFCS_CE_SEND) || (n > sizeof(p->apdu->rsp))) {
			/* The controller keeps the link: nothing is sent (ce.h, Controller). */
			LOG_DBG("handler action %d, %zu bytes: nothing sent", (int)action, n);
			return false;
		}
		return true;
	}
#endif
#if defined(CONFIG_NFC_STACK_CE_T4T)
	*len = nfcs_ce_t4t_apdu(p, MIN(evt->rx_len, sizeof(p->t4t->apdu)), evt->rx_overflow,
				written);
	*rsp = p->t4t->apdu;
	return true;
#else
	ARG_UNUSED(evt);
	ARG_UNUSED(rsp);
	ARG_UNUSED(len);
	ARG_UNUSED(written);
	return false;
#endif
}

/* One command APDU, answered. 1 when it was an NDEF write, 0, or an error. */
static int on_command(struct nfcs_stack *stack, const struct nfcs_backend_event *evt,
		      k_timepoint_t end, uint32_t t0)
{
	const struct nfcs_backend *be = stack->backend;
	const struct nfcs_ce_profile *p = stack->ce.profile;
	const uint8_t *rsp = NULL;
	bool written = false;
	size_t len = 0U;
	uint32_t us;
	int ret;

	if (!response(p, evt, &rsp, &len, &written)) {
		return 0;
	}
	us = k_cyc_to_us_floor32(k_cycle_get_32() - t0);
	ret = be->api->send(be, rsp, len, sys_timepoint_timeout(end));
	if (ret != 0) {
		LOG_DBG("send: %d", ret);
		return ret;
	}
	nfcs_listen_latency_sent(stack, us);
	return written ? 1 : 0;
}
#endif

int nfcs_listen_be_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout)
{
#if defined(CONFIG_NFC_STACK_CE_ISODEP)
	const struct nfcs_backend *be = stack->backend;
	const struct nfcs_ce_profile *p = stack->ce.profile;
	const k_timepoint_t end = sys_timepoint_calc(timeout);
	struct nfcs_backend_event evt;
	size_t cap = 0U;
	uint8_t *buf = cmd_buf(p, &cap);
	uint32_t t0;
	int ret;

	while (true) {
		evt = (struct nfcs_backend_event){
			.rx = buf,
			.rx_cap = cap,
		};
		ret = be->api->wait_event(be, &evt, sys_timepoint_timeout(end));
		t0 = k_cycle_get_32();
		if (ret != 0) {
			if (ret != -EAGAIN) {
				LOG_DBG("wait: %d", ret);
			}
			return ret;
		}
		switch (evt.type) {
		case NFCS_BE_EVT_LISTEN_ACTIVATED:
			ret = nfcs_pump_set(stack, NFCS_STATE_CE_ACTIVE);
			if (ret != 0) {
				return ret;
			}
#if defined(CONFIG_NFC_STACK_CE_T4T)
			if (p->kind == NFCS_CE_T4T) {
				nfcs_ce_t4t_reset(p);
			}
#endif
			event->type = NFCS_EVT_CE_ACTIVATED;
			LOG_DBG("activated");
			return 0;
		case NFCS_BE_EVT_DEACTIVATED:
			ret = nfcs_pump_set(stack, NFCS_STATE_LISTENING);
			if (ret != 0) {
				return ret;
			}
			event->type = NFCS_EVT_CE_DEACTIVATED;
			LOG_DBG("deactivated");
			return 0;
		case NFCS_BE_EVT_LISTEN_DATA:
			ret = on_command(stack, &evt, end, t0);
			if (ret == -ENOTCONN) {
				/* The reader left before the answer. */
				ret = nfcs_pump_set(stack, NFCS_STATE_LISTENING);
				if (ret != 0) {
					return ret;
				}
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
			LOG_DBG("unexpected listen event %d", (int)evt.type);
			nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, (uint32_t)evt.type);
			return -EIO;
		}
	}
#else
	ARG_UNUSED(event);
	ARG_UNUSED(timeout);
	/* No profile starts without an ISO-DEP kind built (nfcs_listen_be_start()). */
	LOG_DBG("process: no ISO-DEP kind is built, nothing can be listening");
	nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, 0U);
	return -EIO;
#endif
}
