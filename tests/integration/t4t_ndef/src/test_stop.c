/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) Table 4
 *          (the least MLe); include/nfc_stack/stack.h (nfcs_stop()) and rw.h
 *          (nfcs_rw_read_ndef())
 */

/* nfcs_stop() from a second thread while the pump thread reads a long message. */

#include <zephyr/kernel.h>

#include <string.h>

#include "itest.h"

#define STOPPER_STACK_SIZE 2048

/* ReadBinary commands the tag has answered before the stopper calls nfcs_stop(). */
#define READS_BEFORE_STOP 12U

/* The least MLe, 000Fh (T4TOP Table 4): the most ReadBinary commands for a message. */
#define MLE_MIN 0x000FU

/* A byte the message never holds where it is checked, for "not written". */
#define UNTOUCHED 0xEEU

static K_THREAD_STACK_DEFINE(stopper_stack, STOPPER_STACK_SIZE);
static struct k_thread stopper;
static volatile int stop_ret;
static volatile unsigned int reads_at_stop;

static void stopper_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	/* The pump thread blocks in every exchange, so this thread gets to look. */
	while (it_tag.reads < READS_BEFORE_STOP) {
		k_sleep(K_USEC(200));
	}
	reads_at_stop = it_tag.reads;
	stop_ret = nfcs_stop(&it_stack);
}

/*
 * rw.h nfcs_rw_read_ndef(): a stop during the call is -ECANCELED, the bytes
 * read so far stay in the buffer, in order from the first. stack.h
 * nfcs_stop(): 0 once no thread is in the backend and the chip is idle, the
 * target dropped; nfcs_process() then says the stack is not started
 * (-EBUSY), and a second stop is -EALREADY. At most the exchange under way
 * when the stop came is carried out after it; the tag is unchanged.
 */
ZTEST(it_stop, test_stop_during_long_read)
{
	struct t4t_cc_spec spec = it_spec_b_size(0x1000U);
	static uint8_t msg[2000];
	static uint8_t buf[sizeof(msg)];
	struct nfcs_event evt;
	size_t len = 0;
	size_t k = 0;
	int ret;

	spec.mle = MLE_MIN;
	it_msg_fill(30, msg, sizeof(msg));
	it_tag_setup(&spec, msg, sizeof(msg));
	it_card_add();

	it_start();
	(void)it_find();
	t4t_tag_clear_log(&it_tag);
	memset(buf, UNTOUCHED, sizeof(buf));
	stop_ret = 1;
	k_thread_create(&stopper, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack),
			stopper_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(0), 0, K_NO_WAIT);

	ret = nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len);
	zassert_ok(k_thread_join(&stopper, K_SECONDS(30)));
	zassert_equal(ret, -ECANCELED, "nfcs_rw_read_ndef() returned %d", ret);
	zassert_equal(stop_ret, 0, "nfcs_stop() returned %d", stop_ret);

	zassert_equal(nfcs_process(&it_stack, &evt, K_NO_WAIT), -EBUSY);
	it_expect_idle_power();
	zassert_true(it_tag.reads <= reads_at_stop + 1U, "%u ReadBinary after the stop",
		     it_tag.reads - reads_at_stop);
	zassert_true(it_tag.reads < 2U + DIV_ROUND_UP(sizeof(msg), MLE_MIN),
		     "the read ran to its end");
	while (k < sizeof(msg) && buf[k] == msg[k]) {
		k++;
	}
	zassert_true(k < sizeof(msg), "the whole message in the buffer");
	for (size_t i = k; i < sizeof(buf); i++) {
		zassert_equal(buf[i], UNTOUCHED, "byte %zu written out of order", i);
	}
	zassert_equal(it_tag.updates, 0);
	it_expect_unchanged();
	zassert_equal(nfcs_stop(&it_stack), -EALREADY);
}

ZTEST_SUITE(it_stop, NULL, NULL, it_before, it_after, NULL);
