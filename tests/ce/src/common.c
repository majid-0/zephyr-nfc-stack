/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 6.6.3 (Table 10, NFCID1 size
 *          bits) and Req 6.8.2.3 (SEL_RES of a Type 2 tag)
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "common.h"

#define RATES_106 BIT(NFCS_BITRATE_106)
#define LISTEN_FEATURES                                                                            \
	(BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD) |                      \
	 BIT(NFCS_RF_FEAT_LISTEN_EXACT_A) | BIT(NFCS_RF_FEAT_FIELD_INFO))

struct fake_rf ce_fake;

static const struct nfcs_rf_api listen_api = {
	.claim = fake_rf_claim,
	.release = fake_rf_release,
	.set_mode = fake_rf_set_mode,
	.reset = fake_rf_reset,
	.chip_reset = fake_rf_chip_reset,
	.listen_start_a = fake_rf_listen_start_a,
	.listen_wait = fake_rf_listen_wait,
	.listen_send = fake_rf_listen_send,
	.listen_skip = fake_rf_listen_skip,
	.listen_stop = fake_rf_listen_stop,
	.abort = fake_rf_abort,
};

/* As listen_api, with the listen calls of NFC-B, NFC-F and NFC-V too. */
static const struct nfcs_rf_api listen_all_api = {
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

#define LISTEN_CAPS_OF(_tier, _features, _max_frame, _reply_us)                                    \
	{                                                                                          \
		.tiers = {[NFCS_RF_ROLE_LISTEN] = {(_tier)}},                                      \
		.features = (_features),                                                           \
		.max_frame = {(_max_frame)},                                                       \
		.nfcid1_max = 10U,                                                                 \
		.reply_us = {(_reply_us)},                                                         \
		.transport_ms = 5U,                                                                \
		.bitrates = {[NFCS_RF_ROLE_LISTEN] = {RATES_106}},                                 \
	}

#define LISTEN_CAPS(_tier, _features)                                                              \
	LISTEN_CAPS_OF(_tier, _features, FAKE_RF_FRAME_MAX, CE_REPLY_US)

static const struct nfcs_rf_caps caps_full =
	LISTEN_CAPS(NFCS_TIER_RF | NFCS_TIER_FRAME, LISTEN_FEATURES);
static const struct nfcs_rf_caps caps_frame = LISTEN_CAPS(NFCS_TIER_FRAME, LISTEN_FEATURES);
static const struct nfcs_rf_caps caps_nosdd =
	LISTEN_CAPS(NFCS_TIER_RF, LISTEN_FEATURES & ~BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD));
static const struct nfcs_rf_caps caps_slow =
	LISTEN_CAPS_OF(NFCS_TIER_FRAME, LISTEN_FEATURES, FAKE_RF_FRAME_MAX, 0U);
static const struct nfcs_rf_caps caps_small =
	LISTEN_CAPS_OF(NFCS_TIER_FRAME, LISTEN_FEATURES, CE_SMALL_FRAME, CE_REPLY_US);
static const struct nfcs_rf_caps caps_raw = {
	.tiers = {[NFCS_RF_ROLE_LISTEN] = {NFCS_TIER_RF | NFCS_TIER_FRAME}},
	.features = LISTEN_FEATURES | BIT(NFCS_RF_FEAT_LISTEN_CALLER_PARITY),
	.max_frame = {FAKE_RF_FRAME_MAX},
	.nfcid1_max = 10U,
	.reply_us = {CE_REPLY_US},
	.transport_ms = 5U,
	.bitrates = {[NFCS_RF_ROLE_LISTEN] = {RATES_106}},
	.max_frame_caller_parity = {FAKE_RF_CALLER_PARITY_MAX},
};

/* Every technology at the frame tier; F at 212 and 424 kbit/s (the fake's own choice). */
static const struct nfcs_rf_caps caps_bfv = {
	.tiers = {[NFCS_RF_ROLE_LISTEN] = {NFCS_TIER_FRAME, NFCS_TIER_FRAME, NFCS_TIER_FRAME,
					   NFCS_TIER_FRAME}},
	.features = LISTEN_FEATURES,
	.max_frame = {FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX, FAKE_RF_FRAME_MAX},
	.nfcid1_max = 10U,
	.reply_us = {CE_REPLY_US, CE_REPLY_US, CE_REPLY_US, CE_REPLY_US},
	.transport_ms = 5U,
	.bitrates = {[NFCS_RF_ROLE_LISTEN] = {RATES_106, RATES_106,
					      BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424),
					      BIT(NFCS_BITRATE_V_26)}},
};

/*
 * The listen side of the radios of this repository, as their capability
 * tables state it (subsys/nfc_stack/rf/rf_st25r3916.c, rf_nfct.c): what
 * nfcs_start() decides from. Frame sizes are the fake's.
 */
static const struct nfcs_rf_caps caps_st25r = {
	.tiers = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD) |
		    BIT(NFCS_RF_FEAT_LISTEN_EXACT_A) | BIT(NFCS_RF_FEAT_FIELD_INFO),
	.max_frame = {[NFCS_TECH_A] = FAKE_RF_FRAME_MAX},
	.nfcid1_max = 7U,
	.transport_ms = 5U,
	.bitrates = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = RATES_106}},
};
static const struct nfcs_rf_caps caps_nfct = {
	.tiers = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD) |
		    BIT(NFCS_RF_FEAT_FIELD_INFO) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SLEEP) |
		    BIT(NFCS_RF_FEAT_LISTEN_CALLER_PARITY),
	.max_frame = {[NFCS_TECH_A] = FAKE_RF_FRAME_MAX},
	.nfcid1_max = 10U,
	.reply_us = {[NFCS_TECH_A] = CE_REPLY_US},
	.transport_ms = 5U,
	.bitrates = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = RATES_106}},
	.max_frame_caller_parity = {[NFCS_TECH_A] = FAKE_RF_CALLER_PARITY_MAX},
};

/* The radio a provider would define for node @p _label (rf.h, NFCS_RF_DT_NAME()). */
#define CE_RADIO_DEFINE_API(_label, _caps, _api)                                                   \
	static struct nfcs_rf_state _label##_rf_state;                                             \
	const struct nfcs_rf NFCS_RF_DT_NAME(DT_NODELABEL(_label)) = {                             \
		.api = (_api),                                                                     \
		.caps = &(_caps),                                                                  \
		.data = &ce_fake,                                                                  \
		.state = &_label##_rf_state,                                                       \
	}
#define CE_RADIO_DEFINE(_label, _caps) CE_RADIO_DEFINE_API(_label, _caps, &listen_api)

CE_RADIO_DEFINE(ce_radio, caps_full);
CE_RADIO_DEFINE(ce_frame, caps_frame);
CE_RADIO_DEFINE(ce_nosdd, caps_nosdd);
CE_RADIO_DEFINE(ce_both, caps_full);
CE_RADIO_DEFINE(ce_slow, caps_slow);
CE_RADIO_DEFINE(ce_small, caps_small);
CE_RADIO_DEFINE(ce_raw, caps_raw);
CE_RADIO_DEFINE_API(ce_bfv, caps_bfv, &listen_all_api);
CE_RADIO_DEFINE_API(ce_st25r, caps_st25r, &listen_all_api);
CE_RADIO_DEFINE_API(ce_nfct, caps_nfct, &listen_all_api);

/* The backend a backend would define for node ce_both (stack.h, NFCS_BACKEND_DT_NAME()). */
static struct fake_backend both_backend_data;
const struct nfcs_backend NFCS_BACKEND_DT_NAME(DT_NODELABEL(ce_both)) = {
	.api = &fake_backend_api,
	.data = &both_backend_data,
};
struct fake_backend *const ce_both_fake = &both_backend_data;

NFCS_STACK_DT_DEFINE(ce_stack, DT_NODELABEL(ce_radio));
NFCS_STACK_DT_DEFINE(ce_frame_stack, DT_NODELABEL(ce_frame));
NFCS_STACK_DT_DEFINE(ce_nosdd_stack, DT_NODELABEL(ce_nosdd));
NFCS_STACK_DT_DEFINE(ce_both_stack, DT_NODELABEL(ce_both));
NFCS_STACK_DT_DEFINE(ce_bare_stack, DT_NODELABEL(ce_bare));
NFCS_STACK_DT_DEFINE(ce_slow_stack, DT_NODELABEL(ce_slow));
NFCS_STACK_DT_DEFINE(ce_small_stack, DT_NODELABEL(ce_small));
NFCS_STACK_DT_DEFINE(ce_raw_stack, DT_NODELABEL(ce_raw));
NFCS_STACK_DT_DEFINE(ce_bfv_stack, DT_NODELABEL(ce_bfv));
NFCS_STACK_DT_DEFINE(ce_st25r_stack, DT_NODELABEL(ce_st25r));
NFCS_STACK_DT_DEFINE(ce_nfct_stack, DT_NODELABEL(ce_nfct));

/* SENS_RES 44h 00h: double-size NFCID1 (Table 10); SEL_RES 00h: Type 2 tag (Req 6.8.2.3). */
const struct nfcs_listen_a ce_id_t2t = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
};

void ce_before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&ce_stack);
	(void)nfcs_stop(&ce_frame_stack);
	(void)nfcs_stop(&ce_nosdd_stack);
	(void)nfcs_stop(&ce_both_stack);
	(void)nfcs_stop(&ce_slow_stack);
	(void)nfcs_stop(&ce_small_stack);
	(void)nfcs_stop(&ce_raw_stack);
	(void)nfcs_stop(&ce_bfv_stack);
	(void)nfcs_stop(&ce_st25r_stack);
	(void)nfcs_stop(&ce_nfct_stack);
	fake_rf_reset_all(&ce_fake);
	fake_backend_reset(ce_both_fake);
}

void ce_after(void *fixture)
{
	ARG_UNUSED(fixture);

	zassert_equal(ce_fake.wrong_thread, 0U, "a call reached the fake from another thread");
	zassert_equal(ce_fake.dispatch_breaks, 0U, "a dispatch promise was broken");
}

void ce_step(enum fake_rf_step_kind kind, const uint8_t *data, size_t bits)
{
	struct fake_rf_step s = {.kind = kind, .bits = bits};

	if (data != NULL) {
		memcpy(s.data, data, DIV_ROUND_UP(bits, 8U));
	}
	fake_rf_push_step(&ce_fake, &s);
}

void ce_expect_event(struct nfcs_stack *stack, enum nfcs_event_type type)
{
	struct nfcs_event evt;
	int ret = nfcs_process(stack, &evt, K_NO_WAIT);

	zassert_equal(ret, 0, "process: %d", ret);
	zassert_equal(evt.type, type, "event %d, wanted %d", evt.type, type);
	zassert_is_null(evt.target);
}

void ce_activate(struct nfcs_stack *stack)
{
	ce_step(FAKE_RF_STEP_ACTIVATE, NULL, 0U);
	ce_expect_event(stack, NFCS_EVT_CE_ACTIVATED);
}

const struct fake_rf_sent *ce_frame(struct nfcs_stack *stack, const uint8_t *data, size_t bits,
				    bool *left)
{
	struct nfcs_event evt;
	size_t before = ce_fake.sent_total;
	int ret;

	ce_step(FAKE_RF_STEP_FRAME, data, bits);
	ret = nfcs_process(stack, &evt, K_NO_WAIT);
	*left = false;
	if (ret == 0) {
		zassert_equal(evt.type, NFCS_EVT_CE_DEACTIVATED, "event %d", evt.type);
		*left = true;
	} else {
		zassert_equal(ret, -EAGAIN, "process: %d", ret);
	}
	if (ce_fake.sent_total == before) {
		return NULL;
	}
	zassert_equal(ce_fake.sent_total, before + 1U, "more than one answer");
	return fake_rf_sent_frame(&ce_fake, before);
}

enum nfcs_ce_action ce_silent_frame(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				    size_t rsp_cap, size_t *rsp_bits)
{
	(void)user;
	(void)cmd;
	(void)cmd_len;
	(void)rsp;
	(void)rsp_cap;
	*rsp_bits = 0U;
	return NFCS_CE_SILENT;
}

enum nfcs_ce_action ce_silent_apdu(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_len)
{
	return ce_silent_frame(user, cmd, cmd_len, rsp, rsp_cap, rsp_len);
}

enum nfcs_ce_action ce_silent_raw(void *user, const uint8_t *cmd, const uint8_t *cmd_par,
				  size_t cmd_bits, uint8_t *rsp, uint8_t *rsp_par, size_t rsp_cap,
				  size_t *rsp_bits)
{
	(void)cmd_par;
	(void)rsp_par;
	return ce_silent_frame(user, cmd, cmd_bits, rsp, rsp_cap, rsp_bits);
}
