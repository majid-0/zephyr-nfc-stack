/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Appendix B.2;
 *          include/nfc_stack/stack.h (nfcs_stop()) and rw.h (nfcs_rw_write_ndef())
 */

/* nfcs_stop() from a second thread while the pump thread writes a long message. */

#include <zephyr/kernel.h>

#include "itest.h"

#define STOPPER_STACK_SIZE 2048

/* WRITEs the tag has carried out before the stopper calls nfcs_stop(). */
#define WRITES_BEFORE_STOP 3U

static K_THREAD_STACK_DEFINE(stopper_stack, STOPPER_STACK_SIZE);
static struct k_thread stopper;
static volatile int stop_ret;
static volatile unsigned int writes_at_stop;

static void stopper_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	/* The pump thread blocks in every exchange, so this thread gets to look. */
	while (tag.writes_done < WRITES_BEFORE_STOP) {
		k_sleep(K_USEC(200));
	}
	writes_at_stop = tag.writes_done;
	stop_ret = nfcs_stop(&it_stack);
}

/*
 * rw.h: a stop during the call is -ECANCELED. stack.h: nfcs_stop() returns
 * 0 once no thread is in the backend and the chip is idle, the target
 * dropped; nfcs_process() then says the stack is not started (-EBUSY). The
 * old message is gone and the tag shows an empty NDEF Message TLV (rw.h,
 * "What a failed call leaves on the tag").
 */
ZTEST(it_stop, test_stop_during_long_write)
{
	static struct img im;
	static struct exp_writes x;
	static uint8_t msg[260];
	uint8_t old[10];
	uint8_t l;
	struct nfcs_event evt;
	int ret;

	it_msg_fill(17, old, sizeof(old));
	it_msg_fill(18, msg, sizeof(msg));
	it_img_b2(&im, 0x24U, old, sizeof(old));
	oracle_write(&pristine, &im, msg, sizeof(msg), &x);
	zassert_true(x.count > WRITES_BEFORE_STOP + 2U, "%zu WRITEs only", x.count);
	it_card_add(0, it_id1, sizeof(it_id1), &tag);

	it_start();
	(void)it_find(it_id1, sizeof(it_id1));
	t2t_tag_clear_log(&tag);
	stop_ret = 1;
	k_thread_create(&stopper, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack),
			stopper_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(0), 0, K_NO_WAIT);

	ret = nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg));
	zassert_ok(k_thread_join(&stopper, K_SECONDS(30)));
	zassert_equal(ret, -ECANCELED, "nfcs_rw_write_ndef() returned %d", ret);
	zassert_equal(stop_ret, 0, "nfcs_stop() returned %d", stop_ret);

	zassert_equal(nfcs_process(&it_stack, &evt, K_NO_WAIT), -EBUSY);
	it_expect_idle_power();
	/* At most the WRITE on air when the stop came was carried out after it. */
	zassert_true(tag.writes_done <= writes_at_stop + 1U, "%u WRITEs after the stop",
		     tag.writes_done - writes_at_stop);
	zassert_true(tag.writes_done < x.count, "the write ran to its end");
	t2t_tag_get(&tag, &im.areas, im.t + 1U, &l, 1U);
	zassert_equal(l, 0x00U, "length byte %02x", l);
	zassert_equal(nfcs_stop(&it_stack), -EALREADY);
}

ZTEST_SUITE(it_stop, NULL, NULL, it_before, it_after, NULL);
