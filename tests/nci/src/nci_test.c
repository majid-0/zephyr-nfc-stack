/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2.2, 7.3.1, Table 78
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "log_capture.h"
#include "nci_test.h"

static struct k_timer isr_timer;
static void (*isr_fn)(void *arg);
static void *isr_arg;
static bool isr_was_isr;
static const struct device *abort_dev;
static bool timer_ready;

static void isr_expired(struct k_timer *timer)
{
	ARG_UNUSED(timer);

	isr_was_isr = k_is_in_isr();
	if (abort_dev != NULL) {
		nfcs_nci_abort(abort_dev);
	}
	if (isr_fn != NULL) {
		isr_fn(isr_arg);
	}
}

static void timer_once(void)
{
	if (!timer_ready) {
		k_timer_init(&isr_timer, isr_expired, NULL);
		timer_ready = true;
	}
}

void nci_test_abort_after(const struct device *dev, uint32_t ms)
{
	timer_once();
	k_timer_stop(&isr_timer);
	isr_fn = NULL;
	abort_dev = dev;
	k_timer_start(&isr_timer, K_MSEC(ms), K_NO_WAIT);
}

void nci_test_isr_after(uint32_t ms, void (*fn)(void *arg), void *arg)
{
	timer_once();
	k_timer_stop(&isr_timer);
	abort_dev = NULL;
	isr_fn = fn;
	isr_arg = arg;
	isr_was_isr = false;
	k_timer_start(&isr_timer, K_MSEC(ms), K_NO_WAIT);
}

void nci_test_abort_cancel(void)
{
	timer_once();
	k_timer_stop(&isr_timer);
	abort_dev = NULL;
	isr_fn = NULL;
}

bool nci_test_isr_ran_in_isr(void)
{
	return isr_was_isr;
}

void nci_fixture_before(void)
{
	nci_test_abort_cancel();
	ARRAY_FOR_EACH(nci_targets, _i) {
		const struct nci_target *t = nci_targets[_i];

		t->restart(t);
		nfcs_nci_abort_clear(t->dev);
	}
	log_capture_clear();
}

uint32_t nci_test_us_since(int64_t t0)
{
	return (uint32_t)k_ticks_to_us_floor64((uint64_t)(k_uptime_ticks() - t0));
}

int nci_test_try_init(const struct nci_target *t, bool keep, struct nfcs_nci_info *info)
{
	struct nfcs_nci_info local;

	return nfcs_nci_init(t->dev, keep, info != NULL ? info : &local);
}

void nci_test_init(const struct nci_target *t, struct nfcs_nci_info *info)
{
	int ret = nci_test_try_init(t, false, info);

	zassert_ok(ret, "%s: nfcs_nci_init() returned %d (emulator: %s)", t->name, ret,
		   nfcs_nci_emul_violation(t->emul));
}

int nci_test_cmd(const struct nci_target *t, uint8_t *rsp, size_t cap, size_t *len)
{
	static const uint8_t payload[] = {0x01U, 0x02U};

	return nfcs_nci_cmd(t->dev, T_GID_ANY, T_OID_ANY, payload, sizeof(payload), rsp, cap, len);
}

void nci_test_assert_clean(const struct nci_target *t)
{
	struct nfcs_nci_emul_stats s;

	nfcs_nci_emul_stats_get(t->emul, &s);
	zassert_equal(s.write_while_pending, 0U, "%s: %u writes while a packet waited", t->name,
		      s.write_while_pending);
	zassert_equal(s.read_while_idle, 0U, "%s: %u reads with nothing waiting", t->name,
		      s.read_while_idle);
	zassert_equal(s.cmd_before_rsp, 0U, "%s: %u commands before the previous response", t->name,
		      s.cmd_before_rsp);
	zassert_equal(s.data_without_credit, 0U, "%s: %u data packets without a credit", t->name,
		      s.data_without_credit);
	zassert_equal(s.violations, 0U, "%s: %u breaches, first: %s", t->name, s.violations,
		      nfcs_nci_emul_violation(t->emul));
}

void nci_test_expect_ntf(const struct nci_target *t, uint8_t gid, uint8_t oid, uint8_t *buf,
			 size_t cap, size_t *len)
{
	struct nfcs_nci_msg msg = {.payload = buf, .cap = cap};
	int ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(500));

	zassert_ok(ret, "%s: wait_msg returned %d", t->name, ret);
	zassert_equal(msg.mt, NFCS_NCI_MT_NTF, "%s: not a notification (mt %u)", t->name, msg.mt);
	zassert_equal(msg.gid, gid, "%s: gid %u, expected %u", t->name, msg.gid, gid);
	zassert_equal(msg.oid, oid, "%s: oid 0x%02x, expected 0x%02x", t->name, msg.oid, oid);
	if (len != NULL) {
		*len = msg.len;
	}
}

void nci_test_expect_no_msg(const struct nci_target *t, uint32_t ms)
{
	uint8_t buf[8];
	struct nfcs_nci_msg msg = {.payload = buf, .cap = sizeof(buf)};
	int ret = nfcs_nci_wait_msg(t->dev, &msg, K_MSEC(ms));

	zassert_equal(ret, -EAGAIN, "%s: wait_msg returned %d (mt %u gid %u oid 0x%02x)", t->name,
		      ret, msg.mt, msg.gid, msg.oid);
}

void nci_test_activate(const struct nci_target *t, uint8_t max_payload, uint8_t credits)
{
	uint8_t buf[32];
	size_t len;

	/* An ISO-DEP RF Interface (NCI 2.0 Table 134), as an RF_INTF_ACTIVATED_NTF says. */
	zassert_ok(nfcs_nci_emul_activate(t->emul, 0x02U, max_payload, credits, 0U));
	nci_test_expect_ntf(t, T_GID_RF, T_OID_RF_INTF_ACT, buf, sizeof(buf), &len);
	/* The notification is returned as it came. NCI 2.0 Table 78. */
	zassert_true(len >= 6U, "%s: activation of %u octets", t->name, len);
	zassert_equal(buf[1], 0x02U);
	zassert_equal(buf[4], max_payload);
	zassert_equal(buf[5], credits);
}
