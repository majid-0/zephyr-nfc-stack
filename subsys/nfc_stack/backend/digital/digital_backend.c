/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 7.1, 9.1 to 9.6 and Appendix C;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6, 12, 14 and 16;
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.3 (Table 5) and Appendix D;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.8.3.3 (SECTOR SELECT packet 2)
 */

/*
 * The digital backend: the ops of struct nfcs_backend_api, the poll and the
 * sleep list. The contract, the states and the poll's steps are in
 * digital_backend.h; the step numbers below are the ones given there.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#include "activity_nfca.h"
#include "backend.h"
#include "digital_backend.h"
#include "digital_isodep.h"
#include "digital_nfca.h"
#include "digital_t2t.h"
#include "digital_trace.h"

LOG_MODULE_REGISTER(nfc_stack_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

BUILD_ASSERT(NFCS_TARGET_ID_MAX >= NFCS_DIG_NFCA_NFCID1_MAX,
	     "a target's id must hold a triple-size NFCID1");
BUILD_ASSERT(NFCS_ACT_NFCA_DEVICES_LIMIT <= 8U, "the sleep list's mask is 8 bits");
BUILD_ASSERT(SIZEOF_FIELD(struct nfcs_digital_data, buf) >= NFCS_DIG_ISODEP_BUF_SIZE,
	     "the exchange buffer holds the two blocks of an ISO-DEP frame");
BUILD_ASSERT(NFCS_DIGITAL_MAX_XFER == NFCS_DIG_ISODEP_MAX_XFER,
	     "caps.max_xfer is the max_xfer of every protocol");

/* Wait between polls once a poll found nothing or a target was released. */
#define POLL_GAP_US                                                                                \
	MAX((uint64_t)CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS * 1000U,                             \
	    (uint64_t)NFCS_ACT_FIELD_OFF_US)

static const char *const state_name[] = {
	[NFCS_DIGITAL_IDLE] = "IDLE",
	[NFCS_DIGITAL_POLLING] = "POLLING",
	[NFCS_DIGITAL_CANDIDATES] = "CANDIDATES",
	[NFCS_DIGITAL_SELECTED] = "SELECTED",
	[NFCS_DIGITAL_ACTIVE] = "ACTIVE",
};

static void set_state(struct nfcs_digital_data *data, enum nfcs_digital_state state,
		      const char *why)
{
	LOG_DBG("%s -> %s: %s", state_name[data->state], state_name[state], why);
	data->state = (uint8_t)state;
}

/*
 * The time point at least @p us from now. A time point counts whole ticks
 * from the tick now running, which may have begun up to one tick ago; one
 * tick more keeps the whole wait, as tFIELD_OFF and GT_A need.
 */
static k_timepoint_t after_us(uint64_t us)
{
	return sys_timepoint_calc(K_TICKS(k_us_to_ticks_ceil64(us) + 1));
}

/* Sleep on @c wake until @p until. 0 at @p until, -ECANCELED on a cancel. */
static int sleep_until(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		       k_timepoint_t until)
{
	while (atomic_get(&data->cancelled) == 0) {
		if (sys_timepoint_expired(until)) {
			return 0;
		}
		(void)k_sem_take(cfg->wake, sys_timepoint_timeout(until));
	}

	LOG_DBG("sleep ended: cancelled");

	return -ECANCELED;
}

/*
 * Switch the field off and note when it may go on again: tFIELD_OFF later
 * (Activity 2.3 Req 7.1.1.1). Noted on a failure too, as the field may be off.
 */
static int field_off(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data)
{
	int err = st25r3916_field_off(cfg->chip);

	nfcs_digital_trace_field(cfg->chip, false, state_name[data->state], err);
	data->field_on_ok = after_us(NFCS_ACT_FIELD_OFF_US);
	if (err != 0) {
		LOG_DBG("field off failed (%d)", err);
	}

	return err;
}

/*
 * Release the reference. On a failed suspend Zephyr puts the usage count
 * back (subsys/pm/device_runtime.c, runtime_suspend()), so the reference is
 * still ours and pm_held stays set; -EALREADY means Zephyr counted none.
 * 0 or -EIO.
 */
static int put_ref(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data)
{
	int err = pm_device_runtime_put(cfg->chip);

	if (err == 0) {
		data->pm_held = false;
		LOG_DBG("reference released");
		return 0;
	}

	if (err == -EALREADY) {
		data->pm_held = false;
		LOG_DBG("runtime PM put: no reference was counted (%d)", err);
	} else {
		LOG_DBG("runtime PM put failed (%d), reference still held", err);
	}

	return -EIO;
}

/* Field off and the reference released, both attempted. 0 or -EIO. */
static int release_chip(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data)
{
	int ret = 0;

	if (!data->pm_held) {
		return 0;
	}

	if (field_off(cfg, data) != 0) {
		ret = -EIO;
	}

	if (put_ref(cfg, data) != 0) {
		ret = -EIO;
	}

	return ret;
}

/* Devices dropped, POLLING, the next poll @p gap_us from now. */
static void to_polling(struct nfcs_digital_data *data, const char *why, uint64_t gap_us)
{
	data->count = 0U;
	data->index = 0U;
	set_state(data, NFCS_DIGITAL_POLLING, why);
	data->next_poll = after_us(gap_us);
}

/*
 * The end of a poll, or of candidates, that gives no event: field off, put,
 * POLLING, next poll after the gap. 0, or -EIO if the chip did not follow
 * (then the next poll comes after tFIELD_OFF).
 */
static int found_nothing(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
			 const char *why)
{
	int ret = release_chip(cfg, data);

	to_polling(data, why, (ret == 0) ? POLL_GAP_US : NFCS_ACT_FIELD_OFF_US);

	return ret;
}

/* found_nothing() for a poll: -EAGAIN, or -EIO if the chip did not follow. */
static int no_event(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		    const char *why)
{
	return (found_nothing(cfg, data, why) == 0) ? -EAGAIN : -EIO;
}

/* The chip misbehaved: release what can be released; POLLING; -EIO. */
static int chip_error(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		      const char *what, int err)
{
	LOG_DBG("%s failed (%d): chip error", what, err);
	(void)release_chip(cfg, data);
	to_polling(data, "chip error", NFCS_ACT_FIELD_OFF_US);

	return -EIO;
}

/*
 * A device the backend treats as ISO-DEP: its SEL_RES says so and the build
 * has ISO-DEP. A macro, not a function, so that without
 * CONFIG_NFC_STACK_DIGITAL_ISODEP every `if (IS_ISODEP(...))` is `if (0 && ...)`
 * where it stands, which the compiler drops at every optimisation level, -O0
 * included; the calls into digital_isodep.c, which is then not built, go with
 * it.
 */
#define IS_ISODEP(dev)                                                                             \
	(IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) && nfcs_dig_isodep_sel_res((dev)->sel_res))

static void fill_activated(struct nfcs_backend_event *evt, const struct nfcs_act_nfca_device *dev,
			   const struct nfcs_dig_isodep *isodep)
{
	evt->type = NFCS_BE_EVT_ACTIVATED;
	memset(&evt->target, 0, sizeof(evt->target));
	memset(&evt->iso_dep, 0, sizeof(evt->iso_dep));
	evt->target.tech = NFCS_TECH_A;
	/* SENS_RES from collision resolution, SEL_RES from the activation. */
	memcpy(evt->nfca.sens_res, dev->sens_res, sizeof(evt->nfca.sens_res));
	evt->nfca.sel_res = dev->sel_res;
	if (IS_ISODEP(dev)) {
		evt->target.protocol = NFCS_PROTO_ISO_DEP;
		evt->target.max_xfer = NFCS_DIG_ISODEP_MAX_XFER;
		memcpy(evt->iso_dep.ats, isodep->ats, isodep->ats_len);
		evt->iso_dep.ats_len = isodep->ats_len;
	} else {
		evt->target.protocol = NFCS_PROTO_T2T;
		evt->target.max_xfer = NFCS_DIGITAL_MAX_XFER;
	}
	memcpy(evt->target.id, dev->nfcid1, dev->nfcid1_len);
	evt->target.id_len = dev->nfcid1_len;
}

/*
 * Activate devs[@p i], and for an ISO-DEP device send RATS; on 0 it becomes
 * devs[0], the only device, and the backend ACTIVE with an ACTIVATED event.
 * An air error in either is a poll that found nothing (-EAGAIN). 0, -EAGAIN,
 * -EIO or -ECANCELED.
 */
static int activate(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		    uint8_t i, struct nfcs_backend_event *evt, const char *why)
{
	int ret;

	ret = nfcs_act_nfca_activate(cfg->chip, &data->cancelled, &data->devs[i]);
	if (IS_ISODEP(&data->devs[i]) && (ret == 0)) {
		/* Activity 2.3 Req 9.4.4.13, Symbol 12. */
		ret = nfcs_dig_isodep_activate(cfg->chip, &data->cancelled, cfg->wake,
					       &data->isodep, data->buf, sizeof(data->buf));
		if (ret != 0) {
			LOG_DBG("RATS to device %u failed (%d)", i, ret);
		}
	}
	if (ret == -EIO) {
		return chip_error(cfg, data, "activation", ret);
	}
	if (ret == -ECANCELED) {
		return ret;
	}
	if (ret != 0) {
		LOG_DBG("activation of device %u in %s failed on air (%d)", i,
			state_name[data->state], ret);
		return no_event(cfg, data, "activation failed on air");
	}

	if (i != 0U) {
		data->devs[0] = data->devs[i];
	}
	/*
	 * A new activation: no SECTOR SELECT started yet, and the tag taken to be in
	 * sector 0 (header, exchange()).
	 */
	LOG_DBG("activation: Type 2 sector record %02x -> 00, SECTOR SELECT flags %u %u -> 0 0",
		data->t2t_sector, data->t2t_ss_started, data->t2t_ss_p2_due);
	data->t2t_ss_started = false;
	data->t2t_ss_p2_due = false;
	data->t2t_sector = 0U;
	data->count = 1U;
	data->index = 0U;
	set_state(data, NFCS_DIGITAL_ACTIVE, why);
	fill_activated(evt, &data->devs[0], &data->isodep);

	return 0;
}

/* Same length and bytes. */
static bool same_nfcid1(const uint8_t *a, uint8_t a_len, const uint8_t *b, uint8_t b_len)
{
	return (a_len == b_len) && (memcmp(a, b, a_len) == 0);
}

void nfcs_digital_slept_add(struct nfcs_digital_data *data, const struct nfcs_act_nfca_device *dev)
{
	/*
	 * A random NFCID1 changes at every field reset; a fixed non-unique one may
	 * be another tag's. Digital 2.3 Table 17.
	 */
	if (dev->nfcid1_len == NFCS_DIG_NFCA_NFCID1_SINGLE) {
		if (dev->nfcid1[0] == NFCS_DIG_NFCA_NFCID1_RANDOM) {
			LOG_DBG("sleep list: random NFCID1 not remembered");
			return;
		}
		if ((dev->nfcid1[0] & NFCS_DIG_NFCA_NFCID1_NONUNIQUE) ==
		    NFCS_DIG_NFCA_NFCID1_NONUNIQUE) {
			LOG_DBG("sleep list: non-unique NFCID1 %02x... not remembered",
				dev->nfcid1[0]);
			return;
		}
	}

	for (uint8_t i = 0U; i < data->slept_count; i++) {
		if (same_nfcid1(data->slept[i].nfcid1, data->slept[i].nfcid1_len, dev->nfcid1,
				dev->nfcid1_len)) {
			LOG_DBG("sleep list: NFCID1 already in it (entry %u)", i);
			return;
		}
	}

	if (data->slept_count == NFCS_DIGITAL_SLEPT_MAX) {
		LOG_HEXDUMP_DBG(data->slept[0].nfcid1, data->slept[0].nfcid1_len,
				"sleep list full, oldest dropped");
		memmove(&data->slept[0], &data->slept[1],
			(NFCS_DIGITAL_SLEPT_MAX - 1U) * sizeof(data->slept[0]));
		data->slept_count--;
	}

	memcpy(data->slept[data->slept_count].nfcid1, dev->nfcid1, dev->nfcid1_len);
	data->slept[data->slept_count].nfcid1_len = dev->nfcid1_len;
	data->slept_count++;

	LOG_HEXDUMP_DBG(dev->nfcid1, dev->nfcid1_len, "sleep list: added");
	LOG_DBG("sleep list: %u entries", data->slept_count);
}

uint8_t nfcs_digital_slept_poll(struct nfcs_digital_data *data,
				const struct nfcs_act_nfca_device *devs, uint8_t count,
				bool complete)
{
	uint8_t mask = 0U;
	uint8_t kept = 0U;

	for (uint8_t e = 0U; e < data->slept_count; e++) {
		const struct nfcs_digital_slept *s = &data->slept[e];
		bool seen = false;

		for (uint8_t i = 0U; i < count; i++) {
			if (same_nfcid1(devs[i].nfcid1, devs[i].nfcid1_len, s->nfcid1,
					s->nfcid1_len)) {
				mask |= (uint8_t)BIT(i);
				seen = true;
			}
		}

		if (complete && !seen) {
			LOG_HEXDUMP_DBG(s->nfcid1, s->nfcid1_len,
					"sleep list: missed a complete poll, forgotten");
			continue;
		}

		if (kept != e) {
			data->slept[kept] = *s;
		}
		kept++;
	}

	if (kept != data->slept_count) {
		data->slept_count = kept;
		LOG_DBG("sleep list: %u entries", kept);
	}

	return mask;
}

/* One poll (file comment of the header). 0 with an event, -EAGAIN, -EIO or -ECANCELED. */
static int poll_once(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		     struct nfcs_backend_event *evt)
{
	struct nfcs_act_nfca_device *devs = data->devs;
	uint8_t n = 0U;
	bool complete = false;
	uint8_t mask;
	uint8_t kept = 0U;
	int ret;

	LOG_DBG("poll starts");

	/* Step 1. A reference whose put failed is still held: no second get. */
	if (!data->pm_held) {
		/* A failed get leaves no reference: Zephyr takes the count back. */
		ret = pm_device_runtime_get(cfg->chip);
		if (ret < 0) {
			return chip_error(cfg, data, "runtime PM get", ret);
		}
		data->pm_held = true;
		LOG_DBG("reference taken");
	}

	ret = st25r3916_nfca_setup(cfg->chip);
	if (ret != 0) {
		return chip_error(cfg, data, "NFC-A setup", ret);
	}

	ret = st25r3916_field_on(cfg->chip);
	nfcs_digital_trace_field(cfg->chip, true, "poll", ret);
	if (ret != 0) {
		return chip_error(cfg, data, "field on", ret);
	}

	/* Step 2: GT_A, Activity 2.3 Req 7.1.1.2 and the NOTE to Req 9.2.3.18. */
	ret = sleep_until(cfg, data, after_us(NFCS_ACT_GT_A_US));
	if (ret != 0) {
		return ret;
	}

	/* Steps 3 and 4. */
	ret = nfcs_act_nfca_detect(cfg->chip, &data->cancelled);
	switch (ret) {
	case 0:
		ret = nfcs_act_nfca_resolve(cfg->chip, &data->cancelled, devs, &n, &complete);
		if (ret == -EIO) {
			return chip_error(cfg, data, "collision resolution", ret);
		}
		if (ret != 0) {
			return ret;
		}
		mask = nfcs_digital_slept_poll(data, devs, n, complete);
		break;
	case -ETIMEDOUT:
		(void)nfcs_digital_slept_poll(data, devs, 0U, true);
		return no_event(cfg, data, "nothing answered");
	case -EIO:
		return chip_error(cfg, data, "technology detection", ret);
	default:
		return ret;
	}

	/* Step 5: Type 2 or ISO-DEP, and not remembered, in order. */
	for (uint8_t i = 0U; i < n; i++) {
		bool known = nfcs_dig_nfca_sel_res_t2t(devs[i].sel_res) || IS_ISODEP(&devs[i]);

		if (known && ((mask & BIT(i)) == 0U)) {
			if (kept != i) {
				devs[kept] = devs[i];
			}
			kept++;
			continue;
		}

		LOG_DBG("device %u not reported: %s", i,
			known ? "released with SLEEP and still in the field"
			      : (IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP)
					 ? "neither Type 2 nor ISO-DEP"
					 : "not Type 2"));

		/* Only a resolution that ended at the limit leaves one device selected. */
		if (!devs[i].asleep) {
			ret = nfcs_act_nfca_sleep(cfg->chip, &data->cancelled, &devs[i]);
			if (ret == -EIO) {
				return chip_error(cfg, data, "SLP_REQ", ret);
			}
			if (ret != 0) {
				return ret;
			}
		}
	}

	/* Step 6. */
	if (kept == 0U) {
		return no_event(cfg, data, "no device to report");
	}

	if (kept > 1U) {
		data->count = kept;
		data->index = 0U;
		set_state(data, NFCS_DIGITAL_CANDIDATES, "several devices");
		evt->type = NFCS_BE_EVT_DISCOVERED;
		evt->count = kept;
		return 0;
	}

	return activate(cfg, data, 0U, evt, "one device activated");
}

static int dig_get_caps(const struct nfcs_backend *be, struct nfcs_backend_caps *caps)
{
	ARG_UNUSED(be);

	caps->poll_techs = NFCS_TECH_BIT(NFCS_TECH_A);
	caps->listen_techs = 0U;
	caps->max_xfer = NFCS_DIGITAL_MAX_XFER;
	caps->max_targets = NFCS_ACT_NFCA_DEVICES_LIMIT;

	return 0;
}

static int dig_discovery_start(const struct nfcs_backend *be, const struct nfcs_discovery_cfg *cfg)
{
	const struct nfcs_digital_config *config = be->config;
	struct nfcs_digital_data *data = be->data;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("discovery_start: cancelled");
		return -ECANCELED;
	}

	if (cfg == NULL) {
		LOG_DBG("discovery_start: no configuration");
		return -EINVAL;
	}

	if (cfg->poll_techs != NFCS_TECH_BIT(NFCS_TECH_A)) {
		LOG_DBG("discovery_start: poll techs 0x%x, only NFC-A is polled", cfg->poll_techs);
		return -ENOTSUP;
	}

	if (!device_is_ready(config->chip)) {
		LOG_DBG("discovery_start: chip %s not ready", config->chip->name);
		return -ENODEV;
	}

	if (data->state != NFCS_DIGITAL_IDLE) {
		LOG_DBG("discovery_start: in %s", state_name[data->state]);
		return -EBUSY;
	}

	/* The chip has one user at a time: a claimed radio on it keeps the backend out. */
	if (st25r3916_take(config->chip, be->data) != 0) {
		LOG_DBG("discovery_start: chip %s in use by a radio claim", config->chip->name);
		return -EBUSY;
	}

	set_state(data, NFCS_DIGITAL_POLLING, "discovery started");

	return 0;
}

static int dig_wait_event(const struct nfcs_backend *be, struct nfcs_backend_event *evt,
			  k_timeout_t timeout)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;
	k_timepoint_t end = sys_timepoint_calc(timeout);
	int ret;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("wait_event: cancelled");
		return -ECANCELED;
	}

	switch (data->state) {
	case NFCS_DIGITAL_CANDIDATES:
		if (found_nothing(cfg, data, "candidates not selected, dropped") != 0) {
			LOG_DBG("wait_event: chip error dropping candidates");
			return -EIO;
		}
		break;
	case NFCS_DIGITAL_SELECTED:
		ret = activate(cfg, data, data->index, evt, "chosen device activated");
		if (ret != -EAGAIN) {
			return ret;
		}
		break;
	case NFCS_DIGITAL_POLLING:
		break;
	default:
		LOG_DBG("wait_event: in %s", state_name[data->state]);
		return -EBUSY;
	}

	while (true) {
		k_timepoint_t until;

		if (sys_timepoint_expired(data->next_poll)) {
			ret = poll_once(cfg, data, evt);
			if (ret != -EAGAIN) {
				return ret;
			}
		}

		if (sys_timepoint_expired(end)) {
			LOG_DBG("wait_event: timeout, nothing to report");
			return -EAGAIN;
		}

		until = (sys_timepoint_cmp(data->next_poll, end) < 0) ? data->next_poll : end;
		ret = sleep_until(cfg, data, until);
		if (ret != 0) {
			return ret;
		}
	}
}

static int dig_select(const struct nfcs_backend *be, uint8_t index)
{
	struct nfcs_digital_data *data = be->data;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("select: cancelled");
		return -ECANCELED;
	}

	if (data->state != NFCS_DIGITAL_CANDIDATES) {
		LOG_DBG("select: in %s", state_name[data->state]);
		return -EBUSY;
	}

	if (index >= data->count) {
		LOG_DBG("select: index %u of %u candidates", index, data->count);
		return -EINVAL;
	}

	data->index = index;
	LOG_DBG("select: candidate %u", index);
	set_state(data, NFCS_DIGITAL_SELECTED, "candidate chosen");

	return 0;
}

/*
 * The recovery of Digital 2.3 Req 12.6.1.2, first option (header, exchange()):
 * INT_NFCIDX_SLEEP set, then Device Activation (Activity 2.3 Req 9.4.4.1).
 * Packet 2 is never due here: t2t_exchange() clears t2t_ss_p2_due before any
 * exchange that can lead here and sets it only on a return with no recovery.
 * The tag is taken to be in sector 0 only once the activation has succeeded
 * (header, exchange(): the backend does not know it), so only then are
 * t2t_ss_started cleared and t2t_sector set to 0. 0, the
 * activation's -EIO or -ECANCELED, or -EAGAIN if it failed on air.
 */
static int t2t_reactivate(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
			  int first)
{
	struct nfcs_act_nfca_device *dev = &data->devs[data->index];
	int ret;

	LOG_DBG("exchange: Type 2 error (%d), activating the device again", first);
	dev->asleep = true;
	ret = nfcs_act_nfca_activate(cfg->chip, &data->cancelled, dev);
	if ((ret == -EIO) || (ret == -ECANCELED)) {
		LOG_DBG("exchange: activation after the error failed (%d), sector flag kept", ret);
		return ret;
	}
	if (ret != 0) {
		LOG_DBG("exchange: activation after the error failed on air (%d), the tag may "
			"not be listening, sector flag kept",
			ret);
		return -EAGAIN;
	}

	data->t2t_ss_started = false;
	data->t2t_sector = 0U;
	LOG_DBG("exchange: device active again, in sector 0");

	return 0;
}

/* An ACK, as nfcs_dig_t2t_exchange() returns one. */
static bool t2t_acked(const struct nfcs_xfer *xfer)
{
	return (xfer->rx_len == 1U) && (xfer->rx_last_bits == NFCS_DIG_T2T_ACK_NACK_BITS) &&
	       (xfer->rx[0] == NFCS_DIG_T2T_ACK);
}

/* SECTOR SELECT packet 2 (header, exchange()). */
static int t2t_packet2(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		       struct nfcs_xfer *xfer)
{
	bool cut;
	int ret;

	/* Packet 2 is no recognised command, so its wait is never cut. */
	ret = nfcs_dig_t2t_exchange(cfg->chip, &data->cancelled, xfer, data->buf, sizeof(data->buf),
				    &cut);
	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		LOG_DBG("exchange: SECTOR SELECT packet 2 without answer, %d, sector not known",
			ret);
		return ret;
	}
	if (ret == -ETIMEDOUT) {
		/* The passive ACK; a SecNo of FFh leaves the sector not known. */
		data->t2t_sector = xfer->tx[0];
		LOG_DBG("exchange: SECTOR SELECT packet 2 acknowledged, sector %02x", xfer->tx[0]);
		return ret;
	}
	if ((ret == -EIO) || (ret == -ECANCELED)) {
		LOG_DBG("exchange: SECTOR SELECT packet 2, %d", ret);
		return ret;
	}

	/* Any answer to packet 2 is a Protocol Error; only silence acknowledges it. */
	LOG_DBG("exchange: SECTOR SELECT packet 2 answered (%d): Protocol Error", ret);
	ret = t2t_reactivate(cfg, data, -EPROTO);

	return ((ret == -EIO) || (ret == -ECANCELED)) ? ret : -EPROTO;
}

/*
 * The wait the backend gives its own packet 2, NFCS_DIG_T2T_SEL2_WAIT_FC, as a
 * timeout: K_USEC() rounds it up to whole system ticks (Z_TIMEOUT_US(), which
 * uses k_us_to_ticks_ceil32() or k_us_to_ticks_ceil64(), in
 * <zephyr/sys/clock.h>), and nfcs_dig_t2t_exchange() takes it as T, the time
 * left, which it measures at up to one tick above the timeout (digital_t2t.h,
 * step 1), since packet 2 is no command it recognises. So the window is at
 * least NFCS_DIG_T2T_SEL2_WAIT_FC (20 ms, whole ticks at 100 Hz, 1 kHz and
 * 10 kHz) and up to one tick longer.
 */
#define T2T_SEL2_TIMEOUT K_USEC(NFCS_DIG_NFCA_FC_TO_US(NFCS_DIG_T2T_SEL2_WAIT_FC))

/*
 * Select sector @p s again after a recovery, before a READ or WRITE is resent
 * (header, exchange(): f set and s known). Packet 1 with the caller's timeout
 * must be acknowledged; packet 2 must get no answer within
 * NFCS_DIG_T2T_SEL2_WAIT_FC. Both update t2t_ss_started and t2t_sector as the
 * caller's packets do. 0 on a good selection, -EIO or -ECANCELED as they come,
 * -EAGAIN for any other failure; no recovery follows here.
 */
static int t2t_reselect(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
			k_timeout_t timeout, uint8_t s)
{
	uint8_t tx[NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN] = {NFCS_DIG_T2T_SECTOR_SELECT,
							 NFCS_DIG_T2T_SECTOR_SELECT_2};
	uint8_t rx;
	struct nfcs_xfer sel = {
		.tx = tx,
		.tx_len = NFCS_DIG_T2T_SECTOR_SELECT_LEN,
		.rx = &rx,
		.rx_cap = sizeof(rx),
		.timeout = timeout,
	};
	bool cut;
	int ret;

	LOG_DBG("exchange: selecting sector %u again before the resend", s);
	data->t2t_ss_started = true;
	data->t2t_sector = NFCS_DIG_T2T_SECNO_RFU;

	ret = nfcs_dig_t2t_exchange(cfg->chip, &data->cancelled, &sel, data->buf, sizeof(data->buf),
				    &cut);
	if ((ret == -EIO) || (ret == -ECANCELED)) {
		LOG_DBG("exchange: packet 1 of the selection failed (%d)", ret);
		return ret;
	}
	if ((ret != 0) || !t2t_acked(&sel)) {
		LOG_DBG("exchange: packet 1 of the selection not acknowledged (%d), no resend",
			ret);
		return -EAGAIN;
	}

	/* Packet 2: SecNo and three RFU bytes 00h. Type 2 Tag Operation 1.1 Table 5. */
	tx[0] = s;
	memset(&tx[1], 0x00, NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN - 1U);
	sel.tx_len = NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN;
	sel.timeout = T2T_SEL2_TIMEOUT;
	ret = nfcs_dig_t2t_exchange(cfg->chip, &data->cancelled, &sel, data->buf, sizeof(data->buf),
				    &cut);
	if (ret == -ETIMEDOUT) {
		/* The passive ACK, Digital 1.0 Req 9.8.3.3 (digital_t2t.h, the window). */
		data->t2t_sector = s;
		LOG_DBG("exchange: sector %u selected again", s);
		return 0;
	}
	if ((ret == -EIO) || (ret == -ECANCELED)) {
		LOG_DBG("exchange: packet 2 of the selection failed (%d)", ret);
		return ret;
	}

	LOG_DBG("exchange: packet 2 of the selection answered (%d): refused, no resend", ret);

	return -EAGAIN;
}

/* A Type 2 exchange and its recovery (header, exchange()). */
static int t2t_exchange(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
			struct nfcs_xfer *xfer)
{
	enum nfcs_dig_t2t_cmd cmd = nfcs_dig_t2t_command(xfer);
	bool started = data->t2t_ss_started;
	uint8_t sector = data->t2t_sector;
	bool cut;
	int first;
	int ret;

	if (data->t2t_ss_p2_due) {
		data->t2t_ss_p2_due = false;
		if (xfer->tx_len == NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN) {
			return t2t_packet2(cfg, data, xfer);
		}
		LOG_DBG("exchange: packet 2 was due, a command of %zu bytes came instead: "
			"not taken as packet 2, sector still not known",
			xfer->tx_len);
	}

	if (cmd == NFCS_DIG_T2T_CMD_SECTOR_SELECT_1) {
		/* From here on the backend no longer knows the tag's sector, whatever comes back.
		 */
		LOG_DBG("exchange: SECTOR SELECT packet 1, sector not known until a packet 2 is "
			"acknowledged or the next activation");
		data->t2t_ss_started = true;
		data->t2t_sector = NFCS_DIG_T2T_SECNO_RFU;
	}

	first = nfcs_dig_t2t_exchange(cfg->chip, &data->cancelled, xfer, data->buf,
				      sizeof(data->buf), &cut);

	if ((cmd == NFCS_DIG_T2T_CMD_SECTOR_SELECT_1) && (first == 0) && t2t_acked(xfer)) {
		LOG_DBG("exchange: SECTOR SELECT packet 1 acknowledged, packet 2 next");
		data->t2t_ss_p2_due = true;
		return 0;
	}

	if (((first != -EPROTO) && (first != -ETIMEDOUT)) || (cmd == NFCS_DIG_T2T_CMD_OTHER)) {
		return first;
	}

	if ((first == -ETIMEDOUT) && cut) {
		LOG_DBG("exchange: wait cut by the caller's timeout, no recovery");
		return first;
	}

	ret = t2t_reactivate(cfg, data, first);
	if ((ret == -EIO) || (ret == -ECANCELED)) {
		return ret;
	}
	if (ret != 0) {
		return first;
	}

	if (cmd == NFCS_DIG_T2T_CMD_SECTOR_SELECT_1) {
		LOG_DBG("exchange: SECTOR SELECT not sent again, the caller repeats it");
		return first;
	}

	if (started) {
		if (sector == NFCS_DIG_T2T_SECNO_RFU) {
			LOG_DBG("exchange: a SECTOR SELECT was started and no packet 2 "
				"acknowledged "
				"since: command not sent again");
			return first;
		}
		ret = t2t_reselect(cfg, data, xfer->timeout, sector);
		if ((ret == -EIO) || (ret == -ECANCELED)) {
			return ret;
		}
		if (ret != 0) {
			return first;
		}
	}

	LOG_DBG("exchange: command sent once more");

	/* Its result is returned as it is, so its wait needs no decision. */
	return nfcs_dig_t2t_exchange(cfg->chip, &data->cancelled, xfer, data->buf,
				     sizeof(data->buf), &cut);
}

static int dig_exchange(const struct nfcs_backend *be, struct nfcs_xfer *xfer)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;
	int ret;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("exchange: cancelled");
		return -ECANCELED;
	}

	if (data->state != NFCS_DIGITAL_ACTIVE) {
		LOG_DBG("exchange: in %s, no active target", state_name[data->state]);
		return -ENOTCONN;
	}

	if (IS_ISODEP(&data->devs[data->index])) {
		ret = nfcs_dig_isodep_exchange(cfg->chip, &data->cancelled, &data->isodep, xfer,
					       data->buf, sizeof(data->buf));
	} else {
		ret = t2t_exchange(cfg, data, xfer);
	}
	if (ret != 0) {
		LOG_DBG("exchange failed (%d)", ret);
	}

	return ret;
}

static int dig_send(const struct nfcs_backend *be, const uint8_t *tx, size_t tx_len,
		    k_timeout_t timeout)
{
	ARG_UNUSED(be);
	ARG_UNUSED(tx);
	ARG_UNUSED(tx_len);
	ARG_UNUSED(timeout);

	LOG_DBG("send: no listen side");

	return -ENOTSUP;
}

static int dig_deactivate(const struct nfcs_backend *be, enum nfcs_release mode)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;
	struct nfcs_act_nfca_device *dev = &data->devs[data->index];
	int ret;
	int err;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("deactivate: cancelled");
		return -ECANCELED;
	}

	if ((mode != NFCS_RELEASE_SLEEP) && (mode != NFCS_RELEASE_DROP)) {
		LOG_DBG("deactivate: mode %d", mode);
		return -EINVAL;
	}

	if (data->state != NFCS_DIGITAL_ACTIVE) {
		LOG_DBG("deactivate: in %s, no active target", state_name[data->state]);
		return -ENOTCONN;
	}

	if (IS_ISODEP(dev) && (mode == NFCS_RELEASE_SLEEP)) {
		/* Activity 2.3 Req 9.6.5.1. */
		ret = nfcs_dig_isodep_deselect(cfg->chip, &data->cancelled, data->buf,
					       sizeof(data->buf));
		if ((ret == -ETIMEDOUT) || (ret == -EBADMSG) || (ret == -EPROTO)) {
			/* The field goes off next, which ends the card's session. */
			LOG_DBG("deactivate: no clean S(DESELECT) response (%d), released all the "
				"same",
				ret);
		} else if (ret != 0) {
			LOG_DBG("deactivate: S(DESELECT) failed (%d), still active", ret);
			return ret;
		}
		/* An abort() during the S(DESELECT): state unchanged, stop() follows. */
		if (atomic_get(&data->cancelled) != 0) {
			LOG_DBG("deactivate: cancelled during S(DESELECT), still active");
			return -ECANCELED;
		}
	} else if (mode == NFCS_RELEASE_SLEEP) {
		/* Activity 2.3 Reqs 9.6.6.1 and 9.6.6.2. */
		ret = nfcs_act_nfca_sleep(cfg->chip, &data->cancelled, dev);
		if (ret != 0) {
			LOG_DBG("deactivate: SLP_REQ failed (%d), still active", ret);
			return ret;
		}
		/* An abort() during the SLP_REQ: state unchanged, stop() follows. */
		if (atomic_get(&data->cancelled) != 0) {
			LOG_DBG("deactivate: cancelled during SLP_REQ, still active");
			return -ECANCELED;
		}
	}

	/*
	 * Field off and put before the sleep list is changed, so that -EIO
	 * leaves nothing remembered. After -EIO the state stays ACTIVE, the
	 * field may be off, and the reference is held unless Zephyr counted
	 * none (put_ref()); stop() releases what is left.
	 */
	err = field_off(cfg, data);
	if (err != 0) {
		LOG_DBG("deactivate: field off failed (%d), still active", err);
		return -EIO;
	}

	if (put_ref(cfg, data) != 0) {
		LOG_DBG("deactivate: put failed, still active");
		return -EIO;
	}

	if (mode == NFCS_RELEASE_SLEEP) {
		nfcs_digital_slept_add(data, dev);
	}

	to_polling(data,
		   (mode == NFCS_RELEASE_SLEEP) ? "released with SLEEP" : "released with DROP",
		   POLL_GAP_US);

	return 0;
}

static int dig_presence(const struct nfcs_backend *be)
{
	struct nfcs_digital_data *data = be->data;

	if (data->state == NFCS_DIGITAL_ACTIVE) {
		LOG_DBG("presence: cannot tell without a tag command");
		return -EAGAIN;
	}

	LOG_DBG("presence: in %s, no active target", state_name[data->state]);

	return -ENOTCONN;
}

/* Any thread or an interrupt: no logging, no blocking. */
static void dig_abort(const struct nfcs_backend *be)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;

	(void)atomic_set(&data->cancelled, 1);
	k_sem_give(cfg->wake);
}

static int dig_stop(const struct nfcs_backend *be)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;
	int ret;

	/*
	 * Touch the chip only if it is the backend's to touch: a radio claimed
	 * on it (st25r3916_take()) keeps its field whatever a stopped stack does.
	 */
	if (st25r3916_take(cfg->chip, be->data) == 0) {
		ret = release_chip(cfg, data);
	} else {
		LOG_DBG("stop: chip %s held by a radio claim, left alone", cfg->chip->name);
		ret = 0;
	}
	/* A new discovery polls at once, once tFIELD_OFF since the last field-off has passed. */
	data->next_poll = data->field_on_ok;

	/* A give left on wake costs sleep_until() one more loop, nothing else. */
	(void)atomic_set(&data->cancelled, 0);
	data->count = 0U;
	data->index = 0U;
	if (data->slept_count != 0U) {
		LOG_DBG("sleep list: emptied");
	}
	data->slept_count = 0U;
	set_state(data, NFCS_DIGITAL_IDLE, "stopped");
	/* After the chip's release: from here on a radio claim may take it. */
	st25r3916_give(cfg->chip, be->data);

	if (ret != 0) {
		LOG_DBG("stop: chip did not release (%d)", ret);
	}

	return ret;
}

static const struct nfcs_backend_api nfcs_digital_backend_api = {
	.get_caps = dig_get_caps,
	.discovery_start = dig_discovery_start,
	.wait_event = dig_wait_event,
	.select = dig_select,
	.exchange = dig_exchange,
	.send = dig_send,
	.deactivate = dig_deactivate,
	.presence = dig_presence,
	.abort = dig_abort,
	.stop = dig_stop,
};

/*
 * One backend per enabled chip node, named for NFCS_STACK_DT_DEFINE(): the
 * `const struct nfcs_backend`, its config, its data and its wake semaphore,
 * all static storage. The chip device's readiness is checked by
 * discovery_start(), not here. DIGITAL_DT_DEFINE_EXPANDED() exists so that
 * the name is expanded before DIGITAL_DT_DEFINE_NAMED() pastes tokens onto it.
 */
#define DIGITAL_DT_DEFINE_NAMED(_name, _node_id)                                                   \
	static K_SEM_DEFINE(_name##_wake, 0, 1);                                                   \
	static struct nfcs_digital_data _name##_data;                                              \
	static const struct nfcs_digital_config _name##_config = {                                 \
		.chip = DEVICE_DT_GET(_node_id),                                                   \
		.wake = &_name##_wake,                                                             \
	};                                                                                         \
	const struct nfcs_backend _name = {                                                        \
		.api = &nfcs_digital_backend_api,                                                  \
		.config = &_name##_config,                                                         \
		.data = &_name##_data,                                                             \
	};
#define DIGITAL_DT_DEFINE_EXPANDED(_name, _node_id) DIGITAL_DT_DEFINE_NAMED(_name, _node_id)
#define DIGITAL_DT_DEFINE(_node_id)                                                                \
	DIGITAL_DT_DEFINE_EXPANDED(NFCS_BACKEND_DT_NAME(_node_id), _node_id)

DT_FOREACH_STATUS_OKAY(st_st25r3916, DIGITAL_DT_DEFINE)
DT_FOREACH_STATUS_OKAY(st_st25r3916b, DIGITAL_DT_DEFINE)
