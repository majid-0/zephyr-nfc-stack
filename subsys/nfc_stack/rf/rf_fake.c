/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, section 6.6.3 (Tables 10 and 11, SENS_RES);
 *          NFC Forum NCI 2.0, section 6.1.8 (Tables 33 and 34, Listen A parameters)
 */

/* A scripted radio provider; see rf_fake.h. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "rf_fake.h"

/*
 * Bits of the NFC-A identity a host can set through the Listen A parameters
 * of NCI 2.0 Table 33: the NFCID1 size bits (b8 b7) and the bit frame SDD
 * value (b5 to b1) of SENS_RES byte 1, with b6 RFU (Digital 2.3 Table 10);
 * the platform configuration (b4 to b1) of SENS_RES byte 2, with b8 to b5
 * RFU (Digital 2.3 Table 11); and the NFC-DEP (b6) and ISO-DEP (b5) bits of
 * SEL_RES (NCI 2.0 Table 34).
 */
#define FAKE_RF_SENS_RES1_HOST_BITS 0xDFU
#define FAKE_RF_SENS_RES2_HOST_BITS 0x0FU
#define FAKE_RF_SEL_RES_HOST_BITS   0x60U

/* Collision position written without NFCS_RF_FEAT_COLLISION_POS: the fake's own marker. */
#define FAKE_RF_COLL_BIT_UNKNOWN 0xFFFFU

static struct fake_rf *fake_of(const struct nfcs_rf *rf)
{
	return rf->data;
}

static bool fake_has(const struct nfcs_rf *rf, enum nfcs_rf_feature feature)
{
	return (rf->caps->features & BIT(feature)) != 0U;
}

/* Bookkeeping at the entry of every operation; returns the injected error, if any. */
static int fake_enter(const struct nfcs_rf *rf, enum fake_rf_op op)
{
	struct fake_rf *f = fake_of(rf);
	int err;

	f->calls[op]++;
	f->calls_total++;
	if (!rf->session && f->claimed && op != FAKE_RF_OP_CLAIM && f->claimer != k_current_get()) {
		if ((op == FAKE_RF_OP_RELEASE) || (op == FAKE_RF_OP_LISTEN_STOP)) {
			/* Another thread took the claim (rf.h, Run context). */
			f->claimer = k_current_get();
			f->handovers++;
		} else {
			f->wrong_thread++;
		}
	}
	if (op != FAKE_RF_OP_LISTEN_STOP && nfcs_rf_abort_pending(rf)) {
		f->aborted_at_entry++;
	}
	err = f->fail_next[op];
	f->fail_next[op] = 0;
	return err;
}

/*
 * Wait for a wake-up (abort, a pushed step or change, an unhold) until @p end.
 * Returns -ECANCELED when an abort is pending, -EAGAIN at the end, 0 on any
 * other wake-up; the caller looks again at what it waits for.
 */
static int fake_wait(const struct nfcs_rf *rf, k_timepoint_t end)
{
	struct fake_rf *f = fake_of(rf);
	int ret;

	if (nfcs_rf_abort_pending(rf)) {
		return -ECANCELED;
	}
	ret = k_sem_take(&f->wake, sys_timepoint_timeout(end));
	if (nfcs_rf_abort_pending(rf)) {
		return -ECANCELED;
	}
	return (ret == 0) ? 0 : -EAGAIN;
}

/*
 * Block here when the test holds @p op, until fake_rf_unhold(). An abort does
 * not end it: only the five calls that are never cut short hold (rf_provider.h),
 * and a wake-up by an abort is spurious for them.
 */
static void fake_hold_point(const struct nfcs_rf *rf, enum fake_rf_op op)
{
	struct fake_rf *f = fake_of(rf);

	if (!atomic_test_and_clear_bit(&f->hold_mask, op)) {
		return;
	}
	while (!atomic_cas(&f->unhold, 1, 0)) {
		(void)k_sem_take(&f->wake, K_FOREVER);
	}
}

static void fake_quiet(struct fake_rf *f)
{
	f->field_on = false;
	f->listener = FAKE_RF_LISTENER_OFF;
	f->frame_pending = false;
	f->field_off_evt_due = false;
}

static void fake_record(struct fake_rf *f, const struct nfcs_rf_frame *frame, bool listen)
{
	struct fake_rf_sent *s = &f->sent[f->sent_total % FAKE_RF_SENT_LEN];
	size_t bytes = MIN(DIV_ROUND_UP(frame->tx_bits, 8U), FAKE_RF_FRAME_MAX);

	memset(s, 0, sizeof(*s));
	s->listen = listen;
	s->flags = frame->flags;
	if (frame->tx != NULL) {
		memcpy(s->tx, frame->tx, bytes);
	}
	s->tx_bits = frame->tx_bits;
	if ((frame->flags & NFCS_RF_CALLER_PARITY) != 0U && frame->tx_par != NULL) {
		memcpy(s->tx_par, frame->tx_par,
		       MIN(DIV_ROUND_UP(frame->tx_bits / 8U, 8U), FAKE_RF_PAR_MAX));
	}
	s->fwt_fc = frame->fwt_fc;
	s->role = f->role;
	s->tech = f->tech;
	s->tx_rate = f->tx_rate;
	s->rx_rate = f->rx_rate;
	f->sent_total++;
}

int fake_rf_claim(const struct nfcs_rf *rf)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_CLAIM);

	fake_hold_point(rf, FAKE_RF_OP_CLAIM);
	if (err != 0) {
		return err;
	}
	k_sem_reset(&f->wake);
	fake_quiet(f);
	f->mode_set = false;
	f->claimed = true;
	f->claimer = k_current_get();
	return 0;
}

int fake_rf_release(const struct nfcs_rf *rf)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_RELEASE);

	fake_hold_point(rf, FAKE_RF_OP_RELEASE);
	k_sem_reset(&f->wake);
	fake_quiet(f);
	f->mode_set = false;
	f->claimed = false;
	f->claimer = NULL;
	return err;
}

int fake_rf_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
		     enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_SET_MODE);

	fake_hold_point(rf, FAKE_RF_OP_SET_MODE);
	k_sem_reset(&f->wake);
	if (err == -ENOTSUP) {
		/* A pair of rates refused: refused before anything changes. */
		return err;
	}
	if (err != 0) {
		fake_quiet(f);
		f->mode_set = false;
		return err;
	}
	if (!f->mode_set || f->role != (uint8_t)role || f->tech != (uint8_t)tech) {
		fake_quiet(f);
	}
	f->mode_set = true;
	f->role = (uint8_t)role;
	f->tech = (uint8_t)tech;
	f->tx_rate = (uint8_t)tx_rate;
	f->rx_rate = (uint8_t)rx_rate;
	return 0;
}

int fake_rf_reset(const struct nfcs_rf *rf)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_RESET);

	fake_hold_point(rf, FAKE_RF_OP_RESET);
	k_sem_reset(&f->wake);
	fake_quiet(f);
	f->mode_set = false;
	return err;
}

int fake_rf_chip_reset(const struct nfcs_rf *rf)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_CHIP_RESET);

	fake_hold_point(rf, FAKE_RF_OP_CHIP_RESET);
	fake_quiet(f);
	f->mode_set = false;
	return err;
}

int fake_rf_field(const struct nfcs_rf *rf, bool on)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_FIELD);

	if (on == f->field_on) {
		f->dispatch_breaks++;
	}
	if (err != 0) {
		return err;
	}
	if (on && !f->field_on && f->external_field) {
		return -EAGAIN;
	}
	f->field_on = on;
	return 0;
}

static bool fake_pop_answer(struct fake_rf *f, struct fake_rf_answer *out)
{
	k_spinlock_key_t key = k_spin_lock(&f->lock);
	bool found = f->answer_count > 0U;

	if (found) {
		*out = f->answers[f->answer_head];
		f->answer_head = (f->answer_head + 1U) % FAKE_RF_QUEUE_LEN;
		f->answer_count--;
	}
	k_spin_unlock(&f->lock, key);
	return found;
}

/* Deliver the bits of @p a into @p frame; -EMSGSIZE when they do not fit. */
static int fake_deliver(const struct fake_rf_answer *a, struct nfcs_rf_frame *frame)
{
	size_t bytes = DIV_ROUND_UP(a->bits, 8U);

	if (bytes > frame->rx_cap) {
		return -EMSGSIZE;
	}
	memcpy(frame->rx, a->data, MIN(bytes, FAKE_RF_FRAME_MAX));
	frame->rx_bits = a->bits;
	if ((frame->flags & NFCS_RF_CALLER_PARITY) != 0U && frame->rx_par != NULL) {
		memcpy(frame->rx_par, a->par, MIN(DIV_ROUND_UP(a->bits / 8U, 8U), FAKE_RF_PAR_MAX));
	}
	return 0;
}

/*
 * On a session handle: the frame rules that depend on the technology of the
 * session's target, which only the provider knows (rf_provider.h).
 */
static int fake_session_check(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	const uint32_t a_only = NFCS_RF_SHORT_FRAME | NFCS_RF_SDD_FRAME | NFCS_RF_CALLER_PARITY;
	const uint32_t v_only = NFCS_RF_SPECIAL_FRAME | NFCS_RF_ISOLATED_EOF;
	uint8_t tech = fake_of(rf)->session_tech;
	uint8_t tiers = rf->caps->tiers[NFCS_RF_ROLE_POLL][tech];

	if ((frame->flags & a_only) != 0U && tech != NFCS_TECH_A) {
		return -EINVAL;
	}
	if ((frame->flags & v_only) != 0U) {
		return (tech != NFCS_TECH_V) ? -EINVAL : -ENOTSUP;
	}
	if ((tiers & NFCS_TIER_RF) == 0U &&
	    ((frame->flags & a_only) != 0U || (frame->flags & NFCS_RF_TX_CRC) == 0U ||
	     (frame->flags & (NFCS_RF_RX_CRC | NFCS_RF_NO_RX)) == 0U)) {
		return -ENOTSUP;
	}
	if ((frame->flags & NFCS_RF_CALLER_PARITY) != 0U &&
	    !fake_has(rf, NFCS_RF_FEAT_POLL_CALLER_PARITY)) {
		return -ENOTSUP;
	}
	if (DIV_ROUND_UP(frame->tx_bits, 8U) > (((frame->flags & NFCS_RF_CALLER_PARITY) != 0U)
							? rf->caps->max_frame_caller_parity[tech]
							: rf->caps->max_frame[tech])) {
		return -EMSGSIZE;
	}
	return 0;
}

int fake_rf_transceive(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame)
{
	struct fake_rf *f = fake_of(rf);
	struct fake_rf_answer a = {.kind = FAKE_RF_ANS_NONE};
	int err = fake_enter(rf, FAKE_RF_OP_TRANSCEIVE);

	if (frame->rx_bits != 0U || frame->rx_status != 0U || frame->coll_bit != 0U) {
		f->dispatch_breaks++;
	}
	if (err != 0) {
		return err;
	}
	if (rf->session) {
		err = fake_session_check(rf, frame);
		if (err != 0) {
			return err;
		}
	}
	fake_record(f, frame, false);
	frame->rx_bits = 0U;
	frame->rx_status = 0U;
	if ((frame->flags & NFCS_RF_NO_RX) != 0U) {
		return 0;
	}
	(void)fake_pop_answer(f, &a);
	if (a.delay_ms > 0U) {
		k_timepoint_t end = sys_timepoint_calc(K_MSEC(a.delay_ms));

		while (!sys_timepoint_expired(end)) {
			if (fake_wait(rf, end) == -ECANCELED) {
				return -ECANCELED;
			}
		}
	}

	switch (a.kind) {
	case FAKE_RF_ANS_OK:
		return fake_deliver(&a, frame);
	case FAKE_RF_ANS_NONE:
	case FAKE_RF_ANS_LATE:
		return -ETIMEDOUT;
	case FAKE_RF_ANS_CRC_BAD:
		err = fake_deliver(&a, frame);
		if (err == 0 && (frame->flags & NFCS_RF_RX_CRC) != 0U && a.bits >= 8U) {
			frame->rx_status = NFCS_RF_RX_CRC_ERR;
			err = -EBADMSG;
		}
		return err;
	case FAKE_RF_ANS_PARITY_BAD:
		err = fake_deliver(&a, frame);
		if (err == 0 && (frame->flags & NFCS_RF_CALLER_PARITY) == 0U) {
			frame->rx_status = NFCS_RF_RX_PARITY_ERR;
			err = -EBADMSG;
		}
		return err;
	case FAKE_RF_ANS_COLLISION:
		err = fake_deliver(&a, frame);
		if (err == 0) {
			frame->rx_status = NFCS_RF_RX_COLLISION;
			frame->coll_bit = fake_has(rf, NFCS_RF_FEAT_COLLISION_POS)
						  ? a.coll_bit
						  : FAKE_RF_COLL_BIT_UNKNOWN;
			err = -EBADMSG;
		}
		return err;
	case FAKE_RF_ANS_FRAMING_BAD:
		err = fake_deliver(&a, frame);
		if (err == 0) {
			frame->rx_status = NFCS_RF_RX_FRAMING_ERR;
			err = -EBADMSG;
		}
		return err;
	case FAKE_RF_ANS_HOLD:
	default:
		while (fake_wait(rf, sys_timepoint_calc(K_FOREVER)) != -ECANCELED) {
		}
		return -ECANCELED;
	}
}

int fake_rf_lpcd_wait(const struct nfcs_rf *rf, k_timeout_t timeout)
{
	struct fake_rf *f = fake_of(rf);
	k_timepoint_t end = sys_timepoint_calc(timeout);
	int err = fake_enter(rf, FAKE_RF_OP_LPCD_WAIT);

	if (K_TIMEOUT_EQ(timeout, K_NO_WAIT)) {
		f->dispatch_breaks++;
	}
	if (err != 0) {
		return err;
	}
	for (;;) {
		k_spinlock_key_t key = k_spin_lock(&f->lock);
		bool seen = f->lpcd_changes > 0U;

		if (seen) {
			f->lpcd_changes--;
		}
		k_spin_unlock(&f->lock, key);
		if (seen) {
			return 0;
		}
		if (K_TIMEOUT_EQ(timeout, K_NO_WAIT)) {
			return -EAGAIN;
		}
		err = fake_wait(rf, end);
		if (err != 0) {
			return err;
		}
	}
}

static void fake_listen_begin(struct fake_rf *f, enum nfcs_tech tech, uint32_t flags)
{
	f->listener = FAKE_RF_LISTENER_IDLE;
	f->listen_tech = (uint8_t)tech;
	f->listen_flags = flags;
	f->frame_pending = false;
	f->field_off_evt_due = false;
	f->reply_clock_us = 0U;
}

int fake_rf_listen_start_a(const struct nfcs_rf *rf, const struct nfcs_listen_a *id, uint32_t flags)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_START_A);

	if (err != 0) {
		return err;
	}
	if (!fake_has(rf, NFCS_RF_FEAT_LISTEN_EXACT_A) &&
	    ((id->sens_res[0] & ~FAKE_RF_SENS_RES1_HOST_BITS) != 0U ||
	     (id->sens_res[1] & ~FAKE_RF_SENS_RES2_HOST_BITS) != 0U ||
	     (id->sel_res & ~FAKE_RF_SEL_RES_HOST_BITS) != 0U)) {
		return -ENOTSUP;
	}
	f->id_a = *id;
	fake_listen_begin(f, NFCS_TECH_A, flags);
	return 0;
}

int fake_rf_listen_start_b(const struct nfcs_rf *rf, const struct nfcs_listen_b *id)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_START_B);

	if (err != 0) {
		return err;
	}
	f->id_b = *id;
	fake_listen_begin(f, NFCS_TECH_B, 0U);
	return 0;
}

int fake_rf_listen_start_f(const struct nfcs_rf *rf, const struct nfcs_listen_f *id)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_START_F);

	if (err != 0) {
		return err;
	}
	f->id_f = *id;
	fake_listen_begin(f, NFCS_TECH_F, 0U);
	return 0;
}

int fake_rf_listen_start_v(const struct nfcs_rf *rf, const struct nfcs_listen_v *id)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_START_V);

	if (err != 0) {
		return err;
	}
	f->id_v = *id;
	fake_listen_begin(f, NFCS_TECH_V, 0U);
	return 0;
}

static bool fake_pop_step(struct fake_rf *f, struct fake_rf_step *out)
{
	k_spinlock_key_t key = k_spin_lock(&f->lock);
	bool found = f->step_count > 0U;

	if (found) {
		*out = f->steps[f->step_head];
		f->step_head = (f->step_head + 1U) % FAKE_RF_QUEUE_LEN;
		f->step_count--;
	}
	k_spin_unlock(&f->lock, key);
	return found;
}

static int fake_evt(struct nfcs_rf_listen_evt *evt, enum nfcs_rf_listen_evt_type type)
{
	evt->type = type;
	evt->rx_bits = 0U;
	return 0;
}

/*
 * One step of the remote reader. Returns 1 when it makes no event, otherwise
 * the return code of the wait with @p evt filled in.
 */
static int fake_listen_step(const struct nfcs_rf *rf, const struct fake_rf_step *s,
			    struct nfcs_rf_listen_evt *evt)
{
	struct fake_rf *f = fake_of(rf);
	bool field_info = fake_has(rf, NFCS_RF_FEAT_FIELD_INFO);
	size_t bytes;

	switch (s->kind) {
	case FAKE_RF_STEP_FIELD_ON:
		if (!field_info) {
			return 1;
		}
		evt->field_present = true;
		return fake_evt(evt, NFCS_RF_LISTEN_FIELD);
	case FAKE_RF_STEP_FIELD_OFF:
		if (f->listener == FAKE_RF_LISTENER_ACTIVE) {
			f->listener = FAKE_RF_LISTENER_IDLE;
			f->field_off_evt_due = field_info;
			evt->to_sleep = false;
			return fake_evt(evt, NFCS_RF_LISTEN_DEACTIVATED);
		}
		f->listener = FAKE_RF_LISTENER_IDLE;
		if (!field_info) {
			return 1;
		}
		evt->field_present = false;
		return fake_evt(evt, NFCS_RF_LISTEN_FIELD);
	case FAKE_RF_STEP_ACTIVATE:
		f->listener = FAKE_RF_LISTENER_ACTIVE;
		return fake_evt(evt, NFCS_RF_LISTEN_ACTIVATED);
	case FAKE_RF_STEP_SLEEP_REQ:
		if (fake_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SLEEP)) {
			if (f->listener != FAKE_RF_LISTENER_ACTIVE ||
			    (f->listen_tech != NFCS_TECH_A && f->listen_tech != NFCS_TECH_B)) {
				return 1;
			}
			f->listener = FAKE_RF_LISTENER_SLEEP;
			evt->to_sleep = true;
			return fake_evt(evt, NFCS_RF_LISTEN_DEACTIVATED);
		}
		/* Without auto sleep it is a frame for the caller like any other (rf.h). */
		__fallthrough;
	case FAKE_RF_STEP_FRAME:
		if (f->listener != FAKE_RF_LISTENER_ACTIVE) {
			return 1;
		}
		bytes = DIV_ROUND_UP(s->bits, 8U);
		if (bytes > evt->rx_cap) {
			return -EMSGSIZE;
		}
		memcpy(evt->rx, s->data, MIN(bytes, FAKE_RF_FRAME_MAX));
		if ((f->listen_flags & NFCS_RF_CALLER_PARITY) != 0U && evt->rx_par != NULL) {
			memcpy(evt->rx_par, s->par,
			       MIN(DIV_ROUND_UP(s->bits / 8U, 8U), FAKE_RF_PAR_MAX));
		}
		f->frame_pending = true;
		f->reply_clock_us = 0U;
		(void)fake_evt(evt, NFCS_RF_LISTEN_DATA);
		evt->rx_bits = s->bits;
		return 0;
	case FAKE_RF_STEP_FRAME_DAMAGED:
	default:
		return 1;
	}
}

int fake_rf_listen_wait(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			k_timeout_t timeout)
{
	struct fake_rf *f = fake_of(rf);
	k_timepoint_t end = sys_timepoint_calc(timeout);
	struct fake_rf_step s;
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_WAIT);

	if (f->frame_pending || evt->rx_bits != 0U || evt->field_present || evt->to_sleep) {
		f->dispatch_breaks++;
	}
	if (err != 0) {
		return err;
	}
	/* A frame left unanswered stays unanswered, as after a skip that keeps the state. */
	f->frame_pending = false;
	for (;;) {
		if (f->field_off_evt_due) {
			f->field_off_evt_due = false;
			evt->field_present = false;
			return fake_evt(evt, NFCS_RF_LISTEN_FIELD);
		}
		if (fake_pop_step(f, &s)) {
			err = fake_listen_step(rf, &s, evt);
			if (err != 1) {
				return err;
			}
			continue;
		}
		if (K_TIMEOUT_EQ(timeout, K_NO_WAIT)) {
			return -EAGAIN;
		}
		err = fake_wait(rf, end);
		if (err != 0) {
			return err;
		}
	}
}

int fake_rf_listen_send(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	struct fake_rf *f = fake_of(rf);
	uint32_t reply_us = rf->caps->reply_us[f->listen_tech];
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_SEND);

	if (err == -ETIMEDOUT) {
		/* As a reply time passed: the frame no longer waits (rf.h). */
		f->frame_pending = false;
	}
	if (err != 0) {
		return err;
	}
	if (reply_us != 0U && f->reply_clock_us > reply_us) {
		f->frame_pending = false;
		return -ETIMEDOUT;
	}
	fake_record(f, frame, true);
	f->frame_pending = false;
	/* The state the answer leads to, once it is sent (rf.h). */
	if ((frame->flags & NFCS_RF_THEN_SLEEP) != 0U) {
		f->listener = FAKE_RF_LISTENER_SLEEP;
	} else if ((frame->flags & NFCS_RF_THEN_IDLE) != 0U) {
		f->listener = FAKE_RF_LISTENER_IDLE;
	} else {
		/* The listener stays where it is. */
	}
	return 0;
}

int fake_rf_listen_skip(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_SKIP);

	if (err != 0) {
		return err;
	}
	f->frame_pending = false;
	if (next == NFCS_RF_LISTEN_GO_IDLE) {
		f->listener = FAKE_RF_LISTENER_IDLE;
	} else if (next == NFCS_RF_LISTEN_GO_SLEEP) {
		f->listener = FAKE_RF_LISTENER_SLEEP;
	} else {
		/* NFCS_RF_LISTEN_KEEP: the listener stays where it is. */
	}
	return 0;
}

int fake_rf_listen_stop(const struct nfcs_rf *rf)
{
	struct fake_rf *f = fake_of(rf);
	int err = fake_enter(rf, FAKE_RF_OP_LISTEN_STOP);

	f->listener = FAKE_RF_LISTENER_OFF;
	f->frame_pending = false;
	f->field_off_evt_due = false;
	return err;
}

void fake_rf_abort(const struct nfcs_rf *rf)
{
	struct fake_rf *f = fake_of(rf);

	k_sem_give(&f->wake);
}

const struct nfcs_rf_api fake_rf_api_all = {
	.claim = fake_rf_claim,
	.release = fake_rf_release,
	.set_mode = fake_rf_set_mode,
	.reset = fake_rf_reset,
	.chip_reset = fake_rf_chip_reset,
	.field = fake_rf_field,
	.transceive = fake_rf_transceive,
	.lpcd_wait = fake_rf_lpcd_wait,
	.listen_start_a = fake_rf_listen_start_a,
	.listen_start_b = fake_rf_listen_start_b,
	.listen_start_f = fake_rf_listen_start_f,
	.listen_start_v = fake_rf_listen_start_v,
	.listen_wait = fake_rf_listen_wait,
	.listen_send = fake_rf_listen_send,
	.listen_skip = fake_rf_listen_skip,
	.listen_stop = fake_rf_listen_stop,
	.abort = fake_rf_abort,
};

void fake_rf_reset_all(struct fake_rf *fake)
{
	memset(fake, 0, sizeof(*fake));
	k_sem_init(&fake->wake, 0, K_SEM_MAX_LIMIT);
}

void fake_rf_push_answer(struct fake_rf *fake, const struct fake_rf_answer *answer)
{
	k_spinlock_key_t key = k_spin_lock(&fake->lock);

	if (fake->answer_count < FAKE_RF_QUEUE_LEN) {
		fake->answers[(fake->answer_head + fake->answer_count) % FAKE_RF_QUEUE_LEN] =
			*answer;
		fake->answer_count++;
	}
	k_spin_unlock(&fake->lock, key);
}

void fake_rf_push_step(struct fake_rf *fake, const struct fake_rf_step *step)
{
	k_spinlock_key_t key = k_spin_lock(&fake->lock);

	if (fake->step_count < FAKE_RF_QUEUE_LEN) {
		fake->steps[(fake->step_head + fake->step_count) % FAKE_RF_QUEUE_LEN] = *step;
		fake->step_count++;
	}
	k_spin_unlock(&fake->lock, key);
	k_sem_give(&fake->wake);
}

void fake_rf_fail_next(struct fake_rf *fake, enum fake_rf_op op, int err)
{
	fake->fail_next[op] = err;
}

void fake_rf_hold(struct fake_rf *fake, enum fake_rf_op op)
{
	(void)atomic_set_bit(&fake->hold_mask, op);
}

void fake_rf_unhold(struct fake_rf *fake)
{
	(void)atomic_set(&fake->unhold, 1);
	k_sem_give(&fake->wake);
}

void fake_rf_set_session_tech(struct fake_rf *fake, enum nfcs_tech tech)
{
	fake->session_tech = (uint8_t)tech;
}

void fake_rf_set_external_field(struct fake_rf *fake, bool present)
{
	fake->external_field = present;
}

void fake_rf_lpcd_change(struct fake_rf *fake)
{
	k_spinlock_key_t key = k_spin_lock(&fake->lock);

	fake->lpcd_changes++;
	k_spin_unlock(&fake->lock, key);
	k_sem_give(&fake->wake);
}

void fake_rf_advance_us(struct fake_rf *fake, uint32_t us)
{
	fake->reply_clock_us += us;
}

const struct fake_rf_sent *fake_rf_sent_frame(const struct fake_rf *fake, size_t i)
{
	if (i >= fake->sent_total || fake->sent_total - i > FAKE_RF_SENT_LEN) {
		return NULL;
	}
	return &fake->sent[i % FAKE_RF_SENT_LEN];
}
