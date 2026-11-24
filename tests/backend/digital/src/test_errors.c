/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 6.3, 9.2.3, 9.3.4 and 9.4.4;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 6.6 to 6.8, 6.10 and 14.6
 *          (Table 54, RATS); ST DS12484 Rev 8 and DS13541 Rev 11 Table 68 (Collision display)
 */

/*
 * Errors in each step of Collision Resolution and Device Activation, and a
 * chip that misbehaves during a poll. What the contract says: an air error
 * ends the activity, keeping the devices found so far (activity_nfca.h,
 * nfcs_act_nfca_resolve(), "Errors"); a poll that keeps no Type 2 device
 * found nothing; no air error leaves wait_event() (digital_backend.h, poll).
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_errors, NULL, NULL, test_before, test_after, NULL);

static const uint8_t id7[] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};

/*
 * The fault spoils the first poll; the card is not reported by it, the
 * field goes off, and the next poll (a period later) finds it.
 */
static void fault_then_found_id(const struct nfca_card_fault *f, const char *what,
				const uint8_t *id, uint8_t len)
{
	struct nfcs_backend_event evt;

	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	test_card_add(0, id, len, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(0, f);
	test_start();
	test_wait(K_MSEC(TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1, "%s, level %u: %u polls",
		      what, f->level, test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON));
	test_expect_idle_power();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id, len);
	test_check_timing(0);
	test_stop();
	k_sleep(K_USEC(NFCS_ACT_FIELD_OFF_US));
}

static void fault_then_found(const struct nfca_card_fault *f, const char *what)
{
	fault_then_found_id(f, what, id7, 7);
}

static void fault_found_at_once(const struct nfca_card_fault *f, const char *what);

#if CONFIG_TEST_EOF_READING == 2
/*
 * The lateness digital_nfca.h accepts, under reading 2 of where the chip's
 * EoF ends (st25r3916_emul.h), after a last bit @p last: the latest first
 * edge the chip still detects in time for the no-response time
 * NFCS_DIG_NFCA_NRT_FC() (TEST_CHIP_LAST_EDGE_FC; its timer starts at the end
 * of EoF), less where an on-time answer starts after it (FDT_A,LISTEN,MIN
 * less the emulator's offset). 524/fc after a last bit of 0, 588/fc after a 1,
 * with the default pause of 32/fc. An answer later by less is taken, by that
 * much or more is a Timeout Error.
 */
static uint32_t accepted_lateness_fc(uint8_t last)
{
	uint32_t nrt = TEST_CHIP_LAST_EDGE_FC(NFCS_DIG_NFCA_NRT_FC(last));

	return nrt - (DOC_FDT_LISTEN(last) - st25r3916_emul_eof_offset_fc(test_emul, last));
}

/*
 * A late answer to the frames of @p on (at cascade level @p level, 0 for
 * any) under reading 2: the KNOWN DEPARTURE from Digital 2.3 Req 6.10.1.3
 * that digital_nfca.h states (NFCS_DIG_NFCA_NRT_MARGIN_FC). The requirement
 * makes an answer 4 bit durations late a Timeout Error, as the reading-1
 * scenarios assert; under reading 2 the margin accepts it, and the bench
 * decides which reading holds. The last bit of each frame is not known here,
 * so the answer just inside the smaller of the two margins must be taken
 * and one at the larger must be a Timeout Error.
 */
static void late_by_header_margin(uint8_t on, uint8_t level)
{
	uint32_t m0 = accepted_lateness_fc(0);
	uint32_t m1 = accepted_lateness_fc(1);

	TC_PRINT("reading 2: lateness accepted %u fc (last bit 0), %u fc (last bit 1)\n", m0, m1);
	fault_found_at_once(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_LATE,
						      .on = on,
						      .level = level,
						      .late_fc = MIN(m0, m1) - 1U},
			    "late, inside the header's margin");
	fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_LATE,
						   .on = on,
						   .level = level,
						   .late_fc = MAX(m0, m1)},
			 "late, past the header's margin");
}
#endif

/* Timeout Errors: silence at each SDD_REQ and SEL_REQ of both cascade levels, or a late answer. */
DTEST(digital_errors, test_resolution_silence)
{
	static const uint8_t on[] = {NFCA_CARD_ON_SDD_RES, NFCA_CARD_ON_SEL_RES};

	for (size_t k = 0; k < ARRAY_SIZE(on); k++) {
		for (uint8_t level = 1; level <= 2; level++) {
			const struct nfca_card_fault silent = {
				.flags = NFCA_CARD_FAULT_SILENT, .on = on[k], .level = level};
			const struct nfca_card_fault late = {.flags = NFCA_CARD_FAULT_LATE,
							     .on = on[k],
							     .level = level,
							     .late_fc = 4 * DOC_BD_FC};

			fault_then_found(&silent, "silent");
#if CONFIG_TEST_EOF_READING == 2
			ARG_UNUSED(late);
			late_by_header_margin(on[k], level);
#else
			fault_then_found(&late, "late");
#endif
		}
	}
	/* No SENS_RES: nothing answered. */
	fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						   .on = NFCA_CARD_ON_SENS_RES},
			 "no SENS_RES");
}

/* Transmission Errors: wrong BCC, parity error, wrong CRC_A of SEL_RES. Digital 2.3 1.11. */
DTEST(digital_errors, test_resolution_damage)
{
	for (uint8_t level = 1; level <= 2; level++) {
		fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_BCC,
							   .on = NFCA_CARD_ON_SDD_RES,
							   .level = level},
				 "BCC");
		fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_PARITY,
							   .on = NFCA_CARD_ON_SDD_RES,
							   .level = level},
				 "SDD_RES parity");
		fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC,
							   .on = NFCA_CARD_ON_SEL_RES,
							   .level = level},
				 "SEL_RES CRC");
		fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_PARITY,
							   .on = NFCA_CARD_ON_SEL_RES,
							   .level = level},
				 "SEL_RES parity");
	}
}

/*
 * A collision position from the chip that does not fit: neither datasheet
 * says where c_byte and c_bit count from or promises a valid position, and a
 * framing error can be reported as a collision (Collision display register,
 * DS12484 and DS13541 Table 68: c_byte<3:0> in b7 to b4, c_bit<2:0> in b3 to
 * b1). Scripted on the chip as the answer to the first SDD_REQ of a poll
 * (Activity 2.3 Reqs 9.2.3 and 9.3.4: SENS_REQ, SLP_REQ, then ALL_REQ and
 * SDD_REQ), with 16 bits sent (SEL_CMD and SEL_PAR, Digital 2.3 6.7.1):
 * - past the 56-bit SDD frame (Digital 2.3 6.3.4): frame bit 56;
 * - inside the bits sent: frame bit 8;
 * - past the bits received: frame bit 28, CLn bit 12, in a one-byte answer.
 * Each is a Transmission Error, an air error: the poll ends with nothing
 * found and wait_event() gives no -EIO (which would restart the stack,
 * digital_backend.h), the field goes off, and the next poll finds the card.
 */
static void collision_position_damage(uint8_t display, uint8_t answer_len, const char *what)
{
	static const uint8_t sens_res[] = {TEST_SENS_RES_7, 0x00};
	static const uint8_t sdd_res[] = {0x88, 0x04, 0xA1, 0xB2, 0x88 ^ 0x04 ^ 0xA1 ^ 0xB2};
	const struct st25r3916_emul_answer answers[] = {
		{.delay_fc = DOC_FDT_LISTEN_1, .data = sens_res, .len = sizeof(sens_res)},
		/* No answer to SLP_REQ: one that would start long after any wait. */
		{.delay_fc = UINT32_MAX / 2, .data = sens_res, .len = sizeof(sens_res)},
		{.delay_fc = DOC_FDT_LISTEN_1, .data = sens_res, .len = sizeof(sens_res)},
		{.delay_fc = DOC_FDT_LISTEN_0,
		 .data = sdd_res,
		 .len = answer_len,
		 .flags = ST25R3916_EMUL_ANSWER_COLLISION,
		 .collision_display = display},
	};
	struct nfcs_backend_event evt;
	int ret;

	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	st25r3916_emul_answer_clear(test_emul);
	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	for (size_t k = 0; k < ARRAY_SIZE(answers); k++) {
		zassert_ok(st25r3916_emul_answer_push(test_emul, &answers[k]));
	}
	test_start();
	ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS / 2));
	zassert_equal(ret, -EAGAIN, "%s: wait_event() returned %d", what, ret);
	zassert_equal(test_air_frames(0, TEST_CMD_SDD_REQ), 1, "%s: SDD_REQ after the error", what);
	zassert_equal(test_air_frames(0, TEST_CMD_SEL_REQ), 0, "%s", what);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1, "%s: %u polls", what,
		      test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON));
	test_expect_idle_power();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	test_stop();
	k_sleep(K_USEC(NFCS_ACT_FIELD_OFF_US));
}

DTEST(digital_errors, test_collision_position_that_does_not_fit)
{
	collision_position_damage(FIELD_PREP(ST25R3916_FIELD_C_BYTE, 7), 5, "past the frame");
	collision_position_damage(FIELD_PREP(ST25R3916_FIELD_C_BYTE, 1), 5, "inside the bits sent");
	collision_position_damage(FIELD_PREP(ST25R3916_FIELD_C_BYTE, 3) |
					  FIELD_PREP(ST25R3916_FIELD_C_BIT, 4),
				  1, "past the bits received");
}

/*
 * Short answers: an SDD_RES of fewer than 40 - n bits (Syntax Error, a
 * Protocol Error, Digital 2.3 Req 6.7.2.12) and a SEL_RES with no byte
 * besides its CRC_A (Transmission Error, nfcs_dig_nfca_sel_req()) spoil the
 * first poll. A SENS_RES of one byte (a Protocol Error for
 * nfcs_dig_nfca_sens_req()) is still a Response: detection finds the card
 * (Activity 2.3 Reqs 9.2.3.19, 9.2.3.20), the ALL_REQ that starts resolution
 * gets a whole SENS_RES, and the card is reported in the first poll.
 */
DTEST(digital_errors, test_resolution_protocol)
{
	fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
						   .on = NFCA_CARD_ON_SDD_RES,
						   .level = 1,
						   .cut_slots = 27},
			 "short SDD_RES");
	fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
						   .on = NFCA_CARD_ON_SEL_RES,
						   .level = 2,
						   .cut_slots = 18},
			 "SEL_RES without its CRC_A");
	fault_found_at_once(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
						      .on = NFCA_CARD_ON_SENS_RES,
						      .cut_slots = 9},
			    "SENS_RES of one byte");
}

/*
 * An error while the second device is resolved: the first stays, the second
 * is dropped. With one Type 2 device kept it is activated (it is asleep, so
 * by ALL_REQ and SEL_REQ) and reported in the same poll. Two ALL_REQ in all:
 * the one that starts Collision Resolution (Activity 2.3 Req 9.3.4.1) and
 * the one of Device Activation (Req 9.4.4.4).
 */
DTEST(digital_errors, test_error_at_second_device)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;

	/* a has 1 where b has 0, so a is found first; b's second SDD_RES is spoilt. */
	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(1, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						     .on = NFCA_CARD_ON_SDD_RES,
						     .skip = 1});
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1);
	zassert_equal(test_air_frames(0, TEST_CMD_ALL_REQ), 2, "woken from SLEEP_A");
	zassert_equal(nfca_card_stats(&test_cards[1])->activated, 0);
}

/*
 * Errors in Device Activation (SELECTED): field off, POLLING, and that
 * wait_event() gives DEACTIVATED, without polling on; the next wait_event()
 * polls and gives DISCOVERED again. digital_backend.h, wait_event() in SELECTED. After a
 * Collision Resolution that did not end at the limit both cards are asleep
 * (activity_nfca.h, nfcs_act_nfca_resolve(), the states the devices are left
 * in), so the activation's ALL_REQ wakes both (Activity 2.3 Req 6.7.1.1,
 * SLEEP_A to READY_A*): with @p both the fault goes to both cards, else to
 * index 0 alone.
 */
static void activation_error(const struct nfca_card_fault *f, bool both, const char *what)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;
	uint32_t mark;

	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "%s", what);
	/* Index 0 is asleep: its activation sends ALL_REQ and SEL_REQ. */
	test_card_fault(0, f);
	if (both) {
		test_card_fault(1, f);
	}
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	mark = test_air_count();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DEACTIVATED, "%s: event %d", what, evt.type);
	zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FIELD_OFF), 1, "%s", what);
	zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FIELD_ON), 0, "%s: polled on", what);
	/* Discovery resumes at the next wait_event(). */
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "%s: event %d", what, evt.type);
	zassert_equal(evt.count, 2);
	zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FIELD_ON), 1, "%s", what);
	test_check_timing(0);
	test_stop();
	k_sleep(K_USEC(NFCS_ACT_FIELD_OFF_US));
}

DTEST(digital_errors, test_activation_errors)
{
	activation_error(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						   .on = NFCA_CARD_ON_SENS_RES},
			 true, "no answer to ALL_REQ");
	activation_error(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
						   .on = NFCA_CARD_ON_SEL_RES},
			 false, "no SEL_RES");
	activation_error(
		&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC, .on = NFCA_CARD_ON_SEL_RES},
		false, "SEL_RES CRC");
	activation_error(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CUT,
						   .on = NFCA_CARD_ON_SEL_RES,
						   .cut_slots = 18},
			 false, "SEL_RES too short");
	activation_error(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CASCADE,
						   .on = NFCA_CARD_ON_SEL_RES},
			 false, "SEL_RES with a wrong cascade bit");
}

/*
 * ALL_REQ counts as answered on a damaged SENS_RES (activity_nfca.h,
 * nfcs_act_nfca_activate()): three cards of three sizes, all woken, their
 * SENS_RES colliding; the chosen one is activated all the same.
 */
DTEST(digital_errors, test_activation_after_colliding_sens_res)
{
	static const uint8_t a[] = {0x5A, 0x6B, 0x7C, 0x8D};
	static const uint8_t b[] = {0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
	static const uint8_t c[] = {0x05, 1, 2, 3, 4, 5, 6, 7, 8, 9};
	struct nfcs_backend_event evt;

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 7, NFCA_CARD_SEL_RES_T2T);
	uint32_t mark;

	test_card_add(2, c, 10, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 3);
	mark = test_air_count();
	zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	for (size_t i = 0; i < 3; i++) {
		bool same = evt.target.id_len == test_cfgs[i].nfcid1_len &&
			    memcmp(evt.target.id, test_cfgs[i].nfcid1, evt.target.id_len) == 0;

		zassert_equal(nfca_card_state(&test_cards[i]) == NFCA_CARD_ACTIVE, same, "card %u",
			      i);
	}
	zassert_equal(test_air_frames(mark, TEST_CMD_ALL_REQ), 1);
}

/*
 * The chip misbehaves during a poll (every SPI transfer fails): -EIO,
 * POLLING; once the bus works again the next poll finds the card.
 * digital_backend.h, wait_event() -EIO.
 */
DTEST(digital_errors, test_chip_fails_in_poll)
{
	struct nfcs_backend_event evt;
	int ret;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	st25r3916_emul_fail(test_emul, 0, UINT32_MAX, -EIO);
	ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS));
	zassert_equal(ret, -EIO, "wait_event() returned %d", ret);
	st25r3916_emul_fail(test_emul, 0, 0, 0);
	/* POLLING: not IDLE, not CANDIDATES. */
	zassert_equal(BE_API->discovery_start(&test_be,
					      &(struct nfcs_discovery_cfg){
						      .poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)}),
		      -EBUSY);
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -EBUSY);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
}

/*
 * The chip misbehaves in the middle of a poll: a transmission whose end the
 * chip never reports. -EIO, the field switched off, and the next poll due
 * after tFIELD_OFF, not after the poll period (digital_backend.h,
 * wait_event() -EIO).
 */
DTEST(digital_errors, test_chip_fails_mid_poll)
{
	struct st25r3916_emul_air_event off;
	struct st25r3916_emul_air_event on;
	struct nfcs_backend_event evt;
	uint32_t mark;
	int ret;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	st25r3916_emul_rf_faults(test_emul, ST25R3916_EMUL_RF_NO_TXE);
	ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS));
	zassert_equal(ret, -EIO, "wait_event() returned %d", ret);
	zassert_false(st25r3916_emul_field_is_on(test_emul), "field left on");
	st25r3916_emul_rf_faults(test_emul, 0);
	mark = test_air_count();
	off = test_air(mark - 1);
	zassert_equal(off.kind, ST25R3916_EMUL_AIR_FIELD_OFF);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	on = test_air(mark);
	zassert_equal(on.kind, ST25R3916_EMUL_AIR_FIELD_ON);
	zassert_true(on.start_us - off.start_us < TEST_PERIOD_MS * 1000LL,
		     "next poll %lld us after the error, as after a poll that found nothing",
		     on.start_us - off.start_us);
	test_check_timing(0);
}

/*
 * The chip fails on a frame of the second round of Collision Resolution, two
 * cards colliding in their last NFCID1 byte: the SLP_REQ of Symbol 20 to the
 * first device (Activity 2.3 Req 9.3.4.21; the third frame with CRC, after
 * the SLP_REQ of detection and the first device's SEL_REQ), or the SENS_REQ
 * of Symbol 21 (Req 9.3.4.22; the second REQA). -EIO, not an air error
 * (activity_nfca.h, nfcs_act_nfca_resolve() -EIO; digital_backend.h,
 * wait_event() -EIO): the field off, POLLING, no frame after the one that
 * failed, and the next poll finds both. A failed transfer puts nothing on
 * air, so the failed poll shows one SEL_REQ, and @p slp_req SLP_REQ (that of
 * detection, and that of Symbol 20 when the SENS_REQ fails).
 */
static void chip_fails_at_resolution(uint8_t cmd, uint32_t skip, uint32_t slp_req)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_backend_event evt;
	int ret;

	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	st25r3916_emul_fail_cmd(test_emul, cmd, skip, 1);
	ret = BE_API->wait_event(&test_be, &evt, K_MSEC(TEST_PERIOD_MS));
	zassert_equal(ret, -EIO, "wait_event() returned %d", ret);
	zassert_false(st25r3916_emul_field_is_on(test_emul), "field left on");
	zassert_equal(test_air_frames(0, TEST_CMD_SEL_REQ), 1, "not in the second round");
	zassert_equal(test_air_frames(0, TEST_CMD_SLP_REQ), slp_req);
	zassert_equal(test_air_frames(0, TEST_CMD_SENS_REQ), 1, "a frame after the failure");
	zassert_equal(BE_API->select(&test_be, 0, NFCS_PROTO_T2T), -EBUSY, "not POLLING");
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2);
}

DTEST(digital_errors, test_chip_fails_at_resolution_slp_req)
{
	chip_fails_at_resolution(ST25R3916_CMD_TRANSMIT_WITH_CRC, 2, 1);
}

DTEST(digital_errors, test_chip_fails_at_resolution_sens_req)
{
	chip_fails_at_resolution(ST25R3916_CMD_TRANSMIT_REQA, 1, 2);
}

/*
 * A SEL_RES whose cascade bit disagrees with the cascade tag of the level
 * just selected is a Protocol Error for that device (activity_nfca.h,
 * nfcs_act_nfca_resolve() step 1): "complete" on a level that starts with
 * CT, "not complete" on a level without it, "not complete" after the third
 * level. The device is dropped and the activity ends; the poll found
 * nothing, the next one (the fault is one-shot) finds the card.
 */
/*
 * The first poll of a lie at @p level: no frame of the next cascade level
 * (SEL_CMD 93h, 95h, 97h, Digital 2.3 Table 13) and no SLP_REQ but the one
 * that ends Technology Detection, right after the poll's first SENS_REQ
 * (Activity 2.3 Req 9.2.3.20), since the device is dropped, not stored
 * (activity_nfca.h step 1, "the device is dropped and the activity ends";
 * poll step 5 sends SLP_REQ only to a stored device). Then the next poll
 * finds the card.
 */
static void cascade_lie(const uint8_t *id, uint8_t len, uint8_t level)
{
	static const uint8_t sel_cmd[] = {0x93, 0x95, 0x97};
	struct nfcs_backend_event evt;
	uint32_t end;

	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	test_card_add(0, id, len, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CASCADE,
						     .on = NFCA_CARD_ON_SEL_RES,
						     .level = level});
	test_start();
	test_wait(K_MSEC(TEST_PERIOD_MS / 2), -EAGAIN);
	end = test_air_count();
	for (uint32_t i = 0; i < end; i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind != ST25R3916_EMUL_AIR_FRAME) {
			continue;
		}
		if (i == 2) {
			/* Field-on, SENS_REQ, then the SLP_REQ of Symbol 19. */
			zassert_equal(test_cmd_of(&ev), TEST_CMD_SLP_REQ);
			continue;
		}
		zassert_not_equal(test_cmd_of(&ev), TEST_CMD_SLP_REQ,
				  "length %u, level %u: SLP_REQ to a dropped device", len, level);
		if (level < 3) {
			zassert_not_equal(ev.bytes[0], sel_cmd[level],
					  "length %u, level %u: the next level was asked for", len,
					  level);
		}
	}
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id, len);
	test_stop();
	test_settle();
}

DTEST(digital_errors, test_cascade_bit_lies)
{
	static const uint8_t id10[] = {0x05, 1, 2, 3, 4, 5, 6, 7, 8, 9};
	static const uint8_t id4[] = {0x12, 0x34, 0x56, 0x78};

	/* "complete" on CL1, which starts with CT. */
	cascade_lie(id7, 7, 1);
	cascade_lie(id10, 10, 2);
	/* "not complete" on a level without CT. */
	cascade_lie(id7, 7, 2);
	cascade_lie(id4, 4, 1);
	/* "not complete" after the third level. */
	cascade_lie(id10, 10, 3);
}

/*
 * A triple-size card whose CL3 starts with the cascade tag 88h. Telling
 * "not complete" at level 3 asks for a fourth level, telling "complete"
 * leaves a last level that starts with CT: both are a Protocol Error that
 * drops the device (activity_nfca.h, nfcs_act_nfca_resolve() step 1). It is
 * never reported, and after its SEL_REQ CL3 nothing more is sent in that
 * poll: no SLP_REQ (it is not stored), no further SDD_REQ or SEL_REQ.
 */
DTEST(digital_errors, test_ct_at_level_three)
{
	static const uint8_t id[] = {0x05, 1, 2, 3, 4, 5, NFCS_DIG_NFCA_CT, 7, 8, 9};

	for (int lie = 0; lie <= 1; lie++) {
		uint32_t last_sel3 = UINT32_MAX;

		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_card_add(0, id, 10, NFCA_CARD_SEL_RES_T2T);
		if (lie) {
			test_card_fault(0,
					&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CASCADE,
								  .on = NFCA_CARD_ON_SEL_RES,
								  .level = 3});
		}
		test_start();
		test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
		for (uint32_t i = 0; i < test_air_count(); i++) {
			struct st25r3916_emul_air_event ev = test_air(i);

			if (ev.kind == ST25R3916_EMUL_AIR_FIELD_ON) {
				last_sel3 = UINT32_MAX;
			} else if (ev.kind == ST25R3916_EMUL_AIR_FRAME) {
				zassert_equal(last_sel3, UINT32_MAX,
					      "lie %d: frame %02x sent after SEL_REQ CL3", lie,
					      ev.bytes[0]);
				if (test_cmd_of(&ev) == TEST_CMD_SEL_REQ && ev.bytes[0] == 0x97) {
					last_sel3 = i;
				}
			}
		}
		zassert_true(test_air_frames(0, TEST_CMD_SEL_REQ) >= 3, "level 3 not reached");
		test_stop();
		test_settle();
	}
}

/*
 * Device Activation of an asleep device that lies (activity_nfca.h,
 * nfcs_act_nfca_activate(): "Each SEL_RES must say not complete before the
 * last level and be Type 2 at the last"): "complete" at CL1 of a double-size
 * device, or a Type 4A platform at the last level. -EPROTO, the poll found
 * nothing, the next poll gives DISCOVERED again.
 */
DTEST(digital_errors, test_activation_lies)
{
	static const uint8_t a[] = {0x04, 0x11, 0x22, 0x35, 0x44, 0x55, 0x66};
	static const uint8_t b[] = {0x04, 0x11, 0x22, 0x34, 0x44, 0x55, 0x66};
	const struct nfca_card_fault lies[] = {
		{.flags = NFCA_CARD_FAULT_CASCADE, .on = NFCA_CARD_ON_SEL_RES, .level = 1},
		{.flags = NFCA_CARD_FAULT_SEL_XOR,
		 .on = NFCA_CARD_ON_SEL_RES,
		 .level = 2,
		 .sel_xor = NFCA_CARD_SEL_RES_T4A},
	};

	for (size_t i = 0; i < ARRAY_SIZE(lies); i++) {
		struct nfcs_backend_event evt;
		uint32_t mark;

		st25r3916_emul_listeners_clear(test_emul);
		test_card_add(0, a, 7, NFCA_CARD_SEL_RES_T2T);
		test_card_add(1, b, 7, NFCA_CARD_SEL_RES_T2T);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		test_card_fault(0, &lies[i]);
		zassert_ok(BE_API->select(&test_be, 0, test_cand_proto(&test_be, 0)));
		mark = test_air_count();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DEACTIVATED, "lie %u: event %d", i, evt.type);
		zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FIELD_OFF), 1, "lie %u", i);
		/* A device kept as Type 2 is not sent RATS (E0h, Digital 2.3 Table 54; ISO-DEP). */
		for (uint32_t k = mark; k < test_air_count(); k++) {
			struct st25r3916_emul_air_event ev = test_air(k);

			zassert_false(ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.tx_crc &&
					      ev.len == 2 && ev.bytes[0] == 0xE0,
				      "lie %u: RATS to a device found as Type 2", i);
		}
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "lie %u: next poll", i);
		test_stop();
		test_settle();
	}
}

/*
 * A single-size card whose NFCID1 starts with 88h (against Digital 2.3 Req
 * 6.7.2.5): its only level starts with CT but its SEL_RES says complete.
 * Never reported, and no cascade level 2 is asked for.
 */
DTEST(digital_errors, test_ct_on_last_level)
{
	static const uint8_t bad[] = {NFCS_DIG_NFCA_CT, 0x34, 0x56, 0x78};

	test_card_add(0, bad, 4, NFCA_CARD_SEL_RES_T2T);
	test_start();
	test_wait(K_MSEC(2 * TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_true(test_air_frames(0, TEST_CMD_SEL_REQ) >= 2, "resolved to its SEL_REQ");
	for (uint32_t i = 0; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		zassert_false(ev.kind == ST25R3916_EMUL_AIR_FRAME &&
				      ev.bytes[0] == NFCS_DIG_NFCA_SEL_CMD_CL2,
			      "a cascade level 2 frame after a complete SEL_RES");
	}
	test_expect_idle_power();
}

/*
 * The lying device and the others in the field. Found second, it is dropped
 * and the first one stays: ACTIVATED with it in the same poll. Found first,
 * the activity ends with no device: nothing that poll; at the next one both.
 */
DTEST(digital_errors, test_cascade_lie_among_others)
{
	static const uint8_t a[] = {0x11, 0x22, 0x33, 0x45};
	static const uint8_t b[] = {0x04, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77};
	const struct nfca_card_fault lie = {
		.flags = NFCA_CARD_FAULT_CASCADE, .on = NFCA_CARD_ON_SEL_RES, .level = 1};
	struct nfcs_backend_event evt;

	/* a (4 bytes, 11h) against b's CT 88h: bit 0 is 1 in 11h, so a is found first. */
	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(1, &lie);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, a, 4);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1);
	test_stop();
	test_settle();

	/* The same with the lie on a: the poll ends with no device. */
	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	test_card_add(0, a, 4, NFCA_CARD_SEL_RES_T2T);
	test_card_add(1, b, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(0, &lie);
	test_start();
	test_wait(K_MSEC(TEST_PERIOD_MS / 2), -EAGAIN);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2);
}

/*
 * nfcs_act_nfca_activate() with an asleep device whose NFCID1 length is not
 * 4, 7 or 10: -EINVAL, nothing sent (activity_nfca.h).
 */
DTEST(digital_errors, test_activate_bad_length)
{
	static const uint8_t lens[] = {0, 3, 5, 8, 11};
	struct nfcs_backend_event evt;
	atomic_t cancel = ATOMIC_INIT(0);

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	for (size_t i = 0; i < ARRAY_SIZE(lens); i++) {
		struct nfcs_act_nfca_device dev = {.nfcid1_len = lens[i], .asleep = true};
		uint32_t mark = test_air_count();

		memcpy(dev.nfcid1, id7, sizeof(id7));
		zassert_equal(nfcs_act_nfca_activate(test_rf, &cancel, &dev), -EINVAL, "length %u",
			      lens[i]);
		zassert_equal(test_air_events(mark, ST25R3916_EMUL_AIR_FRAME), 0,
			      "a frame was sent");
	}
}

/*
 * Where an answer counts from: the chip's timers start at the end of its
 * EoF, Digital 2.3 counts FDT_A,LISTEN from the end of the last pause; an
 * on-time answer starts S0 = FDT_A,LISTEN,MIN - offset after the timers
 * (1044 + p under reading 1, 916 + p under reading 2, whatever the last bit;
 * st25r3916_emul.h). A card answering @p early before FDT_A,LISTEN,MIN
 * starts S0 - early after them.
 */
static uint32_t on_time_start_fc(void)
{
	return DOC_FDT_LISTEN_0 - st25r3916_emul_eof_offset_fc(test_emul, 0);
}

/* A one-shot fault, and the card found in the first poll all the same. */
static void fault_found_at_once(const struct nfca_card_fault *f, const char *what)
{
	struct nfcs_backend_event evt;

	st25r3916_emul_listeners_clear(test_emul);
	st25r3916_emul_air_clear(test_emul);
	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_card_fault(0, f);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	zassert_equal(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON), 1, "%s: %u polls", what,
		      test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON));
	test_stop();
	k_sleep(K_USEC(NFCS_ACT_FIELD_OFF_US));
}

/*
 * The mask receive time is TEST_MASK_RX_FC, 768/fc, whatever the
 * last bit: a KNOWN DEPARTURE from Digital 2.3 Req 6.10.1.5 (digital_nfca.h).
 * To SENS_REQ, SDD_REQ and SEL_REQ, under the scenario's reading:
 * - an answer that starts 1/fc before the mask ends is not taken: no device
 *   in that poll, found in the next; so is one 500/fc early;
 * - one that starts as the mask ends is taken, as is one 129/fc before
 *   FDT_A,LISTEN,MIN, inside the window Req 6.10.1.5 would have ignored
 *   (1/fc inside it): the departure the header states.
 */
DTEST(digital_errors, test_answer_in_ignore_window)
{
	static const uint8_t on[] = {NFCA_CARD_ON_SENS_RES, NFCA_CARD_ON_SDD_RES,
				     NFCA_CARD_ON_SEL_RES};
	const uint32_t s0 = on_time_start_fc();
	const uint32_t hidden[] = {s0 - TEST_MASK_RX_FC + 1, 500};
	const uint32_t taken[] = {s0 - TEST_MASK_RX_FC, DOC_BD_FC + 1};

	TC_PRINT("reading %d: an on-time answer starts %u fc after the timers\n",
		 CONFIG_TEST_EOF_READING, s0);
	for (size_t k = 0; k < ARRAY_SIZE(on); k++) {
		for (size_t e = 0; e < ARRAY_SIZE(hidden); e++) {
			fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_EARLY,
								   .on = on[k],
								   .early_fc = hidden[e]},
					 "inside the mask");
		}
		for (size_t e = 0; e < ARRAY_SIZE(taken); e++) {
			fault_found_at_once(
				&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_EARLY,
							  .on = on[k],
							  .early_fc = taken[e]},
				"after the mask, before Req 6.10.1.5's window");
		}
	}
}

/*
 * The same for a Type 2 READ (Digital 2.3 Table 23, "All other Commands",
 * and Req 6.10.1.5 apply to every NFC-A poll frame): an answer starting 1/fc
 * before the mask ends is not taken (-ETIMEDOUT); one 129/fc before
 * FDT_A,LISTEN,MIN is (the stated departure); one on time is. The card stays
 * in ACTIVE_A after the missed answer, so the re-activation that follows a
 * Timeout Error (digital_backend.h, exchange(), Recovery) gets no answer and
 * the READ's own -ETIMEDOUT is returned; the card is in IDLE after it
 * (Activity 2.3 Req 6.6.1.5), and the next READ, unanswered, is recovered.
 */
DTEST(digital_errors, test_t2t_answer_in_ignore_window)
{
	uint8_t rx[16];
	struct nfcs_backend_event evt;

	test_card_add(0, id7, 7, NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id7, 7);
	test_card_fault(
		0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_EARLY,
					     .on = NFCA_CARD_ON_T2T,
					     .early_fc = on_time_start_fc() - TEST_MASK_RX_FC + 1});
	zassert_equal(test_read(0, rx, K_MSEC(100)), -ETIMEDOUT, "an answer inside the mask");
	test_card_fault(0, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_EARLY,
						     .on = NFCA_CARD_ON_T2T,
						     .early_fc = DOC_BD_FC + 1});
	zassert_ok(test_read(0, rx, K_MSEC(100)), "an answer after the mask");
	zassert_mem_equal(rx, &test_memory[0][0], 16);
	zassert_ok(test_read(0, rx, K_MSEC(100)));
}

/*
 * Four bit durations late to SENS_REQ, SDD_REQ or SEL_REQ: later than
 * FDT_A,LISTEN,MIN, a Timeout Error (Digital 2.3 Req 6.10.1.3). The answer
 * on time is taken (the second poll of each case). Under reading 2 of
 * st25r3916_emul.h, the margin digital_nfca.h states as a departure instead.
 */
DTEST(digital_errors, test_answer_four_bd_late)
{
	static const uint8_t on[] = {NFCA_CARD_ON_SENS_RES, NFCA_CARD_ON_SDD_RES,
				     NFCA_CARD_ON_SEL_RES};

	for (size_t k = 0; k < ARRAY_SIZE(on); k++) {
#if CONFIG_TEST_EOF_READING == 2
		/* The stated departure under reading 2: see late_by_header_margin(). */
		late_by_header_margin(on[k], 0);
#else
		fault_then_found(&(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_LATE,
							   .on = on[k],
							   .late_fc = 4 * DOC_BD_FC},
				 "4 bd late");
#endif
	}
}
