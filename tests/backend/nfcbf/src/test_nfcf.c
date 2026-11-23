/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2.3 (Symbols 28 to 30), 9.3.6;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.4, 8.6 (Tables 42 to 46),
 *          8.7.1, Appendix B.4
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "activity_nfcf.h"
#include "common.h"

static struct nfcf_card f1, f2;
static struct nfcs_dig_nfcf_sensf gre[NFCS_ACT_NFCF_GRE_MAX];
static struct nfcs_dig_nfcf_sensf devs[4];

ZTEST_SUITE(nfcf_pure, NULL, NULL, NULL, NULL, NULL);

/* Table 42 with LEN first (section 8.4). */
ZTEST(nfcf_pure, test_req_bytes)
{
	uint8_t b[6];

	zassert_equal(nfcs_dig_nfcf_req(b, 0xFFFFU, 0x00U, 0x03U), 6U);
	zassert_mem_equal(b, ((uint8_t[]){0x06, 0x00, 0xFF, 0xFF, 0x00, 0x03}), 6);
	zassert_equal(nfcs_dig_nfcf_req(b, 0x12FCU, 0x01U, 0x0FU), 6U);
	zassert_mem_equal(b, ((uint8_t[]){0x06, 0x00, 0x12, 0xFC, 0x01, 0x0F}), 6);
	zassert_equal(nfcs_dig_nfcf_req(b, 0xFFFFU, 0x03U, 0x00U), 0U, "RC RFU (Table 43)");
	zassert_equal(nfcs_dig_nfcf_req(b, 0xFFFFU, 0x00U, 0x02U), 0U, "TSN RFU (Table 44)");
}

ZTEST(nfcf_pure, test_sensf_parse)
{
	struct nfcs_dig_nfcf_sensf r;
	uint8_t b[20] = {18,   0x01, 0x01, 0xFE, 3,    4,    5,    6,    7,    8,
			 0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0x12, 0xFC};

	zassert_ok(nfcs_dig_nfcf_sensf_parse(b, 18U, 0x00U, &r));
	zassert_mem_equal(r.nfcid2, &b[2], 8);
	zassert_mem_equal(r.pad, &b[10], 8);
	zassert_true(r.nfc_dep);
	zassert_false(r.has_rd);

	b[0] = 20U;
	zassert_equal(nfcs_dig_nfcf_sensf_parse(b, 20U, 0x00U, &r), -EPROTO, "Req 8.6.2.14");
	zassert_ok(nfcs_dig_nfcf_sensf_parse(b, 20U, 0x01U, &r));
	zassert_true(r.has_rd);
	zassert_equal(r.rd[0], 0x12U);
	zassert_equal(r.rd[1], 0xFCU);

	zassert_equal(nfcs_dig_nfcf_sensf_parse(b, 18U, 0x01U, &r), -EPROTO, "LEN 20, 18 bytes");
	b[0] = 18U;
	b[1] = 0x02U;
	zassert_equal(nfcs_dig_nfcf_sensf_parse(b, 18U, 0x00U, &r), -EPROTO, "code 01h");
	b[1] = 0x01U;
	b[3] = 0x00U;
	zassert_ok(nfcs_dig_nfcf_sensf_parse(b, 18U, 0x00U, &r));
	zassert_false(r.nfc_dep);
	b[0] = 19U;
	zassert_equal(nfcs_dig_nfcf_sensf_parse(b, 19U, 0x00U, &r), -EPROTO);
}

/* TDELAY + TSN x TTIMESLOT + TR1F (48 bd). */
ZTEST(nfcf_pure, test_fwt)
{
	zassert_equal(nfcs_dig_nfcf_sensf_fwt_fc(0x03U, 64U), 32768U + 3U * 16384U + 48U * 64U);
	zassert_equal(nfcs_dig_nfcf_sensf_fwt_fc(0x0FU, 32U), 32768U + 15U * 16384U + 48U * 32U);
}

static void before(void *f)
{
	bf_before(f);
	memset(gre, 0, sizeof(gre));
	memset(devs, 0, sizeof(devs));
}

ZTEST_SUITE(nfcf_poll, NULL, NULL, before, bf_after, NULL);

static void start(enum nfcs_bitrate rate)
{
	zassert_ok(nfcs_act_nfcf_mode(&bf_radio, rate));
	zassert_ok(nfcs_rf_field(&bf_radio, true));
}

ZTEST(nfcf_poll, test_mode)
{
	zassert_equal(nfcs_act_nfcf_mode(&bf_radio, NFCS_BITRATE_106), -EINVAL);
	zassert_ok(nfcs_act_nfcf_mode(&bf_radio, NFCS_BITRATE_424));
}

ZTEST(nfcf_poll, test_detect_nothing)
{
	size_t n = 9U;
	bool found = true;
	const struct bf_sent *s;

	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found));
	zassert_false(found);
	zassert_equal(n, 0U);
	s = bf_field_sent(0U);
	zassert_not_null(s);
	zassert_equal(s->tech, NFCS_TECH_F);
	zassert_equal(s->rate, NFCS_BITRATE_212);
	zassert_mem_equal(s->tx, ((uint8_t[]){0x06, 0x00, 0xFF, 0xFF, 0x00, 0x03}), 6);
	zassert_equal(s->fwt_fc, nfcs_dig_nfcf_sensf_fwt_fc(0x03U, 64U));
}

ZTEST(nfcf_poll, test_detect_one)
{
	size_t n = 0U;
	bool found = false;

	bf_card_f(&f1, 0x01U, 2U);
	bf_field_add(&f1.base);
	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found));
	zassert_true(found);
	zassert_equal(n, 1U);
	zassert_equal(gre[0].nfcid2[7], 0x01U);
	zassert_false(gre[0].nfc_dep);
}

/* A card that accepts only fc/64 (Req 8.6.1.4) is not found at fc/32. */
ZTEST(nfcf_poll, test_detect_rates)
{
	size_t n = 0U;
	bool found = true;

	bf_card_f(&f1, 0x01U, 0U);
	bf_field_add(&f1.base);
	start(NFCS_BITRATE_424);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_424, gre, &n, &found));
	zassert_false(found);
	f1.at_424 = true;
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_424, gre, &n, &found));
	zassert_true(found);
	zassert_equal(bf_field_sent(1U)->fwt_fc, nfcs_dig_nfcf_sensf_fwt_fc(0x03U, 32U));
}

/* KNOWN LIMIT: of two answers in different slots only the earliest is received. */
ZTEST(nfcf_poll, test_detect_two_slots_earliest_only)
{
	size_t n = 0U;
	bool found = false;

	bf_card_f(&f1, 0x01U, 3U);
	bf_card_f(&f2, 0x02U, 1U);
	bf_field_add(&f1.base);
	bf_field_add(&f2.base);
	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found));
	zassert_equal(n, 1U);
	zassert_equal(gre[0].nfcid2[7], 0x02U);
}

/* Two in the same slot: FOUND_F, no Valid answer. */
ZTEST(nfcf_poll, test_detect_same_slot)
{
	size_t n = 9U;
	bool found = false;

	bf_card_f(&f1, 0x01U, 1U);
	bf_card_f(&f2, 0x02U, 1U);
	bf_field_add(&f1.base);
	bf_field_add(&f2.base);
	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found));
	zassert_true(found);
	zassert_equal(n, 0U);
}

ZTEST(nfcf_poll, test_detect_damage_and_errors)
{
	size_t n = 9U;
	bool found;

	bf_card_f(&f1, 0x01U, 0U);
	bf_field_add(&f1.base);
	start(NFCS_BITRATE_212);
	bf_field_fault(BF_FAULT_CRC, 1U);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found));
	zassert_true(found);
	zassert_equal(n, 0U);
	bf_field_fault_raw((uint8_t[]){5, 0x01, 1, 2, 3}, 5U);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found));
	zassert_equal(n, 0U, "too short");
	bf_field_fault(BF_FAULT_EIO, 1U);
	zassert_equal(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found), -EIO);
}

/* Symbol 2: enough devices from detection, nothing sent. */
ZTEST(nfcf_poll, test_resolve_enough)
{
	size_t n = 0U;
	bool pend = true;

	bf_card_f(&f1, 0x01U, 0U);
	memcpy(gre[0].nfcid2, f1.nfcid2, 8);
	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_resolve(&bf_radio, NFCS_BITRATE_212, 1U, gre, 1U, devs, 4U, &n,
					 &pend));
	zassert_equal(n, 1U);
	zassert_false(pend);
	zassert_equal(bf_field_sent_count(), 0U);
}

/* Symbols 3 and 4 with TSN 0Fh; the device of detection is not stored twice. */
ZTEST(nfcf_poll, test_resolve_type3)
{
	size_t n = 0U;
	size_t n_gre = 0U;
	bool found;
	bool pend = true;
	const struct bf_sent *s;

	bf_card_f(&f1, 0x01U, 0U);
	bf_field_add(&f1.base);
	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n_gre, &found));
	zassert_ok(nfcs_act_nfcf_resolve(&bf_radio, NFCS_BITRATE_212, 4U, gre, n_gre, devs, 4U, &n,
					 &pend));
	zassert_equal(n, 1U);
	zassert_false(pend);
	zassert_equal(bf_field_sent_count(), 2U);
	s = bf_field_sent(1U);
	zassert_mem_equal(s->tx, ((uint8_t[]){0x06, 0x00, 0xFF, 0xFF, 0x00, 0x0F}), 6);
	zassert_equal(s->fwt_fc, nfcs_dig_nfcf_sensf_fwt_fc(0x0FU, 64U));
}

/* Symbols 5 to 7: an NFC-DEP answer brings a SENSF_REQ with RC 01h, answered by a Type 3 card. */
ZTEST(nfcf_poll, test_resolve_nfc_dep_then_rc1)
{
	size_t n = 0U;
	bool pend = true;
	const struct bf_sent *s;

	bf_card_f(&f1, 0x01U, 0U);
	f1.nfcid2[0] = 0x01U;
	f1.nfc_dep = true;
	bf_card_f(&f2, 0x02U, 5U);
	bf_field_add(&f1.base);
	bf_field_add(&f2.base);
	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_resolve(&bf_radio, NFCS_BITRATE_212, 4U, gre, 0U, devs, 4U, &n,
					 &pend));
	zassert_equal(n, 2U);
	zassert_true(devs[0].nfc_dep);
	zassert_equal(devs[1].nfcid2[7], 0x02U);
	zassert_true(devs[1].has_rd, "RD with RC 01h (Req 8.6.2.17)");
	zassert_equal(devs[1].rd[0], 0x12U);
	s = bf_field_sent(1U);
	zassert_mem_equal(s->tx, ((uint8_t[]){0x06, 0x00, 0xFF, 0xFF, 0x01, 0x0F}), 6);
}

ZTEST(nfcf_poll, test_resolve_collision_and_error)
{
	size_t n = 9U;
	bool pend = false;

	bf_card_f(&f1, 0x01U, 4U);
	bf_card_f(&f2, 0x02U, 4U);
	bf_field_add(&f1.base);
	bf_field_add(&f2.base);
	start(NFCS_BITRATE_212);
	zassert_ok(nfcs_act_nfcf_resolve(&bf_radio, NFCS_BITRATE_212, 4U, gre, 0U, devs, 4U, &n,
					 &pend));
	zassert_equal(n, 0U);
	zassert_true(pend);
	bf_field_fault(BF_FAULT_EIO, 1U);
	zassert_equal(nfcs_act_nfcf_resolve(&bf_radio, NFCS_BITRATE_212, 4U, gre, 0U, devs, 4U, &n,
					    &pend),
		      -EIO);
}

/* After a SENSF_REQ the next command waits for the end of the slots (Req 8.7.2.1). */
ZTEST(nfcf_poll, test_pacing)
{
	size_t n;
	bool found;
	int64_t t0;

	start(NFCS_BITRATE_212);
	t0 = k_uptime_get();
	zassert_ok(nfcs_act_nfcf_detect(&bf_radio, NFCS_BITRATE_212, gre, &n, &found));
	/* TDELAY + 4 slots + FDTF,PP,MIN: 2.4 ms + 4.8 ms + 0.7 ms. */
	zassert_true(k_uptime_get() - t0 >= 7, "returned after %lld ms", k_uptime_get() - t0);
}
