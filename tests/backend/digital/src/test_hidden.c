/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2.3, 9.3.4 (Figure 8, Reqs 9.3.4.1 to
 *          9.3.4.24) and 9.4.4 (Reqs 9.4.4.1 to 9.4.4.11); NFC Forum Digital Protocol 2.3
 *          (2021-08-03) sections 6.6 to 6.10, Tables 10, 12 to 18, 20 and 21
 */

/*
 * Finding every tag in the field when one hides another (digital_backend.h,
 * the sleep list and the poll; activity_nfca.h, nfcs_act_nfca_resolve();
 * stack.h, NFCS_RELEASE_SLEEP). The emulated chip shows a stronger tag's
 * answer over a weaker one's as the mix script of st25r3916_emul_mix_set()
 * says: hidden with no collision (capture), the first collision reported
 * late, in the BCC, in a parity bit, or a pattern over successive polls, as
 * seen on the bench (st25r3916_emul.c, Assumptions, "Capture").
 *
 * "The earlier flow" below is the resolution as it was before the poll went
 * on after every device: one more round only while a collision was pending.
 *
 * Activity 2.3 Req 9.3.4.20 (Symbol 19) lets the poller go on to Symbol 20
 * when it "wants to check for further devices"; activity_nfca.h step 3 makes
 * that the rule below the device limit (CHOSEN). Symbol 22 (Req 9.3.4.23)
 * ends the resolution when nothing answers the SENS_REQ sent once every
 * device found is asleep, the only end the header calls complete (with
 * Symbol 1).
 */

#include <string.h>

#include "common.h"
#include "isodep_fixture.h"

ZTEST_SUITE(digital_hidden, NULL, NULL, test_before, test_after, NULL);

#define SENS TEST_CMD_SENS_REQ
#define ALL  TEST_CMD_ALL_REQ
#define SDD  TEST_CMD_SDD_REQ
#define SEL  TEST_CMD_SEL_REQ
#define SLP  TEST_CMD_SLP_REQ

/* SEL_CMD of cascade levels 1 and 2. Digital 2.3 Table 13. */
#define DOC_SEL_CMD_CL1 0x93
#define DOC_SEL_CMD_CL2 0x95
/* SEL_PAR of an SDD_REQ with no data bit, and of a SEL_REQ. Digital 2.3 Tables 14, 15, 18. */
#define DOC_SEL_PAR_SDD 0x20
#define DOC_SEL_PAR_SEL 0x70
/* Cascade tag. Digital 2.3 Req 6.7.2.9. */
#define DOC_CT          0x88
/*
 * The longest SDD_REQ: 32 data bits after SEL_CMD and SEL_PAR, SEL_PAR 60h
 * (Digital 2.3 section 6.7.1, page 34; Req 6.7.1.5: byte count 6, bit count 0).
 */
#define DOC_SEL_PAR_MAX 0x60

/*
 * The two tags of the bench run of 2026-11-17 (st25r3916_emul.c,
 * Assumptions, "Capture"): A the stronger one. CL1 of A is 00 00 00 00, 00C
 * 1e; of B 00 00 00 00, 00C cb (BCC: exclusive-or of the four CLn bytes,
 * Digital 2.3 Req 6.7.2.11). They first differ at CL1 bit 9 (frame byte 3,
 * bit 1 of SDD_REQ 93 20), where A sends 0 and B 1.
 */
static const uint8_t id_a[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t id_b[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t cl1_a[5] = {DOC_CT, 0x00, 0x00, 0x00, 0x00};
static const uint8_t cl2_a[5] = {0x00, 0x00, 0x00, 0x00, 0x00};

/*
 * Frame bits as the chip's Collision display counts them, from the first bit
 * of SDD_REQ 93 20 (two bytes sent): bit 0 of the BCC is frame bit 48 (byte
 * 6, bit 0, seen on the bench); frame byte 5 bit 1 is CL1 bit 25, where A
 * sends 0 (B8h) and B 1 (42h).
 */
#define FRAME_BIT_BCC0 48
#define FRAME_BIT_5_1  41
/* The parity bit after frame byte 4 (CL1 byte 2: A 2Ah parity 0, B 03h parity 1). */
#define FRAME_PAR_4    40

/* Many polls where the tick is short; fewer at 100 Hz, where each frame takes ticks. */
#define POLLS_LONG  (CONFIG_SYS_CLOCK_TICKS_PER_SEC >= 1000 ? 50 : 8)
#define POLLS_SHORT (CONFIG_SYS_CLOCK_TICKS_PER_SEC >= 1000 ? 10 : 4)

/* A sixth card, for the bound with six cards (TEST_CARDS holds five). */
static struct nfca_card card6;
static struct nfca_card_config cfg6;

/* What the polls of run_polls() reported. */
struct tally {
	/* Field-on periods so far. */
	uint32_t polls;
	/* ACTIVATED events per card index; index TEST_CARDS for card6. */
	uint32_t reports[TEST_CARDS + 1];
	/* Poll number (from 1) of each card's last report. */
	uint32_t last_poll[TEST_CARDS + 1];
	/* ACTIVATED events that named no card in the field. */
	uint32_t unknown;
	/* DISCOVERED events, and their counts summed. */
	uint32_t discovered;
	uint32_t discovered_devices;
	/* Card index of each report, in order. */
	uint8_t order[16];
	size_t order_n;
};

/* Called on the air log of one wait_event() call, before any release. */
typedef void (*poll_check_fn)(void *ctx);

static struct nfca_card *card_at(size_t i)
{
	return i < TEST_CARDS ? &test_cards[i] : &card6;
}

static int card_of(const struct nfcs_backend_event *evt, size_t cards)
{
	for (size_t i = 0; i < cards; i++) {
		uint8_t id[NFCA_CARD_NFCID1_MAX];
		uint8_t len = nfca_card_nfcid1(card_at(i), id);

		if (card_at(i)->cfg != NULL && evt->target.id_len == len &&
		    memcmp(evt->target.id, id, len) == 0) {
			return (int)i;
		}
	}

	return -1;
}

/*
 * Runs the backend until @p polls more field-on periods have gone by, as an
 * application does: DISCOVERED is answered with select(0), the first device
 * resolved (stack.h, nfcs_process()); every ACTIVATED target is counted and
 * released with SLEEP. The air log is emptied before each wait_event().
 */
static void run_polls(struct tally *t, uint32_t polls, size_t cards, poll_check_fn check, void *ctx)
{
	uint32_t target = t->polls + polls;
	int64_t end = k_uptime_get() + (int64_t)polls * (TEST_PERIOD_MS + 4000);

	while (t->polls < target) {
		struct nfcs_backend_event evt = {0};
		uint32_t ons;
		int ret;

		zassert_true(k_uptime_get() < end, "%u of %u polls in time", t->polls, target);
		st25r3916_emul_air_clear(test_emul);
		ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS));
		if (ret == 0 && evt.type == NFCS_BE_EVT_DISCOVERED) {
			t->discovered++;
			t->discovered_devices += evt.count;
			zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
			ret = BE_API->wait_event(&test_be, &evt, TEST_EVENT_TIMEOUT);
			zassert_ok(ret, "activation of index 0: %d", ret);
		}
		ons = test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON);
		if (check != NULL) {
			check(ctx);
		}
		t->polls += ons;
		if (ret == -EAGAIN) {
			continue;
		}
		zassert_ok(ret, "wait_event() returned %d", ret);
		zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED, "event %d", evt.type);
		{
			int i = card_of(&evt, cards);

			if (i < 0) {
				t->unknown++;
			} else {
				t->reports[i]++;
				t->last_poll[i] = t->polls;
				if (t->order_n < ARRAY_SIZE(t->order)) {
					t->order[t->order_n++] = (uint8_t)i;
				}
			}
		}
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	}
}

/* Whether the sleep list holds @p id. digital_backend.h, the sleep list. */
static bool remembered(const uint8_t *id, uint8_t len)
{
	const struct nfcs_digital_data *d = test_data();

	for (uint8_t i = 0; i < d->slept_count; i++) {
		if (d->slept[i].nfcid1_len == len && memcmp(d->slept[i].nfcid1, id, len) == 0) {
			return true;
		}
	}

	return false;
}

/* Card A (index 0, stronger) and B (index 1), both Type 2, double size. */
static void two_tags(void)
{
	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, id_b, 7, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfca_card_emul_strength(test_emul, &test_cards[0], 2));
	zassert_ok(nfca_card_emul_strength(test_emul, &test_cards[1], 1));
}

/* Every contested answer shown the same way. */
static void mix_always(uint8_t kind, uint16_t at, uint16_t flip)
{
	const struct st25r3916_emul_mix step = {.kind = kind, .at = at, .flip = flip};

	zassert_ok(st25r3916_emul_mix_set(test_emul, &step, 1, true));
}

/* Air log index of frame @p n (from 0) from event @p from on; asserts it exists. */
static uint32_t frame_at(uint32_t from, uint32_t n)
{
	for (uint32_t i = from; i < test_air_count(); i++) {
		if (test_air(i).kind == ST25R3916_EMUL_AIR_FRAME && n-- == 0) {
			return i;
		}
	}
	zassert_unreachable("no such frame");

	return 0;
}

/* Asserts that air log event @p i is a frame with these bytes (CRC_A not included). */
static void expect_bytes(uint32_t i, const uint8_t *bytes, size_t len)
{
	struct st25r3916_emul_air_event ev = test_air(i);

	zassert_equal(ev.kind, ST25R3916_EMUL_AIR_FRAME, "event %u not a frame", i);
	zassert_equal(ev.len, len, "event %u: %u bytes, expected %zu", i, ev.len, len);
	zassert_mem_equal(ev.bytes, bytes, len, "event %u: other bytes", i);
}

/* No SDD_REQ in the air log carries more than 32 data bits (SEL_PAR above 60h). */
static void expect_no_long_sdd_req(void)
{
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && test_cmd_of(&ev) == SDD) {
			zassert_true(ev.bytes[1] <= DOC_SEL_PAR_MAX,
				     "event %u: SDD_REQ with SEL_PAR %02x, more than 32 data bits",
				     i, ev.bytes[1]);
		}
	}
}

static void air_check_no_long_sdd(void *ctx)
{
	ARG_UNUSED(ctx);
	expect_no_long_sdd_req();
}

/*
 * Scenario 1. Two Type 2 tags lying still, B always hidden under A (capture
 * in every exchange): A is resolved first and B in the round after A's
 * SLP_REQ, where B answers SENS_REQ alone (Activity 2.3 Reqs 9.3.4.20 to
 * 9.3.4.23; activity_nfca.h step 3). Each is reported exactly once over many
 * polls: A first (the first resolved, stack.h nfcs_process()), B in the poll
 * after A's release; afterwards the sleep list holds both (stack.h,
 * NFCS_RELEASE_SLEEP: "also when other targets lie beside it").
 */
DTEST(digital_hidden, test_hidden_always_each_once)
{
	struct tally t = {0};

	two_tags();
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	test_start();
	run_polls(&t, POLLS_LONG, 2, air_check_no_long_sdd, NULL);
	zassert_true(st25r3916_emul_mix_contested(test_emul) > 0, "no answer was contested");
	zassert_equal(t.unknown, 0);
	zassert_equal(t.reports[0], 1, "A reported %u times", t.reports[0]);
	zassert_equal(t.reports[1], 1, "B reported %u times", t.reports[1]);
	zassert_equal(t.order[0], 0, "B reported before A");
	zassert_equal(t.last_poll[1], t.last_poll[0] + 1, "B in poll %u, A in poll %u",
		      t.last_poll[1], t.last_poll[0]);
	zassert_equal(test_data()->slept_count, 2);
	zassert_true(remembered(id_a, 7) && remembered(id_b, 7));
}

/*
 * Scenario 2. A test's choice, not the bench's pattern: B hidden in 17 of 20
 * exchanges, the first differing bit reported as a collision in the other 3
 * (the bench saw the first differing bit reported only with a lowered
 * collision level, st25r3916_emul.c, Assumptions, "Capture"). Whichever way
 * a poll sees them, it resolves both,
 * so each is reported exactly once over at least 60 polls and neither is
 * forgotten (stack.h, NFCS_RELEASE_SLEEP).
 */
DTEST(digital_hidden, test_hidden_17_of_20_each_once)
{
	struct st25r3916_emul_mix steps[20];
	struct tally t = {0};
	uint32_t polls = CONFIG_SYS_CLOCK_TICKS_PER_SEC >= 1000 ? 60 : 10;

	for (size_t i = 0; i < ARRAY_SIZE(steps); i++) {
		steps[i] = (struct st25r3916_emul_mix){.kind = ST25R3916_EMUL_MIX_CAPTURE};
	}
	steps[4].kind = ST25R3916_EMUL_MIX_COLLIDE;
	steps[11].kind = ST25R3916_EMUL_MIX_COLLIDE;
	steps[17].kind = ST25R3916_EMUL_MIX_COLLIDE;
	two_tags();
	zassert_ok(st25r3916_emul_mix_set(test_emul, steps, ARRAY_SIZE(steps), true));
	test_start();
	run_polls(&t, polls, 2, NULL, NULL);
	zassert_true(st25r3916_emul_mix_contested(test_emul) >= polls - 2,
		     "%u contested answers in %u polls", st25r3916_emul_mix_contested(test_emul),
		     polls);
	zassert_equal(t.unknown, 0);
	zassert_equal(t.reports[0], 1, "A reported %u times", t.reports[0]);
	zassert_equal(t.reports[1], 1, "B reported %u times", t.reports[1]);
	zassert_equal(test_data()->slept_count, 2);
}

/*
 * Scenario 3 and the frames of one poll of a remembered tag lying alone:
 * SENS_REQ and SLP_REQ (Technology Detection, Activity 2.3 Reqs 9.2.3.17 to
 * 9.2.3.20), ALL_REQ (Req 9.3.4.1), SDD_REQ 20h and SEL_REQ per cascade
 * level, SLP_REQ (Symbol 20) and a SENS_REQ nobody answers (Symbols 21, 22):
 * the poll is complete and the tag, which answered, is not forgotten. It is
 * reported once. Field off and the chip in its lowest state between polls
 * (digital_backend.h, Power).
 */
static void check_alone_poll(void *ctx)
{
	static const enum test_cmd seq[] = {SENS, SLP, ALL, SDD, SEL, SDD, SEL, SLP, SENS};
	uint32_t *checked = ctx;
	uint32_t last;

	if (test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON) != 1 ||
	    st25r3916_emul_field_is_on(test_emul)) {
		return;
	}
	test_expect_frames(0, seq, ARRAY_SIZE(seq));
	last = frame_at(0, ARRAY_SIZE(seq) - 1);
	zassert_equal(test_air(last).outcome, ST25R3916_EMUL_AIR_NRE, "the last SENS_REQ answered");
	zassert_equal(test_air(test_air_count() - 1).kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	test_expect_idle_power();
	(*checked)++;
}

DTEST(digital_hidden, test_alone_each_poll_complete)
{
	struct tally t = {0};
	uint32_t checked = 0;

	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	run_polls(&t, POLLS_SHORT, 1, check_alone_poll, &checked);
	zassert_equal(t.reports[0], 1, "reported %u times", t.reports[0]);
	zassert_true(checked >= POLLS_SHORT - 2, "%u polls checked", checked);
	zassert_true(remembered(id_a, 7), "forgotten while it answered");
}

/* Reports A and B once each with every collision shown (the default), so both are remembered. */
static void both_remembered(struct tally *t)
{
	two_tags();
	test_start();
	run_polls(t, 3, 2, NULL, NULL);
	zassert_equal(t->reports[0], 1);
	zassert_equal(t->reports[1], 1);
	zassert_equal(test_data()->slept_count, 2);
}

/*
 * Scenario 4. The first collision is reported only at a later differing bit,
 * frame byte 5 bit 1 (CL1 bit 25), where A sends 0 and B differs earlier:
 * the SDD_REQ with bit 25 set to 1 (Activity 2.3 Req 9.3.4.12, 1 chosen in
 * activity_nfca.h step 1) matches neither (Digital 2.3 section 6.7.2), a
 * Timeout Error that ends the resolution (activity_nfca.h, Errors): no event,
 * not complete, nothing forgotten, no SEL_REQ. Passes against the earlier
 * flow too: it also set the collided bit to 1 and got no answer; it pins
 * that the poll ends there with nothing forgotten.
 */
static void check_late_poll(void *ctx)
{
	uint32_t *timeouts = ctx;

	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		zassert_not_equal(test_cmd_of(&ev), SEL, "event %u: a SEL_REQ", i);
		if (test_cmd_of(&ev) == SDD && ev.bytes[1] != DOC_SEL_PAR_SDD) {
			/* 16 + 26 bits: SEL_PAR 52h, the bits of A, bit 25 set (Table 14, 15). */
			zassert_equal(ev.bytes[1], 0x52, "SEL_PAR %02x", ev.bytes[1]);
			zassert_mem_equal(&ev.bytes[2], cl1_a, 3);
			zassert_equal(ev.bytes[5] & 0x03, (cl1_a[3] & 0x01) | 0x02);
			zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE, "answered");
			(*timeouts)++;
		}
	}
}

DTEST(digital_hidden, test_late_collision_nobody_answers)
{
	struct tally t = {0};
	uint32_t timeouts = 0;

	both_remembered(&t);
	mix_always(ST25R3916_EMUL_MIX_LATE, FRAME_BIT_5_1, 0);
	run_polls(&t, POLLS_SHORT, 2, check_late_poll, &timeouts);
	zassert_true(timeouts >= POLLS_SHORT - 1, "%u unanswered SDD_REQ", timeouts);
	zassert_equal(t.reports[0] + t.reports[1], 2, "reported again");
	zassert_equal(test_data()->slept_count, 2, "forgotten after an incomplete poll");
}

/*
 * Scenario 5. The first collision is reported in the BCC, with A's four CLn
 * bytes received (as on the bench): no SDD_REQ with 33 data bits (Digital
 * 2.3 section 6.7.1, Req 6.7.1.5) and no other SDD_REQ for that level; the
 * SEL_REQ carries A's four bytes and their BCC (activity_nfca.h step 1,
 * CHOSEN). A answers it, is stored, and the round goes on and finds B: both
 * reported, A first.
 */
DTEST(digital_hidden, test_bcc_collision_sel_req)
{
	struct tally t = {0};
	uint8_t sel[7] = {DOC_SEL_CMD_CL1, DOC_SEL_PAR_SEL};

	memcpy(&sel[2], cl1_a, 5);
	two_tags();
	mix_always(ST25R3916_EMUL_MIX_LATE, FRAME_BIT_BCC0, 0);
	test_start();
	st25r3916_emul_air_clear(test_emul);
	{
		struct nfcs_backend_event evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		uint32_t sdd = frame_at(0, 3);

		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
		zassert_equal(evt.count, 2);
		zassert_true(st25r3916_emul_mix_contested(test_emul) >= 1);
		/* SENS_REQ, SLP_REQ, ALL_REQ, SDD_REQ 93 20, then the SEL_REQ at once. */
		expect_bytes(sdd, (const uint8_t[]){DOC_SEL_CMD_CL1, DOC_SEL_PAR_SDD}, 2);
		expect_bytes(frame_at(0, 4), sel, sizeof(sel));
		zassert_equal(test_air(frame_at(0, 4)).outcome, ST25R3916_EMUL_AIR_RX);
		expect_no_long_sdd_req();
		zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, id_a, 7);
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
		t.reports[0]++;
		t.order[t.order_n++] = 0;
	}
	run_polls(&t, POLLS_SHORT, 2, air_check_no_long_sdd, NULL);
	zassert_equal(t.reports[0], 1, "A reported %u times", t.reports[0]);
	zassert_equal(t.reports[1], 1, "B reported %u times", t.reports[1]);
}

/*
 * Scenario 5, the SEL_RES is not good: a collision reported in the BCC, and
 * A's SEL_RES of cascade level 1 damaged once (a wrong CRC_A): a Transmission
 * Error on SEL_REQ ends the resolution (activity_nfca.h, Errors) with no
 * device. That poll reports nothing and forgets nothing; the next one finds
 * both.
 */
DTEST(digital_hidden, test_bcc_collision_sel_res_damaged)
{
	struct nfcs_backend_event evt;
	uint8_t sel[7] = {DOC_SEL_CMD_CL1, DOC_SEL_PAR_SEL};
	uint32_t sels = 0;

	memcpy(&sel[2], cl1_a, 5);
	test_card_add(2, (const uint8_t[]){0x31, 0x32, 0x33, 0x34}, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, test_cfgs[2].nfcid1, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_card_present(2, false);

	two_tags();
	mix_always(ST25R3916_EMUL_MIX_LATE, FRAME_BIT_BCC0, 0);
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC,
						     .on = NFCA_CARD_ON_SEL_RES,
						     .level = 1});
	st25r3916_emul_air_clear(test_emul);
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1);
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && test_cmd_of(&ev) == SEL) {
			expect_bytes(i, sel, sizeof(sel));
			sels++;
		}
	}
	zassert_equal(sels, 1, "%u SEL_REQ", sels);
	expect_no_long_sdd_req();
	zassert_true(remembered(test_cfgs[2].nfcid1, 4), "forgotten after an air error");
	test_expect_idle_power();

	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
	zassert_equal(evt.count, 2);
}

/*
 * Scenario 5, four bytes that match no card: a collision reported in the
 * BCC and the four CLn bytes received damaged (bit 4 of the CT, 88h read as
 * 98h). The SEL_REQ with them is answered by nobody (Digital 2.3 section
 * 6.8: a Listener answers only its own CLn), a Timeout Error: the poll ends
 * with nothing, not complete, and both remembered tags stay remembered.
 */
DTEST(digital_hidden, test_bcc_collision_bytes_match_nobody)
{
	struct tally t = {0};
	uint32_t unanswered = 0;

	both_remembered(&t);
	mix_always(ST25R3916_EMUL_MIX_LATE, FRAME_BIT_BCC0, 16 + 4);
	st25r3916_emul_air_clear(test_emul);
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && test_cmd_of(&ev) == SEL) {
			const uint8_t want[] = {
				DOC_SEL_CMD_CL1,          DOC_SEL_PAR_SEL, 0x00, 0x00, 0x00, 0x00,
				0x98 ^ 0x04 ^ 0x2a ^ 0xb8};

			expect_bytes(i, want, sizeof(want));
			zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE, "answered");
			unanswered++;
		}
	}
	zassert_equal(unanswered, 1, "%u SEL_REQ", unanswered);
	expect_no_long_sdd_req();
	zassert_equal(test_data()->slept_count, 2, "forgotten after an incomplete poll");
}

/*
 * A collision reported in a parity bit (seen once on the bench) stays an air
 * error (activity_nfca.h, Errors; st25r3916.h, -EBADMSG for c_pb): the poll
 * ends with nothing and forgets nothing. Passes against the earlier flow
 * too: it pins that the change leaves this case alone.
 */
DTEST(digital_hidden, test_parity_collision_forgets_nothing)
{
	struct tally t = {0};

	both_remembered(&t);
	mix_always(ST25R3916_EMUL_MIX_LATE_PARITY, FRAME_PAR_4, 0);
	st25r3916_emul_air_clear(test_emul);
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_equal(test_air_frames(0, SEL), 0, "a SEL_REQ after a parity-bit collision");
	zassert_equal(test_data()->slept_count, 2);
}

/*
 * Scenario 6. B, hidden under A, is removed for some polls: a complete poll
 * without it forgets it (the sleep list holds A alone) and it is reported
 * exactly once more when it returns, while A stays unreported (stack.h,
 * NFCS_RELEASE_SLEEP).
 */
DTEST(digital_hidden, test_hidden_removed_and_back)
{
	struct tally t = {0};

	two_tags();
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	test_start();
	run_polls(&t, 4, 2, NULL, NULL);
	zassert_equal(t.reports[1], 1, "B reported %u times before it left", t.reports[1]);
	test_card_present(1, false);
	run_polls(&t, 3, 2, NULL, NULL);
	zassert_equal(test_data()->slept_count, 1, "B not forgotten");
	zassert_true(remembered(id_a, 7));
	test_card_present(1, true);
	run_polls(&t, POLLS_SHORT, 2, NULL, NULL);
	zassert_equal(t.reports[0], 1, "A reported %u times", t.reports[0]);
	zassert_equal(t.reports[1], 2, "B reported %u times", t.reports[1]);
}

/*
 * Scenario 7. B, hidden under A, misses exactly one poll (one field-on
 * period, nfca_card_miss_fields()) while it stays on the antenna: that poll
 * is complete without B, so B counts as absent and is forgotten, and it is
 * reported once more in the next poll. This is the stated behaviour (stack.h,
 * NFCS_RELEASE_SLEEP: "a target that ... answers nothing for the whole of
 * such a poll ... counts as absent"; digital_backend.h, the sleep list), not
 * a defect.
 */
DTEST(digital_hidden, test_misses_one_poll)
{
	struct tally t = {0};
	uint32_t missed_at;

	two_tags();
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	test_start();
	run_polls(&t, 4, 2, NULL, NULL);
	zassert_equal(t.reports[1], 1);
	nfca_card_emul_miss_fields(test_emul, &test_cards[1], 0, 1);
	missed_at = t.polls + 1;
	run_polls(&t, POLLS_SHORT, 2, NULL, NULL);
	zassert_equal(nfca_card_stats(&test_cards[1])->missed, 1);
	zassert_equal(t.reports[0], 1, "A reported %u times", t.reports[0]);
	zassert_equal(t.reports[1], 2, "B reported %u times", t.reports[1]);
	zassert_equal(t.last_poll[1], missed_at + 1, "B again in poll %u, missed poll %u",
		      t.last_poll[1], missed_at);
}

/*
 * Four single-size tags, first bytes 10h, 20h, 40h, 80h: they first differ in
 * b5 to b8 of that byte, and at each collision the bit is set to 1
 * (activity_nfca.h step 1), so they are resolved in that order.
 */
static void four_tags(void)
{
	for (uint8_t i = 0; i < 4; i++) {
		test_card_add(i, (const uint8_t[]){0x10 << i, 0x21, 0x32, 0x43}, 4,
			      NFCA_CARD_SEL_RES_T2T);
	}
}

/*
 * The frames after the fourth SEL_REQ of a poll that ends at the limit: no
 * SENS_REQ (Symbol 19 concludes, Req 9.3.4.20), so the poll is not complete.
 */
static void check_at_limit(void *ctx)
{
	uint32_t *at_limit = ctx;
	uint32_t sel = 0;
	bool after = false;

	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		if (after) {
			zassert_not_equal(test_cmd_of(&ev), SENS, "a SENS_REQ after the limit");
		}
		if (test_cmd_of(&ev) == SEL && ++sel == 4) {
			after = true;
		}
	}
	if (after && !st25r3916_emul_field_is_on(test_emul)) {
		(*at_limit)++;
	}
}

/*
 * Scenario 8. Four tags lying still: each reported exactly once; afterwards
 * every poll ends at the limit, which is not complete (activity_nfca.h step
 * 3, @p complete), and reports nothing. One removed: the next poll ends at
 * Symbol 22, complete, and forgets it; put back, it is reported once more.
 */
DTEST(digital_hidden, test_four_tags_limit)
{
	struct tally t = {0};
	uint32_t at_limit = 0;

	four_tags();
	test_start();
	run_polls(&t, 6, 4, NULL, NULL);
	for (size_t i = 0; i < 4; i++) {
		zassert_equal(t.reports[i], 1, "tag %u reported %u times", i, t.reports[i]);
	}
	zassert_equal(test_data()->slept_count, 4);
	run_polls(&t, 3, 4, check_at_limit, &at_limit);
	zassert_equal(at_limit, 3, "%u polls ended at the limit", at_limit);
	zassert_equal(test_data()->slept_count, 4);

	test_card_present(3, false);
	st25r3916_emul_air_clear(test_emul);
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	{
		struct st25r3916_emul_air_event last =
			test_air(frame_at(0, test_air_events(0, ST25R3916_EMUL_AIR_FRAME) - 1));

		zassert_equal(test_cmd_of(&last), SENS, "the poll did not end with SENS_REQ");
		zassert_equal(last.outcome, ST25R3916_EMUL_AIR_NRE);
	}
	zassert_equal(test_data()->slept_count, 3, "the removed tag not forgotten");
	test_card_present(3, true);
	run_polls(&t, 3, 4, NULL, NULL);
	zassert_equal(t.reports[3], 2, "tag 3 reported %u times", t.reports[3]);
	for (size_t i = 0; i < 3; i++) {
		zassert_equal(t.reports[i], 1, "tag %u reported %u times", i, t.reports[i]);
	}
}

/*
 * Scenario 8, a poll that ends at the limit is not complete (activity_nfca.h,
 * @p complete; digital_backend.h, the sleep list): three released tags and a
 * fourth, U (first byte 00h, resolved last: at each collision the bit is set
 * to 1, activity_nfca.h step 1), are remembered; a new tag N that resolution
 * reaches before U comes. The next poll ends at the limit with N, U not
 * reached: U stays remembered. Passes against the earlier flow too (there a
 * collision was still pending at the limit); it catches a poll at the limit
 * taken as complete.
 */
DTEST(digital_hidden, test_limit_not_complete)
{
	static const uint8_t u[] = {0x00, 0x21, 0x32, 0x43};
	struct nfcs_backend_event evt;
	struct tally t = {0};

	for (uint8_t i = 0; i < 3; i++) {
		test_card_add(i, (const uint8_t[]){0x10 << i, 0x21, 0x32, 0x43}, 4,
			      NFCA_CARD_SEL_RES_T2T);
	}
	test_card_add(3, u, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	run_polls(&t, 6, 4, NULL, NULL);
	zassert_equal(test_data()->slept_count, 4);
	test_card_add(4, (const uint8_t[]){0x80, 0x21, 0x32, 0x43}, 4, NFCA_CARD_SEL_RES_T2T);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, test_cfgs[4].nfcid1, 4);
	zassert_true(remembered(u, 4), "forgotten by a poll that ended at the limit");
	zassert_equal(nfca_card_stats(&test_cards[4])->activated, 1);
}

/*
 * Scenario 8, the KNOWN LIMIT (digital_backend.h): with four released tags
 * on the antenna, a fifth that resolution reaches last (first byte 00h) is
 * not reported, and nothing is forgotten. Passes against the earlier flow
 * too: it pins a limit the change keeps.
 */
DTEST(digital_hidden, test_fifth_tag_known_limit)
{
	struct tally t = {0};

	four_tags();
	test_start();
	run_polls(&t, 6, 4, NULL, NULL);
	zassert_equal(test_data()->slept_count, 4);
	test_card_add(4, (const uint8_t[]){0x00, 0x21, 0x32, 0x43}, 4, NFCA_CARD_SEL_RES_T2T);
	run_polls(&t, POLLS_SHORT, 5, NULL, NULL);
	zassert_equal(t.reports[4], 0, "the fifth tag reported");
	zassert_equal(nfca_card_stats(&test_cards[4])->activated, 0);
	zassert_equal(test_data()->slept_count, 4);
}

/* The per-poll bound of digital_backend.h, wait_event(), for k cards. */
struct bound_ctx {
	uint32_t k;
	uint32_t polls;
	uint32_t max_frames;
};

/* One emulated frame's software bound, B(7, NFCS_DIG_NFCA_NRT_FC(1)) of digital_nfca.h. */
static int64_t frame_bound_us(void)
{
	/* st25r3916.h, st25r3916_nfca_transceive(): Btx and Brx, each plus two ticks, rounded. */
	uint64_t btx_fc = (7 + 2) * 2048ULL;
	uint64_t nrt = ROUND_UP(NFCS_DIG_NFCA_NRT_FC(1) + 512U, 64U);
	uint64_t brx_fc = nrt + 512 * 2048ULL;
	int64_t us = (int64_t)((btx_fc + brx_fc) * 1000000ULL / 13560000ULL) + 2 * 10000;

	return us + 6 * test_tick_us() + 2 * test_tick_us();
}

static void check_bound(void *ctx)
{
	struct bound_ctx *b = ctx;
	uint32_t d = MIN(b->k, NFCS_ACT_NFCA_DEVICES_LIMIT);
	uint32_t nf = 3 * d * (b->k + 1) + 2 * d + (b->k >= NFCS_ACT_NFCA_DEVICES_LIMIT ? 6 : 7);
	uint32_t i = 0;

	while (i < test_air_count()) {
		struct st25r3916_emul_air_event on = test_air(i);
		uint32_t frames = 0;
		uint32_t slp = 0;
		int64_t last_end = on.start_us;
		int64_t bound;

		if (on.kind != ST25R3916_EMUL_AIR_FIELD_ON) {
			i++;
			continue;
		}
		for (i++; i < test_air_count(); i++) {
			struct st25r3916_emul_air_event ev = test_air(i);

			if (ev.kind == ST25R3916_EMUL_AIR_FIELD_ON) {
				break;
			}
			if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
				continue;
			}
			frames++;
			slp += test_cmd_of(&ev) == SLP ? 1 : 0;
			last_end = MAX(last_end, ev.end_us);
		}
		zassert_true(frames <= nf, "k %u: %u frames in a poll, bound %u", b->k, frames, nf);
		zassert_true(frames <= 422, "k %u: %u frames", b->k, frames);
		zassert_true(slp <= d + 1, "k %u: %u SLP_REQ, bound %u", b->k, slp, d + 1);
		/*
		 * G + Nf x (500 us + B) + P, on the emulator's clock, with the frames
		 * counted; R, S and E (SPI transfers, no number in the header) get
		 * 20 ms, CHOSEN.
		 */
		bound = DOC_GT_A_US + 3 * test_tick_us() +
			frames * (DOC_FDT_POLL_US + frame_bound_us()) + slp * 600 + 20000;
		zassert_true(last_end - on.start_us <= bound, "k %u: poll of %lld us, bound %lld",
			     b->k, last_end - on.start_us, bound);
		b->max_frames = MAX(b->max_frames, frames);
		b->polls++;
	}
}

/*
 * Scenario 9. For k = 1 to 6 cards with every collision shown, the frames of
 * each poll stay within the bound of digital_backend.h, wait_event():
 * Nf <= 3 d (k + 1) + 2 d + 7, d = min(k, 4) (one fewer for k of 4 or
 * more), and <= 422; at most d + 1 SLP_REQ; and the poll ends within the
 * stated time on the emulator's clock. Each poll is checked before its
 * target is released. Passes against the earlier flow too: that flow
 * sends fewer frames than the bound allows.
 */
DTEST(digital_hidden, test_poll_bound)
{
	for (uint32_t k = 1; k <= 6; k++) {
		struct bound_ctx b = {.k = k};
		struct tally t = {0};

		st25r3916_emul_listeners_clear(test_emul);
		for (uint32_t i = 0; i < MIN(k, TEST_CARDS); i++) {
			test_card_add(i, (const uint8_t[]){0x11 * (i + 1), 0x5A, 0xA5, 0x3C}, 4,
				      NFCA_CARD_SEL_RES_T2T);
		}
		if (k == 6) {
			memset(&cfg6, 0, sizeof(cfg6));
			memcpy(cfg6.nfcid1, (const uint8_t[]){0x77, 0x5A, 0xA5, 0x3C}, 4);
			cfg6.nfcid1_len = 4;
			cfg6.sens_res[0] = TEST_SENS_RES_4;
			cfg6.sel_res = NFCA_CARD_SEL_RES_T2T;
			nfca_card_init(&card6, &cfg6);
			zassert_ok(nfca_card_emul_attach(test_emul, &card6));
		}
		test_start();
		run_polls(&t, MIN(k, 4) + 2, k, check_bound, &b);
		zassert_true(b.polls >= MIN(k, 4) + 2, "k %u: %u polls checked", k, b.polls);
		test_stop();
		test_settle();
	}
}

/*
 * Scenario 10, frame by frame. One new double-size Type 2 tag: SENS_REQ and
 * SLP_REQ of detection (Activity 2.3 Reqs 9.2.3.17 to 9.2.3.20); ALL_REQ
 * (Req 9.3.4.1); SDD_REQ 93 20 and SEL_REQ 93 70 CL1 BCC, SDD_REQ 95 20 and
 * SEL_REQ 95 70 CL2 BCC (Reqs 9.3.4.6 to 9.3.4.17; Digital 2.3 Tables 12,
 * 13, 18); SLP_REQ 50 00 (Symbol 20, Digital 2.3 Table 21), unanswered; a
 * SENS_REQ nobody answers (Symbols 21, 22); then Device Activation from
 * SLEEP_A (Activity 2.3 Reqs 9.4.4.1, 9.4.4.4, 9.4.4.6, 9.4.4.9): ALL_REQ,
 * SEL_REQ CL1, SEL_REQ CL2, and nothing after. The tag ends in ACTIVE_A*
 * (Activity 2.3 Req 6.6.1.4).
 */
DTEST(digital_hidden, test_frames_one_new_tag)
{
	static const enum test_cmd seq[] = {SENS, SLP, ALL,  SDD, SEL, SDD,
					    SEL,  SLP, SENS, ALL, SEL, SEL};
	static const uint8_t outcomes[] = {
		ST25R3916_EMUL_AIR_RX, ST25R3916_EMUL_AIR_NRE, ST25R3916_EMUL_AIR_RX,
		ST25R3916_EMUL_AIR_RX, ST25R3916_EMUL_AIR_RX,  ST25R3916_EMUL_AIR_RX,
		ST25R3916_EMUL_AIR_RX, ST25R3916_EMUL_AIR_NRE, ST25R3916_EMUL_AIR_NRE,
		ST25R3916_EMUL_AIR_RX, ST25R3916_EMUL_AIR_RX,  ST25R3916_EMUL_AIR_RX,
	};
	uint8_t sel1[7] = {DOC_SEL_CMD_CL1, DOC_SEL_PAR_SEL};
	uint8_t sel2[7] = {DOC_SEL_CMD_CL2, DOC_SEL_PAR_SEL};
	struct nfcs_backend_event evt;

	memcpy(&sel1[2], cl1_a, 5);
	memcpy(&sel2[2], cl2_a, 5);
	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 7);
	zassert_equal(test_air(0).kind, ST25R3916_EMUL_AIR_FIELD_ON);
	test_expect_frames(0, seq, ARRAY_SIZE(seq));
	for (uint32_t n = 0; n < ARRAY_SIZE(seq); n++) {
		zassert_equal(test_air(frame_at(0, n)).outcome, outcomes[n], "frame %u: outcome %u",
			      n, test_air(frame_at(0, n)).outcome);
	}
	expect_bytes(frame_at(0, 3), (const uint8_t[]){DOC_SEL_CMD_CL1, DOC_SEL_PAR_SDD}, 2);
	expect_bytes(frame_at(0, 4), sel1, sizeof(sel1));
	expect_bytes(frame_at(0, 5), (const uint8_t[]){DOC_SEL_CMD_CL2, DOC_SEL_PAR_SDD}, 2);
	expect_bytes(frame_at(0, 6), sel2, sizeof(sel2));
	expect_bytes(frame_at(0, 7), (const uint8_t[]){0x50, 0x00}, 2);
	expect_bytes(frame_at(0, 10), sel1, sizeof(sel1));
	expect_bytes(frame_at(0, 11), sel2, sizeof(sel2));
	zassert_equal(test_check_slp_req_gaps(0), 2);
	test_check_timing(0);
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_ACTIVE);
	zassert_true(nfca_card_starred(&test_cards[0]), "not activated from SLEEP_A");
}

#if defined(CONFIG_NFC_STACK_DIGITAL_ISODEP)
/*
 * Scenario 10 for ISO-DEP: a new Type 4A card (single size) is resolved, put
 * to sleep, the round's SENS_REQ goes unanswered, and it is woken and
 * selected (ALL_REQ, SEL_REQ) before RATS (Digital 2.3 section 14.6; Activity
 * 2.3 Req 9.4.4.13): SENS, SLP, ALL, SDD, SEL, SLP, SENS, ALL, SEL, RATS.
 */
DTEST(digital_hidden, test_frames_one_new_isodep_card)
{
	static const uint8_t id4[] = {0x09, 0x12, 0x34, 0x56};
	static const enum test_cmd seq[] = {SENS, SLP, ALL, SDD, SEL, SLP, SENS, ALL, SEL};
	struct nfcs_backend_event evt;
	uint32_t rats;

	iso_card_add(0, id4, 4, DOC_SEL_RES_T4A);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	rats = frame_at(0, ARRAY_SIZE(seq));
	{
		struct st25r3916_emul_air_event ev = test_air(rats);

		zassert_equal(test_cmd_of(&ev), TEST_CMD_OTHER);
		/* RATS starts with E0h. Digital 2.3 Table 54. */
		zassert_equal(ev.bytes[0], 0xE0, "RATS not after the SEL_REQ");
	}
	{
		/* The frames before RATS, RATS left out. */
		uint32_t n = 0;

		for (uint32_t i = 0; i < rats; i++) {
			struct st25r3916_emul_air_event ev = test_air(i);

			if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
				continue;
			}
			zassert_true(n < ARRAY_SIZE(seq));
			zassert_equal(test_cmd_of(&ev), seq[n], "frame %u", n);
			n++;
		}
		zassert_equal(n, ARRAY_SIZE(seq), "%u frames before RATS", n);
	}
	zassert_equal(test_air(frame_at(0, 6)).outcome, ST25R3916_EMUL_AIR_NRE);
}
#endif

/*
 * Scenario 11. A device of another platform (NFC-DEP, Digital 2.3 Table 20)
 * hides a Type 2 tag: both are resolved, the NFC-DEP one is never reported
 * (digital_backend.h, poll step 5), the Type 2 one is reported exactly once.
 */
DTEST(digital_hidden, test_other_platform_hides_t2t)
{
	struct tally t = {0};

	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_NFC_DEP);
	test_card_add(1, id_b, 7, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfca_card_emul_strength(test_emul, &test_cards[0], 2));
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	test_start();
	run_polls(&t, POLLS_SHORT, 2, NULL, NULL);
	zassert_equal(t.reports[0], 0, "the NFC-DEP device reported");
	zassert_equal(t.reports[1], 1, "the Type 2 tag reported %u times", t.reports[1]);
	zassert_true(nfca_card_stats(&test_cards[0])->activated >= POLLS_SHORT - 1,
		     "the NFC-DEP device not resolved in every poll");
}

/*
 * Scenario 12. After the first device is put to sleep, the round's SENS_REQ
 * gets a Valid SENS_RES that does not indicate bit frame SDD (03h 00h, an RFU
 * code with two bits set, Digital 2.3 Table 10): Symbol 3 to Symbol 23
 * (Activity 2.3 Reqs 9.3.4.4, 9.3.4.24), not complete: a remembered tag that
 * has left is not forgotten. Here B, hidden under A, gives that SENS_RES.
 */
DTEST(digital_hidden, test_symbol_23_not_complete)
{
	static const uint8_t r4[] = {0x41, 0x42, 0x43, 0x44};
	struct nfcs_backend_event evt;
	struct tally t = {0};

	test_card_add(2, r4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, r4, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_card_present(2, false);

	two_tags();
	test_cfgs[1].sens_res[0] = 0x03;
	test_cfgs[1].sens_res[1] = 0x00;
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	run_polls(&t, POLLS_SHORT, 2, NULL, NULL);
	zassert_equal(t.reports[0], 1, "A reported %u times", t.reports[0]);
	zassert_equal(t.reports[1], 0, "B resolved after Symbol 23");
	zassert_true(remembered(r4, 4), "forgotten after a poll that ended at Symbol 23");
}

/*
 * Scenario 13. Cancel during the round's SENS_REQ (Symbol 21): the second
 * SENS_REQ of a field-on period, after the SLP_REQ of Symbol 20. -ECANCELED,
 * field and reference left for stop() (digital_backend.h, wait_event()).
 */
static uint32_t sens_in_field;

static void count_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	if (on) {
		sens_in_field = 0;
	}
}

static bool abort_on_round_sens(void *ctx, const struct st25r3916_emul_poll_frame *frame,
				struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(answer);
	if (frame->bits == 7 && (frame->data[0] & 0x7F) == 0x26 && ++sens_in_field == 2) {
		BE_API->abort(&test_be);
	}

	return false;
}

DTEST(digital_hidden, test_cancel_in_round_sens_req)
{
	const struct st25r3916_emul_listener l = {.field = count_field,
						  .frame = abort_on_round_sens};

	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
	test_start();
	test_wait(TEST_EVENT_TIMEOUT, -ECANCELED);
	zassert_equal(sens_in_field, 2, "%u SENS_REQ", sens_in_field);
	zassert_true(st25r3916_emul_field_is_on(test_emul), "the field was switched off");
	test_stop();
	test_expect_idle_power();
}

/*
 * Scenario 14. Two new tags, each collision shown: both resolved in one poll
 * (DISCOVERED with 2); index 0, the first resolved, is activated from
 * SLEEP_A with ALL_REQ and its SEL_REQ, no SDD_REQ (Activity 2.3 Reqs 9.4.4.4
 * to 9.4.4.7); the other is reported in the next poll after the release.
 */
DTEST(digital_hidden, test_discovered_two_new)
{
	static const uint8_t a4[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b4[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;
	uint32_t mark;

	test_card_add(0, a4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2);
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_SLEEP);
	zassert_equal(nfca_card_state(&test_cards[1]), NFCA_CARD_SLEEP);
	mark = test_air_count();
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a4, 4);
	test_expect_frames(mark, (const enum test_cmd[]){ALL, SEL}, 2);
	/* b, woken by that ALL_REQ, did not match the SEL_REQ: SLEEP_A (Activity 2.3 Req 6.3.1.5).
	 */
	zassert_equal(nfca_card_state(&test_cards[1]), NFCA_CARD_SLEEP, "b not back in SLEEP_A");
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	mark = test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, b4, 4);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), mark + 1,
		      "not in the next poll");
}

/*
 * Scenario 15. A tag with a random NFCID1 (Digital 2.3 Table 17) hidden
 * under a remembered one: it is reported at every poll (a new NFCID1 each
 * field-on, stack.h NFCS_RELEASE_SLEEP), the remembered one never.
 */
DTEST(digital_hidden, test_random_beside_remembered)
{
	struct nfcs_backend_event evt;
	struct tally t = {0};

	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 7);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_card_add_random(1, 4321);
	zassert_ok(nfca_card_emul_strength(test_emul, &test_cards[0], 2));
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	run_polls(&t, POLLS_SHORT, 2, NULL, NULL);
	zassert_equal(t.reports[0], 0, "the remembered tag reported");
	zassert_true(t.reports[1] >= POLLS_SHORT - 1, "random tag reported %u times in %u polls",
		     t.reports[1], t.polls);
}

/*
 * nfcs_dig_nfca_sdd_req() when the first collision is reported in the BCC
 * with four bytes received (the bench's case): 0, all 32 CLn bits known, the
 * CLn A's four bytes, the BCC not checked (Digital 2.3 Reqs 6.7.2.10,
 * 6.7.2.14; digital_nfca.h, nfcs_dig_nfca_sdd_collision()). One
 * SDD_REQ only.
 */
static atomic_t no_cancel = ATOMIC_INIT(0);

DTEST(digital_hidden, test_sdd_req_bcc_collision)
{
	uint8_t sens[2];
	uint8_t cln[4] = {0};
	uint8_t bits = 0;
	uint32_t n;

	two_tags();
	mix_always(ST25R3916_EMUL_MIX_LATE, FRAME_BIT_BCC0, 0);
	test_chip_up();
	zassert_ok(nfcs_dig_nfca_sens_req(test_rf, &no_cancel, true, sens));
	n = st25r3916_emul_rf_frame_count(test_emul);
	zassert_ok(nfcs_dig_nfca_sdd_req(test_rf, &no_cancel, 1, cln, &bits));
	zassert_equal(st25r3916_emul_rf_frame_count(test_emul), n + 1, "more than one SDD_REQ");
	zassert_equal(st25r3916_emul_mix_contested(test_emul), 1);
	zassert_equal(bits, 32, "%u CLn bits known", bits);
	zassert_mem_equal(cln, cl1_a, 4);
	test_chip_down();
}

/*
 * A device seen again in one Collision Resolution (activity_nfca.h step 2).
 * The poller takes every SLP_REQ as acknowledged (Digital 2.3 Req 6.9.2.1);
 * a card made to ignore SLP_REQ (nfca_card_ignore_slp_req()) stands for one
 * whose SLP_REQ was lost on air. It stays in ACTIVE_A, so the round's
 * SENS_REQ is OTHER for it: no answer, and back to IDLE (Activity 2.3
 * Req 6.6.1.5), from where the next SENS_REQ finds it again.
 */

/* The frames of one double-size device resolved with no collision shown, then Symbol 20 and 21. */
#define ROUND SDD, SEL, SDD, SEL, SLP, SENS

/* Asserts that the two SEL_REQ of the round starting at frame @p n carry A's CL1 and CL2. */
static void expect_round_of_a(uint32_t n)
{
	uint8_t sel1[7] = {DOC_SEL_CMD_CL1, DOC_SEL_PAR_SEL};
	uint8_t sel2[7] = {DOC_SEL_CMD_CL2, DOC_SEL_PAR_SEL};

	memcpy(&sel1[2], cl1_a, 5);
	memcpy(&sel2[2], cl2_a, 5);
	expect_bytes(frame_at(0, n + 1), sel1, sizeof(sel1));
	expect_bytes(frame_at(0, n + 3), sel2, sizeof(sel2));
}

/* Whether devs[0..count-1] hold @p id exactly once. */
static bool stored_once(const struct nfcs_act_nfca_device *devs, uint8_t count, const uint8_t *id)
{
	uint8_t n = 0;

	for (uint8_t i = 0; i < count; i++) {
		n += devs[i].nfcid1_len == 7 && memcmp(devs[i].nfcid1, id, 7) == 0 ? 1 : 0;
	}

	return n == 1;
}

/*
 * A, stronger, ignores the first SLP_REQ it gets in ACTIVE_A; B is hidden
 * under A in every exchange. nfcs_act_nfca_resolve(): ALL_REQ; A resolved
 * and stored, SLP_REQ (ignored), SENS_REQ (A to IDLE without an answer, B
 * answers); B resolved and stored, SLP_REQ, SENS_REQ (A answers from IDLE);
 * A resolved again: a repeat, not stored, sent SLP_REQ (which it now takes,
 * Req 6.6.1.1), and the SENS_REQ after it unanswered (Symbol 22). 19 frames,
 * 3 SLP_REQ; count 2, A and B once each, both asleep; not complete, a repeat
 * was seen. Then the same through the backend: detection's SENS_REQ and
 * SLP_REQ before it (21 frames, 4 SLP_REQ), and DISCOVERED with 2, each
 * NFCID1 once. Catches a repeat stored again (count 3), a repeat not put to
 * sleep, and the poll taken as complete.
 */
DTEST(digital_hidden, test_slp_req_ignored_once)
{
	static const enum test_cmd seq[] = {ALL, ROUND, ROUND, ROUND};
	static const enum test_cmd poll[] = {SENS, SLP, ALL, ROUND, ROUND, ROUND};
	struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	struct nfcs_backend_event evt;
	uint8_t count = 0;
	bool complete = true;

	two_tags();
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	nfca_card_emul_ignore_slp_req(test_emul, &test_cards[0], 1);
	test_chip_up();
	zassert_ok(nfcs_act_nfca_resolve(test_rf, &no_cancel, devs, &count, &complete));
	test_expect_frames(0, seq, ARRAY_SIZE(seq));
	expect_round_of_a(1);
	expect_round_of_a(13);
	zassert_equal(test_air(frame_at(0, 6)).outcome, ST25R3916_EMUL_AIR_RX, "B silent");
	zassert_equal(test_air(frame_at(0, 12)).outcome, ST25R3916_EMUL_AIR_RX, "A silent");
	zassert_equal(test_air(frame_at(0, 18)).outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_equal(test_air_frames(0, SLP), 3);
	zassert_equal(nfca_card_stats(&test_cards[0])->slp_ignored, 1);
	zassert_equal(count, 2, "%u devices", count);
	zassert_mem_equal(devs[0].nfcid1, id_a, 7);
	zassert_mem_equal(devs[1].nfcid1, id_b, 7);
	zassert_true(devs[0].asleep && devs[1].asleep);
	zassert_false(complete, "complete after a repeat");
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_SLEEP);
	zassert_equal(nfca_card_state(&test_cards[1]), NFCA_CARD_SLEEP);
	test_chip_down();
	k_sleep(K_USEC(DOC_FIELD_OFF_US));

	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	two_tags();
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	nfca_card_emul_ignore_slp_req(test_emul, &test_cards[0], 1);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
	zassert_equal(evt.count, 2, "DISCOVERED with %u", evt.count);
	test_expect_frames(0, poll, ARRAY_SIZE(poll));
	zassert_equal(test_air_frames(0, SLP), 4);
	zassert_true(stored_once(test_data()->devs, test_data()->count, id_a), "A not once");
	zassert_true(stored_once(test_data()->devs, test_data()->count, id_b), "B not once");
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_a, 7);
}

/*
 * A ignores every SLP_REQ, B hidden under it, and R, reported and released
 * with SLEEP, has left. The poll: A, B, A again (a repeat, sent SLP_REQ
 * again), and the SENS_REQ after it unanswered, since A, still in ACTIVE_A,
 * takes it as OTHER (Activity 2.3 Req 6.6.1.5). It ends at Symbol 22 but is
 * not complete (activity_nfca.h step 2), so R is not forgotten
 * (digital_backend.h, the sleep list); DISCOVERED with 2, A once. Catches a
 * poll with a repeat taken as complete (R forgotten) and a repeat stored.
 */
DTEST(digital_hidden, test_slp_req_ignored_always_not_complete)
{
	static const uint8_t r4[] = {0x41, 0x42, 0x43, 0x44};
	struct nfcs_backend_event evt;

	test_card_add(2, r4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, r4, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	test_card_present(2, false);

	two_tags();
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	nfca_card_emul_ignore_slp_req(test_emul, &test_cards[0], NFCA_CARD_SLP_IGNORE_ALL);
	st25r3916_emul_air_clear(test_emul);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
	zassert_equal(evt.count, 2, "DISCOVERED with %u", evt.count);
	test_expect_frames(0, (const enum test_cmd[]){SENS, SLP, ALL, ROUND, ROUND, ROUND}, 21);
	zassert_equal(test_air(frame_at(0, 20)).outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_equal(nfca_card_stats(&test_cards[0])->slp_ignored, 2);
	zassert_true(stored_once(test_data()->devs, test_data()->count, id_a), "A not once");
	zassert_true(remembered(r4, 4), "forgotten by a poll with a repeat");
}

/*
 * Every resolution counts toward the limit (activity_nfca.h steps 2 and 3).
 * A and X both ignore every SLP_REQ, A stronger than X, X stronger than C,
 * a single-size tag; each contested answer shows the strongest alone.
 * nfcs_act_nfca_resolve(): A, X, A again, X again: four resolutions, so it
 * ends at the limit, not complete, with A and X stored once each; the
 * fourth, a repeat, is sent SLP_REQ before the end and no SENS_REQ follows
 * it. C, hidden all along, is never selected. 24 frames, 4 SLP_REQ, the last
 * frame an SLP_REQ (1 + 102 r + 2 (r - 1) + 1 with r = 4 is the header's
 * bound; this field takes 1 + 4 x 4 + 2 x 3 + 1).
 *
 * The states left (activity_nfca.h, the known limit of a repeat at the
 * limit): X ignored that last SLP_REQ too, so it is still in ACTIVE_A while
 * devs[1] records it asleep; A and C are in IDLE (the round's SENS_REQ was
 * OTHER for A in ACTIVE_A, Activity 2.3 Req 6.6.1.5; X's SEL_REQ did not
 * match C, Req 6.3.1.5). Activating X from that record fails for this poll:
 * its ALL_REQ is OTHER for X in ACTIVE_A, which goes to IDLE without an
 * answer (Req 6.6.1.5); A and C answer the ALL_REQ, do not match X's CL1
 * SEL_REQ and go back to IDLE, so nothing answers it: -ETIMEDOUT after
 * ALL_REQ and one SEL_REQ, every card in IDLE.
 *
 * Catches a repeat stored, a repeat at the limit left without its SLP_REQ,
 * and the states above changed. A repeat not counted toward the limit is
 * caught only by a hang: A and X then answer in turn for ever and the
 * resolution never ends, until Twister's timeout.
 */
DTEST(digital_hidden, test_slp_req_ignored_limit)
{
	static const uint8_t c4[] = {0x31, 0x32, 0x33, 0x34};
	static const enum test_cmd seq[] = {ALL, ROUND, ROUND, ROUND, SDD, SEL, SDD, SEL, SLP};
	struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	uint8_t count = 0;
	bool complete = true;

	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, id_b, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_add(2, c4, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfca_card_emul_strength(test_emul, &test_cards[0], 3));
	zassert_ok(nfca_card_emul_strength(test_emul, &test_cards[1], 2));
	zassert_ok(nfca_card_emul_strength(test_emul, &test_cards[2], 1));
	mix_always(ST25R3916_EMUL_MIX_CAPTURE, 0, 0);
	nfca_card_emul_ignore_slp_req(test_emul, &test_cards[0], NFCA_CARD_SLP_IGNORE_ALL);
	nfca_card_emul_ignore_slp_req(test_emul, &test_cards[1], NFCA_CARD_SLP_IGNORE_ALL);
	test_chip_up();
	zassert_ok(nfcs_act_nfca_resolve(test_rf, &no_cancel, devs, &count, &complete));
	test_expect_frames(0, seq, ARRAY_SIZE(seq));
	expect_round_of_a(1);
	expect_round_of_a(13);
	zassert_equal(test_air_frames(0, SLP), 4);
	zassert_equal(count, 2, "%u devices", count);
	zassert_true(stored_once(devs, count, id_a), "A not once");
	zassert_true(stored_once(devs, count, id_b), "X not once");
	zassert_true(devs[0].asleep && devs[1].asleep);
	zassert_false(complete, "complete at the limit");
	zassert_equal(nfca_card_stats(&test_cards[2])->activated, 0, "C selected");
	zassert_equal(nfca_card_stats(&test_cards[0])->slp_ignored, 2);
	zassert_equal(nfca_card_stats(&test_cards[1])->slp_ignored, 2);
	zassert_equal(nfca_card_state(&test_cards[1]), NFCA_CARD_ACTIVE, "X not left selected");
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_IDLE);
	zassert_equal(nfca_card_state(&test_cards[2]), NFCA_CARD_IDLE);

	st25r3916_emul_air_clear(test_emul);
	zassert_equal(nfcs_act_nfca_activate(test_rf, &no_cancel, &devs[1]), -ETIMEDOUT);
	test_expect_frames(0, (const enum test_cmd[]){ALL, SEL}, 2);
	zassert_equal(test_air(frame_at(0, 0)).outcome, ST25R3916_EMUL_AIR_RX,
		      "ALL_REQ unanswered");
	zassert_equal(test_air(frame_at(0, 1)).outcome, ST25R3916_EMUL_AIR_NRE);
	for (size_t i = 0; i < 3; i++) {
		zassert_equal(nfca_card_state(&test_cards[i]), NFCA_CARD_IDLE, "card %u", i);
	}
	zassert_equal(nfca_card_stats(&test_cards[1])->activated, 2, "X selected again");
	test_chip_down();
}

/*
 * A single-size NFCID1 equal to the first four bytes of a double-size one is
 * another device: NFCID1s are told apart by length and bytes (Digital 2.3
 * section 6.7.2, Table 16; activity_nfca.h step 2). The double-size tag D,
 * 10 22 33 44 55 66 77, is resolved first: its CL1 starts with the cascade
 * tag 88h, the single-size S's with 10h, and they first differ at bit 3,
 * where 88h has 1 (set to 1, activity_nfca.h step 1). S, sent to IDLE by
 * D's SEL_REQ (Activity 2.3 Req 6.3.1.5), answers the round's SENS_REQ and
 * is resolved next. Both stored, complete. Catches an NFCID1 compared by
 * bytes alone, which takes S as D seen again.
 */
DTEST(digital_hidden, test_short_nfcid1_prefix_of_long_one)
{
	static const uint8_t d7[] = {0x10, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
	struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	uint8_t count = 0;
	bool complete = false;

	test_card_add(0, d7, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, d7, 4, NFCA_CARD_SEL_RES_T2T);
	test_chip_up();
	zassert_ok(nfcs_act_nfca_resolve(test_rf, &no_cancel, devs, &count, &complete));
	zassert_equal(count, 2, "%u devices", count);
	zassert_equal(devs[0].nfcid1_len, 7);
	zassert_mem_equal(devs[0].nfcid1, d7, 7);
	zassert_equal(devs[1].nfcid1_len, 4);
	zassert_mem_equal(devs[1].nfcid1, d7, 4);
	zassert_true(complete);
	test_chip_down();
}

/*
 * Device Activation from SLEEP_A with another device asleep in the field
 * (activity_nfca.h, nfcs_act_nfca_activate()): two new double-size tags with
 * the same CL1 (00 00 00 00) and different CL2. Both are resolved and put to
 * sleep; index 0 is activated with ALL_REQ, which wakes both (Activity 2.3
 * Req 6.7.1.1), and SEL_REQ CL1, which both answer alike, and SEL_REQ CL2,
 * which only index 0 matches: the other goes from READY_A'* back to SLEEP_A
 * (Req 6.4.1.4). Catches the card model sending a starred card that does not
 * match to IDLE.
 */
DTEST(digital_hidden, test_activation_other_back_to_sleep_cl2)
{
	static const uint8_t e7[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
	struct nfcs_backend_event evt;
	int other;

	test_card_add(0, id_a, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, e7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "event %d", evt.type);
	zassert_equal(evt.count, 2);
	other = memcmp(test_data()->devs[0].nfcid1, id_a, 7) == 0 ? 1 : 0;
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED, "event %d", evt.type);
	zassert_equal(nfca_card_state(&test_cards[1 - other]), NFCA_CARD_ACTIVE);
	zassert_equal(nfca_card_state(&test_cards[other]), NFCA_CARD_SLEEP,
		      "the other not back in SLEEP_A");
}
