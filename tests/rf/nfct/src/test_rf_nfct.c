/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.6.3 (SENS_RES), 6.8.2 (SEL_RES);
 *          NFC Forum Type 2 Tag Operation 1.1, section 5.1 (READ)
 */

/*
 * The NFCT radio's own cases beside the conformance suite: what the
 * dispatch records after a provider error and what the chip layer then
 * lets the caller do. The test thread plays the reader through the model.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rf.h>

#include "nfct_model.h"
#include "pm_fault.h"

#define T_WAIT K_MSEC(100)

static const struct nfcs_rf *const rf = NFCS_RF_DT_GET(DT_NODELABEL(nfct));

/* Single size NFCID1 (Digital 2.3 section 6.6.3), SEL_RES with ISO-DEP (section 6.8.2). */
static const struct nfcs_listen_a id = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4,
	.nfcid1 = {0x01, 0x02, 0x03, 0x04},
};

/* READ 30h of Type 2 (Type 2 Tag Operation 1.1 section 5.1). */
static const uint8_t read4[2] = {0x30, 0x04};
static const uint8_t answer[4] = {0xDE, 0xAD, 0xBE, 0xEF};

static uint8_t rx[64];
static struct nfcs_rf_listen_evt evt;

static int wait_evt(k_timeout_t timeout)
{
	memset(&evt, 0, sizeof(evt));
	evt.rx = rx;
	evt.rx_cap = sizeof(rx);
	return nfcs_rf_listen_wait(rf, &evt, timeout);
}

static void expect_evt(enum nfcs_rf_listen_evt_type type)
{
	int ret = wait_evt(T_WAIT);

	zassert_equal(ret, 0, "listen_wait: %d", ret);
	zassert_equal(evt.type, type, "event %d, wanted %d", evt.type, type);
}

static void reader_frame(void)
{
	uint8_t resp[8];
	size_t resp_bits;

	zassert_equal(
		nfct_model_reader_send(read4, 16U, NFCT_MODEL_CRC, resp, sizeof(resp), &resp_bits),
		0);
	expect_evt(NFCS_RF_LISTEN_DATA);
	zassert_equal(evt.rx_bits, 16U);
	zassert_mem_equal(rx, read4, sizeof(read4));
}

/* Claimed, listening, selected by the reader, and one frame waiting for an answer. */
static void with_frame(void)
{
	uint8_t sel_res;

	zassert_equal(nfcs_rf_claim(rf), 0);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      0);
	zassert_equal(nfcs_rf_listen_start_a(rf, &id, 0U), 0);
	nfct_model_field(true);
	expect_evt(NFCS_RF_LISTEN_FIELD);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	expect_evt(NFCS_RF_LISTEN_ACTIVATED);
	reader_frame();
}

static struct nfcs_rf_frame answer_frame(void)
{
	return (struct nfcs_rf_frame){
		.flags = NFCS_RF_TX_CRC,
		.tx = answer,
		.tx_bits = 8U * sizeof(answer),
	};
}

ZTEST(rf_nfct, test_listen_send_eio_keeps_the_frame)
{
	struct nfcs_rf_frame a = answer_frame();

	with_frame();
	/* The peripheral never takes STARTTX: -EIO, and the frame still waits. */
	nfct_model_fault(NFCT_MODEL_FAULT_NO_STARTED);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EIO);
	/* The next wait leaves the frame unanswered and goes on listening. */
	zassert_equal(wait_evt(K_NO_WAIT), -EAGAIN);
	reader_frame();
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
	zassert_equal(nfct_model_sent_count(), 1U);
}

static void send_abort_later(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	nfcs_rf_abort(rf);
}

K_TIMER_DEFINE(send_abort_timer, send_abort_later, NULL);

ZTEST(rf_nfct, test_listen_send_cancelled_keeps_the_frame)
{
	struct nfcs_rf_frame a = answer_frame();

	with_frame();
	/* The answer never ends; an abort comes during it. */
	nfct_model_fault(NFCT_MODEL_FAULT_NO_TXEND);
	k_timer_start(&send_abort_timer, K_MSEC(5), K_NO_WAIT);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -ECANCELED);
	/* set_mode of the same mode clears the abort and keeps the record: the frame waits. */
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      0);
	zassert_equal(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), 0);
	reader_frame();
	zassert_equal(nfcs_rf_listen_send(rf, &a), 0);
}

/*
 * A release whose put fails returns -EIO and keeps the record of the reference, as Zephyr keeps
 * the count: the next claim takes none, the next release suspends the peripheral. (The NFCT's
 * own suspend refuses only while it is open, which the release has ended, so the failure is made
 * in the PM action.)
 */
ZTEST(rf_nfct, test_failed_put_keeps_the_record)
{
#if defined(CONFIG_PM_DEVICE_RUNTIME)
	const struct device *dev = DEVICE_DT_GET(DT_NODELABEL(nfct));
	enum pm_device_state state;
	int ret;

	zassert_ok(nfcs_rf_claim(rf));
	pm_fault_arm(dev);
	ret = nfcs_rf_release(rf);
	pm_fault_clear();
	zassert_equal(ret, -EIO);
	zassert_equal(pm_device_runtime_usage(dev), 1);

	zassert_ok(nfcs_rf_claim(rf));
	zassert_equal(pm_device_runtime_usage(dev), 1, "a second reference was taken");
	zassert_ok(nfcs_rf_release(rf));
	zassert_equal(pm_device_runtime_usage(dev), 0);
	zassert_ok(pm_device_state_get(dev, &state));
	zassert_equal(state, PM_DEVICE_STATE_SUSPENDED);
#else
	ztest_test_skip();
#endif
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfcs_rf_release(rf);
	nfct_model_reset();
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_equal(nfct_model_violations(), 0U, "model: %s", nfct_model_violation_reason());
	(void)nfcs_rf_release(rf);
	nfct_model_reset();
}

ZTEST_SUITE(rf_nfct, NULL, NULL, before, after, NULL);
