/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The radio the conformance suite runs against: the fake provider in one of
 * its poses, chosen at build time (RF_CONF_POSE in CMakeLists.txt), and the
 * far end the suite drives it through. Every capability value here is the
 * fake's own choice, not a chip's.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include "rf_conf.h"
#include "rf_fake.h"
#include "rf_provider.h"

#define POLL_RATES_AB                                                                              \
	(BIT(NFCS_BITRATE_106) | BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424) |                   \
	 BIT(NFCS_BITRATE_848))
#define RATES_F        (BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424))
#define RATES_V        BIT(NFCS_BITRATE_V_26)
#define RATES_106      BIT(NFCS_BITRATE_106)
/* Listen A at two rates: caller parity is carried at 106 kbit/s only (rf.h). */
#define RATES_A_LISTEN (BIT(NFCS_BITRATE_106) | BIT(NFCS_BITRATE_212))
#define TIERS_POLL     (NFCS_TIER_RF | NFCS_TIER_FRAME)
#define ALL_FEATURES                                                                               \
	(BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_COLLISION_POS) |                        \
	 BIT(NFCS_RF_FEAT_POLL_CALLER_PARITY) | BIT(NFCS_RF_FEAT_LISTEN_CALLER_PARITY) |           \
	 BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD) | BIT(NFCS_RF_FEAT_LISTEN_EXACT_A) |                    \
	 BIT(NFCS_RF_FEAT_FIELD_INFO) | BIT(NFCS_RF_FEAT_LPCD))
#define REPLY_US     500U
#define TRANSPORT_MS 5U
#define FWT_FC_MAX   (1U << 20)

static struct fake_rf fake;

#if !defined(RF_CONF_POSE_LISTEN_ONLY) && !defined(RF_CONF_POSE_POLL_BASIC)
/* Only transceive and abort on a session handle. */
static const struct nfcs_rf_api session_api = {
	.transceive = fake_rf_transceive,
	.abort = fake_rf_abort,
};
#endif

#if defined(RF_CONF_POSE_FULL)

static const struct nfcs_rf_caps caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {TIERS_POLL, TIERS_POLL, TIERS_POLL, TIERS_POLL},
		  [NFCS_RF_ROLE_LISTEN] = {NFCS_TIER_RF, NFCS_TIER_RF, NFCS_TIER_RF, NFCS_TIER_RF}},
	.features = ALL_FEATURES,
	.max_frame = {FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX},
	.nfcid1_max = 10U,
	.reply_us = {REPLY_US, REPLY_US, REPLY_US, REPLY_US},
	.transport_ms = TRANSPORT_MS,
	.fwt_fc_max = FWT_FC_MAX,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {POLL_RATES_AB, POLL_RATES_AB, RATES_F, RATES_V},
		     [NFCS_RF_ROLE_LISTEN] = {RATES_A_LISTEN, RATES_106, RATES_F, RATES_V}},
	.max_frame_caller_parity = {[NFCS_TECH_A] = FAKE_RF_CALLER_PARITY_MAX},
};
#define API          (&fake_rf_api_all)
#define SESSION_TECH NFCS_TECH_A
#define TARGET_FLAGS (RF_CONF_SHORT_ANY | RF_CONF_CLAIM_ENODEV | RF_CONF_FAIL_EXACT)

static const struct nfcs_rf_caps session_caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {TIERS_POLL}},
	.features = BIT(NFCS_RF_FEAT_COLLISION_POS) | BIT(NFCS_RF_FEAT_POLL_CALLER_PARITY),
	.max_frame = {FAKE_RF_FRAME_MAX},
	.max_frame_caller_parity = {[NFCS_TECH_A] = FAKE_RF_CALLER_PARITY_MAX},
	.transport_ms = TRANSPORT_MS,
	.fwt_fc_max = FWT_FC_MAX,
};

#elif defined(RF_CONF_POSE_LISTEN_ONLY)

static const struct nfcs_rf_caps caps = {
	.tiers = {[NFCS_RF_ROLE_LISTEN] = {NFCS_TIER_RF, NFCS_TIER_RF, NFCS_TIER_RF, NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM),
	.max_frame = {32U, 32U, 32U, 32U},
	.nfcid1_max = 4U,
	.transport_ms = TRANSPORT_MS,
	.bitrates = {[NFCS_RF_ROLE_LISTEN] = {RATES_106, RATES_106, RATES_F, RATES_V}},
};
static const struct nfcs_rf_api api = {
	.claim = fake_rf_claim,
	.release = fake_rf_release,
	.set_mode = fake_rf_set_mode,
	.reset = fake_rf_reset,
	.chip_reset = fake_rf_chip_reset,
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
#define API          (&api)
#define SESSION_TECH NFCS_TECH_A
#define TARGET_FLAGS (RF_CONF_CLAIM_ENODEV | RF_CONF_FAIL_EXACT)

#elif defined(RF_CONF_POSE_FRAME_ONLY)

static const struct nfcs_rf_caps caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {NFCS_TIER_FRAME, NFCS_TIER_FRAME, NFCS_TIER_FRAME, 0U},
		  [NFCS_RF_ROLE_LISTEN] = {NFCS_TIER_FRAME}},
	/*
	 * Listen caller parity advertised although listen A has the frame tier
	 * only, so that the refusal of rf.h for that case is reached; the radio
	 * handles SLP_REQ itself.
	 */
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD) |
		    BIT(NFCS_RF_FEAT_LISTEN_CALLER_PARITY) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SLEEP),
	.max_frame = {32U, 32U, 32U, 0U},
	.nfcid1_max = 7U,
	.reply_us = {REPLY_US},
	.transport_ms = TRANSPORT_MS,
	.fwt_fc_max = FWT_FC_MAX,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {BIT(NFCS_BITRATE_106) | BIT(NFCS_BITRATE_212),
					    RATES_106, BIT(NFCS_BITRATE_212), 0U},
		     [NFCS_RF_ROLE_LISTEN] = {RATES_106}},
	.max_frame_caller_parity = {[NFCS_TECH_A] = 28U},
};
static const struct nfcs_rf_api api = {
	.claim = fake_rf_claim,
	.release = fake_rf_release,
	.set_mode = fake_rf_set_mode,
	.reset = fake_rf_reset,
	.chip_reset = fake_rf_chip_reset,
	.field = fake_rf_field,
	.transceive = fake_rf_transceive,
	.listen_start_a = fake_rf_listen_start_a,
	.listen_wait = fake_rf_listen_wait,
	.listen_send = fake_rf_listen_send,
	.listen_skip = fake_rf_listen_skip,
	.listen_stop = fake_rf_listen_stop,
	.abort = fake_rf_abort,
};
#define API          (&api)
#define SESSION_TECH NFCS_TECH_A
#define TARGET_FLAGS (RF_CONF_CLAIM_ENODEV | RF_CONF_FAIL_EXACT)

static const struct nfcs_rf_caps session_caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {NFCS_TIER_FRAME}},
	.max_frame = {32U},
	.transport_ms = TRANSPORT_MS,
	.fwt_fc_max = FWT_FC_MAX,
};

#elif defined(RF_CONF_POSE_NO_CLAIM)

static const struct nfcs_rf_caps caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {TIERS_POLL, NFCS_TIER_FRAME}},
	.max_frame = {FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX},
	.transport_ms = TRANSPORT_MS,
	.fwt_fc_max = FWT_FC_MAX,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {RATES_106, RATES_106}},
};
static const struct nfcs_rf_api api = {
	.field = fake_rf_field,
	.transceive = fake_rf_transceive,
	.abort = fake_rf_abort,
};
#define API          (&api)
#define SESSION_TECH NFCS_TECH_B
#define TARGET_FLAGS (RF_CONF_CLAIM_ENODEV | RF_CONF_FAIL_EXACT)

static const struct nfcs_rf_caps session_caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {TIERS_POLL, NFCS_TIER_FRAME}},
	.max_frame = {FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX},
	.transport_ms = TRANSPORT_MS,
	.fwt_fc_max = FWT_FC_MAX,
};

#elif defined(RF_CONF_POSE_POLL_BASIC)

static const struct nfcs_rf_caps caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM),
	.max_frame = {16U},
	.transport_ms = TRANSPORT_MS,
	.fwt_fc_max = FWT_FC_MAX,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {RATES_106}},
};
static const struct nfcs_rf_api api = {
	.claim = fake_rf_claim,
	.release = fake_rf_release,
	.set_mode = fake_rf_set_mode,
	.reset = fake_rf_reset,
	.chip_reset = fake_rf_chip_reset,
	.field = fake_rf_field,
	.transceive = fake_rf_transceive,
	.abort = fake_rf_abort,
};
#define API          (&api)
#define SESSION_TECH NFCS_TECH_A
#define TARGET_FLAGS (RF_CONF_CLAIM_ENODEV | RF_CONF_FAIL_EXACT)

#else
#error "RF_CONF_POSE must be full, listen_only, frame_only, no_claim or poll_basic"
#endif

FAKE_RF_DEFINE(fake_radio, &fake, &caps, API);

#if defined(RF_CONF_POSE_LISTEN_ONLY) || defined(RF_CONF_POSE_POLL_BASIC)
#define SESSION NULL
#else
FAKE_RF_SESSION_DEFINE(fake_session, &fake, &session_caps, &session_api, &fake_radio);
#define SESSION (&fake_session)
#endif

static void peer_reset(void)
{
	fake_rf_reset_all(&fake);
	fake_rf_set_session_tech(&fake, SESSION_TECH);
}

static void peer_answer(const struct rf_conf_answer *in)
{
	static const enum fake_rf_answer_kind kinds[] = {
		[RF_CONF_ANS_OK] = FAKE_RF_ANS_OK,
		[RF_CONF_ANS_NONE] = FAKE_RF_ANS_NONE,
		[RF_CONF_ANS_LATE] = FAKE_RF_ANS_LATE,
		[RF_CONF_ANS_CRC_BAD] = FAKE_RF_ANS_CRC_BAD,
		[RF_CONF_ANS_PARITY_BAD] = FAKE_RF_ANS_PARITY_BAD,
		[RF_CONF_ANS_COLLISION] = FAKE_RF_ANS_COLLISION,
		[RF_CONF_ANS_FRAMING_BAD] = FAKE_RF_ANS_FRAMING_BAD,
		[RF_CONF_ANS_HOLD] = FAKE_RF_ANS_HOLD,
	};
	struct fake_rf_answer a = {.kind = kinds[in->kind],
				   .bits = in->bits,
				   .coll_bit = in->coll_bit,
				   .delay_ms = in->delay_ms};
	size_t bytes = MIN(DIV_ROUND_UP(in->bits, 8U), FAKE_RF_FRAME_MAX);

	if (in->data != NULL) {
		memcpy(a.data, in->data, bytes);
	}
	if (in->par != NULL) {
		memcpy(a.par, in->par, DIV_ROUND_UP(bytes, 8U));
	}
	fake_rf_push_answer(&fake, &a);
}

static void peer_step(const struct rf_conf_step *in)
{
	static const enum fake_rf_step_kind kinds[] = {
		[RF_CONF_STEP_FIELD_ON] = FAKE_RF_STEP_FIELD_ON,
		[RF_CONF_STEP_FIELD_OFF] = FAKE_RF_STEP_FIELD_OFF,
		[RF_CONF_STEP_ACTIVATE] = FAKE_RF_STEP_ACTIVATE,
		[RF_CONF_STEP_FRAME] = FAKE_RF_STEP_FRAME,
		[RF_CONF_STEP_FRAME_DAMAGED] = FAKE_RF_STEP_FRAME_DAMAGED,
		[RF_CONF_STEP_SLEEP_REQ] = FAKE_RF_STEP_SLEEP_REQ,
	};
	struct fake_rf_step s = {.kind = kinds[in->kind], .bits = in->bits};
	size_t bytes = MIN(DIV_ROUND_UP(in->bits, 8U), FAKE_RF_FRAME_MAX);

	if (in->data != NULL) {
		memcpy(s.data, in->data, bytes);
	}
	if (in->par != NULL) {
		memcpy(s.par, in->par, DIV_ROUND_UP(bytes, 8U));
	}
	fake_rf_push_step(&fake, &s);
}

static size_t peer_sent_count(void)
{
	return fake.sent_total;
}

static bool peer_sent(size_t i, struct rf_conf_sent *out)
{
	const struct fake_rf_sent *s = fake_rf_sent_frame(&fake, i);

	if (s == NULL) {
		return false;
	}
	*out = (struct rf_conf_sent){
		.listen = s->listen,
		.flags = s->flags,
		.tx = s->tx,
		.tx_bits = s->tx_bits,
		.tx_par = s->tx_par,
		.fwt_fc = s->fwt_fc,
	};
	return true;
}

static void peer_external_field(bool present)
{
	fake_rf_set_external_field(&fake, present);
}

static void peer_lpcd_change(void)
{
	fake_rf_lpcd_change(&fake);
}

static void peer_advance_us(uint32_t us)
{
	fake_rf_advance_us(&fake, us);
}

/* The two operation lists have the same order. */
BUILD_ASSERT((int)RF_CONF_OP_COUNT == (int)FAKE_RF_OP_COUNT);
BUILD_ASSERT((int)RF_CONF_LISTENER_SLEEP == (int)FAKE_RF_LISTENER_SLEEP);

static void peer_fail_next(enum rf_conf_op op, int err)
{
	fake_rf_fail_next(&fake, (enum fake_rf_op)op, err);
}

static void peer_hold(enum rf_conf_op op)
{
	fake_rf_hold(&fake, (enum fake_rf_op)op);
}

static void peer_unhold(void)
{
	fake_rf_unhold(&fake);
}

static unsigned int peer_calls(void)
{
	return fake.calls_total;
}

static unsigned int peer_violations(void)
{
	return fake.wrong_thread + fake.aborted_at_entry + fake.dispatch_breaks;
}

static bool peer_field_on(void)
{
	return fake.field_on;
}

static enum rf_conf_listener peer_listener(void)
{
	return (enum rf_conf_listener)fake.listener;
}

static const void *peer_identity(enum nfcs_tech tech)
{
	switch (tech) {
	case NFCS_TECH_A:
		return &fake.id_a;
	case NFCS_TECH_B:
		return &fake.id_b;
	case NFCS_TECH_F:
		return &fake.id_f;
	default:
		return &fake.id_v;
	}
}

static const struct rf_conf_peer peer = {
	.reset = peer_reset,
	.answer = peer_answer,
	.step = peer_step,
	.sent_count = peer_sent_count,
	.sent = peer_sent,
	.external_field = peer_external_field,
	.lpcd_change = peer_lpcd_change,
	.advance_us = peer_advance_us,
	.fail_next = peer_fail_next,
	.hold = peer_hold,
	.unhold = peer_unhold,
	.calls = peer_calls,
	.violations = peer_violations,
	.field_on = peer_field_on,
	.listener = peer_listener,
	.identity = peer_identity,
};

const struct rf_conf_target rf_conf_target = {
	.name = "fake",
	.rf = &fake_radio,
	.session = SESSION,
	.session_tech = SESSION_TECH,
	.peer = &peer,
	.flags = TARGET_FLAGS,
};

static int fake_target_init(void)
{
	peer_reset();
	return 0;
}

SYS_INIT(fake_target_init, APPLICATION, 0);
