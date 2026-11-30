/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 sections 6.6 and 6.7 (ACTIVE_A, SLEEP_A);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.8.2 (Req 6.8.2.3), 6.9
 *          (SLP_REQ, Table 21) and 12.6 (Req 12.6.1.2 and its NOTE);
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) Appendix D;
 *          NFC Forum Activity 2.3 section 6.10 (CARD_EMULATOR_4A); NFC Forum Digital Protocol 2.3
 *          Table 20 (SEL_RES of a Type 4A tag)
 */

/*
 * The listen engine: card emulation over the listen calls of rf.h (ce.h).
 *
 * It runs in the pump thread, inside nfcs_start() and nfcs_process(),
 * between nfcs_backend_enter() and nfcs_backend_leave() as the poll path
 * does, so nfcs_stop() finds it through `in_backend` and ends a wait with
 * nfcs_rf_abort(). The radio's claim belongs to the pump (rf.h). The pump
 * releases it with nfcs_listen_release(), or nfcs_stop() does from another
 * thread once no thread is inside the stack, taking the claim from the idle
 * pump (rf.h, Run context).
 *
 * Listen state. The radio answers collision resolution and reports
 * activation; from then on the engine applies the rules of Activity 2.3
 * sections 6.6 and 6.7 for a Type 2 tag: SLP_REQ to sleep, OTHER to idle,
 * or to sleep when the activation came from sleep (ACTIVE_A*). No radio
 * event says where an activation came from: the engine takes it as from
 * sleep when the card went to sleep and no field-off or deactivation
 * without sleep was reported since.
 *
 * A Type 4 tag takes every frame after activation to ce/ce_isodep.c, SLP_REQ
 * included: before RATS it applies the rules above, after it those of
 * CARD_EMULATOR_4A (Activity 2.3 section 6.10), where SLP_REQ is OTHER.
 *
 * The raw kind listens with NFCS_RF_CALLER_PARITY and takes every frame
 * after activation to its handler with its parity bits: the engine applies
 * no listen state rule to it and looks into no frame.
 *
 * An APDU profile on NFC-A takes every frame to ce/ce_isodep.c as a Type 4
 * tag does; the ISO-DEP engine hands each whole command to the handler.
 *
 * A frame profile on NFC-B, NFC-F or NFC-V listens on that technology and
 * takes every frame to its handler: none of the NFC-A rules above applies.
 *
 * The stack's state follows activation and deactivation through
 * nfcs_state_set(): CE_ACTIVE once a reader activates the card, LISTENING
 * once it leaves.
 *
 * Every answer the engine sends, or does not send for being late, is
 * recorded in the stack's latency record when one is attached (ce.h).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/math_extras.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#include "ce_engine.h"
#include "ce_t2t.h"
#include "stack_priv.h"
#if defined(CONFIG_NFC_STACK_CE_ISODEP)
#include "ce_isodep.h"
#endif

LOG_MODULE_DECLARE(nfcs_l4_ce, CONFIG_NFC_STACK_CE_LOG_LEVEL);

BUILD_ASSERT(CONFIG_NFC_STACK_CE_FRAME_MAX >= 16, "a Type 2 READ Response is 16 bytes");

/* SLP_REQ: 50h 00h. Digital 2.3 section 6.9.1, Table 21. */
#define SLP_REQ_0    0x50U
#define SLP_REQ_1    0x00U
#define SLP_REQ_BITS 16U

/* SEL_RES b7 and b6 are 00b for a Type 2 tag. Digital 2.3 Req 6.8.2.3 (Table 20). */
#define SEL_RES_PROTOCOL (0x3U << 5)
/* SEL_RES b7 and b6 are 01b for a Type 4A tag. Digital 2.3 Table 20. */
#define SEL_RES_T4AT     BIT(5)

/* The engine moved the card out of the activated state: report it. */
#define LEFT    1
/* A Type 4 tag's NDEF file was written and the answer sent: report it. */
#define WRITTEN 2

/* The profile's technology. */
static enum nfcs_tech tech_of(const struct nfcs_ce_profile *p)
{
	return (enum nfcs_tech)p->tech;
}

/* Whether the profile has the identity of its technology. */
static bool has_identity(const struct nfcs_ce_profile *p)
{
	switch (tech_of(p)) {
	case NFCS_TECH_A:
		return p->listen_a != NULL;
	case NFCS_TECH_B:
		return p->listen_b != NULL;
	case NFCS_TECH_F:
		return p->listen_f != NULL;
	case NFCS_TECH_V:
		return p->listen_v != NULL;
	default:
		return false;
	}
}

static int check_profile(const struct nfcs_ce_profile *p)
{
	if (!has_identity(p)) {
		return -EINVAL;
	}
	if ((tech_of(p) == NFCS_TECH_B) &&
	    (nfcs_ce_listen_b_check(p->listen_b, p->kind == NFCS_CE_APDU) != 0)) {
		return -EINVAL;
	}
	switch (p->kind) {
	case NFCS_CE_T2T:
		if (!IS_ENABLED(CONFIG_NFC_STACK_CE_T2T)) {
			return -ENOTSUP;
		}
		/* The image size is checked at build time (NFCS_CE_T2T_DEFINE()). */
		return (((p->listen_a->sel_res & SEL_RES_PROTOCOL) != 0U) || (p->t2t == NULL))
			       ? -EINVAL
			       : 0;
	case NFCS_CE_FRAME:
		return (p->fn == NULL) ? -EINVAL : 0;
	case NFCS_CE_APDU:
		if (p->apdu_fn == NULL) {
			return -EINVAL;
		}
		if ((tech_of(p) == NFCS_TECH_A) &&
		    ((p->listen_a->sel_res & SEL_RES_PROTOCOL) != SEL_RES_T4AT)) {
			return -EINVAL;
		}
		/* NFC-B: ATTRIB is not answered by this engine (ce.h). */
		if (!IS_ENABLED(CONFIG_NFC_STACK_CE_APDU) || (p->apdu == NULL) ||
		    (tech_of(p) != NFCS_TECH_A)) {
			return -ENOTSUP;
		}
		return 0;
	case NFCS_CE_RAW_A:
		return (p->raw_fn == NULL) ? -EINVAL : 0;
	case NFCS_CE_T4T:
		if (!IS_ENABLED(CONFIG_NFC_STACK_CE_T4T) || (p->t4t == NULL)) {
			return -ENOTSUP;
		}
		return (((p->listen_a->sel_res & SEL_RES_PROTOCOL) != SEL_RES_T4AT) ||
			(p->msg_len == NULL) || (p->mem == NULL))
			       ? -EINVAL
			       : 0;
	default:
		return -EINVAL;
	}
}

/* Whether the radio listens on the profile's technology as its kind needs. */
static bool radio_can(const struct nfcs_rf *rf, const struct nfcs_ce_profile *p)
{
	const enum nfcs_tech tech = tech_of(p);
	const uint8_t tiers = nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, tech);

	if (((tiers & (NFCS_TIER_RF | NFCS_TIER_FRAME)) == 0U) ||
	    (nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, tech) == 0U)) {
		return false;
	}
	if (tech != NFCS_TECH_A) {
		return true;
	}
	return nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD) &&
	       !((p->kind == NFCS_CE_T2T) && ((tiers & NFCS_TIER_RF) == 0U)) &&
	       !((p->kind == NFCS_CE_RAW_A) &&
		 (((tiers & NFCS_TIER_RF) == 0U) ||
		  !nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_CALLER_PARITY)));
}

/* The lowest bit rate the radio listens at on @p tech (ce.h, Technologies; chosen). */
static enum nfcs_bitrate listen_rate(const struct nfcs_rf *rf, enum nfcs_tech tech)
{
	const uint32_t rates = nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, tech);

	return (enum nfcs_bitrate)u32_count_trailing_zeros(rates);
}

/* Start the radio's listener with the profile's identity. */
static int start_listener(const struct nfcs_rf *rf, const struct nfcs_ce_profile *p)
{
	const enum nfcs_tech tech = tech_of(p);
	const enum nfcs_bitrate rate = listen_rate(rf, tech);
	int ret = nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, tech, rate, rate);

	if (ret != 0) {
		return ret;
	}
	switch (tech) {
	case NFCS_TECH_B:
		return nfcs_rf_listen_start_b(rf, p->listen_b);
	case NFCS_TECH_F:
		return nfcs_rf_listen_start_f(rf, p->listen_f);
	case NFCS_TECH_V:
		return nfcs_rf_listen_start_v(rf, p->listen_v);
	case NFCS_TECH_A:
	default:
		return nfcs_rf_listen_start_a(
			rf, p->listen_a, (p->kind == NFCS_CE_RAW_A) ? NFCS_RF_CALLER_PARITY : 0U);
	}
}

/* True for the kinds that run ISO-DEP in this engine. */
static __maybe_unused bool is_isodep(const struct nfcs_ce_profile *p)
{
	return (p->kind == NFCS_CE_T4T) || (p->kind == NFCS_CE_APDU);
}

int nfcs_listen_start(struct nfcs_stack *stack, const struct nfcs_ce_profile *p)
{
	const struct nfcs_rf *rf = stack->rf;
	int ret;

	ret = check_profile(p);
	if (ret != 0) {
		LOG_DBG("start: profile refused: %d", ret);
		return ret;
	}
	if (!radio_can(rf, p)) {
		LOG_DBG("start: radio cannot emulate kind %d on technology %u (tiers 0x%x)",
			(int)p->kind, p->tech, nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, tech_of(p)));
		return -ENOTSUP;
	}

#if defined(CONFIG_NFC_STACK_CE_ISODEP)
	if (is_isodep(p)) {
		ret = nfcs_ce_isodep_start(
			p,
			MIN(sizeof(stack->ce.rx),
			    nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_A)),
			nfcs_rf_limit(rf, NFCS_RF_LIMIT_REPLY_US, NFCS_TECH_A));
		if (ret != 0) {
			LOG_DBG("start: ISO-DEP %d", ret);
			return ret;
		}
	}
#endif

	ret = nfcs_rf_claim(rf);
	if (ret != 0) {
		LOG_DBG("start: claim %d", ret);
		return ret;
	}
	atomic_set_bit(&stack->flags, NFCS_FLAG_RF_CLAIMED);

	/* A stop that began before the claim: its abort was cleared by it. */
	ret = nfcs_is_running(stack) ? 0 : -ECANCELED;
	if (ret == 0) {
		ret = start_listener(rf, p);
	}
	if (ret != 0) {
		int rel;

		LOG_DBG("start: %d", ret);
		rel = nfcs_listen_release(stack);
		/*
		 * A release that fails as well is recorded, and the call says -EIO
		 * for it; -EBUSY leaves the radio claimed for the pump's next call.
		 */
		if ((rel != 0) && (rel != -EBUSY)) {
			ret = rel;
		}
		return ret;
	}

#if defined(CONFIG_NFC_STACK_CE_T2T)
	if (p->kind == NFCS_CE_T2T) {
		/* The lock layout of the image as it is now (ce.h, "Type 2 tag"). */
		nfcs_ce_t2t_start(p);
	}
#endif
	stack->ce.profile = p;
	stack->ce.asleep = false;
	stack->ce.from_sleep = false;
	LOG_DBG("emulating kind %d", (int)p->kind);
	return 0;
}

int nfcs_listen_release(struct nfcs_stack *stack)
{
	const struct nfcs_rf *rf = stack->rf;
	const int stop_ret = nfcs_rf_listen_stop(rf);
	int ret = nfcs_rf_release(rf);

	if (ret == -EBUSY) {
		/* A call on the radio is in progress: still claimed, released later. */
		LOG_DBG("radio release: a call is in progress");
		return ret;
	}
	/* Not listening, or a call in progress (which the release then reports), is no failure. */
	if ((ret == 0) && (stop_ret != 0) && (stop_ret != -EALREADY) && (stop_ret != -EBUSY)) {
		ret = stop_ret;
	}
	/* The radio is released all the same (rf.h): clear the claim, keep the failure. */
#if defined(CONFIG_NFC_STACK_CE_T2T)
	if ((stack->ce.profile != NULL) && (stack->ce.profile->kind == NFCS_CE_T2T)) {
		nfcs_ce_t2t_stop(stack->ce.profile);
	}
#endif
	stack->ce.profile = NULL;
	atomic_clear_bit(&stack->flags, NFCS_FLAG_RF_CLAIMED);
	if (ret != 0) {
		LOG_DBG("radio release: %d", ret);
		nfcs_fault_set(stack, NFCS_FAULT_CORE, ret, 0U);
		return -EIO;
	}
	LOG_DBG("radio released");
	return 0;
}

/* The listener left the activated state, to sleep or to idle. */
static void left(struct nfcs_stack *stack, bool to_sleep)
{
	stack->ce.asleep = to_sleep;
	LOG_DBG("deactivated, to %s", to_sleep ? "sleep" : "idle");
}

/* Where OTHER sends the card: SLEEP_A from ACTIVE_A*, IDLE otherwise (Activity 6.6.1.5). */
static enum nfcs_rf_listen_next leave_to(const struct nfcs_stack *stack)
{
	return stack->ce.from_sleep ? NFCS_RF_LISTEN_GO_SLEEP : NFCS_RF_LISTEN_GO_IDLE;
}

/* Leave the frame unanswered and go to @p next; LEFT when the card left the activated state. */
static int skip(struct nfcs_stack *stack, enum nfcs_rf_listen_next next)
{
	int ret = nfcs_rf_listen_skip(stack->rf, next);

	if (ret != 0) {
		LOG_DBG("frame left unanswered: %d", ret);
		return ret;
	}
	if (next == NFCS_RF_LISTEN_KEEP) {
		return 0;
	}
	left(stack, next == NFCS_RF_LISTEN_GO_SLEEP);
	return LEFT;
}

static uint32_t elapsed_us(uint32_t since)
{
	return k_cyc_to_us_floor32(k_cycle_get_32() - since);
}

/* On NFC-F and NFC-V there is no sleep state (rf.h): sleep is taken as idle (ce.h). */
static enum nfcs_rf_listen_next next_of(const struct nfcs_stack *stack,
					enum nfcs_rf_listen_next next)
{
	const enum nfcs_tech tech = (enum nfcs_tech)stack->ce.profile->tech;

	if ((next == NFCS_RF_LISTEN_GO_SLEEP) && ((tech == NFCS_TECH_F) || (tech == NFCS_TECH_V))) {
		return NFCS_RF_LISTEN_GO_IDLE;
	}
	return next;
}

/*
 * Send @p bits of the answer at the stack's tx buffer, then go to @p next.
 * An answer that can no longer start within the radio's reply time is not
 * sent; the frame is left unanswered and the card goes to @p late. LEFT when
 * the card left the activated state. @p sent, when not NULL, says whether
 * the answer went out (0 is returned also when it did not: reply time
 * passed, too long, or refused by the radio).
 */
static int answer_out(struct nfcs_stack *stack, size_t bits, enum nfcs_rf_listen_next next,
		      enum nfcs_rf_listen_next late, uint32_t t0, uint32_t fdt_us, bool *sent)
{
	const struct nfcs_rf *rf = stack->rf;
	const enum nfcs_tech tech = (enum nfcs_tech)stack->ce.profile->tech;
	uint32_t reply_us = nfcs_rf_limit(rf, NFCS_RF_LIMIT_REPLY_US, tech);
	uint32_t us;
	struct nfcs_rf_frame frame = {
		.flags = (bits < 8U) ? NFCS_RF_SHORT_FRAME : NFCS_RF_TX_CRC,
		.tx = stack->ce.tx,
		.tx_bits = bits,
	};
	int ret;

	if (sent != NULL) {
		*sent = false;
	}
	if ((bits >= 8U) && (stack->ce.profile->kind == NFCS_CE_RAW_A)) {
		/* The handler's parity bits, nothing added (rf.h, NFCS_RF_CALLER_PARITY). */
		frame.flags = NFCS_RF_CALLER_PARITY;
		frame.tx_par = stack->ce.tx_par;
	}

	if ((fdt_us != 0U) && ((reply_us == 0U) || (fdt_us < reply_us))) {
		/* The protocol's own latest start is the earlier one. */
		reply_us = fdt_us;
	}
	us = elapsed_us(t0);
	if ((reply_us != 0U) && (us > reply_us)) {
		LOG_DBG("past the reply time of %u us, not sent", reply_us);
		nfcs_listen_latency_missed(stack);
		return skip(stack, late);
	}
	if (next == NFCS_RF_LISTEN_GO_SLEEP) {
		frame.flags |= NFCS_RF_THEN_SLEEP;
	} else if (next == NFCS_RF_LISTEN_GO_IDLE) {
		frame.flags |= NFCS_RF_THEN_IDLE;
	} else {
		/* NFCS_RF_LISTEN_KEEP: stay activated. */
	}
	ret = nfcs_rf_listen_send(rf, &frame);
	LOG_HEXDUMP_DBG(stack->ce.tx, DIV_ROUND_UP(bits, 8U), "sent");
	if (ret == 0) {
		nfcs_listen_latency_sent(stack, us);
		if (sent != NULL) {
			*sent = true;
		}
	}
	if (ret == -ETIMEDOUT) {
		/* The radio's reply time had passed; nothing sent, the session goes on. */
		LOG_DBG("radio reply time passed, not sent");
		nfcs_listen_latency_missed(stack);
		return 0;
	}
	if (ret == -EMSGSIZE) {
		/* Longer than the radio carries in this mode: nothing sent, the frame waits. */
		LOG_ERR("answer of %zu bits too long for the radio, not sent", bits);
		return skip(stack, next);
	}
	if (ret == -ENOTSUP) {
		/*
		 * A short frame the radio cannot send in listen (rf.h: judged at the
		 * call): nothing sent, the frame is left unanswered, the card goes on.
		 */
		LOG_DBG("radio cannot send the %zu-bit answer, not sent", bits);
		return skip(stack, next);
	}
	if (ret != 0) {
		LOG_DBG("listen send: %d", ret);
		return ret;
	}
	if (next == NFCS_RF_LISTEN_KEEP) {
		return 0;
	}
	left(stack, next == NFCS_RF_LISTEN_GO_SLEEP);
	return LEFT;
}

static int answer_by(struct nfcs_stack *stack, size_t bits, enum nfcs_rf_listen_next next,
		     uint32_t t0, uint32_t fdt_us)
{
	return answer_out(stack, bits, next, next, t0, fdt_us, NULL);
}

/* answer_by() with the radio's reply time only. */
static int answer(struct nfcs_stack *stack, size_t bits, enum nfcs_rf_listen_next next, uint32_t t0)
{
	return answer_by(stack, bits, next, t0, 0U);
}

#if defined(CONFIG_NFC_STACK_CE_ISODEP)
static int isodep_frame(struct nfcs_stack *stack, size_t rx_bits, uint32_t t0)
{
	struct nfcs_ce_isodep_out out = {0};
	bool sent = false;
	int ret;

	switch (nfcs_ce_isodep_frame(stack->ce.profile, stack->ce.rx, rx_bits, stack->ce.tx,
				     &out)) {
	case NFCS_CE_ISODEP_SEND:
		ret = answer_out(stack, out.len * 8U, NFCS_RF_LISTEN_KEEP, NFCS_RF_LISTEN_KEEP, t0,
				 out.fdt_us, &sent);
		if (sent) {
			nfcs_ce_isodep_sent(stack->ce.profile);
		}
		break;
	case NFCS_CE_ISODEP_SEND_SLEEP:
		/*
		 * The S(DESELECT) answer. Not sent in time: the card stays, so the
		 * reader's next S(DESELECT) is answered (ce.h; Digital 2.3 Req 16.2.7.7).
		 */
		ret = answer_out(stack, out.len * 8U, NFCS_RF_LISTEN_GO_SLEEP, NFCS_RF_LISTEN_KEEP,
				 t0, out.fdt_us, NULL);
		break;
	case NFCS_CE_ISODEP_SLEEP:
		ret = skip(stack, NFCS_RF_LISTEN_GO_SLEEP);
		break;
	case NFCS_CE_ISODEP_OTHER:
		ret = skip(stack, leave_to(stack));
		break;
	case NFCS_CE_ISODEP_IDLE:
		ret = skip(stack, NFCS_RF_LISTEN_GO_IDLE);
		break;
	case NFCS_CE_ISODEP_IGNORE:
	default:
		ret = skip(stack, NFCS_RF_LISTEN_KEEP);
		break;
	}
	/* The event once the write's answer has gone out, not before (ce.h, Type 4 tag). */
	if ((ret == 0) && sent && out.written) {
		LOG_DBG("t4t: NDEF file written");
		return WRITTEN;
	}
	return ret;
}
#endif

#if defined(CONFIG_NFC_STACK_CE_T2T)
static int t2t_frame(struct nfcs_stack *stack, size_t rx_bits, uint32_t t0)
{
	size_t bits = 0U;

	bool sent = false;
	int ret;

	switch (nfcs_ce_t2t_command(stack->ce.profile, stack->ce.rx, rx_bits, stack->ce.tx,
				    &bits)) {
	case NFCS_CE_T2T_ANSWER:
		return answer(stack, bits, NFCS_RF_LISTEN_KEEP, t0);
	case NFCS_CE_T2T_ANSWER_WRITE:
		/* The WRITE lands only once its ACK is sent (ce_t2t.h). */
		ret = answer_out(stack, bits, NFCS_RF_LISTEN_KEEP, NFCS_RF_LISTEN_KEEP, t0, 0U,
				 &sent);
		if (sent) {
			nfcs_ce_t2t_write(stack->ce.profile, stack->ce.rx);
		}
		return ret;
	case NFCS_CE_T2T_ANSWER_LEAVE:
		return answer(stack, bits, leave_to(stack), t0);
	case NFCS_CE_T2T_OTHER:
	default:
		return skip(stack, leave_to(stack));
	}
}
#endif

static bool answer_bits_valid(const struct nfcs_stack *stack, size_t bits)
{
	if ((bits >= 1U) && (bits <= 7U)) {
		/* A short frame: NFC-A only, with the RF tier (rf.h, nfcs_rf_listen_send()). */
		return (stack->ce.profile->tech == (uint8_t)NFCS_TECH_A) &&
		       ((nfcs_rf_tiers(stack->rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) &
			 NFCS_TIER_RF) != 0U);
	}
	return (bits >= 8U) && ((bits % 8U) == 0U) && ((bits / 8U) <= sizeof(stack->ce.tx));
}

static int handler_frame(struct nfcs_stack *stack, size_t rx_bits, uint32_t t0)
{
	const struct nfcs_ce_profile *p = stack->ce.profile;
	size_t bits = 0U;
	enum nfcs_ce_action action;

	if ((rx_bits % 8U) != 0U) {
		LOG_DBG("frame of %zu bits: OTHER", rx_bits);
		return skip(stack, (p->tech == (uint8_t)NFCS_TECH_A) ? leave_to(stack)
								     : NFCS_RF_LISTEN_KEEP);
	}
	action = p->fn(p->user, stack->ce.rx, rx_bits / 8U, stack->ce.tx, sizeof(stack->ce.tx),
		       &bits);
	switch (action) {
	case NFCS_CE_SEND:
		if (!answer_bits_valid(stack, bits)) {
			LOG_ERR("handler answer of %zu bits cannot be sent", bits);
			return skip(stack, NFCS_RF_LISTEN_KEEP);
		}
		return answer(stack, bits, NFCS_RF_LISTEN_KEEP, t0);
	case NFCS_CE_GO_IDLE:
		return skip(stack, NFCS_RF_LISTEN_GO_IDLE);
	case NFCS_CE_GO_SLEEP:
		return skip(stack, next_of(stack, NFCS_RF_LISTEN_GO_SLEEP));
	case NFCS_CE_SILENT:
		return skip(stack, NFCS_RF_LISTEN_KEEP);
	default:
		LOG_ERR("handler action %d unknown: silent", (int)action);
		return skip(stack, NFCS_RF_LISTEN_KEEP);
	}
}

/* The raw kind: the frame as received, with its parity bits, to the handler. */
static int raw_frame(struct nfcs_stack *stack, size_t rx_bits, uint32_t t0)
{
	const struct nfcs_ce_profile *p = stack->ce.profile;
	size_t bits = 0U;
	enum nfcs_ce_action action;

	(void)memset(stack->ce.tx_par, 0, sizeof(stack->ce.tx_par));
	action = p->raw_fn(p->user, stack->ce.rx, stack->ce.rx_par, rx_bits, stack->ce.tx,
			   stack->ce.tx_par, sizeof(stack->ce.tx), &bits);
	switch (action) {
	case NFCS_CE_SEND:
		if (!answer_bits_valid(stack, bits)) {
			LOG_ERR("raw handler answer of %zu bits cannot be sent", bits);
			return skip(stack, NFCS_RF_LISTEN_KEEP);
		}
		return answer(stack, bits, NFCS_RF_LISTEN_KEEP, t0);
	case NFCS_CE_GO_IDLE:
		return skip(stack, NFCS_RF_LISTEN_GO_IDLE);
	case NFCS_CE_GO_SLEEP:
		return skip(stack, NFCS_RF_LISTEN_GO_SLEEP);
	case NFCS_CE_SILENT:
		return skip(stack, NFCS_RF_LISTEN_KEEP);
	default:
		LOG_ERR("raw handler action %d unknown: silent", (int)action);
		return skip(stack, NFCS_RF_LISTEN_KEEP);
	}
}

static int on_frame(struct nfcs_stack *stack, size_t rx_bits, uint32_t t0)
{
	const uint8_t *rx = stack->ce.rx;
	int ret;

	/* The frame is dumped once its answer is out
	 * (doc/architecture/run-context.md, timing rules).
	 */
	if (stack->ce.profile->kind == NFCS_CE_RAW_A) {
		ret = raw_frame(stack, rx_bits, t0);
		LOG_HEXDUMP_DBG(rx, DIV_ROUND_UP(rx_bits, 8U), "received");
		return ret;
	}

#if defined(CONFIG_NFC_STACK_CE_ISODEP)
	if (is_isodep(stack->ce.profile)) {
		ret = isodep_frame(stack, rx_bits, t0);
		LOG_HEXDUMP_DBG(rx, DIV_ROUND_UP(rx_bits, 8U), "received");
		return ret;
	}
#endif
	if (stack->ce.profile->tech != (uint8_t)NFCS_TECH_A) {
		/* NFC-B, NFC-F, NFC-V: every frame to the handler (ce.h, Listen states). */
		ret = handler_frame(stack, rx_bits, t0);
		LOG_HEXDUMP_DBG(rx, DIV_ROUND_UP(rx_bits, 8U), "received");
		return ret;
	}
	if ((rx_bits == SLP_REQ_BITS) && (rx[0] == SLP_REQ_0) && (rx[1] == SLP_REQ_1)) {
		/* Activity 2.3 Req 6.6.1.1; Digital 2.3 Req 6.9.2.2: no answer. */
		LOG_DBG("SLP_REQ");
		return skip(stack, NFCS_RF_LISTEN_GO_SLEEP);
	}
#if defined(CONFIG_NFC_STACK_CE_T2T)
	if (stack->ce.profile->kind == NFCS_CE_T2T) {
		ret = t2t_frame(stack, rx_bits, t0);
	} else {
		ret = handler_frame(stack, rx_bits, t0);
	}
#else
	ret = handler_frame(stack, rx_bits, t0);
#endif
	LOG_HEXDUMP_DBG(rx, DIV_ROUND_UP(rx_bits, 8U), "received");
	return ret;
}

int nfcs_listen_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout)
{
	const k_timepoint_t end = sys_timepoint_calc(timeout);
	struct nfcs_rf_listen_evt evt;
	uint32_t t0;
	int ret;

	while (true) {
		evt = (struct nfcs_rf_listen_evt){
			.rx = stack->ce.rx,
			.rx_cap = sizeof(stack->ce.rx),
			.rx_par = stack->ce.rx_par,
		};
		ret = nfcs_rf_listen_wait(stack->rf, &evt, sys_timepoint_timeout(end));
		t0 = k_cycle_get_32();
		if (ret == -EMSGSIZE) {
			LOG_DBG("frame longer than %zu bytes dropped", sizeof(stack->ce.rx));
			continue;
		}
		if (ret != 0) {
			if (ret != -EAGAIN) {
				LOG_DBG("wait: %d", ret);
			}
			return ret;
		}

		switch (evt.type) {
		case NFCS_RF_LISTEN_FIELD:
			if (!evt.field_present) {
				stack->ce.asleep = false;
				/* No field, no activated card. */
				ret = nfcs_pump_set(stack, NFCS_STATE_LISTENING);
				if (ret != 0) {
					return ret;
				}
			}
			event->type = NFCS_EVT_FIELD;
			event->field_present = evt.field_present;
			LOG_DBG("field %s", evt.field_present ? "on" : "off");
			return 0;
		case NFCS_RF_LISTEN_ACTIVATED:
			ret = nfcs_pump_set(stack, NFCS_STATE_CE_ACTIVE);
			if (ret != 0) {
				return ret;
			}
			stack->ce.from_sleep = stack->ce.asleep;
			stack->ce.asleep = false;
#if defined(CONFIG_NFC_STACK_CE_ISODEP)
			if (is_isodep(stack->ce.profile)) {
				nfcs_ce_isodep_activated(stack->ce.profile);
			}
#endif
			event->type = NFCS_EVT_CE_ACTIVATED;
			LOG_DBG("activated%s", stack->ce.from_sleep ? " from sleep" : "");
			return 0;
		case NFCS_RF_LISTEN_DEACTIVATED:
			left(stack, evt.to_sleep);
			ret = nfcs_pump_set(stack, NFCS_STATE_LISTENING);
			if (ret != 0) {
				return ret;
			}
			event->type = NFCS_EVT_CE_DEACTIVATED;
			return 0;
		case NFCS_RF_LISTEN_DATA:
			ret = on_frame(stack, evt.rx_bits, t0);
			if (ret == LEFT) {
				ret = nfcs_pump_set(stack, NFCS_STATE_LISTENING);
				if (ret != 0) {
					return ret;
				}
				event->type = NFCS_EVT_CE_DEACTIVATED;
				return 0;
			}
			if (ret == WRITTEN) {
				event->type = NFCS_EVT_CE_NDEF_WRITTEN;
				return 0;
			}
			if (ret != 0) {
				return ret;
			}
			break;
		default:
			LOG_DBG("unexpected listen event %d", (int)evt.type);
			nfcs_fault_set(stack, NFCS_FAULT_CORE, -EIO, (uint32_t)evt.type);
			return -EIO;
		}
	}
}
