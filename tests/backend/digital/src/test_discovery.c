/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 6.6, 9.2 to 9.4;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8
 */

/*
 * Discovery through the backend's ops: capabilities, discovery_start(), the
 * poll with no card, one card of each NFCID1 size, several cards with
 * collisions at each cascade level, more cards than the limit, and cards
 * that are not Type 2.
 */

#include <string.h>

#include "common.h"
#include "isodep_fixture.h"

ZTEST_SUITE(digital_discovery, NULL, NULL, test_before, test_after, NULL);

static const struct nfcs_discovery_cfg cfg_a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

/* digital_backend.h, get_caps(): the four values, no chip access. */
DTEST(digital_discovery, test_caps)
{
	struct nfcs_backend_caps caps;
	uint32_t frames = st25r3916_emul_frame_count(test_emul);

	memset(&caps, 0xFF, sizeof(caps));
	zassert_ok(BE_API->get_caps(&test_be, &caps));
	zassert_equal(caps.poll_techs, NFCS_TECH_BIT(NFCS_TECH_A));
	zassert_equal(caps.listen_techs, 0);
	zassert_equal(caps.max_xfer, NFCS_DIGITAL_MAX_XFER);
	zassert_equal(caps.max_xfer, ST25R3916_FIFO_SIZE);
	zassert_equal(caps.max_targets, NFCS_ACT_NFCA_DEVICES_LIMIT);
	/* CON_DEVICES_LIMIT_A, CHOSEN 4 in activity_nfca.h (Activity 2.3 Table 11 gives none). */
	zassert_equal(caps.max_targets, 4);
	zassert_equal(st25r3916_emul_frame_count(test_emul), frames, "touched the chip");
	/* send() is never supported. */
	zassert_equal(BE_API->send(&test_be, (const uint8_t[]){0}, 1, K_NO_WAIT), -ENOTSUP);
}

/* digital_backend.h, discovery_start(): the codes, no chip access, nothing changes on error. */
DTEST(digital_discovery, test_discovery_start_rules)
{
	static const uint32_t bad[] = {
		0,
		NFCS_TECH_BIT(NFCS_TECH_B),
		NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_F),
		NFCS_TECH_MASK,
	};
	uint32_t frames = st25r3916_emul_frame_count(test_emul);
	struct nfcs_backend_event evt;

	zassert_equal(BE_API->discovery_start(&test_be, NULL), -EINVAL);
	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		const struct nfcs_discovery_cfg cfg = {.poll_techs = bad[i]};

		zassert_equal(BE_API->discovery_start(&test_be, &cfg), -ENOTSUP, "techs %x",
			      bad[i]);
	}
	zassert_equal(BE_API->discovery_start(&test_be_unready, &cfg_a), -ENODEV);
	/* Still IDLE: wait_event() is -EBUSY there. */
	zassert_equal(BE_API->wait_event(&test_be, &evt, K_NO_WAIT), -EBUSY);
	zassert_ok(BE_API->discovery_start(&test_be, &cfg_a));
	zassert_equal(st25r3916_emul_frame_count(test_emul), frames, "touched the chip");
	zassert_equal(BE_API->discovery_start(&test_be, &cfg_a), -EBUSY, "not IDLE");
	zassert_equal(test_air_count(), 0, "no field before wait_event()");
	test_stop();
	zassert_ok(BE_API->discovery_start(&test_be, &cfg_a));
}

/*
 * No card: wait_event() returns -EAGAIN at its timeout, no earlier and not
 * later than one poll; still POLLING, field off, no reference; between polls
 * at least the larger of the poll period and tFIELD_OFF.
 */
DTEST(digital_discovery, test_no_card)
{
	const int64_t timeout_ms = 3 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2;
	struct nfcs_backend_event evt;
	int64_t t0;
	int64_t took;
	int64_t last_off = -1;

	test_start();
	t0 = k_uptime_get();
	test_wait(K_MSEC(timeout_ms), -EAGAIN);
	took = k_uptime_get() - t0;
	zassert_true(took >= timeout_ms, "returned after %lld ms", took);
	zassert_true(took <= timeout_ms + 100 + 2 * test_tick_us() / 1000, "returned after %lld ms",
		     took);
	test_expect_idle_power();

	/* Polls ran, each a field-on, a SENS_REQ and a field-off; nothing else on air. */
	zassert_true(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON) >= 3);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON),
		      test_air_frames(0, TEST_CMD_SENS_REQ));
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FRAME),
		      test_air_frames(0, TEST_CMD_SENS_REQ));
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FIELD_OFF) {
			last_off = ev.start_us;
		} else if (ev.kind == ST25R3916_EMUL_AIR_FIELD_ON && last_off >= 0) {
			zassert_true(ev.start_us - last_off >=
					     MAX(TEST_PERIOD_MS * 1000LL, DOC_FIELD_OFF_US),
				     "poll %lld us after the last field-off",
				     ev.start_us - last_off);
		}
	}
	test_check_timing(0);

	/* State unchanged: still POLLING (select() is -EBUSY, a second wait is allowed). */
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -EBUSY);
	zassert_equal(BE_API->presence(&test_be), -ENOTCONN);
	zassert_equal(BE_API->wait_event(&test_be, &evt, K_NO_WAIT), -EAGAIN);
}

/*
 * discovery_start(): "next_poll is left as it is, so a poll is due at once
 * unless stop() switched the field off less than tFIELD_OFF ago". stop()
 * between polls switches nothing off, so after stop() and discovery_start()
 * a poll is due at once, however recent the last poll was.
 */
DTEST(digital_discovery, test_stop_polling_then_start)
{
	test_start();
	test_wait(K_NO_WAIT, -EAGAIN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1);
	test_stop();
	k_sleep(K_USEC(NFCS_ACT_FIELD_OFF_US));
	test_start();
	test_wait(K_NO_WAIT, -EAGAIN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 2,
		      "no poll at once after stop() and discovery_start()");
}

/*
 * stop() with the field on, discovery_start() at once: the first poll waits
 * for tFIELD_OFF after the field-off, and no more; the poll period does not
 * apply after stop(). digital_backend.h, stop() and discovery_start().
 */
DTEST(digital_discovery, test_stop_field_on_then_start)
{
	static const uint8_t id4[] = {0x12, 0x34, 0x56, 0x78};
	struct st25r3916_emul_air_event off;
	struct st25r3916_emul_air_event on;
	struct nfcs_backend_event evt;
	uint32_t mark;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	mark = test_air_count();
	test_stop();
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	off = test_air(mark);
	on = test_air(mark + 1);
	zassert_equal(off.kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	zassert_equal(on.kind, ST25R3916_EMUL_AIR_FIELD_ON);
	zassert_true(on.start_us - off.start_us >= DOC_FIELD_OFF_US, "field off %lld us",
		     on.start_us - off.start_us);
	zassert_true(on.start_us - off.start_us < TEST_PERIOD_MS * 1000LL,
		     "the poll period applied after stop(): %lld us", on.start_us - off.start_us);
}

/* K_NO_WAIT: one poll if one is due, none if not. digital_backend.h, wait_event(). */
DTEST(digital_discovery, test_no_wait)
{
	test_start();
	test_wait(K_NO_WAIT, -EAGAIN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1, "%u polls",
		      test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON));
	test_wait(K_NO_WAIT, -EAGAIN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1, "no poll was due");
	test_expect_idle_power();
}

static const uint8_t id4[] = {0x12, 0x34, 0x56, 0x78};
static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
static const uint8_t id10[] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x99, 0xAA};

/*
 * One Type 2 card of each NFCID1 size: ACTIVATED with its NFCID1; field on,
 * target active. One SEL_REQ per cascade level in Collision Resolution and
 * one per level again in Device Activation from SLEEP_A, the card being
 * asleep after Symbol 22 (activity_nfca.h; Activity 2.3 Reqs 9.4.4.5 to
 * 9.4.4.11).
 */
DTEST(digital_discovery, test_one_card_each_size)
{
	const uint8_t *ids[] = {id4, id7, id10};
	const uint8_t lens[] = {4, 7, 10};

	for (size_t i = 0; i < ARRAY_SIZE(ids); i++) {
		struct nfcs_backend_event evt;
		uint8_t data[16];

		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_card_add(0, ids[i], lens[i], NFCA_CARD_SEL_RES_T2T);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, ids[i], lens[i]);
		zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
		zassert_true(st25r3916_emul_field_is_on(test_emul), "field off with a target");
		/* One SEL_REQ per cascade level (Digital 2.3 Table 13), twice. */
		zassert_equal(test_air_frames(0, TEST_CMD_SEL_REQ), 2 * (i + 1));
		zassert_true(nfca_card_starred(&test_cards[0]), "not woken from SLEEP_A");
		zassert_equal(BE_API->presence(&test_be), -EAGAIN);
		zassert_ok(test_read(0, data, K_MSEC(100)));
		zassert_mem_equal(data, test_memory[0], 16);
		test_check_timing(0);
		test_stop();
		test_expect_idle_power();
	}
}

/*
 * The order Collision Resolution finds devices in: at a collision the bit is
 * set to 1 (activity_nfca.h, nfcs_act_nfca_resolve() step 1), so of the cards
 * still in, the one whose cascade levels, bit by bit from b1 of the first
 * byte, first has a 1 where another has a 0.
 */
static void cln_bits(const struct nfca_card_config *cfg, uint8_t out[15])
{
	unsigned int levels = cfg->nfcid1_len == 4 ? 1 : cfg->nfcid1_len == 7 ? 2 : 3;

	memset(out, 0, 15);
	for (unsigned int l = 0; l < levels; l++) {
		const uint8_t *id = &cfg->nfcid1[3 * l];

		if (l + 1 < levels) {
			out[4 * l] = NFCS_DIG_NFCA_CT;
			memcpy(&out[4 * l + 1], id, 3);
		} else {
			memcpy(&out[4 * l], id, 4);
		}
	}
}

static bool found_before(size_t a, size_t b)
{
	uint8_t x[15];
	uint8_t y[15];

	cln_bits(&test_cfgs[a], x);
	cln_bits(&test_cfgs[b], y);
	for (unsigned int i = 0; i < 15 * 8; i++) {
		bool xa = (x[i / 8] & BIT(i % 8)) != 0;
		bool yb = (y[i / 8] & BIT(i % 8)) != 0;

		if (xa != yb) {
			return xa;
		}
	}

	return a < b;
}

static void expected_order(size_t n, size_t order[TEST_CARDS])
{
	for (size_t i = 0; i < n; i++) {
		order[i] = i;
	}
	for (size_t i = 0; i < n; i++) {
		for (size_t j = i + 1; j < n; j++) {
			if (found_before(order[j], order[i])) {
				size_t t = order[i];

				order[i] = order[j];
				order[j] = t;
			}
		}
	}
}

/*
 * @p n cards: DISCOVERED with the count of Type 2 cards (at most the limit);
 * then for each index a fresh discovery, select() and ACTIVATED with the
 * device of that index. Only a resolution that ends at the limit leaves its
 * last device selected (activity_nfca.h, nfcs_act_nfca_resolve(), the states
 * the devices are left in): that one is activated without a frame. Every
 * other device is asleep and is activated with one ALL_REQ and a SEL_REQ per
 * cascade level, no SDD_REQ (activity_nfca.h, nfcs_act_nfca_activate();
 * Activity 2.3 Reqs 9.4.4.1 to 9.4.4.11).
 */
static void discover_all(size_t n, size_t expect_count)
{
	size_t order[TEST_CARDS];

	expected_order(n, order);
	for (size_t idx = 0; idx < expect_count; idx++) {
		const struct nfca_card_config *cfg;
		struct nfcs_backend_event evt;
		uint32_t mark;
		uint8_t data[16];
		size_t chosen = order[idx];

		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
		zassert_equal(evt.count, expect_count, "count %u", evt.count);
		zassert_true(st25r3916_emul_field_is_on(test_emul), "CANDIDATES: field on");
		zassert_equal(BE_API->select(&test_be, expect_count, NFCS_PROTO_T2T), -EINVAL);
		zassert_equal(BE_API->exchange(&test_be, &(struct nfcs_xfer){0}), -ENOTCONN);
		zassert_ok(BE_API->select(&test_be, idx, test_cand_proto(&test_be, idx)));
		zassert_equal(BE_API->select(&test_be, idx, NFCS_PROTO_T2T), -EBUSY,
			      "not CANDIDATES");

		mark = test_air_count();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		cfg = &test_cfgs[chosen];
		test_expect_activated(&evt, cfg->nfcid1, cfg->nfcid1_len);
		zassert_equal(nfca_card_state(&test_cards[chosen]), NFCA_CARD_ACTIVE, "idx %u",
			      idx);
		if (idx == expect_count - 1 && n >= NFCS_ACT_NFCA_DEVICES_LIMIT) {
			zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FRAME), 0,
				      "the selected device needs no frame");
		} else {
			unsigned int levels = cfg->nfcid1_len == 4   ? 1
					      : cfg->nfcid1_len == 7 ? 2
								     : 3;

			zassert_equal(test_air_frames(mark, TEST_CMD_ALL_REQ), 1);
			zassert_equal(test_air_frames(mark, TEST_CMD_SEL_REQ), levels);
			zassert_equal(test_air_frames(mark, TEST_CMD_SDD_REQ), 0);
		}
		zassert_ok(test_read(1, data, K_MSEC(100)));
		zassert_mem_equal(data, &test_memory[chosen][4], 16, "idx %u", idx);
		test_check_timing(0);
		test_stop();
		st25r3916_emul_air_clear(test_emul);
		k_sleep(K_USEC(NFCS_ACT_FIELD_OFF_US));
	}
}

/* Two cards colliding at cascade level 1: single size, differing in the last byte. */
DTEST(digital_discovery, test_two_cards_cl1)
{
	test_card_add(0, (const uint8_t[]){0x11, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x11, 0x22, 0x33, 0x45}, 4, NFCA_CARD_SEL_RES_T2T);
	discover_all(2, 2);
}

/* Two double-size cards with the same CL1, colliding at cascade level 2. */
DTEST(digital_discovery, test_two_cards_cl2)
{
	test_card_add(0, (const uint8_t[]){0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x04, 0x10, 0x20, 0x31, 0x40, 0x50, 0x60}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	discover_all(2, 2);
}

/* Two triple-size cards with the same CL1 and CL2, colliding at cascade level 3. */
DTEST(digital_discovery, test_two_cards_cl3)
{
	test_card_add(0, (const uint8_t[]){0x05, 1, 2, 3, 4, 5, 6, 7, 8, 9}, 10,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x05, 1, 2, 3, 4, 5, 6, 0x87, 8, 9}, 10,
		      NFCA_CARD_SEL_RES_T2T);
	discover_all(2, 2);
}

/*
 * Three cards: two double-size colliding at CL2, and a single-size one
 * colliding with both at CL1 (its first byte against CT). Their SENS_RES
 * differ in the size bits, so the SENS_RES itself collides: damaged, and
 * resolution runs all the same (activity_nfca.h, nfcs_act_nfca_detect(),
 * -EBADMSG).
 */
DTEST(digital_discovery, test_three_cards)
{
	test_card_add(0, (const uint8_t[]){0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x04, 0x10, 0x20, 0x31, 0x40, 0x50, 0x60}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(2, (const uint8_t[]){0x5A, 0x6B, 0x7C, 0x8D}, 4, NFCA_CARD_SEL_RES_T2T);
	discover_all(3, 3);
}

/*
 * Four cards, collisions at all three levels: two triple-size ones that
 * differ in CL3, a double-size one sharing their CL1 (CT and the same three
 * bytes) and differing at CL2, and a single-size one.
 */
DTEST(digital_discovery, test_four_cards)
{
	test_card_add(0, (const uint8_t[]){0x05, 1, 2, 3, 4, 5, 6, 7, 8, 9}, 10,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x05, 1, 2, 3, 4, 5, 0x46, 7, 8, 9}, 10,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(2, (const uint8_t[]){0x05, 1, 2, 0x13, 0x14, 0x15, 0x16}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(3, (const uint8_t[]){0x21, 0x22, 0x23, 0x24}, 4, NFCA_CARD_SEL_RES_T2T);
	discover_all(4, 4);
}

/*
 * Five cards: the limit is four (CON_DEVICES_LIMIT, activity_nfca.h); the
 * four found first are the candidates, the fifth is never selected.
 */
DTEST(digital_discovery, test_five_cards)
{
	size_t order[TEST_CARDS];

	for (uint8_t i = 0; i < 5; i++) {
		test_card_add(i, (const uint8_t[]){0x30 + i * 0x11, 0x01, 0x02, 0x03}, 4,
			      NFCA_CARD_SEL_RES_T2T);
	}
	expected_order(5, order);
	discover_all(5, 4);
	zassert_equal(nfca_card_stats(&test_cards[order[4]])->activated, 0,
		      "the fifth card was selected");
}

/*
 * A card that is neither Type 2 nor, in a build with ISO-DEP, ISO-DEP is
 * resolved, put to sleep when it is the one left selected, and not reported
 * (digital_backend.h, poll step 5). Without CONFIG_NFC_STACK_DIGITAL_ISODEP
 * that covers every SEL_RES but 00b. With it, a card whose SEL_RES says
 * ISO-DEP (b7 b6 = 01b, 11b) is kept and gets RATS (step 6); this card model
 * has no ISO-DEP layer and does not answer, so the activation fails, the
 * poll finds nothing (field off, no reference), and the next poll does the
 * same: one RATS per poll, nothing reported. Selected, the card takes one
 * SLP_REQ per poll, that of Collision Resolution (Symbol 20, activity_nfca.h
 * step 3); kept, it is woken for RATS with ALL_REQ and SEL_REQ, and gets no
 * SLP_REQ of step 5.
 */
DTEST(digital_discovery, test_not_type2)
{
	static const uint8_t sel[] = {NFCA_CARD_SEL_RES_T4A, NFCA_CARD_SEL_RES_NFC_DEP,
				      NFCA_CARD_SEL_RES_T4A | NFCA_CARD_SEL_RES_NFC_DEP};

	for (size_t i = 0; i < ARRAY_SIZE(sel); i++) {
		bool iso = IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) &&
			   (sel[i] & NFCA_CARD_SEL_RES_T4A) != 0;
		uint32_t mark = test_air_count();
		int64_t end;
		uint32_t polls;

		st25r3916_emul_listeners_clear(test_emul);
		test_card_add(0, id7, 7, sel[i]);
		test_start();
		/* Two polls at least; at 10 ms a tick a poll takes most of a period. */
		end = k_uptime_get() + 20 * TEST_PERIOD_MS;
		do {
			test_wait(K_MSEC(TEST_PERIOD_MS), -EAGAIN);
			polls = test_air_events(mark, ST25R3916_EMUL_AIR_FIELD_ON);
		} while (polls < 2 && k_uptime_get() < end);
		zassert_true(polls >= 2, "SEL_RES %02x: %u polls", sel[i], polls);
		zassert_true(nfca_card_stats(&test_cards[0])->activated >= polls,
			     "SEL_RES %02x: not resolved in every poll", sel[i]);
		if (iso) {
			zassert_equal(iso_rats_on_air(mark, true), polls,
				      "SEL_RES %02x: %u RATS without answer in %u polls", sel[i],
				      iso_rats_on_air(mark, true), polls);
			zassert_equal(iso_rats_on_air(mark, false), polls);
			zassert_equal(nfca_card_stats(&test_cards[0])->slp_req, polls,
				      "SEL_RES %02x: %u SLP_REQ in %u polls", sel[i],
				      nfca_card_stats(&test_cards[0])->slp_req, polls);
		} else {
			zassert_equal(iso_rats_on_air(mark, false), 0, "SEL_RES %02x: RATS",
				      sel[i]);
			zassert_true(nfca_card_stats(&test_cards[0])->slp_req >= polls,
				     "SEL_RES %02x: not put to sleep", sel[i]);
		}
		test_expect_idle_power();
		test_stop();
		test_settle();
	}
}

/*
 * A Type 2 card among others: without ISO-DEP only it is kept, and reported
 * at once. With ISO-DEP the Type 4A card is kept too, so the two are
 * candidates (DISCOVERED with 2): the Type 2 one, selected, is reported; the
 * Type 4A one (this model does not answer RATS) is not, and the poll goes
 * on: after one RATS without answer and a field-off, the next poll gives
 * the two candidates again.
 */
DTEST(digital_discovery, test_type2_among_others)
{
	struct nfcs_backend_event evt;

	test_card_add(0, (const uint8_t[]){0x11, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_T4A);
	test_card_add(1, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_add(2, (const uint8_t[]){0x55, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_NFC_DEP);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	if (IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP)) {
		uint32_t mark;

		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		zassert_equal(evt.count, 2);
		zassert_equal(iso_rats_on_air(0, false), 0, "RATS before a select");
		mark = test_air_count();
		zassert_ok(BE_API->select(&test_be, iso_candidate(true),
					  test_cand_proto(&test_be, iso_candidate(true))));
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DEACTIVATED, "the Type 4A card reported");
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		zassert_equal(evt.count, 2);
		zassert_equal(iso_rats_on_air(mark, true), 1, "one RATS, no answer");
		zassert_equal(iso_rats_on_air(mark, false), 1);
		zassert_true(test_air_events(mark, ST25R3916_EMUL_AIR_FIELD_OFF) >= 1,
			     "no field-off after the failed activation");
		zassert_ok(BE_API->select(&test_be, iso_candidate(false),
					  test_cand_proto(&test_be, iso_candidate(false))));
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id7, 7);
		zassert_equal(nfca_card_state(&test_cards[1]), NFCA_CARD_ACTIVE);
		zassert_not_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
		zassert_not_equal(nfca_card_state(&test_cards[2]), NFCA_CARD_ACTIVE);
	} else {
		test_expect_activated(&evt, id7, 7);
		zassert_equal(nfca_card_state(&test_cards[1]), NFCA_CARD_ACTIVE);
		zassert_not_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
		zassert_not_equal(nfca_card_state(&test_cards[2]), NFCA_CARD_ACTIVE);
		zassert_equal(iso_rats_on_air(0, false), 0);
	}

	/* Another Type 2 card: DISCOVERED with 2, or with 3 when ISO-DEP keeps the Type 4A one. */
	test_stop();
	test_card_add(3, (const uint8_t[]){0x66, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_T2T);
	k_sleep(K_USEC(NFCS_ACT_FIELD_OFF_US));
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ? 3 : 2);
}

/*
 * One card whose SENS_RES is damaged (a parity error): taken as an answer,
 * resolution runs and the card is found in the same poll.
 */
DTEST(digital_discovery, test_damaged_sens_res)
{
	const struct nfca_card_fault f = {.flags = NFCA_CARD_FAULT_PARITY,
					  .on = NFCA_CARD_ON_SENS_RES};
	struct nfcs_backend_event evt;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(0, &f);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1, "found in one poll");
}

/*
 * A card's SENS_RES does not decide whether it is resolved: the Poller
 * accepts every value and goes on (Digital 2.3 Req 6.6.3.5); any Response
 * ends Technology Detection with FOUND_A (Activity 2.3 Reqs 9.2.3.19,
 * 9.2.3.20), and an answered ALL_REQ starts resolution with CON_ANTICOLL = 1
 * whatever it holds (Reqs 9.3.4.2, 9.3.4.3, Symbols 1 and 2 to Symbol 4).
 * Bit frame SDD 00000b with 1100b (Table 10), an RFU code with two bits set,
 * all five set, 00000b without 1100b (a Syntax Error, Req 6.6.3.9), and one
 * bit set with 1100b (refused under Digital 1.0): each card is resolved and
 * reported in the first poll.
 */
DTEST(digital_discovery, test_sens_res_not_bit_frame_sdd)
{
	static const uint8_t sens[][2] = {
		{0x00, 0x0C}, {0x03, 0x00}, {0x1F, 0x00}, {0x00, 0x00}, {0x01, 0x0C}};

	for (size_t i = 0; i < ARRAY_SIZE(sens); i++) {
		struct nfcs_backend_event evt;

		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
		memcpy(test_cfgs[0].sens_res, sens[i], 2);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id4, 4);
		zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1,
			      "SENS_RES %02x %02x: not found in the first poll", sens[i][0],
			      sens[i][1]);
		test_stop();
		test_settle();
	}
}

/* CANDIDATES and wait_event() without select(): the candidates are dropped, the poll goes on. */
DTEST(digital_discovery, test_candidates_dropped)
{
	struct nfcs_backend_event evt;

	test_card_add(0, (const uint8_t[]){0x11, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x11, 0x22, 0x33, 0x45}, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	/* Within half a period no poll is due: -EAGAIN, field off, POLLING. */
	test_wait(K_MSEC(TEST_PERIOD_MS / 2), -EAGAIN);
	test_expect_idle_power();
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -EBUSY);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "found again at the next poll");
	test_check_timing(0);
}

/*
 * digital_backend.h, candidates() and select(): the devices of the poll as
 * candidates (NFCID1, SENS_RES, SEL_RES, protocols); -EBUSY outside CANDIDATES;
 * min(cap, n) copied with n reported; a protocol the candidate does not offer is
 * -EINVAL and the candidates stay.
 */
DTEST(digital_discovery, test_candidates_export)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	struct nfcs_candidate cands[NFCS_ACT_NFCA_DEVICES_LIMIT] = {0};
	struct nfcs_backend_event evt;
	uint8_t n = 0U;

	test_card_add(0, (const uint8_t[]){0x11, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, a, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_equal(BE_API->candidates(&test_be, cands, ARRAY_SIZE(cands), &n), -EBUSY, "IDLE");
	test_start();
	zassert_equal(BE_API->candidates(&test_be, cands, ARRAY_SIZE(cands), &n), -EBUSY,
		      "POLLING");
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2);

	zassert_ok(BE_API->candidates(&test_be, cands, 1, &n));
	zassert_equal(n, 2, "count is the number of candidates, not of copies");
	zassert_equal(cands[0].tech, NFCS_TECH_A);
	zassert_equal(cands[0].id_len, sizeof(a));
	zassert_mem_equal(cands[0].id, a, sizeof(a));
	zassert_equal(cands[0].nfca.sel_res, NFCA_CARD_SEL_RES_T2T);
	zassert_mem_equal(cands[0].nfca.sens_res, test_cfgs[1].sens_res, 2);
	zassert_equal(cands[0].protocols, BIT(NFCS_PROTO_T2T));
	zassert_equal(cands[1].id_len, 0, "only cap candidates copied");

	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_ISO_DEP), -EINVAL);
	zassert_equal(BE_API->select(&test_be, 2, NFCS_PROTO_T2T), -EINVAL);
	zassert_ok(BE_API->select(&test_be, 0, NFCS_PROTO_T2T));
	zassert_equal(BE_API->candidates(&test_be, cands, ARRAY_SIZE(cands), &n), -EBUSY,
		      "SELECTED");
}

/* digital_backend.h, discovery_start(), NFCS_DISCOVERY_SELECT_MANUAL: one device is a candidate. */
DTEST(digital_discovery, test_manual_one_device)
{
	const struct nfcs_discovery_cfg manual = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
						  .flags = NFCS_DISCOVERY_SELECT_MANUAL};
	struct nfcs_candidate cand = {0};
	struct nfcs_backend_event evt;
	uint8_t n = 0U;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(BE_API->discovery_start(&test_be, &manual));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 1);
	zassert_not_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE, "activated unasked");
	zassert_ok(BE_API->candidates(&test_be, &cand, 1, &n));
	zassert_equal(n, 1);
	zassert_ok(BE_API->select(&test_be, 0, NFCS_PROTO_T2T));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
}

/* wait_event() while ACTIVE is -EBUSY. */
DTEST(digital_discovery, test_wait_when_active)
{
	struct nfcs_backend_event evt;

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);
	zassert_equal(BE_API->wait_event(&test_be, &evt, K_NO_WAIT), -EBUSY);
	zassert_equal(BE_API->discovery_start(&test_be, &cfg_a), -EBUSY);
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -EBUSY);
}

/*
 * Two double-size cards that collide at cascade level 1 (different CL1) and
 * so are clean at level 2 of the first, whose rival went to IDLE on the
 * SEL_REQ CL1 (Activity 2.3 Req 6.3.1.5): another round follows the first
 * device and both are found. In the earlier flow the round followed because
 * INT_COLL_PEND was 1 across the levels (Reqs 9.3.4.5, 9.3.4.10); now it
 * follows after every device below the limit (activity_nfca.h step 3), so
 * this checks only that a rival dropped at CL1 is found in the next round,
 * as both flows do; discover_all() checks the activation frames, which
 * differ.
 */
DTEST(digital_discovery, test_rival_dropped_at_cl1_found_next_round)
{
	test_card_add(0, (const uint8_t[]){0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, (const uint8_t[]){0x05, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60}, 7,
		      NFCA_CARD_SEL_RES_T2T);
	discover_all(2, 2);
}

/*
 * A card woken from SLEEP_A with ALL_REQ ends in ACTIVE_A* and answers READ
 * there (Activity 2.3 Req 6.6.1.4 names ACTIVE_A and ACTIVE_A*;
 * activity_nfca.h, nfcs_act_nfca_activate()).
 */
DTEST(digital_discovery, test_read_in_active_a_star)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;
	uint8_t data[16];

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	/* Index 0, a, was put to sleep during Collision Resolution. */
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
	zassert_true(nfca_card_starred(&test_cards[0]), "not woken from SLEEP_A");
	zassert_ok(test_read(2, data, K_MSEC(100)));
	zassert_mem_equal(data, &test_memory[0][8], 16);
}

/*
 * stack.h, struct nfcs_target: bytes of id after id_len are 0. A triple-size
 * target first, then a single-size one reported into the same event: the
 * last six bytes are 0 although the event held the longer identifier.
 */
DTEST(digital_discovery, test_target_id_tail_zero)
{
	static const uint8_t id10[] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x99, 0xAA};
	static const uint8_t id4[] = {0x12, 0x34, 0x56, 0x78};
	struct nfcs_backend_event evt;

	test_card_add(0, id10, 10, NFCA_CARD_SEL_RES_T2T);
	test_start();
	memset(&evt, 0xFF, sizeof(evt));
	zassert_ok(BE_API->wait_event(&test_be, &evt, TEST_EVENT_TIMEOUT));
	test_expect_activated(&evt, id10, 10);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	test_card_present(0, false);
	test_card_add(1, id4, 4, NFCA_CARD_SEL_RES_T2T);
	memset(evt.target.id, 0xFF, sizeof(evt.target.id));
	zassert_ok(BE_API->wait_event(&test_be, &evt, TEST_EVENT_TIMEOUT));
	test_expect_activated(&evt, id4, 4);
	for (size_t i = 4; i < NFCS_TARGET_ID_MAX; i++) {
		zassert_equal(evt.target.id[i], 0, "id[%u] = %02x", i, evt.target.id[i]);
	}
}
