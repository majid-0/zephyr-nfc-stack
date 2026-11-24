/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 sections 6.6 and 6.7 (ACTIVE_A, SLEEP_A);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.2 (SENS_REQ, Table 8) and 6.9
 * (SLP_REQ, Table 21), Req 6.8.2.3 and the NOTE of Req 12.6.1.2; NFC Forum Type 2 Tag Operation 1.1
 * (2011-05-31) Appendix D
 */

/* The listen engine with a Type 2 profile: start, events, listen states, radio errors. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static uint8_t mem[64];
NFCS_CE_T2T_DEFINE(listen_tag, &ce_id_t2t, mem, sizeof(mem), false);

/* SEL_RES 20h announces ISO-DEP: not a Type 2 tag (Digital 2.3 Req 6.8.2.3). */
static const struct nfcs_listen_a id_isodep = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x01, 0x02, 0x03, 0x04},
};
NFCS_CE_T2T_DEFINE(tag_bad_sel, &id_isodep, mem, sizeof(mem), false);

static const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};

static const uint8_t read4[2] = {0x30, 0x04};
static const uint8_t slp_req[2] = {0x50, 0x00};
static const uint8_t unknown[2] = {0x60, 0x00};
static const uint8_t read_far[2] = {0x30, 0x40};
/* SENS_REQ 26h, a 7-bit short frame (Digital 2.3 section 6.6.2, Table 8). */
static const uint8_t reqa[1] = {0x26};

static void start(void)
{
	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
}

static void before(void *f)
{
	ce_before(f);
	for (size_t i = 0; i < sizeof(mem); i++) {
		mem[i] = (uint8_t)(0x80U + i);
	}
	mem[10] = 0U;
	mem[11] = 0U;
}

ZTEST(ce_listen, test_start_checks_its_arguments)
{
	const struct nfcs_discovery_cfg both = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
						.listen = &listen_tag};
	const struct nfcs_discovery_cfg none = {0};
	const struct nfcs_discovery_cfg bad_sel = {.listen = &tag_bad_sel};
	const struct nfcs_discovery_cfg bad_mask = {.poll_techs = BIT(NFCS_TECH_COUNT)};

	zassert_equal(nfcs_start(NULL, &cfg), -EINVAL);
	zassert_equal(nfcs_start(&ce_stack, NULL), -EINVAL);
	zassert_equal(nfcs_start(&ce_stack, &none), -EINVAL);
	zassert_equal(nfcs_start(&ce_stack, &bad_mask), -EINVAL);
	zassert_equal(nfcs_stop(NULL), -EINVAL);
	zassert_equal(nfcs_start(&ce_stack, &both), -ENOTSUP);
	zassert_equal(nfcs_start(&ce_stack, &bad_sel), -EINVAL);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
	start();
	zassert_equal(nfcs_start(&ce_stack, &cfg), -EALREADY);
}

ZTEST(ce_listen, test_start_claims_and_presents_the_identity)
{
	start();
	zassert_true(ce_fake.claimed);
	zassert_equal(ce_fake.calls[FAKE_RF_OP_SET_MODE], 1U);
	zassert_equal(ce_fake.role, NFCS_RF_ROLE_LISTEN);
	zassert_equal(ce_fake.tech, NFCS_TECH_A);
	zassert_equal(ce_fake.tx_rate, NFCS_BITRATE_106);
	zassert_mem_equal(&ce_fake.id_a, &ce_id_t2t, sizeof(ce_id_t2t));
	zassert_equal(nfcs_stop(&ce_stack), 0);
	zassert_false(ce_fake.claimed, "stop did not release the radio");
}

ZTEST(ce_listen, test_emulation_needs_a_radio_that_can)
{
	const struct nfcs_discovery_cfg c = {.listen = &listen_tag};

	/* A backend stack does not emulate. */
	zassert_equal(nfcs_start(&ce_both_stack, &c), -ENOTSUP);
	/* A Type 2 tag needs the RF tier for its 4-bit ACK. */
	zassert_equal(nfcs_start(&ce_frame_stack, &c), -ENOTSUP);
	/* The radio must answer collision resolution itself. */
	zassert_equal(nfcs_start(&ce_nosdd_stack, &c), -ENOTSUP);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

ZTEST(ce_listen, test_a_failed_start_releases_the_radio)
{
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_START_A, -EIO);
	zassert_equal(nfcs_start(&ce_stack, &cfg), -EIO);
	zassert_false(ce_fake.claimed);
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_SET_MODE, -EIO);
	zassert_equal(nfcs_start(&ce_stack, &cfg), -EIO);
	zassert_false(ce_fake.claimed);
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_CLAIM, -ENODEV);
	zassert_equal(nfcs_start(&ce_stack, &cfg), -ENODEV);
	zassert_equal(nfcs_stop(&ce_stack), -EALREADY);
	start();
}

ZTEST(ce_listen, test_a_radio_another_thread_holds_is_busy)
{
	const struct nfcs_rf *rf = ce_stack.rf;

	zassert_equal(nfcs_rf_claim(rf), 0);
	zassert_equal(nfcs_start(&ce_stack, &cfg), -EBUSY);
	zassert_equal(nfcs_rf_release(rf), 0);
	start();
}

ZTEST(ce_listen, test_field_and_activation_are_events)
{
	struct nfcs_event evt;

	start();
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EAGAIN);
	ce_step(FAKE_RF_STEP_FIELD_ON, NULL, 0U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), 0);
	zassert_equal(evt.type, NFCS_EVT_FIELD);
	zassert_true(evt.field_present);
	ce_activate(&ce_stack);
	ce_step(FAKE_RF_STEP_FIELD_OFF, NULL, 0U);
	ce_expect_event(&ce_stack, NFCS_EVT_CE_DEACTIVATED);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), 0);
	zassert_equal(evt.type, NFCS_EVT_FIELD);
	zassert_false(evt.field_present);
}

ZTEST(ce_listen, test_a_read_is_answered_inside_process)
{
	const struct fake_rf_sent *s;
	bool left;

	start();
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, read4, 16U, &left);
	zassert_not_null(s);
	zassert_false(left);
	zassert_true(s->listen);
	zassert_equal(s->flags, NFCS_RF_TX_CRC);
	zassert_equal(s->tx_bits, 128U);
	zassert_mem_equal(s->tx, &mem[16], 16);
}

ZTEST(ce_listen, test_slp_req_puts_the_card_to_sleep_unanswered)
{
	const struct fake_rf_sent *s;
	bool left;

	start();
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, slp_req, 16U, &left);
	zassert_is_null(s, "SLP_REQ has no answer (Digital 2.3 Req 6.9.2.2)");
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP);
}

ZTEST(ce_listen, test_other_goes_to_idle_or_back_to_sleep)
{
	const struct fake_rf_sent *s;
	bool left;

	start();
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, unknown, 16U, &left);
	zassert_is_null(s);
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE, "ACTIVE_A: OTHER to IDLE");

	/* Woken from sleep: ACTIVE_A*, OTHER back to SLEEP_A (Activity 6.6.1.5). */
	ce_activate(&ce_stack);
	(void)ce_frame(&ce_stack, slp_req, 16U, &left);
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, unknown, 16U, &left);
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP, "ACTIVE_A*: OTHER to SLEEP_A");

	/* A frame of fewer than 8 bits is OTHER too. */
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, reqa, 7U, &left);
	zassert_is_null(s);
	zassert_true(left);
}

ZTEST(ce_listen, test_the_field_going_ends_the_sleep_state)
{
	bool left;
	struct nfcs_event evt;

	start();
	ce_activate(&ce_stack);
	(void)ce_frame(&ce_stack, slp_req, 16U, &left);
	ce_step(FAKE_RF_STEP_FIELD_OFF, NULL, 0U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), 0);
	zassert_equal(evt.type, NFCS_EVT_FIELD);
	ce_activate(&ce_stack);
	(void)ce_frame(&ce_stack, unknown, 16U, &left);
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE, "not woken from sleep");
}

ZTEST(ce_listen, test_a_nack_is_sent_then_the_card_leaves)
{
	const struct fake_rf_sent *s;
	bool left;

	start();
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, read_far, 16U, &left);
	zassert_not_null(s);
	zassert_true(left);
	zassert_equal(s->flags, NFCS_RF_SHORT_FRAME | NFCS_RF_THEN_IDLE);
	zassert_equal(s->tx_bits, 4U);

	ce_activate(&ce_stack);
	(void)ce_frame(&ce_stack, slp_req, 16U, &left);
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, read_far, 16U, &left);
	zassert_not_null(s);
	zassert_equal(s->flags, NFCS_RF_SHORT_FRAME | NFCS_RF_THEN_SLEEP);
}

ZTEST(ce_listen, test_a_deactivation_the_radio_reports_is_an_event)
{
	start();
	ce_activate(&ce_stack);
	/* Delivered as a frame or handled by the radio, the card goes to sleep either way. */
	ce_step(FAKE_RF_STEP_SLEEP_REQ, slp_req, 16U);
	ce_expect_event(&ce_stack, NFCS_EVT_CE_DEACTIVATED);
}

ZTEST(ce_listen, test_a_damaged_frame_is_dropped_by_the_radio)
{
	const struct fake_rf_sent *s;
	struct nfcs_event evt;
	bool left;

	start();
	ce_activate(&ce_stack);
	ce_step(FAKE_RF_STEP_FRAME_DAMAGED, read4, 16U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EAGAIN);
	zassert_equal(ce_fake.sent_total, 0U);
	s = ce_frame(&ce_stack, read4, 16U, &left);
	zassert_not_null(s, "the card is still activated");
}

ZTEST(ce_listen, test_a_frame_longer_than_the_buffer_is_dropped)
{
	uint8_t big[CONFIG_NFC_STACK_CE_FRAME_MAX + 4];
	const struct fake_rf_sent *s;
	bool left;

	memset(big, 0x30, sizeof(big));
	start();
	ce_activate(&ce_stack);
	s = ce_frame(&ce_stack, big, sizeof(big) * 8U, &left);
	zassert_is_null(s);
	zassert_false(left);
	s = ce_frame(&ce_stack, read4, 16U, &left);
	zassert_not_null(s);
}

/*
 * A radio error is returned; after -EIO only nfcs_stop() is legal, then
 * nfcs_start() works (stack.h, "After -EIO").
 */
static void expect_only_stop(void)
{
	struct nfcs_event evt;

	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EBUSY, "refused after -EIO");
	zassert_equal(nfcs_start(&ce_stack, &cfg), -EALREADY);
	zassert_equal(nfcs_stop(&ce_stack), 0);
	start();
}

ZTEST(ce_listen, test_radio_errors_are_returned)
{
	struct nfcs_event evt;
	bool left;

	start();
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_WAIT, -EIO);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EIO);
	expect_only_stop();
	ce_activate(&ce_stack);
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SKIP, -EIO);
	ce_step(FAKE_RF_STEP_FRAME, unknown, 16U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EIO);
	zassert_equal(ce_fake.calls[FAKE_RF_OP_LISTEN_SKIP], 1U, "the engine's skip failed");
	expect_only_stop();
	ce_activate(&ce_stack);
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SEND, -EIO);
	ce_step(FAKE_RF_STEP_FRAME, read4, 16U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EIO);
	expect_only_stop();
	ce_activate(&ce_stack);
	zassert_not_null(ce_frame(&ce_stack, read4, 16U, &left));
}

ZTEST(ce_listen, test_process_waits_for_its_timeout)
{
	struct nfcs_event evt;
	int64_t t0;

	start();
	t0 = k_uptime_get();
	zassert_equal(nfcs_process(&ce_stack, &evt, K_MSEC(50)), -EAGAIN);
	zassert_true(k_uptime_get() - t0 >= 50);
	zassert_equal(nfcs_process(NULL, &evt, K_NO_WAIT), -EINVAL);
	zassert_equal(nfcs_process(&ce_stack, NULL, K_NO_WAIT), -EINVAL);
}

ZTEST_SUITE(ce_listen, NULL, NULL, before, ce_after, NULL);
