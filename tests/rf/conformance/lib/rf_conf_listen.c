/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.6.3 (Table 10, NFCID1 size and bit
 *          frame SDD), 6.7.2 (NFCID1 sizes, cascade tag), 6.8.2 (Table 20, SEL_RES cascade
 *          bit), 6.9.1 (Table 21, SLP_REQ), 7.8.1 (Table 39, SLPB_REQ);
 *          NFC Forum Activity 2.3, sections 6.10.1 and 6.14.1 (sleep after the answer);
 *          NFC Forum NCI 2.0, sections 5.3, 6.1.8 (Tables 33 and 34), 7.3.1 and 7.3.2
 *          (Table 80)
 */

/* Listen: start per technology, events, answers, skip and stop. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"

#define WAIT       K_MSEC(100)
#define SHORT_WAIT K_MSEC(20)

/* SENS_RES byte 1, NFCID1 size bits b8 b7 (Digital 2.3 Table 10): double and triple size. */
#define SENS_RES1_DOUBLE   0x40U
#define SENS_RES1_TRIPLE   0x80U
/* A bit outside what NCI 2.0 Table 33 lets a host set: SENS_RES byte 1 b6, RFU. */
#define SENS_RES1_RFU      0x20U
/* SENS_RES byte 2 b5, RFU (Digital 2.3 Table 11). */
#define SENS_RES2_RFU      0x10U
/* SEL_RES b1, a proprietary bit of NCI 2.0 Table 34. */
#define SEL_RES_PROP       0x01U
/* Bit frame SDD values b5-b1 of SENS_RES byte 1 (Digital 2.3 Table 10): 00000b, and one RFU. */
#define SENS_RES1_SDD_MASK 0x1FU
#define SENS_RES1_SDD_NONE 0x00U
#define SENS_RES1_SDD_RFU  0x03U
/* The cascade tag (Digital 2.3 section 6.7.2) and the cascade bit b3 of SEL_RES (Table 20). */
#define CASCADE_TAG        0x88U
#define SEL_RES_CASCADE    0x04U
/* A single-size nfcid10 of 08h: a random identifier (Digital 2.3 Table 17). */
#define NFCID10_RANDOM     0x08U
/* SLP_REQ (Digital 2.3 Table 21) and the first byte of SLPB_REQ (Table 39). */
#define SLP_REQ_B1         0x50U
#define SLP_REQ_B2         0x00U
#define SLPB_REQ_B1        0x50U

static uint8_t rx[16];
static uint8_t rx_par[4];
static struct nfcs_rf_listen_evt evt;
/* The first byte is the LEN of an NFC-F frame, the number of its bytes (Digital 2.3 Req 8.4.1.6).
 */
static const uint8_t cmd[3] = {0x03, 0x04, 0x26};
static const uint8_t reply[4] = {0x01, 0x02, 0x03, 0x04};

static int wait_for(k_timeout_t timeout)
{
	evt.rx = rx;
	evt.rx_cap = sizeof(rx);
	evt.rx_par = rx_par;
	return nfcs_rf_listen_wait(rf_conf_rf(), &evt, timeout);
}

static void expect_evt(enum nfcs_rf_listen_evt_type type)
{
	int ret = wait_for(WAIT);

	zassert_equal(ret, 0, "wait: %d", ret);
	zassert_equal(evt.type, type, "event %d, wanted %d", evt.type, type);
}

static bool startable(int t)
{
	if (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, t) == 0U) {
		return false;
	}
	return t != NFCS_TECH_A || nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LISTEN_AUTO_SDD);
}

static int first_startable(void)
{
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (startable(t)) {
			return t;
		}
	}
	return -1;
}

/* Listening on the first technology that can, and activated by the reader; or skip. */
static int activated(void)
{
	int t = first_startable();

	RF_CONF_NEED(t >= 0);
	rf_conf_listening(t);
	rf_conf_field_on();
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
	return t;
}

/* Activated and holding one received frame. */
static int with_frame(void)
{
	int t = activated();

	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(evt.rx_bits, 24U);
	return t;
}

/* An answer every listen tier carries: whole bytes with TX_CRC. */
static struct nfcs_rf_frame answer(void)
{
	return (struct nfcs_rf_frame){
		.flags = NFCS_RF_TX_CRC,
		.tx = reply,
		.tx_bits = 32U,
	};
}

static size_t sent_count(void)
{
	return (rf_conf_peer()->sent_count != NULL) ? rf_conf_peer()->sent_count() : 0U;
}

ZTEST(rf_conf, test_listen_start_needs_its_listen_mode)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	bool ran = false;

	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		enum nfcs_bitrate rate;

		if (!startable(t)) {
			continue;
		}
		ran = true;
		rf_conf_claim();
		zassert_equal(nfcs_rf_reset(rf), 0);
		zassert_equal(rf_conf_listen_start(t, NULL, 0U), -EBUSY, "tech %d no mode", t);
		if (nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, t) != 0U) {
			rate = rf_conf_rate(NFCS_RF_ROLE_POLL, t);
			zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, t, rate, rate), 0);
			zassert_equal(rf_conf_listen_start(t, NULL, 0U), -EBUSY, "tech %d poll", t);
		}
		for (int o = 0; o < NFCS_TECH_COUNT; o++) {
			if (o != t && nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, o) != 0U) {
				rate = rf_conf_rate(NFCS_RF_ROLE_LISTEN, o);
				zassert_equal(
					nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, o, rate, rate),
					0);
				zassert_equal(rf_conf_listen_start(t, NULL, 0U), -EBUSY,
					      "tech %d in listen %d", t, o);
				break;
			}
		}
		rf_conf_listen_mode(t);
		zassert_equal(rf_conf_listen_start(t, NULL, 0U), 0, "tech %d", t);
		zassert_equal(rf_conf_listen_start(t, NULL, 0U), -EALREADY, "tech %d", t);
		if (rf_conf_peer()->listener != NULL) {
			zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_IDLE);
		}
	}
	RF_CONF_NEED(ran);
}

ZTEST(rf_conf, test_listen_start_a_arguments)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	struct nfcs_listen_a id = *(const struct nfcs_listen_a *)rf_conf_default_id(NFCS_TECH_A);
	uint32_t max = nfcs_rf_limit(rf, NFCS_RF_LIMIT_NFCID1_MAX, NFCS_TECH_A);

	RF_CONF_NEED(startable(NFCS_TECH_A));
	rf_conf_listen_mode(NFCS_TECH_A);

	id.nfcid1_len = 5U;
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), -EINVAL);
	id.nfcid1_len = 0U;
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), -EINVAL);
	/* Size bits that do not match the length. */
	id.nfcid1_len = 7U;
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), -EINVAL);
	id.nfcid1_len = 4U;
	id.sens_res[0] |= SENS_RES1_DOUBLE;
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), -EINVAL);
	id.sens_res[0] |= SENS_RES1_TRIPLE;
	id.nfcid1_len = 10U;
	/* b8 b7 = 11b is RFU. */
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), -EINVAL);
	/* Another flag bit. */
	id = *(const struct nfcs_listen_a *)rf_conf_default_id(NFCS_TECH_A);
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, NFCS_RF_TX_CRC), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, RF_CONF_UNKNOWN_FLAG), -EINVAL);
	if (!nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_CALLER_PARITY) ||
	    (nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) & NFCS_TIER_RF) == 0U) {
		/* Caller parity needs the feature and the RF tier for listen A. */
		zassert_equal(nfcs_rf_listen_start_a(rf, &id, NFCS_RF_CALLER_PARITY), -ENOTSUP);
	}
	zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY, "a failed start left it listening");

	/* Each size up to the limit is accepted; above it -ENOTSUP. */
	id.sens_res[0] = 0x04U | SENS_RES1_DOUBLE;
	id.nfcid1_len = 7U;
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), (max >= 7U) ? 0 : -ENOTSUP);
	(void)nfcs_rf_listen_stop(rf);
	id.sens_res[0] = 0x04U | SENS_RES1_TRIPLE;
	id.nfcid1_len = 10U;
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), (max >= 10U) ? 0 : -ENOTSUP);
	(void)nfcs_rf_listen_stop(rf);
	id = *(const struct nfcs_listen_a *)rf_conf_default_id(NFCS_TECH_A);
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), 0);
}

ZTEST(rf_conf, test_listen_start_a_without_auto_sdd_is_enotsup)
{
	RF_CONF_NEED(nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) != 0U);
	struct nfcs_listen_a bad = *(const struct nfcs_listen_a *)rf_conf_default_id(NFCS_TECH_A);

	RF_CONF_NEED(!nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LISTEN_AUTO_SDD));
	rf_conf_listen_mode(NFCS_TECH_A);
	zassert_equal(rf_conf_listen_start(NFCS_TECH_A, NULL, 0U), -ENOTSUP);
	/* The arguments are checked before what the radio advertises. */
	bad.nfcid1_len = 5U;
	zassert_equal(nfcs_rf_listen_start_a(rf_conf_rf(), &bad, 0U), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_a(rf_conf_rf(), rf_conf_default_id(NFCS_TECH_A),
					     RF_CONF_UNKNOWN_FLAG),
		      -EINVAL);
	zassert_equal(nfcs_rf_listen_stop(rf_conf_rf()), -EALREADY);
}

ZTEST(rf_conf, test_listen_start_a_identity_bits)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	const struct nfcs_listen_a *def = rf_conf_default_id(NFCS_TECH_A);
	struct nfcs_listen_a ids[3] = {*def, *def, *def};
	bool exact = nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_EXACT_A);

	RF_CONF_NEED(startable(NFCS_TECH_A));
	rf_conf_listen_mode(NFCS_TECH_A);
	ids[0].sens_res[0] |= SENS_RES1_RFU;
	ids[1].sens_res[1] |= SENS_RES2_RFU;
	ids[2].sel_res |= SEL_RES_PROP;
	for (size_t i = 0; i < ARRAY_SIZE(ids); i++) {
		zassert_equal(nfcs_rf_listen_start_a(rf, &ids[i], 0U), exact ? 0 : -ENOTSUP,
			      "identity %u", i);
		zassert_equal(nfcs_rf_listen_stop(rf), exact ? 0 : -EALREADY);
	}
}

static int identity_matches(int t, const void *id)
{
	static const size_t sizes[NFCS_TECH_COUNT] = {
		sizeof(struct nfcs_listen_a), sizeof(struct nfcs_listen_b),
		sizeof(struct nfcs_listen_f), sizeof(struct nfcs_listen_v)};

	return memcmp(rf_conf_peer()->identity(t), id, sizes[t]);
}

ZTEST(rf_conf, test_listen_identity_read_during_the_call_only)
{
	static union {
		struct nfcs_listen_a a;
		struct nfcs_listen_b b;
		struct nfcs_listen_f f;
		struct nfcs_listen_v v;
	} id, copy;
	bool ran = false;

	RF_CONF_NEED_PEER(identity);
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (!startable(t)) {
			continue;
		}
		ran = true;
		memset(&id, 0, sizeof(id));
		memcpy(&id, rf_conf_default_id(t),
		       (t == NFCS_TECH_A)   ? sizeof(id.a)
		       : (t == NFCS_TECH_B) ? sizeof(id.b)
		       : (t == NFCS_TECH_F) ? sizeof(id.f)
					    : sizeof(id.v));
		copy = id;
		rf_conf_listen_mode(t);
		zassert_equal(rf_conf_listen_start(t, &id, 0U), 0);
		/* The caller reuses its buffer; the radio presents what it was given. */
		memset(&id, 0xA5, sizeof(id));
		zassert_equal(identity_matches(t, &copy), 0, "tech %d", t);
		zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	}
	RF_CONF_NEED(ran);
}

ZTEST(rf_conf, test_listen_events_per_technology)
{
	bool ran = false;

	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		bool field_info = nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_FIELD_INFO);

		if (!startable(t)) {
			continue;
		}
		ran = true;
		rf_conf_listening(t);
		rf_conf_step(RF_CONF_STEP_FIELD_ON, NULL, 0U);
		rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
		rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
		if (field_info) {
			expect_evt(NFCS_RF_LISTEN_FIELD);
			zassert_true(evt.field_present);
		}
		expect_evt(NFCS_RF_LISTEN_ACTIVATED);
		if (rf_conf_peer()->listener != NULL) {
			zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_ACTIVE);
		}
		expect_evt(NFCS_RF_LISTEN_DATA);
		zassert_equal(evt.rx_bits, 24U);
		zassert_mem_equal(rx, cmd, sizeof(cmd));
		zassert_equal(nfcs_rf_listen_skip(rf_conf_rf(), NFCS_RF_LISTEN_KEEP), 0);

		/*
		 * NFC-A and NFC-B have a sleep state. The radio goes there by itself
		 * only with auto sleep; otherwise the request is the caller's frame.
		 */
		if (t == NFCS_TECH_A || t == NFCS_TECH_B) {
			uint8_t req[5] = {SLP_REQ_B1, SLP_REQ_B2};
			size_t req_bits = 16U;

			if (t == NFCS_TECH_B) {
				const struct nfcs_listen_b *b = rf_conf_default_id(NFCS_TECH_B);

				req[0] = SLPB_REQ_B1;
				memcpy(&req[1], b->nfcid0, sizeof(b->nfcid0));
				req_bits = 40U;
			}
			rf_conf_step(RF_CONF_STEP_SLEEP_REQ, req, req_bits);
			if (nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LISTEN_AUTO_SLEEP)) {
				expect_evt(NFCS_RF_LISTEN_DEACTIVATED);
				zassert_true(evt.to_sleep, "tech %d", t);
				if (rf_conf_peer()->listener != NULL) {
					zassert_equal(rf_conf_peer()->listener(),
						      RF_CONF_LISTENER_SLEEP);
				}
			} else {
				expect_evt(NFCS_RF_LISTEN_DATA);
				zassert_equal(evt.rx_bits, req_bits, "tech %d", t);
				zassert_mem_equal(rx, req, req_bits / 8U);
				if (rf_conf_peer()->listener != NULL) {
					zassert_equal(rf_conf_peer()->listener(),
						      RF_CONF_LISTENER_ACTIVE);
				}
			}
		}
		zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	}
	RF_CONF_NEED(ran);
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_listen_field_loss_deactivates_before_field_off)
{
	bool field_info = nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_FIELD_INFO);
	int t = activated();

	ARG_UNUSED(t);
	rf_conf_step(RF_CONF_STEP_FIELD_OFF, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_DEACTIVATED);
	zassert_false(evt.to_sleep);
	if (field_info) {
		expect_evt(NFCS_RF_LISTEN_FIELD);
		zassert_false(evt.field_present);
	}
	zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);
	/* The identity is still presented: a new field, a new activation. */
	rf_conf_field_on();
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
}

ZTEST(rf_conf, test_listen_no_field_event_without_field_info)
{
	int t = first_startable();

	RF_CONF_NEED(!nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_FIELD_INFO));
	RF_CONF_NEED(t >= 0);
	rf_conf_listening(t);
	rf_conf_step(RF_CONF_STEP_FIELD_ON, NULL, 0U);
	rf_conf_step(RF_CONF_STEP_FIELD_OFF, NULL, 0U);
	rf_conf_step(RF_CONF_STEP_FIELD_ON, NULL, 0U);
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
	rf_conf_step(RF_CONF_STEP_FIELD_OFF, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_DEACTIVATED);
	zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);
}

ZTEST(rf_conf, test_listen_damaged_frame_is_dropped)
{
	if ((rf_conf_target.flags & RF_CONF_DAMAGED_FRAME_ENDS_SELECTION) != 0U) {
		TC_PRINT("skip: on this radio a damaged frame ends the selection\n");
		ztest_test_skip();
	}
	activated();
	rf_conf_step(RF_CONF_STEP_FRAME_DAMAGED, reply, 32U);
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(evt.rx_bits, 24U);
	zassert_mem_equal(rx, cmd, sizeof(cmd));
}

ZTEST(rf_conf, test_listen_frame_too_long_is_dropped)
{
	static const uint8_t big[16] = {0};
	struct nfcs_rf_frame a;

	activated();
	rf_conf_step(RF_CONF_STEP_FRAME, big, 128U);
	evt.rx = rx;
	evt.rx_cap = 8U;
	evt.rx_par = rx_par;
	zassert_equal(nfcs_rf_listen_wait(rf_conf_rf(), &evt, WAIT), -EMSGSIZE);
	a = answer();
	zassert_equal(nfcs_rf_listen_send(rf_conf_rf(), &a), -EBUSY);
	/* The session goes on. */
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(nfcs_rf_listen_send(rf_conf_rf(), &a), 0);
}

ZTEST(rf_conf, test_listen_wait_arguments)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	activated();
	evt = (struct nfcs_rf_listen_evt){.rx = NULL, .rx_cap = sizeof(rx)};
	zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_NO_WAIT), -EINVAL);
	evt = (struct nfcs_rf_listen_evt){.rx = rx, .rx_cap = 0U};
	zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_NO_WAIT), -EINVAL);
	/* rx_par is not read when not listening with caller parity. */
	evt = (struct nfcs_rf_listen_evt){.rx = rx, .rx_cap = sizeof(rx), .rx_par = NULL};
	zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_NO_WAIT), -EAGAIN);
}

/* Listen A with caller parity can start: the feature, auto SDD and the RF tier. */
static bool parity_listener_possible(void)
{
	return startable(NFCS_TECH_A) &&
	       nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_LISTEN_CALLER_PARITY) &&
	       (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) & NFCS_TIER_RF) != 0U;
}

ZTEST(rf_conf, test_listen_caller_parity)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static const uint8_t par[1] = {0x05};
	static const uint8_t reply_par[1] = {0x0A};
	const struct rf_conf_step s = {
		.kind = RF_CONF_STEP_FRAME, .data = cmd, .bits = 24U, .par = par};
	struct nfcs_rf_frame a = {.tx = reply, .tx_bits = 32U};
	struct rf_conf_sent sent;

	RF_CONF_NEED(parity_listener_possible());
	RF_CONF_NEED_PEER(step);
	rf_conf_listen_mode(NFCS_TECH_A);
	zassert_equal(
		nfcs_rf_listen_start_a(rf, rf_conf_default_id(NFCS_TECH_A), NFCS_RF_CALLER_PARITY),
		0);
	rf_conf_field_on();
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);

	/* rx_par is needed now. */
	evt = (struct nfcs_rf_listen_evt){.rx = rx, .rx_cap = sizeof(rx), .rx_par = NULL};
	zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_NO_WAIT), -EINVAL);

	rf_conf_peer()->step(&s);
	memset(rx_par, 0, sizeof(rx_par));
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(evt.rx_bits, 24U);
	zassert_equal(rx_par[0] & 0x07U, par[0]);

	/* Every answer carries caller parity now. */
	a.flags = NFCS_RF_TX_CRC;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a.flags = NFCS_RF_CALLER_PARITY;
	a.tx_par = NULL;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a.tx_par = reply_par;
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
	if (rf_conf_peer()->sent != NULL) {
		zassert_true(rf_conf_peer()->sent(rf_conf_peer()->sent_count() - 1U, &sent));
		zassert_true(sent.listen);
		zassert_equal(sent.tx_par[0] & 0x0FU, reply_par[0]);
	}
}

/* A transmit buffer larger than any caller-parity frame the suite expects a radio to take. */
#define TX_BIG_CP 512U

/*
 * The caller-parity limit in listen: an answer of
 * NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY bytes goes, one byte more is
 * -EMSGSIZE and is not sent.
 */
ZTEST(rf_conf, test_listen_caller_parity_frame_limit)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static uint8_t big[TX_BIG_CP];
	static uint8_t big_par[TX_BIG_CP / 8U];
	static const uint8_t par[1] = {0x05};
	const struct rf_conf_step s = {
		.kind = RF_CONF_STEP_FRAME, .data = cmd, .bits = 24U, .par = par};
	struct nfcs_rf_frame a = {.flags = NFCS_RF_CALLER_PARITY, .tx = big, .tx_par = big_par};
	uint32_t max = nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY, NFCS_TECH_A);
	size_t before;

	RF_CONF_NEED(parity_listener_possible());
	RF_CONF_NEED_PEER(step);
	zassert_true((max > 0U) && (max < sizeof(big)), "limit %u", max);
	rf_conf_listen_mode(NFCS_TECH_A);
	zassert_equal(
		nfcs_rf_listen_start_a(rf, rf_conf_default_id(NFCS_TECH_A), NFCS_RF_CALLER_PARITY),
		0);
	rf_conf_field_on();
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
	rf_conf_peer()->step(&s);
	expect_evt(NFCS_RF_LISTEN_DATA);

	before = sent_count();
	a.tx_bits = 8U * (max + 1U);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EMSGSIZE);
	zassert_equal(sent_count(), before);
	a.tx_bits = 8U * max;
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
}

ZTEST(rf_conf, test_listen_wait_timeout_and_state)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	int t = first_startable();
	int64_t t0;

	RF_CONF_NEED(t >= 0);
	rf_conf_listen_mode(t);
	/* Not listening. */
	zassert_equal(wait_for(K_NO_WAIT), -EBUSY);
	zassert_equal(rf_conf_listen_start(t, NULL, 0U), 0);
	zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);
	t0 = k_uptime_get();
	zassert_equal(wait_for(SHORT_WAIT), -EAGAIN);
	zassert_true(k_uptime_get() - t0 >= 20, "returned before the timeout");
	zassert_equal(nfcs_rf_listen_stop(rf), 0);
	zassert_equal(wait_for(K_NO_WAIT), -EBUSY);
}

static int step_later_fn(void *arg)
{
	ARG_UNUSED(arg);
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	return 0;
}

ZTEST(rf_conf, test_listen_event_during_the_wait)
{
	int t = first_startable();

	RF_CONF_NEED(t >= 0);
	RF_CONF_NEED_PEER(step);
	rf_conf_listening(t);
	rf_conf_field_on();
	rf_conf_later(step_later_fn, NULL, 20U);
	zassert_equal(wait_for(K_FOREVER), 0);
	zassert_equal(evt.type, NFCS_RF_LISTEN_ACTIVATED);
	zassert_equal(rf_conf_join(), 0);
}

ZTEST(rf_conf, test_listen_send_needs_a_waiting_frame)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	struct nfcs_rf_frame a;

	activated();
	a = answer();
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EBUSY);
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EBUSY);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), -EBUSY);
	if (rf_conf_peer()->sent_count != NULL) {
		zassert_equal(rf_conf_peer()->sent_count(), 1U);
	}
}

ZTEST(rf_conf, test_listen_send_too_late)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	struct nfcs_rf_frame a;
	int t;
	uint32_t reply_us;

	t = with_frame();
	reply_us = nfcs_rf_limit(rf, NFCS_RF_LIMIT_REPLY_US, t);
	RF_CONF_NEED_PEER(advance_us);
	a = answer();
	if (reply_us == 0U) {
		/* No reply time: the radio enforces none, however late the answer. */
		rf_conf_peer()->advance_us(UINT32_MAX / 2U);
		zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
		return;
	}
	rf_conf_peer()->advance_us(reply_us + 1U);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -ETIMEDOUT);
	zassert_equal(sent_count(), 0U);
	/* The frame no longer waits; the session goes on. */
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EBUSY);
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	rf_conf_peer()->advance_us(reply_us);
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
}

ZTEST(rf_conf, test_listen_send_options)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static uint8_t big[260];
	static const uint8_t ack[1] = {0x0A};
	struct nfcs_rf_frame a;
	int t = with_frame();
	uint32_t max = nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, t);
	bool rf_tier = (nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, t) & NFCS_TIER_RF) != 0U;
	bool short_sent = false;

	a = answer();
	a.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a.flags = NFCS_RF_TX_CRC | NFCS_RF_NO_RX;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a.flags = NFCS_RF_SDD_FRAME;
	a.tx_bits = 16U;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a = answer();
	a.flags |= RF_CONF_UNKNOWN_FLAG;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	/* Caller parity when not listening with it. */
	a = answer();
	a.flags = NFCS_RF_CALLER_PARITY;
	a.tx_par = ack;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	/* Partial bytes without the short frame option. */
	a = answer();
	a.tx_bits = 12U;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a.tx_bits = 0U;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a.tx = NULL;
	a.tx_bits = 32U;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	/* Too long. */
	a = answer();
	a.tx = big;
	a.tx_bits = 8U * (max + 1U);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EMSGSIZE);
	zassert_equal(sent_count(), 0U);

	if (t == NFCS_TECH_A) {
		/*
		 * A 4-bit ACK as a short frame. Which short frames a radio sends is
		 * judged at the call (rf.h): one it cannot send in listen is -ENOTSUP,
		 * nothing is sent and the frame still waits.
		 */
		int r;

		a = (struct nfcs_rf_frame){.flags = NFCS_RF_SHORT_FRAME, .tx = ack, .tx_bits = 4U};
		r = nfcs_rf_listen_send(rf, &a);
		if (rf_tier) {
			zassert_true((r == 0) || (r == -ENOTSUP), "short frame: %d", r);
			if (r == -ENOTSUP) {
				zassert_equal(sent_count(), 0U);
			}
			short_sent = (r == 0);
		} else {
			zassert_equal(r, -ENOTSUP);
		}
	}
	if (!rf_tier) {
		/* The frame tier only: whole bytes with TX_CRC. */
		a = answer();
		a.flags = 0U;
		zassert_equal(nfcs_rf_listen_send(rf, &a), -ENOTSUP);
	}
	a = answer();
	a.flags = rf_tier ? 0U : NFCS_RF_TX_CRC;
	zassert_equal(nfcs_rf_listen_send(rf, &a), short_sent ? -EBUSY : 0);
}

ZTEST(rf_conf, test_listen_skip)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	int t = with_frame();

	zassert_equal(nfcs_rf_listen_skip(rf, (enum nfcs_rf_listen_next)7), -EINVAL);
	if (t == NFCS_TECH_F || t == NFCS_TECH_V) {
		zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_GO_SLEEP), -EINVAL);
	}
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), 0);
	zassert_equal(sent_count(), 0U);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), -EBUSY);
	if (rf_conf_peer()->listener != NULL) {
		zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_ACTIVE);
	}

	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_GO_IDLE), 0);
	if (rf_conf_peer()->listener != NULL) {
		zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_IDLE);
	}
	/* No DEACTIVATED for a skip. */
	zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);

	if (t == NFCS_TECH_A || t == NFCS_TECH_B) {
		rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
		expect_evt(NFCS_RF_LISTEN_ACTIVATED);
		rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
		expect_evt(NFCS_RF_LISTEN_DATA);
		zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_GO_SLEEP), 0);
		if (rf_conf_peer()->listener != NULL) {
			zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_SLEEP);
		}
		zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);
	}
	zassert_equal(sent_count(), 0U);
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_listen_skip_go_sleep_not_on_f_or_v)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	bool ran = false;

	for (int t = NFCS_TECH_F; t <= NFCS_TECH_V; t++) {
		if (!startable(t)) {
			continue;
		}
		ran = true;
		rf_conf_listening(t);
		rf_conf_field_on();
		rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
		expect_evt(NFCS_RF_LISTEN_ACTIVATED);
		rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
		expect_evt(NFCS_RF_LISTEN_DATA);
		zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_GO_SLEEP), -EINVAL);
		/* The frame still waits. */
		zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_GO_IDLE), 0);
		zassert_equal(nfcs_rf_reset(rf), 0);
	}
	RF_CONF_NEED(ran);
}

ZTEST(rf_conf, test_listen_wait_leaves_a_waiting_frame_unanswered)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static const uint8_t cmd2[2] = {0x60, 0x00};
	struct nfcs_rf_frame a;

	with_frame();
	rf_conf_step(RF_CONF_STEP_FRAME, cmd2, 16U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(evt.rx_bits, 16U);
	zassert_mem_equal(rx, cmd2, sizeof(cmd2));
	if (rf_conf_peer()->listener != NULL) {
		zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_ACTIVE);
	}
	a = answer();
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
	zassert_equal(sent_count(), 1U);

	/* After an event that is not a frame, nothing waits for an answer. */
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	rf_conf_step(RF_CONF_STEP_FIELD_OFF, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_DEACTIVATED);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EBUSY);
	zassert_equal(sent_count(), 1U);
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_listen_stop)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	int t = first_startable();

	RF_CONF_NEED(t >= 0);
	rf_conf_listen_mode(t);
	zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
	zassert_equal(rf_conf_listen_start(t, NULL, 0U), 0);
	zassert_equal(nfcs_rf_listen_stop(rf), 0);
	if (rf_conf_peer()->listener != NULL) {
		zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_OFF);
	}
	zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
	/* The mode stays: start again without set_mode. */
	zassert_equal(rf_conf_listen_start(t, NULL, 0U), 0);

	/* -EIO: stopped all the same. */
	RF_CONF_NEED_PEER(fail_next);
	rf_conf_peer()->fail_next(RF_CONF_OP_LISTEN_STOP, -EIO);
	zassert_equal(nfcs_rf_listen_stop(rf), -EIO);
	zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
	zassert_equal(rf_conf_listen_start(t, NULL, 0U), 0);
}

ZTEST(rf_conf, test_listen_start_eio_does_not_listen)
{
	int t = first_startable();

	RF_CONF_NEED(t >= 0);
	RF_CONF_NEED_PEER(fail_next);
	rf_conf_listen_mode(t);
	rf_conf_peer()->fail_next(RF_CONF_OP_LISTEN_START_A + t, -EIO);
	zassert_equal(rf_conf_listen_start(t, NULL, 0U), -EIO);
	zassert_equal(nfcs_rf_listen_stop(rf_conf_rf()), -EALREADY);
	zassert_equal(rf_conf_listen_start(t, NULL, 0U), 0);
}

/* Listen mode for NFC-A whether or not the radio answers collision resolution; or skip. */
static void listen_mode_a(void)
{
	RF_CONF_NEED(nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) != 0U);
	rf_conf_listen_mode(NFCS_TECH_A);
}

/* What a start with an identity the dispatch layer accepts returns on this radio. */
static int accepted_start(void)
{
	return startable(NFCS_TECH_A) ? 0 : -ENOTSUP;
}

ZTEST(rf_conf, test_listen_start_a_identity_breaking_sdd_is_einval)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	const struct nfcs_listen_a *def = rf_conf_default_id(NFCS_TECH_A);
	struct nfcs_listen_a ids[4] = {*def, *def, *def, *def};

	listen_mode_a();
	/* A bit frame SDD value Table 10 marks RFU: two bits set. */
	ids[0].sens_res[0] = (def->sens_res[0] & ~SENS_RES1_SDD_MASK) | SENS_RES1_SDD_RFU;
	/* The cascade tag as nfcid10 of a single-size NFCID1 (Digital 2.3 6.7.2.5). */
	ids[1].nfcid1[0] = CASCADE_TAG;
	/* The cascade tag as nfcid13 of a double-size NFCID1 (6.7.2.5). */
	ids[2].sens_res[0] = def->sens_res[0] | SENS_RES1_DOUBLE;
	ids[2].nfcid1_len = 7U;
	ids[2].nfcid1[3] = CASCADE_TAG;
	/* The cascade bit in SEL_RES (Table 20). */
	ids[3].sel_res |= SEL_RES_CASCADE;
	for (size_t i = 0; i < ARRAY_SIZE(ids); i++) {
		/* Refused before what the radio advertises is looked at. */
		zassert_equal(nfcs_rf_listen_start_a(rf, &ids[i], 0U), -EINVAL, "identity %u", i);
		zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY, "identity %u", i);
	}
}

ZTEST(rf_conf, test_listen_start_a_identity_outside_the_profile_is_accepted)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	const struct nfcs_listen_a *def = rf_conf_default_id(NFCS_TECH_A);
	struct nfcs_listen_a ids[2] = {*def, *def};

	listen_mode_a();
	/* nfcid10 08h, a random identifier, presented as given. */
	ids[0].nfcid1[0] = NFCID10_RANDOM;
	/* nfcid10 88h is allowed in a double-size NFCID1: only nfcid13 may not be 88h. */
	ids[1].sens_res[0] = def->sens_res[0] | SENS_RES1_DOUBLE;
	ids[1].nfcid1_len = 7U;
	ids[1].nfcid1[0] = CASCADE_TAG;
	for (size_t i = 0; i < ARRAY_SIZE(ids); i++) {
		int want = accepted_start();

		if (i == 1U && nfcs_rf_limit(rf, NFCS_RF_LIMIT_NFCID1_MAX, NFCS_TECH_A) < 7U) {
			want = -ENOTSUP;
		}
		zassert_equal(nfcs_rf_listen_start_a(rf, &ids[i], 0U), want, "identity %u", i);
		(void)nfcs_rf_listen_stop(rf);
	}
}

ZTEST(rf_conf, test_listen_start_a_bit_frame_sdd_none_is_accepted)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	struct nfcs_listen_a id = *(const struct nfcs_listen_a *)rf_conf_default_id(NFCS_TECH_A);

	listen_mode_a();
	/* 00000b is a value of Digital 2.3 Table 10, not RFU. */
	id.sens_res[0] = (id.sens_res[0] & ~SENS_RES1_SDD_MASK) | SENS_RES1_SDD_NONE;
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), accepted_start());
}

/* Answer the waiting frame with whole bytes, TX_CRC and @p then. */
static int send_then(uint32_t then)
{
	struct nfcs_rf_frame a = answer();

	a.flags |= then;
	return nfcs_rf_listen_send(rf_conf_rf(), &a);
}

static void listener_is(enum rf_conf_listener want)
{
	if (rf_conf_peer()->listener != NULL) {
		zassert_equal(rf_conf_peer()->listener(), want);
	}
}

ZTEST(rf_conf, test_listen_send_then_sleep_and_then_idle)
{
	RF_CONF_NEED(startable(NFCS_TECH_A));
	rf_conf_listening(NFCS_TECH_A);
	rf_conf_field_on();
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);

	/* Not both. */
	zassert_equal(send_then(NFCS_RF_THEN_SLEEP | NFCS_RF_THEN_IDLE), -EINVAL);
	zassert_equal(sent_count(), 0U);

	/* Sent, then asleep (Activity 2.3 6.10.1.2): no event for it, nothing waits. */
	zassert_equal(send_then(NFCS_RF_THEN_SLEEP), 0);
	zassert_equal(sent_count(), 1U);
	listener_is(RF_CONF_LISTENER_SLEEP);
	zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);
	zassert_equal(send_then(0U), -EBUSY);

	/* Woken and activated again; then idle. */
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(send_then(NFCS_RF_THEN_IDLE), 0);
	listener_is(RF_CONF_LISTENER_IDLE);
	zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);

	/* Too late: nothing sent and the listener does not move. */
	if (nfcs_rf_limit(rf_conf_rf(), NFCS_RF_LIMIT_REPLY_US, NFCS_TECH_A) != 0U &&
	    rf_conf_peer()->advance_us != NULL) {
		rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
		expect_evt(NFCS_RF_LISTEN_ACTIVATED);
		rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
		expect_evt(NFCS_RF_LISTEN_DATA);
		rf_conf_peer()->advance_us(
			nfcs_rf_limit(rf_conf_rf(), NFCS_RF_LIMIT_REPLY_US, NFCS_TECH_A) + 1U);
		zassert_equal(send_then(NFCS_RF_THEN_SLEEP), -ETIMEDOUT);
		zassert_equal(sent_count(), 2U);
		listener_is(RF_CONF_LISTENER_ACTIVE);
	}
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_listen_send_then_sleep_not_on_f_or_v)
{
	bool ran = false;

	for (int t = NFCS_TECH_F; t <= NFCS_TECH_V; t++) {
		if (!startable(t)) {
			continue;
		}
		ran = true;
		rf_conf_listening(t);
		rf_conf_field_on();
		rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
		expect_evt(NFCS_RF_LISTEN_ACTIVATED);
		rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
		expect_evt(NFCS_RF_LISTEN_DATA);
		zassert_equal(send_then(NFCS_RF_THEN_SLEEP), -EINVAL, "tech %d", t);
		zassert_equal(send_then(NFCS_RF_THEN_IDLE), 0, "tech %d", t);
		zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	}
	RF_CONF_NEED(ran);
}

ZTEST(rf_conf, test_listen_caller_parity_needs_the_rf_tier_and_106)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	const struct nfcs_listen_a *id = rf_conf_default_id(NFCS_TECH_A);
	uint32_t mask = nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, NFCS_TECH_A);
	bool ran = false;

	RF_CONF_NEED(startable(NFCS_TECH_A));
	RF_CONF_NEED(nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_CALLER_PARITY));
	rf_conf_listen_mode(NFCS_TECH_A);
	if (!parity_listener_possible()) {
		/* The feature without the RF tier for listen A. */
		zassert_equal(nfcs_rf_listen_start_a(rf, id, NFCS_RF_CALLER_PARITY), -ENOTSUP);
		zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
		ran = true;
	} else if ((mask & BIT(NFCS_BITRATE_212)) != 0U) {
		/* Not at another rate than 106 kbit/s. */
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A,
					       NFCS_BITRATE_212, NFCS_BITRATE_212),
			      0);
		zassert_equal(nfcs_rf_listen_start_a(rf, id, NFCS_RF_CALLER_PARITY), -ENOTSUP);
		zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
		/* Listening with it at 106: a rate-only change away from 106 is refused. */
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A,
					       NFCS_BITRATE_106, NFCS_BITRATE_106),
			      0);
		zassert_equal(nfcs_rf_listen_start_a(rf, id, NFCS_RF_CALLER_PARITY), 0);
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A,
					       NFCS_BITRATE_212, NFCS_BITRATE_212),
			      -ENOTSUP);
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A,
					       NFCS_BITRATE_106, NFCS_BITRATE_212),
			      -ENOTSUP);
		/* Nothing changed: still listening with caller parity. */
		listener_is(RF_CONF_LISTENER_IDLE);
		zassert_equal(nfcs_rf_listen_start_a(rf, id, 0U), -EALREADY);
		evt = (struct nfcs_rf_listen_evt){.rx = rx, .rx_cap = sizeof(rx), .rx_par = NULL};
		zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_NO_WAIT), -EINVAL);
		/* Without caller parity a rate-only change keeps the listener. */
		zassert_equal(nfcs_rf_listen_stop(rf), 0);
		zassert_equal(nfcs_rf_listen_start_a(rf, id, 0U), 0);
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A,
					       NFCS_BITRATE_212, NFCS_BITRATE_212),
			      0);
		zassert_equal(nfcs_rf_listen_start_a(rf, id, 0U), -EALREADY);
		ran = true;
	} else {
		/* One listen rate only: nothing to refuse. */
	}
	RF_CONF_NEED(ran);
}

ZTEST(rf_conf, test_listen_caller_parity_short_frame_answer)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static const uint8_t par[1] = {0x05};
	static const uint8_t ack[1] = {0x0A};
	const struct rf_conf_step s = {
		.kind = RF_CONF_STEP_FRAME, .data = cmd, .bits = 24U, .par = par};
	struct nfcs_rf_frame a = {.tx = ack, .tx_bits = 4U, .tx_par = ack};
	struct rf_conf_sent sent;

	RF_CONF_NEED(parity_listener_possible());
	RF_CONF_NEED_PEER(step);
	rf_conf_listen_mode(NFCS_TECH_A);
	zassert_equal(
		nfcs_rf_listen_start_a(rf, rf_conf_default_id(NFCS_TECH_A), NFCS_RF_CALLER_PARITY),
		0);
	rf_conf_field_on();
	rf_conf_step(RF_CONF_STEP_ACTIVATE, NULL, 0U);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
	rf_conf_peer()->step(&s);
	expect_evt(NFCS_RF_LISTEN_DATA);

	/* A 4-bit answer is not a caller-parity frame: it has no parity bit. */
	a.flags = NFCS_RF_CALLER_PARITY;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	a.flags = NFCS_RF_SHORT_FRAME | NFCS_RF_CALLER_PARITY;
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EINVAL);
	zassert_equal(sent_count(), 0U);
	/* As a short frame, tx_par not read. */
	a.flags = NFCS_RF_SHORT_FRAME;
	a.tx_par = NULL;
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
	if (rf_conf_peer()->sent != NULL) {
		zassert_true(rf_conf_peer()->sent(rf_conf_peer()->sent_count() - 1U, &sent));
		zassert_true(sent.listen);
		zassert_equal(sent.tx_bits, 4U);
		zassert_equal(sent.tx[0] & 0x0FU, ack[0]);
	}
}

ZTEST(rf_conf, test_listen_provider_errors_keep_the_frame)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	struct nfcs_rf_frame a;

	with_frame();
	RF_CONF_NEED_PEER(fail_next);
	RF_CONF_NEED((rf_conf_target.flags & RF_CONF_FAIL_EXACT) != 0U);
	a = answer();

	/* listen_send -EIO: the frame still waits. */
	rf_conf_peer()->fail_next(RF_CONF_OP_LISTEN_SEND, -EIO);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EIO);
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);

	/* listen_skip -EIO: likewise. */
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	rf_conf_peer()->fail_next(RF_CONF_OP_LISTEN_SKIP, -EIO);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), -EIO);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), 0);

	/* listen_wait whose leaving of the waiting frame fails: its error, the frame kept. */
	rf_conf_step(RF_CONF_STEP_FRAME, cmd, 24U);
	expect_evt(NFCS_RF_LISTEN_DATA);
	rf_conf_peer()->fail_next(RF_CONF_OP_LISTEN_SKIP, -EIO);
	zassert_equal(wait_for(K_NO_WAIT), -EIO);
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);

	/* listen_wait -EIO: still listening. */
	rf_conf_peer()->fail_next(RF_CONF_OP_LISTEN_WAIT, -EIO);
	zassert_equal(wait_for(K_NO_WAIT), -EIO);
	zassert_equal(wait_for(K_NO_WAIT), -EAGAIN);
}
