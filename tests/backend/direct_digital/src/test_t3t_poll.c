/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.6.1 (SENSF_REQ, Tables 42
 *          to 44), 8.6.2 (SENSF_RES, Table 45, Reqs 8.6.2.15 and 8.6.2.17) and 8.4 (LEN)
 */

/*
 * nfcs_rw_t3t_poll() on the digital backend: a modelled NFC-F card holding
 * two systems, found as a Type 3 target, polled for each System Code.
 */

#include <errno.h>
#include <string.h>

#include "fixture.h"
#include "nfcf_card.h"
#include "st25r3916_emul_bfv.h"

/* SENSF_REQ code, RC and TSN values. Digital 2.3 Tables 42 to 44. */
#define DOC_SENSF_REQ 0x00U
#define DOC_RC_NONE   0x00U
#define DOC_RC_SC     0x01U
#define DOC_TSN_1     0x00U
#define DOC_TSN_4     0x03U
/* SENSF_REQ with LEN: 6 bytes. Digital 2.3 Table 42, section 8.4. */
#define DOC_REQ_LEN   6U
/* System Codes of the two systems; any values but FFFFh. */
#define SC1           0x12FCU
#define SC2           0x88B4U

static struct nfcf_card fcard;

/* The card model behind the emulated chip's card interface, at 212 kbit/s. */
static void bridge_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

static bool bridge_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
			 struct st25r3916_emul_card_tx *tx)
{
	struct nfcf_card *c = ctx;
	uint8_t ans[BF_FRAME_MAX];
	uint32_t start_fc = 0U;
	size_t n;

	if ((rx->data == NULL) || !rx->eod_ok) {
		return false;
	}
	n = c->base.frame(&c->base, NFCS_TECH_F, NFCS_BITRATE_212, rx->data, rx->len, ans,
			  &start_fc);
	if ((n == 0U) || (n > sizeof(tx->data))) {
		return false;
	}
	memcpy(tx->data, ans, n);
	tx->len = n;
	tx->delay_fc = MAX(start_fc, 1U);
	return true;
}

static void t3t_before(void *f)
{
	dd_before(f);
	st25r3916_emul_cards_clear(dd_emul);
}

static void t3t_after(void *f)
{
	dd_after(f);
	st25r3916_emul_cards_clear(dd_emul);
}

ZTEST_SUITE(direct_t3t_poll, NULL, NULL, t3t_before, t3t_after, NULL);

static const uint8_t id1[8] = {0x02, 0xFE, 0x00, 0x11, 0x22, 0x33, 0x44, 0x01};
static const uint8_t id2[8] = {0x12, 0xFE, 0x00, 0x11, 0x22, 0x33, 0x44, 0x02};

static const struct nfcs_target *card_found(void)
{
	const struct st25r3916_emul_card c = {
		.tech = ST25R3916_EMUL_CARD_F,
		.field = bridge_field,
		.frame = bridge_frame,
		.ctx = &fcard,
	};
	const struct nfcs_target *t;

	memset(&fcard, 0, sizeof(fcard));
	memcpy(fcard.nfcid2, id1, sizeof(id1));
	fcard.sc[0] = (uint8_t)(SC1 >> 8);
	fcard.sc[1] = (uint8_t)SC1;
	fcard.has_sys2 = true;
	memcpy(fcard.nfcid2_2, id2, sizeof(id2));
	fcard.sc2[0] = (uint8_t)(SC2 >> 8);
	fcard.sc2[1] = (uint8_t)SC2;
	for (size_t i = 0U; i < sizeof(fcard.pad); i++) {
		fcard.pad[i] = (uint8_t)(0xA0U + i);
	}
	nfcf_card_init(&fcard);
	zassert_ok(st25r3916_emul_card_add(dd_emul, &c));

	dd_start(NFCS_TECH_BIT(NFCS_TECH_F));
	t = dd_find();
	zassert_equal(t->tech, NFCS_TECH_F);
	zassert_equal(t->protocol, NFCS_PROTO_T3T);
	zassert_equal(t->id_len, 8U);
	zassert_mem_equal(t->id, id1, 8);
	return t;
}

static void expect_res(const uint8_t *r, const uint8_t *id, uint16_t rd)
{
	zassert_mem_equal(r, id, 8, "NFCID2");
	for (size_t i = 0U; i < 8U; i++) {
		zassert_equal(r[8U + i], 0xA0U + i, "PAD byte %zu", i);
	}
	zassert_equal(r[NFCS_T3T_POLL_RD], (uint8_t)(rd >> 8));
	zassert_equal(r[NFCS_T3T_POLL_RD + 1U], (uint8_t)rd);
}

/* Each system answers for its own System Code; SC FFFFh gets the first; another, none. */
ZTEST(direct_t3t_poll, test_two_systems)
{
	uint8_t res[2][NFCS_T3T_POLL_RES_LEN];
	size_t n = 99U;

	(void)card_found();

	zassert_ok(nfcs_rw_t3t_poll(&dd_stack, 0xFFFFU, DOC_RC_SC, DOC_TSN_1, &res[0][0], 2U, &n));
	zassert_equal(n, 1U);
	expect_res(res[0], id1, SC1);

	zassert_ok(nfcs_rw_t3t_poll(&dd_stack, SC2, DOC_RC_SC, DOC_TSN_4, &res[0][0], 2U, &n));
	zassert_equal(n, 1U);
	expect_res(res[0], id2, SC2);

	zassert_ok(nfcs_rw_t3t_poll(&dd_stack, SC1, DOC_RC_SC, DOC_TSN_1, &res[0][0], 2U, &n));
	zassert_equal(n, 1U);
	expect_res(res[0], id1, SC1);

	/* RC 00h: no RD (Req 8.6.2.15), FFh FFh in its place. */
	zassert_ok(nfcs_rw_t3t_poll(&dd_stack, SC2, DOC_RC_NONE, DOC_TSN_1, &res[0][0], 1U, &n));
	zassert_equal(n, 1U);
	expect_res(res[0], id2, 0xFFFFU);

	zassert_ok(nfcs_rw_t3t_poll(&dd_stack, 0x1234U, DOC_RC_SC, DOC_TSN_1, &res[0][0], 2U, &n));
	zassert_equal(n, 0U);

	/* The target is still the active one. */
	zassert_ok(nfcs_rw_release(&dd_stack, NFCS_RELEASE_DROP));
}

/* The tap sees the SENSF_REQ, LEN first, and the SENSF_RES. */
ZTEST(direct_t3t_poll, test_tap_sees_the_poll)
{
	uint8_t res[NFCS_T3T_POLL_RES_LEN];
	size_t n = 0U;
	const struct dd_frame *f;

	(void)card_found();
	zassert_ok(nfcs_stop(&dd_stack));
	zassert_ok(nfcs_set_frame_tap(&dd_stack, dd_tap, NULL));
	dd_start(NFCS_TECH_BIT(NFCS_TECH_F));
	(void)dd_find();
	dd_tap_count = 0U;
	zassert_ok(nfcs_rw_t3t_poll(&dd_stack, SC2, DOC_RC_SC, DOC_TSN_4, res, 1U, &n));
	zassert_equal(n, 1U);
	zassert_equal(dd_tap_count, 2U);
	f = &dd_tap_log[0];
	zassert_true(f->tx);
	zassert_equal(f->bits, DOC_REQ_LEN * 8U);
	zassert_equal(f->data[0], DOC_REQ_LEN);
	zassert_equal(f->data[1], DOC_SENSF_REQ);
	zassert_equal(f->data[2], (uint8_t)(SC2 >> 8));
	zassert_equal(f->data[3], (uint8_t)SC2);
	zassert_equal(f->data[4], DOC_RC_SC);
	zassert_equal(f->data[5], DOC_TSN_4);
	f = &dd_tap_log[1];
	zassert_false(f->tx);
	zassert_mem_equal(&f->data[2], id2, 8);
}

ZTEST(direct_t3t_poll, test_arguments_and_targets)
{
	uint8_t res[NFCS_T3T_POLL_RES_LEN];
	size_t n = 0U;

	zassert_equal(nfcs_rw_t3t_poll(NULL, SC1, 0U, 0U, res, 1U, &n), -EINVAL);
	zassert_equal(nfcs_rw_t3t_poll(&dd_stack, SC1, 0U, 0U, NULL, 1U, &n), -EINVAL);
	zassert_equal(nfcs_rw_t3t_poll(&dd_stack, SC1, 0U, 0U, res, 0U, &n), -EINVAL);
	zassert_equal(nfcs_rw_t3t_poll(&dd_stack, SC1, 0U, 0U, res, 1U, NULL), -EINVAL);
	/* RC 03h and TSN 02h are RFU. Tables 43, 44. */
	zassert_equal(nfcs_rw_t3t_poll(&dd_stack, SC1, 0x03U, 0U, res, 1U, &n), -EINVAL);
	zassert_equal(nfcs_rw_t3t_poll(&dd_stack, SC1, 0U, 0x02U, res, 1U, &n), -EINVAL);
	zassert_equal(nfcs_rw_t3t_poll(&dd_stack, SC1, 0U, 0U, res, 1U, &n), -EBUSY);

	(void)card_found();
	/* Not NFC-A: no reactivation. */
	zassert_equal(nfcs_rw_reactivate(&dd_stack), -ENOTSUP);
	zassert_ok(nfcs_stop(&dd_stack));
	st25r3916_emul_cards_clear(dd_emul);

	/* An NFC-A target: no Type 3 polling. */
	dd_card_add(0, 0x7B, NFCA_CARD_SEL_RES_T2T);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dd_find();
	zassert_equal(nfcs_rw_t3t_poll(&dd_stack, SC1, 0U, 0U, res, 1U, &n), -ENOTSUP);
}

/*
 * A stop with an NFC-F target active, then a start that selects by hand on
 * NFC-A: the one NFC-A card found is the candidate, with its own NFCID1,
 * and it is selected as a Type 2 target. Findings item 1: the backend kept
 * the technology of the run before, so the candidate was the NFC-F device.
 */
ZTEST(direct_t3t_poll, test_manual_nfca_after_nfcf_stop)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
					       .flags = NFCS_DISCOVERY_SELECT_MANUAL};
	const struct nfcs_target *t = NULL;
	struct nfcs_candidate cand[2];
	struct nfcs_event evt;
	size_t count = 0U;

	(void)card_found();
	zassert_ok(nfcs_stop(&dd_stack));
	st25r3916_emul_cards_clear(dd_emul);

	dd_card_add(0, 0x5C, NFCA_CARD_SEL_RES_T2T);
	zassert_ok(nfcs_start(&dd_stack, &cfg));
	zassert_ok(nfcs_process(&dd_stack, &evt, DD_FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(evt.count, 1U);
	zassert_ok(nfcs_targets(&dd_stack, cand, ARRAY_SIZE(cand), &count));
	zassert_equal(count, 1U);
	zassert_equal(cand[0].tech, NFCS_TECH_A, "candidate of technology %d", cand[0].tech);
	zassert_equal(cand[0].id_len, 7U);
	zassert_mem_equal(cand[0].id, dd_cfgs[0].nfcid1, 7U);
	zassert_ok(nfcs_select(&dd_stack, 0U, NFCS_PROTO_T2T, DD_FIND_TIMEOUT, &t));
	zassert_equal(t->tech, NFCS_TECH_A);
	zassert_equal(t->protocol, NFCS_PROTO_T2T);
}

/* One exchange of a command the card does not answer; the No-response time the chip was set to. */
static uint32_t silent_exchange_nrt(k_timeout_t timeout)
{
	/* A code the card model leaves unanswered, its NFCID2 after it. */
	uint8_t cmd[1 + 8] = {0x7EU};
	uint8_t rx[16];
	struct nfcs_xfer x = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = timeout,
	};
	uint32_t n;

	memcpy(&cmd[1], id1, sizeof(id1));
	zassert_equal(nfcs_rw_exchange(&dd_stack, &x), -ETIMEDOUT);
	n = dd_air_count();
	zassert_true(n > 0U);
	return dd_air(n - 1U).nrt_fc;
}

/*
 * An NFC-F exchange with an absolute timeout waits as long as with the same
 * relative one (xfer.h: either kind). Findings item 30: the backend read the
 * timeout's raw ticks, which an absolute timeout encodes otherwise.
 */
ZTEST(direct_t3t_poll, test_exchange_absolute_timeout)
{
	/* Two ticks of the 100 us tick, in carrier periods: the two deadlines differ by less. */
	const uint32_t slack_fc = 2U * 1356U;
	uint32_t rel;
	uint32_t abs;

	(void)card_found();
	rel = silent_exchange_nrt(K_MSEC(5));
	abs = silent_exchange_nrt(K_TIMEOUT_ABS_TICKS(k_uptime_ticks() + k_ms_to_ticks_ceil64(5)));
	zassert_true((abs + slack_fc >= rel) && (abs <= rel + slack_fc),
		     "No-response time %u fc absolute, %u fc relative", abs, rel);
}
