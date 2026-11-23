/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 5, 16.2.4 to 16.2.7 and B.9
 *          (Tables 75 to 77, 116); NFC Forum Activity 2.3 (2023-02-03) section 9.6.5
 */

/*
 * A failed exchange ends the ISO-DEP session (digital_isodep.h, Session):
 * once an exchange has returned
 * -ETIMEDOUT, -EBADMSG or -EPROTO after one of its frames went out, every
 * later exchange returns -EPROTO at once and sends nothing, until the target
 * is released and activated again. The three sequences that showed why: a
 * card that ignores an I-block with its own number (check_bn; Digital 2.3
 * section 16.2.4 neither allows nor forbids it) and retransmits as Req
 * 16.2.5.9 asks answered the next command with the previous command's
 * answer, and the reader took it as a success.
 * Here each is followed by release, a new activation and a working exchange
 * that gets its own answer.
 */

#include <string.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id4[] = {0x91, 0x92, 0x93, 0x94};

ZTEST_SUITE(digital_isodep_session, NULL, NULL, iso_before, iso_after, NULL);

static uint8_t rx[600];
static uint32_t mark;

static void fresh(void)
{
	(void)BE_API->stop(&test_be);
	st25r3916_emul_listeners_clear(test_emul);
	test_settle();
	st25r3916_emul_air_clear(test_emul);
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
}

static void activate(void)
{
	iso_activate_be(id4, sizeof(id4));
	mark = test_air_count();
}

/* The first byte of the reader's frames since the mark, in order. */
static void expect_reader_frames(const uint8_t *pcbs, uint32_t n)
{
	zassert_equal(iso_air_frames(mark), n, "%u reader frames, %u expected",
		      iso_air_frames(mark), n);
	for (uint32_t k = 0; k < n; k++) {
		struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, k));

		zassert_equal(ev.bytes[0], pcbs[k], "frame %u: PCB %02x, %02x expected", k,
			      ev.bytes[0], pcbs[k]);
	}
}

/*
 * SLEEP (one S(DESELECT), Activity 2.3 Req 9.6.5.1, even on an ended session),
 * the card leaves and comes back, and is activated again with a new RATS.
 */
static void release_sleep_and_rediscover(void)
{
	struct nfcs_backend_event evt;
	uint32_t m = test_air_count();
	uint32_t rats = iso_stats(0)->rats;
	uint32_t deselects = iso_stats(0)->deselects;

	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_SLEEP));
	zassert_equal(iso_deselects_on_air(m), 1, "S(DESELECT) once on release");
	zassert_equal(iso_air_frames(m), 1, "only S(DESELECT)");
	zassert_equal(iso_stats(0)->deselects, deselects + 1, "the card took it");
	iso_present(0, false);
	test_wait(K_MSEC(TEST_PERIOD_MS + TEST_PERIOD_MS / 2), -EAGAIN);
	iso_present(0, true);
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	iso_expect_activated(&evt, id4, sizeof(id4));
	zassert_equal(iso_stats(0)->rats, rats + 1, "activated again");
}

/* DROP (no frame), and the card found again at the next poll. */
static void release_drop_and_rediscover(void)
{
	struct nfcs_backend_event evt;
	uint32_t m = test_air_count();
	uint32_t rats = iso_stats(0)->rats;

	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	zassert_equal(iso_air_frames(m), 0, "a frame on DROP");
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	iso_expect_activated(&evt, id4, sizeof(id4));
	zassert_equal(iso_stats(0)->rats, rats + 1, "activated again");
}

/* A one-byte command that must come back as its own echo. */
static void expect_working(uint8_t b)
{
	size_t got = 0;

	memset(rx, 0, sizeof(rx));
	zassert_ok(iso_xchg(&b, 1, rx, sizeof(rx), &got, K_MSEC(500)), "the new session");
	zassert_equal(got, 1);
	zassert_equal(rx[0], b, "answer %02x: another command's answer", rx[0]);
}

/*
 * Sequence 1. The card checks block numbers (check_bn) and retransmits on
 * an R-block with its number (Req 16.2.5.9). The answer to command 1 is
 * lost four times: I(0), R(NAK)(0), R(NAK)(0), R(NAK)(0), each after the
 * full wait, then -ETIMEDOUT (Req 16.2.6.5; three R(NAK)s in all,
 * digital_isodep.h). Command 2 must not go out: the card would ignore I(0)
 * (its number is 0 now), take the timeout's R(NAK)(0) as asking for its
 * last block and send command 1's answer, a Valid I-block with the reader's
 * number.
 */
DTEST(digital_isodep_session, test_lost_answer_by_retries)
{
	const struct isodep_card_fault lost = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_SILENT, .count = 4};
	static const uint8_t pcbs[] = {0x02, 0xB2, 0xB2, 0xB2};

	fresh();
	iso_cfg[0].check_bn = true;
	activate();
	iso_fault(0, &lost);
	zassert_equal(iso_xchg((const uint8_t[]){0xC1}, 1, rx, sizeof(rx), NULL, K_SECONDS(2)),
		      -ETIMEDOUT);
	expect_reader_frames(pcbs, ARRAY_SIZE(pcbs));
	zassert_equal(iso_stats(0)->retransmits, 3, "the card resent its answer three times");
	zassert_equal(isodep_card_bn(&iso_cards[0].iso), 0, "the card is at I(0)'s number");
	iso_expect_dead(0);
	release_sleep_and_rediscover();
	expect_working(0xC2);
}

/*
 * Sequence 2. The exchange's timeout runs out while the card is in the
 * middle of its chained answer (5 blocks of 10 bytes, each 10 ms after the
 * reader's frame; a 25 ms timeout): -ETIMEDOUT with the card still holding
 * the rest of its chain (Req 16.2.5.11 continues it on the next R(ACK)).
 * A new command must not go out.
 */
DTEST(digital_isodep_session, test_timeout_inside_card_chain)
{
	fresh();
	iso_cfg[0].chunk = 10;
	iso_cfg[0].delay_fc = 10 * 13560;
	activate();
	iso_apps[0].len = 50;
	zassert_equal(iso_xchg((const uint8_t[]){0xD1}, 1, rx, sizeof(rx), NULL, K_MSEC(25)),
		      -ETIMEDOUT);
	zassert_equal(iso_stats(0)->commands, 1);
	zassert_true(iso_stats(0)->r_ack < 4, "the whole chain was read: %u R(ACK)s",
		     iso_stats(0)->r_ack);
	zassert_equal(test_air(iso_air_frame(mark, iso_air_frames(mark) - 1)).outcome,
		      ST25R3916_EMUL_AIR_RX, "the last wait was cut short");
	iso_expect_dead(0);
	iso_cfg[0].delay_fc = 0;
	release_sleep_and_rediscover();
	iso_apps[0].len = 50;
	{
		size_t got = 0;

		zassert_ok(iso_xchg((const uint8_t[]){0xD2}, 1, rx, sizeof(rx), &got, K_MSEC(500)));
		zassert_equal(got, 50);
		for (size_t i = 0; i < 50; i++) {
			zassert_equal(rx[i], iso_pattern(0, i));
		}
	}
}

/*
 * Sequence 3. As sequence 1, but the exchange ends by its timeout (1.5 times
 * the protocol's wait) before the retries are used up: I(0) and at most one
 * R(NAK)(0), each with the full wait (no wait is cut short), then
 * -ETIMEDOUT. Command 2 must not go out.
 */
DTEST(digital_isodep_session, test_lost_answer_by_timeout)
{
	const struct isodep_card_fault lost = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_SILENT, .count = 4};
	const uint32_t wait = TEST_ISO_WAIT_FC(DOC_FWT_FC(4));
	uint32_t frames;

	fresh();
	iso_cfg[0].check_bn = true;
	activate();
	iso_fault(0, &lost);
	zassert_equal(iso_xchg((const uint8_t[]){0xE1}, 1, rx, sizeof(rx), NULL,
			       K_USEC(iso_fc_us_ceil(wait + wait / 2))),
		      -ETIMEDOUT);
	frames = iso_air_frames(mark);
	zassert_true(frames >= 1 && frames <= 2, "%u frames: not ended by the timeout", frames);
	for (uint32_t k = 0; k < frames; k++) {
		struct st25r3916_emul_air_event ev = test_air(iso_air_frame(mark, k));

		zassert_equal(ev.bytes[0], k == 0 ? 0x02 : 0xB2);
		zassert_equal(ev.nrt_fc, iso_chip_nrt(wait), "frame %u: wait cut to %u fc", k,
			      ev.nrt_fc);
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE);
	}
	iso_expect_dead(0);
	release_drop_and_rediscover();
	expect_working(0xE2);
}

/* -EBADMSG after the retries (Req 16.2.6.3; three R(NAK)s) ends the session too. */
DTEST(digital_isodep_session, test_dead_after_transmission_errors)
{
	const struct isodep_card_fault crc = {
		.on = ISODEP_CARD_ON_BLOCK, .flags = ISODEP_CARD_F_CRC, .count = 4};

	fresh();
	activate();
	iso_fault(0, &crc);
	zassert_equal(iso_xchg((const uint8_t[]){0xF1}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)),
		      -EBADMSG);
	iso_expect_dead(0);
	release_drop_and_rediscover();
	expect_working(0xF2);
}

/*
 * An exchange refused before any frame went out does not end the session
 * (digital_isodep.h, Session): NFCS_XFER_NO_RX (-EINVAL) and a command
 * longer than NFCS_DIG_ISODEP_MAX_XFER (-EMSGSIZE), the checks of
 * nfcs_dig_isodep_exchange(). Nothing on air, and the next exchange works
 * with I(0). The arguments nfcs_xfer_check() refuses never reach the
 * backend (digital_isodep.h: "already checked"); test_isodep_stack.c makes
 * them through the public API.
 */
DTEST(digital_isodep_session, test_refused_exchanges_keep_session)
{
	static uint8_t big[NFCS_DIG_ISODEP_MAX_XFER + 1];
	const struct {
		const char *what;
		struct nfcs_xfer x;
		int code;
	} cases[] = {
		{"NFCS_XFER_NO_RX",
		 {.tx = big,
		  .tx_len = 1,
		  .rx = rx,
		  .rx_cap = 4,
		  .flags = NFCS_XFER_NO_RX,
		  .timeout = K_MSEC(50)},
		 -EINVAL},
		{"513 bytes",
		 {.tx = big, .tx_len = sizeof(big), .rx = rx, .rx_cap = 4, .timeout = K_MSEC(50)},
		 -EMSGSIZE},
	};
	uint32_t from;

	fresh();
	activate();
	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		struct nfcs_xfer x = cases[k].x;

		zassert_equal(BE_API->exchange(&test_be, &x), cases[k].code, "%s", cases[k].what);
	}
	zassert_equal(iso_air_frames(mark), 0, "a frame for a refused exchange");
	from = iso_log_count(0);
	expect_working(0x3C);
	zassert_equal(iso_log_at(0, from)->bytes[0], 0x02, "the first block is I(0)");
}

/*
 * -EMSGSIZE after an answer over rx_cap was drained (the chain followed to
 * its end) leaves the session usable (digital_isodep.h, Session); so does an
 * exchange that
 * succeeded.
 */
DTEST(digital_isodep_session, test_drained_answer_keeps_session)
{
	fresh();
	iso_cfg[0].chunk = 20;
	activate();
	iso_apps[0].len = 60;
	zassert_equal(iso_xchg((const uint8_t[]){1}, 1, rx, 30, NULL, K_SECONDS(1)), -EMSGSIZE);
	iso_apps[0].len = ISO_APP_ECHO;
	expect_working(0x4D);
	expect_working(0x4E);
}

/*
 * The session ends whatever made the exchange fail once a frame went out;
 * a release with SLEEP of such a session still sends S(DESELECT) once, even
 * when the card is in the middle of its chain (Req 16.2.7.2: the card
 * answers S(DESELECT) in any state). The chip's -EIO is not a session end
 * but a chip fault: only stop() follows (digital_backend.h).
 */
DTEST(digital_isodep_session, test_sleep_of_dead_session_mid_chain)
{
	fresh();
	iso_cfg[0].chunk = 10;
	activate();
	iso_apps[0].len = 50;
	{
		const struct isodep_card_fault silent = {.on = ISODEP_CARD_ON_BLOCK,
							 .flags = ISODEP_CARD_F_SILENT,
							 .skip = 1,
							 .count = 4};

		iso_fault(0, &silent);
	}
	zassert_equal(
		iso_xchg((const uint8_t[]){0x61}, 1, rx, sizeof(rx), NULL, K_SECONDS(1)),
		-ETIMEDOUT,
		"the R(ACK) and three more without an answer, Req 16.2.6.8 (digital_isodep.h)");
	iso_expect_dead(0);
	release_sleep_and_rediscover();
	iso_apps[0].len = ISO_APP_ECHO;
	expect_working(0x62);
}
