/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: include/nfc_stack/stack.h, rw.h and xfer.h (the contract under test)
 */

/* Tags that leave during a call, and nfcs_stop() from another thread. */

#include <zephyr/kernel.h>

#include "itest.h"

/*
 * rw.h: a target that has left shows as -ETIMEDOUT or -ENOTCONN and stays
 * the active target until it is released; on an ISO-DEP target the session
 * is then over (-EPROTO, nothing sent) until it is released and found again.
 */
ZTEST(pn7160_failures, test_t2t_leaves_mid_read)
{
	static uint8_t buf[IT_MSG_MAX];
	uint8_t msg[100];
	size_t len;
	struct nfcs_event evt;
	int ret;

	it_msg_fill(10, msg, sizeof(msg));
	it_t2t_add(128U, msg, sizeof(msg));
	it_start();
	(void)it_find();
	nfcs_nci_emul_rf_leave_after(it_nci(), 0, 3U);
	ret = nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len);
	zassert_true(ret == -ETIMEDOUT || ret == -ENOTCONN, "%d", ret);
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_SLEEP));
	zassert_equal(nfcs_process(&it_stack, &evt, K_MSEC(100)), -EAGAIN);
}

ZTEST(pn7160_failures, test_t4t_leaves_mid_write)
{
	static uint8_t buf[IT_MSG_MAX];
	uint8_t old[20];
	uint8_t msg[700];
	size_t len;
	int ret;

	it_msg_fill(11, old, sizeof(old));
	it_msg_fill(12, msg, sizeof(msg));
	it_t4t_add(0x0400U, old, sizeof(old));
	it_start();
	(void)it_find();
	nfcs_nci_emul_rf_leave_after(it_nci(), 1, 6U);
	ret = nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg));
	zassert_equal(ret, -ETIMEDOUT, "%d", ret);
	/* rw.h: the session is over; nothing is sent. */
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -EPROTO);
	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	/* Back in the field: found again, and it shows no message (rw.h, a failed write). */
	nfcs_nci_emul_rf_return(it_nci(), 1);
	(void)it_find();
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
}

/*
 * nfcs_stop() runs the backend's stop() in this thread: the NCI core's
 * commands, and under them the emulated chip's handlers.
 */
#define STOPPER_STACK_SIZE 8192

static K_THREAD_STACK_DEFINE(stopper_stack, STOPPER_STACK_SIZE);
static struct k_thread stopper;
static volatile int stop_ret;

static void stopper_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	k_sleep(K_MSEC(50));
	stop_ret = nfcs_stop(&it_stack);
}

static void stopper_run(void)
{
	stop_ret = 1;
	k_thread_create(&stopper, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack),
			stopper_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(0), 0, K_NO_WAIT);
}

/*
 * stack.h nfcs_stop(): from another thread, while a read waits for an answer
 * that does not come: the read returns -ECANCELED, the stop 0, and the
 * controller is back in RFST_IDLE.
 */
ZTEST(pn7160_failures, test_stop_during_read)
{
	static uint8_t buf[IT_MSG_MAX];
	uint8_t msg[300];
	size_t len;
	struct nfcs_event evt;
	int ret;

	it_msg_fill(13, msg, sizeof(msg));
	it_t4t_add(0x0400U, msg, sizeof(msg));
	it_start();
	(void)it_find();
	nfcs_nci_emul_rf_fault(it_nci(), 1, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 3U, 1U);
	stopper_run();
	ret = nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len);
	zassert_ok(k_thread_join(&stopper, K_SECONDS(10)));
	zassert_equal(ret, -ECANCELED, "nfcs_rw_read_ndef() returned %d", ret);
	zassert_equal(stop_ret, 0, "nfcs_stop() returned %d", stop_ret);
	zassert_equal(nfcs_process(&it_stack, &evt, K_NO_WAIT), -EBUSY);
	zassert_equal(nfcs_nci_emul_rf_state(it_nci()), NFCS_NCI_EMUL_RFST_IDLE);
	zassert_equal(nfcs_stop(&it_stack), -EALREADY);
	/* Started again, the tag is found and read. */
	it_start();
	(void)it_find();
	it_read_expect(msg, sizeof(msg));
}

/* stack.h nfcs_process(): K_FOREVER on an empty field; nfcs_stop() ends the wait. */
ZTEST(pn7160_failures, test_stop_during_discovery)
{
	struct nfcs_event evt;
	int ret;

	it_start();
	stopper_run();
	ret = nfcs_process(&it_stack, &evt, K_FOREVER);
	zassert_ok(k_thread_join(&stopper, K_SECONDS(10)));
	zassert_equal(ret, -ECANCELED, "%d", ret);
	zassert_equal(stop_ret, 0);
	zassert_equal(nfcs_nci_emul_rf_state(it_nci()), NFCS_NCI_EMUL_RFST_IDLE);
}

ZTEST_SUITE(pn7160_failures, NULL, NULL, it_before, it_after, NULL);
