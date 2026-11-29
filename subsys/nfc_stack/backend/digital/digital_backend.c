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

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#include "activity_nfca.h"
#include "activity_nfcb.h"
#include "activity_nfcf.h"
#include "activity_nfcv.h"
#include "backend.h"
#include "digital_backend.h"
#include "digital_isodep.h"
#include "digital_nfca.h"
#include "digital_nfcb.h"
#include "digital_nfcf.h"
#include "digital_t2t.h"
#include "digital_trace.h"
#include "rf_provider.h"

LOG_MODULE_REGISTER(nfcs_l2_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

BUILD_ASSERT(NFCS_DIG_NFCF_NFCID2_LEN + 8U == NFCS_T3T_POLL_RD,
	     "a T3T poll response is NFCID2, the eight PAD bytes, then RD");
BUILD_ASSERT(NFCS_TARGET_ID_MAX >= NFCS_DIG_NFCA_NFCID1_MAX,
	     "a target's id must hold a triple-size NFCID1");
BUILD_ASSERT(NFCS_ACT_NFCA_DEVICES_LIMIT <= 8U, "the sleep list's mask is 8 bits");
BUILD_ASSERT(NFCS_ACT_NFCA_DEVICES_LIMIT <= NFCS_ACT_NFCV_DEVICES_MAX,
	     "one NFC-V resolution holds every candidate the backend lists");
BUILD_ASSERT(!IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ||
		     (SIZEOF_FIELD(struct nfcs_digital_data, buf) >= NFCS_DIG_ISODEP_BUF_SIZE),
	     "the exchange buffer holds the two blocks of an ISO-DEP frame");
BUILD_ASSERT(NFCS_DIGITAL_MAX_XFER == NFCS_DIG_ISODEP_MAX_XFER,
	     "caps.max_xfer is the max_xfer of every protocol");

/* Wait between polls once a poll found nothing or a target was released. */
#define POLL_GAP_US                                                                                \
	MAX((uint64_t)CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS * 1000U,                             \
	    (uint64_t)NFCS_ACT_FIELD_OFF_US)

/* The same wait in the start window after discovery_start(); never below tFIELD_OFF. */
#define POLL_START_GAP_US                                                                          \
	MAX((uint64_t)CONFIG_NFC_STACK_DIGITAL_POLL_START_PERIOD_MS * 1000U,                       \
	    (uint64_t)NFCS_ACT_FIELD_OFF_US)

static const char *const state_name[(size_t)NFCS_DIGITAL_ACTIVE + 1U] = {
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
 * Remember what showed an -EIO, for fault() (backend.h) to hand on: the first
 * cause noted since fault() or stop() last took the note, so that a clean-up
 * that fails after it (a release) does not replace it (errors.h: the layer
 * that first saw it). The radio gives no register value, so there is no
 * detail.
 */
static void fault_note(struct nfcs_digital_data *data, int cause)
{
	if (data->fault.layer == NFCS_FAULT_NONE) {
		data->fault = (struct nfcs_fault){
			.layer = NFCS_FAULT_RADIO, .cause = cause, .detail = 0U};
	}
}

/*
 * The one place a result of the radio interface (rf.h) becomes a code of the
 * table (errors.h). The radio's own codes keep the meaning the table gives
 * them: an abort, nothing within the time, a radio held by another user or a
 * call out of its state (-EBUSY), a damaged or missing answer, a frame that
 * does not fit, a missing session or feature, a device not ready. Anything
 * else it returns (rf.h gives it -EIO for a chip that did not behave; any
 * other code means the call or the radio's contract was broken) is a chip
 * fault, -EIO, with the fault record.
 */
static int radio_to_errno(struct nfcs_digital_data *data, int err)
{
	switch (err) {
	case 0:
	case -ECANCELED:
	case -EAGAIN:
	case -EBUSY:
	case -ETIMEDOUT:
	case -EBADMSG:
	case -EMSGSIZE:
	case -ENOTCONN:
	case -ENOTSUP:
	case -ENODEV:
	case -EPROTO:
		return err;
	default:
		fault_note(data, err);
		return -EIO;
	}
}

/*
 * The time point at least @p us from now. A time point counts whole ticks
 * from the tick now running, which may have begun up to one tick ago; one
 * tick more keeps the whole wait, as tFIELD_OFF and GT_A need.
 */
static k_timepoint_t after_us(uint64_t us)
{
	return sys_timepoint_calc(K_TICKS(k_us_to_ticks_ceil64(us) + 1U));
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
	int err = nfcs_rf_field(cfg->rf, false);

	nfcs_digital_trace_field(cfg->rf, false, state_name[data->state], err);
	data->field_on_ok = after_us(NFCS_ACT_FIELD_OFF_US);
	if (err != 0) {
		LOG_DBG("field off failed (%d)", err);
	}
	if (err == -ECANCELED) {
		/*
		 * The radio's abort (abort() with CONFIG_NFC_STACK_POLL_LPCD) is pending and
		 * stops the call (rf.h, Abort). Every caller gives the radio back next, and
		 * nfcs_rf_release() switches the field off itself: not a chip fault.
		 */
		return 0;
	}
	if (err != 0) {
		/* Every caller makes it -EIO. */
		fault_note(data, err);
	}

	return err;
}

/*
 * Give the radio back (nfcs_rf_release(): field off, the chip in its
 * lowest-power state). The radio is released whatever it returns; on -EIO
 * the chip may not have reached that state (a failed suspend keeps the
 * radio's power reference, rf_provider.h), so a release is owed and the next
 * claim, or stop(), gives the radio back again. 0 or -EIO.
 */
static int give_radio(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data)
{
	int err = nfcs_rf_release(cfg->rf);

	data->held = false;
	data->release_owed = (err != 0);
	if (err != 0) {
		LOG_DBG("release failed (%d), owed", err);
		fault_note(data, err);
		return -EIO;
	}
	LOG_DBG("radio given back");

	return 0;
}

/* Field off and the radio given back, both attempted. 0 or -EIO. */
static int release_radio(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data)
{
	int ret = 0;
	int err;

	if (!data->held) {
		return 0;
	}

	err = field_off(cfg, data);
	if (err != 0) {
		ret = -EIO;
	}

	if (give_radio(cfg, data) != 0) {
		ret = -EIO;
	}

	return ret;
}

/* Devices dropped, POLLING, the next poll @p gap_us from now. */
static void to_polling(struct nfcs_digital_data *data, const char *why, uint64_t gap_us)
{
	data->count = 0U;
	data->index = 0U;
	data->active_tech = NFCS_TECH_A;
	set_state(data, NFCS_DIGITAL_POLLING, why);
	data->next_poll = after_us(gap_us);
}

/*
 * The NFC-B, NFC-F and NFC-V activities read the radio's abort, not
 * @c cancelled (activity_wait.h): while one runs, abort() aborts the radio
 * too (digital_backend.h, Cancel). The flag is set before @c cancelled is
 * read here, and abort() sets @c cancelled before it reads the flag, so one
 * of the two sees the other. -ECANCELED, and the flag clear, when cancelled.
 */
static int other_enter(struct nfcs_digital_data *data)
{
	(void)atomic_set(&data->in_other, 1);
	if (atomic_get(&data->cancelled) != 0) {
		(void)atomic_set(&data->in_other, 0);
		return -ECANCELED;
	}

	return 0;
}

/* The end of the activity other_enter() began. */
static void other_leave(struct nfcs_digital_data *data)
{
	(void)atomic_set(&data->in_other, 0);
}

/*
 * The gap after a poll that found nothing: the period, or in the start window
 * the start period (digital_backend.h). A card that is not yet listening at
 * the first SENS_REQ, such as one started together with the reader, is then
 * found a few milliseconds later instead of a period later (R-10).
 */
static uint64_t nothing_gap_us(const struct nfcs_digital_data *data)
{
	if ((CONFIG_NFC_STACK_DIGITAL_POLL_START_MS > 0) &&
	    !sys_timepoint_expired(data->start_until)) {
		return MIN(POLL_START_GAP_US, POLL_GAP_US);
	}
	return POLL_GAP_US;
}

/*
 * The end of a poll, or of candidates, that gives no event: field off, put,
 * POLLING, next poll after the gap. 0, or -EIO if the radio did not follow
 * (then the next poll comes after tFIELD_OFF).
 */
static int found_nothing(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
			 const char *why)
{
	int ret = release_radio(cfg, data);

	to_polling(data, why, (ret == 0) ? nothing_gap_us(data) : NFCS_ACT_FIELD_OFF_US);

	return ret;
}

/* found_nothing() for a poll: -EAGAIN, or -EIO if the radio did not follow. */
static int no_event(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		    const char *why)
{
	return (found_nothing(cfg, data, why) == 0) ? -EAGAIN : -EIO;
}

/*
 * The radio failed a call: release what can be released; POLLING; the code of
 * the table for @p err (radio_to_errno()), -EIO only for a chip fault.
 */
static int radio_error(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		       const char *what, int err)
{
	int code = radio_to_errno(data, err);

	LOG_DBG("%s failed (%d): radio error", what, err);
	(void)release_radio(cfg, data);
	to_polling(data, "radio error", NFCS_ACT_FIELD_OFF_US);

	return (code == 0) ? -EIO : code;
}

/*
 * The wait between two polls, until @p until (the earlier of @c next_poll and
 * the end of the caller's wait). 0 at @p until or on a detection, -ECANCELED
 * on a cancel, else the code of radio_error().
 *
 * With CONFIG_NFC_STACK_POLL_LPCD and a radio with NFCS_RF_FEAT_LPCD the radio
 * waits in low-power card detection (nfcs_rf_lpcd_wait()) instead: it is
 * claimed if not held, in poll NFC-A mode, field off. A detection brings
 * @c next_poll forward to now, though not before tFIELD_OFF since the field
 * went off (Activity 2.3 Req 7.1.1.1, @c field_on_ok); the poll that follows
 * finds the radio held. When the wait ends at @p until, the radio stays held
 * if a poll is due, else it is given back, so that no call of wait_event()
 * returns with the radio held (digital_backend.h, States). Without the option,
 * or without the feature, a plain sleep.
 */
static int gap_wait(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		    k_timepoint_t until)
{
	int ret;

	if (!IS_ENABLED(CONFIG_NFC_STACK_POLL_LPCD) || !nfcs_rf_has(cfg->rf, NFCS_RF_FEAT_LPCD) ||
	    K_TIMEOUT_EQ(sys_timepoint_timeout(until), K_NO_WAIT)) {
		return sleep_until(cfg, data, until);
	}

	if (atomic_get(&data->cancelled) != 0) {
		return -ECANCELED;
	}

	if (!data->held) {
		ret = nfcs_rf_claim_attached(cfg->rf);
		if (ret != 0) {
			return radio_error(cfg, data, "claim", ret);
		}
		data->held = true;
		data->release_owed = false;
		LOG_DBG("radio taken for the wait");
	}

	ret = nfcs_rf_set_mode(cfg->rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
			       NFCS_BITRATE_106);
	if (ret != 0) {
		return radio_error(cfg, data, "poll mode", ret);
	}

	/*
	 * The claim and the set-mode clear the radio's abort (rf.h, Abort). An
	 * abort() before them has set @c cancelled first: look once more, so
	 * that the wait below is not one nobody can end.
	 */
	if (atomic_get(&data->cancelled) != 0) {
		return -ECANCELED;
	}

	ret = nfcs_rf_lpcd_wait(cfg->rf, sys_timepoint_timeout(until));
	switch (ret) {
	case 0:
		LOG_DBG("wait: a change near the antenna, poll now");
		if (sys_timepoint_cmp(data->field_on_ok, data->next_poll) < 0) {
			data->next_poll = data->field_on_ok;
		}
		/* A poll is due: run it on this radio, after the rest of tFIELD_OFF. */
		return sleep_until(cfg, data, data->next_poll);
	case -EAGAIN:
		if (!sys_timepoint_expired(data->next_poll) && (give_radio(cfg, data) != 0)) {
			return -EIO;
		}
		return 0;
	case -ECANCELED:
		LOG_DBG("wait ended: cancelled");
		return -ECANCELED;
	default:
		return radio_error(cfg, data, "low-power detection", ret);
	}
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
	(void)memset(&evt->target, 0, sizeof(evt->target));
	(void)memset(&evt->iso_dep, 0, sizeof(evt->iso_dep));
	evt->target.tech = NFCS_TECH_A;
	/* SENS_RES from collision resolution, SEL_RES from the activation. */
	(void)memcpy(evt->nfca.sens_res, dev->sens_res, sizeof(evt->nfca.sens_res));
	evt->nfca.sel_res = dev->sel_res;
	if (IS_ISODEP(dev)) {
		evt->target.protocol = NFCS_PROTO_ISO_DEP;
		evt->target.max_xfer = NFCS_DIG_ISODEP_MAX_XFER;
		(void)memcpy(evt->iso_dep.ats, isodep->ats, isodep->ats_len);
		evt->iso_dep.ats_len = isodep->ats_len;
	} else {
		evt->target.protocol = NFCS_PROTO_T2T;
		evt->target.max_xfer = NFCS_DIGITAL_MAX_XFER;
	}
	(void)memcpy(evt->target.id, dev->nfcid1, dev->nfcid1_len);
	evt->target.id_len = dev->nfcid1_len;
}

/* The protocols a device offers: its SEL_RES names one (Digital 2.3 Table 20). */
static uint8_t protocols_of(const struct nfcs_act_nfca_device *dev)
{
	uint8_t mask = 0U;

	if (nfcs_dig_nfca_sel_res_t2t(dev->sel_res)) {
		mask |= (uint8_t)BIT(NFCS_PROTO_T2T);
	}
	if (IS_ISODEP(dev)) {
		mask |= (uint8_t)BIT(NFCS_PROTO_ISO_DEP);
	}

	return mask;
}

/* The protocol an automatic choice activates a device with. */
static enum nfcs_protocol auto_protocol(const struct nfcs_act_nfca_device *dev)
{
	return IS_ISODEP(dev) ? NFCS_PROTO_ISO_DEP : NFCS_PROTO_T2T;
}

/*
 * Activate devs[@p i] with @p proto, and for ISO-DEP send RATS; on 0 it becomes
 * devs[0], the only device, and the backend ACTIVE with an ACTIVATED event.
 * An air error in either is a poll that found nothing (-EAGAIN). 0, -EAGAIN,
 * -EIO or -ECANCELED.
 */
static int activate(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		    uint8_t i, enum nfcs_protocol proto, struct nfcs_backend_event *evt,
		    const char *why)
{
	int ret;

	ret = nfcs_act_nfca_activate(cfg->rf, &data->cancelled, &data->devs[i]);
	if (IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) && (proto == NFCS_PROTO_ISO_DEP) &&
	    (ret == 0)) {
		/* Activity 2.3 Req 9.4.4.13, Symbol 12. */
		ret = nfcs_dig_isodep_activate(cfg->rf, &data->cancelled, cfg->wake, &data->isodep,
					       data->buf, sizeof(data->buf));
		if (ret != 0) {
			LOG_DBG("RATS to device %u failed (%d)", i, ret);
		}
	}
	if (ret == -EIO) {
		return radio_error(cfg, data, "activation", ret);
	}
	if (ret == -ECANCELED) {
		return ret;
	}
	if (ret != 0) {
		LOG_DBG("activation of device %u in %s failed on air (%d)", i,
			state_name[data->state], ret);
		return no_event(cfg, data, "activation failed on air");
	}

	/* With one candidate the chosen device is already devs[0]. */
	if ((NFCS_ACT_NFCA_DEVICES_LIMIT > 1U) && (i != 0U)) {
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
	data->active_tech = NFCS_TECH_A;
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
		(void)memmove(&data->slept[0], &data->slept[1],
			      (NFCS_DIGITAL_SLEPT_MAX - 1U) * sizeof(data->slept[0]));
		data->slept_count--;
	}

	(void)memcpy(data->slept[data->slept_count].nfcid1, dev->nfcid1, dev->nfcid1_len);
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

/*
 * The NFC-A part of a poll (file comment of the header). 0 with an event, -EAGAIN, -EIO or
 * -ECANCELED.
 */
static int poll_a(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		  struct nfcs_backend_event *evt)
{
	struct nfcs_act_nfca_device *devs = data->devs;
	uint8_t n = 0U;
	bool complete = false;
	uint8_t mask;
	uint8_t kept = 0U;
	int ret;

	LOG_DBG("poll starts");

	/*
	 * Step 1. A radio whose release failed kept its power reference
	 * (rf_provider.h): the claim takes no second one, and the release at
	 * the end of this poll tries again.
	 */
	if (!data->held) {
		ret = nfcs_rf_claim_attached(cfg->rf);
		if (ret != 0) {
			return radio_error(cfg, data, "claim", ret);
		}
		data->held = true;
		data->release_owed = false;
		LOG_DBG("radio taken");
	}

	ret = nfcs_rf_set_mode(cfg->rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
			       NFCS_BITRATE_106);
	if (ret != 0) {
		return radio_error(cfg, data, "poll mode", ret);
	}

	ret = nfcs_rf_field(cfg->rf, true);
	nfcs_digital_trace_field(cfg->rf, true, "poll", ret);
	if (ret != 0) {
		return radio_error(cfg, data, "field on", ret);
	}

	/* Step 2: GT_A, Activity 2.3 Req 7.1.1.2 and the NOTE to Req 9.2.3.18. */
	ret = sleep_until(cfg, data, after_us(NFCS_ACT_GT_A_US));
	if (ret != 0) {
		return ret;
	}

	/* Steps 3 and 4. */
	ret = nfcs_act_nfca_detect(cfg->rf, &data->cancelled);
	switch (ret) {
	case 0:
		ret = nfcs_act_nfca_resolve(cfg->rf, &data->cancelled, devs, &n, &complete);
		if (ret == -EIO) {
			return radio_error(cfg, data, "collision resolution", ret);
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
		return radio_error(cfg, data, "technology detection", ret);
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
			ret = nfcs_act_nfca_sleep(cfg->rf, &data->cancelled, &devs[i]);
			if (ret == -EIO) {
				return radio_error(cfg, data, "SLP_REQ", ret);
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

	if ((kept > 1U) || data->manual) {
		data->count = kept;
		data->index = 0U;
		data->active_tech = NFCS_TECH_A;
		set_state(data, NFCS_DIGITAL_CANDIDATES,
			  (kept > 1U) ? "several devices" : "one device, manual choice");
		evt->type = NFCS_BE_EVT_DISCOVERED;
		evt->count = kept;
		return 0;
	}

	return activate(cfg, data, 0U, auto_protocol(&devs[0]), evt, "one device activated");
}

/*
 * The other technologies of a poll, in the polling order of Activity 2.3
 * section 9.2.3 (NFC-A, NFC-B, NFC-F, NFC-V), each as a poll of its own:
 * the radio taken, the mode set, the field on, the technology's guard time,
 * detection and collision resolution, and the activation. A poll lists the
 * devices of one technology, the first that answers. NFC-B and NFC-V keep up
 * to NFCS_ACT_NFCA_DEVICES_LIMIT devices as candidates; a single one is
 * activated at once (not in manual mode), several are DISCOVERED and
 * select() chooses (no sleep list for these technologies). NFC-F: the first
 * device found only, with an ACTIVATED event, or a candidate in manual mode.
 * NFC-B: a Type 4B device activated with ATTRIB (FSDI 8, no DID) is an
 * ISO-DEP target, its identifier the NFCID0; the ISO-DEP exchange runs on
 * the FSC and FWT ATTRIB gives (Digital 2.3 section 15.6); any other device
 * is activated with NFCS_PROTO_NONE and its frames go as they are. NFC-F: at
 * 212 kbit/s, a Type 3 Tag Platform device (not NFC-DEP), its identifier
 * the NFCID2. NFC-V: a Type 5 target, its identifier the UID in on-air
 * order (stack.h).
 */
#define BACKEND_TECHS                                                                              \
	(NFCS_TECH_BIT(NFCS_TECH_A) |                                                              \
	 (IS_ENABLED(CONFIG_NFC_STACK_POLL_B) ? NFCS_TECH_BIT(NFCS_TECH_B) : 0U) |                 \
	 (IS_ENABLED(CONFIG_NFC_STACK_POLL_F) ? NFCS_TECH_BIT(NFCS_TECH_F) : 0U) |                 \
	 (IS_ENABLED(CONFIG_NFC_STACK_POLL_V) ? NFCS_TECH_BIT(NFCS_TECH_V) : 0U))

/* The largest command of an NFC-F target: LEN codes at most 255 bytes (Digital 2.3 Req 8.4.1.3). */
#define BACKEND_NFCF_MAX_XFER 254U
/* The largest command of an NFC-V target: the radio's NFC-V frame (rf_st25r3916.c). */
#define BACKEND_NFCV_MAX_XFER 64U

static void __maybe_unused fill_other(struct nfcs_backend_event *evt, enum nfcs_tech tech,
				      enum nfcs_protocol protocol, uint16_t max_xfer,
				      const uint8_t *id, uint8_t id_len)
{
	evt->type = NFCS_BE_EVT_ACTIVATED;
	(void)memset(&evt->target, 0, sizeof(evt->target));
	(void)memset(&evt->iso_dep, 0, sizeof(evt->iso_dep));
	evt->target.tech = tech;
	evt->target.protocol = protocol;
	evt->target.max_xfer = max_xfer;
	(void)memcpy(evt->target.id, id, id_len);
	evt->target.id_len = id_len;
}

/*
 * The largest command of a Type B target without ISO-DEP: a frame of at most
 * 256 bytes (FSC, Digital 2.3 Table 32) less its CRC_B (chosen).
 */
#define BACKEND_NFCB_MAX_XFER 254U

/*
 * The protocol an NFC-B device is activated with: ISO-DEP when its SENSB_RES
 * says Type 4B Tag Platform (Digital 2.3 Table 33) and the build has it,
 * otherwise none, and its frames go as they are.
 */
static enum nfcs_protocol protocol_of_b(const struct nfcs_act_nfcb_dev *dev)
{
	return (IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) && dev->res.t4b) ? NFCS_PROTO_ISO_DEP
									     : NFCS_PROTO_NONE;
}

/* The event of an activated NFC-B device: the target and its activation data. */
static void __maybe_unused fill_b(struct nfcs_backend_event *evt,
				  const struct nfcs_act_nfcb_dev *dev, enum nfcs_protocol proto,
				  const struct nfcs_act_nfcb_active *act)
{
	fill_other(evt, NFCS_TECH_B, proto,
		   (proto == NFCS_PROTO_ISO_DEP) ? NFCS_DIG_ISODEP_MAX_XFER : BACKEND_NFCB_MAX_XFER,
		   dev->res.nfcid0, NFCS_DIG_NFCB_NFCID0_LEN);
	(void)memset(&evt->nfcb, 0, sizeof(evt->nfcb));
	(void)memcpy(evt->nfcb.sensb_res, dev->sensb_res, dev->sensb_res_len);
	evt->nfcb.sensb_res_len = dev->sensb_res_len;
	if (act != NULL) {
		(void)memcpy(evt->nfcb.attrib_res, act->res, act->res_len);
		evt->nfcb.attrib_res_len = act->res_len;
	}
}

/*
 * Nothing answered, or an answer damaged or wrong on air: no failure of the
 * radio. An SLPB_REQ so answered is no failure; nor is a poll so ended.
 */
static bool air_error(int err)
{
	return (err == -ETIMEDOUT) || (err == -EBADMSG) || (err == -EMSGSIZE) || (err == -EPROTO);
}

#if defined(CONFIG_NFC_STACK_POLL_B)
/*
 * A device without ISO-DEP: nothing is sent to it, but its frames must reach
 * it alone. One that was put to SLEEP_B is woken with ALLB_REQ (Activity 2.3
 * section 9.4.5, Symbols 0 to 2), which wakes the others too; those are put
 * to SLEEP_B again, so that only this one answers (Digital 2.3 section 7.8).
 */
static int isolate_b(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		     uint8_t i)
{
	int ret;

	if (!data->bdevs[i].asleep) {
		return 0;
	}
	ret = nfcs_act_nfcb_wake(cfg->rf, &data->bpace, data->bdevs[i].res.ext);
	for (uint8_t j = 0U; (ret == 0) && (j < data->count); j++) {
		if (j != i) {
			ret = nfcs_act_nfcb_sleep(cfg->rf, &data->bpace, &data->bdevs[j]);
			ret = air_error(ret) ? 0 : ret;
		}
	}

	return ret;
}

/*
 * Activate bdevs[@p i] with @p proto and fill @p evt; it becomes bdevs[0], the
 * only device. The state is the caller's to set. 0; -EIO or -ECANCELED; any
 * other code is an air error, which the caller treats as a poll that found
 * nothing.
 */
static int activate_b(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		      uint8_t i, enum nfcs_protocol proto, struct nfcs_backend_event *evt)
{
	struct nfcs_act_nfcb_active act = {0};
	int ret;

	if (proto == NFCS_PROTO_ISO_DEP) {
		/* Activity 2.3 section 9.4.5 Symbol 4: ATTRIB (a sleeping device is woken first).
		 */
		ret = nfcs_act_nfcb_activate(cfg->rf, &data->bpace, &data->bdevs[i],
					     NFCS_DIG_NFCB_FSDI_MIN, 0U, &act);
	} else {
		ret = isolate_b(cfg, data, i);
	}
	if (ret == -EIO) {
		return radio_error(cfg, data, "NFC-B activation", ret);
	}
	if (ret != 0) {
		LOG_DBG("NFC-B activation of device %u failed (%d)", i, ret);
		return ret;
	}

	if ((NFCS_ACT_NFCA_DEVICES_LIMIT > 1U) && (i != 0U)) {
		data->bdevs[0] = data->bdevs[i];
	}
	data->bdevs[0].asleep = false;
	data->count = 1U;
	data->index = 0U;
	data->proto = (uint8_t)proto;
	(void)memset(&data->isodep, 0, sizeof(data->isodep));
	if (proto == NFCS_PROTO_ISO_DEP) {
		data->isodep.fwt_fc = act.fwt_fc;
		data->isodep.fsc = act.fsc;
	}
	fill_b(evt, &data->bdevs[0], proto, (proto == NFCS_PROTO_ISO_DEP) ? &act : NULL);
	if (proto == NFCS_PROTO_ISO_DEP) {
		/* The guard time after ATTRIB (activity_nfcb.h, guard_fc) before the first block.
		 */
		k_busy_wait(
			(uint32_t)DIV_ROUND_UP((uint64_t)act.guard_fc * USEC_PER_SEC, 13560000U));
	}

	return 0;
}

/*
 * The NFC-B part of a poll: every device the resolution finds, up to
 * NFCS_ACT_NFCA_DEVICES_LIMIT, kept in bdevs. Several, or manual selection:
 * DISCOVERED and the devices wait for select(). One: activated at once,
 * ACTIVATED. 0 with an event; -ETIMEDOUT for nothing; or an error.
 */
static int poll_b(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		  struct nfcs_backend_event *evt)
{
	size_t count = 0U;
	bool found = false;
	bool coll = false;
	int ret;

	nfcs_act_nfcb_pace_init(&data->bpace);
	ret = nfcs_act_nfcb_detect(cfg->rf, &data->bpace, false, &found);
	if ((ret == 0) && !found) {
		return -ETIMEDOUT;
	}
	if (ret == 0) {
		ret = nfcs_act_nfcb_resolve(cfg->rf, &data->bpace, false,
					    NFCS_ACT_NFCA_DEVICES_LIMIT, data->bdevs,
					    ARRAY_SIZE(data->bdevs), &count, &coll);
	}
	if (ret != 0) {
		return ret;
	}
	if (count == 0U) {
		return -ETIMEDOUT;
	}
	data->count = (uint8_t)count;
	if ((count > 1U) || data->manual) {
		evt->type = NFCS_BE_EVT_DISCOVERED;
		evt->count = (uint8_t)count;
		return 0;
	}

	return activate_b(cfg, data, 0U, protocol_of_b(&data->bdevs[0]), evt);
}
#else
/* No NFC-B poll in this build: no device is ever offered, so select() never gets here. */
static int __maybe_unused activate_b(const struct nfcs_digital_config *cfg,
				     struct nfcs_digital_data *data, uint8_t i,
				     enum nfcs_protocol proto, struct nfcs_backend_event *evt)
{
	ARG_UNUSED(cfg);
	ARG_UNUSED(data);
	ARG_UNUSED(i);
	ARG_UNUSED(proto);
	ARG_UNUSED(evt);

	return -ENOTSUP;
}
#endif

#ifdef CONFIG_NFC_STACK_POLL_F
static int poll_f(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		  struct nfcs_backend_event *evt)
{
	struct nfcs_dig_nfcf_sensf gre[NFCS_ACT_NFCF_GRE_MAX];
	size_t n_gre = 0U;
	bool found = false;
	int ret;

	ARG_UNUSED(data);
	ret = nfcs_act_nfcf_detect(cfg->rf, NFCS_BITRATE_212, gre, &n_gre, &found);
	if (ret != 0) {
		return ret;
	}
	if ((n_gre == 0U) || gre[0].nfc_dep) {
		return -ETIMEDOUT;
	}
	fill_other(evt, NFCS_TECH_F, NFCS_PROTO_T3T, BACKEND_NFCF_MAX_XFER, gre[0].nfcid2,
		   NFCS_DIG_NFCF_NFCID2_LEN);

	return 0;
}
#endif

#ifdef CONFIG_NFC_STACK_POLL_V
static int poll_v(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		  struct nfcs_backend_event *evt)
{
	struct nfcs_act_nfcv_result res;
	int ret;

	ret = nfcs_act_nfcv_resolve(cfg->rf, NFCS_ACT_NFCA_DEVICES_LIMIT, &res);
	if (ret != 0) {
		return ret;
	}
	if (res.count == 0U) {
		return -ETIMEDOUT;
	}
	/* Nothing goes on air to activate a Type 5 device: its commands carry the UID. */
	for (size_t i = 0U; i < res.count; i++) {
		data->vdevs[i] = res.dev[i];
	}
	data->count = (uint8_t)res.count;
	if ((res.count > 1U) || data->manual) {
		evt->type = NFCS_BE_EVT_DISCOVERED;
		evt->count = (uint8_t)res.count;
		return 0;
	}
	fill_other(evt, NFCS_TECH_V, NFCS_PROTO_T5T, BACKEND_NFCV_MAX_XFER, data->vdevs[0].uid,
		   NFCS_DIG_NFCV_UID_LEN);

	return 0;
}
#endif

/* One technology other than NFC-A. 0 with an event, -EAGAIN, -EIO or -ECANCELED. */
static int poll_one_tech(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
			 struct nfcs_backend_event *evt, enum nfcs_tech tech)
{
	enum nfcs_bitrate rate = NFCS_BITRATE_106;
	uint32_t gt_us = 0U;
	int ret = -ENOTSUP;

	if (tech == NFCS_TECH_B) {
		gt_us = NFCS_DIG_NFCB_GT_US;
	} else if (tech == NFCS_TECH_F) {
		rate = NFCS_BITRATE_212;
		gt_us = NFCS_DIG_NFCF_GT_US;
	} else {
		rate = NFCS_BITRATE_V_26;
		gt_us = NFCS_DIG_NFCV_GT_US;
	}

	if (!data->held) {
		ret = nfcs_rf_claim_attached(cfg->rf);
		if (ret != 0) {
			return radio_error(cfg, data, "claim", ret);
		}
		data->held = true;
		data->release_owed = false;
	}
	ret = nfcs_rf_set_mode(cfg->rf, NFCS_RF_ROLE_POLL, tech, rate, rate);
	if (ret != 0) {
		return radio_error(cfg, data, "poll mode", ret);
	}
	ret = nfcs_rf_field(cfg->rf, true);
	if (ret != 0) {
		return radio_error(cfg, data, "field on", ret);
	}
	ret = sleep_until(cfg, data, after_us(gt_us));
	if (ret != 0) {
		return ret;
	}

	ret = other_enter(data);
	if (ret != 0) {
		return ret;
	}
	ret = -ENOTSUP;
#if defined(CONFIG_NFC_STACK_POLL_B)
	if (tech == NFCS_TECH_B) {
		ret = poll_b(cfg, data, evt);
	}
#endif
#ifdef CONFIG_NFC_STACK_POLL_F
	if (tech == NFCS_TECH_F) {
		ret = poll_f(cfg, data, evt);
	}
#endif
#ifdef CONFIG_NFC_STACK_POLL_V
	if (tech == NFCS_TECH_V) {
		ret = poll_v(cfg, data, evt);
	}
#endif
	other_leave(data);
	if (ret == 0) {
		data->active_tech = (uint8_t)tech;
		data->index = 0U;
		if (evt->type == NFCS_BE_EVT_DISCOVERED) {
			/* NFC-B, NFC-V: the devices are in bdevs or vdevs, data->count of them. */
			set_state(data, NFCS_DIGITAL_CANDIDATES,
				  (data->count > 1U) ? "several devices"
						     : "one device, manual choice");
			return 0;
		}
		data->count = 1U;
		if (data->manual) {
			data->other = evt->target;
			set_state(data, NFCS_DIGITAL_CANDIDATES, "one device, manual choice");
			evt->type = NFCS_BE_EVT_DISCOVERED;
			evt->count = 1U;
			return 0;
		}
		set_state(data, NFCS_DIGITAL_ACTIVE, "device of another technology activated");
		return 0;
	}
	if (ret == -ECANCELED) {
		return ret;
	}
	if (!air_error(ret)) {
		/* The radio refused the activity's call (-EIO, -EINVAL, ...): not "nothing". */
		return radio_error(cfg, data, "poll", ret);
	}
	LOG_DBG("technology %d: nothing reported (%d)", (int)tech, ret);

	return no_event(cfg, data, "nothing answered");
}

/* One poll: each technology asked for, in order, until one reports. */
static int poll_once(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
		     struct nfcs_backend_event *evt)
{
	static const enum nfcs_tech order[] = {NFCS_TECH_B, NFCS_TECH_F, NFCS_TECH_V};
	int ret = -EAGAIN;

	if ((data->poll_techs & NFCS_TECH_BIT(NFCS_TECH_A)) != 0U) {
		ret = poll_a(cfg, data, evt);
		if (ret != -EAGAIN) {
			return ret;
		}
	}
	for (size_t i = 0; i < ARRAY_SIZE(order); i++) {
		if ((data->poll_techs & NFCS_TECH_BIT(order[i])) != 0U) {
			ret = poll_one_tech(cfg, data, evt, order[i]);
			if (ret != -EAGAIN) {
				return ret;
			}
		}
	}

	return ret;
}

static int dig_get_caps(const struct nfcs_backend *be, struct nfcs_backend_caps *caps)
{
	ARG_UNUSED(be);

	caps->poll_techs = BACKEND_TECHS;
	caps->listen_techs = 0U;
	caps->max_xfer = NFCS_DIGITAL_MAX_XFER;
	caps->max_targets = NFCS_ACT_NFCA_DEVICES_LIMIT;

	return 0;
}

static int dig_discovery_start(const struct nfcs_backend *be, const struct nfcs_discovery_cfg *cfg)
{
	const struct nfcs_digital_config *config = be->config;
	struct nfcs_digital_data *data = be->data;
	int ret;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("discovery_start: cancelled");
		return -ECANCELED;
	}
	/*
	 * A new session: a reset owed by a start that failed, or by a stop that
	 * failed, is no longer owed, since no stop() followed to make it.
	 */
	data->reset_owed = false;

	if (cfg == NULL) {
		LOG_DBG("discovery_start: no configuration");
		return -EINVAL;
	}

	if ((cfg->poll_techs == 0U) || ((cfg->poll_techs & ~(uint32_t)BACKEND_TECHS) != 0U)) {
		LOG_DBG("discovery_start: poll techs 0x%x, this build polls 0x%x", cfg->poll_techs,
			(unsigned int)BACKEND_TECHS);
		return -ENOTSUP;
	}

	for (int t = 0; t < (int)NFCS_TECH_COUNT; t++) {
		if (((cfg->poll_techs & NFCS_TECH_BIT(t)) != 0U) &&
		    ((nfcs_rf_tiers(config->rf, NFCS_RF_ROLE_POLL, t) & NFCS_TIER_RF) == 0U)) {
			LOG_DBG("discovery_start: the radio has no RF tier for poll technology %d",
				t);
			return -ENOTSUP;
		}
	}

	if (data->state != (uint8_t)NFCS_DIGITAL_IDLE) {
		LOG_DBG("discovery_start: in %s", state_name[data->state]);
		return -EBUSY;
	}

	/*
	 * The radio has one user at a time: attached, it refuses direct claims
	 * until stop(), and a radio claimed directly keeps the backend out.
	 */
	ret = nfcs_rf_attach(config->rf);
	if (ret != 0) {
		LOG_DBG("discovery_start: the radio refused the attach (%d)", ret);
		return ret;
	}
	data->attached = true;
	data->poll_techs = (uint8_t)cfg->poll_techs;
	data->manual = (cfg->flags & NFCS_DISCOVERY_SELECT_MANUAL) != 0U;
	data->start_until = sys_timepoint_calc(K_MSEC(CONFIG_NFC_STACK_DIGITAL_POLL_START_MS));
	nfcs_rf_tap_set(config->rf, data->tap, data->tap_user);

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
			LOG_DBG("wait_event: radio error dropping candidates");
			return -EIO;
		}
		break;
	case NFCS_DIGITAL_SELECTED:
		if (data->active_tech == (uint8_t)NFCS_TECH_B) {
			ret = other_enter(data);
			if (ret != 0) {
				return ret;
			}
			ret = activate_b(cfg, data, data->index, (enum nfcs_protocol)data->proto,
					 evt);
			other_leave(data);
			if ((ret == -EIO) || (ret == -ECANCELED)) {
				return ret;
			}
			if (ret != 0) {
				ret = no_event(cfg, data, "activation failed on air");
				if (ret == -EAGAIN) {
					LOG_DBG("wait_event: chosen device gone, DEACTIVATED");
					evt->type = NFCS_BE_EVT_DEACTIVATED;
					return 0;
				}
				return ret;
			}
			set_state(data, NFCS_DIGITAL_ACTIVE, "chosen device activated");
			return 0;
		}
		if (data->active_tech == (uint8_t)NFCS_TECH_V) {
			/* A Type 5 device is activated by its UID in every command: nothing on air.
			 */
			fill_other(evt, NFCS_TECH_V, NFCS_PROTO_T5T, BACKEND_NFCV_MAX_XFER,
				   data->vdevs[data->index].uid, NFCS_DIG_NFCV_UID_LEN);
			set_state(data, NFCS_DIGITAL_ACTIVE, "chosen device reported");
			return 0;
		}
		if (data->active_tech != (uint8_t)NFCS_TECH_A) {
			/* Activated by the poll; nothing goes on air. */
			evt->type = NFCS_BE_EVT_ACTIVATED;
			evt->target = data->other;
			(void)memset(&evt->iso_dep, 0, sizeof(evt->iso_dep));
			set_state(data, NFCS_DIGITAL_ACTIVE, "chosen device reported");
			return 0;
		}
		ret = activate(cfg, data, data->index, (enum nfcs_protocol)data->proto, evt,
			       "chosen device activated");
		if (ret == -EAGAIN) {
			/* Failed on air: field off, POLLING; polling on could pick another card. */
			LOG_DBG("wait_event: chosen device gone, DEACTIVATED");
			evt->type = NFCS_BE_EVT_DEACTIVATED;
			return 0;
		}
		return ret;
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
		ret = gap_wait(cfg, data, until);
		if (ret != 0) {
			return ret;
		}
	}
}

static int dig_candidates(const struct nfcs_backend *be, struct nfcs_candidate *out, uint8_t cap,
			  uint8_t *count)
{
	const struct nfcs_digital_data *data = be->data;
	uint8_t n;

	if (data->state != (uint8_t)NFCS_DIGITAL_CANDIDATES) {
		LOG_DBG("candidates: in %s", state_name[data->state]);
		return -EBUSY;
	}

	n = MIN(cap, data->count);
	if (data->active_tech == (uint8_t)NFCS_TECH_B) {
		for (uint8_t i = 0U; i < n; i++) {
			const struct nfcs_act_nfcb_dev *dev = &data->bdevs[i];

			(void)memset(&out[i], 0, sizeof(out[i]));
			out[i].tech = NFCS_TECH_B;
			(void)memcpy(out[i].id, dev->res.nfcid0, NFCS_DIG_NFCB_NFCID0_LEN);
			out[i].id_len = NFCS_DIG_NFCB_NFCID0_LEN;
			(void)memcpy(out[i].nfcb.sensb_res, dev->sensb_res, dev->sensb_res_len);
			out[i].nfcb.sensb_res_len = dev->sensb_res_len;
			out[i].protocols = (uint8_t)BIT(protocol_of_b(dev));
		}
		n = 0U;
	} else if (data->active_tech == (uint8_t)NFCS_TECH_V) {
		for (uint8_t i = 0U; i < n; i++) {
			(void)memset(&out[i], 0, sizeof(out[i]));
			out[i].tech = NFCS_TECH_V;
			(void)memcpy(out[i].id, data->vdevs[i].uid, NFCS_DIG_NFCV_UID_LEN);
			out[i].id_len = NFCS_DIG_NFCV_UID_LEN;
			out[i].protocols = (uint8_t)BIT(NFCS_PROTO_T5T);
		}
		n = 0U;
	} else if ((data->active_tech != (uint8_t)NFCS_TECH_A) && (n > 0U)) {
		(void)memset(&out[0], 0, sizeof(out[0]));
		out[0].tech = data->other.tech;
		(void)memcpy(out[0].id, data->other.id, data->other.id_len);
		out[0].id_len = data->other.id_len;
		out[0].protocols = (uint8_t)BIT(data->other.protocol);
		n = 0U;
	} else {
		/* NFC-A, or no candidate: listed below. */
	}
	for (uint8_t i = 0U; i < n; i++) {
		const struct nfcs_act_nfca_device *dev = &data->devs[i];

		(void)memset(&out[i], 0, sizeof(out[i]));
		out[i].tech = NFCS_TECH_A;
		(void)memcpy(out[i].id, dev->nfcid1, dev->nfcid1_len);
		out[i].id_len = dev->nfcid1_len;
		(void)memcpy(out[i].nfca.sens_res, dev->sens_res, sizeof(out[i].nfca.sens_res));
		out[i].nfca.sel_res = dev->sel_res;
		out[i].protocols = protocols_of(dev);
	}
	*count = data->count;

	return 0;
}

static int dig_select(const struct nfcs_backend *be, uint8_t index, enum nfcs_protocol protocol)
{
	struct nfcs_digital_data *data = be->data;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("select: cancelled");
		return -ECANCELED;
	}

	if (data->state != (uint8_t)NFCS_DIGITAL_CANDIDATES) {
		LOG_DBG("select: in %s", state_name[data->state]);
		return -EBUSY;
	}

	if (index >= data->count) {
		LOG_DBG("select: index %u of %u candidates", index, data->count);
		return -EINVAL;
	}

	if (data->active_tech == (uint8_t)NFCS_TECH_B) {
		if (protocol != protocol_of_b(&data->bdevs[index])) {
			LOG_DBG("select: candidate %u does not offer protocol %d", index,
				(int)protocol);
			return -EINVAL;
		}
	} else if (data->active_tech == (uint8_t)NFCS_TECH_V) {
		if (protocol != NFCS_PROTO_T5T) {
			LOG_DBG("select: candidate %u does not offer protocol %d", index,
				(int)protocol);
			return -EINVAL;
		}
	} else if (data->active_tech != (uint8_t)NFCS_TECH_A) {
		if (protocol != data->other.protocol) {
			LOG_DBG("select: the device offers protocol %d, not %d",
				(int)data->other.protocol, (int)protocol);
			return -EINVAL;
		}
	} else if (((unsigned int)protocol >= (unsigned int)BITS_PER_BYTE) ||
		   ((protocols_of(&data->devs[index]) & BIT(protocol)) == 0U)) {
		LOG_DBG("select: candidate %u does not offer protocol %d", index, (int)protocol);
		return -EINVAL;
	} else {
		/* The candidate offers the protocol. */
	}

	data->index = index;
	data->proto = (uint8_t)protocol;
	LOG_DBG("select: candidate %u, protocol %d", index, (int)protocol);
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
	ret = nfcs_act_nfca_activate(cfg->rf, &data->cancelled, dev);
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
	ret = nfcs_dig_t2t_exchange(cfg->rf, &data->cancelled, xfer, data->buf, sizeof(data->buf),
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
							 NFCS_DIG_T2T_SECTOR_SELECT_2, 0U, 0U};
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

	ret = nfcs_dig_t2t_exchange(cfg->rf, &data->cancelled, &sel, data->buf, sizeof(data->buf),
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
	(void)memset(&tx[1], 0x00, NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN - 1U);
	sel.tx_len = NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN;
	sel.timeout = T2T_SEL2_TIMEOUT;
	ret = nfcs_dig_t2t_exchange(cfg->rf, &data->cancelled, &sel, data->buf, sizeof(data->buf),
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

	first = nfcs_dig_t2t_exchange(cfg->rf, &data->cancelled, xfer, data->buf, sizeof(data->buf),
				      &cut);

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
	return nfcs_dig_t2t_exchange(cfg->rf, &data->cancelled, xfer, data->buf, sizeof(data->buf),
				     &cut);
}

/*
 * The caller's timeout as a frame wait in carrier periods, at most @p max.
 * A timeout is relative or absolute (xfer.h); the time left from now is
 * taken through a time point, never from the raw ticks, which an absolute
 * timeout encodes otherwise.
 */
static uint32_t xfer_wait_fc(k_timeout_t timeout, uint32_t max)
{
	k_timeout_t left = sys_timepoint_timeout(sys_timepoint_calc(timeout));
	uint64_t us = k_ticks_to_us_ceil64((uint64_t)left.ticks);

	if (us > ((uint64_t)max * USEC_PER_SEC / 13560000U)) {
		return max;
	}

	return MAX((uint32_t)(us * 13560000U / USEC_PER_SEC), 1U);
}

/* NFC-V: the Type 5 exchange with its resends (activity_nfcv.h). */
static int nfcv_exchange(const struct nfcs_digital_config *cfg, struct nfcs_xfer *xfer)
{
#ifdef CONFIG_NFC_STACK_POLL_V
	return nfcs_dig_nfcv_exchange_rf(cfg->rf, xfer);
#else
	ARG_UNUSED(cfg);
	ARG_UNUSED(xfer);
	return -ENOTSUP;
#endif
}

/*
 * NFC-F: one frame, CRC_F by the radio. CHOSEN: @c tx and @c rx are the
 * command and the answer without LEN, which is added and taken off here
 * (Digital 2.3 section 8.4, Req 8.4.1.3); one try, no resend.
 */
static int nfcf_exchange(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data,
			 struct nfcs_xfer *xfer)
{
	struct nfcs_rf_frame f = {
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = data->buf,
		.tx_bits = (xfer->tx_len + 1U) * 8U,
		.fwt_fc =
			xfer_wait_fc(xfer->timeout,
				     nfcs_rf_limit(cfg->rf, NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_F)),
		.rx = data->buf,
		.rx_cap = sizeof(data->buf),
	};
	size_t n;
	int ret;

	if (xfer->tx_len > BACKEND_NFCF_MAX_XFER) {
		return -EMSGSIZE;
	}
	if (f.fwt_fc == 0U) {
		f.fwt_fc = 1U;
	}
	data->buf[0] = (uint8_t)(xfer->tx_len + 1U);
	(void)memcpy(&data->buf[1], xfer->tx, xfer->tx_len);
	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		f.flags = NFCS_RF_TX_CRC | NFCS_RF_NO_RX;
		f.rx = NULL;
		f.rx_cap = 0U;
	}
	ret = nfcs_rf_transceive(cfg->rf, &f);
	if ((ret != 0) || ((xfer->flags & NFCS_XFER_NO_RX) != 0U)) {
		return ret;
	}
	n = f.rx_bits / 8U;
	if ((n == 0U) || (data->buf[0] != n)) {
		return -EPROTO;
	}
	if (n - 1U > xfer->rx_cap) {
		return -EMSGSIZE;
	}
	(void)memcpy(xfer->rx, &data->buf[1], n - 1U);
	xfer->rx_len = n - 1U;
	xfer->rx_last_bits = 0U;

	return 0;
}

/*
 * NFC-B without ISO-DEP: one frame as it is, CRC_B by the radio (Digital 2.3
 * section 7.4); @c tx and @c rx are the command and the answer without it.
 * CHOSEN: one try, no resend; the wait is the caller's timeout, bounded by
 * the radio's longest.
 */
static int nfcb_exchange(const struct nfcs_digital_config *cfg, struct nfcs_xfer *xfer)
{
	bool no_rx = (xfer->flags & NFCS_XFER_NO_RX) != 0U;
	struct nfcs_rf_frame f = {
		.flags = no_rx ? (NFCS_RF_TX_CRC | NFCS_RF_NO_RX)
			       : (NFCS_RF_TX_CRC | NFCS_RF_RX_CRC),
		.tx = xfer->tx,
		.tx_bits = xfer->tx_len * 8U,
		.fwt_fc =
			xfer_wait_fc(xfer->timeout,
				     nfcs_rf_limit(cfg->rf, NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_B)),
		.rx = no_rx ? NULL : xfer->rx,
		.rx_cap = no_rx ? 0U : xfer->rx_cap,
	};
	int ret;

	if (xfer->tx_len > BACKEND_NFCB_MAX_XFER) {
		return -EMSGSIZE;
	}
	if (f.fwt_fc == 0U) {
		f.fwt_fc = 1U;
	}
	ret = nfcs_rf_transceive(cfg->rf, &f);
	if ((ret != 0) || no_rx) {
		return ret;
	}
	if ((f.rx_bits % 8U) != 0U) {
		return -EBADMSG;
	}
	xfer->rx_len = f.rx_bits / 8U;
	xfer->rx_last_bits = 0U;

	return 0;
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

	if (data->state != (uint8_t)NFCS_DIGITAL_ACTIVE) {
		LOG_DBG("exchange: in %s, no active target", state_name[data->state]);
		return -ENOTCONN;
	}

	if (data->active_tech == (uint8_t)NFCS_TECH_V) {
		ret = IS_ENABLED(CONFIG_NFC_STACK_POLL_V) ? nfcv_exchange(cfg, xfer) : -ENOTSUP;
	} else if (data->active_tech == (uint8_t)NFCS_TECH_F) {
		ret = nfcf_exchange(cfg, data, xfer);
	} else if ((data->active_tech == (uint8_t)NFCS_TECH_B) &&
		   (data->proto == (uint8_t)NFCS_PROTO_NONE)) {
		ret = nfcb_exchange(cfg, xfer);
	} else if (IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) &&
		   ((data->active_tech == (uint8_t)NFCS_TECH_B) ||
		    IS_ISODEP(&data->devs[data->index]))) {
		ret = nfcs_dig_isodep_exchange(cfg->rf, &data->cancelled, &data->isodep, xfer,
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

/*
 * The wait from a release to the next poll: the poll period, or after a
 * field reset tFIELD_OFF alone, as close to it as the tick allows (Activity
 * 2.3 Req 7.1.1.1 and the NOTE to Symbol 2 of section 9.2.3: a reset time
 * near tFIELD_OFF is recommended).
 */
static uint64_t release_gap_us(enum nfcs_release mode)
{
	return (mode == NFCS_RELEASE_FIELD_RESET) ? (uint64_t)NFCS_ACT_FIELD_OFF_US : POLL_GAP_US;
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

	if ((mode != NFCS_RELEASE_SLEEP) && (mode != NFCS_RELEASE_DROP) &&
	    (mode != NFCS_RELEASE_FIELD_RESET)) {
		LOG_DBG("deactivate: mode %d", mode);
		return -EINVAL;
	}

	if (data->state != (uint8_t)NFCS_DIGITAL_ACTIVE) {
		LOG_DBG("deactivate: in %s, no active target", state_name[data->state]);
		return -ENOTCONN;
	}

	if (data->active_tech != (uint8_t)NFCS_TECH_A) {
		/*
		 * CHOSEN: NFC-B, NFC-F and NFC-V targets are released as with DROP
		 * (the field goes off); an ISO-DEP target of NFC-B gets its
		 * S(DESELECT) first with SLEEP, as on NFC-A.
		 */
		if ((data->active_tech == (uint8_t)NFCS_TECH_B) &&
		    (data->proto == (uint8_t)NFCS_PROTO_ISO_DEP) && (mode == NFCS_RELEASE_SLEEP) &&
		    IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP)) {
			ret = nfcs_dig_isodep_deselect(cfg->rf, &data->cancelled, data->buf,
						       sizeof(data->buf));
			LOG_DBG("deactivate: S(DESELECT) on NFC-B (%d)", ret);
			if (atomic_get(&data->cancelled) != 0) {
				return -ECANCELED;
			}
		}
		if ((field_off(cfg, data) != 0) || (give_radio(cfg, data) != 0)) {
			LOG_DBG("deactivate: field off or release failed, still active");
			return -EIO;
		}
		data->active_tech = NFCS_TECH_A;
		to_polling(data, "released", release_gap_us(mode));
		return 0;
	}

	if (IS_ISODEP(dev) && (mode == NFCS_RELEASE_SLEEP)) {
		/* Activity 2.3 Req 9.6.5.1. */
		ret = nfcs_dig_isodep_deselect(cfg->rf, &data->cancelled, data->buf,
					       sizeof(data->buf));
		if ((ret == -ETIMEDOUT) || (ret == -EBADMSG) || (ret == -EPROTO)) {
			/* The field goes off next, which ends the card's session. */
			LOG_DBG("deactivate: no clean S(DESELECT) response (%d), released all the "
				"same",
				ret);
		} else if (ret != 0) {
			LOG_DBG("deactivate: S(DESELECT) failed (%d), still active", ret);
			return ret;
		} else {
			/* S(DESELECT) answered. */
		}
		/* An abort() during the S(DESELECT): state unchanged, stop() follows. */
		if (atomic_get(&data->cancelled) != 0) {
			LOG_DBG("deactivate: cancelled during S(DESELECT), still active");
			return -ECANCELED;
		}
	} else if (mode == NFCS_RELEASE_SLEEP) {
		/* Activity 2.3 Reqs 9.6.6.1 and 9.6.6.2. */
		ret = nfcs_act_nfca_sleep(cfg->rf, &data->cancelled, dev);
		if (ret != 0) {
			LOG_DBG("deactivate: SLP_REQ failed (%d), still active", ret);
			return ret;
		}
		/* An abort() during the SLP_REQ: state unchanged, stop() follows. */
		if (atomic_get(&data->cancelled) != 0) {
			LOG_DBG("deactivate: cancelled during SLP_REQ, still active");
			return -ECANCELED;
		}
	} else {
		/* Release by dropping the field: nothing to send. */
	}

	/*
	 * Field off and the radio given back before the sleep list is changed,
	 * so that -EIO leaves nothing remembered. After -EIO the state stays
	 * ACTIVE and the field may be off: after a failed field-off the radio
	 * is still held, after a failed release it is owed one
	 * (give_radio()); stop() releases what is left.
	 */
	err = field_off(cfg, data);
	if (err != 0) {
		LOG_DBG("deactivate: field off failed (%d), still active", err);
		return -EIO;
	}

	if (give_radio(cfg, data) != 0) {
		LOG_DBG("deactivate: release failed, still active");
		return -EIO;
	}

	if (mode == NFCS_RELEASE_SLEEP) {
		nfcs_digital_slept_add(data, dev);
	}

	to_polling(data,
		   (mode == NFCS_RELEASE_SLEEP)  ? "released with SLEEP"
		   : (mode == NFCS_RELEASE_DROP) ? "released with DROP"
						 : "released with a field reset",
		   release_gap_us(mode));

	return 0;
}

/*
 * Device Activation of the active NFC-A target, in place (header,
 * reactivate()). One ALL_REQ more when the first gets no answer: a card
 * still in ACTIVE_A takes the first as OTHER, does not answer and returns to
 * IDLE (Activity 2.3 Req 6.6.1.5), from where the second wakes it.
 */
#define REACTIVATE_TRIES 2

static int dig_reactivate(const struct nfcs_backend *be, struct nfcs_backend_event *evt)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;
	struct nfcs_act_nfca_device *dev = &data->devs[data->index];
	int ret = -ETIMEDOUT;

	if (atomic_get(&data->cancelled) != 0) {
		LOG_DBG("reactivate: cancelled");
		return -ECANCELED;
	}
	if (data->state != (uint8_t)NFCS_DIGITAL_ACTIVE) {
		LOG_DBG("reactivate: in %s, no active target", state_name[data->state]);
		return -ENOTCONN;
	}
	if (data->active_tech != (uint8_t)NFCS_TECH_A) {
		LOG_DBG("reactivate: technology %u", data->active_tech);
		return -ENOTSUP;
	}

	if (IS_ISODEP(dev)) {
		/* Its answer is not needed: the card may be the one that stopped answering. */
		ret = nfcs_dig_isodep_deselect(cfg->rf, &data->cancelled, data->buf,
					       sizeof(data->buf));
		LOG_DBG("reactivate: S(DESELECT) (%d)", ret);
		if ((ret == -EIO) || (ret == -ECANCELED)) {
			return ret;
		}
	}

	for (int i = 0; i < REACTIVATE_TRIES; i++) {
		dev->asleep = true;
		ret = nfcs_act_nfca_activate(cfg->rf, &data->cancelled, dev);
		if (ret != -ETIMEDOUT) {
			break;
		}
		LOG_DBG("reactivate: no answer to the activation, try %d", i + 1);
	}
	if (IS_ISODEP(dev) && (ret == 0)) {
		ret = nfcs_dig_isodep_activate(cfg->rf, &data->cancelled, cfg->wake, &data->isodep,
					       data->buf, sizeof(data->buf));
	}
	if ((ret == -EIO) || (ret == -ECANCELED)) {
		LOG_DBG("reactivate: %d, still active", ret);
		return ret;
	}
	if (ret != 0) {
		LOG_DBG("reactivate: the device did not come back (%d), released", ret);
		if ((field_off(cfg, data) != 0) || (give_radio(cfg, data) != 0)) {
			return -EIO;
		}
		to_polling(data, "device did not come back", POLL_GAP_US);
		return -ENOTCONN;
	}

	/* A new activation: sector 0, no SECTOR SELECT started (header, exchange()). */
	data->t2t_ss_started = false;
	data->t2t_ss_p2_due = false;
	data->t2t_sector = 0U;
	fill_activated(evt, dev, &data->isodep);
	LOG_DBG("reactivate: device active again");

	return 0;
}

static int dig_presence(const struct nfcs_backend *be)
{
	struct nfcs_digital_data *data = be->data;

	if (data->state == (uint8_t)NFCS_DIGITAL_ACTIVE) {
		LOG_DBG("presence: cannot tell without a tag command");
		return -EAGAIN;
	}

	LOG_DBG("presence: in %s, no active target", state_name[data->state]);

	return -ENOTCONN;
}

#ifdef CONFIG_NFC_STACK_POLL_F
/*
 * Type 3 polling (header, t3t_poll()): one SENSF_REQ at 212 kbit/s, the
 * rate the target was found at, and its answer as rw.h stores it.
 */
static int dig_t3t_poll(const struct nfcs_backend *be, uint16_t sc, uint8_t rc, uint8_t tsn,
			uint8_t *res, size_t res_cap, size_t *res_count)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;
	struct nfcs_dig_nfcf_sensf r;
	bool valid = false;
	int ret;

	ARG_UNUSED(res_cap);
	*res_count = 0U;
	if (atomic_get(&data->cancelled) != 0) {
		return -ECANCELED;
	}
	if (data->state != NFCS_DIGITAL_ACTIVE) {
		return -ENOTCONN;
	}
	if (data->active_tech != NFCS_TECH_F) {
		return -ENOTSUP;
	}
	ret = other_enter(data);
	if (ret != 0) {
		return ret;
	}
	ret = nfcs_act_nfcf_poll(cfg->rf, NFCS_BITRATE_212, sc, rc, tsn, &r, &valid);
	other_leave(data);
	if ((ret == -EIO) || (ret == -ECANCELED) || (ret == -EINVAL)) {
		return ret;
	}
	if (ret != 0) {
		/* Any other error of the radio is its misbehaving here (header, Run context). */
		LOG_DBG("T3T poll: radio %d", ret);
		return -EIO;
	}
	if (valid) {
		(void)memcpy(&res[0], r.nfcid2, NFCS_DIG_NFCF_NFCID2_LEN);
		(void)memcpy(&res[NFCS_DIG_NFCF_NFCID2_LEN], r.pad, sizeof(r.pad));
		res[NFCS_T3T_POLL_RD] = r.has_rd ? r.rd[0] : 0xFFU;
		res[NFCS_T3T_POLL_RD + 1U] = r.has_rd ? r.rd[1] : 0xFFU;
		*res_count = 1U;
	}
	LOG_DBG("T3T poll: SC %04x RC %u TSN %02x, %zu response", sc, rc, tsn, *res_count);

	return 0;
}
#endif

/* Any thread or an interrupt: no logging, no blocking. */
static void dig_abort(const struct nfcs_backend *be)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;

	(void)atomic_set(&data->cancelled, 1);
	k_sem_give(cfg->wake);
	/*
	 * The wait between polls may be the radio's low-power card detection,
	 * which only nfcs_rf_abort() ends (rf.h, Abort), and an NFC-B, NFC-F or
	 * NFC-V activity reads only the radio's abort (other_enter()). After the
	 * flag above, so that a claim that clears the radio's abort, or an
	 * activity about to start, sees the flag. Only an attached radio is the
	 * backend's to abort.
	 */
	if (data->attached &&
	    ((atomic_get(&data->in_other) != 0) ||
	     (IS_ENABLED(CONFIG_NFC_STACK_POLL_LPCD) && nfcs_rf_has(cfg->rf, NFCS_RF_FEAT_LPCD)))) {
		nfcs_rf_abort(cfg->rf);
	}
}

/*
 * After a fault: the radio is taken for this call alone (the stop may come
 * from a thread other than the one that owned it), its chip reset
 * (nfcs_rf_chip_reset(), which brings it back as after a claim) and the radio
 * given back, which leaves it in its lowest-power state. 0 or -EIO, the fault
 * record holding the cause.
 */
static int chip_reset(const struct nfcs_digital_config *cfg, struct nfcs_digital_data *data)
{
	int err = data->attached ? nfcs_rf_claim_attached(cfg->rf) : nfcs_rf_claim(cfg->rf);

	if (err == 0) {
		data->held = true;
		data->release_owed = false;
		err = nfcs_rf_chip_reset(cfg->rf);
		if ((give_radio(cfg, data) != 0) && (err == 0)) {
			err = -EIO;
		}
	}
	if (err != 0) {
		LOG_DBG("stop: the chip did not reset (%d)", err);
		fault_note(data, err);
		return -EIO;
	}
	LOG_DBG("stop: the chip reset after a fault");

	return 0;
}

static int dig_stop(const struct nfcs_backend *be)
{
	const struct nfcs_digital_config *cfg = be->config;
	struct nfcs_digital_data *data = be->data;
	/* A fault before the stop: not the failure of a step of the stop itself. */
	bool reset = data->reset_owed;
	int ret = 0;

	/* A note no fault() took is not this stop's: only the stop's own failures count. */
	data->fault = (struct nfcs_fault){.layer = NFCS_FAULT_NONE};

	/*
	 * Touch the radio only if it is the backend's to touch: a radio claimed
	 * directly keeps its field whatever a stopped stack does. A release
	 * owed (a failed one before) is given again: claimed for that alone.
	 */
	if (data->held) {
		/*
		 * nfcs_rf_release() alone, which switches the field off itself:
		 * stop() may come from another thread than the owner, and rf.h
		 * lets that thread call nothing else on the radio.
		 */
		data->field_on_ok = after_us(NFCS_ACT_FIELD_OFF_US);
		ret = give_radio(cfg, data);
		nfcs_digital_trace_field(cfg->rf, false, state_name[data->state], ret);
	} else if (data->release_owed) {
		ret = data->attached ? nfcs_rf_claim_attached(cfg->rf) : nfcs_rf_claim(cfg->rf);
		if (ret == 0) {
			data->held = true;
			ret = give_radio(cfg, data);
		} else {
			LOG_DBG("stop: the release owed cannot be given (%d)", ret);
			ret = -EIO;
		}
	} else {
		LOG_DBG("stop: the radio is not held");
	}
	if (reset && (chip_reset(cfg, data) != 0)) {
		ret = -EIO;
	}
	/* The one place the reset is no longer owed. */
	data->reset_owed = false;
	/* A new discovery polls at once, once tFIELD_OFF since the last field-off has passed. */
	data->next_poll = data->field_on_ok;

	/* A give left on wake costs sleep_until() one more loop, nothing else. */
	(void)atomic_set(&data->cancelled, 0);
	data->count = 0U;
	data->index = 0U;
	/* The devices are gone with the run: only a poll fills another technology's array. */
	data->active_tech = NFCS_TECH_A;
	if (data->slept_count != 0U) {
		LOG_DBG("sleep list: emptied");
	}
	data->slept_count = 0U;
	set_state(data, NFCS_DIGITAL_IDLE, "stopped");
	/* After the release: from here on a direct claim may take the radio. */
	if (data->attached) {
		nfcs_rf_tap_set(cfg->rf, NULL, NULL);
		/* Detached all the same; a failed clean-up (the chip not suspended) is -EIO. */
		if (nfcs_rf_detach(cfg->rf) == -EIO) {
			LOG_DBG("stop: the radio's detach failed");
			ret = -EIO;
		}
		data->attached = false;
	}

	if (ret != 0) {
		LOG_DBG("stop: the radio did not release (%d)", ret);
	}

	return ret;
}

/* Only while no discovery runs (backend.h): the radio gets it at the next attach. */
static int dig_set_tap(const struct nfcs_backend *be, nfcs_frame_tap tap, void *user)
{
	struct nfcs_digital_data *data = be->data;

	data->tap = tap;
	data->tap_user = user;
	LOG_DBG("frame tap %s", (tap != NULL) ? "set" : "cleared");

	return 0;
}

/*
 * backend.h, fault(): hand on and clear what showed the -EIO an op just
 * returned (the radio's own -EIO when no place noted a cause), and owe the chip
 * the reset that the next stop makes.
 */
static int dig_fault(const struct nfcs_backend *be, struct nfcs_fault *out)
{
	struct nfcs_digital_data *data = be->data;

	data->reset_owed = true;
	if (data->fault.layer == NFCS_FAULT_NONE) {
		fault_note(data, -EIO);
	}
	*out = data->fault;
	data->fault = (struct nfcs_fault){.layer = NFCS_FAULT_NONE};

	return 0;
}

const struct nfcs_backend_api nfcs_digital_api = {
	.get_caps = dig_get_caps,
	.discovery_start = dig_discovery_start,
	.wait_event = dig_wait_event,
	.select = dig_select,
	.candidates = dig_candidates,
	.exchange = dig_exchange,
	.send = dig_send,
	.deactivate = dig_deactivate,
	.presence = dig_presence,
	.abort = dig_abort,
	.stop = dig_stop,
	.set_tap = dig_set_tap,
	.reactivate = dig_reactivate,
#ifdef CONFIG_NFC_STACK_POLL_F
	.t3t_poll = dig_t3t_poll,
#endif
	.fault = dig_fault,
};
