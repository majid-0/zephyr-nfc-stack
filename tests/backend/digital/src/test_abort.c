/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) section 9.2.3; NFC Forum Digital Protocol 2.3
 *          (2021-08-03) Table 20
 */

/*
 * abort() from another thread and from an interrupt (irq_offload), before a
 * call, during the sleep between polls, during GT_A, and during a frame.
 * digital_backend.h, "Cancel", abort() and stop(); backend.h, abort().
 */

#include <string.h>

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>

#include "common.h"

static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

#define HELPER_STACK_SIZE 2048
/* Above the ztest thread (CONFIG_ZTEST_THREAD_PRIORITY), so it runs as soon as that one blocks. */
#define HELPER_PRIO       (CONFIG_ZTEST_THREAD_PRIORITY - 1)

static K_THREAD_STACK_DEFINE(helper_stack, HELPER_STACK_SIZE);
static struct k_thread helper_thread;
static bool helper_created;
static K_SEM_DEFINE(helper_go, 0, 1);

/* What the helper does: wait for a trigger or a delay, then abort from a thread or an ISR. */
static struct {
	bool on_trigger;
	k_timeout_t delay;
	bool isr;
	bool in_isr;
	/* The trigger: the first frame of this kind, a field-on, or a field-off. */
	bool on_field_on;
	bool on_field_off;
	bool seen_on;
	enum test_cmd cmd;
	uint8_t first_byte;
	/* Frames of that kind to let pass before the one that fires. */
	uint8_t skip;
	/* Air log events when the trigger fired. */
	uint32_t at;
	bool fired;
} h;

static void abort_routine(const void *arg)
{
	ARG_UNUSED(arg);
	h.in_isr = k_is_in_isr();
	BE_API->abort(&test_be);
}

static void helper_fn(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);

	if (h.on_trigger) {
		(void)k_sem_take(&helper_go, K_FOREVER);
	}
	k_sleep(h.delay);
	if (h.isr) {
		irq_offload(abort_routine, NULL);
	} else {
		BE_API->abort(&test_be);
	}
}

static void helper_start(void)
{
	k_sem_reset(&helper_go);
	helper_created = true;
	k_thread_create(&helper_thread, helper_stack, K_THREAD_STACK_SIZEOF(helper_stack),
			helper_fn, NULL, NULL, NULL, HELPER_PRIO, 0, K_NO_WAIT);
}

static void helper_join(void)
{
	zassert_ok(k_thread_join(&helper_thread, K_SECONDS(5)), "the helper never aborted");
	helper_created = false;
	if (h.isr) {
		zassert_true(h.in_isr, "abort() did not run in interrupt context");
	}
}

/* A listener that fires the trigger; it never answers. */
static void trigger_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	/* Registration tells the listener the field is off: only a later field-off counts. */
	if (on) {
		h.seen_on = true;
	}
	if (((on && h.on_field_on) || (!on && h.on_field_off && h.seen_on)) && !h.fired) {
		h.fired = true;
		h.at = st25r3916_emul_air_count(test_emul);
		k_sem_give(&helper_go);
	}
}

static bool trigger_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			  struct st25r3916_emul_listen_frame *answer)
{
	struct st25r3916_emul_air_event ev;
	uint32_t n = st25r3916_emul_air_count(test_emul);

	ARG_UNUSED(ctx);
	ARG_UNUSED(frame);
	ARG_UNUSED(answer);
	if (h.fired || h.on_field_on || h.on_field_off ||
	    st25r3916_emul_air_get(test_emul, n - 1, &ev) != 0) {
		return false;
	}
	if (test_cmd_of(&ev) == h.cmd && (h.first_byte == 0 || ev.bytes[0] == h.first_byte)) {
		if (h.skip > 0) {
			h.skip--;
			return false;
		}
		h.fired = true;
		h.at = n;
		k_sem_give(&helper_go);
	}

	return false;
}

static void trigger_add(void)
{
	const struct st25r3916_emul_listener l = {.field = trigger_field, .frame = trigger_frame};

	zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
}

static void abort_before(void *f)
{
	memset(&h, 0, sizeof(h));
	test_before(f);
}

static void abort_after(void *f)
{
	if (helper_created) {
		k_thread_abort(&helper_thread);
		helper_created = false;
	}
	test_after(f);
}

ZTEST_SUITE(digital_abort_ops, NULL, NULL, abort_before, abort_after, NULL);

/*
 * Cancelled: every op but get_caps(), presence(), abort() and stop() returns
 * -ECANCELED at once, until stop(). digital_backend.h, "Cancel".
 */
static void expect_cancelled(bool active)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	static const uint8_t cmd[] = {NFCS_DIG_T2T_READ, 0};
	uint8_t rx[16];
	struct nfcs_xfer xfer = {
		.tx = cmd, .tx_len = 2, .rx = rx, .rx_cap = 16, .timeout = K_MSEC(100)};
	struct nfcs_backend_event evt;
	struct nfcs_backend_caps caps;
	uint32_t mark = test_air_count();
	int64_t t0 = k_uptime_get();

	zassert_equal(BE_API->wait_event(&test_be, &evt, K_SECONDS(2)), -ECANCELED);
	zassert_equal(BE_API->discovery_start(&test_be, &cfg), -ECANCELED);
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -ECANCELED);
	zassert_equal(BE_API->exchange(&test_be, &xfer), -ECANCELED);
	zassert_equal(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP), -ECANCELED);
	zassert_equal(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP), -ECANCELED);
	zassert_ok(BE_API->get_caps(&test_be, &caps));
	/* send() is -ENOTSUP always, cancelled or not. */
	zassert_equal(BE_API->send(&test_be, cmd, sizeof(cmd), K_NO_WAIT), -ENOTSUP);
	zassert_equal(BE_API->presence(&test_be), active ? -EAGAIN : -ENOTCONN,
		      "deactivate() left the target %s", active ? "active" : "?");
	zassert_true(k_uptime_get() - t0 <= 2 * test_tick_us() / 1000 + 1, "not at once");
	zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FRAME), 0, "a frame was sent");
}

/* After stop() the backend works again, and its sleeps are not cut short by an old give. */
static void expect_recovered(void)
{
	int64_t t0;

	test_stop();
	test_expect_idle_power();
	st25r3916_emul_listeners_clear(test_emul);
	test_start();
	t0 = k_uptime_get();
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_true(k_uptime_get() - t0 >= TEST_PERIOD_MS + TEST_PERIOD_MS / 2);
}

/* Before a call, from a thread and from an interrupt. */
ZTEST(digital_abort_ops, test_abort_before_call)
{
	for (int isr = 0; isr <= 1; isr++) {
		uint32_t frames = st25r3916_emul_frame_count(test_emul);

		if (isr != 0) {
			irq_offload(abort_routine, NULL);
			zassert_true(h.in_isr);
		} else {
			BE_API->abort(&test_be);
		}
		zassert_equal(st25r3916_emul_frame_count(test_emul), frames,
			      "abort() touched the chip");
		expect_cancelled(false);
		expect_recovered();
		test_stop();
		test_check_violations();
		test_settle();
	}
}

/*
 * During the sleep between polls (half a period after the first poll's
 * field-off): the sleep ends at once with -ECANCELED.
 */
ZTEST(digital_abort_ops, test_abort_between_polls)
{
	for (int isr = 0; isr <= 1; isr++) {
		struct nfcs_backend_event evt;
		int64_t off;
		int64_t took;

		memset(&h, 0, sizeof(h));
		h.on_trigger = true;
		h.on_field_off = true;
		h.delay = K_MSEC(TEST_PERIOD_MS / 2);
		h.isr = isr != 0;
		trigger_add();
		helper_start();
		test_start();
		zassert_equal(BE_API->wait_event(&test_be, &evt, K_FOREVER), -ECANCELED);
		helper_join();
		off = test_air(h.at - 1).start_us;
		took = (test_now_us() - off) / 1000;
		zassert_equal(test_air(h.at - 1).kind, ST25R3916_EMUL_AIR_FIELD_OFF);
		zassert_true(took >= TEST_PERIOD_MS / 2 &&
				     took <= TEST_PERIOD_MS / 2 + 1 + 2 * test_tick_us() / 1000,
			     "returned %lld ms after the field-off", took);
		zassert_false(st25r3916_emul_field_is_on(test_emul),
			      "between polls the field is off");
		expect_cancelled(false);
		expect_recovered();
		test_stop();
		test_check_violations();
		test_settle();
	}
}

/* During GT_A after the field-on: the sleep ends at once, no frame is sent. */
ZTEST(digital_abort_ops, test_abort_during_guard_time)
{
	for (int isr = 0; isr <= 1; isr++) {
		struct st25r3916_emul_air_event on;

		memset(&h, 0, sizeof(h));
		h.on_trigger = true;
		h.on_field_on = true;
		h.isr = isr != 0;
		test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
		trigger_add();
		helper_start();
		test_start();
		test_wait(K_SECONDS(2), -ECANCELED);
		helper_join();
		zassert_true(h.fired);
		/* The field-on is logged before the listeners are told of it. */
		on = test_air(h.at - 1);
		zassert_equal(on.kind, ST25R3916_EMUL_AIR_FIELD_ON);
		zassert_true(test_now_us() - on.start_us < DOC_GT_A_US,
			     "the GT_A sleep was not ended by abort()");
		zassert_equal(test_air_events(h.at, ST25R3916_EMUL_AIR_FRAME), 0);
		zassert_true(st25r3916_emul_field_is_on(test_emul),
			     "field and reference stay for stop()");
		expect_cancelled(false);
		expect_recovered();
		test_stop();
		test_check_violations();
		test_settle();
	}
}

/*
 * During a frame of the poll (the first SDD_REQ): that frame runs to its
 * end; no frame follows; -ECANCELED with the field still on.
 */
ZTEST(digital_abort_ops, test_abort_during_poll_frame)
{
	for (int isr = 0; isr <= 1; isr++) {
		struct st25r3916_emul_air_event ev;

		memset(&h, 0, sizeof(h));
		h.on_trigger = true;
		h.cmd = TEST_CMD_SDD_REQ;
		h.isr = isr != 0;
		test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
		trigger_add();
		helper_start();
		test_start();
		test_wait(K_SECONDS(2), -ECANCELED);
		helper_join();
		zassert_true(h.fired);
		ev = test_air(h.at - 1);
		zassert_equal(test_cmd_of(&ev), TEST_CMD_SDD_REQ);
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX,
			      "the frame did not run to its end");
		zassert_equal(test_air_events(h.at, ST25R3916_EMUL_AIR_FRAME), 0,
			      "a frame after the cancel");
		zassert_true(st25r3916_emul_field_is_on(test_emul));
		expect_cancelled(false);
		expect_recovered();
		test_stop();
		test_check_violations();
		test_settle();
	}
}

/*
 * During the frame of a poll that ends one step, the next step's first frame
 * not yet sent: the frame runs to its end, no frame follows, -ECANCELED with the field still
 * on and the reference held for stop() (digital_backend.h, "Cancel").
 * @p cmd and @p skip pick the frame; @p sel_res is the card's.
 */
static void abort_during_poll(enum test_cmd cmd, uint8_t skip, uint8_t sel_res)
{
	for (int isr = 0; isr <= 1; isr++) {
		struct st25r3916_emul_air_event ev;

		memset(&h, 0, sizeof(h));
		h.on_trigger = true;
		h.cmd = cmd;
		h.skip = skip;
		h.isr = isr != 0;
		test_card_add(0, id7, 7, sel_res);
		trigger_add();
		helper_start();
		test_start();
		test_wait(K_SECONDS(2), -ECANCELED);
		helper_join();
		zassert_true(h.fired);
		ev = test_air(h.at - 1);
		zassert_equal(test_cmd_of(&ev), cmd);
		zassert_true(ev.outcome == ST25R3916_EMUL_AIR_NRE ||
				     ev.outcome == ST25R3916_EMUL_AIR_RX,
			     "the frame did not run to its end (%u)", ev.outcome);
		zassert_equal(test_air_events(h.at, ST25R3916_EMUL_AIR_FRAME), 0,
			      "a frame after the cancel");
		zassert_true(st25r3916_emul_field_is_on(test_emul));
		if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
			zassert_equal(pm_device_runtime_usage(test_chip), 1, "reference not held");
		}
		expect_cancelled(false);
		expect_recovered();
		test_stop();
		test_check_violations();
		test_settle();
	}
}

/*
 * During the SENS_REQ of Technology Detection (Activity 2.3 Req 9.2.3.18),
 * which the card answers: the SLP_REQ that would follow it (Req 9.2.3.20)
 * is not sent. Catches a cancel lost in detection.
 */
ZTEST(digital_abort_ops, test_abort_during_detection)
{
	abort_during_poll(TEST_CMD_SENS_REQ, 0, NFCA_CARD_SEL_RES_T2T);
}

/*
 * Before the SLP_REQ that follows the last SEL_REQ of a device, a card of the
 * NFC-DEP platform alone (Digital 2.3 Table 20, b7 b6 10b): the abort comes
 * during the last SEL_REQ of Collision Resolution (the second, for a
 * double-size NFCID1), so the flag is first read before the next SLP_REQ:
 * that of Symbol 20 (activity_nfca.h step 3; in the earlier flow it was the SLP_REQ of
 * poll step 5 to the device left selected). That SLP_REQ is not sent, the
 * field stays on. The test passes against both flows: it checks only that a
 * cancel read before a SLP_REQ ends the poll with -ECANCELED and no frame,
 * not which SLP_REQ it is. Catches a cancel there taken as "found nothing"
 * (field off) or a SLP_REQ sent after it.
 */
ZTEST(digital_abort_ops, test_abort_during_step5_slp_req)
{
	abort_during_poll(TEST_CMD_SEL_REQ, 1, NFCA_CARD_SEL_RES_NFC_DEP);
}

/*
 * During an exchange's frame: the frame runs to its end and its answer is
 * returned (digital_t2t.h: -ECANCELED only when nothing was sent); every
 * later op is -ECANCELED, the target stays active until stop().
 */
ZTEST(digital_abort_ops, test_abort_during_exchange)
{
	for (int isr = 0; isr <= 1; isr++) {
		struct nfcs_backend_event evt;
		struct st25r3916_emul_air_event ev;
		uint8_t rx[16];
		int ret;

		memset(&h, 0, sizeof(h));
		h.on_trigger = true;
		h.cmd = TEST_CMD_OTHER;
		h.first_byte = NFCS_DIG_T2T_READ;
		h.isr = isr != 0;
		test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
		test_cfgs[0].t2t_delay_fc = 4 * 13560;
		trigger_add();
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id7, 7);
		helper_start();
		ret = test_read(2, rx, K_MSEC(100));
		helper_join();
		zassert_true(h.fired);
		zassert_equal(ret, 0, "exchange() returned %d", ret);
		zassert_mem_equal(rx, &test_memory[0][8], 16);
		ev = test_air(h.at - 1);
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX);
		expect_cancelled(true);
		zassert_true(st25r3916_emul_field_is_on(test_emul));
		expect_recovered();
		test_stop();
		test_check_violations();
		test_settle();
	}
}

/*
 * During deactivate()'s SLP_REQ: -ECANCELED, the frame ran to its end, the
 * state unchanged (ACTIVE, field on, reference held); only stop() follows.
 * digital_backend.h, deactivate(). The poll before it sends a SLP_REQ of its
 * own at the end of Technology Detection (activity_nfca.h,
 * nfcs_act_nfca_detect()), so the trigger is armed only once the target is
 * active.
 */
ZTEST(digital_abort_ops, test_abort_during_sleep_release)
{
	for (int isr = 0; isr <= 1; isr++) {
		struct nfcs_backend_event evt;
		struct st25r3916_emul_air_event ev;
		int ret;

		memset(&h, 0, sizeof(h));
		h.on_trigger = true;
		h.cmd = TEST_CMD_SLP_REQ;
		h.isr = isr != 0;
		/* Disarmed while the poll runs. */
		h.fired = true;
		test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
		trigger_add();
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id7, 7);
		h.fired = false;
		helper_start();
		ret = BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP);
		helper_join();
		zassert_true(h.fired);
		zassert_equal(ret, -ECANCELED, "deactivate() returned %d", ret);
		ev = test_air(h.at - 1);
		zassert_equal(test_cmd_of(&ev), TEST_CMD_SLP_REQ);
		zassert_true(ev.outcome == ST25R3916_EMUL_AIR_NRE ||
				     ev.outcome == ST25R3916_EMUL_AIR_RX,
			     "the SLP_REQ did not run to its end (%u)", ev.outcome);
		zassert_equal(test_air_events(h.at, ST25R3916_EMUL_AIR_FIELD_OFF), 0, "field off");
		zassert_true(st25r3916_emul_field_is_on(test_emul));
		zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE");
		if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
			zassert_equal(pm_device_runtime_usage(test_chip), 1, "reference held");
		}
		expect_cancelled(true);
		expect_recovered();
		test_stop();
		test_check_violations();
		test_settle();
	}
}

/* stop() after a cancel in each state clears it; the next start works. */
ZTEST(digital_abort_ops, test_stop_clears_cancel)
{
	struct nfcs_backend_event evt;

	BE_API->abort(&test_be);
	BE_API->abort(&test_be);
	test_stop();
	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	BE_API->abort(&test_be);
	test_stop();
	test_expect_idle_power();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	test_check_violations();
}
