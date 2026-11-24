/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.1, 3.3, 3.4.3, 3.5, 3.6, 4.1, 4.4.4, 12.3.1,
 *          Tables 2-5, 18
 */

/* Notifications and data messages: nfcs_nci_wait_msg(), and resets by the controller. */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "nci_test.h"

/* An RF group notification with an OID NCI 2.0 Table 139 leaves undefined. Test value. */
#define T_OID_NTF_X 0x3DU

/*
 * An endless stream of packets the core consumes and keeps nothing of: the
 * emulator's own queue holds only a few packets, so the stream refills it
 * after every packet the host reads. The packet is CORE_CONN_CREDITS_NTF
 * (NCI 2.0 section 4.4.4, Table 18) with Number of Entries 0: the core reads
 * it, finds no entry, and returns no message.
 */
static const uint8_t stream_payload[] = {0x00U};

/* The stream's state. It stops at a packet count or at a time, whichever comes first. */
static bool stream_on;
static uint32_t stream_queued;
static uint32_t stream_max;
/* Test value: 0 means no time limit. */
static uint32_t stream_window_us;
static int64_t stream_t0;
static const struct nfcs_nci_emul_ops *stream_saved_ops;

/* The target's own hooks, with pending_changed() taken over by the stream. */
static struct nfcs_nci_emul_ops stream_ops;

/*
 * The target's chip part sees every change of the request as before, so it
 * wakes its owner its own way. When the request falls, the stream refills.
 */
static void stream_pending_changed(struct nfcs_nci_emul *emul, bool pending)
{
	if ((stream_saved_ops != NULL) && (stream_saved_ops->pending_changed != NULL)) {
		stream_saved_ops->pending_changed(emul, pending);
	}
	if (pending) {
		return;
	}

	if (stream_on && (stream_queued < stream_max) &&
	    ((stream_window_us == 0U) || (nci_test_us_since(stream_t0) < stream_window_us))) {
		stream_queued++;
		(void)nfcs_nci_emul_queue_ntf(emul, T_GID_CORE, T_OID_CONN_CREDITS, stream_payload,
					      sizeof(stream_payload), 0U);
	}
}

/* Stop the stream and give the target's emulator its own hooks back. */
static void stream_stop(const struct nci_target *t)
{
	stream_on = false;
	t->emul->ops = stream_saved_ops;
}

/*
 * Start a stream of at most @p max packets within @p window_us (0 for no time
 * limit). Returns what the first queued packet returned.
 */
static int stream_start(const struct nci_target *t, uint32_t max, uint32_t window_us)
{
	int ret;

	stream_saved_ops = t->emul->ops;
	if (stream_saved_ops != NULL) {
		stream_ops = *stream_saved_ops;
	} else {
		stream_ops = (struct nfcs_nci_emul_ops){0};
	}
	stream_ops.pending_changed = stream_pending_changed;
	t->emul->ops = &stream_ops;
	stream_max = max;
	stream_window_us = window_us;
	stream_queued = 1U;
	stream_t0 = k_uptime_ticks();
	stream_on = true;
	ret = nfcs_nci_emul_queue_ntf(t->emul, T_GID_CORE, T_OID_CONN_CREDITS, stream_payload,
				      sizeof(stream_payload), 0U);
	if (ret != 0) {
		stream_stop(t);
	}

	return ret;
}

/* NCI 2.0 section 3.2.1: a notification at any time; the request wakes the waiting owner. */
ZTEST(nci_core, test_msg_ntf_while_idle)
{
	static const uint8_t payload[] = {0x11U, 0x22U, 0x33U};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t buf[16];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);
		nci_test_expect_no_msg(t, 5U);
		zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, T_OID_NTF_X, payload,
						   sizeof(payload), 30000U));
		t0 = k_uptime_ticks();
		zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(500)), "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us >= 30000U && us <= 30000U + NCI_TEST_SLACK_US,
			     "%s: woke after %u us", t->name, us);
		zassert_equal(msg.mt, NFCS_NCI_MT_NTF);
		zassert_equal(msg.gid, T_GID_RF);
		zassert_equal(msg.oid, T_OID_NTF_X);
		zassert_equal(msg.len, sizeof(payload));
		zassert_mem_equal(buf, payload, sizeof(payload));
		nci_test_assert_clean(t);
	}
}

/* nfcs_nci_wait_msg() with nothing to report: -EAGAIN after its timeout. */
ZTEST(nci_core, test_msg_timeout)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);
		t0 = k_uptime_ticks();
		nci_test_expect_no_msg(t, 20U);
		us = nci_test_us_since(t0);
		zassert_true(us >= 20000U && us <= 20000U + NCI_TEST_SLACK_US, "%s: %u us", t->name,
			     us);
		/* K_NO_WAIT returns at once. */
		nci_test_expect_no_msg(t, 0U);
	}
}

/*
 * Notifications that arrive while a command waits for its response (one of
 * them while the command is written) are kept and returned afterwards in
 * order (NCI 2.0 section 3.2.1); nothing is written while one waits.
 */
ZTEST(nci_core, test_msg_ntfs_during_cmd_kept_in_order)
{
	static const uint8_t ntf_a[] = {0x61U, T_OID_NTF_X, 0x01U, 0xA1U};
	static const uint8_t ntf_b[] = {0x60U, 0x07U, 0x01U, 0x03U};
	static const struct nfcs_nci_emul_pkt pre[] = {
		{ntf_a, sizeof(ntf_a)},
		{ntf_b, sizeof(ntf_b)},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_ANY,
			.oid = T_OID_ANY,
			.pre = pre,
			.pre_count = ARRAY_SIZE(pre),
		};
		uint8_t rsp[8];
		uint8_t buf[8];
		size_t len;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		zassert_equal(len, 1U);
		zassert_equal(rsp[0], 0x05U);
		nci_test_expect_ntf(t, T_GID_RF, T_OID_NTF_X, buf, sizeof(buf), &len);
		zassert_equal(buf[0], 0xA1U);
		nci_test_expect_ntf(t, T_GID_CORE, T_OID_GENERIC_ERROR, buf, sizeof(buf), &len);
		zassert_equal(buf[0], 0x03U);
		nci_test_expect_no_msg(t, 10U);
		nci_test_assert_clean(t);
	}
}

/*
 * NCI 2.0 section 3.5: control and data reassembled independently, so a data
 * packet may come between two segments of a notification. Both come whole,
 * in the order of their first packets (nci.h, Order).
 */
ZTEST(nci_core, test_msg_ntf_segments_interleaved_with_data)
{
	/* Notification segment (PBF 1), a whole data message on Conn ID 0, the last segment. */
	static const uint8_t seg1[] = {0x71U, T_OID_NTF_X, 0x02U, 0x01U, 0x02U};
	static const uint8_t data[] = {0x00U, 0x00U, 0x03U, 0xD1U, 0xD2U, 0xD3U};
	static const uint8_t seg2[] = {0x61U, T_OID_NTF_X, 0x02U, 0x03U, 0x04U};
	static const uint8_t joined[] = {0x01U, 0x02U, 0x03U, 0x04U};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t buf[16];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		size_t len;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, seg1, sizeof(seg1), 0U));
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, data, sizeof(data), 0U));
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, seg2, sizeof(seg2), 0U));

		nci_test_expect_ntf(t, T_GID_RF, T_OID_NTF_X, buf, sizeof(buf), &len);
		zassert_equal(len, sizeof(joined));
		zassert_mem_equal(buf, joined, sizeof(joined));
		zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)), "%s", t->name);
		zassert_equal(msg.mt, NFCS_NCI_MT_DATA);
		zassert_equal(msg.gid, 0U);
		zassert_equal(msg.oid, 0U);
		zassert_equal(msg.len, 3U);
		zassert_mem_equal(buf, &data[3], 3U);
		nci_test_assert_clean(t);
	}
}

/*
 * The receive ring full of packets of incomplete messages: the oldest
 * incomplete message is dropped and reported -EMSGSIZE by the next
 * nfcs_nci_wait_msg(); the other one completes (nci.h, Receive ring).
 */
ZTEST(nci_core, test_msg_ring_full_of_incomplete_messages)
{
	static uint8_t ntf_seg[NFCS_NCI_EMUL_PKT_MAX];
	static uint8_t data_seg[3U + 100U];
	static uint8_t data_last[3U + 50U];
	/* Notification segments that hold three quarters of the ring, never completed. */
	const size_t ntf_segs = (CONFIG_NFC_STACK_NCI_RX_BUF_SIZE * 3U / 4U) / sizeof(ntf_seg);
	/* Data segments that overflow what is left. */
	const size_t data_segs =
		(CONFIG_NFC_STACK_NCI_RX_BUF_SIZE - ntf_segs * sizeof(ntf_seg)) / sizeof(data_seg) +
		1U;

	/* Notification segment, PBF 1, 255 octets. */
	ntf_seg[0] = 0x71U;
	ntf_seg[1] = T_OID_NTF_X;
	ntf_seg[2] = 0xFFU;
	memset(&ntf_seg[3], 0x6E, 255U);
	/* Data segment, PBF 1, Conn ID 0, 100 octets; last segment 50 octets. */
	data_seg[0] = 0x10U;
	data_seg[1] = 0x00U;
	data_seg[2] = 100U;
	memset(&data_seg[3], 0xDA, 100U);
	data_last[0] = 0x00U;
	data_last[1] = 0x00U;
	data_last[2] = 50U;
	memset(&data_last[3], 0xDB, 50U);

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		static uint8_t buf[NFCS_NCI_EMUL_DATA_MAX + 600U];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		int ret;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		for (size_t i = 0; i < ntf_segs; i++) {
			zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_seg, sizeof(ntf_seg), 0U));
		}
		for (size_t i = 0; i < data_segs; i++) {
			zassert_ok(
				nfcs_nci_emul_queue_pkt(t->emul, data_seg, sizeof(data_seg), 0U));
		}
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, data_last, sizeof(data_last), 0U));

		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200));
		zassert_equal(ret, -EMSGSIZE, "%s: first wait gave %d", t->name, ret);
		zassert_true(msg.len >= 255U && msg.len <= ntf_segs * 255U, "%s: %u bytes seen",
			     t->name, msg.len);
		msg.cap = sizeof(buf);
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200));
		zassert_ok(ret, "%s: second wait gave %d", t->name, ret);
		zassert_equal(msg.mt, NFCS_NCI_MT_DATA);
		zassert_equal(msg.len, data_segs * 100U + 50U);
		zassert_equal(buf[0], 0xDAU);
		zassert_equal(buf[msg.len - 1U], 0xDBU);
		nci_test_assert_clean(t);
	}
}

/*
 * nci.h, Receive ring: when a packet read does not fit and the ring holds
 * only packets of incomplete messages, the oldest is dropped, and the next
 * nfcs_nci_wait_msg() reports the drop with -EMSGSIZE. Here two messages are
 * dropped while one command reads, with no nfcs_nci_wait_msg() between: one
 * -EMSGSIZE, describing the first, then the message that completed, then
 * nothing more. Segments
 * of a dropped notification up to its last (PBF 0) are discarded with it
 * (NCI 2.0 section 3.5).
 */
ZTEST(nci_core, test_msg_two_drops_reported_once)
{
	/* Segments of 100 octets: notification and data, PBF 1. NCI 2.0 Tables 2-4.
	 */
	static uint8_t ntf_seg[3U + 100U];
	static uint8_t data_seg[3U + 100U];
	/* Last segment of the first notification, 1 octet; of the second, 10 octets.
	 */
	static uint8_t ntf_end_a[3U + 1U];
	static uint8_t ntf_end_c[3U + 10U];
	const size_t n = CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / sizeof(ntf_seg);
	/* First notification: three quarters of the ring, dropped by the data. */
	const size_t a_segs = (3U * n) / 4U;
	/* Data message: fits the ring alone; with the second notification it does not. */
	const size_t d_segs = n - 1U;
	/* Second notification: small, so that a packet's room is left once it is complete. */
	const size_t c_segs = 2U;

	BUILD_ASSERT(CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / 103U +
				     CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / 103U + 4U <=
			     NFCS_NCI_EMUL_QUEUE_DEPTH,
		     "the packets do not fit the emulator's queue");

	ntf_seg[0] = 0x71U;
	ntf_seg[1] = T_OID_NTF_X;
	ntf_seg[2] = 100U;
	data_seg[0] = 0x10U;
	data_seg[1] = 0x00U;
	data_seg[2] = 100U;
	memset(&data_seg[3], 0xDA, 100U);
	ntf_end_a[0] = 0x61U;
	ntf_end_a[1] = T_OID_NTF_X;
	ntf_end_a[2] = 1U;
	ntf_end_a[3] = 0xAEU;
	ntf_end_c[0] = 0x61U;
	ntf_end_c[1] = T_OID_NTF_X;
	ntf_end_c[2] = 10U;
	memset(&ntf_end_c[3], 0xCE, 10U);

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		static uint8_t buf[NFCS_NCI_EMUL_DATA_MAX];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		uint8_t rsp[8];
		size_t len;
		int ret;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		memset(&ntf_seg[3], 0xA1, 100U);
		for (size_t i = 0; i < a_segs; i++) {
			zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_seg, sizeof(ntf_seg), 0U));
		}
		for (size_t i = 0; i < d_segs; i++) {
			zassert_ok(
				nfcs_nci_emul_queue_pkt(t->emul, data_seg, sizeof(data_seg), 0U));
		}
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_end_a, sizeof(ntf_end_a), 0U));
		memset(&ntf_seg[3], 0xC1, 100U);
		for (size_t i = 0; i < c_segs; i++) {
			zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_seg, sizeof(ntf_seg), 0U));
		}
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_end_c, sizeof(ntf_end_c), 0U));

		/* The command reads every packet first: both drops happen here. */
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		zassert_equal(nfcs_nci_emul_queued(t->emul), 0U, "%s: packets left", t->name);

		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200));
		zassert_equal(ret, -EMSGSIZE, "%s: first wait gave %d", t->name, ret);
		/* The report describes the first dropped message: all its segments were seen. */
		zassert_equal(msg.mt, NFCS_NCI_MT_NTF, "%s: MT %u", t->name, msg.mt);
		zassert_equal(msg.oid, T_OID_NTF_X);
		zassert_equal(msg.len, a_segs * 100U + 1U, "%s: %u bytes seen", t->name, msg.len);
		msg.cap = sizeof(buf);
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200));
		zassert_ok(ret, "%s: second wait gave %d (the drops reported twice?)", t->name,
			   ret);
		zassert_equal(msg.mt, NFCS_NCI_MT_NTF);
		zassert_equal(msg.oid, T_OID_NTF_X);
		zassert_equal(msg.len, c_segs * 100U + 10U, "%s: %u bytes", t->name, msg.len);
		zassert_equal(buf[0], 0xC1U);
		zassert_equal(buf[msg.len - 1U], 0xCEU);
		msg.cap = sizeof(buf);
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(20));
		zassert_equal(ret, -EAGAIN, "%s: third wait gave %d", t->name, ret);
		nci_test_assert_clean(t);
	}
}

/*
 * nci.h, Receive ring: one report covers one or more dropped messages and
 * describes the first. Three are dropped here while one command reads: a
 * notification (by a data message), then that data message (by a second
 * notification), then the second notification, longer than the ring, whose
 * last segments come after its drop. Only the segments of the first count
 * in the reported length; the others are discarded uncounted (NCI 2.0
 * section 3.5).
 */
ZTEST(nci_core, test_msg_drop_report_counts_first_only)
{
	/* Segments of 100 octets: notification and data, PBF 1. NCI 2.0 Tables 2-4.
	 */
	static uint8_t ntf_seg[3U + 100U];
	static uint8_t data_seg[3U + 100U];
	/* Last segment of the first notification, 1 octet; of the second, 10 octets.
	 */
	static uint8_t ntf_end_a[3U + 1U];
	static uint8_t ntf_end_c[3U + 10U];
	const size_t n = CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / sizeof(ntf_seg);
	/* First notification: three quarters of the ring. */
	const size_t a_segs = (3U * n) / 4U;
	/* Data message: its last segment here does not fit beside the first notification. */
	const size_t d_segs = n - a_segs + 1U;
	/* Second notification: longer than the ring alone. */
	const size_t c_segs = n + 2U;

	BUILD_ASSERT((3U * (CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / 103U)) / 4U +
				     (CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / 103U) + 1U + 1U +
				     (CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / 103U) + 2U + 1U <=
			     NFCS_NCI_EMUL_QUEUE_DEPTH,
		     "the packets do not fit the emulator's queue");

	ntf_seg[0] = 0x71U;
	ntf_seg[1] = T_OID_NTF_X;
	ntf_seg[2] = 100U;
	data_seg[0] = 0x10U;
	data_seg[1] = 0x00U;
	data_seg[2] = 100U;
	memset(&data_seg[3], 0xDA, 100U);
	ntf_end_a[0] = 0x61U;
	ntf_end_a[1] = T_OID_NTF_X;
	ntf_end_a[2] = 1U;
	ntf_end_a[3] = 0xAEU;
	ntf_end_c[0] = 0x61U;
	ntf_end_c[1] = T_OID_NTF_X;
	ntf_end_c[2] = 10U;
	memset(&ntf_end_c[3], 0xCE, 10U);

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		static uint8_t buf[NFCS_NCI_EMUL_DATA_MAX];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		uint8_t rsp[8];
		size_t len;
		int ret;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		memset(&ntf_seg[3], 0xA1, 100U);
		for (size_t i = 0; i < a_segs; i++) {
			zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_seg, sizeof(ntf_seg), 0U));
		}
		for (size_t i = 0; i < d_segs; i++) {
			zassert_ok(
				nfcs_nci_emul_queue_pkt(t->emul, data_seg, sizeof(data_seg), 0U));
		}
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_end_a, sizeof(ntf_end_a), 0U));
		memset(&ntf_seg[3], 0xC1, 100U);
		for (size_t i = 0; i < c_segs; i++) {
			zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_seg, sizeof(ntf_seg), 0U));
		}
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, ntf_end_c, sizeof(ntf_end_c), 0U));

		/* The command reads every packet first: the three drops happen here. */
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		zassert_equal(nfcs_nci_emul_queued(t->emul), 0U, "%s: packets left", t->name);

		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200));
		zassert_equal(ret, -EMSGSIZE, "%s: first wait gave %d", t->name, ret);
		zassert_equal(msg.mt, NFCS_NCI_MT_NTF, "%s: MT %u", t->name, msg.mt);
		zassert_equal(msg.oid, T_OID_NTF_X);
		zassert_equal(msg.len, a_segs * 100U + 1U, "%s: %u bytes seen", t->name, msg.len);
		msg.cap = sizeof(buf);
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(20));
		zassert_equal(ret, -EAGAIN, "%s: second wait gave %d (a drop reported twice?)",
			      t->name, ret);
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 section 3.6: only the Static RF Connection (Conn ID 0) is served. */
ZTEST(nci_core, test_msg_data_other_conn_ids_dropped)
{
	static const uint8_t c1[] = {0xC1U};
	static const uint8_t c5[] = {0xC5U};
	static const uint8_t c0[] = {0xC0U, 0xC0U};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t buf[8];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		zassert_ok(nfcs_nci_emul_queue_data(t->emul, 1U, 0U, c1, sizeof(c1), 0U));
		zassert_ok(nfcs_nci_emul_queue_data(t->emul, 5U, 0U, c5, sizeof(c5), 0U));
		zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 0U, c0, sizeof(c0), 0U));
		zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)), "%s", t->name);
		zassert_equal(msg.mt, NFCS_NCI_MT_DATA);
		zassert_equal(msg.len, sizeof(c0));
		zassert_equal(buf[0], 0xC0U);
		nci_test_expect_no_msg(t, 10U);
		nci_test_assert_clean(t);
	}
}

/* A message longer than the caller's buffer, or than the ring: -EMSGSIZE, len seen (nci.h). */
ZTEST(nci_core, test_msg_too_long)
{
	static uint8_t big[5U * 255U];
	static const uint8_t after[] = {0xAFU};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		static uint8_t buf[sizeof(big)];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = 4U};
		int ret;

		memset(big, 0xB0, sizeof(big));
		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);

		/* Longer than the caller's buffer. */
		zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 0U, big, 10U, 0U));
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100));
		zassert_equal(ret, -EMSGSIZE, "%s: %d", t->name, ret);
		zassert_equal(msg.len, 10U);

		/* Longer than the ring: 5 data packets of 255 octets. */
		if (sizeof(big) + 5U * NFCS_NCI_EMUL_HDR_LEN > CONFIG_NFC_STACK_NCI_RX_BUF_SIZE) {
			zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 0U, big, sizeof(big), 0U));
			zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 0U, after, sizeof(after),
							    0U));
			msg.cap = sizeof(buf);
			ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200));
			zassert_equal(ret, -EMSGSIZE, "%s: %d", t->name, ret);
			zassert_true(msg.len >= 255U && msg.len <= sizeof(big), "%s: %u seen",
				     t->name, msg.len);
			/* The next message is whole: the dropped one did not spill into it. */
			msg.cap = sizeof(buf);
			zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200)), "%s", t->name);
			zassert_equal(msg.len, 1U);
			zassert_equal(buf[0], 0xAFU);
		}
		nci_test_assert_clean(t);
	}
}

/*
 * NCI 2.0 section 4.1: the controller may reset itself and say so with
 * CORE_RESET_NTF. Commands and data then fail with -EIO until
 * nfcs_nci_init(); nfcs_nci_wait_msg() returns the notification as it came,
 * in its place. A trigger of the controller's own (0xA0 to 0xFF, Table 5)
 * with a layout of its own is served too.
 */
ZTEST(nci_core, test_msg_reset_by_controller)
{
	/* Unrecoverable error, configuration reset, NCI 2.0, no manufacturer bytes. Table 5. */
	static const uint8_t std[] = {0x00U, 0x01U, 0x20U, 0x00U, 0x00U};
	/* A proprietary trigger with two octets only. */
	static const uint8_t own[] = {0xA5U, 0x01U};
	static const uint8_t before[] = {0xB1U};
	static const uint8_t after[] = {0xA1U};
	static const struct {
		const uint8_t *p;
		size_t len;
	} cases[] = {{std, sizeof(std)}, {own, sizeof(own)}};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
			uint8_t buf[16];
			uint8_t rsp[8];
			uint8_t data[1] = {0};
			size_t len;

			nci_test_init(t, NULL);
			nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
			zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, T_OID_NTF_X, before,
							   1U, 0U));
			zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_CORE, T_OID_RESET,
							   cases[i].p, cases[i].len, 0U));
			zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, T_OID_NTF_X, after,
							   1U, 0U));

			nci_test_expect_ntf(t, T_GID_RF, T_OID_NTF_X, buf, sizeof(buf), &len);
			zassert_equal(buf[0], 0xB1U);
			nci_test_expect_ntf(t, T_GID_CORE, T_OID_RESET, buf, sizeof(buf), &len);
			zassert_equal(len, cases[i].len, "%s: case %u", t->name, i);
			zassert_mem_equal(buf, cases[i].p, cases[i].len);
			nci_test_expect_ntf(t, T_GID_RF, T_OID_NTF_X, buf, sizeof(buf), &len);
			zassert_equal(buf[0], 0xA1U);

			zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO, "%s: case %u",
				      t->name, i);
			zassert_equal(NCI_TEST_DATA_SEND(t->dev, data, sizeof(data), K_MSEC(50)),
				      -EIO, "%s: case %u", t->name, i);
			zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO);
			nci_test_expect_no_msg(t, 5U);

			nci_test_init(t, NULL);
			zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		}
	}
}

/* The reset seen while a command waits: that call returns -EIO (nci.h). */
ZTEST(nci_core, test_msg_reset_by_controller_during_cmd)
{
	static const uint8_t own[] = {0x60U, 0x00U, 0x02U, 0xA5U, 0x01U};
	static const struct nfcs_nci_emul_pkt pre[] = {{own, sizeof(own)}};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_ANY,
			.oid = T_OID_ANY,
			.pre = pre,
			.pre_count = 1U,
		};
		uint8_t buf[8];
		uint8_t rsp[8];
		size_t len;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO, "%s", t->name);
		nci_test_expect_ntf(t, T_GID_CORE, T_OID_RESET, buf, sizeof(buf), &len);
		zassert_equal(len, 2U);
		zassert_equal(buf[0], 0xA5U);
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO);
		nci_test_init(t, NULL);
	}
}

/* A transport read that fails: -EIO from nfcs_nci_wait_msg() (nci.h). */
ZTEST(nci_core, test_msg_read_error)
{
	static const uint8_t p[] = {0x01U, 0x02U, 0x03U, 0x04U};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t buf[8];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};

		nci_test_init(t, NULL);
		t->fail_next_read(t);
		zassert_ok(
			nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, T_OID_NTF_X, p, sizeof(p), 0U));
		zassert_equal(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)), -EIO, "%s", t->name);
		nci_test_init(t, NULL);
	}
}

/*
 * nfcs_nci_wait_msg() with K_NO_WAIT is a poll (nci.h): it reads what the
 * controller already offers, up to NFCS_NCI_DRAIN_PKTS_MAX packets, and
 * returns the oldest message. A packet the core keeps nothing of
 * (CORE_CONN_CREDITS_NTF with no entry, NCI 2.0 Table 18) does not end it
 * before the data message behind it.
 */
ZTEST(nci_core, test_msg_poll_reads_past_consumed_packet)
{
	static const uint8_t credits[] = {0x00U};
	static const uint8_t data[] = {0xD7U, 0xD8U};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t buf[8];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		int ret;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_CORE, T_OID_CONN_CREDITS, credits,
						   sizeof(credits), 0U));
		zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 0U, data, sizeof(data), 0U));

		ret = nfcs_nci_wait_msg(t->dev, &msg, K_NO_WAIT);
		zassert_ok(ret, "%s: poll returned %d", t->name, ret);
		zassert_equal(msg.mt, NFCS_NCI_MT_DATA);
		zassert_equal(msg.len, sizeof(data));
		zassert_mem_equal(buf, data, sizeof(data));
		nci_test_expect_no_msg(t, 0U);
		nci_test_assert_clean(t);
	}
}

/* Argument checks of nfcs_nci_wait_msg() (nci.h). */
ZTEST(nci_core, test_msg_arguments)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_msg msg = {.payload = NULL, .cap = 4U};

		nci_test_init(t, NULL);
		zassert_equal(nfcs_nci_wait_msg(t->dev, NULL, K_NO_WAIT), -EINVAL);
		zassert_equal(nfcs_nci_wait_msg(t->dev, &msg, K_NO_WAIT), -EINVAL);
		/* No buffer and no capacity is allowed: an empty message fits. */
		msg.cap = 0U;
		zassert_equal(nfcs_nci_wait_msg(t->dev, &msg, K_NO_WAIT), -EAGAIN);
	}
}

/* An empty notification (header only, NCI 2.0 section 3.4.2) fits a buffer of none. */
ZTEST(nci_core, test_msg_empty_ntf)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_msg msg = {.payload = NULL, .cap = 0U};

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, T_OID_NTF_X, NULL, 0U, 0U));
		zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)), "%s", t->name);
		zassert_equal(msg.len, 0U);
		zassert_equal(msg.oid, T_OID_NTF_X);
	}
}

/*
 * While the controller's request is active the host reads (NCI 2.0 section
 * 12.3.1), but a call still ends at its timeout (nci.h, nfcs_nci_wait_msg()).
 * The controller here offers a packet after every packet read for 300 ms, and
 * the core keeps none of them: the call ends -EAGAIN at its timeout, at most
 * one packet read late, not when the stream ends.
 */
ZTEST(nci_core, test_wait_ends_at_deadline_under_packet_stream)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t buf[8];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		int64_t t0;
		uint32_t us;
		int ret;

		nci_test_init(t, NULL);
		/* Test value: a stream of 300 ms, many times the 20 ms wait. */
		zassert_ok(stream_start(t, UINT32_MAX, 300000U), "%s", t->name);
		t0 = k_uptime_ticks();
		ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(20));
		us = nci_test_us_since(t0);
		stream_stop(t);

		zassert_equal(ret, -EAGAIN, "%s: wait_msg returned %d", t->name, ret);
		zassert_true(us >= 20000U && us <= 20000U + NCI_TEST_SLACK_US,
			     "%s: returned after %u us", t->name, us);
		nci_test_assert_clean(t);
	}
}

/*
 * nci.h, Receive ring: the core reads before it writes, but only as many
 * packets as the ring could hold. Every packet is at least its header, so
 * that is the ring size divided by the header length. Past it the command
 * fails with -EIO and nothing is written (NCI 2.0 section 12.3.1: the host
 * writes only while no request is active).
 */
ZTEST(nci_core, test_drain_stops_at_its_cap)
{
	/* Test value: packets the stream offers beyond the cap. */
	const uint32_t extra = 40U;
	const uint32_t cap = CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / NFCS_NCI_HDR_LEN;

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_stats before;
		struct nfcs_nci_emul_stats after;
		uint8_t rsp[8];
		size_t len;
		int ret;

		nci_test_init(t, NULL);
		zassert_ok(stream_start(t, cap + extra, 0U), "%s", t->name);
		nfcs_nci_emul_stats_get(t->emul, &before);
		ret = nci_test_cmd(t, rsp, sizeof(rsp), &len);
		nfcs_nci_emul_stats_get(t->emul, &after);
		stream_stop(t);

		zassert_equal(ret, -EIO, "%s: command returned %d", t->name, ret);
		zassert_equal(after.packets_read - before.packets_read, cap,
			      "%s: %u packets read, cap %u", t->name,
			      after.packets_read - before.packets_read, cap);
		nci_test_assert_clean(t);

		/* The stream left packets behind: start the core again. */
		nci_test_init(t, NULL);

		/* Exactly the cap, then the request falls: nothing is wrong, the command goes. */
		zassert_ok(stream_start(t, cap, 0U), "%s", t->name);
		nfcs_nci_emul_stats_get(t->emul, &before);
		ret = nci_test_cmd(t, rsp, sizeof(rsp), &len);
		nfcs_nci_emul_stats_get(t->emul, &after);
		stream_stop(t);

		zassert_ok(ret, "%s: command after %u packets returned %d", t->name, cap, ret);
		zassert_true(after.packets_read - before.packets_read >= cap, "%s: %u packets read",
			     t->name, after.packets_read - before.packets_read);
		nci_test_assert_clean(t);
	}
}
