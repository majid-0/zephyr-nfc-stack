/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 7.1, 9.2.3, 9.3.4, 9.4.4, Table 26;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8
 */

/*
 * The backend's ops when the chip fails at each step, and other paths the
 * rest of the suite does not reach: what digital_backend.h promises for the
 * code, the state, the field and the runtime PM reference, and the next call.
 * The faults are the emulator's test faults (st25r3916_emul.h), not chip
 * behaviour.
 */

#include <string.h>

#include <zephyr/drivers/spi.h>
#include <zephyr/pm/device_runtime.h>

#include <nfc_stack/compat.h>

#include "common.h"
#include "st25r3916_reg.h"

ZTEST_SUITE(digital_faults, NULL, NULL, test_before, test_after, NULL);

static const uint8_t id4[] = {0x12, 0x34, 0x56, 0x78};
static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

/* Operation control (DS12484 Table 21): the field-off write keeps en, drops tx_en. */
#define OP_EN_TX (ST25R3916_BIT_EN | ST25R3916_BIT_TX_EN)

static void fail_field_off(void)
{
	st25r3916_emul_fail_write(test_emul, ST25R3916_REG_OPERATION_CONTROL, OP_EN_TX,
				  ST25R3916_BIT_EN, 0, 1);
}

static void fail_field_on(void)
{
	st25r3916_emul_fail_write(test_emul, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_TX_EN,
				  ST25R3916_BIT_TX_EN, 0, 1);
}

/* The reference count, or 0 without runtime PM. */
static int usage(void)
{
	return IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? pm_device_runtime_usage(test_chip) : 0;
}

/* What the poll after the error is to report. */
enum next {
	NEXT_ACTIVATED,
	NEXT_DISCOVERED,
	NEXT_NOTHING,
};

/*
 * After wait_event() -EIO (digital_backend.h): field off and reference
 * released as far as the chip allows, POLLING, the next poll due after
 * tFIELD_OFF (next_poll = now + tFIELD_OFF), so well before a period, and it
 * works.
 */
static void expect_eio_then(enum next next, const uint8_t *id, uint8_t len, bool field_off_worked)
{
	struct nfcs_backend_event evt;
	int64_t t_err;
	uint32_t mark;
	int ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS));

	t_err = test_now_us();
	mark = test_air_count();
	zassert_equal(ret, -EIO, "wait_event() returned %d", ret);
	if (field_off_worked) {
		test_expect_idle_power();
	}
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -EBUSY, "not CANDIDATES");
	zassert_equal(BE_API->discovery_start(&test_be,
					      &(struct nfcs_discovery_cfg){
						      .poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)}),
		      -EBUSY, "not IDLE");
	if (next == NEXT_NOTHING) {
		test_wait(K_MSEC(TEST_PERIOD_MS / 2), -EAGAIN);
	} else {
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		if (next == NEXT_ACTIVATED) {
			test_expect_activated(&evt, id, len);
		} else {
			zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		}
	}
	/* The first frame of the next poll: after tFIELD_OFF, before a period. */
	for (uint32_t i = mark; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME) {
			zassert_true(ev.start_us - t_err < TEST_PERIOD_MS * 1000LL,
				     "next poll %lld us after the error", ev.start_us - t_err);
			return;
		}
	}
	zassert_unreachable("no poll after the error");
}

/* The runtime PM get fails (the chip's resume): -EIO, no reference (a failed get leaves none). */
ZTEST(digital_faults, test_failed_get)
{
	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
	}
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	/* The resume sets en in Operation control first (DS12484 section 4.2.6). */
	st25r3916_emul_fail_write(test_emul, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN,
				  ST25R3916_BIT_EN, 0, 1);
	expect_eio_then(NEXT_ACTIVATED, id4, 4, true);
	test_check_violations();
}

/* st25r3916_nfca_setup() fails: -EIO, the field never on, the reference released. */
ZTEST(digital_faults, test_failed_setup)
{
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	st25r3916_emul_fail_write(test_emul, ST25R3916_REG_MODE_DEFINITION, 0, 0, 0, 1);
	expect_eio_then(NEXT_ACTIVATED, id4, 4, true);
	test_check_violations();
}

/* st25r3916_field_on() fails: -EIO, no frame, the reference released. */
ZTEST(digital_faults, test_failed_field_on)
{
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	fail_field_on();
	expect_eio_then(NEXT_ACTIVATED, id4, 4, true);
	test_check_violations();
}

/* The chip fails on the frame of each activity: -EIO, not an air error. */
ZTEST(digital_faults, test_failed_frame_in_each_activity)
{
	static const struct {
		uint8_t cmd;
		uint32_t skip;
		const char *what;
	} steps[] = {
		/* Technology Detection: SENS_REQ is the chip's REQA. */
		{ST25R3916_CMD_TRANSMIT_REQA, 0, "SENS_REQ"},
		/* Its SLP_REQ (Activity 2.3 Req 9.2.3.20), the first frame with CRC. */
		{ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, "SLP_REQ"},
		/* Collision Resolution: ALL_REQ is the chip's WUPA (Req 9.3.4.1). */
		{ST25R3916_CMD_TRANSMIT_WUPA, 0, "ALL_REQ"},
		/* SDD_REQ is a frame without CRC. */
		{ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, "SDD_REQ"},
		/* Its SEL_REQ, with CRC, after the SLP_REQ of detection. */
		{ST25R3916_CMD_TRANSMIT_WITH_CRC, 1, "SEL_REQ"},
	};

	for (size_t i = 0; i < ARRAY_SIZE(steps); i++) {
		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
		test_start();
		st25r3916_emul_fail_cmd(test_emul, steps[i].cmd, steps[i].skip, 1);
		expect_eio_then(NEXT_ACTIVATED, id7, 7, true);
		test_stop();
		test_settle();
	}
	test_check_violations();
}

/*
 * The chip fails on the SLP_REQ to a device that is neither Type 2 nor
 * ISO-DEP right after its last SEL_REQ: -EIO, field off, released. That
 * SLP_REQ is the one of Symbol 20 (activity_nfca.h step 3); in the earlier flow
 * it was that of poll step 5, and the test passes against both: it checks the -EIO
 * of a failed SLP_REQ in a poll, not which one. The SLP_REQ of detection and
 * its two SEL_REQ go first. Its SEL_RES names NFC-DEP alone
 * (Digital 2.3 Table 20,
 * b7 b6 10b), so the device is left alone in every build; a Type 4A one
 * would be sent RATS in a build with ISO-DEP.
 */
ZTEST(digital_faults, test_failed_slp_req_in_poll)
{
	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_NFC_DEP);
	test_start();
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 3, 1);
	expect_eio_then(NEXT_NOTHING, NULL, 0, true);
	test_check_violations();
}

/*
 * The chip fails on the SLP_REQ of poll step 5 (digital_backend.h): four
 * single-size tags, first bytes 10h, 20h, 40h and 80h, resolved in that
 * order (at each collision the bit is set to 1, activity_nfca.h step 1). The
 * poll ends at the limit with the fourth, an NFC-DEP device (Digital 2.3
 * Table 20, b7 b6 10b), stored and left selected (activity_nfca.h step 3);
 * it is not kept, so step 5 sends it SLP_REQ. Commands with CRC before it:
 * detection's SLP_REQ, then SEL_REQ and SLP_REQ for each of the first three
 * and the fourth's SEL_REQ, eight. That SLP_REQ fails: -EIO, field off,
 * reference released (digital_backend.h, wait_event()), and the next poll,
 * which goes through, reports DISCOVERED. Catches a failed step-5 SLP_REQ
 * returned without releasing the chip.
 */
ZTEST(digital_faults, test_failed_slp_req_at_limit)
{
	for (uint8_t i = 0; i < 4; i++) {
		test_card_add(i, (const uint8_t[]){0x10 << i, 0x21, 0x32, 0x43}, 4,
			      i == 3 ? NFCA_CARD_SEL_RES_NFC_DEP : NFCA_CARD_SEL_RES_T2T);
	}
	test_start();
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 8, 1);
	expect_eio_then(NEXT_DISCOVERED, NULL, 0, true);
	zassert_equal(test_data()->count, 3, "%u kept", test_data()->count);
	test_check_violations();
}

/*
 * Device Activation of an asleep device in a poll (one kept, poll step 6)
 * and in SELECTED: the chip fails on its ALL_REQ or SEL_REQ. -EIO, not "found
 * nothing" (poll: "any error but -EIO and -ECANCELED from activate").
 */
ZTEST(digital_faults, test_failed_activation)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	static const uint8_t cmds[] = {ST25R3916_CMD_TRANSMIT_WUPA,
				       ST25R3916_CMD_TRANSMIT_WITH_CRC};

	for (size_t i = 0; i < ARRAY_SIZE(cmds); i++) {
		struct nfcs_backend_event evt;

		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
		test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
		st25r3916_emul_fail_cmd(test_emul, cmds[i], 0, 1);
		expect_eio_then(NEXT_DISCOVERED, NULL, 0, true);
		test_stop();
		test_settle();

		/*
		 * In a poll: b's second SDD_RES is spoilt, so only a, asleep, is kept.
		 * The first ALL_REQ starts Collision Resolution (Activity 2.3
		 * Req 9.3.4.1); the second, which fails, wakes a.
		 */
		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
		test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
		test_card_fault(1, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
							     .on = NFCA_CARD_ON_SDD_RES,
							     .skip = 1});
		test_start();
		st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WUPA, 1, 1);
		expect_eio_then(NEXT_DISCOVERED, NULL, 0, true);
		test_stop();
		test_settle();
	}
	test_check_violations();
}

/* Candidates dropped by a wait_event() without select(): their field-off fails, -EIO. */
ZTEST(digital_faults, test_failed_drop_of_candidates)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	fail_field_off();
	expect_eio_then(NEXT_DISCOVERED, NULL, 0, false);
	test_check_violations();
}

/* An empty poll whose field-off fails: -EIO, not -EAGAIN; the next poll after tFIELD_OFF. */
ZTEST(digital_faults, test_failed_release_after_empty_poll)
{
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_present(0, false);
	test_start();
	fail_field_off();
	expect_eio_then(NEXT_NOTHING, NULL, 0, false);
	test_check_violations();
}

/*
 * An empty poll whose put fails (runtime PM): -EIO, the reference held, and
 * the next poll after tFIELD_OFF, not after the period.
 */
ZTEST(digital_faults, test_failed_put_gap)
{
	struct nfcs_backend_event evt;
	struct st25r3916_emul_air_event off;
	struct st25r3916_emul_air_event on;
	uint32_t mark;
	int ret;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
	}
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_present(0, false);
	test_start();
	st25r3916_emul_fail_power_down(test_emul, 1);
	ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS / 2));
	zassert_equal(ret, -EIO);
	zassert_equal(usage(), 1);
	mark = test_air_count();
	off = test_air(mark - 1);
	zassert_equal(off.kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	test_card_present(0, true);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	on = test_air(mark);
	zassert_equal(on.kind, ST25R3916_EMUL_AIR_FIELD_ON);
	zassert_true(on.start_us - off.start_us < TEST_PERIOD_MS * 1000LL,
		     "next poll %lld us after a failed put", on.start_us - off.start_us);
	zassert_equal(usage(), 1, "a second reference was taken");
	test_check_violations();
}

/*
 * deactivate() when the chip fails on its SLP_REQ, its field-off, or its
 * put: -EIO, still ACTIVE, the reference held, nothing remembered; only
 * stop() follows (digital_backend.h, deactivate()).
 */
ZTEST(digital_faults, test_failed_deactivate)
{
	for (int step = 0; step < 3; step++) {
		struct nfcs_backend_event evt;
		int ret;

		if (step == 2 && !IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
			break;
		}
		st25r3916_emul_listeners_clear(test_emul);
		test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id4, 4);
		if (step == 0) {
			st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
		} else if (step == 1) {
			fail_field_off();
		} else {
			st25r3916_emul_fail_power_down(test_emul, 1);
		}
		ret = BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP);
		zassert_equal(ret, -EIO, "step %d: deactivate() returned %d", step, ret);
		zassert_equal(BE_API->presence(&test_be), -EAGAIN, "step %d: still ACTIVE", step);
		zassert_equal(test_data()->slept_count, 0, "step %d: remembered", step);
		if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
			zassert_equal(usage(), 1, "step %d: the reference is held", step);
		}
		test_stop();
		test_expect_idle_power();
		test_settle();
	}
	test_check_violations();
}

/* SPI as the chip takes it (DS12484 section 4.3.3), for a write behind the driver's back. */
#define CHIP_SPI_OP (SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA)

/* Operation control 0 over the bus: Power-down, as the suspended device expects. */
static void chip_power_down_by_hand(void)
{
	static const struct spi_dt_spec spi = SPI_DT_SPEC_GET(DT_NODELABEL(nfc), CHIP_SPI_OP);
	const uint8_t tx[] = {ST25R3916_SPI_REG_WRITE | ST25R3916_REG_OPERATION_CONTROL, 0x00};
	const struct spi_buf buf = {.buf = (void *)tx, .len = sizeof(tx)};
	const struct spi_buf_set set = {.buffers = &buf, .count = 1};

	zassert_ok(spi_write_dt(&spi, &set));
}

/*
 * A put when no reference is counted (runtime PM): someone else gave the
 * reference back while the target was active. Zephyr then counts none for
 * the backend, so after stop() the backend holds none (pm_held clear) and a
 * second stop() has nothing to put back: 0 (digital_backend.h, stop(): "0
 * the field is off and no reference is held").
 */
ZTEST(digital_faults, test_put_without_counted_reference)
{
	struct nfcs_backend_event evt;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
	}
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	zassert_ok(pm_device_runtime_put(test_chip));
	zassert_equal(usage(), 0);
	(void)BE_API->stop(&test_be);
	zassert_false(test_data()->held, "a reference Zephyr does not count is marked held");
	zassert_ok(BE_API->stop(&test_be), "a second stop() put a reference back again");
	zassert_equal(usage(), 0);
	/* The field-off of stop() went to a suspended chip; leave it in Power-down. */
	chip_power_down_by_hand();
}

/*
 * Cancel during Device Activation of an asleep device (SELECTED): the frame
 * runs to its end, -ECANCELED, field and reference as they were. The poll
 * sends an ALL_REQ of its own to start Collision Resolution (Activity 2.3
 * Req 9.3.4.1), so the listener aborts only once armed, after DISCOVERED.
 */
static bool abort_armed;

static void abort_in_listener(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

static bool abort_on_all_req(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			     struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(answer);
	if (abort_armed && frame->bits == 7 && (frame->data[0] & 0x7F) == 0x52) {
		BE_API->abort(&test_be);
	}

	return false;
}

ZTEST(digital_faults, test_cancel_in_activation)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	const struct st25r3916_emul_listener l = {.field = abort_in_listener,
						  .frame = abort_on_all_req};
	struct nfcs_backend_event evt;

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	abort_armed = false;
	zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	abort_armed = true;
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	test_wait(TEST_EVENT_TIMEOUT, -ECANCELED);
	abort_armed = false;
	zassert_true(st25r3916_emul_field_is_on(test_emul), "the field was switched off");
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(usage(), 1, "the reference was released");
	}
	test_stop();
	test_expect_idle_power();
	test_check_violations();
}

/*
 * The sleep list after a forget: A and B released with SLEEP, in that
 * order, both staying; then A leaves. The complete polls with B forget A
 * and keep B, which is still recognised and not reported; A coming back is
 * reported. digital_backend.h, the sleep list; nfcs_digital_slept_poll().
 */
ZTEST(digital_faults, test_sleep_list_after_forget)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, b, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	zassert_equal(test_data()->slept_count, 2);

	test_card_present(0, false);
	test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_equal(test_data()->slept_count, 1, "A not forgotten");
	zassert_equal(test_data()->slept[0].nfcid1_len, 4);
	zassert_mem_equal(test_data()->slept[0].nfcid1, b, 4, "the list was not compacted");
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	test_card_present(0, true);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	test_check_violations();
}

/*
 * Collision Resolution complete forgets a remembered tag that is not there
 * (another tag present; the poll ends with the SENS_REQ of Symbol 21
 * unanswered, Activity 2.3 Req 9.3.4.23): A forgotten, so reported when
 * back. In the earlier flow the poll was complete because no collision was seen; the
 * test passes against both flows and checks only the forgetting.
 */
ZTEST(digital_faults, test_complete_resolution_forgets)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_present(1, false);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_card_present(0, false);
	test_card_present(1, true);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, b, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	test_card_present(1, false);
	test_card_present(0, true);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	test_check_violations();
}

/*
 * Collision Resolution that ends at Symbol 23 keeps the sleep list. A is
 * released with SLEEP (remembered) and leaves; then B (bit frame SDD) and C
 * (SENS_RES 03h 00h, a valid RFU code, Digital 2.3 Req 6.6.3.5 and Table 10;
 * SEL_RES NFC-DEP, never kept) are in the field. B is resolved first, and C
 * alone answers the SENS_REQ of Symbol 21 with a Valid SENS_RES that does not
 * indicate bit frame SDD: Symbol 3 to Symbol 23, INT_COLL_PEND 1 (Activity
 * 2.3 Reqs 9.3.4.4, 9.3.4.24), the activity ends without resolving C, the
 * poll is not complete and A stays remembered (nfcs_digital_slept_poll()).
 * The frames: SENS_REQ, SLP_REQ (Symbol 19), ALL_REQ (Symbol 0), two SDD_REQ
 * (one collision), SEL_REQ, SLP_REQ (Symbol 20), SENS_REQ (Symbol 21), then
 * B's activation, ALL_REQ and SEL_REQ; no SDD_REQ after Symbol 21.
 * With C's SENS_RES 00h 0Ch instead (bit frame SDD 00000b, Table 10) C is
 * resolved, the poll is complete, and A is forgotten.
 */
ZTEST(digital_faults, test_symbol23_keeps_the_list)
{
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t c[] = {0x11, 0x22, 0x33, 0x44};
	static const uint8_t sens_c[][2] = {{0x03, 0x00}, {0x00, 0x0C}};
	static const enum test_cmd at23[] = {
		TEST_CMD_SENS_REQ, TEST_CMD_SLP_REQ, TEST_CMD_ALL_REQ, TEST_CMD_SDD_REQ,
		TEST_CMD_SDD_REQ,  TEST_CMD_SEL_REQ, TEST_CMD_SLP_REQ, TEST_CMD_SENS_REQ,
		TEST_CMD_ALL_REQ,  TEST_CMD_SEL_REQ,
	};

	for (size_t k = 0; k < ARRAY_SIZE(sens_c); k++) {
		struct nfcs_backend_event evt;
		uint32_t mark;

		st25r3916_emul_listeners_clear(test_emul);
		test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
		test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
		test_card_add(2, c, 4, NFCA_CARD_SEL_RES_NFC_DEP);
		memcpy(test_cfgs[2].sens_res, sens_c[k], 2);
		test_card_present(1, false);
		test_card_present(2, false);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id4, 4);
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
		zassert_equal(test_data()->slept_count, 1);
		test_card_present(0, false);
		test_card_present(1, true);
		test_card_present(2, true);
		mark = test_air_count();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, b, 4);
		if (k == 0) {
			zassert_equal(test_data()->slept_count, 1, "forgotten after Symbol 23");
			zassert_equal(nfca_card_stats(&test_cards[2])->activated, 0, "C resolved");
			test_expect_frames(mark, at23, ARRAY_SIZE(at23));
		} else {
			zassert_equal(test_data()->slept_count, 0, "a complete poll kept A");
			zassert_equal(nfca_card_stats(&test_cards[2])->activated, 1,
				      "C not resolved");
		}
		test_check_timing(mark);
		test_stop();
		test_settle();
	}
	test_check_violations();
}

/*
 * The documented fields: after DISCOVERED count is the event's count, after
 * ACTIVATED 1 ("candidates, or 1 with the active one"), and state follows the
 * table of digital_backend.h.
 */
ZTEST(digital_faults, test_data_fields)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	static const uint8_t c[] = {0x11, 0x22, 0x33, 0x46};
	struct nfcs_backend_event evt;

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(2, c, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	zassert_equal(test_data()->state, NFCS_DIGITAL_POLLING);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(test_data()->state, NFCS_DIGITAL_CANDIDATES);
	zassert_equal(test_data()->count, evt.count);
	zassert_ok(BE_API->select(&test_be, 1, test_cand_proto(&test_be, 1)));
	zassert_equal(test_data()->state, NFCS_DIGITAL_SELECTED);
	zassert_equal(test_data()->index, 1);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(test_data()->state, NFCS_DIGITAL_ACTIVE);
	zassert_equal(test_data()->count, 1, "count after ACTIVATED from SELECTED");
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));

	/* ACTIVATED straight from a poll, after the earlier DISCOVERED of 3. */
	test_card_present(1, false);
	test_card_present(2, false);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	zassert_equal(test_data()->count, 1, "count after ACTIVATED from a poll");
	test_stop();
	zassert_equal(test_data()->state, NFCS_DIGITAL_IDLE);
	zassert_false(test_data()->held || test_data()->release_owed);
	test_check_violations();
}

/*
 * stop() resets wake: an abort() before stop() leaves no give behind, so the
 * first sleep of the next discovery, GT_A, is kept in full (digital_backend.h,
 * stop(); Activity 2.3 Req 7.1.1.2).
 */
ZTEST(digital_faults, test_stop_drops_pending_wake)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	BE_API->abort(&test_be);
	test_stop();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	test_check_timing(0);
	test_check_violations();
}

/*
 * Whole ticks: next_poll after a release and after stop() must not come a
 * fraction of a tick early. The release and the stop are made late in a
 * tick, where a time point without its extra tick ends early. Poll period
 * after deactivate(); tFIELD_OFF after stop() (digital_backend.h).
 */
ZTEST(digital_faults, test_time_points_whole)
{
	struct nfcs_backend_event evt;
	uint32_t mark;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	mark = test_air_count();
	test_late_in_tick();
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	zassert_true(test_air(mark + 1).start_us - test_air(mark).start_us >=
			     TEST_PERIOD_MS * 1000LL,
		     "poll %lld us after a release",
		     test_air(mark + 1).start_us - test_air(mark).start_us);

	mark = test_air_count();
	test_late_in_tick();
	test_stop();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	zassert_true(test_air(mark + 1).start_us - test_air(mark).start_us >= DOC_FIELD_OFF_US,
		     "field off %lld us after stop()",
		     test_air(mark + 1).start_us - test_air(mark).start_us);
	test_check_violations();
}

/* Busy-wait to @p tenths of the way into a system tick. */
static void to_phase(unsigned int tenths)
{
	uint64_t per_tick = k_ticks_to_cyc_floor64(1);

	while ((k_cycle_get_64() % per_tick) * 10 / per_tick != tenths) {
		k_busy_wait(1);
	}
}

/* wait_event(K_NO_WAIT) over and over, a few microseconds apart, until an event. */
static struct nfcs_backend_event poll_no_wait(void)
{
	struct nfcs_backend_event evt;
	int64_t end = test_now_us() + 2000000;
	int ret;

	while ((ret = BE_API->wait_event(&test_be, &evt, K_NO_WAIT)) == -EAGAIN) {
		zassert_true(test_now_us() < end, "no event");
		k_busy_wait(7);
	}
	zassert_ok(ret);

	return evt;
}

/*
 * A time point never comes early by a fraction of a tick, whatever the
 * phase of the tick it starts at. A caller that asks with K_NO_WAIT again and
 * again gets the poll the moment it is due (wait_event(): "with K_NO_WAIT one
 * poll runs if it is due"), so a time point that ends at the tick boundary
 * before its time shows here. After a release, the poll period; after
 * stop(), tFIELD_OFF (Activity 2.3 Table 26, 5.1 ms); measured from the air
 * log in microseconds.
 */
ZTEST(digital_faults, test_time_points_at_every_phase)
{
	static const unsigned int phases[] = {1, 5, 9};
	struct nfcs_backend_event evt;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	for (size_t p = 0; p < ARRAY_SIZE(phases); p++) {
		uint32_t mark = test_air_count();
		int64_t gap;

		to_phase(phases[p]);
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
		evt = poll_no_wait();
		test_expect_activated(&evt, id4, 4);
		gap = test_air(mark + 1).start_us - test_air(mark).start_us;
		zassert_true(gap >= TEST_PERIOD_MS * 1000LL,
			     "phase %u/10: poll %lld us after release", phases[p], gap);

		mark = test_air_count();
		to_phase(phases[p]);
		test_stop();
		test_start();
		evt = poll_no_wait();
		test_expect_activated(&evt, id4, 4);
		gap = test_air(mark + 1).start_us - test_air(mark).start_us;
		zassert_true(gap >= DOC_FIELD_OFF_US, "phase %u/10: field off %lld us after stop()",
			     phases[p], gap);
	}
	test_check_timing(0);
	test_check_violations();
}

/*
 * After a failed poll (-EIO: next_poll = now + tFIELD_OFF): the next field-on
 * comes no earlier than tFIELD_OFF, asked for with K_NO_WAIT again and again.
 * (The field-off of a failed poll follows the GT_A sleep, which ends on a
 * tick boundary, so its phase cannot be chosen here.)
 */
ZTEST(digital_faults, test_time_point_after_error)
{
	struct nfcs_backend_event evt;
	uint32_t mark;
	int ret;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_present(0, false);
	test_start();
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_REQA, 0, 1);
	ret = BE_API->wait_event(&test_be, &evt, K_NO_WAIT);
	zassert_equal(ret, -EIO);
	mark = test_air_count();
	zassert_equal(test_air(mark - 1).kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	test_card_present(0, true);
	evt = poll_no_wait();
	test_expect_activated(&evt, id4, 4);
	zassert_true(test_air(mark).start_us - test_air(mark - 1).start_us >= DOC_FIELD_OFF_US,
		     "field off %lld us after -EIO",
		     test_air(mark).start_us - test_air(mark - 1).start_us);
	test_check_violations();
}

/*
 * deactivate() whose put returns -EALREADY (someone else gave the reference
 * back): -EIO, and then Zephyr counts none and the backend holds none
 * (digital_backend.h, deactivate() -EIO). Runtime PM only.
 */
ZTEST(digital_faults, test_deactivate_put_already)
{
	struct nfcs_backend_event evt;
	int ret;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
	}
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	zassert_ok(pm_device_runtime_put(test_chip));
	ret = BE_API->deactivate(&test_be, NFCS_RELEASE_DROP);
	zassert_equal(ret, -EIO, "deactivate() returned %d", ret);
	zassert_false(test_data()->held, "a reference Zephyr does not count is held");
	zassert_ok(BE_API->stop(&test_be), "stop() put a reference back again");
	chip_power_down_by_hand();
}
