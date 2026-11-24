/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2.3 (Symbols 22 to 24), 9.3.5
 *          (Figure 9); NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 to 7.9, 15.6,
 *          15.8, Appendix B.3
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "activity_nfcb.h"
#include "common.h"

static struct nfcb_card c1, c2, c3;
static struct nfcs_act_nfcb_pace pace;
static struct nfcs_act_nfcb_dev devs[4];

static void before(void *f)
{
	bf_before(f);
	zassert_ok(nfcs_act_nfcb_mode(&bf_radio));
	zassert_ok(nfcs_rf_field(&bf_radio, true));
	nfcs_act_nfcb_pace_init(&pace);
	memset(devs, 0, sizeof(devs));
}

ZTEST_SUITE(nfcb_poll, NULL, NULL, before, bf_after, NULL);

static const struct bf_sent *sent(size_t i)
{
	const struct bf_sent *s = bf_field_sent(i);

	zassert_not_null(s, "frame %zu", i);
	return s;
}

static void expect_tx(size_t i, const uint8_t *tx, size_t len, uint32_t fwt_fc)
{
	const struct bf_sent *s = sent(i);

	zassert_equal(s->tech, NFCS_TECH_B);
	zassert_equal(s->rate, NFCS_BITRATE_106);
	zassert_equal(s->len, len, "frame %zu: %zu bytes", i, s->len);
	zassert_mem_equal(s->tx, tx, len, "frame %zu", i);
	zassert_equal(s->fwt_fc, fwt_fc, "frame %zu: fwt %u", i, s->fwt_fc);
}

ZTEST(nfcb_poll, test_detect_nothing)
{
	bool found = true;

	zassert_ok(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found));
	zassert_false(found);
	zassert_equal(bf_field_sent_count(), 1U);
	expect_tx(0U, (uint8_t[]){0x05, 0x00, 0x00}, 3U, 7680U);
}

ZTEST(nfcb_poll, test_detect_one_and_two)
{
	bool found = false;

	bf_card_b(&c1, 0x01U, 0U);
	bf_field_add(&c1.base);
	zassert_ok(nfcs_act_nfcb_detect(&bf_radio, &pace, true, &found));
	zassert_true(found);
	expect_tx(0U, (uint8_t[]){0x05, 0x00, 0x10}, 3U, 7680U);

	/* Two in slot 1: one damaged answer, still FOUND_B. */
	bf_card_b(&c2, 0x02U, 0U);
	bf_field_add(&c2.base);
	found = false;
	zassert_ok(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found));
	zassert_true(found);
}

ZTEST(nfcb_poll, test_detect_radio_error)
{
	bool found;

	bf_field_fault(BF_FAULT_EIO, 1U);
	zassert_equal(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found), -EIO);
}

/* Symbols 1 to 3, 5 to 7, 9, 11 to 13: one Valid answer, the device stays READY_B_DECL. */
ZTEST(nfcb_poll, test_resolve_one)
{
	size_t n = 9U;
	bool pend = true;

	bf_card_b(&c1, 0x01U, 5U);
	bf_field_add(&c1.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 1U);
	zassert_false(pend);
	zassert_equal(devs[0].res.nfcid0[0], 0x01U);
	zassert_false(devs[0].asleep);
	zassert_equal(c1.state, NFCB_CARD_READY_DECL);
	zassert_equal(bf_field_sent_count(), 1U);
	expect_tx(0U, (uint8_t[]){0x05, 0x00, 0x08}, 3U, 7680U);
}

ZTEST(nfcb_poll, test_resolve_nothing)
{
	size_t n = 9U;
	bool pend = true;

	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 0U);
	zassert_false(pend);
}

/*
 * Two in slot 1 of N = 1; N raised to 2 (Symbol 19); slot 1 then slot 2 by
 * SLOT_MARKER (Symbol 25); the first put to sleep when the second is found
 * (Symbol 10).
 */
ZTEST(nfcb_poll, test_resolve_two_by_slots)
{
	size_t n = 0U;
	bool pend = true;

	bf_card_b(&c1, 0x01U, 0U);
	bf_card_b(&c2, 0x02U, 1U);
	bf_field_add(&c1.base);
	bf_field_add(&c2.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 2U);
	zassert_false(pend);
	zassert_equal(devs[0].res.nfcid0[0], 0x01U);
	zassert_true(devs[0].asleep);
	zassert_equal(devs[1].res.nfcid0[0], 0x02U);
	zassert_false(devs[1].asleep);
	zassert_equal(c1.state, NFCB_CARD_HALT);
	zassert_equal(c2.state, NFCB_CARD_READY_DECL);

	zassert_equal(bf_field_sent_count(), 4U);
	expect_tx(0U, (uint8_t[]){0x05, 0x00, 0x08}, 3U, 7680U);
	expect_tx(1U, (uint8_t[]){0x05, 0x00, 0x01}, 3U, 7680U);
	expect_tx(2U, (uint8_t[]){0x15}, 1U, 7680U);
	expect_tx(3U, (uint8_t[]){0x50, 0x01, 0x11, 0x22, 0x33}, 5U, (4096U << 4) + 49152U);
}

/* CON_DEVICES_LIMIT_B = 1 ends after the first device (Symbol 13). */
ZTEST(nfcb_poll, test_resolve_limit_one)
{
	size_t n = 0U;
	bool pend = false;

	bf_card_b(&c1, 0x01U, 0U);
	bf_card_b(&c2, 0x02U, 1U);
	bf_field_add(&c1.base);
	bf_field_add(&c2.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 1U, devs, 4U, &n, &pend));
	zassert_equal(n, 1U);
	zassert_equal(c1.state, NFCB_CARD_READY_DECL);
	zassert_equal(c2.state, NFCB_CARD_READY_REQ);
	zassert_equal(bf_field_sent_count(), 2U);
}

/* CON_DEVICES_LIMIT_B = 0: collision detection only (Symbol 4, Symbol 24). */
ZTEST(nfcb_poll, test_resolve_detection_only)
{
	size_t n = 9U;
	bool pend = false;

	bf_card_b(&c1, 0x01U, 0U);
	bf_card_b(&c2, 0x02U, 0U);
	bf_field_add(&c1.base);
	bf_field_add(&c2.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 0U, devs, 4U, &n, &pend));
	zassert_equal(n, 0U);
	zassert_true(pend);
	zassert_equal(bf_field_sent_count(), 1U);
}

/* Two that always pick the same slot: N goes up to 16, then the activity gives up (Symbol 18). */
ZTEST(nfcb_poll, test_resolve_gives_up_at_16)
{
	size_t n = 9U;
	bool pend = false;
	size_t markers = 0U;

	bf_card_b(&c1, 0x01U, 0U);
	bf_card_b(&c2, 0x02U, 16U);
	bf_field_add(&c1.base);
	bf_field_add(&c2.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 0U);
	zassert_true(pend);
	/* ALLB_REQ, then SENSB_REQ with NI 1 to 4, each followed by its SLOT_MARKERs. */
	zassert_equal(sent(1U)->tx[2], 0x01U);
	zassert_equal(sent(bf_field_sent_count() - 16U)->tx[2], 0x04U);
	for (size_t i = 0U; i < bf_field_sent_count(); i++) {
		markers += (sent(i)->len == 1U) ? 1U : 0U;
	}
	zassert_equal(markers, 1U + 3U + 7U + 15U);
	zassert_equal(bf_field_sent_count(), 1U + 4U + markers);
}

/*
 * A device that ignores SLPB_REQ answers again in the next round; it is not
 * stored twice. Three devices: picks 0, 1, 3 collide in slot 2 of N = 2
 * and are told apart with N = 4.
 */
ZTEST(nfcb_poll, test_resolve_awake_device_not_stored_twice)
{
	size_t n = 0U;
	bool pend = true;

	bf_card_b(&c1, 0x01U, 0U);
	c1.no_sleep = true;
	bf_card_b(&c2, 0x02U, 1U);
	bf_card_b(&c3, 0x03U, 3U);
	bf_field_add(&c1.base);
	bf_field_add(&c2.base);
	bf_field_add(&c3.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 3U);
	zassert_false(pend);
	zassert_equal(devs[0].res.nfcid0[0], 0x01U);
	zassert_false(devs[0].asleep, "SLPB_REQ not answered");
	zassert_equal(devs[1].res.nfcid0[0], 0x02U);
	zassert_true(devs[1].asleep);
	zassert_equal(devs[2].res.nfcid0[0], 0x03U);
	zassert_equal(c3.state, NFCB_CARD_READY_DECL);
}

/* A damaged lone answer is a collision, and a radio error ends the activity. */
ZTEST(nfcb_poll, test_resolve_damage_and_errors)
{
	size_t n = 9U;
	bool pend = false;

	bf_card_b(&c1, 0x01U, 0U);
	bf_field_add(&c1.base);
	bf_field_fault(BF_FAULT_CRC, 1U);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 0U, devs, 4U, &n, &pend));
	zassert_true(pend);

	/* Damaged, then resolved in the next round. */
	bf_field_fault(BF_FAULT_ODD_BITS, 1U);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 1U);
	zassert_false(pend);

	bf_field_fault_raw((uint8_t[]){0x50, 1, 2, 3}, 4U);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 0U, devs, 4U, &n, &pend));
	zassert_true(pend, "a SENSB_RES of 4 bytes is not Valid");

	bf_field_fault(BF_FAULT_EIO, 1U);
	zassert_equal(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend),
		      -EIO);
}

/* The extended SENSB_RES only when PARAM b5 asked (Reqs 7.6.1.10, 7.6.1.11). */
ZTEST(nfcb_poll, test_resolve_extended)
{
	size_t n = 0U;
	bool pend;

	bf_card_b(&c1, 0x01U, 0U);
	c1.ext = true;
	bf_field_add(&c1.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, true, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 1U);
	zassert_true(devs[0].res.ext);
	zassert_equal(devs[0].res.sfgi, 2U);
	zassert_equal(sent(0U)->tx[2], 0x18U);
}

static void resolve_one(struct nfcb_card *card)
{
	size_t n = 0U;
	bool pend;

	bf_field_add(&card->base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, card->ext, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 1U);
}

/* Table 65 to 73, Req 15.6.2.3. */
ZTEST(nfcb_poll, test_activate)
{
	struct nfcs_act_nfcb_active a;
	size_t before;

	bf_card_b(&c1, 0x01U, 0U);
	c1.mbli = 3U;
	resolve_one(&c1);
	before = bf_field_sent_count();
	zassert_ok(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 2U, &a));
	expect_tx(before, (uint8_t[]){0x1D, 0x01, 0x11, 0x22, 0x33, 0x00, 0x08, 0x01, 0x02}, 9U,
		  (4096U << 4) + 49152U);
	zassert_equal(c1.state, NFCB_CARD_ACTIVE);
	zassert_equal(c1.did, 2U);
	zassert_equal(a.did, 2U);
	zassert_equal(a.mbli, 3U);
	zassert_equal(a.fsc, 256U);
	zassert_equal(a.fwt_fc, (4096U << 4) + 49152U);
	zassert_equal(a.guard_fc, 6780U);
}

/*
 * The device keeps its SENSB_RES from byte 2 on, as received (the form of NCI 2.0 Table 70),
 * 11 bytes, or 12 with the extended byte (Digital 2.3 Table 28).
 */
ZTEST(nfcb_poll, test_resolve_keeps_the_sensb_res_as_received)
{
	static const uint8_t plain[] = {0x01, 0x11, 0x22, 0x33, 0, 0, 0, 0, 0x00, 0x81, 0x41};
	size_t n = 0U;
	bool pend;

	bf_card_b(&c1, 0x01U, 0U);
	bf_field_add(&c1.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 1U);
	zassert_equal(devs[0].sensb_res_len, sizeof(plain));
	zassert_mem_equal(devs[0].sensb_res, plain, sizeof(plain));

	bf_field_reset();
	zassert_ok(nfcs_rf_claim(&bf_radio));
	zassert_ok(nfcs_act_nfcb_mode(&bf_radio));
	zassert_ok(nfcs_rf_field(&bf_radio, true));
	bf_card_b(&c2, 0x02U, 0U);
	c2.ext = true;
	bf_field_add(&c2.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, true, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 1U);
	zassert_equal(devs[0].sensb_res_len, sizeof(plain) + 1U);
	zassert_equal(devs[0].sensb_res[0], 0x02U);
	zassert_equal(devs[0].sensb_res[sizeof(plain)], 0x20U);
}

/* The ATTRIB Response is kept as received (Digital 2.3 Table 73). */
ZTEST(nfcb_poll, test_activate_keeps_the_attrib_response)
{
	struct nfcs_act_nfcb_active a;

	bf_card_b(&c1, 0x01U, 0U);
	c1.mbli = 3U;
	resolve_one(&c1);
	zassert_ok(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 2U, &a));
	zassert_equal(a.res_len, 1U);
	zassert_equal(a.res[0], 0x32U);
}

/*
 * Two cards: the first is asleep once the second answered. Choosing it sends ALLB_REQ with N = 1
 * (Activity 2.3 section 9.4.5, Symbol 1), which wakes it, then ATTRIB with its NFCID0 (Symbol 4);
 * the second, also in READY_B_DECL, ignores the ATTRIB.
 */
ZTEST(nfcb_poll, test_activate_the_first_of_two_wakes_it)
{
	struct nfcs_act_nfcb_active a;
	size_t n = 0U;
	bool pend;
	size_t before;

	bf_card_b(&c1, 0x01U, 0U);
	bf_card_b(&c2, 0x02U, 1U);
	bf_field_add(&c1.base);
	bf_field_add(&c2.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 2U);
	zassert_true(devs[0].asleep);
	zassert_equal(c1.state, NFCB_CARD_HALT);

	before = bf_field_sent_count();
	zassert_ok(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 0U, &a));
	zassert_equal(bf_field_sent_count(), before + 2U);
	expect_tx(before, (uint8_t[]){0x05, 0x00, 0x08}, 3U, 7680U);
	expect_tx(before + 1U, (uint8_t[]){0x1D, 0x01, 0x11, 0x22, 0x33, 0x00, 0x08, 0x01, 0x00},
		  9U, (4096U << 4) + 49152U);
	zassert_equal(c1.state, NFCB_CARD_ACTIVE);
	zassert_equal(c2.state, NFCB_CARD_READY_DECL);
	zassert_equal(c2.attribs, 0U);
}

/* The second, left in READY_B_DECL by the resolution, is activated with ATTRIB alone. */
ZTEST(nfcb_poll, test_activate_the_last_of_two_needs_no_wake)
{
	struct nfcs_act_nfcb_active a;
	size_t n = 0U;
	bool pend;
	size_t before;

	bf_card_b(&c1, 0x01U, 0U);
	bf_card_b(&c2, 0x02U, 1U);
	bf_field_add(&c1.base);
	bf_field_add(&c2.base);
	zassert_ok(nfcs_act_nfcb_resolve(&bf_radio, &pace, false, 4U, devs, 4U, &n, &pend));
	zassert_equal(n, 2U);
	before = bf_field_sent_count();
	zassert_ok(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[1], 8U, 0U, &a));
	zassert_equal(bf_field_sent_count(), before + 1U);
	zassert_equal(c2.state, NFCB_CARD_ACTIVE);
	zassert_equal(c1.state, NFCB_CARD_HALT);
}

/* After an extended SENSB_RES: FWTT4BT,ACTIVATION and SFGT (Reqs 15.8.2.1, 15.8.3.1). */
ZTEST(nfcb_poll, test_activate_extended)
{
	struct nfcs_act_nfcb_active a;

	bf_card_b(&c1, 0x01U, 0U);
	c1.ext = true;
	c1.proto[3] = 0x10U;
	resolve_one(&c1);
	zassert_ok(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 0U, &a));
	zassert_equal(sent(bf_field_sent_count() - 1U)->fwt_fc, 71680U + 49152U);
	zassert_equal(a.guard_fc, (4096U << 1) + (384U << 1));
}

ZTEST(nfcb_poll, test_activate_refusals)
{
	struct nfcs_act_nfcb_active a;
	size_t before;

	bf_card_b(&c1, 0x01U, 0U);
	c1.proto[1] = 0x80U; /* not Type 4B */
	resolve_one(&c1);
	before = bf_field_sent_count();
	zassert_equal(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 0U, &a), -ENOTSUP);
	devs[0].res.t4b = true;
	zassert_equal(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 7U, 0U, &a), -EINVAL);
	zassert_equal(bf_field_sent_count(), before, "nothing sent");
}

ZTEST(nfcb_poll, test_activate_bad_answers)
{
	struct nfcs_act_nfcb_active a;

	bf_card_b(&c1, 0x01U, 0U);
	c1.wrong_did = true;
	resolve_one(&c1);
	zassert_equal(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 4U, &a), -EPROTO);

	bf_field_reset();
	zassert_ok(nfcs_rf_claim(&bf_radio));
	zassert_ok(nfcs_act_nfcb_mode(&bf_radio));
	zassert_ok(nfcs_rf_field(&bf_radio, true));
	bf_card_b(&c2, 0x02U, 0U);
	c2.no_attrib = true;
	resolve_one(&c2);
	zassert_equal(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 0U, &a), -ETIMEDOUT);
	zassert_equal(c2.attribs, 1U, "sent once");

	c2.no_attrib = false;
	bf_field_fault(BF_FAULT_CRC, 1U);
	zassert_equal(nfcs_act_nfcb_activate(&bf_radio, &pace, &devs[0], 8U, 0U, &a), -EBADMSG);
}

/* Section 7.8; a card that does not answer is reported. */
ZTEST(nfcb_poll, test_sleep)
{
	bf_card_b(&c1, 0x01U, 0U);
	resolve_one(&c1);
	zassert_ok(nfcs_act_nfcb_sleep(&bf_radio, &pace, &devs[0]));
	zassert_true(devs[0].asleep);
	zassert_equal(c1.state, NFCB_CARD_HALT);
	zassert_equal(nfcs_act_nfcb_sleep(&bf_radio, &pace, &devs[0]), -ETIMEDOUT);
	zassert_false(devs[0].asleep);
	bf_field_fault_raw((uint8_t[]){0x01}, 1U);
	zassert_equal(nfcs_act_nfcb_sleep(&bf_radio, &pace, &devs[0]), -EPROTO);
}

/* FDTB,PP,MIN between two requests (Req 7.9.2.1). */
ZTEST(nfcb_poll, test_pacing)
{
	bool found;
	int64_t t0;

	zassert_ok(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found));
	t0 = k_uptime_get();
	zassert_ok(nfcs_act_nfcb_detect(&bf_radio, &pace, false, &found));
	zassert_true(k_uptime_get() - t0 >= 5, "at least 5.1 ms between requests");
}
