/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.6.3 (Table 10), 6.7.2, 7.6.2, 8.6.2
 *          and 9.6.2 (listen identities)
 */

/* Helpers and hooks of the conformance suite. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"
#include "rf_provider.h"

#define HELPER_STACK_SIZE 1536
#define HELPER_JOIN       K_SECONDS(5)

static K_THREAD_STACK_DEFINE(helper_stack, HELPER_STACK_SIZE);
static struct k_thread helper;
static bool helper_started;
static int (*helper_fn)(void *arg);
static void *helper_arg;
static uint32_t helper_delay_ms;
static int helper_ret;
static int64_t helper_at;

ZTEST_SUITE(rf_conf, NULL, NULL, rf_conf_before, rf_conf_after, NULL);

const struct nfcs_rf *rf_conf_rf(void)
{
	return rf_conf_target.rf;
}

const struct nfcs_rf *rf_conf_session(void)
{
	return rf_conf_target.session;
}

const struct rf_conf_peer *rf_conf_peer(void)
{
	return rf_conf_target.peer;
}

bool rf_conf_any_tier(enum nfcs_rf_role role)
{
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf_conf_rf(), role, (enum nfcs_tech)t) != 0U) {
			return true;
		}
	}
	return false;
}

bool rf_conf_has_op(enum rf_conf_op op)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	switch (op) {
	case RF_CONF_OP_CLAIM:
	case RF_CONF_OP_RELEASE:
	case RF_CONF_OP_SET_MODE:
	case RF_CONF_OP_RESET:
	case RF_CONF_OP_CHIP_RESET:
		return nfcs_rf_has(rf, NFCS_RF_FEAT_DIRECT_CLAIM);
	case RF_CONF_OP_FIELD:
	case RF_CONF_OP_TRANSCEIVE:
		return rf_conf_any_tier(NFCS_RF_ROLE_POLL);
	case RF_CONF_OP_LPCD_WAIT:
		return nfcs_rf_has(rf, NFCS_RF_FEAT_LPCD);
	case RF_CONF_OP_LISTEN_START_A:
		return nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) != 0U;
	case RF_CONF_OP_LISTEN_START_B:
		return nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_B) != 0U;
	case RF_CONF_OP_LISTEN_START_F:
		return nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_F) != 0U;
	case RF_CONF_OP_LISTEN_START_V:
		return nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_V) != 0U;
	default:
		return rf_conf_any_tier(NFCS_RF_ROLE_LISTEN);
	}
}

enum nfcs_bitrate rf_conf_rate(enum nfcs_rf_role role, enum nfcs_tech tech)
{
	uint32_t mask = nfcs_rf_limit(rf_conf_rf(),
				      (role == NFCS_RF_ROLE_POLL) ? NFCS_RF_LIMIT_POLL_BITRATES
								  : NFCS_RF_LIMIT_LISTEN_BITRATES,
				      tech);

	RF_CONF_NEED(mask != 0U);
	return (enum nfcs_bitrate)(find_lsb_set(mask) - 1U);
}

uint32_t rf_conf_fwt(void)
{
	/* Any value from 1 to the limit; the test's own choice. */
	return MIN(nfcs_rf_limit(rf_conf_rf(), NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_A), 4096U);
}

void rf_conf_no_violations(void)
{
	if (rf_conf_peer()->violations != NULL) {
		zassert_equal(rf_conf_peer()->violations(), 0U,
			      "the provider was called against its preconditions");
	}
}

unsigned int rf_conf_calls(void)
{
	return (rf_conf_peer()->calls != NULL) ? rf_conf_peer()->calls() : 0U;
}

void rf_conf_claim(void)
{
	int ret;

	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM));
	ret = nfcs_rf_claim(rf_conf_rf());
	/* -EBUSY: this case holds it already. */
	zassert_true(ret == 0 || ret == -EBUSY, "claim: %d", ret);
}

void rf_conf_poll_tier(enum nfcs_tech tech, uint8_t tier)
{
	enum nfcs_bitrate rate;

	RF_CONF_NEED((nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, tech) & tier) != 0U);
	rate = rf_conf_rate(NFCS_RF_ROLE_POLL, tech);
	rf_conf_claim();
	zassert_equal(nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_POLL, tech, rate, rate), 0);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), 0);
}

void rf_conf_poll(enum nfcs_tech tech)
{
	rf_conf_poll_tier(tech, NFCS_TIER_RF | NFCS_TIER_FRAME);
}

void rf_conf_listen_mode(enum nfcs_tech tech)
{
	enum nfcs_bitrate rate;

	RF_CONF_NEED(nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, tech) != 0U);
	rate = rf_conf_rate(NFCS_RF_ROLE_LISTEN, tech);
	rf_conf_claim();
	zassert_equal(nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, tech, rate, rate), 0);
}

/* Single size NFCID1 (b8 b7 = 00b) with bit frame SDD 00100b (Digital 2.3 Table 10). */
static const struct nfcs_listen_a default_id_a = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4,
	.nfcid1 = {0x01, 0x02, 0x03, 0x04},
};

static const struct nfcs_listen_b default_id_b = {
	.nfcid0 = {0x11, 0x22, 0x33, 0x44},
	.application_data = {0x00, 0x00, 0x00, 0x00},
};

static const struct nfcs_listen_f default_id_f = {
	.system_code = {0x12, 0xFC},
	.nfcid2 = {0x02, 0xFE, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06},
	.pad = {0},
};

static const struct nfcs_listen_v default_id_v = {
	.dsfid = 0x00,
	.uid = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0xE0},
};

const void *rf_conf_default_id(enum nfcs_tech tech)
{
	switch (tech) {
	case NFCS_TECH_A:
		return &default_id_a;
	case NFCS_TECH_B:
		return &default_id_b;
	case NFCS_TECH_F:
		return &default_id_f;
	default:
		return &default_id_v;
	}
}

int rf_conf_listen_start(enum nfcs_tech tech, const void *id, uint32_t flags)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	if (id == NULL) {
		id = rf_conf_default_id(tech);
	}
	switch (tech) {
	case NFCS_TECH_A:
		return nfcs_rf_listen_start_a(rf, id, flags);
	case NFCS_TECH_B:
		return nfcs_rf_listen_start_b(rf, id);
	case NFCS_TECH_F:
		return nfcs_rf_listen_start_f(rf, id);
	default:
		return nfcs_rf_listen_start_v(rf, id);
	}
}

void rf_conf_listening(enum nfcs_tech tech)
{
	rf_conf_listen_mode(tech);
	if (tech == NFCS_TECH_A) {
		RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LISTEN_AUTO_SDD));
	}
	zassert_equal(rf_conf_listen_start(tech, NULL, 0U), 0);
}

void rf_conf_answer(enum rf_conf_ans kind, const uint8_t *data, size_t bits)
{
	const struct rf_conf_answer a = {.kind = kind, .data = data, .bits = bits};

	RF_CONF_NEED_PEER(answer);
	rf_conf_peer()->answer(&a);
}

void rf_conf_step(enum rf_conf_step_kind kind, const uint8_t *data, size_t bits)
{
	const struct rf_conf_step s = {.kind = kind, .data = data, .bits = bits};

	RF_CONF_NEED_PEER(step);
	rf_conf_peer()->step(&s);
}

void rf_conf_field_on(void)
{
	static uint8_t buf[4];
	struct nfcs_rf_listen_evt evt = {.rx = buf, .rx_cap = sizeof(buf), .rx_par = buf};

	rf_conf_step(RF_CONF_STEP_FIELD_ON, NULL, 0U);
	if (nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_FIELD_INFO)) {
		zassert_equal(nfcs_rf_listen_wait(rf_conf_rf(), &evt, K_MSEC(100)), 0);
		zassert_equal(evt.type, NFCS_RF_LISTEN_FIELD);
		zassert_true(evt.field_present);
	}
}

void rf_conf_frame(struct nfcs_rf_frame *frame, const uint8_t *tx, size_t tx_bytes, uint8_t *rx,
		   size_t rx_cap)
{
	*frame = (struct nfcs_rf_frame){
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = tx,
		.tx_bits = tx_bytes * 8U,
		.fwt_fc = rf_conf_fwt(),
		.rx = rx,
		.rx_cap = rx_cap,
	};
}

static void rf_conf_helper_run(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	if (helper_delay_ms > 0U) {
		k_msleep(helper_delay_ms);
	}
	helper_at = k_uptime_get();
	helper_ret = helper_fn(helper_arg);
}

void rf_conf_later(int (*fn)(void *arg), void *arg, uint32_t delay_ms)
{
	helper_fn = fn;
	helper_arg = arg;
	helper_delay_ms = delay_ms;
	helper_ret = -EINPROGRESS;
	helper_started = true;
	k_thread_create(&helper, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack),
			rf_conf_helper_run, NULL, NULL, NULL,
			k_thread_priority_get(k_current_get()), 0, K_NO_WAIT);
}

int rf_conf_join(void)
{
	zassert_equal(k_thread_join(&helper, HELPER_JOIN), 0, "helper thread did not finish");
	helper_started = false;
	return helper_ret;
}

int rf_conf_other(int (*fn)(void *arg), void *arg)
{
	rf_conf_later(fn, arg, 0U);
	return rf_conf_join();
}

int64_t rf_conf_later_at(void)
{
	return helper_at;
}

int rf_conf_abort_fn(void *arg)
{
	nfcs_rf_abort(arg);
	return 0;
}

static void helper_stop(void)
{
	if (helper_started) {
		k_thread_abort(&helper);
		helper_started = false;
	}
}

void rf_conf_before(void *fixture)
{
	const struct rf_conf_peer *peer = rf_conf_peer();

	ARG_UNUSED(fixture);

	helper_stop();
	if (peer->unhold != NULL) {
		peer->unhold();
	}
	if (rf_conf_session() != NULL) {
		(void)nfcs_rf_session_close(rf_conf_session());
	}
	/* Runs in the test thread, the owner of every earlier case. */
	(void)nfcs_rf_release(rf_conf_rf());
	(void)nfcs_rf_detach(rf_conf_rf());
	if (peer->reset != NULL) {
		peer->reset();
	}
}

void rf_conf_after(void *fixture)
{
	ARG_UNUSED(fixture);

	helper_stop();
	if (rf_conf_peer()->unhold != NULL) {
		rf_conf_peer()->unhold();
	}
}
