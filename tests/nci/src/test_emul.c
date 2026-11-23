/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.1, 3.2.2, 3.4, 3.5, 4.1-4.3, 4.4.4, 7.3.1,
 *          12.3.1, Tables 5-12, 18, 78, 129
 */

/*
 * The generic emulated controller on its own, through its packet face, with
 * no core in front: it must behave as NCI 2.0 says before it can judge the
 * core.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "nci_emul.h"

static struct nfcs_nci_emul emul;
static int pending_rises;

static void pending_changed(struct nfcs_nci_emul *e, bool pending)
{
	ARG_UNUSED(e);
	pending_rises += pending ? 1 : 0;
}

static const struct nfcs_nci_emul_ops ops = {
	.pending_changed = pending_changed,
};

static void *emul_setup(void)
{
	nfcs_nci_emul_init(&emul, &ops, NULL);

	return NULL;
}

static void emul_before(void *f)
{
	ARG_UNUSED(f);
	nfcs_nci_emul_restart(&emul);
	pending_rises = 0;
}

static void write_ok(const uint8_t *pkt, size_t len)
{
	zassert_ok(nfcs_nci_emul_host_write(&emul, pkt, len));
}

static size_t read_pkt(uint8_t *buf)
{
	size_t len = 0U;

	zassert_true(nfcs_nci_emul_pending(&emul), "nothing pending");
	zassert_ok(nfcs_nci_emul_host_read(&emul, buf, NFCS_NCI_EMUL_PKT_MAX, &len));

	return len;
}

static void expect_pkt(const uint8_t *want, size_t want_len)
{
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	size_t len = read_pkt(buf);

	zassert_equal(len, want_len, "packet of %u bytes, expected %u", len, want_len);
	zassert_mem_equal(buf, want, want_len);
}

static void reset_and_init(void)
{
	static const uint8_t reset[] = {0x20U, 0x00U, 0x01U, 0x01U};
	static const uint8_t init[] = {0x20U, 0x01U, 0x02U, 0x00U, 0x00U};
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];

	write_ok(reset, sizeof(reset));
	(void)read_pkt(buf);
	(void)read_pkt(buf);
	write_ok(init, sizeof(init));
	(void)read_pkt(buf);
	zassert_false(nfcs_nci_emul_pending(&emul));
}

/* NCI 2.0 sections 4.1, 4.2: the exchange, field by field. */
ZTEST(nci_emul, test_emul_reset_and_init)
{
	static const uint8_t reset[] = {0x20U, 0x00U, 0x01U, 0x01U};
	static const uint8_t reset_rsp[] = {0x40U, 0x00U, 0x01U, 0x00U};
	/* Trigger 0x02, Configuration Status 0x01, NCI 2.0, manufacturer 0, 2 bytes. Table 5. */
	static const uint8_t reset_ntf[] = {0x60U, 0x00U, 0x07U, 0x02U, 0x01U,
					    0x20U, 0x00U, 0x02U, 0xC1U, 0xC2U};
	static const uint8_t init[] = {0x20U, 0x01U, 0x02U, 0x00U, 0x00U};
	/* Table 8 with the emulator's defaults: 255, NFC-V 64, Frame and ISO-DEP. */
	static const uint8_t init_rsp[] = {0x40U, 0x01U, 0x12U, 0x00U, 0x00U, 0x00U, 0x00U,
					   0x00U, 0x00U, 0x00U, 0x00U, 0xFFU, 0x00U, 0x00U,
					   0x40U, 0x00U, 0x02U, 0x01U, 0x00U, 0x02U, 0x00U};
	struct nfcs_nci_emul_stats s;

	zassert_false(nfcs_nci_emul_pending(&emul));
	write_ok(reset, sizeof(reset));
	expect_pkt(reset_rsp, sizeof(reset_rsp));
	expect_pkt(reset_ntf, sizeof(reset_ntf));
	write_ok(init, sizeof(init));
	expect_pkt(init_rsp, sizeof(init_rsp));
	zassert_false(nfcs_nci_emul_pending(&emul));
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.violations, 0U, "%s", nfcs_nci_emul_violation(&emul));
	zassert_equal(s.resets, 1U);
	zassert_equal(pending_rises, 3, "request rose %d times", pending_rises);
	zassert_equal(nfcs_nci_emul_cmd_count(&emul), 2U);
}

/* NCI 2.0 Table 5: Reset Type 0x00 keeps the configuration (status 0x00 by default). */
ZTEST(nci_emul, test_emul_keep_configuration)
{
	static const uint8_t reset[] = {0x20U, 0x00U, 0x01U, 0x00U};
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];

	write_ok(reset, sizeof(reset));
	(void)read_pkt(buf);
	(void)read_pkt(buf);
	zassert_equal(buf[4], 0x00U);
}

/* NCI 2.0 sections 3.2.1, 4.2, 12.3.1: the detectors. */
ZTEST(nci_emul, test_emul_detectors)
{
	static const uint8_t reset[] = {0x20U, 0x00U, 0x01U, 0x01U};
	static const uint8_t other[] = {0x21U, 0x3EU, 0x00U};
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	size_t len;
	struct nfcs_nci_emul_stats s;

	/* A command before initialisation. NCI 2.0 section 4.2. */
	write_ok(other, sizeof(other));
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.violations, 1U);
	(void)read_pkt(buf);
	zassert_equal(buf[3], 0x06U, "SEMANTIC_ERROR expected");

	/* A write while a packet waits, a while after it became visible. */
	nfcs_nci_emul_restart(&emul);
	write_ok(reset, sizeof(reset));
	k_busy_wait(500U);
	write_ok(other, sizeof(other));
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.write_while_pending, 1U);
	/* And a command before the previous response was read. */
	zassert_equal(s.cmd_before_rsp, 1U);

	/* A read with nothing waiting. */
	nfcs_nci_emul_restart(&emul);
	zassert_equal(nfcs_nci_emul_host_read(&emul, buf, sizeof(buf), &len), -ENODATA);
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.read_while_idle, 1U);

	/* A packet whose length differs from its header. */
	nfcs_nci_emul_restart(&emul);
	zassert_ok(nfcs_nci_emul_host_write(&emul, reset, 3U));
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.violations, 1U);
}

/* NCI 2.0 section 3.5: the reassembly checks of host commands. */
ZTEST(nci_emul, test_emul_command_segments)
{
	struct nfcs_nci_emul_init_info ii;
	uint8_t seg[3U + 32U];
	uint8_t last[3U + 4U];
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	struct nfcs_nci_emul_cmd c;
	struct nfcs_nci_emul_stats s;

	nfcs_nci_emul_init_info_get(&emul, &ii);
	ii.max_ctrl_payload = 32U;
	nfcs_nci_emul_init_info_set(&emul, &ii);
	reset_and_init();

	/* Right: 32 + 4, same GID and OID, PBF 1 then 0. */
	memset(seg, 0x11, sizeof(seg));
	seg[0] = 0x31U;
	seg[1] = 0x3EU;
	seg[2] = 32U;
	memset(last, 0x22, sizeof(last));
	last[0] = 0x21U;
	last[1] = 0x3EU;
	last[2] = 4U;
	write_ok(seg, sizeof(seg));
	zassert_false(nfcs_nci_emul_pending(&emul), "answered a segment");
	write_ok(last, sizeof(last));
	(void)read_pkt(buf);
	zassert_ok(nfcs_nci_emul_cmd_get(&emul, nfcs_nci_emul_cmd_count(&emul) - 1U, &c));
	zassert_equal(c.segments, 2U);
	zassert_equal(c.len, 36U);
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.violations, 0U, "%s", nfcs_nci_emul_violation(&emul));

	/* A first segment shorter than the maximum. */
	seg[2] = 31U;
	write_ok(seg, sizeof(seg) - 1U);
	write_ok(last, sizeof(last));
	(void)read_pkt(buf);
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.violations, 1U);

	/* A last segment of another OID. */
	seg[2] = 32U;
	last[1] = 0x3DU;
	write_ok(seg, sizeof(seg));
	write_ok(last, sizeof(last));
	(void)read_pkt(buf);
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.violations, 2U);

	/* A whole packet over the maximum. */
	{
		uint8_t big[3U + 40U] = {0x21U, 0x3EU, 40U};

		write_ok(big, sizeof(big));
		(void)read_pkt(buf);
		nfcs_nci_emul_stats_get(&emul, &s);
		zassert_equal(s.violations, 3U);
	}
}

/* NCI 2.0 section 4.3: CORE_SET_CONFIG and CORE_GET_CONFIG, the write counter. */
ZTEST(nci_emul, test_emul_configuration)
{
	static const uint8_t def[] = {0x01U, 0x02U};
	/* SET 0x30 = AA BB and unknown 0x31. */
	static const uint8_t set[] = {0x20U, 0x02U, 0x09U, 0x02U, 0x30U, 0x02U,
				      0xAAU, 0xBBU, 0x31U, 0x01U, 0x00U, 0x00U};
	/* INVALID_PARAM, one ID, 0x31. Table 11. */
	static const uint8_t set_rsp[] = {0x40U, 0x02U, 0x03U, 0x09U, 0x01U, 0x31U};
	static const uint8_t get[] = {0x20U, 0x03U, 0x02U, 0x01U, 0x30U};
	static const uint8_t get_rsp[] = {0x40U, 0x03U, 0x06U, 0x00U, 0x01U,
					  0x30U, 0x02U, 0xAAU, 0xBBU};
	static const uint8_t get_bad[] = {0x20U, 0x03U, 0x03U, 0x02U, 0x30U, 0x32U};
	/* Only the unknown ID, Len 0. Section 4.3.2. */
	static const uint8_t get_bad_rsp[] = {0x40U, 0x03U, 0x04U, 0x09U, 0x01U, 0x32U, 0x00U};
	uint8_t val[4];
	size_t len;
	struct nfcs_nci_emul_stats s;

	zassert_ok(nfcs_nci_emul_cfg_define(&emul, 0x30U, def, sizeof(def), false));
	reset_and_init();
	/* The set has a stray octet after its parameters: length 9 holds 8 + 1. */
	write_ok(set, 3U + 9U);
	expect_pkt(set_rsp, sizeof(set_rsp));
	zassert_ok(nfcs_nci_emul_cfg_get(&emul, 0x30U, val, sizeof(val), &len));
	zassert_equal(len, 2U);
	zassert_equal(val[0], 0xAAU);
	zassert_equal(nfcs_nci_emul_cfg_writes(&emul, 0x30U), 1U);
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.cfg_sets, 1U);
	write_ok(get, sizeof(get));
	expect_pkt(get_rsp, sizeof(get_rsp));
	write_ok(get_bad, sizeof(get_bad));
	expect_pkt(get_bad_rsp, sizeof(get_bad_rsp));

	/* Reset Configuration brings a volatile parameter back to its default. NCI 2.0 4.1. */
	reset_and_init();
	zassert_ok(nfcs_nci_emul_cfg_get(&emul, 0x30U, val, sizeof(val), &len));
	zassert_equal(val[0], 0x01U);
}

/* Scripts: silent, late, segmented with bytes appended, raw, packets before. */
ZTEST(nci_emul, test_emul_scripts)
{
	static const uint8_t cmd[] = {0x21U, 0x3EU, 0x00U};
	static const uint8_t ntf[] = {0x60U, 0x07U, 0x01U, 0x03U};
	static const struct nfcs_nci_emul_pkt pre[] = {{ntf, sizeof(ntf)}};
	struct nfcs_nci_emul_script s = {.gid = 0x1U, .oid = 0x3EU};
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	size_t len;

	reset_and_init();

	s.mode = NFCS_NCI_EMUL_SILENT;
	zassert_ok(nfcs_nci_emul_script(&emul, &s));
	write_ok(cmd, sizeof(cmd));
	k_busy_wait(1000U);
	zassert_false(nfcs_nci_emul_pending(&emul), "a silent command was answered");

	reset_and_init();
	s.mode = NFCS_NCI_EMUL_DEFAULT;
	s.delay_us = 20000U;
	s.seg = 1U;
	s.extra = 2U;
	s.pre = pre;
	s.pre_count = 1U;
	zassert_ok(nfcs_nci_emul_script(&emul, &s));
	write_ok(cmd, sizeof(cmd));
	zassert_false(nfcs_nci_emul_pending(&emul), "a late answer came at once");
	k_sleep(K_MSEC(25));
	expect_pkt(ntf, sizeof(ntf));
	/* SYNTAX_ERROR, EE, EE in three packets of one octet. */
	len = read_pkt(buf);
	zassert_equal(len, 4U);
	zassert_equal(buf[0], 0x51U);
	zassert_equal(buf[3], 0x05U);
	len = read_pkt(buf);
	zassert_equal(buf[0], 0x51U);
	len = read_pkt(buf);
	zassert_equal(buf[0], 0x41U);
	zassert_equal(buf[3], 0xEEU);
	zassert_false(nfcs_nci_emul_pending(&emul));

	reset_and_init();
	memset(&s, 0, sizeof(s));
	s.gid = 0x1U;
	s.oid = 0x3EU;
	s.mode = NFCS_NCI_EMUL_RAW;
	s.raw = pre;
	s.raw_count = 1U;
	zassert_ok(nfcs_nci_emul_script(&emul, &s));
	write_ok(cmd, sizeof(cmd));
	expect_pkt(ntf, sizeof(ntf));
	zassert_false(nfcs_nci_emul_pending(&emul));
	zassert_equal(nfcs_nci_emul_scripts_left(&emul), 0U);
}

/* NCI 2.0 sections 3.6, 4.4.4, Table 78: the Static RF Connection and its credits. */
ZTEST(nci_emul, test_emul_credits)
{
	static const uint8_t data[] = {0x00U, 0x00U, 0x02U, 0xD0U, 0xD1U};
	/* CORE_CONN_CREDITS_NTF: one entry, Conn ID 0, one credit. Table 18. */
	static const uint8_t credit_ntf[] = {0x60U, 0x06U, 0x03U, 0x01U, 0x00U, 0x01U};
	uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];
	struct nfcs_nci_emul_stats s;
	size_t len;

	reset_and_init();
	/* Data before activation. NCI 2.0 section 3.6. */
	write_ok(data, sizeof(data));
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.violations, 1U);
	nfcs_nci_emul_restart(&emul);
	reset_and_init();

	zassert_ok(nfcs_nci_emul_activate(&emul, 0x02U, 255U, 1U, 0U));
	zassert_false(nfcs_nci_emul_conn_open(&emul), "opened before the host read it");
	len = read_pkt(buf);
	zassert_equal(len, 3U + 11U);
	zassert_equal(buf[0], 0x61U);
	zassert_equal(buf[1], 0x05U);
	zassert_equal(buf[3 + 4], 255U);
	zassert_equal(buf[3 + 5], 1U);
	zassert_true(nfcs_nci_emul_conn_open(&emul));
	zassert_equal(nfcs_nci_emul_credits(&emul), 1U);

	write_ok(data, sizeof(data));
	zassert_equal(nfcs_nci_emul_credits(&emul), 0U);
	expect_pkt(credit_ntf, sizeof(credit_ntf));
	zassert_equal(nfcs_nci_emul_credits(&emul), 1U);
	zassert_equal(nfcs_nci_emul_data_count(&emul), 1U);

	/* Withheld: a second packet without the credit is flagged. */
	nfcs_nci_emul_credit_mode(&emul, NFCS_NCI_EMUL_CREDIT_WITHHOLD, 0U);
	write_ok(data, sizeof(data));
	write_ok(data, sizeof(data));
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.data_without_credit, 1U);

	/* A credit in the CR field of a data packet. Section 3.4.3. */
	zassert_ok(nfcs_nci_emul_queue_data(&emul, 0U, 1U, data, 2U, 0U));
	len = read_pkt(buf);
	zassert_equal(buf[1], 0x01U);
	zassert_equal(nfcs_nci_emul_credits(&emul), 1U);

	zassert_ok(nfcs_nci_emul_deactivate(&emul, 0x00U, 0x00U, 0U));
	(void)read_pkt(buf);
	zassert_false(nfcs_nci_emul_conn_open(&emul));
}

/* Refused writes, boot time, power off. */
ZTEST(nci_emul, test_emul_refuse_boot_power)
{
	static const uint8_t reset[] = {0x20U, 0x00U, 0x01U, 0x01U};
	struct nfcs_nci_emul_stats s;

	nfcs_nci_emul_refuse(&emul, 2U);
	zassert_true(nfcs_nci_emul_write_refused_next(&emul));
	zassert_equal(nfcs_nci_emul_host_write(&emul, reset, sizeof(reset)), -EAGAIN);
	zassert_equal(nfcs_nci_emul_host_write(&emul, reset, sizeof(reset)), -EAGAIN);
	zassert_false(nfcs_nci_emul_write_refused_next(&emul));
	zassert_equal(nfcs_nci_emul_pkt_count(&emul), 0U);

	nfcs_nci_emul_hard_reset(&emul, 5000U);
	zassert_equal(nfcs_nci_emul_host_write(&emul, reset, sizeof(reset)), -EAGAIN);
	k_busy_wait(6000U);
	write_ok(reset, sizeof(reset));
	nfcs_nci_emul_stats_get(&emul, &s);
	zassert_equal(s.writes_not_ready, 1U);

	nfcs_nci_emul_power_off(&emul);
	zassert_false(nfcs_nci_emul_pending(&emul));
	zassert_equal(nfcs_nci_emul_host_write(&emul, reset, sizeof(reset)), -EAGAIN);

	/* The power-on notification at the end of the boot. NCI 2.0 Table 5. */
	nfcs_nci_emul_power_on_ntf(&emul, true);
	nfcs_nci_emul_hard_reset(&emul, 2000U);
	zassert_false(nfcs_nci_emul_pending(&emul));
	k_sleep(K_MSEC(3));
	zassert_true(nfcs_nci_emul_pending(&emul));
	{
		uint8_t buf[NFCS_NCI_EMUL_PKT_MAX];

		(void)read_pkt(buf);
		zassert_equal(buf[3], 0x01U);
	}
}

ZTEST_SUITE(nci_emul, NULL, emul_setup, emul_before, NULL, NULL);
