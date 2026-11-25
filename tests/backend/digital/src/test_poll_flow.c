/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 6.3, 6.7, 9.2.3 (Figure 6), 9.3.4
 *          (Figure 8) and 9.4.4 (Figure 14); NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          sections 6.6, 6.7, 6.9 and 6.10.2, Tables 10, 17 and 109
 */

/*
 * The frames of a discovery round as Activity 2.3 orders them: Technology
 * Detection ends with SLP_REQ (Req 9.2.3.20), Collision Resolution starts
 * with ALL_REQ (Req 9.3.4.1) and, after every device below the limit, puts it
 * to sleep and looks for the next with SLP_REQ and SENS_REQ (Reqs 9.3.4.20 to
 * 9.3.4.23; activity_nfca.h step 3, CHOSEN: the poller always "wants to check
 * for further devices"); a device kept after a resolution that did not end
 * at the limit is woken and selected (Device Activation from SLEEP_A,
 * Activity 2.3 section 9.4.4); what it does at Symbols 1, 3, 22 and 23; the
 * wait of FDT_A,PP,SLP_REQ,MIN after every SLP_REQ (Digital 2.3 Req 6.10.2.1);
 * and the sleep list with a fixed non-unique NFCID1 (Digital 2.3 Table 17).
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_poll_flow, NULL, NULL, test_before, test_after, NULL);

static atomic_t no_cancel = ATOMIC_INIT(0);

#define SENS TEST_CMD_SENS_REQ
#define ALL  TEST_CMD_ALL_REQ
#define SDD  TEST_CMD_SDD_REQ
#define SEL  TEST_CMD_SEL_REQ
#define SLP  TEST_CMD_SLP_REQ

/* SEL_PAR of the first SDD_REQ of a cascade level: 20h, no data bit (Activity 2.3 Req 9.3.4.7). */
#define DOC_SEL_PAR_FIRST 0x20

/* Two single-size cards that differ in one bit, b1 of nfcid1_3: a (1) is resolved first. */
static const uint8_t a4[] = {0x11, 0x22, 0x33, 0x45};
static const uint8_t b4[] = {0x11, 0x22, 0x33, 0x44};

/* Air log index of frame number @p n (from 0) from event @p from on. */
static uint32_t frame_index(uint32_t from, uint32_t n)
{
	for (uint32_t i = from; i < test_air_count(); i++) {
		if (test_air(i).kind == ST25R3916_EMUL_AIR_FRAME && n-- == 0) {
			return i;
		}
	}
	zassert_unreachable("no frame %u", n);

	return 0;
}

/*
 * One tag, single and double size: field-on, then SENS_REQ and SLP_REQ
 * (Technology Detection, Symbols 17 and 19), ALL_REQ (Collision Resolution,
 * Symbol 0), SDD_REQ with SEL_PAR 20h and SEL_REQ per cascade level, SLP_REQ
 * and a SENS_REQ nobody answers (Symbols 19 to 22), then Device Activation
 * from SLEEP_A: ALL_REQ and one SEL_REQ per level (Activity 2.3 Reqs 9.4.4.1,
 * 9.4.4.4 to 9.4.4.9). Two SLP_REQ, each followed by a frame no earlier than
 * FDT_A,PP,SLP_REQ,MIN.
 */
DTEST(digital_poll_flow, test_round_one_tag)
{
	static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
	static const enum test_cmd one4[] = {SENS, SLP, ALL, SDD, SEL, SLP, SENS, ALL, SEL};
	static const enum test_cmd one7[] = {SENS, SLP, ALL,  SDD, SEL, SDD,
					     SEL,  SLP, SENS, ALL, SEL, SEL};
	struct nfcs_backend_event evt;

	test_card_add(0, a4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a4, 4);
	zassert_equal(test_air(0).kind, ST25R3916_EMUL_AIR_FIELD_ON);
	test_expect_frames(0, one4, ARRAY_SIZE(one4));
	zassert_equal(test_air(frame_index(0, 3)).bytes[1], DOC_SEL_PAR_FIRST);
	zassert_equal(test_air(frame_index(0, 6)).outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_equal(test_check_slp_req_gaps(0), 2);
	test_check_timing(0);
	test_stop();
	test_settle();

	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	test_expect_frames(0, one7, ARRAY_SIZE(one7));
	zassert_equal(test_air(frame_index(0, 8)).outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_equal(test_check_slp_req_gaps(0), 2);
	test_check_timing(0);
}

/*
 * Two tags: after the first is resolved, SLP_REQ to it (Symbol 20) and
 * SENS_REQ (Symbol 21), to which only the other answers, since a tag in
 * SLEEP_A takes SENS_REQ as OTHER (Activity 2.3 Req 6.7.1.2): its SDD_REQ,
 * with SEL_PAR 20h, meets no collision; it is put to sleep too and the next
 * SENS_REQ goes unanswered (Symbol 22). Both are candidates, both in
 * SLEEP_A. Three SLP_REQ each followed by a frame no earlier than
 * FDT_A,PP,SLP_REQ,MIN (Digital 2.3 Req 6.10.2.1).
 */
DTEST(digital_poll_flow, test_round_two_tags)
{
	static const enum test_cmd two[] = {SENS, SLP,  ALL, SDD, SDD, SEL,
					    SLP,  SENS, SDD, SEL, SLP, SENS};
	struct nfcs_backend_event evt;

	test_card_add(0, a4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2);
	test_expect_frames(0, two, ARRAY_SIZE(two));
	zassert_equal(test_air(frame_index(0, 3)).bytes[1], DOC_SEL_PAR_FIRST);
	zassert_equal(test_air(frame_index(0, 8)).bytes[1], DOC_SEL_PAR_FIRST);
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_SLEEP);
	zassert_equal(nfca_card_state(&test_cards[1]), NFCA_CARD_SLEEP);
	zassert_equal(test_air(frame_index(0, 11)).outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_equal(test_check_slp_req_gaps(0), 3);
	test_check_timing(0);
}

/*
 * A tag released with SLEEP in an earlier round, still in the field: the
 * field was off in between, so it is in IDLE again and takes part in the
 * next round as any tag (SENS_REQ, SLP_REQ, ALL_REQ, SDD_REQ, SEL_REQ, then
 * SLP_REQ and an unanswered SENS_REQ, Symbols 20 to 22); the sleep list
 * keeps it from being reported, it is asleep already, so no SLP_REQ of poll
 * step 5 follows (digital_backend.h), and the field goes off.
 */
DTEST(digital_poll_flow, test_round_tag_asleep_from_earlier)
{
	static const enum test_cmd again[] = {SENS, SLP, ALL, SDD, SEL, SLP, SENS};
	struct nfcs_backend_event evt;
	uint32_t mark;

	test_card_add(0, a4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a4, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	zassert_equal(nfca_card_state(&test_cards[0]), NFCA_CARD_OFF);
	mark = test_air_count();
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FIELD_ON), 1);
	test_expect_frames(mark, again, ARRAY_SIZE(again));
	zassert_equal(test_air(test_air_count() - 1).kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	zassert_equal(test_check_slp_req_gaps(mark), 2);
	test_check_timing(mark);
	test_expect_idle_power();
}

/*
 * FDT_A,PP,SLP_REQ,MIN after the SLP_REQ of poll step 5, which comes only
 * when resolution ends at the limit (digital_backend.h): a Type 2 tag,
 * resolved first and so asleep, and three tags of the NFC-DEP platform
 * (Digital 2.3 Table 20), never kept, the last one left selected at the
 * limit. It is sent SLP_REQ and the Type 2 tag is activated at once with
 * ALL_REQ (Activity 2.3 Req 9.4.4.4): that ALL_REQ, like the frame after each
 * other SLP_REQ, starts no earlier than 1.1 ms after the end of the SLP_REQ
 * (Digital 2.3 Req 6.10.2.1). At the limit no SENS_REQ follows the fourth
 * device (Req 9.3.4.20). First bytes 01h, 02h, 04h, 08h: resolved in that
 * order (b1 first, the collided bit set to 1, activity_nfca.h step 1).
 */
DTEST(digital_poll_flow, test_slp_req_gap_before_activation)
{
	struct nfcs_backend_event evt;
	uint32_t last_slp = 0;
	uint32_t sels = 0;

	test_card_add(0, (const uint8_t[]){0x01, 0x22, 0x33, 0x44}, 4, NFCA_CARD_SEL_RES_T2T);
	for (uint8_t i = 1; i < 4; i++) {
		test_card_add(i, (const uint8_t[]){0x01 << i, 0x22, 0x33, 0x44}, 4,
			      NFCA_CARD_SEL_RES_NFC_DEP);
	}
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, test_cfgs[0].nfcid1, 4);
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		if (test_cmd_of(&ev) == SLP) {
			last_slp = i;
		}
		if (test_cmd_of(&ev) == SEL && ++sels == 4) {
			struct st25r3916_emul_air_event slp = test_air(i + 1);

			zassert_equal(test_cmd_of(&slp), SLP,
				      "no SLP_REQ of step 5 after the limit");
		}
	}
	zassert_equal(sels, 5, "%u SEL_REQ", sels);
	{
		struct st25r3916_emul_air_event all = test_air(last_slp + 1);

		zassert_equal(test_cmd_of(&all), ALL, "the frame after the last SLP_REQ");
	}
	zassert_equal(test_air_frames(0, SENS), 4, "a SENS_REQ after the limit");
	zassert_equal(test_check_slp_req_gaps(0), 5);
	test_check_timing(0);
}

/* A listener that answers every SLP_REQ (50h 00h, Digital 2.3 Table 21) with a 4-bit frame. */
static bool answer_slp_req(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			   struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	if (frame->bits != 32 || frame->data[0] != 0x50 || frame->data[1] != 0x00) {
		return false;
	}
	answer->delay_fc = DOC_FDT_LISTEN_1;
	answer->slots = 4;
	answer->sym[0] = 0x0A;

	return true;
}

static void no_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

/*
 * Something answers each SLP_REQ, against Digital 2.3 Req 6.9.2.2: the next
 * frame still starts FDT_A,PP,SLP_REQ,MIN (1.1 ms) or more after it.
 * Req 6.10.2.1 lets a poller that received a Listen Frame end that wait
 * early (MAY); digital_nfca.h, nfcs_dig_nfca_slp_req(), keeps it after every
 * SLP_REQ, whatever came back, and counts every outcome as sent. The air
 * log ends an answered frame at the end of its answer, after the end of the
 * SLP_REQ, so the gap measured is never longer than the one counted. Two
 * tags: the SLP_REQ of detection and the two of Symbol 20, all answered,
 * then DISCOVERED. Catches a wait cut short when an answer comes.
 */
DTEST(digital_poll_flow, test_slp_req_gap_when_answered)
{
	const struct st25r3916_emul_listener l = {.field = no_field, .frame = answer_slp_req};
	struct nfcs_backend_event evt;
	uint32_t answered = 0;

	test_card_add(0, a4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b4, 4, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && test_cmd_of(&ev) == SLP &&
		    ev.outcome == ST25R3916_EMUL_AIR_RX) {
			answered++;
		}
	}
	zassert_equal(answered, 3, "SLP_REQ answered: %u", answered);
	zassert_equal(test_check_slp_req_gaps(0), 3);
	test_check_timing(0);
}

/*
 * Nothing answers the ALL_REQ that starts Collision Resolution although
 * something answered SENS_REQ (Activity 2.3 Req 9.3.4.2, Symbol 1): the
 * activity ends with no device and INT_COLL_PEND 0, so the poll found
 * nothing and was complete: a tag remembered in the sleep list that has left
 * is forgotten (digital_backend.h, the sleep list). Here the card answers
 * the SENS_REQ and is silent to the ALL_REQ.
 */
DTEST(digital_poll_flow, test_no_answer_to_all_req)
{
	static const enum test_cmd seq[] = {SENS, SLP, ALL};
	struct nfcs_backend_event evt;
	uint32_t mark;

	test_card_add(0, a4, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a4, 4);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	zassert_equal(test_data()->slept_count, 1);
	test_card_present(0, false);
	test_card_add(1, b4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(1, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						     .on = NFCA_CARD_ON_SENS_RES,
						     .skip = 1});
	mark = test_air_count();
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	test_expect_frames(mark, seq, ARRAY_SIZE(seq));
	zassert_equal(test_data()->slept_count, 0, "INT_COLL_PEND left at 1 after Symbol 1");
}

/*
 * nfcs_act_nfca_resolve() at Symbol 22 (Activity 2.3 Reqs 9.3.4.22 to
 * 9.3.4.24), with two cards: a, resolved first, put to sleep (Symbol 20,
 * asleep), then SENS_REQ, to which b alone answers. By b's SENS_RES:
 * - 03h 00h, a Valid SENS_RES with an RFU code that does not indicate bit
 *   frame SDD (Digital 2.3 Table 10, Req 6.6.3.5): Symbol 3 to 23, the
 *   activity ends with a alone and INT_COLL_PEND 1 (complete false), no
 *   SDD_REQ after the SENS_REQ;
 * - 00h 0Ch, bit frame SDD 00000b (Table 10): Symbol 3 to 4, b resolved, put
 *   to sleep too, and the next SENS_REQ unanswered: complete, both asleep;
 * - 00h 00h, a Syntax Error (Req 6.6.3.9), so not a Valid Response: Symbol 3
 *   to 4 as well;
 * - 01h 0Ch, accepted (Req 6.6.3.5): resolved;
 * - no answer (b silent to it): Symbol 22 ends the activity with a alone and
 *   INT_COLL_PEND 0 (Req 9.3.4.23), complete;
 * - a damaged answer (00h 0Ch with its first parity bit inverted, a
 *   Transmission Error, -EBADMSG): an answer all the same, so not Symbol 22's
 *   "no Response" (Req 9.3.4.23) but Symbol 3 to 4 (activity_nfca.h step 3):
 *   b resolved, complete. Catches a damaged answer taken as the end of the
 *   activity (a alone).
 */
DTEST(digital_poll_flow, test_resolve_at_symbol_22)
{
	static const struct {
		uint8_t sens[2];
		/* A fault on b's second SENS_RES, the one to Symbol 21's SENS_REQ; 0 for none. */
		uint32_t fault;
		uint8_t count;
		bool complete;
	} cases[] = {
		{{0x03, 0x00}, 0, 1, false},
		{{0x00, 0x0C}, 0, 2, true},
		{{0x00, 0x00}, 0, 2, true},
		{{0x01, 0x0C}, 0, 2, true},
		{{0x01, 0x00}, NFCA_CARD_FAULT_SILENT, 1, true},
		{{0x00, 0x0C}, NFCA_CARD_FAULT_PARITY, 2, true},
	};
	static const enum test_cmd at23[] = {ALL, SDD, SDD, SEL, SLP, SENS};

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT];
		uint8_t count = 0;
		bool complete = !cases[k].complete;

		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_card_add(0, a4, 4, NFCA_CARD_SEL_RES_T2T);
		test_card_add(1, b4, 4, NFCA_CARD_SEL_RES_T2T);
		memcpy(test_cfgs[1].sens_res, cases[k].sens, 2);
		if (cases[k].fault != 0) {
			/* The answer to ALL_REQ as it is; the one to Symbol 21's SENS_REQ not. */
			test_card_fault(1, &(struct nfca_card_fault){.flags = cases[k].fault,
								     .on = NFCA_CARD_ON_SENS_RES,
								     .skip = 1});
		}
		test_chip_up();
		zassert_ok(nfcs_act_nfca_resolve(test_rf, &no_cancel, devs, &count, &complete));
		zassert_equal(count, cases[k].count, "case %u: %u devices", k, count);
		zassert_equal(complete, cases[k].complete, "case %u: complete %d", k, complete);
		zassert_mem_equal(devs[0].nfcid1, a4, 4);
		zassert_true(devs[0].asleep, "case %u: a not asleep after Symbol 20", k);
		if (count == 2) {
			zassert_mem_equal(devs[1].nfcid1, b4, 4);
			zassert_true(devs[1].asleep, "case %u: b not asleep after Symbol 22", k);
		} else {
			test_expect_frames(0, at23, ARRAY_SIZE(at23));
		}
		zassert_equal(test_check_slp_req_gaps(0), count);
		test_chip_down();
		k_sleep(K_USEC(DOC_FIELD_OFF_US));
	}
}

/*
 * The fault of the last case above is the damage it names: a SENS_RES whose
 * first parity bit is wrong is a Transmission Error, -EBADMSG (Digital 2.3
 * Req 6.3.3.1, odd parity; digital_nfca.h, nfcs_dig_nfca_sens_req()).
 */
DTEST(digital_poll_flow, test_sens_res_parity_is_damage)
{
	uint8_t sens[2];

	test_card_add(1, b4, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(1, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_PARITY,
						     .on = NFCA_CARD_ON_SENS_RES});
	test_chip_up();
	zassert_equal(nfcs_dig_nfca_sens_req(test_rf, &no_cancel, false, sens), -EBADMSG);
	test_chip_down();
}

/*
 * A fixed non-unique NFCID1 (single size, nfcid1_0 = xFh, Digital 2.3 Table
 * 17) shared by two tags. Tag X, released with SLEEP, is not remembered: it
 * is reported again at the next poll. Then X leaves and tag Y, with the same
 * NFCID1 and a memory of its own, comes: it is reported at once and READ
 * gives its own memory. With nfcid1_0 = 1Eh, a fixed unique NFCID1, the
 * same swap leaves Y hidden (remembered), as the sleep list means it to.
 */
DTEST(digital_poll_flow, test_nonunique_nfcid1_two_tags)
{
	static const uint8_t ids[][4] = {{0x1F, 0x22, 0x33, 0x44}, {0x1E, 0x22, 0x33, 0x44}};

	for (size_t k = 0; k < ARRAY_SIZE(ids); k++) {
		struct nfcs_backend_event evt;
		uint8_t data[16];

		st25r3916_emul_listeners_clear(test_emul);
		test_card_add(0, ids[k], 4, NFCA_CARD_SEL_RES_T2T);
		test_card_add(1, ids[k], 4, NFCA_CARD_SEL_RES_T2T);
		test_card_present(1, false);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		test_expect_activated(&evt, ids[k], 4);
		zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
		if (k == 0) {
			zassert_equal(test_data()->slept_count, 0, "xFh remembered");
			evt = test_wait(TEST_EVENT_TIMEOUT, 0);
			test_expect_activated(&evt, ids[k], 4);
			zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
		}
		test_card_present(0, false);
		test_card_present(1, true);
		if (k == 0) {
			evt = test_wait(TEST_EVENT_TIMEOUT, 0);
			test_expect_activated(&evt, ids[k], 4);
			zassert_ok(test_read(0, data, K_MSEC(100)));
			zassert_mem_equal(data, test_memory[1], 16, "not tag Y");
		} else {
			zassert_equal(test_data()->slept_count, 1);
			test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
		}
		test_stop();
		test_settle();
	}
}

/*
 * Low-power card detection between polls (CONFIG_NFC_STACK_POLL_LPCD, on a
 * radio with low-power card detection; digital_backend.h, "Power"): the radio
 * is held and the chip waits in Wake-up mode (ST DS12484 section 4.2.5) from
 * the end of a poll to the next one. A poll follows a detection or the poll
 * period, whichever comes first; tFIELD_OFF still holds (Activity 2.3
 * Req 7.1.1.1, Table 26). Only this suite runs when the option is on and the
 * chip layer has Wake-up mode (test_lpcd_active()).
 */
ZTEST_SUITE(digital_lpcd, NULL, NULL, test_before_lpcd, test_after, NULL);

/* Start time of the last air log event of @p kind from @p from on, -1 if none. */
static int64_t last_event_us(uint32_t from, uint8_t kind)
{
	int64_t at = -1;

	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == kind) {
			at = ev.start_us;
		}
	}

	return at;
}

/* The wait between polls of a build with a short wait and a poll period that is not. */
#define LPCD_FIRST_WAIT_MS (TEST_PERIOD_MS / 4)

/*
 * No card: after a poll that found nothing the chip enters Wake-up mode, the
 * wait ends at the caller's end with the radio given back, and the next poll
 * still comes at the poll period, with nothing on air in between.
 */
DTEST(digital_lpcd, test_no_card_waits_for_the_period)
{
	uint32_t entries = st25r3916_emul_wake_up_entries(test_emul);
	uint32_t off_index;
	int64_t off_us;
	int64_t on_us;

	test_start();
	test_wait(K_MSEC(LPCD_FIRST_WAIT_MS), -EAGAIN);
	zassert_true(st25r3916_emul_wake_up_entries(test_emul) > entries,
		     "Wake-up mode not entered between polls");
	zassert_false(test_data()->held, "the radio is held after the call ended");
	zassert_equal(test_data()->state, NFCS_DIGITAL_POLLING);
	zassert_false(st25r3916_emul_field_is_on(test_emul));
	off_us = last_event_us(0, ST25R3916_EMUL_AIR_FIELD_OFF);
	zassert_true(off_us >= 0, "the first poll did not end");
	off_index = test_air_count();

	/* Over the next poll, which is due one period after the field went off. */
	test_wait(K_MSEC(TEST_PERIOD_MS), -EAGAIN);
	on_us = last_event_us(off_index, ST25R3916_EMUL_AIR_FIELD_ON);
	zassert_true(on_us >= 0, "no second poll within the period");
	zassert_true(on_us - off_us >= (int64_t)TEST_PERIOD_MS * 1000, "second poll after %lld us",
		     on_us - off_us);
	zassert_true(on_us - off_us < (int64_t)TEST_PERIOD_MS * 1000 + 50000,
		     "second poll after %lld us, the period is %d ms", on_us - off_us,
		     TEST_PERIOD_MS);
	zassert_equal(test_air_frames(off_index, TEST_CMD_OTHER), 0);
	test_check_timing(0);
}

/*
 * A card comes after a poll that found nothing, and Wake-up mode sees a
 * change (a change pending before the mode is entered is seen when it is):
 * the wait ends at once, the poll follows well before the period, and the
 * card is activated, with GT_A and tFIELD_OFF kept.
 */
DTEST(digital_lpcd, test_detection_ends_the_wait)
{
	static const uint8_t id4[] = {0x11, 0x22, 0x33, 0x45};
	struct nfcs_backend_event evt;
	uint32_t from;
	int64_t off_us;
	int64_t on_us;

	test_start();
	test_wait(K_MSEC(LPCD_FIRST_WAIT_MS), -EAGAIN);
	off_us = last_event_us(0, ST25R3916_EMUL_AIR_FIELD_OFF);
	zassert_true(off_us >= 0, "the first poll did not end");
	from = test_air_count();

	test_card_add(0, id4, 4, NFCA_CARD_SEL_RES_T2T);
	st25r3916_emul_wake_up_change(test_emul);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id4, 4);

	on_us = last_event_us(from, ST25R3916_EMUL_AIR_FIELD_ON);
	zassert_true(on_us >= 0, "no field-on for the detected card");
	zassert_true(on_us - off_us >= DOC_FIELD_OFF_US, "field back after %lld us",
		     on_us - off_us);
	zassert_true(on_us - off_us < (int64_t)TEST_PERIOD_MS * 1000 / 2,
		     "the poll came %lld us after the last one, not before the period",
		     on_us - off_us);
	test_check_timing(0);
}

/*
 * A change is pending before the first poll ends, so Wake-up mode sees it the
 * moment it is entered, right after the field went off: the next poll still
 * waits out tFIELD_OFF from that field-off (Activity 2.3 Req 7.1.1.1, Table
 * 26), and comes well before the poll period.
 */
DTEST(digital_lpcd, test_detection_keeps_field_off_time)
{
	uint32_t off_index = 0U;
	int64_t off_us = -1;
	int64_t on_us = -1;

	st25r3916_emul_wake_up_change(test_emul);
	test_start();
	test_wait(K_MSEC(LPCD_FIRST_WAIT_MS), -EAGAIN);

	for (uint32_t i = 0; i < test_air_count(); i++) {
		if (test_air(i).kind == ST25R3916_EMUL_AIR_FIELD_OFF) {
			off_us = test_air(i).start_us;
			off_index = i;
			break;
		}
	}
	zassert_true(off_us >= 0, "the first poll did not end");
	for (uint32_t i = off_index; i < test_air_count(); i++) {
		if (test_air(i).kind == ST25R3916_EMUL_AIR_FIELD_ON) {
			on_us = test_air(i).start_us;
			break;
		}
	}
	zassert_true(on_us >= 0, "no poll after the detection");
	zassert_true(on_us - off_us >= DOC_FIELD_OFF_US, "field back %lld us after it went off",
		     on_us - off_us);
	zassert_true(on_us - off_us < (int64_t)TEST_PERIOD_MS * 1000 / 2,
		     "the poll came %lld us after the last one, not before the period",
		     on_us - off_us);
	test_check_timing(0);
}

static void abort_expired(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	BE_API->abort(&test_be);
}

static K_TIMER_DEFINE(abort_timer, abort_expired, NULL);

/* The bound rf.h gives a call blocked in the chip after nfcs_rf_abort(), chosen there. */
#define LPCD_ABORT_BOUND_US 30000

/*
 * abort() from an interrupt while the chip waits in Wake-up mode: wait_event()
 * returns -ECANCELED within rf.h's bound, stop() gives the radio back, and a
 * new discovery runs.
 */
DTEST(digital_lpcd, test_abort_ends_the_wait)
{
	const int64_t delay_us = 20000;
	int64_t t0;
	int64_t dt;

	test_start();
	test_wait(K_MSEC(LPCD_FIRST_WAIT_MS), -EAGAIN);

	k_timer_start(&abort_timer, K_USEC(delay_us), K_NO_WAIT);
	t0 = test_now_us();
	test_wait(TEST_EVENT_TIMEOUT, -ECANCELED);
	dt = test_now_us() - t0;
	zassert_true(dt >= delay_us - test_tick_us(), "returned after %lld us, before the abort",
		     dt);
	zassert_true(dt <= delay_us + LPCD_ABORT_BOUND_US + 2 * test_tick_us(),
		     "returned %lld us after the start of the wait, abort at %lld us", dt,
		     delay_us);

	test_stop();
	test_expect_idle_power();
	zassert_false(test_data()->held);

	/* The radio's abort does not outlive the stop: a new discovery polls and waits again. */
	test_settle();
	test_start();
	test_wait(K_MSEC(LPCD_FIRST_WAIT_MS), -EAGAIN);
	test_stop();
}
