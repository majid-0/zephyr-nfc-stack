/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Appendices B.1, B.2, sections
 *          2.3, 5.3, 6.1; NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) Tables 10, 16,
 *          29, 30, Appendices C, E; include/nfc_stack/rw.h ("NDEF calls", "The length of the
 *          message, and a part of it", nfcs_rw_ndef_len(), nfcs_rw_read_ndef_range())
 */

/*
 * nfcs_rw_ndef_len() and nfcs_rw_read_ndef_range() through the stack: the
 * fake backend serves the exchanges from the Type 2 and Type 4 tag models.
 * Built with and without CONFIG_NFC_STACK_TAG_T2T and _T4T.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "t2t_tag.h"
#include "t4t_tag.h"
#include "test_common.h"

#define UNTOUCHED 0xA5U
#define LEN_UNSET ((size_t)0x1234U)

/* rw.h "NDEF calls": an ISO-DEP target needs max_xfer >= 260, the longest Type 4 command. */
#define T4T_LONGEST_CMD 260U

/* rw.h: a Type 2 message is at most 2036 bytes (T2TOP 6.1 item 3, less T and a 3-byte L). */
#define DOC_T2T_MSG_MAX (255U * 8U - 1U - 3U)

static struct t2t_tag t2;
static __maybe_unused struct t2t_tag t2_pristine;
static struct t4t_tag t4;
static __maybe_unused struct t4t_tag t4_pristine;
static uint8_t buf[2100];
static size_t len;
static size_t msg_len;

/* Exchange number at which the stopper is released, and at which the target is lost; 0: never. */
static unsigned int stop_at;
static unsigned int lose_at;
static unsigned int seen;
static nfcs_exchange_fn inner_fn;
static K_SEM_DEFINE(range_stopper_go, 0, 1);

static int t2_fn(void *ctx, struct nfcs_xfer *xfer)
{
	return t2t_tag_exchange(ctx, xfer);
}

static int t4_fn(void *ctx, struct nfcs_xfer *xfer)
{
	return t4t_tag_exchange(ctx, xfer);
}

/* The tag behind the fake backend, as tests/core/src/test_rw_ndef.c's tag_xfer(). */
static int tag_xfer(void *ctx, struct nfcs_xfer *xfer)
{
	seen++;
	if (seen == stop_at) {
		k_sem_give(&range_stopper_go);
	}
	if (seen == lose_at) {
		return -ENOTCONN;
	}

	return inner_fn(ctx, xfer);
}

static void use_event(enum nfcs_protocol protocol, uint16_t max_xfer)
{
	static struct nfcs_backend_event evt[1];

	evt[0] = test_evt_activated[0];
	evt[0].target.protocol = protocol;
	evt[0].target.max_xfer = max_xfer;
	test_fake->events = evt;
	test_fake->event_count = 1U;
	test_fake->exchange_fn = tag_xfer;
	if (protocol == NFCS_PROTO_ISO_DEP) {
		inner_fn = t4_fn;
		test_fake->exchange_ctx = &t4;
	} else {
		inner_fn = t2_fn;
		test_fake->exchange_ctx = &t2;
	}
	stop_at = 0U;
	lose_at = 0U;
	seen = 0U;
	k_sem_reset(&range_stopper_go);
}

static void start_with(enum nfcs_protocol protocol, uint16_t max_xfer)
{
	struct nfcs_event event;

	use_event(protocol, max_xfer);
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
}

static int len_call(void)
{
	len = LEN_UNSET;

	return nfcs_rw_ndef_len(&test_stack, &len);
}

static int range_call(size_t offset, size_t cap)
{
	memset(buf, UNTOUCHED, sizeof(buf));
	len = LEN_UNSET;
	msg_len = LEN_UNSET;

	return nfcs_rw_read_ndef_range(&test_stack, offset, buf, cap, &len, &msg_len);
}

static void check_untouched(void)
{
	for (size_t k = 0U; k < sizeof(buf); k++) {
		zassert_equal(buf[k], UNTOUCHED, "byte %zu written", k);
	}
}

/* Figure 6 holding the 3-byte message D0h 00h 00h (T2TOP Appendices B.2, A). */
static void load_b2_with_message(void)
{
	t2t_tag_load_b2(&t2, NULL);
	t2.mem[27] = 0x03;
	t2.mem[28] = 0xD0;
	t2.mem[29] = 0x00;
	t2.mem[30] = 0x00;
	t2.mem[31] = 0xFE;
}

/* Every wrong argument of the two calls: -EINVAL, nothing sent, nothing written (rw.h). */
static void expect_einval_all(void)
{
	unsigned int before = test_fake->exchanges;

	len = LEN_UNSET;
	msg_len = LEN_UNSET;
	memset(buf, UNTOUCHED, sizeof(buf));
	zassert_equal(nfcs_rw_ndef_len(NULL, &len), -EINVAL);
	zassert_equal(nfcs_rw_ndef_len(&test_stack, NULL), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef_range(NULL, 0U, buf, 8U, &len, &msg_len), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef_range(&test_stack, 0U, NULL, 8U, &len, &msg_len), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef_range(&test_stack, 0U, buf, 8U, NULL, &msg_len), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef_range(&test_stack, 0U, buf, 0U, &len, &msg_len), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef_range(&test_stack, SIZE_MAX, buf, 0U, &len, NULL), -EINVAL);
	zassert_equal(test_fake->exchanges, before);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(msg_len, LEN_UNSET);
	check_untouched();
}

/* Well-formed calls get @p want with nothing sent, nothing written. */
static void expect_all(int want)
{
	unsigned int before = test_fake->exchanges;

	zassert_equal(len_call(), want);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(range_call(0U, 8U), want);
	zassert_equal(range_call(SIZE_MAX, 8U), want, "a huge offset is no argument error");
	memset(buf, UNTOUCHED, sizeof(buf));
	/* rw.h @param msg_len "or NULL": the same checks without it. */
	zassert_equal(nfcs_rw_read_ndef_range(&test_stack, 0U, buf, 8U, &len, NULL), want);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(msg_len, LEN_UNSET);
	check_untouched();
	zassert_equal(test_fake->exchanges, before, "sent before the checks passed");
}

ZTEST(rw_range, test_the_order_of_the_checks)
{
	/*
	 * rw.h "NDEF calls": arguments (-EINVAL), then a target
	 * (-ENOTCONN), then a tag layer for its protocol (-ENOTSUP), then for
	 * ISO-DEP max_xfer >= 260 (-ENOTSUP); only then is anything sent.
	 */
	load_b2_with_message();
	t4t_tag_load_b(&t4);
	expect_einval_all();
	/* Not started: the state does not allow the call (errors.h). */
	expect_all(-EBUSY);

	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	expect_einval_all();
	expect_all(-ENOTCONN);

	static const enum nfcs_protocol others[] = {NFCS_PROTO_T3T, NFCS_PROTO_T5T};

	for (size_t k = 0U; k < ARRAY_SIZE(others); k++) {
		test_before(NULL);
		start_with(others[k], T4T_LONGEST_CMD);
		expect_einval_all();
		expect_all(-ENOTSUP);
	}

	/* rw.h "NDEF calls" CHOSEN: max_xfer for the two new calls too, both sides of 260. */
	static const uint16_t limits[] = {0U, 13U, T4T_LONGEST_CMD - 1U};

	for (size_t k = 0U; k < ARRAY_SIZE(limits); k++) {
		test_before(NULL);
		start_with(NFCS_PROTO_ISO_DEP, limits[k]);
		expect_einval_all();
		expect_all(-ENOTSUP);
		zassert_equal(t4.exchanges, 0U, "max_xfer %u", limits[k]);
	}

	/* After a release: -ENOTCONN. */
	test_before(NULL);
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP));
	expect_einval_all();
	expect_all(-ENOTCONN);

	/* A stop that had finished before the call: -EBUSY, the stack is not started (rw.h). */
	test_before(NULL);
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_stop(&test_stack));
	expect_all(-EBUSY);
}

#ifdef CONFIG_NFC_STACK_TAG_T2T

ZTEST(rw_range, test_type_2_through_the_stack)
{
	load_b2_with_message();
	start_with(NFCS_PROTO_T2T, 64U);

	/* rw.h nfcs_rw_ndef_len(): 3, nothing for the message, no WRITE. */
	zassert_ok(len_call());
	zassert_equal(len, 3U);
	zassert_equal(test_fake->exchanges, t2.exchanges);
	zassert_equal(t2.writes, 0U);

	/* A byte range: message bytes 1 and 2 (T2TOP Appendix A message D0h 00h 00h). */
	t2t_tag_clear_log(&t2);
	zassert_ok(range_call(1U, 8U));
	zassert_equal(len, 2U);
	zassert_equal(msg_len, 3U);
	zassert_mem_equal(buf, ((uint8_t[]){0x00, 0x00}), 2);
	zassert_equal(buf[2], UNTOUCHED);
	zassert_mem_equal(t2.log[0].tx, ((uint8_t[]){0x30, 0x03}), 2);

	/* rw.h: cap below n: the first cap bytes, where nfcs_rw_read_ndef() is -EMSGSIZE. */
	zassert_ok(range_call(0U, 1U));
	zassert_equal(len, 1U);
	zassert_equal(buf[0], 0xD0);
	zassert_equal(buf[1], UNTOUCHED);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, 1U, &len), -EMSGSIZE);

	/* rw.h "Edges": offset n reads 0 bytes, offset past n is -EINVAL; *msg_len written. */
	zassert_ok(range_call(3U, 8U));
	zassert_equal(len, 0U);
	zassert_equal(msg_len, 3U);
	check_untouched();
	zassert_equal(range_call(4U, 8U), -EINVAL);
	zassert_equal(msg_len, 3U);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(range_call(SIZE_MAX, 8U), -EINVAL);
	zassert_equal(msg_len, 3U);
	check_untouched();

	/* rw.h @param msg_len "or NULL". */
	memset(buf, UNTOUCHED, sizeof(buf));
	zassert_ok(nfcs_rw_read_ndef_range(&test_stack, 0U, buf, 8U, &len, NULL));
	zassert_equal(len, 3U);
	zassert_mem_equal(buf, ((uint8_t[]){0xD0, 0x00, 0x00}), 3);
	zassert_ok(nfcs_rw_read_ndef_range(&test_stack, 3U, buf, 8U, &len, NULL));
	zassert_equal(len, 0U);
	zassert_equal(nfcs_rw_read_ndef_range(&test_stack, 4U, buf, 8U, &len, NULL), -EINVAL);

	/* rw.h: length 0 is -ENOENT for both calls, whatever the offset (Appendix B.1). */
	t2t_tag_load_b1(&t2);
	zassert_equal(len_call(), -ENOENT);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(range_call(0U, 8U), -ENOENT);
	zassert_equal(range_call(5U, 8U), -ENOENT);
	zassert_equal(msg_len, LEN_UNSET);
}

/* CC2 FFh on three sectors, the NDEF Message TLV at data index 0, L FFh and n (T2TOP 2.3). */
static uint8_t big_msg(size_t i)
{
	return (uint8_t)(0x5DU + i * 3U + (i >> 6));
}

static void load_big(uint16_t n)
{
	t2t_tag_init(&t2, 3U * T2T_TAG_SECTOR_BLOCKS);
	t2t_tag_set_cc(&t2, 0xE1, 0x10, 0xFF, 0x00);
	t2.mem[16] = 0x03;
	t2.mem[17] = 0xFF;
	t2.mem[18] = (uint8_t)(n >> 8);
	t2.mem[19] = (uint8_t)n;
	for (size_t i = 0U; i < n; i++) {
		t2.mem[20U + i] = big_msg(i);
	}
}

ZTEST(rw_range, test_type_2_full_range_is_the_full_read)
{
	static struct t2t_tag ref;

	/*
	 * rw.h nfcs_rw_read_ndef_range() "CHOSEN": offset 0 and cap >= n send
	 * the same commands, give the same bytes and code as nfcs_rw_read_ndef().
	 * The longest message, 2036 bytes, into sector 2.
	 */
	load_big(DOC_T2T_MSG_MAX);
	t2_pristine = t2;
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len));
	zassert_equal(len, DOC_T2T_MSG_MAX);
	ref = t2;

	t2 = t2_pristine;
	zassert_ok(range_call(0U, SIZE_MAX));
	zassert_equal(len, DOC_T2T_MSG_MAX);
	zassert_equal(msg_len, DOC_T2T_MSG_MAX);
	zassert_equal(t2.exchanges, ref.exchanges);
	for (unsigned int k = 0U; k < MIN(t2.exchanges, T2T_TAG_LOG_MAX); k++) {
		zassert_equal(t2.log[k].tx_len, ref.log[k].tx_len, "exchange %u", k);
		zassert_mem_equal(t2.log[k].tx, ref.log[k].tx, t2.log[k].tx_len, "exchange %u", k);
	}
	for (size_t i = 0U; i < DOC_T2T_MSG_MAX; i++) {
		zassert_equal(buf[i], big_msg(i), "byte %zu", i);
	}
	zassert_equal(t2.sector, 0U);

	/* The last byte alone; the length alone. */
	t2 = t2_pristine;
	zassert_ok(range_call(DOC_T2T_MSG_MAX - 1U, 1U));
	zassert_equal(buf[0], big_msg(DOC_T2T_MSG_MAX - 1U));
	zassert_equal(t2.sector, 0U);
	zassert_ok(len_call());
	zassert_equal(len, DOC_T2T_MSG_MAX);
}

ZTEST(rw_range, test_type_2_message_changed_between_calls)
{
	/*
	 * rw.h "CHOSEN: nothing is kept between calls"; a new length shows in
	 * *msg_len; a range now past the end is -EINVAL with *msg_len, one now
	 * at the end reads 0 bytes; no message: -ENOENT; a change of the same
	 * length is not seen.
	 */
	load_big(300U);
	start_with(NFCS_PROTO_T2T, 64U);
	zassert_ok(range_call(0U, 100U));
	zassert_equal(msg_len, 300U);

	/* Grows to 500. */
	t2.mem[18] = (uint8_t)(500U >> 8);
	t2.mem[19] = (uint8_t)500U;
	for (size_t i = 300U; i < 500U; i++) {
		t2.mem[20U + i] = big_msg(i);
	}
	zassert_ok(range_call(100U, 100U));
	zassert_equal(msg_len, 500U);
	zassert_equal(len, 100U);

	/* Shrinks to 50, below the caller's offset 200. */
	t2.mem[18] = 0U;
	t2.mem[19] = 50U;
	zassert_equal(range_call(200U, 100U), -EINVAL);
	zassert_equal(msg_len, 50U);
	check_untouched();
	/* The old reader's next offset 50 is now the end: 0 bytes. */
	zassert_ok(range_call(50U, 100U));
	zassert_equal(len, 0U);
	zassert_equal(msg_len, 50U);
	check_untouched();

	/* The same length, other bytes: read as they are now. */
	t2.mem[20U + 10U] ^= 0xFFU;
	zassert_ok(range_call(10U, 1U));
	zassert_equal(msg_len, 50U);
	zassert_equal(buf[0], (uint8_t)(big_msg(10U) ^ 0xFFU));

	/* Emptied. */
	t2.mem[19] = 0U;
	zassert_equal(range_call(0U, 100U), -ENOENT);
	zassert_equal(len_call(), -ENOENT);
}

#else /* !CONFIG_NFC_STACK_TAG_T2T */

ZTEST(rw_range, test_without_the_type_2_layer)
{
	/* rw.h: with CONFIG_NFC_STACK_TAG_T2T=n both calls are -ENOTSUP. */
	load_b2_with_message();
	start_with(NFCS_PROTO_T2T, 64U);
	expect_einval_all();
	expect_all(-ENOTSUP);
	zassert_equal(t2.exchanges, 0U);
}

#endif /* CONFIG_NFC_STACK_TAG_T2T */

#ifdef CONFIG_NFC_STACK_TAG_T4T

ZTEST(rw_range, test_type_4_through_the_stack)
{
	/* T4TOP Appendix C: the length after five exchanges; t4t.h range example. */
	t4t_tag_load_b(&t4);
	start_with(NFCS_PROTO_ISO_DEP, T4T_LONGEST_CMD);
	zassert_ok(len_call());
	zassert_equal(len, 3U);
	zassert_equal(t4.exchanges, 5U);
	zassert_equal(test_fake->exchanges, 5U);

	t4t_tag_clear_log(&t4);
	zassert_ok(range_call(1U, 8U));
	zassert_equal(len, 2U);
	zassert_equal(msg_len, 3U);
	zassert_mem_equal(buf, ((uint8_t[]){0x00, 0x00}), 2);
	zassert_equal(buf[2], UNTOUCHED);
	zassert_equal(t4.exchanges, 6U);
	zassert_true(t4t_log_is_read(&t4.log[5], 0x0003, 0x02));

	/* rw.h "Edges" and @param msg_len "or NULL". */
	zassert_ok(range_call(3U, 8U));
	zassert_equal(len, 0U);
	zassert_equal(msg_len, 3U);
	check_untouched();
	zassert_equal(range_call(4U, 8U), -EINVAL);
	zassert_equal(msg_len, 3U);
	check_untouched();
	zassert_ok(nfcs_rw_read_ndef_range(&test_stack, 2U, buf, 8U, &len, NULL));
	zassert_equal(len, 1U);

	/* NLEN 0: -ENOENT. */
	t4t_tag_set_nlen(&t4, 0U);
	zassert_equal(len_call(), -ENOENT);
	zassert_equal(range_call(0U, 8U), -ENOENT);
}

ZTEST(rw_range, test_type_4_a_message_too_long_for_the_full_read)
{
	struct t4t_cc_spec s = t4t_spec_b;

	/*
	 * rw.h: nfcs_rw_ndef_len() gives NLEN also when nfcs_rw_read_ndef()
	 * is -ENOTSUP; a range whose ReadBinary starts at or below 7FFFh is read
	 * (T4TOP Table 17), one above it is -ENOTSUP.
	 */
	s.mle = 255U;
	s.max_size = 0xFFFEU;
	t4t_tag_load(&t4, &s, 0U);
	t4t_tag_set_msg(&t4, NULL, 33000U);
	start_with(NFCS_PROTO_ISO_DEP, T4T_LONGEST_CMD);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &len), -ENOTSUP);
	zassert_ok(len_call());
	zassert_equal(len, 33000U);
	zassert_ok(range_call(32765U, 255U));
	zassert_equal(len, 235U);
	zassert_mem_equal(buf, &t4.ndef[2U + 32765U], 235U);
	zassert_equal(range_call(32766U, 1U), -ENOTSUP);
	zassert_equal(msg_len, LEN_UNSET);
}

#else /* !CONFIG_NFC_STACK_TAG_T4T */

ZTEST(rw_range, test_without_the_type_4_layer)
{
	/* rw.h: Type 4 needs CONFIG_NFC_STACK_TAG_T4T; -ENOTSUP. */
	t4t_tag_load_b(&t4);
	start_with(NFCS_PROTO_ISO_DEP, T4T_LONGEST_CMD);
	expect_einval_all();
	expect_all(-ENOTSUP);
	zassert_equal(t4.exchanges, 0U);
}

#endif /* CONFIG_NFC_STACK_TAG_T4T */

#if defined(CONFIG_NFC_STACK_TAG_T2T) || defined(CONFIG_NFC_STACK_TAG_T4T)

/*
 * Stops in mid-call, as tests/core/src/test_rw_ndef.c does them: the call
 * runs in a pump thread; a stopper thread of higher priority is released
 * from inside the n-th exchange; the stop runs to its end at once, or is
 * held in progress by the backend's gate until the call has returned.
 */
#define PUMP_STACK_SIZE    4096
#define STOPPER_STACK_SIZE 2048
#define PUMP_PRIO          K_PRIO_PREEMPT(4)
#define STOPPER_PRIO       K_PRIO_PREEMPT(2)

static K_THREAD_STACK_DEFINE(range_pump_stack, PUMP_STACK_SIZE);
static K_THREAD_STACK_DEFINE(range_stopper_stack, STOPPER_STACK_SIZE);
static struct k_thread range_pump_thread;
static struct k_thread range_stopper_thread;
static K_SEM_DEFINE(range_stop_gate, 0, 1);

static bool pump_len_call;
static size_t pump_offset;
static size_t pump_cap;
static int pump_start_ret;
static int pump_ret;
static int stopper_ret;

static void stopper(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	(void)k_sem_take(&range_stopper_go, K_FOREVER);
	stopper_ret = nfcs_stop(&test_stack);
}

static void pump(void *p1, void *p2, void *p3)
{
	struct nfcs_event event;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	pump_start_ret = nfcs_start(&test_stack, &test_poll_a);
	if (pump_start_ret == 0) {
		pump_start_ret = nfcs_process(&test_stack, &event, K_MSEC(10));
	}
	if (pump_start_ret != 0) {
		return;
	}
	if (pump_len_call) {
		pump_ret = nfcs_rw_ndef_len(&test_stack, &len);
	} else {
		pump_ret = nfcs_rw_read_ndef_range(&test_stack, pump_offset, buf, pump_cap, &len,
						   &msg_len);
	}
}

static void run_stopped(enum nfcs_protocol protocol, unsigned int n, bool hold, bool lose)
{
	test_before(NULL);
	t2 = t2_pristine;
	t4 = t4_pristine;
	use_event(protocol, (protocol == NFCS_PROTO_ISO_DEP) ? T4T_LONGEST_CMD : 64U);
	k_sem_reset(&range_stop_gate);
	test_fake->stop_gate = hold ? &range_stop_gate : NULL;
	stop_at = n;
	lose_at = lose ? n : 0U;
	pump_ret = 1;
	stopper_ret = 1;
	len = LEN_UNSET;
	msg_len = LEN_UNSET;
	memset(buf, UNTOUCHED, sizeof(buf));

	k_thread_create(&range_stopper_thread, range_stopper_stack,
			K_THREAD_STACK_SIZEOF(range_stopper_stack), stopper, NULL, NULL, NULL,
			STOPPER_PRIO, 0, K_NO_WAIT);
	k_thread_create(&range_pump_thread, range_pump_stack,
			K_THREAD_STACK_SIZEOF(range_pump_stack), pump, NULL, NULL, NULL, PUMP_PRIO,
			0, K_NO_WAIT);

	zassert_equal(k_thread_join(&range_pump_thread, K_SECONDS(5)), 0, "the pump did not end");
	zassert_equal(pump_start_ret, 0);
	if ((n == 0U) || (seen < n)) {
		k_sem_give(&range_stopper_go);
	}
	if (hold) {
		zassert_equal(test_fake->stops, 0U, "n %u: stop completed too early", n);
		k_sem_give(&range_stop_gate);
	}
	zassert_equal(k_thread_join(&range_stopper_thread, K_SECONDS(5)), 0,
		      "the stopper did not end");
	zassert_equal(stopper_ret, 0);
	zassert_equal(test_fake->stops, 1U);
	test_fake->stop_gate = NULL;
}

/* a stop at every exchange of both calls on @p protocol. */
static void stop_everywhere(enum nfcs_protocol protocol, size_t offset, size_t cap, size_t m,
			    const uint8_t *want)
{
	for (int which = 0; which < 2; which++) {
		unsigned int total;

		pump_len_call = (which == 0);
		pump_offset = offset;
		pump_cap = cap;
		run_stopped(protocol, 0U, false, false);
		zassert_ok(pump_ret);
		total = seen;
		/* The length of load_big() is in READ 03h; the range takes more READs. */
		zassert_true(total >= (pump_len_call ? 1U : 3U), "%u exchanges", total);

		for (unsigned int n = 1U; n <= total; n++) {
			for (int hold = 0; hold <= 1; hold++) {
				run_stopped(protocol, n, hold != 0, false);
				if (n == total) {
					/* rw.h -ECANCELED: the last exchange ran to its end: 0. */
					zassert_equal(pump_ret, 0, "last, hold %d: %d", hold,
						      pump_ret);
					continue;
				}
				zassert_equal(
					pump_ret, -ECANCELED, "%s, exchange %u of %u, hold %d: %d",
					pump_len_call ? "len" : "range", n, total, hold, pump_ret);
				zassert_equal(test_fake->exchanges, n);
				zassert_equal(len, LEN_UNSET, "*len written on 0 only");
				zassert_equal(msg_len, LEN_UNSET, "*msg_len written on 0 only");
				for (size_t k = m; k < sizeof(buf); k++) {
					zassert_equal(buf[k], UNTOUCHED, "byte %zu", k);
				}
			}
		}

		/* The backend loses the target on the exchange the stop comes in: -ENOTCONN. */
		for (unsigned int n = 1U; n <= total; n++) {
			run_stopped(protocol, n, false, true);
			zassert_equal(pump_ret, -ENOTCONN, "exchange %u: %d", n, pump_ret);
		}

		if (!pump_len_call) {
			run_stopped(protocol, 0U, false, false);
			zassert_equal(len, m);
			zassert_mem_equal(buf, want, m);
		}
	}
}

#endif /* CONFIG_NFC_STACK_TAG_T2T || CONFIG_NFC_STACK_TAG_T4T */

#ifdef CONFIG_NFC_STACK_TAG_T2T

ZTEST(rw_range, test_type_2_a_stop_at_every_exchange)
{
	static uint8_t want[150];

	/* 400 bytes: detection, then READs for bytes 100 to 249. */
	load_big(400U);
	t2_pristine = t2;
	for (size_t i = 0U; i < sizeof(want); i++) {
		want[i] = big_msg(100U + i);
	}
	stop_everywhere(NFCS_PROTO_T2T, 100U, sizeof(want), sizeof(want), want);
}

#endif /* CONFIG_NFC_STACK_TAG_T2T */

#ifdef CONFIG_NFC_STACK_TAG_T4T

ZTEST(rw_range, test_type_4_a_stop_at_every_exchange)
{
	struct t4t_cc_spec s = t4t_spec_b;
	static uint8_t want[40];

	/* MLe 15: 40 bytes from offset 5 in three ReadBinary commands after detection. */
	s.mle = 15U;
	s.max_size = 100U;
	t4t_tag_load(&t4, &s, 0U);
	t4t_tag_set_msg(&t4, NULL, 60U);
	t4_pristine = t4;
	memcpy(want, &t4.ndef[2U + 5U], sizeof(want));
	stop_everywhere(NFCS_PROTO_ISO_DEP, 5U, sizeof(want), sizeof(want), want);
}

#endif /* CONFIG_NFC_STACK_TAG_T4T */

ZTEST_SUITE(rw_range, NULL, NULL, test_before, NULL, NULL);
