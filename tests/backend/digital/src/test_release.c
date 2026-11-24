/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.6.6 and 6.7;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.7.2 (Table 17) and 6.9
 */

/*
 * deactivate() with SLEEP and DROP, the sleep list as the ops show it, and
 * stop() in every state. digital_backend.h, "The sleep list", deactivate(),
 * stop().
 */

#include <string.h>

#include <zephyr/pm/device_runtime.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "common.h"

ZTEST_SUITE(digital_release, NULL, NULL, test_before, test_after, NULL);

static const uint8_t id4[] = {0x12, 0x34, 0x56, 0x78};
static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

static struct nfcs_backend_event activate_one(const uint8_t *id, uint8_t len)
{
	struct nfcs_backend_event evt;

	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id, len);

	return evt;
}

/* Wait long enough for @p polls more polls, none of which may report anything. */
static void expect_nothing_for(unsigned int polls)
{
	uint32_t ons = test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON);

	/*
	 * A poll with the card lasts under 400 ms at any tick rate: at 100 Hz
	 * each emulated frame takes three ticks.
	 */
	test_wait(K_MSEC(polls * (TEST_PERIOD_MS + 400) + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_true(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON) >= ons + polls,
		     "%u polls, expected %u or more",
		     test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON) - ons, polls);
}

/*
 * SLEEP: SLP_REQ (Activity 2.3 Reqs 9.6.6.1, 9.6.6.2), then field off, put, POLLING,
 * the next poll after the larger of the period and tFIELD_OFF. The card
 * counts one SLP_REQ more than before the call: it had others in the poll
 * already (Collision Resolution, Symbol 20, Req 9.3.4.21), which this test
 * does not count.
 */
DTEST(digital_release, test_deactivate_sleep)
{
	struct st25r3916_emul_air_event ev;
	uint32_t mark;
	uint32_t slp;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	activate_one(id7, 7);
	mark = test_air_count();
	slp = nfca_card_stats(&test_cards[0])->slp_req;
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FRAME), 1);
	ev = test_air(mark);
	zassert_equal(test_cmd_of(&ev), TEST_CMD_SLP_REQ, "the frame is SLP_REQ");
	test_expect_nfca_timers(&ev);
	zassert_equal(test_air(mark + 1).kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	zassert_equal(nfca_card_stats(&test_cards[0])->slp_req, slp + 1);
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_OFF, "field not off");
	test_expect_idle_power();
	zassert_equal(BE_API->presence(&test_be), -ENOTCONN, "POLLING");
	zassert_equal(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP), -ENOTCONN);
	test_check_timing(0);
}

/* DROP: no frame, then field off; a card still there is found again at the next poll. */
DTEST(digital_release, test_deactivate_drop)
{
	struct nfcs_backend_event evt;
	struct st25r3916_emul_air_event off;
	struct st25r3916_emul_air_event on;
	uint32_t mark;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	activate_one(id7, 7);
	mark = test_air_count();
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FRAME), 0, "DROP sends no frame");
	off = test_air(mark);
	zassert_equal(off.kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	test_expect_idle_power();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	on = test_air(mark + 1);
	zassert_equal(on.kind, ST25R3916_EMUL_AIR_FIELD_ON);
	zassert_true(on.start_us - off.start_us >= TEST_PERIOD_MS * 1000LL,
		     "next poll after %lld us", on.start_us - off.start_us);
}

/* deactivate() argument and state rules. */
DTEST(digital_release, test_deactivate_rules)
{
	zassert_equal(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP), -ENOTCONN, "IDLE");
	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	activate_one(id4, 4);
	zassert_equal(BE_API->deactivate(&test_be, (enum nfcs_release)7), -EINVAL);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE");
	zassert_true(st25r3916_emul_field_is_on(test_emul));
}

/*
 * The chip misbehaves during SLEEP: -EIO, still ACTIVE with the reference
 * held; only stop() follows (digital_backend.h, deactivate() -EIO).
 */
DTEST(digital_release, test_deactivate_chip_fails)
{
	struct nfcs_backend_event evt;
	int ret;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	activate_one(id4, 4);
	st25r3916_emul_rf_faults(test_emul, ST25R3916_EMUL_RF_NO_TXE);
	ret = BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP);
	st25r3916_emul_rf_faults(test_emul, 0);
	zassert_equal(ret, -EIO, "deactivate() returned %d", ret);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "still ACTIVE (rw.h)");
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(test_chip), 1, "the reference is held");
	}
	/* Only stop() follows; it releases everything, and the card is found again. */
	test_stop();
	test_expect_idle_power();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
}

/* A tag released with SLEEP that stays in the field is not reported again. */
DTEST(digital_release, test_slept_tag_stays)
{
	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	activate_one(id7, 7);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	expect_nothing_for(3);
	test_expect_idle_power();
}

/*
 * A Collision Resolution that ends on an air error is
 * not complete (activity_nfca.h, nfcs_act_nfca_resolve(), Errors: the device
 * in progress is dropped, @c complete false), so the sleep list is kept
 * (digital_backend.h, nfcs_digital_slept_poll()): Activity 2.3 sets
 * INT_COLL_PEND to 0b only at Symbols 1 and 22 (Reqs 9.3.4.2 and 9.3.4.23),
 * and the poller did not see every device. The tag released with SLEEP stays;
 * in the next poll its SEL_RES of cascade level 1 is damaged (a wrong CRC_A),
 * so that poll resolves no device. The polls after it resolve the tag, which
 * is still remembered and not reported. Each poll but the damaged one sends
 * the two SEL_REQ of the double-size NFCID1; that one sends one. Catches an
 * air error taken as a complete resolution, which forgets the tag and
 * reports it at the next poll.
 */
DTEST(digital_release, test_slept_tag_kept_after_air_error)
{
	uint32_t from;
	uint32_t polls;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	activate_one(id7, 7);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	from = test_air_count();
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC,
						     .on = NFCA_CARD_ON_SEL_RES,
						     .level = 1});
	expect_nothing_for(3);
	polls = test_air_events(from, ST25R3916_EMUL_AIR_FIELD_ON);
	zassert_equal(test_air_frames(from, TEST_CMD_SEL_REQ), 2 * polls - 1,
		      "%u polls: the damaged SEL_RES was not met once", polls);
	test_expect_idle_power();
}

/* With a second tag in the field, only the other one is reported. */
DTEST(digital_release, test_slept_tag_and_another)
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
}

/* A tag that leaves for one complete poll and comes back is reported again. */
DTEST(digital_release, test_slept_tag_leaves_and_returns)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	activate_one(id7, 7);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_card_present(0, false);
	expect_nothing_for(1);
	test_card_present(0, true);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
}

/* A random NFCID1 cannot be recognised: reported again at the next poll, with a new NFCID1. */
DTEST(digital_release, test_slept_random_tag)
{
	struct nfcs_backend_event evt;
	struct nfcs_backend_event again;

	test_card_add_random(0, 1234);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.id_len, 4);
	zassert_equal(evt.target.id[0], NFCS_DIG_NFCA_NFCID1_RANDOM);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	again = test_wait(K_MSEC(2 * TEST_PERIOD_MS), 0);
	zassert_equal(again.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(again.target.id[0], NFCS_DIG_NFCA_NFCID1_RANDOM);
	zassert_true(memcmp(evt.target.id, again.target.id, 4) != 0, "a new NFCID1 each field-on");
}

/* stop() forgets the sleep list: after stop and start the tag is reported again. */
DTEST(digital_release, test_stop_forgets)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	activate_one(id4, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	test_stop();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
}

/* The first device of the next poll: ACTIVATED at once, or index 0 of DISCOVERED. */
static struct nfcs_backend_event take_first(void)
{
	struct nfcs_backend_event evt = test_wait(TEST_EVENT_TIMEOUT, 0);

	if (evt.type == NFCS_BE_EVT_DISCOVERED) {
		zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	}
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);

	return evt;
}

/*
 * The list holds NFCS_DIGITAL_SLEPT_MAX entries and drops the oldest. Four
 * tags stay in the field and are released with SLEEP one by one, which
 * fills the list; a poll then finds nothing. A fifth tag that Collision
 * Resolution finds first (b1 of its first byte is 1, the others' 0) is
 * reported and released with SLEEP too: the oldest entry is dropped, and
 * that tag is reported again although it never left.
 */
DTEST(digital_release, test_sleep_list_full)
{
	struct nfcs_backend_event evt;
	uint8_t first[4];

	zassert_equal(NFCS_DIGITAL_SLEPT_MAX, 4);
	for (uint8_t i = 0; i < 4; i++) {
		test_card_add(i, (const uint8_t[]){0x10 << i, 1, 2, 3}, 4, NFCA_CARD_SEL_RES_T2T);
	}
	test_card_add(4, (const uint8_t[]){0x01, 1, 2, 3}, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_present(4, false);

	test_start();
	for (uint8_t i = 0; i < 4; i++) {
		evt = take_first();
		if (i == 0) {
			memcpy(first, evt.target.id, 4);
		}
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	}
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);

	test_card_present(4, true);
	evt = take_first();
	zassert_mem_equal(evt.target.id, test_cfgs[4].nfcid1, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	evt = take_first();
	zassert_mem_equal(evt.target.id, first, 4, "the oldest entry was not dropped");
}

/*
 * stop() in every state: IDLE, POLLING, CANDIDATES, SELECTED, ACTIVE. 0, the
 * field off, no reference; IDLE afterwards (discovery_start() works).
 */
DTEST(digital_release, test_stop_every_state)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;

	/* IDLE, twice. */
	test_stop();
	test_stop();
	test_expect_idle_power();

	/* POLLING, between polls. */
	test_start();
	test_wait(K_NO_WAIT, -EAGAIN);
	test_stop();
	test_expect_idle_power();

	/* CANDIDATES and SELECTED. */
	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(test_chip), 1, "CANDIDATES holds one");
	}
	test_stop();
	test_expect_idle_power();
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -EBUSY, "candidates dropped");

	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_ok(BE_API->select(&test_be, 1, test_cand_proto(&test_be, 1)));
	test_stop();
	test_expect_idle_power();

	/* ACTIVE. */
	st25r3916_emul_listeners_clear(test_emul);
	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	activate_one(a, 4);
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(test_chip), 1, "ACTIVE holds one");
	}
	test_stop();
	test_expect_idle_power();
	test_start();
	test_check_timing(0);
}

/*
 * stop() when the field-off fails on the bus: -EIO, IDLE all the same, no
 * reference held. The field is switched off by hand afterwards.
 */
DTEST(digital_release, test_stop_chip_fails)
{
	int ret;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	activate_one(id4, 4);
	st25r3916_emul_fail(test_emul, 0, 1, -EIO);
	ret = BE_API->stop(&test_be);
	st25r3916_emul_fail(test_emul, 0, 0, 0);
	zassert_equal(ret, -EIO, "stop() returned %d", ret);
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		zassert_equal(pm_device_runtime_usage(test_chip), 0);
	} else {
		(void)st25r3916_field_off(test_chip);
	}
	test_start();
}
