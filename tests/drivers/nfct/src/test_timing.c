/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.2 (Figures 69 and 70), 8.13.4,
 *          8.13.6, 8.13.8 and 8.13.14.71 (AUTOCOLRESCONFIG);
 *          NFC Forum Digital Protocol 2.3, sections 6.6.2 (ALL_REQ) and 6.9.1 (Table 21, SLP_REQ);
 *          NFC Forum Type 2 Tag Operation 1.1, sections 5.1 (READ) and 5.2 (WRITE)
 */

/*
 * What the peripheral needs at once, before the owner thread runs: the
 * receiver armed at SELECTED, MAXLEN back after a short answer, and
 * collision resolution answering again after every way back to idle or sleep.
 */

#include <errno.h>

#include "common.h"

static const uint8_t read4[2] = {0x30, 0x04};
static const uint8_t slp_req[2] = {0x50, 0x00};

/* Taken back to idle or sleep: the next ALL_REQ is answered by the peripheral. */
static void reselect(enum nfct_model_state want)
{
	uint8_t sel_res = 0xFF;

	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	zassert_equal(nfct_model_state(), want, "state %d", nfct_model_state());
	zassert_equal(nfct_model_reader_activate(&sel_res), 0, "ALL_REQ not answered");
	zassert_equal(sel_res, t_id4.sel_res);
	t_expect(NFCT_EVT_SELECTED);
	zassert_equal(nfct_model_violations(), 0U, "model: %s", nfct_model_violation_reason());
}

ZTEST(nfct, test_answers_all_req_after_every_way_back)
{
	static const uint8_t answer = 0x0A;

	t_selected(&t_id4);
	/* SLP_REQ received as a frame. */
	t_send(slp_req, 16U, NFCT_MODEL_CRC);
	t_expect(NFCT_EVT_SLEEP);
	reselect(NFCT_MODEL_SLEEP);
	/* An answer, then sleep; an answer, then idle. */
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, &answer, 4U, NFCT_SEND_THEN_SLEEP), 0);
	reselect(NFCT_MODEL_SLEEP);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, &answer, 4U, NFCT_SEND_THEN_IDLE), 0);
	reselect(NFCT_MODEL_IDLE);
	/* No answer, then sleep; no answer, then idle. */
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_SLEEP), 0);
	reselect(NFCT_MODEL_SLEEP);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_IDLE), 0);
	reselect(NFCT_MODEL_IDLE);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_model_frames_lost(), 0U);
	zassert_true(nfct_model_clock_on());
}

ZTEST(nfct, test_receiver_armed_at_selected_with_a_field_at_start)
{
	uint8_t sel_res;

	/* The field is there before listening starts; nobody calls nfct_wait() yet. */
	nfct_model_field(true);
	t_listen(&t_id4);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_true(nfct_model_rx_ready(), "receiver not armed at SELECTED (8.13.6)");
	/* The reader's first command right after SEL_RES. */
	t_send(read4, 16U, NFCT_MODEL_CRC);
	zassert_equal(nfct_model_frames_lost(), 0U);
	/* Reported in order, one per wait. */
	t_expect(NFCT_EVT_FIELD_ON);
	t_expect(NFCT_EVT_SELECTED);
	t_expect(NFCT_EVT_FRAME);
	zassert_mem_equal(t_rx, read4, sizeof(read4));
	zassert_equal(t_evt.rx_bits, 16U);
	zassert_equal(nfct_send(t_dev, read4, 8U, 0U), 0);
}

ZTEST(nfct, test_receiver_armed_at_selected_before_the_wait)
{
	uint8_t sel_res;

	t_listen(&t_id4);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_true(nfct_model_rx_ready(), "receiver not armed at SELECTED (8.13.6)");
	t_send(read4, 16U, NFCT_MODEL_CRC);
	zassert_equal(nfct_model_frames_lost(), 0U);
	t_expect(NFCT_EVT_SELECTED);
	t_expect(NFCT_EVT_FRAME);
	zassert_mem_equal(t_rx, read4, sizeof(read4));
}

/*
 * The answer goes out from a preemptible thread; a more urgent one is made
 * ready at STARTED and stays busy past the end of the answer, so the sending
 * thread cannot run between STARTED and TXFRAMEEND.
 */
#define SENDER_PRIO 6
#define HOG_PRIO    5
#define HOG_US      3000U
static K_SEM_DEFINE(hog_go, 0, 1);
static K_THREAD_STACK_DEFINE(sender_stack, 1024);
static struct k_thread sender;
static int sender_ret;

static void hog_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	for (;;) {
		(void)k_sem_take(&hog_go, K_FOREVER);
		k_busy_wait(HOG_US);
	}
}

K_THREAD_DEFINE(hog, 512, hog_entry, NULL, NULL, NULL, HOG_PRIO, 0, 0);

static void hog_on_started(void)
{
	k_sem_give(&hog_go);
}

static void sender_entry(void *p1, void *p2, void *p3)
{
	static const uint8_t ack = 0x0A;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	sender_ret = nfct_send(t_dev, &ack, 4U, 0U);
}

ZTEST(nfct, test_maxlen_back_after_a_short_answer_while_the_thread_is_late)
{
	static const uint8_t write4[6] = {0xA2, 0x04, 0x01, 0x02, 0x03, 0x04};

	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	/*
	 * The 4-bit answer ends and the TXFRAMEEND_ENABLERXDATA shortcut arms the
	 * receiver while the sending thread cannot run (8.13.4, 8.13.6).
	 */
	nfct_model_tx_started_hook(hog_on_started);
	(void)k_thread_create(&sender, sender_stack, K_THREAD_STACK_SIZEOF(sender_stack),
			      sender_entry, NULL, NULL, NULL, SENDER_PRIO, 0, K_NO_WAIT);
	zassert_equal(k_thread_join(&sender, K_MSEC(100)), 0);
	nfct_model_tx_started_hook(NULL);
	zassert_equal(sender_ret, 0);
	zassert_true(nfct_model_rx_ready());
	/* A WRITE (Type 2 Tag Operation 1.1 section 5.2), longer than the answer, fits. */
	t_frame(write4, sizeof(write4));
}

/* The interrupt line of the peripheral, held off from STARTED on. */
#define NFCT_IRQN DT_IRQN(DT_NODELABEL(nfct))

static void irq_off_at_started(void)
{
	irq_disable(NFCT_IRQN);
}

ZTEST(nfct, test_maxlen_back_after_a_short_answer_while_the_handler_is_late)
{
	static const uint8_t write4[6] = {0xA2, 0x04, 0x01, 0x02, 0x03, 0x04};

	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	/*
	 * The handler cannot run between STARTED and TXFRAMEEND (a more urgent
	 * interrupt): the TXFRAMEEND_ENABLERXDATA shortcut arms the receiver
	 * with MAXLEN still at the answer's length (8.13.4, 8.13.6).
	 */
	nfct_model_tx_started_hook(irq_off_at_started);
	(void)k_thread_create(&sender, sender_stack, K_THREAD_STACK_SIZEOF(sender_stack),
			      sender_entry, NULL, NULL, NULL, SENDER_PRIO, 0, K_NO_WAIT);
	for (unsigned int i = 0U; (i < 1000U) && !nfct_model_rx_ready(); i++) {
		k_sleep(K_USEC(100));
	}
	zassert_true(nfct_model_rx_ready(), "the answer did not end");
	irq_enable(NFCT_IRQN);
	zassert_equal(k_thread_join(&sender, K_MSEC(100)), 0);
	nfct_model_tx_started_hook(NULL);
	zassert_equal(sender_ret, 0);
	zassert_true(nfct_model_rx_ready());
	/* A WRITE (Type 2 Tag Operation 1.1 section 5.2), longer than the answer, fits. */
	t_frame(write4, sizeof(write4));
}
