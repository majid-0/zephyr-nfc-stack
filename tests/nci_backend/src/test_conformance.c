/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 5.1, 5.2, Tables 3,
 *          4 and Appendix B.1; NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) section
 *          5.4.2, Table 10; NFC Forum Digital Protocol 1.0 (2010-11-17) Table 55 (ACK);
 *          subsys/nfc_stack/backend/backend.h, include/nfc_stack/stack.h and xfer.h (the
 *          contract under test)
 */

/*
 * Backend conformance (conformance.h): what backend.h, stack.h and xfer.h
 * ask of any NFC-A poller's backend, op by op, through the api pointer only.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#include "conformance.h"

/* READ 30h BNo, WRITE A2h BNo and 4 bytes. T2TOP Tables 3, 4. */
#define DOC_READ     0x30U
#define DOC_WRITE    0xA2U
/* A READ answer: 16 bytes. T2TOP section 5.1. */
#define DOC_READ_LEN 16U
/* ACK: Ah in 4 bits. Digital 1.0 Table 55. */
#define DOC_ACK      0x0AU
#define DOC_ACK_BITS 4U

/* NDEF Tag Application Select, T4TOP Table 10; its answer ends 90h 00h. */
static const uint8_t select_app[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
				     0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

#define XFER_TIMEOUT K_MSEC(100)

static const struct nfcs_backend_api *api(void)
{
	return conf->be->api;
}

static void start(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_ok(api()->discovery_start(conf->be, &cfg));
}

/* wait_event() until ACTIVATED, selecting @p index after DISCOVERED. */
static struct nfcs_target find_index(uint8_t index)
{
	struct nfcs_backend_event evt = {0};
	k_timepoint_t end = sys_timepoint_calc(conf->find_timeout);
	int ret;

	for (;;) {
		ret = api()->wait_event(conf->be, &evt, sys_timepoint_timeout(end));
		zassert_ok(ret, "%s: wait_event %d", conf->name, ret);
		if (evt.type == NFCS_BE_EVT_DISCOVERED) {
			zassert_true(evt.count > index, "%u candidates", evt.count);
			zassert_ok(api()->select(conf->be, index));
			continue;
		}
		zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
		return evt.target;
	}
}

static struct nfcs_target find(void)
{
	return find_index(0U);
}

static void expect_quiet(void)
{
	struct nfcs_backend_event evt = {0};

	zassert_equal(api()->wait_event(conf->be, &evt, conf->quiet_timeout), -EAGAIN,
		      "event %d reported", evt.type);
}

static int xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t cap, size_t *rx_len,
		uint8_t *bits)
{
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = cap,
		.timeout = XFER_TIMEOUT,
	};
	int ret = api()->exchange(conf->be, &x);

	if (ret == 0) {
		*rx_len = x.rx_len;
		*bits = x.rx_last_bits;
	}

	return ret;
}

static int t2t_read(uint8_t bno, uint8_t *rx)
{
	const uint8_t cmd[] = {DOC_READ, bno};
	size_t n = 0U;
	uint8_t bits = 0xFFU;
	int ret = xchg(cmd, sizeof(cmd), rx, DOC_READ_LEN, &n, &bits);

	if (ret == 0) {
		zassert_equal(n, DOC_READ_LEN);
		zassert_equal(bits, 0U);
	}

	return ret;
}

static int t2t_write(uint8_t bno, const uint8_t data[4])
{
	const uint8_t cmd[] = {DOC_WRITE, bno, data[0], data[1], data[2], data[3]};
	uint8_t rx[4];
	size_t n = 0U;
	uint8_t bits = 0U;
	int ret = xchg(cmd, sizeof(cmd), rx, sizeof(rx), &n, &bits);

	if (ret == 0) {
		zassert_equal(n, 1U);
		zassert_equal(bits, DOC_ACK_BITS);
		zassert_equal(rx[0] & 0x0FU, DOC_ACK);
	}

	return ret;
}

static void expect_select_app(void)
{
	uint8_t rx[64];
	size_t n = 0U;
	uint8_t bits = 0U;

	zassert_ok(xchg(select_app, sizeof(select_app), rx, sizeof(rx), &n, &bits));
	zassert_true(n >= 2U);
	zassert_equal(rx[n - 2U], 0x90U);
	zassert_equal(rx[n - 1U], 0x00U);
}

/* backend.h, get_caps(): what it can do, NFC-A poll at least. */
ZTEST(conformance, test_caps)
{
	struct nfcs_backend_caps caps = {0};

	zassert_ok(api()->get_caps(conf->be, &caps));
	zassert_true((caps.poll_techs & NFCS_TECH_BIT(NFCS_TECH_A)) != 0U);
	zassert_true(caps.max_targets >= 1U);
	zassert_true(caps.max_xfer >= conf->isodep_max_xfer);
}

/* stack.h nfcs_start(): arguments, a technology it cannot poll, a second start. */
ZTEST(conformance, test_start_refusals)
{
	const struct nfcs_discovery_cfg b = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_B)};
	struct nfcs_backend_event evt;

	zassert_equal(api()->discovery_start(conf->be, NULL), -EINVAL);
	zassert_equal(api()->discovery_start(conf->be, &b), -ENOTSUP);
	zassert_equal(api()->wait_event(conf->be, &evt, K_NO_WAIT), -EBUSY);
	start();
	{
		const struct nfcs_discovery_cfg a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

		zassert_equal(api()->discovery_start(conf->be, &a), -EBUSY);
	}
	zassert_ok(api()->stop(conf->be));
	/* backend.h, stop(): safe when stopped already. */
	zassert_ok(api()->stop(conf->be));
	start();
}

/* backend.h, wait_event(): -EAGAIN when nothing answers. */
ZTEST(conformance, test_empty_field)
{
	start();
	expect_quiet();
	expect_quiet();
}

/* stack.h struct nfcs_target; xfer.h: a READ answer of 16 whole bytes, from the tag's memory. */
ZTEST(conformance, test_t2t_found_and_read)
{
	uint8_t rx[DOC_READ_LEN];
	struct nfcs_target t;

	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id7, sizeof(conf_id7)));
	start();
	t = find();
	zassert_equal(t.tech, NFCS_TECH_A);
	zassert_equal(t.protocol, NFCS_PROTO_T2T);
	zassert_equal(t.id_len, sizeof(conf_id7));
	zassert_mem_equal(t.id, conf_id7, sizeof(conf_id7));
	zassert_true(t.max_xfer >= 6U, "max_xfer %u", t.max_xfer);
	for (uint8_t b = 0U; b < 16U; b += 4U) {
		zassert_ok(t2t_read(b, rx));
		zassert_mem_equal(rx, &conf_t2t[0].mem[b * 4U], DOC_READ_LEN);
	}
}

/* t2t.h and xfer.h: an ACK is rx_len 1 with 4 bits; a NACK is -EPROTO. */
ZTEST(conformance, test_t2t_write_ack_and_nack)
{
	static const uint8_t d[4] = {0xDE, 0xAD, 0xBE, 0xEF};
	uint8_t rx[DOC_READ_LEN];

	t2t_tag_refuse(&conf_t2t[0], 6U);
	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id4, sizeof(conf_id4)));
	start();
	(void)find();
	zassert_ok(t2t_write(5U, d));
	zassert_mem_equal(&conf_t2t[0].mem[5U * 4U], d, 4U);
	zassert_ok(t2t_read(5U, rx));
	zassert_mem_equal(rx, d, 4U);
	zassert_equal(t2t_write(6U, d), -EPROTO);
}

/* xfer.h: silence is -ETIMEDOUT, a damaged answer -EBADMSG. */
ZTEST(conformance, test_t2t_silent_and_damaged)
{
	uint8_t rx[DOC_READ_LEN];

	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id4, sizeof(conf_id4)));
	start();
	(void)find();
	conf->fault(0, CONF_FAULT_SILENT);
	zassert_equal(t2t_read(0U, rx), -ETIMEDOUT);
	if (!conf->t2t_retries) {
		/* The tag stayed active: the model only dropped the answer. */
		conf->fault(0, CONF_FAULT_CORRUPT);
		zassert_equal(t2t_read(0U, rx), -EBADMSG);
	}
	zassert_ok(t2t_read(0U, rx));
}

/* stack.h: an ISO-DEP target; xfer.h: one whole command message and its response. */
ZTEST(conformance, test_isodep_found_and_apdu)
{
	struct nfcs_target t;

	zassert_ok(conf->add_t4t(0, &conf_t4t[0], conf_id4, sizeof(conf_id4)));
	start();
	t = find();
	zassert_equal(t.tech, NFCS_TECH_A);
	zassert_equal(t.protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(t.id_len, sizeof(conf_id4));
	zassert_mem_equal(t.id, conf_id4, sizeof(conf_id4));
	zassert_equal(t.max_xfer, conf->isodep_max_xfer);
	expect_select_app();
	expect_select_app();
}

/*
 * xfer.h: after -ETIMEDOUT, -EBADMSG or -EPROTO on an ISO-DEP target every
 * exchange is -EPROTO and sends nothing until it is released and found again.
 */
ZTEST(conformance, test_isodep_failure_ends_session)
{
	enum conf_fault faults[] = {CONF_FAULT_SILENT, CONF_FAULT_CORRUPT};
	int codes[] = {-ETIMEDOUT, -EBADMSG};

	zassert_ok(conf->add_t4t(0, &conf_t4t[0], conf_id4, sizeof(conf_id4)));
	start();
	for (size_t i = 0; i < ARRAY_SIZE(faults); i++) {
		uint8_t rx[64];
		size_t n;
		uint8_t bits;
		uint32_t apdus;

		(void)find();
		conf->fault(0, faults[i]);
		zassert_equal(xchg(select_app, sizeof(select_app), rx, sizeof(rx), &n, &bits),
			      codes[i]);
		apdus = conf_t4t[0].exchanges;
		zassert_equal(xchg(select_app, sizeof(select_app), rx, sizeof(rx), &n, &bits),
			      -EPROTO);
		zassert_equal(conf_t4t[0].exchanges, apdus, "an APDU was sent");
		zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_DROP));
	}
	(void)find();
	expect_select_app();
}

/* xfer.h: an answer that does not fit rx_cap is -EMSGSIZE and leaves the target usable. */
ZTEST(conformance, test_isodep_answer_too_long)
{
	uint8_t rx[1];
	size_t n;
	uint8_t bits;

	zassert_ok(conf->add_t4t(0, &conf_t4t[0], conf_id4, sizeof(conf_id4)));
	start();
	(void)find();
	zassert_equal(xchg(select_app, sizeof(select_app), rx, sizeof(rx), &n, &bits), -EMSGSIZE);
	expect_select_app();
}

/* backend.h: DISCOVERED with the candidates, select() of each, ACTIVATED. */
ZTEST(conformance, test_two_targets)
{
	struct nfcs_backend_event evt = {0};
	struct nfcs_target t;
	int ret;

	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id4, sizeof(conf_id4)));
	zassert_ok(conf->add_t4t(1, &conf_t4t[1], conf_id7, sizeof(conf_id7)));
	start();
	ret = api()->wait_event(conf->be, &evt, conf->find_timeout);
	zassert_ok(ret);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_equal(api()->select(conf->be, 2U), -EINVAL);
	zassert_ok(api()->select(conf->be, 1U));
	zassert_ok(api()->wait_event(conf->be, &evt, conf->find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	t = evt.target;
	if (t.protocol == NFCS_PROTO_ISO_DEP) {
		zassert_mem_equal(t.id, conf_id7, sizeof(conf_id7));
		expect_select_app();
	} else {
		uint8_t rx[DOC_READ_LEN];

		zassert_mem_equal(t.id, conf_id4, sizeof(conf_id4));
		zassert_ok(t2t_read(0U, rx));
	}
	zassert_equal(api()->select(conf->be, 0U), -EBUSY);
}

/*
 * stack.h NFCS_RELEASE_SLEEP: not reported again while it stays, also with
 * other targets beside it; the others are.
 */
ZTEST(conformance, test_release_sleep)
{
	struct nfcs_target a;
	struct nfcs_target b;

	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id4, sizeof(conf_id4)));
	zassert_ok(conf->add_t2t(1, &conf_t2t[1], conf_id7, sizeof(conf_id7)));
	start();
	a = find();
	zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_SLEEP));
	b = find();
	zassert_false(a.id_len == b.id_len && memcmp(a.id, b.id, a.id_len) == 0,
		      "the slept target was reported again");
	zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_SLEEP));
	expect_quiet();
}

/* stack.h NFCS_RELEASE_DROP: found and reported again while it stays. */
ZTEST(conformance, test_release_drop)
{
	struct nfcs_target a;
	struct nfcs_target b;

	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id10, sizeof(conf_id10)));
	start();
	a = find();
	zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_DROP));
	b = find();
	zassert_equal(b.id_len, a.id_len);
	zassert_mem_equal(b.id, a.id, a.id_len);
	zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_DROP));
	zassert_equal(api()->deactivate(conf->be, (enum nfcs_release)7), -EINVAL);
}

/*
 * rw.h: a target that has left shows as -ETIMEDOUT or -ENOTCONN; backend.h
 * deactivate(): one that has left is not an error. It is not found again
 * until it comes back.
 */
ZTEST(conformance, test_target_leaves)
{
	uint8_t rx[64];
	size_t n;
	uint8_t bits;
	int ret;

	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id4, sizeof(conf_id4)));
	zassert_ok(conf->add_t4t(1, &conf_t4t[1], conf_id7, sizeof(conf_id7)));
	conf->remove(1);
	start();
	(void)find();
	conf->remove(0);
	ret = t2t_read(0U, rx);
	zassert_true(ret == -ETIMEDOUT || ret == -ENOTCONN, "%d", ret);
	zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_SLEEP));
	expect_quiet();

	conf->give_back(1);
	(void)find();
	conf->remove(1);
	ret = xchg(select_app, sizeof(select_app), rx, sizeof(rx), &n, &bits);
	zassert_true(ret == -ETIMEDOUT || ret == -ENOTCONN, "%d", ret);
	zassert_equal(api()->presence(conf->be), -ENOTCONN);
	zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_SLEEP));
	expect_quiet();
}

/* backend.h presence(): 0 when it answered, -ENOTCONN gone, -EAGAIN cannot tell. */
ZTEST(conformance, test_presence)
{
	int ret;

	zassert_ok(conf->add_t4t(0, &conf_t4t[0], conf_id4, sizeof(conf_id4)));
	start();
	zassert_equal(api()->presence(conf->be), -ENOTCONN);
	(void)find();
	zassert_ok(api()->presence(conf->be));
	expect_select_app();
	zassert_ok(api()->deactivate(conf->be, NFCS_RELEASE_DROP));
	zassert_ok(api()->stop(conf->be));

	conf->remove(0);
	zassert_ok(conf->add_t2t(1, &conf_t2t[1], conf_id4, sizeof(conf_id4)));
	start();
	(void)find();
	ret = api()->presence(conf->be);
	zassert_true(ret == 0 || ret == -EAGAIN, "%d", ret);
}

/*
 * xfer.h NFCS_XFER_NO_RX: the call returns once the command is sent, and
 * the answer that comes anyway does not become the next one's. On an
 * ISO-DEP target, -EINVAL where the backend documents it.
 */
ZTEST(conformance, test_no_rx)
{
	static const uint8_t cmd[] = {DOC_WRITE, 5U, 0x11, 0x22, 0x33, 0x44};
	uint8_t rx[DOC_READ_LEN];
	struct nfcs_xfer x = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.flags = NFCS_XFER_NO_RX,
		.timeout = XFER_TIMEOUT,
	};
	int ret;

	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id4, sizeof(conf_id4)));
	start();
	(void)find();
	zassert_ok(api()->exchange(conf->be, &x));
	k_sleep(K_MSEC(20));
	zassert_ok(t2t_read(5U, rx));
	zassert_mem_equal(rx, &cmd[2], 4U);
	zassert_ok(api()->stop(conf->be));

	conf->remove(0);
	zassert_ok(conf->add_t4t(1, &conf_t4t[1], conf_id7, sizeof(conf_id7)));
	start();
	(void)find();
	x.tx = select_app;
	x.tx_len = sizeof(select_app);
	ret = api()->exchange(conf->be, &x);
	if (conf->isodep_no_rx_einval) {
		zassert_equal(ret, -EINVAL);
	} else {
		zassert_ok(ret);
		k_sleep(K_MSEC(20));
	}
	expect_select_app();
}

/* No target: exchange() is -ENOTCONN; a poller's send() is -ENOTSUP. */
ZTEST(conformance, test_no_target)
{
	uint8_t rx[16];
	size_t n;
	uint8_t bits;
	static const uint8_t cmd[] = {DOC_READ, 0x00};

	start();
	zassert_equal(xchg(cmd, sizeof(cmd), rx, sizeof(rx), &n, &bits), -ENOTCONN);
	zassert_equal(api()->send(conf->be, cmd, sizeof(cmd), K_MSEC(10)), -ENOTSUP);
}

static K_THREAD_STACK_DEFINE(aborter_stack, 2048);
static struct k_thread aborter;

static void aborter_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	k_sleep(K_MSEC(20));
	api()->abort(conf->be);
}

/* backend.h abort(): a blocked op returns -ECANCELED, and so does every op until stop(). */
ZTEST(conformance, test_abort_from_thread)
{
	struct nfcs_backend_event evt;

	start();
	k_thread_create(&aborter, aborter_stack, K_THREAD_STACK_SIZEOF(aborter_stack),
			aborter_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(0), 0, K_NO_WAIT);
	zassert_equal(api()->wait_event(conf->be, &evt, K_SECONDS(5)), -ECANCELED);
	zassert_ok(k_thread_join(&aborter, K_SECONDS(1)));
	zassert_equal(api()->wait_event(conf->be, &evt, K_MSEC(10)), -ECANCELED);
	zassert_ok(api()->stop(conf->be));
	/* After stop(), the backend works again. */
	zassert_ok(conf->add_t2t(0, &conf_t2t[0], conf_id4, sizeof(conf_id4)));
	start();
	(void)find();
}

static struct k_timer abort_timer;

static void abort_isr(struct k_timer *t)
{
	ARG_UNUSED(t);
	api()->abort(conf->be);
}

/* backend.h abort(): safe from an interrupt. An exchange waiting for an answer ends. */
ZTEST(conformance, test_abort_from_isr)
{
	uint8_t rx[64];
	size_t n;
	uint8_t bits;
	struct nfcs_xfer x = {
		.tx = select_app,
		.tx_len = sizeof(select_app),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_SECONDS(5),
	};

	ARG_UNUSED(n);
	ARG_UNUSED(bits);
	zassert_ok(conf->add_t4t(0, &conf_t4t[0], conf_id4, sizeof(conf_id4)));
	start();
	(void)find();
	conf->fault(0, CONF_FAULT_HANG);
	k_timer_init(&abort_timer, abort_isr, NULL);
	k_timer_start(&abort_timer, K_MSEC(20), K_NO_WAIT);
	zassert_equal(api()->exchange(conf->be, &x), -ECANCELED);
	zassert_ok(api()->stop(conf->be));
}

ZTEST_SUITE(conformance, NULL, NULL, conf_before, conf_after, NULL);
