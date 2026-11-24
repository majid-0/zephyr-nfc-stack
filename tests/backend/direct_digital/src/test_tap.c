/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.1 and 6.6.2 (SENS_REQ,
 *          ALL_REQ, 7 bits), 6.4 (CRC_A);
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ)
 */

/*
 * The frame tap on the digital backend: every frame the chip put on air, in
 * order, against the emulated chip's air log, each answer after its frame,
 * all in the pump thread.
 */

#include <errno.h>
#include <string.h>

#include "fixture.h"
#include "st25r3916_reg.h"

ZTEST_SUITE(direct_tap, NULL, NULL, dd_before, dd_after, NULL);

/* SENS_REQ, 26h in 7 bits. Digital 2.3 section 6.6.1. */
#define DOC_SENS_REQ      0x26U
#define DOC_SENS_REQ_BITS 7U

/* ALL_REQ, 52h in 7 bits. Digital 2.3 section 6.6.2. */
#define DOC_ALL_REQ 0x52U

/*
 * The bits a frame of the air log carried: its bytes, the last one partial;
 * SENS_REQ and ALL_REQ, which the chip sends from a direct command, 7 bits.
 */
static size_t air_bits(const struct st25r3916_emul_air_event *ev)
{
	if ((ev->cmd == ST25R3916_CMD_TRANSMIT_REQA) || (ev->cmd == ST25R3916_CMD_TRANSMIT_WUPA)) {
		return DOC_SENS_REQ_BITS;
	}
	if (ev->last_bits != 0U) {
		return ((size_t)ev->len - 1U) * 8U + ev->last_bits;
	}
	return (size_t)ev->len * 8U;
}

/*
 * Each frame of the air log, from @p from on, is the next frame the tap sent
 * from @p *at on; an answer the chip received comes next in the tap, before
 * the next frame. Returns how many frames matched.
 */
static uint32_t match_air(uint32_t from, size_t *at)
{
	uint32_t frames = 0U;

	for (uint32_t i = from; i < dd_air_count(); i++) {
		struct st25r3916_emul_air_event ev = dd_air(i);
		const struct dd_frame *f;

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		zassert_true(*at < dd_tap_count, "air frame %u (%02x) not in the tap", i,
			     ev.bytes[0]);
		f = &dd_tap_log[(*at)++];
		zassert_true(f->tx, "air frame %u: the tap has an answer there", i);
		zassert_equal(f->bits, air_bits(&ev),
			      "air frame %u: %zu bits in the tap, %zu on air", i, f->bits,
			      air_bits(&ev));
		if (ev.cmd == ST25R3916_CMD_TRANSMIT_REQA) {
			zassert_equal(f->data[0], DOC_SENS_REQ, "air frame %u", i);
		} else if (ev.cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
			zassert_equal(f->data[0], DOC_ALL_REQ, "air frame %u", i);
		} else {
			zassert_mem_equal(f->data, ev.bytes, MIN(ev.len, sizeof(ev.bytes)),
					  "air frame %u: bytes differ", i);
		}
		zassert_equal(f->rx_status, 0U);
		if (ev.outcome == ST25R3916_EMUL_AIR_RX) {
			zassert_true(*at < dd_tap_count, "air frame %u: its answer not in the tap",
				     i);
			zassert_false(dd_tap_log[*at].tx, "air frame %u: no answer in the tap", i);
			(*at)++;
		}
		frames++;
	}
	return frames;
}

/* A whole session: discovery, activation, a READ and a release, frame by frame. */
ZTEST(direct_tap, test_tap_sees_every_frame_in_order)
{
	uint8_t rx[16];
	size_t at = 0U;
	bool read_seen = false;

	dd_card_add(0, 0x66, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_set_frame_tap(&dd_stack, dd_tap, NULL));
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dd_find();
	zassert_ok(dd_read(4, rx));
	zassert_ok(nfcs_rw_release(&dd_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&dd_stack));

	zassert_equal(dd_tap_lost, 0U);
	zassert_true(match_air(0U, &at) >= 5U, "a session has at least five frames");
	zassert_equal(at, dd_tap_count, "%zu frames in the tap after the air log's end",
		      dd_tap_count - at);

	/* The first is the SENS_REQ, 7 bits. */
	zassert_true(dd_tap_log[0].tx);
	zassert_equal(dd_tap_log[0].bits, DOC_SENS_REQ_BITS);
	zassert_equal(dd_tap_log[0].data[0], DOC_SENS_REQ);

	/*
	 * The READ and its 16 bytes with CRC_A: the backend checks the CRC_A of
	 * a Type 2 answer itself (Digital 2.3 section 6.4).
	 */
	for (size_t i = 0U; i + 1U < dd_tap_count; i++) {
		if (dd_tap_log[i].tx && (dd_tap_log[i].bits == 16U) &&
		    (dd_tap_log[i].data[0] == DD_T2T_READ) && (dd_tap_log[i].data[1] == 4U)) {
			zassert_false(dd_tap_log[i + 1U].tx);
			zassert_equal(dd_tap_log[i + 1U].bits, (16U + 2U) * 8U);
			zassert_mem_equal(dd_tap_log[i + 1U].data, &dd_memory[0][16], 16);
			read_seen = true;
		}
	}
	zassert_true(read_seen, "the READ is not in the tap");

	for (size_t i = 0U; i < dd_tap_count; i++) {
		zassert_equal_ptr(dd_tap_log[i].thread, k_current_get(), "frame %zu", i);
	}
}

/* Nothing answers: each SENS_REQ is seen, no answer is made up. */
ZTEST(direct_tap, test_tap_without_answers)
{
	struct nfcs_event evt;
	size_t at = 0U;

	zassert_ok(nfcs_set_frame_tap(&dd_stack, dd_tap, NULL));
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	zassert_equal(nfcs_process(&dd_stack, &evt, K_MSEC(50)), -EAGAIN);
	zassert_ok(nfcs_stop(&dd_stack));

	zassert_true(match_air(0U, &at) >= 1U);
	zassert_equal(at, dd_tap_count);
	for (size_t i = 0U; i < dd_tap_count; i++) {
		zassert_true(dd_tap_log[i].tx, "frame %zu is an answer", i);
	}
}

/* Cleared, the tap is not called; the stack works as without it. */
ZTEST(direct_tap, test_tap_cleared)
{
	uint8_t rx[16];

	dd_card_add(0, 0x67, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_set_frame_tap(&dd_stack, dd_tap, NULL));
	zassert_ok(nfcs_set_frame_tap(&dd_stack, NULL, NULL));
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dd_find();
	zassert_ok(dd_read(4, rx));
	zassert_ok(nfcs_stop(&dd_stack));
	zassert_equal(dd_tap_count, 0U);
	zassert_true(dd_air_count() > 0U);
}

/* Set while started: -EBUSY, and the tap set before stays. */
ZTEST(direct_tap, test_tap_set_while_started)
{
	struct nfcs_event evt;

	zassert_ok(nfcs_set_frame_tap(&dd_stack, dd_tap, NULL));
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	zassert_equal(nfcs_set_frame_tap(&dd_stack, NULL, NULL), -EBUSY);
	zassert_equal(nfcs_process(&dd_stack, &evt, K_MSEC(50)), -EAGAIN);
	zassert_ok(nfcs_stop(&dd_stack));
	zassert_true(dd_tap_count > 0U);
}

/* The listener sees the event of the session's activation. */
static unsigned int events_seen;

static void on_event(const struct nfcs_event *event, void *user)
{
	ARG_UNUSED(user);
	if (event->type == NFCS_EVT_TARGET_FOUND) {
		events_seen++;
	}
}

ZTEST(direct_tap, test_event_cb_on_the_digital_backend)
{
	events_seen = 0U;
	dd_card_add(0, 0x68, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_set_event_cb(&dd_stack, on_event, NULL));
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dd_find();
	zassert_equal(events_seen, 1U);
}
