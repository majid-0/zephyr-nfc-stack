/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 5.1, 5.2, Tables 3,
 *          4 and Appendix B.1; NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) section
 *          5.4.2, Table 10; NFC Forum Digital Protocol 2.3 (2021-08-03) Table 17 (nfcid10) and
 *          Digital Protocol 1.0 (2010-11-17) Table 55 (ACK);
 *          subsys/nfc_stack/backend/backend.h, include/nfc_stack/stack.h and xfer.h (the
 *          contract under test)
 */

/*
 * Backend conformance (be_conf.h): what backend.h, stack.h and xfer.h ask of
 * any NFC-A poller's backend, op by op, through the api pointer only.
 */

#include <errno.h>
#include <string.h>

#include "be_conf.h"

static const struct nfcs_backend_api *api(void)
{
	return BE_CONF_API;
}

/* backend.h, get_caps(): what it can do, NFC-A poll at least. */
ZTEST(be_conf, test_caps)
{
	struct nfcs_backend_caps caps = {0};

	zassert_ok(api()->get_caps(BE_CONF_BE, &caps));
	zassert_true((caps.poll_techs & NFCS_TECH_BIT(NFCS_TECH_A)) != 0U);
	zassert_true(caps.max_targets >= 1U);
	zassert_true(caps.max_xfer >= be_conf_target.isodep_max_xfer);
}

/* stack.h nfcs_start(): arguments, a technology it cannot poll, a second start. */
ZTEST(be_conf, test_start_refusals)
{
	const struct nfcs_discovery_cfg a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	struct nfcs_backend_caps caps = {0};
	struct nfcs_backend_event evt;
	uint32_t absent;

	zassert_equal(api()->discovery_start(BE_CONF_BE, NULL), -EINVAL);
	/* A technology the backend does not list in its caps, when it lists not all of them. */
	zassert_ok(api()->get_caps(BE_CONF_BE, &caps));
	absent = NFCS_TECH_MASK & ~caps.poll_techs;
	if (absent != 0U) {
		const struct nfcs_discovery_cfg x = {.poll_techs = absent & (~absent + 1U)};

		zassert_equal(api()->discovery_start(BE_CONF_BE, &x), -ENOTSUP);
	}
	zassert_equal(api()->wait_event(BE_CONF_BE, &evt, K_NO_WAIT), -EBUSY);
	be_conf_start();
	zassert_equal(api()->discovery_start(BE_CONF_BE, &a), -EBUSY);
	zassert_ok(api()->stop(BE_CONF_BE));
	/* backend.h, stop(): safe when stopped already. */
	zassert_ok(api()->stop(BE_CONF_BE));
	be_conf_start();
}

/* backend.h, wait_event(): -EAGAIN when nothing answers. */
ZTEST(be_conf, test_empty_field)
{
	be_conf_start();
	be_conf_expect_quiet();
	be_conf_expect_quiet();
}

/* stack.h struct nfcs_target; xfer.h: a READ answer of 16 whole bytes, from the tag's memory. */
ZTEST(be_conf, test_t2t_found_and_read)
{
	uint8_t rx[BE_CONF_READ_LEN];
	struct nfcs_target t;

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id7,
					  sizeof(be_conf_id7)));
	be_conf_start();
	t = be_conf_find();
	zassert_equal(t.tech, NFCS_TECH_A);
	zassert_equal(t.protocol, NFCS_PROTO_T2T);
	zassert_equal(t.id_len, sizeof(be_conf_id7));
	zassert_mem_equal(t.id, be_conf_id7, sizeof(be_conf_id7));
	zassert_true(t.max_xfer >= 6U, "max_xfer %u", t.max_xfer);
	for (uint8_t b = 0U; b < 16U; b += 4U) {
		zassert_ok(be_conf_t2t_read(b, rx));
		zassert_mem_equal(rx, &be_conf_target.t2t[0].mem[b * 4U], BE_CONF_READ_LEN);
	}
}

/* t2t.h and xfer.h: an ACK is rx_len 1 with 4 bits; a NACK is -EPROTO. */
ZTEST(be_conf, test_t2t_write_ack_and_nack)
{
	static const uint8_t d[4] = {0xDE, 0xAD, 0xBE, 0xEF};
	uint8_t rx[BE_CONF_READ_LEN];

	t2t_tag_refuse(&be_conf_target.t2t[0], 6U);
	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	(void)be_conf_find();
	zassert_ok(be_conf_t2t_write(5U, d));
	zassert_mem_equal(&be_conf_target.t2t[0].mem[5U * 4U], d, 4U);
	zassert_ok(be_conf_t2t_read(5U, rx));
	zassert_mem_equal(rx, d, 4U);
	zassert_equal(be_conf_t2t_write(6U, d), -EPROTO);
}

/* stack.h: an ISO-DEP target; xfer.h: one whole command message and its response. */
ZTEST(be_conf, test_isodep_found_and_apdu)
{
	struct nfcs_target t;

	BE_CONF_NEED(be_conf_isodep());
	zassert_ok(be_conf_target.add_t4t(0, &be_conf_target.t4t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	t = be_conf_find();
	zassert_equal(t.tech, NFCS_TECH_A);
	zassert_equal(t.protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(t.id_len, sizeof(be_conf_id4));
	zassert_mem_equal(t.id, be_conf_id4, sizeof(be_conf_id4));
	zassert_equal(t.max_xfer, be_conf_target.isodep_max_xfer);
	be_conf_expect_select_app();
	be_conf_expect_select_app();
}

/* xfer.h: an answer that does not fit rx_cap is -EMSGSIZE and leaves the target usable. */
ZTEST(be_conf, test_isodep_answer_too_long)
{
	uint8_t rx[1];
	size_t n;
	uint8_t bits;

	BE_CONF_NEED(be_conf_isodep());
	zassert_ok(be_conf_target.add_t4t(0, &be_conf_target.t4t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	(void)be_conf_find();
	zassert_equal(be_conf_xchg(be_conf_select_app, sizeof(be_conf_select_app), rx, sizeof(rx),
				   &n, &bits),
		      -EMSGSIZE);
	be_conf_expect_select_app();
}

/* backend.h: DISCOVERED with the candidates, select() of each, ACTIVATED. */
ZTEST(be_conf, test_two_targets)
{
	struct nfcs_backend_event evt = {0};
	struct nfcs_target t;
	int ret;

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_add_card(1, be_conf_id7, sizeof(be_conf_id7));
	be_conf_start();
	ret = api()->wait_event(BE_CONF_BE, &evt, be_conf_target.find_timeout);
	zassert_ok(ret);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_equal(api()->select(BE_CONF_BE, 2U, NFCS_PROTO_T2T), -EINVAL);
	zassert_ok(api()->select(BE_CONF_BE, 1U, test_cand_proto(BE_CONF_BE, 1U)));
	zassert_ok(api()->wait_event(BE_CONF_BE, &evt, be_conf_target.find_timeout));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	t = evt.target;
	if (t.protocol == NFCS_PROTO_ISO_DEP) {
		zassert_mem_equal(t.id, be_conf_id7, sizeof(be_conf_id7));
		be_conf_expect_select_app();
	} else {
		uint8_t rx[BE_CONF_READ_LEN];

		/* Without ISO-DEP both are Type 2 tags: either may be the one selected. */
		if (t.id_len == sizeof(be_conf_id4)) {
			zassert_mem_equal(t.id, be_conf_id4, sizeof(be_conf_id4));
		} else {
			zassert_equal(t.id_len, sizeof(be_conf_id7));
			zassert_mem_equal(t.id, be_conf_id7, sizeof(be_conf_id7));
		}
		zassert_ok(be_conf_t2t_read(0U, rx));
	}
	zassert_equal(api()->select(BE_CONF_BE, 0U, NFCS_PROTO_T2T), -EBUSY);
}

/*
 * stack.h NFCS_RELEASE_SLEEP: not reported again while it stays, also with
 * other targets beside it; the others are.
 */
ZTEST(be_conf, test_release_sleep)
{
	struct nfcs_target a;
	struct nfcs_target b;

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	zassert_ok(be_conf_target.add_t2t(1, &be_conf_target.t2t[1], be_conf_id7,
					  sizeof(be_conf_id7)));
	be_conf_start();
	a = be_conf_find();
	zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_SLEEP));
	b = be_conf_find();
	zassert_false(a.id_len == b.id_len && memcmp(a.id, b.id, a.id_len) == 0,
		      "the slept target was reported again");
	zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_SLEEP));
	be_conf_expect_quiet();
}

/* stack.h NFCS_RELEASE_DROP: found and reported again while it stays. */
ZTEST(be_conf, test_release_drop)
{
	struct nfcs_target a;
	struct nfcs_target b;

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id10,
					  sizeof(be_conf_id10)));
	be_conf_start();
	a = be_conf_find();
	zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_DROP));
	b = be_conf_find();
	zassert_equal(b.id_len, a.id_len);
	zassert_mem_equal(b.id, a.id, a.id_len);
	zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_DROP));
	zassert_equal(api()->deactivate(BE_CONF_BE, (enum nfcs_release)7), -EINVAL);
}

/* backend.h presence(): 0 when it answered, -ENOTCONN gone, -EAGAIN cannot tell. */
ZTEST(be_conf, test_presence)
{
	int ret;

	be_conf_add_card(0, be_conf_id4, sizeof(be_conf_id4));
	be_conf_start();
	zassert_equal(api()->presence(BE_CONF_BE), -ENOTCONN);
	(void)be_conf_find();
	ret = api()->presence(BE_CONF_BE);
	if (be_conf_target.presence_asks) {
		zassert_ok(ret);
	} else {
		zassert_true(ret == 0 || ret == -EAGAIN, "%d", ret);
	}
	be_conf_expect_exchange();
	zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_DROP));
	zassert_ok(api()->stop(BE_CONF_BE));

	be_conf_target.remove(0);
	zassert_ok(be_conf_target.add_t2t(1, &be_conf_target.t2t[1], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	(void)be_conf_find();
	ret = api()->presence(BE_CONF_BE);
	zassert_true(ret == 0 || ret == -EAGAIN, "%d", ret);
}

/*
 * xfer.h NFCS_XFER_NO_RX: the call returns once the command is sent, and
 * the answer that comes anyway does not become the next one's. On an
 * ISO-DEP target, -EINVAL where the backend documents it.
 */
ZTEST(be_conf, test_no_rx)
{
	static const uint8_t cmd[] = {BE_CONF_WRITE, 5U, 0x11, 0x22, 0x33, 0x44};
	uint8_t rx[BE_CONF_READ_LEN];
	struct nfcs_xfer x = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.flags = NFCS_XFER_NO_RX,
		.timeout = BE_CONF_XFER_TIMEOUT,
	};
	int ret;

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	(void)be_conf_find();
	zassert_ok(api()->exchange(BE_CONF_BE, &x));
	k_sleep(K_MSEC(20));
	zassert_ok(be_conf_t2t_read(5U, rx));
	zassert_mem_equal(rx, &cmd[2], 4U);
	zassert_ok(api()->stop(BE_CONF_BE));

	if (!be_conf_isodep()) {
		/* The ISO-DEP half of the case has nothing to run on. */
		return;
	}
	be_conf_target.remove(0);
	zassert_ok(be_conf_target.add_t4t(1, &be_conf_target.t4t[1], be_conf_id7,
					  sizeof(be_conf_id7)));
	be_conf_start();
	(void)be_conf_find();
	x.tx = be_conf_select_app;
	x.tx_len = sizeof(be_conf_select_app);
	ret = api()->exchange(BE_CONF_BE, &x);
	zassert_equal(ret, -EINVAL);
	be_conf_expect_select_app();
}

/* No target: exchange() is -ENOTCONN; a poller's send() is -ENOTSUP. */
ZTEST(be_conf, test_no_target)
{
	static const uint8_t cmd[] = {BE_CONF_READ, 0x00};
	uint8_t rx[16];
	size_t n;
	uint8_t bits;

	be_conf_start();
	zassert_equal(be_conf_xchg(cmd, sizeof(cmd), rx, sizeof(rx), &n, &bits), -ENOTCONN);
	zassert_equal(api()->send(BE_CONF_BE, cmd, sizeof(cmd), K_MSEC(10)), -ENOTSUP);
}

static K_THREAD_STACK_DEFINE(aborter_stack, 2048);
static struct k_thread aborter;

static void aborter_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	k_sleep(K_MSEC(20));
	api()->abort(BE_CONF_BE);
}

/* backend.h abort(): a blocked op returns -ECANCELED, and so does every op until stop(). */
ZTEST(be_conf, test_abort_from_thread)
{
	struct nfcs_backend_event evt;

	be_conf_start();
	k_thread_create(&aborter, aborter_stack, K_THREAD_STACK_SIZEOF(aborter_stack),
			aborter_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(0), 0, K_NO_WAIT);
	zassert_equal(api()->wait_event(BE_CONF_BE, &evt, K_SECONDS(5)), -ECANCELED);
	zassert_ok(k_thread_join(&aborter, K_SECONDS(1)));
	zassert_equal(api()->wait_event(BE_CONF_BE, &evt, K_MSEC(10)), -ECANCELED);
	zassert_ok(api()->stop(BE_CONF_BE));
	/* After stop(), the backend works again. */
	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	(void)be_conf_find();
}

static struct k_timer abort_timer;

static void abort_isr(struct k_timer *t)
{
	ARG_UNUSED(t);
	api()->abort(BE_CONF_BE);
}

/* backend.h abort(): safe from an interrupt. An exchange waiting for an answer ends. */
ZTEST(be_conf, test_abort_from_isr)
{
	uint8_t rx[64];
	struct nfcs_xfer x = {
		.tx = be_conf_select_app,
		.tx_len = sizeof(be_conf_select_app),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_SECONDS(5),
	};

	BE_CONF_NEED(be_conf_isodep());
	zassert_ok(be_conf_target.add_t4t(0, &be_conf_target.t4t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	(void)be_conf_find();
	be_conf_target.fault(0, BE_CONF_FAULT_HANG);
	k_timer_init(&abort_timer, abort_isr, NULL);
	k_timer_start(&abort_timer, K_MSEC(20), K_NO_WAIT);
	zassert_equal(api()->exchange(BE_CONF_BE, &x), -ECANCELED);
	zassert_ok(api()->stop(BE_CONF_BE));
}
