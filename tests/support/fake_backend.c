/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>

#include "fake_backend.h"

/* What a reset lists: one Type 2 target, so a core that picks candidate 0 has one. */
static const struct nfcs_candidate default_cand = {
	.tech = NFCS_TECH_A,
	.protocols = (uint8_t)BIT(NFCS_PROTO_T2T),
};

void fake_backend_reset(struct fake_backend *fake)
{
	memset(fake, 0, sizeof(*fake));
	fake->cands = &default_cand;
	fake->cand_count = 1U;
	fake->caps.poll_techs = NFCS_TECH_MASK;
	fake->caps.max_xfer = 256U;
	fake->caps.max_targets = 2U;
	k_sem_init(&fake->wake, 0, 1);
}

static int fake_get_caps(const struct nfcs_backend *be, struct nfcs_backend_caps *caps)
{
	const struct fake_backend *fake = be->data;

	*caps = fake->caps;

	return 0;
}

static int fake_discovery_start(const struct nfcs_backend *be, const struct nfcs_discovery_cfg *cfg)
{
	struct fake_backend *fake = be->data;

	fake->discovery_starts++;
	fake->last_poll_techs = cfg->poll_techs;
	fake->discovery_flags = cfg->flags;

	return fake->discovery_start_ret;
}

static int fake_wait_event(const struct nfcs_backend *be, struct nfcs_backend_event *evt,
			   k_timeout_t timeout)
{
	struct fake_backend *fake = be->data;
	int ret;

	(void)atomic_inc(&fake->inside);

	if (atomic_get(&fake->aborted) != 0) {
		ret = -ECANCELED;
	} else if (fake->next_event < fake->event_count) {
		const struct nfcs_backend_event *next = &fake->events[fake->next_event];

		fake->next_event++;
		evt->type = next->type;
		evt->count = next->count;
		evt->target = next->target;
		evt->vendor = next->vendor;
		evt->nfcb = next->nfcb;
		evt->rx_len = 0U;
		ret = 0;
	} else if (k_sem_take(&fake->wake, timeout) == 0) {
		ret = -ECANCELED;
	} else {
		ret = -EAGAIN;
	}

	(void)atomic_dec(&fake->inside);

	return ret;
}

static int fake_candidates(const struct nfcs_backend *be, struct nfcs_candidate *out, uint8_t cap,
			   uint8_t *count)
{
	const struct fake_backend *fake = be->data;

	if ((fake->cands == NULL) || (fake->cand_count == 0U)) {
		return -EBUSY;
	}

	for (uint8_t i = 0U; (i < cap) && (i < fake->cand_count); i++) {
		out[i] = fake->cands[i];
	}
	*count = fake->cand_count;

	return 0;
}

static int fake_select(const struct nfcs_backend *be, uint8_t index, enum nfcs_protocol protocol)
{
	struct fake_backend *fake = be->data;

	fake->selects++;
	fake->last_select = index;
	fake->last_select_protocol = protocol;

	if (fake->select_ret != 0) {
		return fake->select_ret;
	}
	/* Like a backend: a candidate that is not listed, or a protocol it does not offer. */
	if ((index >= fake->cand_count) ||
	    ((fake->cands[index].protocols & (uint8_t)BIT(protocol)) == 0U)) {
		return -EINVAL;
	}

	return 0;
}

static int fake_exchange(const struct nfcs_backend *be, struct nfcs_xfer *xfer)
{
	struct fake_backend *fake = be->data;

	fake->exchanges++;

	if (fake->exchange_fn != NULL) {
		return fake->exchange_fn(fake->exchange_ctx, xfer);
	}

	if (fake->script == NULL) {
		return -EIO;
	}

	return nfcs_script_exchange(fake->script, xfer);
}

static int fake_send(const struct nfcs_backend *be, const uint8_t *tx, size_t tx_len,
		     k_timeout_t timeout)
{
	ARG_UNUSED(be);
	ARG_UNUSED(tx);
	ARG_UNUSED(tx_len);
	ARG_UNUSED(timeout);

	return -ENOTSUP;
}

static int fake_deactivate(const struct nfcs_backend *be, enum nfcs_release mode)
{
	struct fake_backend *fake = be->data;

	fake->deactivates++;
	fake->last_release = mode;

	return fake->deactivate_ret;
}

static int fake_presence(const struct nfcs_backend *be)
{
	const struct fake_backend *fake = be->data;

	return fake->presence_ret;
}

static void fake_abort(const struct nfcs_backend *be)
{
	struct fake_backend *fake = be->data;

	fake->aborts++;
	atomic_set(&fake->aborted, 1);
	k_sem_give(&fake->wake);
}

static int fake_stop(const struct nfcs_backend *be)
{
	struct fake_backend *fake = be->data;

	if (fake->stop_gate != NULL) {
		(void)k_sem_take(fake->stop_gate, K_FOREVER);
	}

	fake->stops++;
	if (atomic_get(&fake->inside) != 0) {
		fake->stops_while_busy++;
	}
	atomic_set(&fake->aborted, 0);
	k_sem_reset(&fake->wake);

	return fake->stop_ret;
}

const struct nfcs_backend_api fake_backend_api = {
	.get_caps = fake_get_caps,
	.discovery_start = fake_discovery_start,
	.wait_event = fake_wait_event,
	.select = fake_select,
	.candidates = fake_candidates,
	.exchange = fake_exchange,
	.send = fake_send,
	.deactivate = fake_deactivate,
	.presence = fake_presence,
	.abort = fake_abort,
	.stop = fake_stop,
};
