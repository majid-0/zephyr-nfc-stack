/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Appendices B.1, B.2,
 *          sections 2.3, 5.3 and 6.1; include/nfc_stack/rw.h (the codes of the two calls)
 */

/*
 * nfcs_rw_read_ndef() and nfcs_rw_write_ndef() through the stack: the fake
 * backend serves the exchanges from the Type 2 tag model. Built with and
 * without CONFIG_NFC_STACK_TAG_T2T.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "t2t_tag.h"
#include "test_common.h"

static struct t2t_tag tag;
static uint8_t buf[300];

/* Exchange number at which the stopper is released, and at which the target is lost; 0: never. */
static unsigned int stop_at;
static unsigned int lose_at;
static unsigned int seen;
static K_SEM_DEFINE(stopper_go, 0, 1);

/*
 * The tag behind the fake backend. At exchange @ref stop_at it releases the
 * stopper thread, which has a higher priority than the pump thread and so
 * runs at once: it calls nfcs_stop(), which waits for this exchange to leave
 * the backend. Then the exchange completes normally, or, at exchange
 * @ref lose_at, the backend reports the target lost (-ENOTCONN, xfer.h)
 * without the command reaching the tag.
 */
static int tag_xfer(void *ctx, struct nfcs_xfer *xfer)
{
	seen++;
	if (seen == stop_at) {
		k_sem_give(&stopper_go);
	}
	if (seen == lose_at) {
		return -ENOTCONN;
	}

	return t2t_tag_exchange(ctx, xfer);
}

static void start_with(enum nfcs_protocol protocol, uint16_t max_xfer)
{
	static struct nfcs_backend_event evt[1];
	struct nfcs_event event;

	evt[0] = test_evt_activated[0];
	evt[0].target.protocol = protocol;
	evt[0].target.max_xfer = max_xfer;
	test_fake->events = evt;
	test_fake->event_count = 1U;
	test_fake->exchange_fn = tag_xfer;
	test_fake->exchange_ctx = &tag;
	stop_at = 0U;
	lose_at = 0U;
	seen = 0U;
	k_sem_reset(&stopper_go);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
}

/* Figure 6 holding the 3-byte message D0h 00h 00h (T2TOP Appendices B.2, A). */
static void load_b2_with_message(void)
{
	t2t_tag_load_b2(&tag, NULL);
	tag.mem[27] = 0x03;
	tag.mem[28] = 0xD0;
	tag.mem[29] = 0x00;
	tag.mem[30] = 0x00;
	tag.mem[31] = 0xFE;
}

/* Every wrong argument of the two calls, each with zero exchanges and -EINVAL. */
static void expect_einval_all(void)
{
	size_t len = 0x1234U;
	unsigned int before = test_fake->exchanges;

	zassert_equal(nfcs_rw_read_ndef(NULL, buf, sizeof(buf), &len), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, NULL, sizeof(buf), &len), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), NULL), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, 0U, &len), -EINVAL);
	zassert_equal(nfcs_rw_write_ndef(NULL, buf, 3U), -EINVAL);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, NULL, 3U), -EINVAL);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 0U), -EINVAL);
	zassert_equal(test_fake->exchanges, before);
	zassert_equal(len, 0x1234U);
}

ZTEST(rw_ndef, test_calls_need_an_active_target)
{
	size_t len = 0U;

	/* rw.h: -EBUSY before the start, -ENOTCONN without a target, in both builds. */
	t2t_tag_load_b2(&tag, NULL);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -EBUSY);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 3U), -EBUSY);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOTCONN);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 3U), -ENOTCONN);
	zassert_equal(test_fake->exchanges, 0U);
}

ZTEST(rw_ndef, test_calls_reject_bad_arguments)
{
	size_t len = 0x1234U;

	start_with(NFCS_PROTO_T2T, 64U);

	/*
	 * rw.h: -EINVAL; nothing reaches the tag. With the Type 2 layer built
	 * the layer's own checks would also give -EINVAL; in the build without
	 * it (nfc_stack.core.no_tag_t2t) only the core's checks can.
	 */
	expect_einval_all();
	zassert_equal(test_fake->exchanges, 0U);
	zassert_equal(len, 0x1234U);
}

ZTEST(rw_ndef, test_wrong_arguments_win_over_the_target_checks)
{
	/*
	 * rw.h "NDEF calls": the arguments are checked first (-EINVAL), then
	 * that a target is active (-ENOTCONN), then the protocol (-ENOTSUP);
	 * only then is anything sent.
	 */
	t2t_tag_load_b2(&tag, NULL);
	expect_einval_all();

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	expect_einval_all();

	test_before(NULL);
	start_with(NFCS_PROTO_ISO_DEP, 64U);
	expect_einval_all();

	test_before(NULL);
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP));
	expect_einval_all();
}

ZTEST(rw_ndef, test_other_protocols_have_no_tag_layer)
{
	/*
	 * rw.h: only NFCS_PROTO_T2T (CONFIG_NFC_STACK_TAG_T2T) and
	 * NFCS_PROTO_ISO_DEP (CONFIG_NFC_STACK_TAG_T4T) have a tag layer. An
	 * ISO-DEP target is listed here only in builds without the Type 4
	 * layer; with it, test_rw_ndef_t4t.c covers it. A Type 2 target
	 * without its layer is test_without_the_tag_layer_type_2_is_not_supported.
	 */
	static const enum nfcs_protocol others[] = {
		NFCS_PROTO_T3T,
		NFCS_PROTO_T5T,
#ifndef CONFIG_NFC_STACK_TAG_T4T
		NFCS_PROTO_ISO_DEP,
#endif
	};

	/* rw.h: no tag layer for the protocol: -ENOTSUP, nothing sent. */
	for (size_t k = 0U; k < ARRAY_SIZE(others); k++) {
		size_t len = 0x1234U;

		test_before(NULL);
		load_b2_with_message();
		start_with(others[k], 64U);
		zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOTSUP);
		zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 3U), -ENOTSUP);
		zassert_equal(test_fake->exchanges, 0U);
		zassert_equal(len, 0x1234U);
	}
}

ZTEST(rw_ndef, test_no_target_after_a_release)
{
	size_t len = 0x1234U;
	unsigned int before;

	/* rw.h: valid until nfcs_rw_release(); after it, -ENOTCONN and nothing sent. */
	load_b2_with_message();
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_release(&test_stack, NFCS_RELEASE_SLEEP));
	before = test_fake->exchanges;
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOTCONN);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 3U), -ENOTCONN);
	zassert_equal(test_fake->exchanges, before);
}

#ifdef CONFIG_NFC_STACK_TAG_T2T

ZTEST(rw_ndef, test_read_from_a_type_2_tag)
{
	size_t len = 0U;

	load_b2_with_message();
	start_with(NFCS_PROTO_T2T, 64U);

	zassert_ok(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len));
	zassert_equal(len, 3U);
	zassert_mem_equal(buf, ((uint8_t[]){0xD0, 0x00, 0x00}), 3);
	/* Every exchange went through the backend, with the READ of the CC first. */
	zassert_equal(test_fake->exchanges, tag.exchanges);
	zassert_mem_equal(tag.log[0].tx, ((uint8_t[]){0x30, 0x03}), 2);

	/* rw.h: -EMSGSIZE with *len set and msg unchanged. */
	memset(buf, 0xA5, sizeof(buf));
	len = 0U;
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, 2U, &len), -EMSGSIZE);
	zassert_equal(len, 3U);
	zassert_equal(buf[0], 0xA5);

	/* An empty NDEF Message TLV: -ENOENT (Appendix B.1). */
	t2t_tag_load_b1(&tag);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOENT);
}

ZTEST(rw_ndef, test_a_failed_read_leaves_msg_as_rw_h_says)
{
	static uint8_t msg[200];
	size_t len = 0x1234U;
	unsigned int reads;

	/* Figure 5 grown to 64 blocks, holding a 200-byte message: several READs. */
	t2t_tag_load_b1(&tag);
	tag.blocks = 64U;
	tag.mem[14] = 0x1C;
	tag.mem[16] = 0x03;
	tag.mem[17] = 200U;
	for (size_t k = 0U; k < sizeof(msg); k++) {
		msg[k] = (uint8_t)(k ^ 0x5AU);
	}
	memcpy(&tag.mem[18], msg, sizeof(msg));
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len));
	zassert_mem_equal(buf, msg, sizeof(msg));
	reads = tag.reads;
	zassert_true(reads >= 3U);

	/*
	 * rw.h: an error while the message is being read may leave bytes of the
	 * message in msg; none beyond the message length or beyond cap is
	 * written. The last READ fails; cap is exactly the length.
	 */
	t2t_tag_clear_log(&tag);
	tag.fault = (struct t2t_fault){
		.at = reads, .on = T2T_ON_READ, .kind = T2T_FAULT_ERRNO, .ret = -ETIMEDOUT};
	memset(buf, 0xA5, sizeof(buf));
	len = 0x1234U;
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(msg), &len), -ETIMEDOUT);
	zassert_equal(len, 0x1234U);
	for (size_t k = sizeof(msg); k < sizeof(buf); k++) {
		zassert_equal(buf[k], 0xA5, "byte %zu beyond the message written", k);
	}

	/* rw.h: an error before the message is read leaves msg unchanged. */
	struct {
		unsigned int read;
		enum t2t_fault_kind kind;
		int ret;
		int want;
	} early[] = {
		/* Detection's first READ times out. */
		{1U, T2T_FAULT_ERRNO, -ETIMEDOUT, -ETIMEDOUT},
		/* Detection's first READ is refused: -EPROTO from detection. */
		{1U, T2T_FAULT_ERRNO, -EPROTO, -EPROTO},
	};

	for (size_t f = 0U; f < ARRAY_SIZE(early); f++) {
		t2t_tag_clear_log(&tag);
		tag.fault = (struct t2t_fault){.at = early[f].read,
					       .on = T2T_ON_READ,
					       .kind = early[f].kind,
					       .ret = early[f].ret};
		memset(buf, 0xA5, sizeof(buf));
		zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len),
			      early[f].want);
		for (size_t k = 0U; k < sizeof(buf); k++) {
			zassert_equal(buf[k], 0xA5, "case %zu: byte %zu written", f, k);
		}
	}

	/* -EMSGSIZE, -ENOENT and a structure error (-EPROTO) leave msg unchanged. */
	t2t_tag_clear_log(&tag);
	memset(buf, 0xA5, sizeof(buf));
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(msg) - 1U, &len), -EMSGSIZE);
	zassert_equal(len, sizeof(msg));
	tag.mem[17] = 0x00;
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOENT);
	tag.mem[16] = 0xFE;
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -EPROTO);
	for (size_t k = 0U; k < sizeof(buf); k++) {
		zassert_equal(buf[k], 0xA5, "byte %zu written", k);
	}
}

ZTEST(rw_ndef, test_write_to_a_type_2_tag)
{
	size_t len = 0U;
	uint8_t msg[40];

	for (size_t k = 0U; k < sizeof(msg); k++) {
		msg[k] = (uint8_t)(k + 1U);
	}

	t2t_tag_load_b1(&tag);
	start_with(NFCS_PROTO_T2T, 64U);

	zassert_ok(nfcs_rw_write_ndef(&test_stack, msg, sizeof(msg)));
	zassert_equal(test_fake->exchanges, tag.exchanges);
	zassert_true(tag.writes > 0U);

	zassert_ok(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(msg));
	zassert_mem_equal(buf, msg, sizeof(msg));

	/* A read-only tag: CC3 0Fh, -EACCES, nothing written (rw.h). */
	tag.mem[15] = 0x0F;
	tag.writes = 0U;
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -EACCES);
	zassert_equal(tag.writes, 0U);
}

ZTEST(rw_ndef, test_a_write_command_longer_than_the_target_takes)
{
	/* max_xfer 4: READ (2 bytes) passes, WRITE (6 bytes) does not. rw.h: -EMSGSIZE. */
	t2t_tag_load_b1(&tag);
	start_with(NFCS_PROTO_T2T, 4U);

	zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 3U), -EMSGSIZE);
	zassert_equal(tag.writes, 0U, "the command never reached the tag");
	zassert_equal(tag.mem[17], 0x00, "nothing written");
}

/*
 * Stops in mid-sequence. The NDEF call runs in a pump thread that can be
 * pre-empted; a stopper thread of higher priority is released from inside
 * the n-th exchange. Either the stop runs to its end as soon as that
 * exchange leaves the backend ("completed"), or the backend's stop() is
 * held by a gate until the NDEF call has returned ("in progress"); in both
 * the next exchange is the first to see the stop.
 */
static struct t2t_tag pristine;

#define PUMP_STACK_SIZE    4096
#define STOPPER_STACK_SIZE 2048
#define PUMP_PRIO          K_PRIO_PREEMPT(4)
#define STOPPER_PRIO       K_PRIO_PREEMPT(2)

static K_THREAD_STACK_DEFINE(pump_stack, PUMP_STACK_SIZE);
static K_THREAD_STACK_DEFINE(stopper_stack, STOPPER_STACK_SIZE);
static struct k_thread pump_thread;
static struct k_thread stopper_thread;
static K_SEM_DEFINE(stop_gate, 0, 1);

static uint8_t stop_msg[40];
static bool pump_write;
static int pump_start_ret;
static int pump_ret;
static size_t pump_len;
static int stopper_ret;

static void stopper(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	(void)k_sem_take(&stopper_go, K_FOREVER);
	stopper_ret = nfcs_stop(&test_stack);
}

static void pump(void *p1, void *p2, void *p3)
{
	struct nfcs_event event;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	/* The pump thread both finds the target and makes the call (rw.h). */
	pump_start_ret = nfcs_start(&test_stack, &test_poll_a);
	if (pump_start_ret == 0) {
		pump_start_ret = nfcs_process(&test_stack, &event, K_MSEC(10));
	}
	if (pump_start_ret != 0) {
		return;
	}

	if (pump_write) {
		pump_ret = nfcs_rw_write_ndef(&test_stack, stop_msg, sizeof(stop_msg));
	} else {
		pump_ret = nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &pump_len);
	}
}

/*
 * Run one call with the stop released at exchange @p n; @p hold keeps stop() in progress; @p lose
 * has the backend report the target lost on that same exchange.
 */
static void run_stopped(bool write, unsigned int n, bool hold, bool lose)
{
	static struct nfcs_backend_event evt[1];

	test_before(NULL);
	tag = pristine;
	evt[0] = test_evt_activated[0];
	test_fake->events = evt;
	test_fake->event_count = 1U;
	test_fake->exchange_fn = tag_xfer;
	test_fake->exchange_ctx = &tag;
	k_sem_reset(&stopper_go);
	k_sem_reset(&stop_gate);
	test_fake->stop_gate = hold ? &stop_gate : NULL;
	stop_at = n;
	lose_at = lose ? n : 0U;
	seen = 0U;
	pump_write = write;
	pump_ret = 1;
	pump_len = 0x1234U;
	stopper_ret = 1;
	memset(buf, 0xA5, sizeof(buf));

	k_thread_create(&stopper_thread, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack),
			stopper, NULL, NULL, NULL, STOPPER_PRIO, 0, K_NO_WAIT);
	k_thread_create(&pump_thread, pump_stack, K_THREAD_STACK_SIZEOF(pump_stack), pump, NULL,
			NULL, NULL, PUMP_PRIO, 0, K_NO_WAIT);

	zassert_equal(k_thread_join(&pump_thread, K_SECONDS(5)), 0, "the pump did not end");
	zassert_equal(pump_start_ret, 0);
	if (seen < n || n == 0U) {
		/* The stop was not released by an exchange: stop after the call. */
		k_sem_give(&stopper_go);
	}
	if (hold) {
		/* The NDEF call has returned while stop() was still held. */
		zassert_equal(test_fake->stops, 0U, "n %u: stop completed too early", n);
		k_sem_give(&stop_gate);
	}
	zassert_equal(k_thread_join(&stopper_thread, K_SECONDS(5)), 0, "the stopper did not end");
	zassert_equal(stopper_ret, 0);
	zassert_equal(test_fake->stops, 1U);
	zassert_equal(test_fake->stops_while_busy, 0U);
	test_fake->stop_gate = NULL;
}

static unsigned int writes_in_first(const struct t2t_tag *tg, unsigned int n)
{
	unsigned int w = 0U;

	for (unsigned int k = 0U; (k < n) && (k < tg->exchanges); k++) {
		w += t2t_log_is_write(&tg->log[k]) ? 1U : 0U;
	}

	return w;
}

/* Figure 5 holding a 20-byte message; the write replaces it with 40 bytes. */
static void load_b1_with_message(void)
{
	t2t_tag_load_b1(&tag);
	tag.mem[17] = 20U;
	for (size_t k = 0U; k < 20U; k++) {
		tag.mem[18U + k] = (uint8_t)(0x80U + k);
	}
	tag.mem[38] = 0xFE;
	for (size_t k = 0U; k < sizeof(stop_msg); k++) {
		stop_msg[k] = (uint8_t)(k + 1U);
	}
}

ZTEST(rw_ndef, test_a_stop_at_every_exchange_of_a_write)
{
	static struct t2t_tag clean;
	static struct t2t_tag done;
	unsigned int total;

	/* The clean run: its exchanges, and the image it leaves. */
	load_b1_with_message();
	pristine = tag;
	run_stopped(true, 0U, false, false);
	zassert_ok(pump_ret);
	clean = tag;
	total = clean.exchanges;
	zassert_true(writes_in_first(&clean, total) >= 3U);

	for (unsigned int n = 1U; n <= total; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			unsigned int acked = writes_in_first(&clean, n);
			uint8_t l;

			run_stopped(true, n, hold != 0, false);
			done = tag;

			if (n == total) {
				/*
				 * rw.h -ECANCELED: a stop during the last exchange does
				 * not change its result; the exchange already handed to
				 * the backend runs to its end and the call returns what
				 * it would have: 0, with the write complete.
				 */
				zassert_equal(pump_ret, 0, "last exchange, hold %d: %d", hold,
					      pump_ret);
				zassert_mem_equal(done.mem, clean.mem, sizeof(done.mem));
				continue;
			}

			/* rw.h: -ECANCELED, whether the stop is still running or finished. */
			zassert_equal(pump_ret, -ECANCELED, "exchange %u of %u, hold %d: %d", n,
				      total, hold, pump_ret);
			/* Nothing reached the tag after the exchange the stop came in. */
			zassert_equal(done.exchanges, n, "exchange %u, hold %d: %u exchanges", n,
				      hold, done.exchanges);
			zassert_equal(test_fake->exchanges, n);

			if (acked == 0U) {
				/* rw.h: before the first WRITE, nothing was written. */
				zassert_mem_equal(done.mem, pristine.mem, sizeof(done.mem),
						  "exchange %u, hold %d: tag changed", n, hold);
			} else {
				/* rw.h: the old message is gone, an empty NDEF Message TLV. */
				l = done.mem[17];
				zassert_equal(l, 0x00U, "exchange %u, hold %d: L %02x", n, hold, l);
				zassert_equal(done.mem[16], 0x03U);
			}
		}
	}
}

ZTEST(rw_ndef, test_a_stop_at_every_exchange_of_a_read)
{
	unsigned int total;

	/* Figure 5 grown to 64 blocks with a 200-byte message: several READs. */
	t2t_tag_load_b1(&tag);
	tag.blocks = 64U;
	tag.mem[14] = 0x1C;
	tag.mem[17] = 200U;
	for (size_t k = 0U; k < 200U; k++) {
		tag.mem[18U + k] = (uint8_t)(k ^ 0x5AU);
	}
	pristine = tag;
	run_stopped(false, 0U, false, false);
	zassert_ok(pump_ret);
	zassert_equal(pump_len, 200U);
	total = tag.exchanges;
	zassert_true(total >= 3U);

	/* rw.h -ECANCELED: a stop during the last exchange leaves its result: 0. */
	for (int hold = 0; hold <= 1; hold++) {
		run_stopped(false, total, hold != 0, false);
		zassert_equal(pump_ret, 0, "last exchange, hold %d: %d", hold, pump_ret);
		zassert_equal(pump_len, 200U);
		zassert_mem_equal(buf, &pristine.mem[18], 200U);
	}

	for (unsigned int n = 1U; n < total; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			run_stopped(false, n, hold != 0, false);
			zassert_equal(pump_ret, -ECANCELED, "exchange %u of %u, hold %d: %d", n,
				      total, hold, pump_ret);
			zassert_equal(tag.exchanges, n);
			zassert_equal(pump_len, 0x1234U, "rw.h: *len written on 0, -EMSGSIZE only");
			zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "a read wrote");
			/* rw.h: nothing beyond the message is written. */
			for (size_t k = 200U; k < sizeof(buf); k++) {
				zassert_equal(buf[k], 0xA5, "exchange %u: byte %zu", n, k);
			}
		}
	}
}

ZTEST(rw_ndef, test_a_target_lost_on_the_exchange_a_stop_comes_in)
{
	static struct t2t_tag clean;
	unsigned int total;

	/*
	 * rw.h: -ENOTCONN when the backend lost the target during the call.
	 * The backend reports it on the very exchange during which another
	 * thread stops the stack: its -ENOTCONN is passed on unchanged, not
	 * turned into -ECANCELED, at every exchange, with the stop finished or
	 * still in progress when the call returns.
	 */
	load_b1_with_message();
	pristine = tag;
	run_stopped(true, 0U, false, false);
	zassert_ok(pump_ret);
	clean = tag;
	total = clean.exchanges;

	for (unsigned int n = 1U; n <= total; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			run_stopped(true, n, hold != 0, true);
			zassert_equal(pump_ret, -ENOTCONN, "write, exchange %u, hold %d: %d", n,
				      hold, pump_ret);
			zassert_equal(test_fake->exchanges, n, "write, exchange %u", n);
			zassert_equal(tag.exchanges, n - 1U, "write, exchange %u", n);
			if (writes_in_first(&clean, n - 1U) == 0U) {
				/* rw.h: before the first WRITE nothing was written. */
				zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem),
						  "write, exchange %u, hold %d", n, hold);
			} else {
				/* rw.h: the old message is gone, an empty NDEF Message TLV. */
				zassert_equal(tag.mem[17], 0x00U, "write, exchange %u, hold %d", n,
					      hold);
			}
		}
	}

	/* A read of Figure 5 grown to 64 blocks with a 200-byte message: several READs. */
	t2t_tag_load_b1(&tag);
	tag.blocks = 64U;
	tag.mem[14] = 0x1C;
	tag.mem[17] = 200U;
	for (size_t k = 0U; k < 200U; k++) {
		tag.mem[18U + k] = (uint8_t)(k ^ 0x5AU);
	}
	pristine = tag;
	run_stopped(false, 0U, false, false);
	zassert_ok(pump_ret);
	total = tag.exchanges;
	zassert_true(total >= 3U);

	for (unsigned int n = 1U; n <= total; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			run_stopped(false, n, hold != 0, true);
			zassert_equal(pump_ret, -ENOTCONN, "read, exchange %u, hold %d: %d", n,
				      hold, pump_ret);
			zassert_equal(test_fake->exchanges, n, "read, exchange %u", n);
			zassert_equal(pump_len, 0x1234U, "read, exchange %u", n);
			zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "a read wrote");
		}
	}
}

ZTEST(rw_ndef, test_a_backend_that_loses_the_target_in_mid_write)
{
	static struct t2t_tag clean;
	unsigned int total;

	load_b1_with_message();
	pristine = tag;
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_write_ndef(&test_stack, stop_msg, sizeof(stop_msg)));
	clean = tag;
	total = clean.exchanges;

	/* rw.h: -ENOTCONN, the backend lost the target during the call; the tag may be changed. */
	for (unsigned int n = 1U; n <= total; n++) {
		test_before(NULL);
		tag = pristine;
		start_with(NFCS_PROTO_T2T, 64U);
		tag.fault = (struct t2t_fault){
			.at = n, .on = T2T_ON_ANY, .kind = T2T_FAULT_ERRNO, .ret = -ENOTCONN};
		zassert_equal(nfcs_rw_write_ndef(&test_stack, stop_msg, sizeof(stop_msg)),
			      -ENOTCONN, "exchange %u", n);
		zassert_equal(tag.exchanges, n);
		if (writes_in_first(&clean, n - 1U) == 0U) {
			zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "exchange %u", n);
		} else {
			zassert_equal(tag.mem[17], 0x00U, "exchange %u", n);
		}
	}
}

/*
 * A tag whose data go beyond its first 1024 bytes (rw.h, "What the Type 2
 * tag layer reads and writes", "Sectors, on a Type 2 tag"): CC2 FFh (D =
 * 2040, T2TOP section 6.1) on a memory of three sectors, the NDEF Message
 * TLV at data index 0 with a 3-byte L field (T2TOP RQ_T2T_MEM_014). @p n
 * message bytes from big_msg().
 */
static uint8_t big[2048];

static uint8_t big_msg(size_t i)
{
	return (uint8_t)(0x5DU + i * 3U + (i >> 6));
}

static void load_big(uint16_t n)
{
	t2t_tag_init(&tag, 3U * T2T_TAG_SECTOR_BLOCKS);
	/* E1h, mapping 1.0, CC2 FFh, read and write access. T2TOP section 6.1. */
	t2t_tag_set_cc(&tag, 0xE1, 0x10, 0xFF, 0x00);
	/* NDEF Message TLV 03h, FFh and the length MSB first. T2TOP section 2.3, Figure 3. */
	tag.mem[16] = 0x03;
	tag.mem[17] = 0xFF;
	tag.mem[18] = (uint8_t)(n >> 8);
	tag.mem[19] = (uint8_t)n;
	for (size_t i = 0U; i < n; i++) {
		tag.mem[20U + i] = big_msg(i);
	}
}

/* The SecNo of each packet 2 the tag took with its passive ACK, in order. */
static size_t tag_selections(uint8_t *out, size_t cap)
{
	size_t n = 0U;

	for (unsigned int k = 0U; k < MIN(tag.exchanges, T2T_TAG_LOG_MAX); k++) {
		if ((tag.log[k].kind == T2T_LOG_SEL2) && (tag.log[k].ret == -ETIMEDOUT) &&
		    (n < cap)) {
			out[n++] = tag.log[k].tx[0];
		}
	}

	return n;
}

ZTEST(rw_ndef, test_a_tag_of_three_sectors_through_the_public_calls)
{
	uint8_t secs[8];
	size_t len = 0U;

	/* The message to ByteAddr 20 + 1900 - 1 = 1919, in sector 1. */
	load_big(1900U);
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_read_ndef(&test_stack, big, sizeof(big), &len));
	zassert_equal(len, 1900U);
	for (size_t i = 0U; i < len; i++) {
		zassert_equal(big[i], big_msg(i), "byte %zu", i);
	}
	/* Sector 1 for the message, sector 0 again before the call returns. */
	zassert_equal(tag_selections(secs, sizeof(secs)), 2U);
	zassert_mem_equal(secs, ((uint8_t[]){1, 0}), 2);
	zassert_equal(tag.sector, 0U);
	zassert_equal(tag.bad_cmds, 0U);
	zassert_equal(test_fake->exchanges, tag.exchanges);

	/* Written: 2030 bytes reach ByteAddr 20 + 2030 - 1 = 2049, in sector 2. */
	for (size_t i = 0U; i < 2030U; i++) {
		big[i] = (uint8_t)(0xA0U ^ i);
	}
	t2t_tag_clear_log(&tag);
	zassert_ok(nfcs_rw_write_ndef(&test_stack, big, 2030U));
	zassert_equal(tag.sector, 0U);
	zassert_equal(tag.mem[2049], (uint8_t)(0xA0U ^ 2029U));
	zassert_equal(tag.mem[2050], 0xFE, "no Terminator");
	memset(big, 0, sizeof(big));
	len = 0U;
	zassert_ok(nfcs_rw_read_ndef(&test_stack, big, sizeof(big), &len));
	zassert_equal(len, 2030U);
	for (size_t i = 0U; i < len; i++) {
		zassert_equal(big[i], (uint8_t)(0xA0U ^ i), "byte %zu", i);
	}
}

ZTEST(rw_ndef, test_the_return_to_sector_0_replaces_the_result)
{
	unsigned int sel2s = 0U;
	size_t len = 0U;

	load_big(1900U);
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_read_ndef(&test_stack, big, sizeof(big), &len));
	for (unsigned int k = 0U; k < tag.exchanges; k++) {
		sel2s += (tag.log[k].kind == T2T_LOG_SEL2) ? 1U : 0U;
	}

	/*
	 * rw.h, "Sectors, on a Type 2 tag": when the last selection fails, the
	 * call returns its code instead of its own result. The return's packet
	 * 2 answered on all three tries: -EPROTO, the whole message read.
	 */
	load_big(1900U);
	tag.fault = (struct t2t_fault){.at = sel2s,
				       .on = T2T_ON_SEL2,
				       .kind = T2T_FAULT_ERRNO,
				       .ret = -EPROTO,
				       .count = 3U};
	memset(big, 0, sizeof(big));
	len = 0U;
	zassert_equal(nfcs_rw_read_ndef(&test_stack, big, sizeof(big), &len), -EPROTO);
	zassert_equal(len, 1900U);
	zassert_equal(big[1899], big_msg(1899));

	/* A chip error ends the call at once, with no return to sector 0. */
	load_big(1900U);
	tag.fault = (struct t2t_fault){
		.at = 1U, .on = T2T_ON_SEL1, .kind = T2T_FAULT_ERRNO, .ret = -EIO};
	zassert_equal(nfcs_rw_read_ndef(&test_stack, big, sizeof(big), &len), -EIO);
	zassert_true(t2t_log_is_sel1(&tag.log[tag.exchanges - 1U]), "sent after -EIO");
}

#else /* !CONFIG_NFC_STACK_TAG_T2T */

ZTEST(rw_ndef, test_without_the_tag_layer_type_2_is_not_supported)
{
	size_t len = 0x1234U;

	/* rw.h: with CONFIG_NFC_STACK_TAG_T2T=n both calls return -ENOTSUP. */
	load_b2_with_message();
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOTSUP);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, buf, 3U), -ENOTSUP);
	zassert_equal(test_fake->exchanges, 0U);
	zassert_equal(len, 0x1234U);
}

#endif /* CONFIG_NFC_STACK_TAG_T2T */

ZTEST_SUITE(rw_ndef, NULL, NULL, test_before, NULL, NULL);
