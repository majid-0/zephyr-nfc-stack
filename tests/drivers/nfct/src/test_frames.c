/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13.4 to 8.13.7, 8.13.8, 8.13.14.62;
 *          NFC Forum Digital Protocol 2.3, sections 6.3 (frames), 6.4 (CRC_A, preset 6363h),
 *          6.6.2 (ALL_REQ), 6.10.1 (Table 22, FDTA,LISTEN) and Appendix B.2 (Table 109);
 *          NFC Forum Type 2 Tag Operation 1.1, section 5.1 (READ)
 */

/* Frames in and out, the frame delay, skip, and the failures of a transmission. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/crc.h>

#include "common.h"

/* Any command with whole bytes; READ 30h of Type 2 (Type 2 Tag Operation 1.1 section 5.1). */
static const uint8_t read4[2] = {0x30, 0x04};
static const uint8_t answer[4] = {0xDE, 0xAD, 0xBE, 0xEF};

static void last_sent(struct nfct_model_frame *f)
{
	zassert_true(nfct_model_sent_count() > 0U);
	zassert_true(nfct_model_sent(nfct_model_sent_count() - 1U, f));
}

ZTEST(nfct, test_frame_in_and_answer_out)
{
	struct nfct_model_frame f;
	uint32_t adj;

	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	zassert_equal(t_wait(K_NO_WAIT), -EBUSY, "a frame waits");
	zassert_equal(nfct_send(t_dev, answer, 32U, NFCT_SEND_CRC), 0);
	last_sent(&f);
	zassert_equal(f.bits, 32U);
	zassert_mem_equal(f.data, answer, sizeof(answer));
	zassert_true(f.crc && f.parity && f.sof);
	/*
	 * On the grid of Digital 2.3 Table 22, no earlier than FDTA,LISTEN,MIN (n = 9).
	 * The last bit received is the top bit of CRC_A of 30 04.
	 */
	adj = ((crc16_ccitt(0x6363U, read4, sizeof(read4)) & BIT(15)) != 0U) ? 84U : 20U;
	zassert_equal(f.start_fc, (9U * 128U) + adj, "start %u", f.start_fc);
	/* MAXLEN back to the whole buffer; the shortcut armed the receiver. */
	zassert_equal(nfct_model_reg(NFCT_MAXLEN), NFCT_MAXLEN_MAX);
	zassert_true(nfct_model_rx_ready());
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), 0);
	last_sent(&f);
	zassert_false(f.crc);
	zassert_equal(f.bits, 8U);
}

ZTEST(nfct, test_short_frames)
{
	struct nfct_model_frame f;
	static const uint8_t ack = 0x0A;

	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	/* A 4-bit ACK: no CRC_A, no parity bit after a partial byte (8.13.5). */
	zassert_equal(nfct_send(t_dev, &ack, 4U, NFCT_SEND_CRC), -EINVAL);
	zassert_equal(nfct_send(t_dev, &ack, 4U, 0U), 0);
	last_sent(&f);
	zassert_equal(f.bits, 4U);
	zassert_equal(f.data[0], 0x0A);
	zassert_false(f.crc);
	/* A 7-bit ALL_REQ 52h (Digital 2.3 section 6.6.2) while selected comes as received. */
	t_send((const uint8_t[]){0x52}, 7U, 0U);
	t_expect(NFCT_EVT_FRAME);
	zassert_equal(t_evt.rx_bits, 7U);
	zassert_equal(t_rx[0], 0x52);
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
}

ZTEST(nfct, test_damaged_frames_are_dropped)
{
	t_selected(&t_id4);
	if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON)) {
		/* Collision resolution on: a damaged frame restarts it (8.13.8). */
		t_send(read4, 16U, NFCT_MODEL_CRC | NFCT_MODEL_BAD_CRC);
		zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
		zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
		/* Selected again: the way out first, then SELECTED, then frames. */
		zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
		t_expect(NFCT_EVT_SLEEP);
		t_expect(NFCT_EVT_SELECTED);
		t_frame(read4, sizeof(read4));
		return;
	}
	t_send(read4, 16U, NFCT_MODEL_CRC | NFCT_MODEL_BAD_CRC);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	t_send(read4, 16U, NFCT_MODEL_CRC | NFCT_MODEL_BAD_PARITY);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	/* Still selected (collision resolution off) and armed again. */
	zassert_equal(nfct_model_state(), NFCT_MODEL_ACTIVE);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_model_frames_lost(), 0U);
}

ZTEST(nfct, test_frame_too_long)
{
	static uint8_t big[NFCT_MAX_FRAME + 1U];

	t_selected(&t_id4);
	/* Larger than the caller's buffer. */
	t_send(big, 16U * 8U, NFCT_MODEL_CRC);
	zassert_equal(nfct_wait(t_dev, &t_evt, t_rx, 8U, T_WAIT), -EMSGSIZE);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -EBUSY);
	/* Larger than MAXLEN with its CRC_A: OVERRUN. */
	t_send(big, sizeof(big) * 8U, NFCT_MODEL_CRC);
	zassert_equal(t_wait(T_WAIT), -EMSGSIZE);
	/* The largest frame fits. */
	t_send(big, NFCT_MAX_FRAME * 8U, NFCT_MODEL_CRC);
	t_expect(NFCT_EVT_FRAME);
	zassert_equal(t_evt.rx_bits, NFCT_MAX_FRAME * 8U);
	zassert_equal(nfct_send(t_dev, big, NFCT_MAX_FRAME * 8U, NFCT_SEND_CRC), 0);
}

ZTEST(nfct, test_send_arguments_and_state)
{
	t_selected(&t_id4);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -EBUSY, "no frame waits");
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), -EBUSY);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, NULL, 8U, 0U), -EINVAL);
	zassert_equal(nfct_send(t_dev, answer, 0U, 0U), -EINVAL);
	zassert_equal(nfct_send(t_dev, answer, 12U, 0U), -EINVAL);
	zassert_equal(nfct_send(t_dev, answer, 8U * (NFCT_MAX_FRAME + 1U), 0U), -EINVAL);
	zassert_equal(nfct_send(t_dev, answer, 8U, BIT(7)), -EINVAL);
	zassert_equal(nfct_send(t_dev, answer, 8U, NFCT_SEND_THEN_IDLE | NFCT_SEND_THEN_SLEEP),
		      -EINVAL);
	zassert_equal(nfct_skip(t_dev, (enum nfct_next)9), -EINVAL);
	zassert_equal(nfct_model_sent_count(), 0U);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), 0);
}

ZTEST(nfct, test_send_then_sleep_and_idle)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, answer, 8U, NFCT_SEND_THEN_SLEEP), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SLEEP);
	zassert_equal(nfct_model_reg(NFCT_AUTOCOLRESCONFIG), NFCT_AUTOCOLRESCONFIG_BIT1);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
	t_expect(NFCT_EVT_SELECTED);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, answer, 8U, NFCT_SEND_THEN_IDLE), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	zassert_equal(nfct_model_sent_count(), 2U);
}

ZTEST(nfct, test_skip)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
	zassert_true(nfct_model_rx_ready());
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), -EBUSY);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_IDLE), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_IDLE);
	zassert_equal(nfct_model_reader_activate(&(uint8_t){0}), 0);
	t_expect(NFCT_EVT_SELECTED);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_SLEEP), 0);
	zassert_equal(nfct_model_state(), NFCT_MODEL_SLEEP);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	zassert_equal(nfct_model_sent_count(), 0U);
}

ZTEST(nfct, test_send_too_late)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	/* FRAMEDELAYMAX passes: the peripheral reports FRAMEDELAYTIMEOUT (8.13.7). */
	nfct_model_advance_fc(NFCT_FRAMEDELAYMAX_MAX + 1U);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -ETIMEDOUT);
	zassert_equal(nfct_model_sent_count(), 0U);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -EBUSY);
	zassert_true(nfct_model_rx_ready(), "receiver not armed again");
	/* The timeout of the frame before does not count against the next one. */
	t_frame(read4, sizeof(read4));
	nfct_model_advance_fc(NFCT_FRAMEDELAYMAX_MAX - 128U);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), 0);
}

ZTEST(nfct, test_timeout_while_waiting_is_not_reported)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
	nfct_model_advance_fc(NFCT_FRAMEDELAYMAX_MAX + 1U);
	zassert_equal(t_wait(K_NO_WAIT), -EAGAIN);
	/* The next frame is answered in time. */
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), 0);
}

ZTEST(nfct, test_send_no_started_is_eio)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	nfct_model_fault(NFCT_MODEL_FAULT_NO_STARTED);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -EIO);
	zassert_equal(nfct_model_sent_count(), 0U);
	/* The frame still waits (rf.h, listen_send): it may be answered again. */
	zassert_equal(nfct_model_reg(NFCT_MAXLEN), NFCT_MAXLEN_MAX);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), 0);
	zassert_equal(nfct_model_sent_count(), 1U);
	t_frame(read4, sizeof(read4));
}

ZTEST(nfct, test_send_no_end_is_eio)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	nfct_model_fault(NFCT_MODEL_FAULT_NO_TXEND);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -EIO);
	/* The frame still waits; leaving it unanswered arms the receiver again. */
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
	zassert_true(nfct_model_rx_ready(), "receiver not armed again");
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), 0);
}

static void cancel_later(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	t_cancel = true;
	nfct_wake(t_dev);
}

K_TIMER_DEFINE(cancel_timer, cancel_later, NULL);

ZTEST(nfct, test_send_cancelled_stops_the_transmission)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	nfct_model_fault(NFCT_MODEL_FAULT_NO_TXEND);
	k_timer_start(&cancel_timer, K_MSEC(5), K_NO_WAIT);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -ECANCELED);
	zassert_equal(nfct_model_reg(NFCT_NFCTAGSTATE), NFCT_NFCTAGSTATE_IDLE,
		      "STOPTX not triggered");
	zassert_equal(nfct_model_reg(NFCT_MAXLEN), NFCT_MAXLEN_MAX);
	/* The frame still waits once the cancel is gone (rf_nfct.c, Abort). */
	t_cancel = false;
	zassert_equal(nfct_skip(t_dev, NFCT_NEXT_KEEP), 0);
	zassert_true(nfct_model_rx_ready(), "receiver not armed again");
	t_frame(read4, sizeof(read4));
}

static void field_off_later(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	nfct_model_field(false);
}

K_TIMER_DEFINE(field_off_timer, field_off_later, NULL);

ZTEST(nfct, test_field_lost_during_the_transmission)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	nfct_model_fault(NFCT_MODEL_FAULT_NO_TXEND);
	k_timer_start(&field_off_timer, K_MSEC(5), K_NO_WAIT);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -ETIMEDOUT);
	t_expect(NFCT_EVT_DESELECTED);
	t_expect(NFCT_EVT_FIELD_OFF);
}

ZTEST(nfct, test_send_after_the_reply_time_by_the_clock)
{
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	/* The model's timer is not advanced: the driver's own clock judges. */
	k_sleep(K_USEC(NFCT_REPLY_US + 2000U));
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -ETIMEDOUT);
	zassert_equal(nfct_model_sent_count(), 0U);
	zassert_true(nfct_model_rx_ready());
}

static void timeout_later(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	nfct_model_advance_fc(NFCT_FRAMEDELAYMAX_MAX + 1U);
}

K_TIMER_DEFINE(timeout_timer, timeout_later, NULL);

ZTEST(nfct, test_frame_delay_timeout_while_starting)
{
	/* STARTTX not taken and FRAMEDELAYMAX passing meanwhile: too late, not a chip failure. */
	t_selected(&t_id4);
	t_frame(read4, sizeof(read4));
	nfct_model_fault(NFCT_MODEL_FAULT_NO_STARTED);
	k_timer_start(&timeout_timer, K_MSEC(2), K_NO_WAIT);
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), -ETIMEDOUT);
	zassert_true(nfct_model_rx_ready(), "receiver not armed again");
	t_frame(read4, sizeof(read4));
	zassert_equal(nfct_send(t_dev, answer, 8U, 0U), 0);
}
