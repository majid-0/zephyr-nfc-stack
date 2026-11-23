/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 4.2.1, 5.1.2.1,
 *          5.4.3, 5.5.1, 5.5.7, Tables 10, 17, 24, 25, 29, 30, Appendices C, E;
 *          NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Appendix B.2;
 *          include/nfc_stack/rw.h, subsys/nfc_stack/tag/t4t.h (the codes of the calls)
 */

/*
 * nfcs_rw_read_ndef() and nfcs_rw_write_ndef() on an ISO-DEP target: the
 * fake backend serves the exchanges from the Type 4 tag model. Built with
 * and without CONFIG_NFC_STACK_TAG_T4T.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "t2t_tag.h"
#include "t4t_tag.h"
#include "test_common.h"

/* Every UpdateBinary fits: 5 + 255 bytes (T4TOP Tables 24, 25, with a short Lc). */
#define ISO_DEP_MAX_XFER 300U

#define UNTOUCHED 0xA5U
#define LEN_UNSET 0x1234U

static struct t4t_tag t4;
static uint8_t buf[600];
static uint8_t msg[100];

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
static int t4_xfer(void *ctx, struct nfcs_xfer *xfer)
{
	seen++;
	if (seen == stop_at) {
		k_sem_give(&stopper_go);
	}
	if (seen == lose_at) {
		return -ENOTCONN;
	}

	return t4t_tag_exchange(ctx, xfer);
}

static void use_event(enum nfcs_protocol protocol, uint16_t max_xfer)
{
	static struct nfcs_backend_event evt[1];

	evt[0] = test_evt_activated[0];
	evt[0].target.protocol = protocol;
	evt[0].target.max_xfer = max_xfer;
	test_fake->events = evt;
	test_fake->event_count = 1U;
	test_fake->exchange_fn = t4_xfer;
	test_fake->exchange_ctx = &t4;
	stop_at = 0U;
	lose_at = 0U;
	seen = 0U;
	k_sem_reset(&stopper_go);
}

static void start_iso_dep(uint16_t max_xfer)
{
	struct nfcs_event event;

	use_event(NFCS_PROTO_ISO_DEP, max_xfer);
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);
	zassert_equal(event.type, NFCS_EVT_TARGET_FOUND);
	zassert_equal(event.target->protocol, NFCS_PROTO_ISO_DEP);
}

static int read_ndef(size_t cap, size_t *len)
{
	memset(buf, UNTOUCHED, sizeof(buf));
	*len = LEN_UNSET;

	return nfcs_rw_read_ndef(&test_stack, buf, cap, len);
}

#ifdef CONFIG_NFC_STACK_TAG_T4T

static struct t4t_tag t4_pristine;

/* A tag with MLe 15, MLc 15, a file of 100 bytes, holding @p n bytes. */
static void load_small_pieces(size_t n)
{
	struct t4t_cc_spec s = t4t_spec_b;

	s.mle = 15U;
	s.mlc = 15U;
	s.max_size = 100U;
	t4t_tag_load(&t4, &s, 0U);
	t4t_tag_set_msg(&t4, NULL, n);
	for (size_t k = 0U; k < sizeof(msg); k++) {
		msg[k] = (uint8_t)(0x40U + k);
	}
}

ZTEST(rw_ndef_t4t, test_read_from_a_type_4_tag)
{
	size_t len;

	/* T4TOP Appendices C, E.1, E.2: six exchanges, the message D0 00 00 (Table 30). */
	t4t_tag_load_b(&t4);
	start_iso_dep(ISO_DEP_MAX_XFER);
	zassert_ok(read_ndef(sizeof(buf), &len));
	zassert_equal(len, 3U);
	zassert_mem_equal(buf, ((uint8_t[]){0xD0, 0x00, 0x00}), 3);
	zassert_equal(buf[3], UNTOUCHED);
	zassert_equal(test_fake->exchanges, 6U);
	zassert_equal(t4.exchanges, 6U);
	zassert_true(t4t_log_is_select_app(&t4.log[0]));
	zassert_true(t4t_log_is_read(&t4.log[5], 0x0002, 0x03));

	/*
	 * t4t.h "Exchanges", each checked as nfcs_rw_exchange() checks it (rw.h):
	 * flags 0, 5000 ms, rx_cap.
	 */
	for (unsigned int k = 0U; k < t4.exchanges; k++) {
		zassert_equal(t4.log[k].flags, 0U);
		zassert_true(K_TIMEOUT_EQ(t4.log[k].timeout, K_MSEC(5000)));
	}
	zassert_equal(t4.log[0].rx_cap, 258U);
	zassert_equal(t4.log[5].rx_cap, 5U);

	/* rw.h: -EMSGSIZE with *len set and msg unchanged. */
	zassert_equal(read_ndef(2U, &len), -EMSGSIZE);
	zassert_equal(len, 3U);
	zassert_equal(buf[0], UNTOUCHED);

	/* rw.h Type 4 -ENOENT: NLEN 0. */
	t4t_tag_set_nlen(&t4, 0U);
	zassert_equal(read_ndef(sizeof(buf), &len), -ENOENT);
	zassert_equal(len, LEN_UNSET);
}

ZTEST(rw_ndef_t4t, test_write_to_a_type_4_tag)
{
	size_t len;
	unsigned int before;

	/* MLc 15: a 40-byte message in three pieces, after NLEN 0000h and before NLEN. */
	load_small_pieces(60U);
	t4_pristine = t4;
	start_iso_dep(ISO_DEP_MAX_XFER);
	zassert_ok(nfcs_rw_write_ndef(&test_stack, msg, 40U));
	zassert_equal(t4.updates, 5U);
	zassert_equal(test_fake->exchanges, t4.exchanges);
	zassert_equal(t4.exchanges, 10U);

	zassert_ok(read_ndef(sizeof(buf), &len));
	zassert_equal(len, 40U);
	zassert_mem_equal(buf, msg, 40U);
	/* rw.h: the bytes of the NDEF file after the message keep their old content. */
	zassert_mem_equal(&t4.ndef[42], &t4_pristine.ndef[42], 100U - 42U);

	/* rw.h Type 4 -EACCES: write access not 00h, the tag unchanged, no UpdateBinary sent. */
	t4.cc[14] = 0xFF;
	before = t4.updates;
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -EACCES);
	zassert_equal(t4.updates, before);
	zassert_equal(t4t_tag_nlen(&t4), 40U);
}

ZTEST(rw_ndef_t4t, test_the_codes_of_rw_h_for_a_type_4_tag)
{
	size_t len;

	start_iso_dep(ISO_DEP_MAX_XFER);

	/* -ENOENT: no NDEF Tag Application of mapping 2.x; read access not 00h. */
	t4t_tag_load_b(&t4);
	t4.app_present = false;
	zassert_equal(read_ndef(sizeof(buf), &len), -ENOENT);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -ENOENT);
	t4t_tag_load_b(&t4);
	t4.cc[13] = 0x80;
	zassert_equal(read_ndef(sizeof(buf), &len), -ENOENT);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -ENOENT);

	/* -ENOTSUP: mapping major version not 2; MLc 1 for a write. */
	t4t_tag_load_b(&t4);
	t4.cc[2] = 0x30;
	zassert_equal(read_ndef(sizeof(buf), &len), -ENOTSUP);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -ENOTSUP);
	t4t_tag_load_b(&t4);
	sys_put_be16(1U, &t4.cc[5]);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -ENOTSUP);
	zassert_equal(t4.updates, 0U);

	/* -ENOSPC: 49 bytes in a file of 50 (T4TOP Table 29). */
	t4t_tag_load_b(&t4);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 49U), -ENOSPC);
	zassert_equal(t4.updates, 0U);

	/* -EPROTO: the CC file select refused. */
	t4t_tag_load_b(&t4);
	t4.cc_present = false;
	zassert_equal(read_ndef(sizeof(buf), &len), -EPROTO);

	/* -EACCES: the second UpdateBinary refused: the old message is gone, NLEN 0000h. */
	t4t_tag_load_b(&t4);
	t4.fault = (struct t4t_fault){
		.at = 2, .on = T4T_ON_UPDATE, .kind = T4T_FAULT_SW, .sw = 0x6A82};
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -EACCES);
	zassert_equal(t4t_tag_nlen(&t4), 0U);

	/* An exchange error comes through unchanged. */
	t4t_tag_load_b(&t4);
	t4.fault = (struct t4t_fault){
		.at = 6, .on = T4T_ON_ANY, .kind = T4T_FAULT_ERRNO, .ret = -EBADMSG};
	zassert_equal(read_ndef(sizeof(buf), &len), -EBADMSG);
}

/* The longest command the layer sends: UpdateBinary with 255 data bytes (T4TOP Tables 24, 25). */
#define T4T_LONGEST_CMD 260U

/* A message of up to 32896 bytes: one past the longest the layer can address (t4t.h). */
static uint8_t long_msg[32896];

static void fill_long_msg(void)
{
	for (size_t k = 0U; k < sizeof(long_msg); k++) {
		long_msg[k] = (uint8_t)(0x5AU ^ k ^ (k >> 8));
	}
}

/* True when the tag's CC and NDEF file hold what @p before held. */
static bool same_tag(const struct t4t_tag *before)
{
	return (memcmp(t4.cc, before->cc, sizeof(t4.cc)) == 0) &&
	       (memcmp(t4.ndef, before->ndef, sizeof(t4.ndef)) == 0);
}

ZTEST(rw_ndef_t4t, test_a_target_that_takes_fewer_than_260_bytes)
{
	/*
	 * t4t.h "Exchanges": rw.c returns -ENOTSUP for an ISO-DEP target whose
	 * max_xfer is below NFCS_T4T_BUF_LEN, 260 bytes, the longest
	 * UpdateBinary, before the tag layer is called: both calls, nothing
	 * sent, the tag unchanged. 12 and 13 are both sides of the application
	 * select (13 bytes, T4TOP Table 10); before, 12 gave -EPROTO for the
	 * select and a limit between 13 and 259 cleared NLEN and then failed
	 * with -EMSGSIZE.
	 */
	static const uint16_t limits[] = {0U, 12U, 13U, T4T_LONGEST_CMD - 1U};
	size_t len;

	for (size_t k = 0U; k < ARRAY_SIZE(limits); k++) {
		test_before(NULL);
		t4t_tag_load_b(&t4);
		t4_pristine = t4;
		start_iso_dep(limits[k]);

		zassert_equal(read_ndef(sizeof(buf), &len), -ENOTSUP, "max_xfer %u", limits[k]);
		zassert_equal(len, LEN_UNSET, "max_xfer %u", limits[k]);
		for (size_t b = 0U; b < sizeof(buf); b++) {
			zassert_equal(buf[b], UNTOUCHED, "max_xfer %u: byte %zu", limits[k], b);
		}
		zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -ENOTSUP, "max_xfer %u",
			      limits[k]);

		zassert_equal(test_fake->exchanges, 0U, "max_xfer %u", limits[k]);
		zassert_equal(t4.exchanges, 0U, "max_xfer %u", limits[k]);
		zassert_true(same_tag(&t4_pristine), "max_xfer %u: tag changed", limits[k]);
	}
}

ZTEST(rw_ndef_t4t, test_a_target_that_takes_260_bytes_or_more)
{
	/*
	 * MLe and MLc 255, a 300-byte message: pieces of 255 and 45 bytes, so
	 * the write sends a 260-byte UpdateBinary (T4TOP Tables 24, 25) and the
	 * read a ReadBinary of 255 bytes. Both work at max_xfer 260 and 512.
	 */
	static const uint16_t limits[] = {T4T_LONGEST_CMD, 512U};
	struct t4t_cc_spec s = t4t_spec_b;
	size_t len;

	s.mle = 255U;
	s.mlc = 255U;
	s.max_size = 400U;
	fill_long_msg();

	for (size_t k = 0U; k < ARRAY_SIZE(limits); k++) {
		size_t longest = 0U;

		test_before(NULL);
		t4t_tag_load(&t4, &s, 0U);
		t4t_tag_set_msg(&t4, NULL, 50U);
		start_iso_dep(limits[k]);

		zassert_ok(nfcs_rw_write_ndef(&test_stack, long_msg, 300U), "max_xfer %u",
			   limits[k]);
		/* t4t.h: detection, NLEN 0000h, two pieces, NLEN. */
		zassert_equal(t4.exchanges, 9U);
		zassert_equal(t4.updates, 4U);
		for (unsigned int e = 0U; e < t4.exchanges; e++) {
			longest = MAX(longest, t4.log[e].tx_len);
		}
		zassert_equal(longest, T4T_LONGEST_CMD, "max_xfer %u", limits[k]);
		zassert_equal(t4t_tag_nlen(&t4), 300U);
		zassert_mem_equal(&t4.ndef[2], long_msg, 300U);

		zassert_ok(read_ndef(sizeof(buf), &len), "max_xfer %u", limits[k]);
		zassert_equal(len, 300U);
		zassert_mem_equal(buf, long_msg, 300U);
		zassert_equal(t4.buf_overlaps, 0U);
	}
}

ZTEST(rw_ndef_t4t, test_rfu_and_proprietary_write_access)
{
	/*
	 * T4TOP 3.0 section 5.1.2.1: write access 01h to 7Fh RFU, 80h to FEh
	 * proprietary. With read access 00h and NLEN not 0000h such a tag is
	 * READ-ONLY (RQ_T4T_NDA_013), and the first NOTE of section 5.1.2.1
	 * has its message read. rw.h: it is read, and a write is refused with
	 * -EACCES before any UpdateBinary (RQ_T4T_NDA_058 item 2), the tag
	 * unchanged. The model does not enforce write access here, so
	 * the refusal is the stack's.
	 */
	static const uint8_t values[] = {0x01U, 0x7FU, 0x80U, 0xFEU};
	size_t len;

	for (size_t k = 0U; k < ARRAY_SIZE(values); k++) {
		test_before(NULL);
		t4t_tag_load_b(&t4);
		t4.cc[14] = values[k];
		t4.write_access_enforced = false;
		t4_pristine = t4;
		start_iso_dep(ISO_DEP_MAX_XFER);

		zassert_ok(read_ndef(sizeof(buf), &len), "write access %02x", values[k]);
		zassert_equal(len, 3U);
		zassert_mem_equal(buf, ((uint8_t[]){0xD0, 0x00, 0x00}), 3);
		zassert_equal(t4.exchanges, 6U);

		zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -EACCES,
			      "write access %02x", values[k]);
		zassert_equal(t4.updates, 0U, "write access %02x", values[k]);
		zassert_true(same_tag(&t4_pristine), "write access %02x", values[k]);
	}
}

ZTEST(rw_ndef_t4t, test_a_message_past_offset_7fffh)
{
	/*
	 * T4TOP Tables 17 and 25: offsets up to 7FFFh. With pieces of 255
	 * bytes the longest message is 32895 bytes, its last piece at 7F82h
	 * (t4t.h nfcs_t4t_pieces()); 32896 bytes would need a piece at 8081h.
	 * rw.h: -ENOTSUP, the tag unchanged, nothing sent after detection.
	 */
	struct t4t_cc_spec s = t4t_spec_b;
	size_t len = LEN_UNSET;

	s.mle = 255U;
	s.mlc = 255U;
	s.max_size = 0xFFFEU;
	fill_long_msg();

	/* Read: NLEN 32896, then 32895. */
	t4t_tag_load(&t4, &s, 0U);
	t4t_tag_set_msg(&t4, NULL, sizeof(long_msg));
	t4_pristine = t4;
	start_iso_dep(ISO_DEP_MAX_XFER);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, long_msg, sizeof(long_msg), &len), -ENOTSUP);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(t4.exchanges, 5U);

	t4t_tag_set_nlen(&t4, sizeof(long_msg) - 1U);
	t4t_tag_clear_log(&t4);
	zassert_ok(nfcs_rw_read_ndef(&test_stack, long_msg, sizeof(long_msg), &len));
	zassert_equal(len, sizeof(long_msg) - 1U);
	zassert_mem_equal(long_msg, &t4.ndef[2], len);
	zassert_equal(t4.exchanges, 5U + 129U);

	/* Write: 32896 bytes refused, 32895 written. */
	fill_long_msg();
	t4 = t4_pristine;
	t4t_tag_clear_log(&t4);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, long_msg, sizeof(long_msg)), -ENOTSUP);
	zassert_equal(t4.exchanges, 5U);
	zassert_equal(t4.updates, 0U);
	zassert_true(same_tag(&t4_pristine));

	t4t_tag_clear_log(&t4);
	zassert_ok(nfcs_rw_write_ndef(&test_stack, long_msg, sizeof(long_msg) - 1U));
	zassert_equal(t4.updates, 2U + 129U);
	zassert_equal(t4t_tag_nlen(&t4), sizeof(long_msg) - 1U);
	zassert_mem_equal(&t4.ndef[2], long_msg, sizeof(long_msg) - 1U);
}

#ifdef CONFIG_NFC_STACK_TAG_T2T

static struct t2t_tag t2;

static int t2_xfer(void *ctx, struct nfcs_xfer *xfer)
{
	return t2t_tag_exchange(ctx, xfer);
}

ZTEST(rw_ndef_t4t, test_a_type_2_target_still_goes_to_the_type_2_layer)
{
	struct nfcs_event event;
	size_t len;

	/* T2TOP Figure 6 holding D0h 00h 00h, as tests/core/src/test_rw_ndef.c loads it. */
	t2t_tag_load_b2(&t2, NULL);
	t2.mem[27] = 0x03;
	t2.mem[28] = 0xD0;
	t2.mem[29] = 0x00;
	t2.mem[30] = 0x00;
	t2.mem[31] = 0xFE;
	t4t_tag_load_b(&t4);

	use_event(NFCS_PROTO_T2T, 64U);
	test_fake->exchange_fn = t2_xfer;
	test_fake->exchange_ctx = &t2;
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_process(&test_stack, &event, K_MSEC(10)), 0);

	zassert_ok(read_ndef(sizeof(buf), &len));
	zassert_equal(len, 3U);
	/* T2TOP READ of block 3 first, never a Type 4 select. */
	zassert_mem_equal(t2.log[0].tx, ((uint8_t[]){0x30, 0x03}), 2);
	zassert_equal(t2.bad_cmds, 0U);
	zassert_equal(t4.exchanges, 0U);
}

#endif /* CONFIG_NFC_STACK_TAG_T2T */

/*
 * Stops in mid-sequence, as tests/core/src/test_rw_ndef.c does them for Type
 * 2: the NDEF call runs in a pump thread that can be pre-empted; a stopper
 * thread of higher priority is released from inside the n-th exchange.
 * Either the stop runs to its end as soon as that exchange leaves the
 * backend, or the backend's stop() is held by a gate until the NDEF call has
 * returned; in both the next exchange is the first to see the stop. The
 * fake backend does not end an exchange under way (rw.h: on a Type 4 tag
 * that is the backend's to say), so a stop during the last exchange leaves
 * the call's result as it would have been.
 */
#define PUMP_STACK_SIZE    4096
#define STOPPER_STACK_SIZE 2048
#define PUMP_PRIO          K_PRIO_PREEMPT(4)
#define STOPPER_PRIO       K_PRIO_PREEMPT(2)

static K_THREAD_STACK_DEFINE(pump_stack, PUMP_STACK_SIZE);
static K_THREAD_STACK_DEFINE(stopper_stack, STOPPER_STACK_SIZE);
static struct k_thread pump_thread;
static struct k_thread stopper_thread;
static K_SEM_DEFINE(stop_gate, 0, 1);

static bool pump_write;
static int pump_start_ret;
static int pump_ret;
static size_t pump_len;
static int stopper_ret;

#define STOP_MSG_LEN 40U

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

	pump_start_ret = nfcs_start(&test_stack, &test_poll_a);
	if (pump_start_ret == 0) {
		pump_start_ret = nfcs_process(&test_stack, &event, K_MSEC(10));
	}
	if (pump_start_ret != 0) {
		return;
	}

	if (pump_write) {
		pump_ret = nfcs_rw_write_ndef(&test_stack, msg, STOP_MSG_LEN);
	} else {
		pump_ret = nfcs_rw_read_ndef(&test_stack, buf, sizeof(buf), &pump_len);
	}
}

/* Run one call with the stop released at exchange @p n; @p hold keeps stop() in progress; @p lose
 * has the backend report the target lost on that same exchange.
 */
static void run_stopped(bool write, unsigned int n, bool hold, bool lose)
{
	test_before(NULL);
	t4 = t4_pristine;
	use_event(NFCS_PROTO_ISO_DEP, ISO_DEP_MAX_XFER);
	k_sem_reset(&stop_gate);
	test_fake->stop_gate = hold ? &stop_gate : NULL;
	stop_at = n;
	lose_at = lose ? n : 0U;
	pump_write = write;
	pump_ret = 1;
	pump_len = LEN_UNSET;
	stopper_ret = 1;
	memset(buf, UNTOUCHED, sizeof(buf));

	k_thread_create(&stopper_thread, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack),
			stopper, NULL, NULL, NULL, STOPPER_PRIO, 0, K_NO_WAIT);
	k_thread_create(&pump_thread, pump_stack, K_THREAD_STACK_SIZEOF(pump_stack), pump, NULL,
			NULL, NULL, PUMP_PRIO, 0, K_NO_WAIT);

	zassert_equal(k_thread_join(&pump_thread, K_SECONDS(5)), 0, "the pump did not end");
	zassert_equal(pump_start_ret, 0);
	if ((n == 0U) || (seen < n)) {
		/* The stop was not released by an exchange: stop after the call. */
		k_sem_give(&stopper_go);
	}
	if (hold) {
		zassert_equal(test_fake->stops, 0U, "n %u: stop completed too early", n);
		k_sem_give(&stop_gate);
	}
	zassert_equal(k_thread_join(&stopper_thread, K_SECONDS(5)), 0, "the stopper did not end");
	zassert_equal(stopper_ret, 0);
	zassert_equal(test_fake->stops, 1U);
	zassert_equal(test_fake->stops_while_busy, 0U);
	test_fake->stop_gate = NULL;
}

static unsigned int updates_in_first(const struct t4t_tag *tg, unsigned int n)
{
	unsigned int u = 0U;

	for (unsigned int k = 0U; (k < n) && (k < tg->exchanges); k++) {
		u += (tg->log[k].kind == T4T_CMD_UPDATE) ? 1U : 0U;
	}

	return u;
}

ZTEST(rw_ndef_t4t, test_a_stop_at_every_exchange_of_a_write)
{
	static struct t4t_tag clean;
	unsigned int total;

	/* A 20-byte message replaced by 40 bytes, MLc 15: 5 + 2 + 3 exchanges. */
	load_small_pieces(20U);
	t4_pristine = t4;
	run_stopped(true, 0U, false, false);
	zassert_ok(pump_ret);
	clean = t4;
	total = clean.exchanges;
	zassert_equal(total, 10U);

	for (unsigned int n = 1U; n <= total; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			run_stopped(true, n, hold != 0, false);

			if (n == total) {
				/* The last exchange ran to its end: 0, the write complete. */
				zassert_equal(pump_ret, 0, "last exchange, hold %d: %d", hold,
					      pump_ret);
				zassert_mem_equal(t4.ndef, clean.ndef, sizeof(t4.ndef));
				continue;
			}

			/* rw.h: -ECANCELED, whether the stop is still running or finished. */
			zassert_equal(pump_ret, -ECANCELED, "exchange %u of %u, hold %d: %d", n,
				      total, hold, pump_ret);
			zassert_equal(t4.exchanges, n, "exchange %u, hold %d", n, hold);
			zassert_equal(test_fake->exchanges, n);

			if (updates_in_first(&clean, n) == 0U) {
				/* rw.h: before the first UpdateBinary nothing was written. */
				zassert_mem_equal(t4.ndef, t4_pristine.ndef, sizeof(t4.ndef),
						  "exchange %u, hold %d: tag changed", n, hold);
			} else {
				/* rw.h: the old message is gone, NLEN 0000h. */
				zassert_equal(t4t_tag_nlen(&t4), 0U, "exchange %u, hold %d", n,
					      hold);
			}
		}
	}
}

ZTEST(rw_ndef_t4t, test_a_stop_at_every_exchange_of_a_read)
{
	unsigned int total;

	/* 40 bytes, MLe 15: 5 + 3 exchanges. */
	load_small_pieces(40U);
	t4_pristine = t4;
	run_stopped(false, 0U, false, false);
	zassert_ok(pump_ret);
	zassert_equal(pump_len, 40U);
	total = t4.exchanges;
	zassert_equal(total, 8U);

	for (int hold = 0; hold <= 1; hold++) {
		run_stopped(false, total, hold != 0, false);
		zassert_equal(pump_ret, 0, "last exchange, hold %d: %d", hold, pump_ret);
		zassert_equal(pump_len, 40U);
		zassert_mem_equal(buf, &t4_pristine.ndef[2], 40U);
	}

	for (unsigned int n = 1U; n < total; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			run_stopped(false, n, hold != 0, false);
			zassert_equal(pump_ret, -ECANCELED, "exchange %u of %u, hold %d: %d", n,
				      total, hold, pump_ret);
			zassert_equal(t4.exchanges, n);
			zassert_equal(pump_len, LEN_UNSET,
				      "rw.h: *len written on 0, -EMSGSIZE only");
			zassert_mem_equal(t4.ndef, t4_pristine.ndef, sizeof(t4.ndef),
					  "a read wrote");
			for (size_t k = 40U; k < sizeof(buf); k++) {
				zassert_equal(buf[k], UNTOUCHED, "exchange %u: byte %zu", n, k);
			}
		}
	}
}

ZTEST(rw_ndef_t4t, test_a_target_lost_on_the_exchange_a_stop_comes_in)
{
	static struct t4t_tag clean;
	unsigned int total;

	/*
	 * rw.h: -ENOTCONN when the backend lost the target during the call.
	 * The backend reports it on the very exchange during which another
	 * thread stops the stack: its -ENOTCONN is passed on unchanged, not
	 * turned into -ECANCELED, at every exchange, with the stop finished or
	 * still in progress when the call returns.
	 */
	load_small_pieces(20U);
	t4_pristine = t4;
	run_stopped(true, 0U, false, false);
	zassert_ok(pump_ret);
	clean = t4;
	total = clean.exchanges;
	zassert_equal(total, 10U);

	for (unsigned int n = 1U; n <= total; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			run_stopped(true, n, hold != 0, true);
			zassert_equal(pump_ret, -ENOTCONN, "write, exchange %u, hold %d: %d", n,
				      hold, pump_ret);
			zassert_equal(test_fake->exchanges, n, "write, exchange %u", n);
			zassert_equal(t4.exchanges, n - 1U, "write, exchange %u", n);
			if (updates_in_first(&clean, n - 1U) == 0U) {
				/* rw.h: before the first UpdateBinary nothing was written. */
				zassert_mem_equal(t4.ndef, t4_pristine.ndef, sizeof(t4.ndef),
						  "write, exchange %u, hold %d", n, hold);
			} else {
				/* rw.h: the old message is gone, NLEN 0000h. */
				zassert_equal(t4t_tag_nlen(&t4), 0U, "write, exchange %u, hold %d",
					      n, hold);
			}
		}
	}

	/* A read, 5 + 3 exchanges: -ENOTCONN, *len not written, the tag unchanged. */
	load_small_pieces(40U);
	t4_pristine = t4;
	for (unsigned int n = 1U; n <= 8U; n++) {
		for (int hold = 0; hold <= 1; hold++) {
			run_stopped(false, n, hold != 0, true);
			zassert_equal(pump_ret, -ENOTCONN, "read, exchange %u, hold %d: %d", n,
				      hold, pump_ret);
			zassert_equal(test_fake->exchanges, n, "read, exchange %u", n);
			zassert_equal(pump_len, LEN_UNSET, "read, exchange %u", n);
			zassert_mem_equal(t4.ndef, t4_pristine.ndef, sizeof(t4.ndef));
		}
	}
}

ZTEST(rw_ndef_t4t, test_a_backend_that_loses_the_target_in_mid_write)
{
	static struct t4t_tag clean;
	unsigned int total;

	load_small_pieces(20U);
	t4_pristine = t4;
	start_iso_dep(ISO_DEP_MAX_XFER);
	zassert_ok(nfcs_rw_write_ndef(&test_stack, msg, STOP_MSG_LEN));
	clean = t4;
	total = clean.exchanges;

	/* rw.h: -ENOTCONN, the backend lost the target during the call; the tag may be changed. */
	for (unsigned int n = 1U; n <= total; n++) {
		test_before(NULL);
		t4 = t4_pristine;
		start_iso_dep(ISO_DEP_MAX_XFER);
		t4.fault = (struct t4t_fault){
			.at = n, .on = T4T_ON_ANY, .kind = T4T_FAULT_ERRNO, .ret = -ENOTCONN};
		zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, STOP_MSG_LEN), -ENOTCONN,
			      "exchange %u", n);
		zassert_equal(t4.exchanges, n);
		if (updates_in_first(&clean, n - 1U) == 0U) {
			zassert_mem_equal(t4.ndef, t4_pristine.ndef, sizeof(t4.ndef), "exchange %u",
					  n);
		} else {
			zassert_equal(t4t_tag_nlen(&t4), 0U, "exchange %u", n);
		}
	}
}

#else /* !CONFIG_NFC_STACK_TAG_T4T */

ZTEST(rw_ndef_t4t, test_without_the_tag_layer_iso_dep_is_not_supported)
{
	size_t len;

	/* rw.h: Type 4 needs CONFIG_NFC_STACK_TAG_T4T; without it both calls return -ENOTSUP. */
	t4t_tag_load_b(&t4);
	start_iso_dep(ISO_DEP_MAX_XFER);
	zassert_equal(read_ndef(sizeof(buf), &len), -ENOTSUP);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, msg, 3U), -ENOTSUP);
	zassert_equal(test_fake->exchanges, 0U);
	zassert_equal(t4.exchanges, 0U);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(buf[0], UNTOUCHED);
}

#endif /* CONFIG_NFC_STACK_TAG_T4T */

ZTEST_SUITE(rw_ndef_t4t, NULL, NULL, test_before, NULL, NULL);
