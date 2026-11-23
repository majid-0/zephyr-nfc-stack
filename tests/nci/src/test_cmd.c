/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.1, 3.2.2, 3.4.1, 3.4.2, 3.5, 4.3, Tables 2, 3, 11, 12,
 *          129
 */

/* Commands and responses: nfcs_nci_cmd(). */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "nci_test.h"

/* Test parameters of the generic configuration table (one-octet IDs, NCI 2.0 Table 11). */
#define P_A 0x30U
#define P_B 0x31U

static void define_params(const struct nci_target *t)
{
	uint8_t a[20];
	uint8_t b[20];

	for (uint8_t i = 0; i < sizeof(a); i++) {
		a[i] = (uint8_t)(0x10U + i);
		b[i] = (uint8_t)(0x40U + i);
	}
	zassert_ok(nfcs_nci_emul_cfg_define(t->emul, P_A, a, sizeof(a), false));
	zassert_ok(nfcs_nci_emul_cfg_define(t->emul, P_B, b, sizeof(b), false));
}

static int get_config(const struct nci_target *t, uint8_t *rsp, size_t cap, size_t *len)
{
	static const uint8_t ids[] = {0x02U, P_A, P_B};

	return nfcs_nci_cmd(t->dev, T_GID_CORE, T_OID_GET_CONFIG, ids, sizeof(ids), rsp, cap, len);
}

/* What CORE_GET_CONFIG_RSP carries for P_A and P_B. NCI 2.0 Table 12. */
static void expect_get_config_rsp(const uint8_t *rsp, size_t len)
{
	zassert_equal(len, 2U + 2U * 22U, "length %u", len);
	zassert_equal(rsp[0], 0x00U);
	zassert_equal(rsp[1], 2U);
	zassert_equal(rsp[2], P_A);
	zassert_equal(rsp[3], 20U);
	zassert_equal(rsp[4], 0x10U);
	zassert_equal(rsp[24], P_B);
	zassert_equal(rsp[45], 0x40U + 19U);
}

/* NCI 2.0 sections 3.2, 3.2.2: one command, its response, the Status not judged. */
ZTEST(nci_core, test_cmd_response_status_passed_through)
{
	/* RF_DISCOVER_RSP with DISCOVERY_ALREADY_STARTED (0xA0). Tables 129, 139. */
	static const uint8_t discover_rsp[] = {0x41U, 0x03U, 0x01U, 0xA0U};
	static const struct nfcs_nci_emul_pkt raw[] = {{discover_rsp, sizeof(discover_rsp)}};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_RF,
			.oid = 0x03U,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = raw,
			.raw_count = 1U,
		};
		static const uint8_t discover[] = {0x01U, 0x00U, 0x01U};
		uint8_t rsp[16];
		size_t len = 0U;
		struct nfcs_nci_emul_cmd c;

		nci_test_init(t, NULL);

		/* Unknown command: STATUS_SYNTAX_ERROR, returned as it came. NCI 2.0
		 * section 3.2.2.
		 */
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		zassert_equal(len, 1U);
		zassert_equal(rsp[0], 0x05U);
		zassert_ok(
			nfcs_nci_emul_cmd_get(t->emul, nfcs_nci_emul_cmd_count(t->emul) - 1U, &c));
		zassert_equal(c.gid, T_GID_ANY);
		zassert_equal(c.oid, T_OID_ANY);
		zassert_equal(c.len, 2U);
		zassert_equal(c.payload[0], 0x01U);
		zassert_equal(c.payload[1], 0x02U);

		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_ok(nfcs_nci_cmd(t->dev, T_GID_RF, 0x03U, discover, sizeof(discover), rsp,
					sizeof(rsp), &len));
		zassert_equal(len, 1U);
		zassert_equal(rsp[0], 0xA0U);

		/* An empty command is the header only. NCI 2.0 section 3.4.2. */
		zassert_ok(nfcs_nci_cmd(t->dev, T_GID_ANY, T_OID_ANY, NULL, 0U, rsp, sizeof(rsp),
					&len));
		zassert_ok(
			nfcs_nci_emul_cmd_get(t->emul, nfcs_nci_emul_cmd_count(t->emul) - 1U, &c));
		zassert_equal(c.len, 0U);
		nci_test_assert_clean(t);
	}
}

/* A response longer than the caller's buffer: -EMSGSIZE, and the next command works. */
ZTEST(nci_core, test_cmd_response_too_long)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t rsp[64];
		size_t len;

		nci_test_init(t, NULL);
		define_params(t);
		zassert_equal(get_config(t, rsp, 10U, &len), -EMSGSIZE, "%s", t->name);
		zassert_ok(get_config(t, rsp, sizeof(rsp), &len), "%s", t->name);
		expect_get_config_rsp(rsp, len);
		nci_test_assert_clean(t);
	}
}

/*
 * NCI 2.0 section 3.5: a command longer than Max Control Packet Payload Size
 * goes in segments of exactly that size but the last, with PBF 1 on all but
 * the last (Table 3) and the same MT, GID and OID.
 */
ZTEST(nci_core, test_cmd_segmented_at_max_ctrl_payload)
{
	static const struct {
		size_t len;
		uint8_t segs;
	} cases[] = {{32U, 1U}, {33U, 2U}, {64U, 2U}, {100U, 4U}, {255U, 8U}};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_init_info ii;
		uint8_t payload[255];

		for (size_t i = 0; i < sizeof(payload); i++) {
			payload[i] = (uint8_t)i;
		}
		nfcs_nci_emul_init_info_get(t->emul, &ii);
		ii.max_ctrl_payload = 32U;
		nfcs_nci_emul_init_info_set(t->emul, &ii);
		nci_test_init(t, NULL);

		for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
			uint32_t first = nfcs_nci_emul_pkt_count(t->emul);
			struct nfcs_nci_emul_cmd c;
			uint8_t rsp[8];
			size_t len;

			zassert_ok(nfcs_nci_cmd(t->dev, T_GID_ANY, T_OID_ANY, payload, cases[k].len,
						rsp, sizeof(rsp), &len),
				   "%s: %u bytes", t->name, cases[k].len);
			zassert_ok(nfcs_nci_emul_cmd_get(
				t->emul, nfcs_nci_emul_cmd_count(t->emul) - 1U, &c));
			zassert_equal(c.segments, cases[k].segs, "%s: %u bytes in %u packets",
				      t->name, cases[k].len, c.segments);
			zassert_equal(c.len, cases[k].len);
			zassert_mem_equal(c.payload, payload, cases[k].len);
			for (uint8_t s = 0; s < cases[k].segs; s++) {
				uint8_t pkt[NFCS_NCI_EMUL_PKT_MAX];
				size_t plen;
				bool last = s + 1U == cases[k].segs;
				size_t want = 32U;

				if (last) {
					want = cases[k].len - 32U * s;
				}
				zassert_ok(nfcs_nci_emul_pkt_get(t->emul, first + s, pkt,
								 sizeof(pkt), &plen, NULL));
				/* MT 001b, PBF, GID; OID. NCI 2.0 Figure 7. */
				zassert_equal(pkt[0], (last ? 0x20U : 0x30U) | T_GID_ANY);
				zassert_equal(pkt[1], T_OID_ANY);
				zassert_equal(pkt[2], want);
			}
		}
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 section 3.5: the controller may segment any message; the core joins them. */
ZTEST(nci_core, test_cmd_segmented_response_joined)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_CORE,
			.oid = T_OID_GET_CONFIG,
			.seg = 7U,
		};
		uint8_t rsp[64];
		size_t len;

		nci_test_init(t, NULL);
		define_params(t);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_ok(get_config(t, rsp, sizeof(rsp), &len), "%s", t->name);
		expect_get_config_rsp(rsp, len);
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 section 3.2.2: a response of another GID or OID is ignored, the wait goes on. */
ZTEST(nci_core, test_cmd_response_other_gid_oid_dropped)
{
	/* CORE_SET_CONFIG_RSP (other OID), RF group OID 3 (other GID), then the right one. */
	static const uint8_t other_oid[] = {0x40U, 0x02U, 0x02U, 0x00U, 0x00U};
	static const uint8_t other_gid[] = {0x41U, 0x03U, 0x02U, 0x00U, 0x00U};
	static const uint8_t right[] = {0x40U, 0x03U, 0x03U, 0x00U, 0x00U, 0x77U};
	static const struct nfcs_nci_emul_pkt raw[] = {
		{other_oid, sizeof(other_oid)},
		{other_gid, sizeof(other_gid)},
		{right, sizeof(right)},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_CORE,
			.oid = T_OID_GET_CONFIG,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = raw,
			.raw_count = ARRAY_SIZE(raw),
		};
		static const uint8_t ids[] = {0x01U, P_A};
		uint8_t rsp[16];
		size_t len;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_ok(nfcs_nci_cmd(t->dev, T_GID_CORE, T_OID_GET_CONFIG, ids, sizeof(ids), rsp,
					sizeof(rsp), &len),
			   "%s", t->name);
		zassert_equal(len, 3U);
		zassert_equal(rsp[2], 0x77U);
		nci_test_expect_no_msg(t, 10U);
	}
}

/* NCI 2.0 section 3.2.2: bytes after the last field are not an error. */
ZTEST(nci_core, test_cmd_response_extra_bytes_returned)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_CORE,
			.oid = T_OID_GET_CONFIG,
			.extra = 3U,
		};
		uint8_t rsp[64];
		size_t len;

		nci_test_init(t, NULL);
		define_params(t);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_ok(get_config(t, rsp, sizeof(rsp), &len), "%s", t->name);
		zassert_equal(len, 2U + 2U * 22U + 3U);
		zassert_equal(rsp[len - 1U], 0xEEU);
		nci_test_assert_clean(t);
	}
}

/* NCI 2.0 Table 2: a packet with an RFU Message Type is discarded. */
ZTEST(nci_core, test_cmd_rfu_mt_dropped)
{
	/* MT 100b and 111b, then the response. */
	static const uint8_t mt4[] = {0x80U, 0x03U, 0x01U, 0x55U};
	static const uint8_t mt7[] = {0xE0U, 0x00U, 0x00U};
	static const uint8_t right[] = {0x40U, 0x03U, 0x02U, 0x00U, 0x00U};
	static const struct nfcs_nci_emul_pkt raw[] = {
		{mt4, sizeof(mt4)},
		{mt7, sizeof(mt7)},
		{right, sizeof(right)},
	};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_CORE,
			.oid = T_OID_GET_CONFIG,
			.mode = NFCS_NCI_EMUL_RAW,
			.raw = raw,
			.raw_count = ARRAY_SIZE(raw),
		};
		static const uint8_t ids[] = {0x00U};
		uint8_t rsp[16];
		size_t len;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		/* An RFU packet while idle is dropped too. */
		zassert_ok(nfcs_nci_emul_queue_pkt(t->emul, mt7, sizeof(mt7), 0U));
		zassert_ok(nfcs_nci_cmd(t->dev, T_GID_CORE, T_OID_GET_CONFIG, ids, sizeof(ids), rsp,
					sizeof(rsp), &len),
			   "%s", t->name);
		zassert_equal(len, 2U);
		nci_test_expect_no_msg(t, 10U);
		nci_test_assert_clean(t);
	}
}

/*
 * A controller that does not answer: -EIO after its response time; the
 * response stays owed and the next command waits for it first (NCI 2.0
 * section 3.2.1 allows no new command before it), -EIO if it never comes,
 * without sending.
 */
ZTEST(nci_core, test_cmd_silent_controller)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_ANY,
			.oid = T_OID_ANY,
			.mode = NFCS_NCI_EMUL_SILENT,
		};
		uint32_t rsp_us = t->desc->rsp_timeout_ms * 1000U;
		uint8_t rsp[8];
		uint32_t cmds;
		size_t len;
		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		t0 = k_uptime_ticks();
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO, "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us >= rsp_us && us <= rsp_us + NCI_TEST_SLACK_US, "%s: %u us", t->name,
			     us);

		cmds = nfcs_nci_emul_cmd_count(t->emul);
		t0 = k_uptime_ticks();
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO, "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_equal(nfcs_nci_emul_cmd_count(t->emul), cmds,
			      "%s: a command was sent while a response was owed", t->name);
		zassert_true(us <= rsp_us + NCI_TEST_SLACK_US, "%s: %u us", t->name, us);
		nci_test_assert_clean(t);

		/* nfcs_nci_init() clears the debt. */
		nci_test_init(t, NULL);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len));
	}
}

/* A late response: the call gives up, the next command takes the late one first. */
ZTEST(nci_core, test_cmd_late_response_taken_by_next_cmd)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t rsp_us = t->desc->rsp_timeout_ms * 1000U;
		struct nfcs_nci_emul_script s = {
			.gid = T_GID_ANY,
			.oid = T_OID_ANY,
			.delay_us = rsp_us + 40000U,
		};
		uint8_t rsp[8];
		size_t len;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO, "%s", t->name);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		zassert_equal(len, 1U);
		zassert_equal(nfcs_nci_emul_cmd_count_of(t->emul, T_GID_ANY, T_OID_ANY), 2U);
		/* The late response is not returned as a message either. */
		nci_test_expect_no_msg(t, 10U);
		nci_test_assert_clean(t);
	}
}

/*
 * A refused write (the transport's -EAGAIN) is sent again whole after
 * write_retry_delay_ms, at most write_retries times, then -EIO (nci.h).
 */
ZTEST(nci_core, test_cmd_refused_write_resent)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint32_t delay_us = t->desc->write_retry_delay_ms * 1000U;
		uint8_t n = t->desc->write_retries;
		struct nfcs_nci_emul_stats s;
		uint8_t rsp[8];
		uint32_t pkts;
		size_t len;
		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);

		nfcs_nci_emul_refuse(t->emul, 1U);
		pkts = nfcs_nci_emul_pkt_count(t->emul);
		t0 = k_uptime_ticks();
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us >= delay_us, "%s: resent after %u us", t->name, us);
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), pkts + 1U,
			      "%s: the packet was taken more than once", t->name);

		/* All the resends used. */
		nfcs_nci_emul_refuse(t->emul, n);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);

		/* One refusal more than the resends: -EIO. */
		nfcs_nci_emul_stats_get(t->emul, &s);
		pkts = s.writes_refused;
		nfcs_nci_emul_refuse(t->emul, n + 1U);
		t0 = k_uptime_ticks();
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO, "%s", t->name);
		us = nci_test_us_since(t0);
		nfcs_nci_emul_stats_get(t->emul, &s);
		zassert_equal(s.writes_refused - pkts, n + 1U, "%s: %u attempts", t->name,
			      s.writes_refused - pkts);
		zassert_true(us >= n * delay_us, "%s: gave up after %u us", t->name, us);
		nci_test_assert_clean(t);
		nfcs_nci_emul_refuse(t->emul, 0U);
		nci_test_init(t, NULL);
	}
}

/* A packet the controller offers while a refused write waits is read before the resend. */
ZTEST(nci_core, test_cmd_refused_write_reads_first)
{
	/* CORE_GENERIC_ERROR_NTF. NCI 2.0 Table 19. */
	static const uint8_t ntf[] = {0x03U};

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t rsp[8];
		uint8_t buf[8];
		size_t len;

		nci_test_init(t, NULL);
		nfcs_nci_emul_refuse(t->emul, 1U);
		/* Visible during the wait before the resend. */
		zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_CORE, T_OID_GENERIC_ERROR, ntf,
						   sizeof(ntf),
						   t->desc->write_retry_delay_ms * 500U));
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		nci_test_expect_ntf(t, T_GID_CORE, T_OID_GENERIC_ERROR, buf, sizeof(buf), &len);
		zassert_equal(len, 1U);
		zassert_equal(buf[0], 0x03U);
		nci_test_assert_clean(t);
	}
}

/* Argument checks: -EINVAL and nothing on the bus (nci.h). */
ZTEST(nci_core, test_cmd_arguments)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t payload[256] = {0};
		uint8_t rsp[8];
		size_t len;
		uint32_t pkts;

		nci_test_init(t, NULL);
		pkts = nfcs_nci_emul_pkt_count(t->emul);
		/* GID is 4 bits, OID 6 bits. NCI 2.0 section 3.4.2. */
		zassert_equal(nfcs_nci_cmd(t->dev, 16U, 0U, NULL, 0U, rsp, sizeof(rsp), &len),
			      -EINVAL);
		zassert_equal(nfcs_nci_cmd(t->dev, 1U, 64U, NULL, 0U, rsp, sizeof(rsp), &len),
			      -EINVAL);
		zassert_equal(nfcs_nci_cmd(t->dev, 1U, 0U, payload, 256U, rsp, sizeof(rsp), &len),
			      -EINVAL);
		zassert_equal(nfcs_nci_cmd(t->dev, 1U, 0U, NULL, 1U, rsp, sizeof(rsp), &len),
			      -EINVAL);
		zassert_equal(nfcs_nci_cmd(t->dev, 1U, 0U, NULL, 0U, NULL, 8U, &len), -EINVAL);
		zassert_equal(nfcs_nci_cmd(t->dev, 1U, 0U, NULL, 0U, rsp, sizeof(rsp), NULL),
			      -EINVAL);
		/* Reset and initialisation belong to nfcs_nci_init(). */
		zassert_equal(nfcs_nci_cmd(t->dev, T_GID_CORE, T_OID_RESET, payload, 1U, rsp,
					   sizeof(rsp), &len),
			      -EINVAL);
		zassert_equal(nfcs_nci_cmd(t->dev, T_GID_CORE, T_OID_INIT, payload, 2U, rsp,
					   sizeof(rsp), &len),
			      -EINVAL);
		zassert_equal(nfcs_nci_emul_pkt_count(t->emul), pkts, "%s: something was sent",
			      t->name);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len));
	}
}

/*
 * The receive ring full of complete messages while the controller has more:
 * the core may neither write nor read; -EBUSY, nothing lost (nci.h).
 */
ZTEST(nci_core, test_cmd_ring_full_before_write)
{
	static uint8_t big[NFCS_NCI_EMUL_PKT_MAX - NFCS_NCI_EMUL_HDR_LEN];
	/* More 258-byte packets than CONFIG_NFC_STACK_NCI_RX_BUF_SIZE holds. */
	const size_t count = CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / NFCS_NCI_EMUL_PKT_MAX + 3U;

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t rsp[8];
		size_t len;
		uint32_t cmds;

		nci_test_init(t, NULL);
		for (size_t i = 0; i < count; i++) {
			memset(big, (int)i, sizeof(big));
			zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, 0x3DU, big,
							   sizeof(big), 0U));
		}
		cmds = nfcs_nci_emul_cmd_count(t->emul);
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EBUSY, "%s", t->name);
		zassert_equal(nfcs_nci_emul_cmd_count(t->emul), cmds,
			      "%s: written while the controller had a packet", t->name);
		for (size_t i = 0; i < count; i++) {
			static uint8_t buf[255];
			struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};

			zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200)), "%s: message %u",
				   t->name, i);
			zassert_equal(msg.len, 255U);
			zassert_equal(buf[0], (uint8_t)i, "%s: message %u out of order", t->name,
				      i);
		}
		nci_test_expect_no_msg(t, 10U);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		nci_test_assert_clean(t);
	}
}

/*
 * The ring fills while the command waits for its response: -EBUSY and the
 * response owed; nfcs_nci_wait_msg() drains the ring, reads the response and
 * drops it, settling the debt; the next command is sent at once (nci.h).
 */
ZTEST(nci_core, test_cmd_ring_full_while_waiting)
{
	static uint8_t big[NFCS_NCI_EMUL_PKT_MAX];
	static struct nfcs_nci_emul_pkt pre[8];
	const size_t count =
		MIN(ARRAY_SIZE(pre), CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / NFCS_NCI_EMUL_PKT_MAX + 3U);

	/* A notification of 255 octets, RF group, an OID NCI 2.0 Table 139 leaves undefined. */
	big[0] = 0x61U;
	big[1] = 0x3DU;
	big[2] = 0xFFU;
	memset(&big[3], 0x5A, 255U);
	for (size_t i = 0; i < ARRAY_SIZE(pre); i++) {
		pre[i] = (struct nfcs_nci_emul_pkt){big, sizeof(big)};
	}

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		struct nfcs_nci_emul_script s = {
			.gid = T_GID_ANY,
			.oid = T_OID_ANY,
			.pre = pre,
			.pre_count = (uint8_t)count,
		};
		uint8_t rsp[8];
		size_t len;
		int64_t t0;
		uint32_t us;

		nci_test_init(t, NULL);
		zassert_ok(nfcs_nci_emul_script(t->emul, &s));
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EBUSY, "%s", t->name);
		for (size_t i = 0; i < count; i++) {
			static uint8_t buf[255];
			struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};

			zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200)), "%s: message %u",
				   t->name, i);
			zassert_equal(msg.mt, NFCS_NCI_MT_NTF);
		}
		/* The owed response is not returned. */
		nci_test_expect_no_msg(t, 10U);
		t0 = k_uptime_ticks();
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
		us = nci_test_us_since(t0);
		zassert_true(us < t->desc->rsp_timeout_ms * 1000U, "%s: waited %u us", t->name, us);
		nci_test_assert_clean(t);
	}
}

/* Payload of the notifications that fill the ring below; one packet each. Test value. */
#define FILL_PAYLOAD 100U
/* Room the fill leaves: well under NFCS_NCI_PKT_MAX, well over the small packet. Test value. */
#define FILL_SPARE   150U

/* Queue @p count complete notifications of FILL_PAYLOAD octets, the first octet their index. */
static void queue_fill(const struct nci_target *t, size_t count)
{
	static uint8_t p[FILL_PAYLOAD];

	for (size_t i = 0; i < count; i++) {
		memset(p, (int)i, sizeof(p));
		zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, 0x3DU, p, sizeof(p), 0U));
	}
}

/* Take @p count fill notifications in order, then the one-octet one. */
static void take_fill(const struct nci_target *t, size_t count, uint8_t small)
{
	static uint8_t buf[FILL_PAYLOAD];
	struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};

	for (size_t i = 0; i < count; i++) {
		msg.cap = sizeof(buf);
		zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200)), "%s: message %u", t->name,
			   i);
		zassert_equal(msg.len, FILL_PAYLOAD, "%s: message %u", t->name, i);
		zassert_equal(buf[0], (uint8_t)i, "%s: message %u out of order", t->name, i);
	}
	msg.cap = sizeof(buf);
	zassert_ok(nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(200)), "%s: small message lost", t->name);
	zassert_equal(msg.len, 1U);
	zassert_equal(buf[0], small);
	nci_test_expect_no_msg(t, 10U);
}

/*
 * nci.h, Receive ring: "When the ring holds complete messages and has less
 * room than NFCS_NCI_PKT_MAX bytes, the core reads nothing more: the
 * controller keeps its packet and its request, and a call that needs to read
 * or to write returns -EBUSY". The refusal holds although the packet waiting
 * is one octet long. With at least NFCS_NCI_PKT_MAX free the same packet is
 * read and the command sent.
 */
ZTEST(nci_core, test_cmd_ring_refuses_read_below_one_packet)
{
	static const uint8_t small[] = {0x5EU};
	const size_t pkt = NFCS_NCI_EMUL_HDR_LEN + FILL_PAYLOAD;
	/* Complete messages that leave about FILL_SPARE bytes of the ring free. */
	const size_t full = (CONFIG_NFC_STACK_NCI_RX_BUF_SIZE - FILL_SPARE) / pkt;
	/* Fewer: they leave about NFCS_NCI_PKT_MAX + FILL_SPARE free. */
	const size_t roomy =
		(CONFIG_NFC_STACK_NCI_RX_BUF_SIZE - NFCS_NCI_EMUL_PKT_MAX - FILL_SPARE) / pkt;

	BUILD_ASSERT((CONFIG_NFC_STACK_NCI_RX_BUF_SIZE - FILL_SPARE) / (3U + FILL_PAYLOAD) + 1U <=
			     NFCS_NCI_EMUL_QUEUE_DEPTH,
		     "the fill does not fit the emulator's queue");

	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t rsp[8];
		size_t len;
		uint32_t cmds;

		nci_test_init(t, NULL);

		/* Less than one maximum packet free: refused, nothing written, the packet kept. */
		queue_fill(t, full);
		zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, 0x3DU, small, sizeof(small),
						   0U));
		cmds = nfcs_nci_emul_cmd_count(t->emul);
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EBUSY, "%s", t->name);
		zassert_equal(nfcs_nci_emul_cmd_count(t->emul), cmds,
			      "%s: written while the controller had a packet", t->name);
		zassert_true(nfcs_nci_emul_queued(t->emul) >= 1U,
			     "%s: a packet read into a ring with less than one packet free",
			     t->name);
		take_fill(t, full, small[0]);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);

		/* At least one maximum packet free: read, then the command goes. */
		queue_fill(t, roomy);
		zassert_ok(nfcs_nci_emul_queue_ntf(t->emul, T_GID_RF, 0x3DU, small, sizeof(small),
						   0U));
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s: room for a packet left",
			   t->name);
		zassert_equal(nfcs_nci_emul_queued(t->emul), 0U, "%s", t->name);
		take_fill(t, roomy, small[0]);
		nci_test_assert_clean(t);
	}
}

/* A transport read that fails during a response: -EIO (nci.h). */
ZTEST(nci_core, test_cmd_read_error)
{
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		uint8_t rsp[8];
		size_t len;

		nci_test_init(t, NULL);
		t->fail_next_read(t);
		zassert_equal(nci_test_cmd(t, rsp, sizeof(rsp), &len), -EIO, "%s", t->name);
		nci_test_init(t, NULL);
		zassert_ok(nci_test_cmd(t, rsp, sizeof(rsp), &len), "%s", t->name);
	}
}
