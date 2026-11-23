/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.3, 3.3.1, 3.4.3, 3.5, 3.6, 4.4.4, 7.3.1, 7.3.2, Tables 15,
 *          18, 78-81, 134
 */

/* Data messages on the Static RF Connection with credits: nfcs_nci_data_send().
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "nci_test.h"

static uint8_t pattern[300];

/* A credit late enough to be waited for, well within credit_timeout_ms. */
static uint32_t credit_delay_us(const struct nci_target *t)
{
	return MIN(30000U, t->desc->credit_timeout_ms * 500U);
}

static void fill_pattern(void)
{
	for (size_t i = 0; i < sizeof(pattern); i++) {
		pattern[i] = (uint8_t)(i * 7U + 1U);
	}
}

static void expect_data(const struct nci_target *t, uint32_t index, size_t len, uint8_t segs)
{
	static uint8_t buf[NFCS_NCI_EMUL_DATA_MAX];
	size_t got;
	uint8_t s;

	zassert_ok(nfcs_nci_emul_data_get(t->emul, index, buf, sizeof(buf), &got, &s),
		   "%s: no data message %u", t->name, index);
	zassert_equal(got, len, "%s: %u bytes, expected %u", t->name, got, len);
	zassert_equal(s, segs, "%s: %u packets, expected %u", t->name, s, segs);
	zassert_mem_equal(buf, pattern, len);
}

/* NCI 2.0 section 3.6: no data before an RF interface is active; incoming data is dropped. */
ZTEST(nci_core, test_data_before_activation)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 0U, pattern, 4U, 0U));
		nci_test_expect_no_msg(t, 20U);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, pattern, 4U, K_MSEC(50)), -ENOTCONN, "%s",
			      t->name);
		zassert_equal(nfcs_nci_emul_data_count(t->emul), 0U);
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 section 4.4.4: one credit, one packet, sent at once. */
ZTEST(nci_core, test_data_one_credit_sends_at_once)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);
		/* One credit, 255 octets: what UM-class controllers give (NCI 2.0 Table 15). */
		nci_test_activate(t, 255U, 1U);
		t0 = k_uptime_ticks();
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 10U, K_MSEC(200)), "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us < NCI_TEST_SLACK_US, "%s: took %u us", t->name, us);
		expect_data(t, 0U, 10U, 1U);

		/* The credit comes back by CORE_CONN_CREDITS_NTF; the next message goes too. */
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 255U, K_MSEC(200)), "%s", t->name);
		expect_data(t, 1U, 255U, 1U);
		/* CORE_CONN_CREDITS_NTF is not returned (nci.h). */
		nci_test_expect_no_msg(t, 10U);
		nci_test_assert_clean(t);
	}
}

/*
 * NCI 2.0 section 4.4.4: with no credit left the host waits; a credit comes
 * back by CORE_CONN_CREDITS_NTF (Table 18) or the CR field of a data packet
 * from the controller (section 3.4.3).
 */
ZTEST(nci_core, test_data_waits_for_credit)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		for (int how = 0; how < 2; how++) {
			uint8_t pkt[NFCS_NCI_EMUL_PKT_MAX];
			uint32_t n0;
			uint32_t cyc;
			size_t len;
			int64_t t0;
			uint32_t us;

			nci_test_init(t, NULL);
			nfcs_nci_emul_credit_mode(t->emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
			nci_test_activate(t, 20U, 1U);
			n0 = nfcs_nci_emul_pkt_count(t->emul);
			if (how == 0) {
				zassert_ok(nfcs_nci_emul_credits_give(t->emul, 1U,
								      credit_delay_us(t)));
			} else {
				zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 1U, pattern, 2U,
								    credit_delay_us(t)));
			}
			t0 = k_uptime_ticks();
			/* Two packets of 20; the second needs the credit. */
			zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 30U, K_MSEC(500)),
				   "%s: case %d", t->name, how);
			us = nci_test_us_since(t0);
			zassert_true(us >= credit_delay_us(t), "%s: case %d returned after %u us",
				     t->name, how, us);
			expect_data(t, 0U, 30U, 2U);
			zassert_ok(nfcs_nci_emul_pkt_get(t->emul, n0 + 1U, pkt, sizeof(pkt), &len,
							 &cyc));
			zassert_true((int32_t)(cyc - nfcs_nci_emul_last_credit_cyc(t->emul)) >= 0,
				     "%s: case %d: second packet before the credit", t->name, how);
			if (how == 1) {
				uint8_t buf[4];
				struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};

				/* The data message that carried the credit is returned too. */
				zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)));
				zassert_equal(msg.mt, NFCS_NCI_MT_DATA);
				zassert_equal(msg.len, 2U);
			}
			nci_test_expect_no_msg(t, 5U);
			nci_test_assert_clean(t);
		}
	}
}

/* NCI 2.0 Table 15: Initial Number of Credits 0xFF means no flow control. */
ZTEST(nci_core, test_data_no_flow_control)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);
		nfcs_nci_emul_credit_mode(t->emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
		nci_test_activate(t, 50U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		t0 = k_uptime_ticks();
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 300U, K_MSEC(200)), "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us < NCI_TEST_SLACK_US, "%s: took %u us", t->name, us);
		expect_data(t, 0U, 300U, 6U);
		nci_test_assert_clean(t);
	}
}

/*
 * NCI 2.0 sections 3.5, 3.4.3: segments of the connection's Max Data Packet
 * Payload Size, PBF 1 on all but the last, Conn ID 0, CR 0.
 */
ZTEST(nci_core, test_data_segmentation)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		static const uint8_t sizes[] = {20U, 20U, 10U};
		uint32_t n0;

		nci_test_init(t, NULL);
		nci_test_activate(t, 20U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		n0 = nfcs_nci_emul_pkt_count(t->emul);
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 50U, K_MSEC(200)), "%s", t->name);
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), n0 + ARRAY_SIZE(sizes));
		for (size_t i = 0; i < ARRAY_SIZE(sizes); i++) {
			uint8_t pkt[NFCS_NCI_EMUL_PKT_MAX];
			size_t len;
			bool last = i + 1U == ARRAY_SIZE(sizes);

			zassert_ok(nfcs_nci_emul_pkt_get(t->emul, n0 + i, pkt, sizeof(pkt), &len,
							 NULL));
			/* MT 000b, PBF, Conn ID 0; RFU and CR 0. NCI 2.0 Figure 8. */
			zassert_equal(pkt[0], last ? 0x00U : 0x10U, "%s: packet %u", t->name, i);
			zassert_equal(pkt[1], 0x00U);
			zassert_equal(pkt[2], sizes[i]);
			zassert_mem_equal(&pkt[3], &pattern[20U * i], sizes[i]);
		}
		expect_data(t, 0U, 50U, 3U);
		nci_test_assert_clean(t);
	}
}

/*
 * NCI 2.0 sections 3.5, 4.4.4: a data message the controller sends in
 * segments comes whole; the credits in its CR field are counted.
 */
ZTEST(nci_core, test_data_received_segmented_and_credits_counted)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		static uint8_t buf[64];
		struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);
		nfcs_nci_emul_credit_mode(t->emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
		nci_test_activate(t, 255U, 1U);
		/* Use the one credit. */
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 5U, K_MSEC(100)), "%s", t->name);

		nfcs_nci_emul_seg_set(t->emul, 0U, 10U);
		zassert_ok(nfcs_nci_emul_queue_data(t->emul, 0U, 1U, pattern, 35U, 0U));
		zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(100)), "%s", t->name);
		zassert_equal(msg.mt, NFCS_NCI_MT_DATA);
		zassert_equal(msg.len, 35U);
		zassert_mem_equal(buf, pattern, 35U);

		/* The credit from CR: the next message needs no wait. */
		t0 = k_uptime_ticks();
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 5U, K_MSEC(100)), "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us < NCI_TEST_SLACK_US, "%s: waited %u us", t->name, us);
		nci_test_assert_clean(t);
	}
}

/*
 * RF_DEACTIVATE_NTF during a credit wait closes the connection: -ENOTCONN
 * (nci.h); the notification is returned. An activation of the NFCEE Direct
 * RF Interface opens nothing (NCI 2.0 Table 78).
 */
ZTEST(nci_core, test_data_deactivation)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t buf[16];
		size_t len;

		nci_test_init(t, NULL);
		nfcs_nci_emul_credit_mode(t->emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
		nci_test_activate(t, 10U, 1U);
		/* Idle Mode, DH_Request. NCI 2.0 Tables 80, 81. */
		zassert_ok(nfcs_nci_emul_deactivate(t->emul, 0x00U, 0x00U, credit_delay_us(t)));
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, pattern, 15U, K_MSEC(500)), -ENOTCONN,
			      "%s", t->name);
		nci_test_expect_ntf(t, T_GID_RF, T_OID_RF_DEACTIVATE, buf, sizeof(buf), &len);
		zassert_equal(len, 2U);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, pattern, 1U, K_MSEC(50)), -ENOTCONN);

		/* NFCEE Direct. */
		zassert_ok(nfcs_nci_emul_activate(t->emul, 0x00U, 0U, 0U, 0U));
		nci_test_expect_ntf(t, T_GID_RF, T_OID_RF_INTF_ACT, buf, sizeof(buf), &len);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, pattern, 1U, K_MSEC(50)), -ENOTCONN, "%s",
			      t->name);

		/* An activation shorter than its credits field opens nothing either (nci.h). */
		{
			static const uint8_t short_act[] = {0x61U, 0x05U, 0x04U, 0x01U,
							    0x02U, 0x04U, 0x00U};

			zassert_ok(
				nfcs_nci_emul_queue_pkt(t->emul, short_act, sizeof(short_act), 0U));
			nci_test_expect_ntf(t, T_GID_RF, T_OID_RF_INTF_ACT, buf, sizeof(buf), &len);
			zassert_equal(len, 4U);
			zassert_equal(NCI_TEST_DATA_SEND(t->dev, pattern, 1U, K_MSEC(50)),
				      -ENOTCONN, "%s", t->name);
		}
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 section 3.4.3: an empty data message is the header only. */
ZTEST(nci_core, test_data_empty_message)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t pkt[8];
		size_t len;
		uint32_t n0;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, 1U);
		n0 = nfcs_nci_emul_pkt_count(t->emul);
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, NULL, 0U, K_MSEC(100)), "%s", t->name);
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), n0 + 1U);
		zassert_ok(nfcs_nci_emul_pkt_get(t->emul, n0, pkt, sizeof(pkt), &len, NULL));
		zassert_equal(len, 3U);
		zassert_equal(pkt[0], 0x00U);
		zassert_equal(pkt[1], 0x00U);
		zassert_equal(pkt[2], 0x00U);
		nci_test_assert_clean(t);
	}
}

/*
 * A credit that does not come back within credit_timeout_ms: -EIO, the
 * controller's fault, as for a response that does not come (nci.h).
 */
ZTEST(nci_core, test_data_no_credit)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t wait_us = t->desc->credit_timeout_ms * 1000U;
		uint32_t bound = wait_us + NCI_TEST_SLACK_US;
		uint32_t n0;
		int64_t t0;
		uint32_t us;
		int ret;

		nci_test_init(t, NULL);
		nfcs_nci_emul_credit_mode(t->emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
		nci_test_activate(t, 10U, 1U);
		n0 = nfcs_nci_emul_pkt_count(t->emul);
		t0 = k_uptime_ticks();
		ret = NCI_TEST_DATA_SEND(t->dev, pattern, 15U, K_MSEC(50));
		us = nci_test_us_since(t0);
		zassert_equal(ret, -EIO, "%s: %d", t->name, ret);
		zassert_true(us >= wait_us && us <= bound, "%s: took %u us", t->name, us);
		/* The first segment went, the second did not. */
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), n0 + 1U);
		nci_test_assert_clean(t);
	}
}

/*
 * nfcs_nci_data_send(), nci.h: "-EBUSY if ... the receive ring is full of
 * complete messages while the controller has more to send". Nothing is
 * written and nothing is lost (nci.h, Receive ring); once the messages are
 * taken the data goes.
 */
ZTEST(nci_core, test_data_ring_full)
{
	static uint8_t big[NFCS_NCI_EMUL_PKT_MAX - NFCS_NCI_EMUL_HDR_LEN];
	/* More 258-byte packets than CONFIG_NFC_STACK_NCI_RX_BUF_SIZE holds. */
	const size_t count = CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / NFCS_NCI_EMUL_PKT_MAX + 3U;

	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t n0;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);
		for (size_t i = 0; i < count; i++) {
			memset(big, (int)i, sizeof(big));
			zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, 0x1U, 0x3DU, big, sizeof(big),
							   0U));
		}
		n0 = nfcs_nci_emul_pkt_count(t->emul);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, pattern, 10U, K_MSEC(50)), -EBUSY, "%s",
			      t->name);
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), n0, "%s: written", t->name);
		zassert_equal(nfcs_nci_emul_data_count(t->emul), 0U);
		for (size_t i = 0; i < count; i++) {
			static uint8_t buf[255];
			struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};

			zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200)), "%s: message %u",
				   t->name, i);
			zassert_equal(buf[0], (uint8_t)i, "%s: message %u out of order", t->name,
				      i);
		}
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 10U, K_MSEC(50)), "%s", t->name);
		expect_data(t, 0U, 10U, 1U);
		nci_test_assert_clean(t);
	}
}

/*
 * nfcs_nci_data_send(), nci.h: "-EIO ... on a transport error". The read of
 * the CORE_CONN_CREDITS_NTF (NCI 2.0 Table 18) the second segment waits for
 * fails.
 */
ZTEST(nci_core, test_data_read_error)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t n0;
		int ret;

		nci_test_init(t, NULL);
		nfcs_nci_emul_credit_mode(t->emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
		nci_test_activate(t, 10U, 1U);
		zassert_ok(nfcs_nci_emul_credits_give(t->emul, 1U, credit_delay_us(t)));
		t->fail_next_read(t);
		n0 = nfcs_nci_emul_pkt_count(t->emul);
		ret = NCI_TEST_DATA_SEND(t->dev, pattern, 15U, K_MSEC(500));
		zassert_equal(ret, -EIO, "%s: %d", t->name, ret);
		/* The first segment went; the second waits for the credit that was not read. */
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), n0 + 1U, "%s", t->name);
		nci_test_init(t, NULL);
	}
}

/*
 * nfcs_nci_data_send(), nci.h: "a refused write adds at most write_retries
 * waits of write_retry_delay_ms"; "-EIO ... a write still refused after the
 * resends". The packet is sent again whole; it is never taken twice.
 */
ZTEST(nci_core, test_data_refused_write)
{
	fill_pattern();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t delay_us = t->desc->write_retry_delay_ms * 1000U;
		uint8_t n = t->desc->write_retries;
		uint32_t bound = (uint32_t)n * (delay_us + NCI_TEST_SLACK_US) + NCI_TEST_SLACK_US;
		struct nfcs_nci_emul_stats s;
		uint32_t refused;
		int64_t t0;
		uint32_t us;
		int ret;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, NFCS_NCI_EMUL_NO_FLOW_CONTROL);

		/* All the resends used: sent once. */
		nfcs_nci_emul_refuse(t->emul, n);
		t0 = k_uptime_ticks();
		zassert_ok(NCI_TEST_DATA_SEND(t->dev, pattern, 10U, K_MSEC(50)), "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us >= n * delay_us && us <= bound, "%s: took %u us", t->name, us);
		zassert_equal(nfcs_nci_emul_data_count(t->emul), 1U, "%s", t->name);
		expect_data(t, 0U, 10U, 1U);

		/* One refusal more than the resends: -EIO, nothing taken. */
		nfcs_nci_emul_stats_get(t->emul, &s);
		refused = s.writes_refused;
		nfcs_nci_emul_refuse(t->emul, n + 1U);
		t0 = k_uptime_ticks();
		ret = NCI_TEST_DATA_SEND(t->dev, pattern, 10U, K_MSEC(50));
		us = nci_test_us_since(t0);
		zassert_equal(ret, -EIO, "%s: %d", t->name, ret);
		zassert_true(us >= n * delay_us && us <= bound, "%s: gave up after %u us", t->name,
			     us);
		nfcs_nci_emul_stats_get(t->emul, &s);
		zassert_equal(s.writes_refused - refused, n + 1U, "%s: %u attempts", t->name,
			      s.writes_refused - refused);
		zassert_equal(nfcs_nci_emul_data_count(t->emul), 1U, "%s", t->name);
		nci_test_assert_clean(t);
		nfcs_nci_emul_refuse(t->emul, 0U);
		nci_test_init(t, NULL);
	}
}

/* Argument check of nfcs_nci_data_send() (nci.h). */
ZTEST(nci_core, test_data_arguments)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t n0;

		nci_test_init(t, NULL);
		nci_test_activate(t, 255U, 1U);
		n0 = nfcs_nci_emul_pkt_count(t->emul);
		zassert_equal(NCI_TEST_DATA_SEND(t->dev, NULL, 1U, K_MSEC(50)), -EINVAL);
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), n0);
	}
}
