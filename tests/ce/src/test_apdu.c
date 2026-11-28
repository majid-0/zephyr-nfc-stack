/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 14.6 (RATS and ATS, Tables 54
 *          to 63; at most 15 historical bytes, 14.6.2), 16.2 (blocks, chaining, Tables 74 to
 *          77) and Table 20 (SEL_RES); ISO/IEC 7816-4:2020 section 5.6, Table 6 (6700h)
 */

/*
 * The APDU handler kind on NFC-A, driven by the modelled reader of
 * t4t_poller.c over the fake radio: what reaches the handler, what is sent,
 * every action, chaining both ways and the ATS.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "t4t_poller.h"

#define RSP_MAX 300U

static struct {
	enum nfcs_ce_action action;
	uint8_t rsp[RSP_MAX];
	size_t rsp_len;
	uint32_t advance_us;
	unsigned int calls;
	uint8_t cmd[RSP_MAX];
	size_t cmd_len;
	size_t rsp_cap;
	void *user;
} h;

static int user_token;

static enum nfcs_ce_action handler(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_len)
{
	h.calls++;
	h.user = user;
	h.cmd_len = cmd_len;
	h.rsp_cap = rsp_cap;
	memcpy(h.cmd, cmd, MIN(cmd_len, sizeof(h.cmd)));
	memcpy(rsp, h.rsp, MIN(MIN(rsp_cap, sizeof(h.rsp)), h.rsp_len));
	*rsp_len = h.rsp_len;
	if (h.advance_us != 0U) {
		fake_rf_advance_us(&ce_fake, h.advance_us);
	}
	return h.action;
}

/* Historical bytes: any values do (the test's own choice). */
static const uint8_t hist[4] = {0x80, 0x31, 0x80, 0x65};
static const uint8_t hist15[15] = {0x4E, 0x46, 0x43, 0x2D, 0x73, 0x74, 0x61, 0x63,
				   0x6B, 0x2D, 0x68, 0x69, 0x73, 0x74, 0x21};

NFCS_CE_APDU_A_DEFINE(apdu_card, &t4p_id, hist, sizeof(hist), handler, &user_token);
NFCS_CE_APDU_A_DEFINE(apdu_card_bare, &t4p_id, NULL, 0U, handler, NULL);
NFCS_CE_APDU_A_DEFINE(apdu_card15, &t4p_id, hist15, sizeof(hist15), handler, NULL);
NFCS_CE_APDU_A_DEFINE(apdu_card_no_fn, &t4p_id, NULL, 0U, NULL, NULL);
NFCS_CE_APDU_A_DEFINE(apdu_card_no_id, NULL, NULL, 0U, handler, NULL);
NFCS_CE_APDU_A_DEFINE(apdu_card_null_hist, &t4p_id, NULL, 3U, handler, NULL);
/* SEL_RES 00h: a Type 2 tag, not ISO-DEP (Digital 2.3 Table 20). */
NFCS_CE_APDU_A_DEFINE(apdu_card_t2_sel, &ce_id_t2t, NULL, 0U, handler, NULL);

/*
 * The caller's ATS (ce.h, NFCS_CE_APDU_A_ATS_DEFINE()). TA(1) 80h: b8 set, the same divisor both
 * ways, and no divisor above 1 offered, so 106 kbit/s only (Digital 2.3 Table 61). TA(1) 08h sets
 * b4, which Table 61 codes 0 (RFU).
 */
static const uint8_t hist3[3] = {0x31, 0xC0, 0x64};
static const struct nfcs_ce_ats ats_80 = {.ta1 = 0x80, .hist = hist3, .hist_len = sizeof(hist3)};
static const struct nfcs_ce_ats ats_rfu = {.ta1 = 0x08};
static const struct nfcs_ce_ats ats_null_hist = {.ta1 = 0x80, .hist_len = 2U};

NFCS_CE_APDU_A_ATS_DEFINE(apdu_card_ats, &t4p_id, &ats_80, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_card_ats_rfu, &t4p_id, &ats_rfu, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_card_ats_null_hist, &t4p_id, &ats_null_hist, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_card_ats_none, &t4p_id, NULL, handler, NULL);

/* SELECT by name, any AID (the test's own choice), and a status word. */
static const uint8_t select_cmd[] = {0x00, 0xA4, 0x04, 0x00, 0x05, 0xA0, 0x00, 0x00, 0x00, 0x01};

static void before(void *f)
{
	ce_before(f);
	memset(&h, 0, sizeof(h));
	h.action = NFCS_CE_SEND;
	h.rsp[0] = 0x90;
	h.rsp[1] = 0x00;
	h.rsp_len = 2U;
}

/* RATS with @p param; the ATS is checked by the caller. FSC and FSD taken as t4p_rats() does. */
static const struct fake_rf_sent *rats(struct t4p *r, uint8_t param)
{
	const uint8_t cmd[2] = {0xE0, param};
	const struct fake_rf_sent *s = t4p_frame(r, cmd, sizeof(cmd));

	zassert_not_null(s, "no ATS");
	r->fsc = t4p_fs(s->tx[1] & 0x0FU);
	r->fsd = t4p_fs(param >> 4);
	r->did = param & 0x0FU;
	r->bn = 0U;
	return s;
}

static void start_4a(struct t4p *r, const struct nfcs_ce_profile *p)
{
	t4p_start(r, &ce_stack, p);
	(void)rats(r, T4P_PARAM);
}

ZTEST(ce_apdu, test_kind_and_technology)
{
	zassert_equal(nfcs_ce_profile_kind(&apdu_card), NFCS_CE_APDU);
	zassert_equal(nfcs_ce_profile_tech(&apdu_card), NFCS_TECH_A);
}

ZTEST(ce_apdu, test_malformed_profiles_are_refused_before_the_radio)
{
	const struct nfcs_discovery_cfg c1 = {.listen = &apdu_card_no_fn};
	const struct nfcs_discovery_cfg c2 = {.listen = &apdu_card_no_id};
	const struct nfcs_discovery_cfg c3 = {.listen = &apdu_card_t2_sel};
	const struct nfcs_discovery_cfg c4 = {.listen = &apdu_card_null_hist};

	zassert_equal(nfcs_start(&ce_stack, &c1), -EINVAL);
	zassert_equal(nfcs_start(&ce_stack, &c2), -EINVAL);
	zassert_equal(nfcs_start(&ce_stack, &c3), -EINVAL, "SEL_RES b7 b6 must be 01b");
	zassert_equal(nfcs_start(&ce_stack, &c4), -EINVAL, "historical bytes at NULL");
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

ZTEST(ce_apdu, test_the_ats_carries_the_historical_bytes)
{
	const struct fake_rf_sent *s;
	struct t4p r;

	t4p_start(&r, &ce_stack, &apdu_card);
	s = rats(&r, T4P_PARAM);
	zassert_equal(s->tx_bits, (5U + sizeof(hist)) * 8U, "ATS of %zu bits", s->tx_bits);
	zassert_equal(s->tx[0], 5U + sizeof(hist), "TL");
	zassert_equal(s->tx[1] & 0xF0U, 0x70U, "T0 %02x", s->tx[1]);
	zassert_mem_equal(&s->tx[5], hist, sizeof(hist));
}

/* A profile made with NFCS_CE_APDU_A_DEFINE() keeps TA(1) 00h (ce.h). */
ZTEST(ce_apdu, test_the_ats_of_the_plain_profile_has_ta1_00h)
{
	const struct fake_rf_sent *s;
	struct t4p r;

	t4p_start(&r, &ce_stack, &apdu_card);
	s = rats(&r, T4P_PARAM);
	zassert_equal(s->tx[2], 0x00U, "TA(1) %02x", s->tx[2]);
}

/* The caller's TA(1) and historical bytes are sent as given; the rest is the stack's (ce.h). */
ZTEST(ce_apdu, test_ats_carries_the_profiles_ta1)
{
	const struct fake_rf_sent *s;
	uint8_t rsp[8];
	size_t len;
	struct t4p r;

	t4p_start(&r, &ce_stack, &apdu_card_ats);
	s = rats(&r, T4P_PARAM);
	zassert_equal(s->tx_bits, (5U + sizeof(hist3)) * 8U, "ATS of %zu bits", s->tx_bits);
	zassert_equal(s->tx[0], 5U + sizeof(hist3), "TL");
	zassert_equal(s->tx[1] & 0xF0U, 0x70U, "T0 %02x", s->tx[1]);
	zassert_equal(s->tx[2], 0x80U, "TA(1) %02x", s->tx[2]);
	zassert_equal(s->tx[3] & 0x0FU, 0x00U, "SFGI");
	zassert_equal(s->tx[4], 0x02U, "TC(1) %02x", s->tx[4]);
	zassert_mem_equal(&s->tx[5], hist3, sizeof(hist3));
	/* And the card still exchanges at 106 kbit/s. */
	zassert_equal(t4p_apdu(&r, select_cmd, sizeof(select_cmd), rsp, sizeof(rsp), &len), 0);
	zassert_equal(h.calls, 1U);
	zassert_equal(len, 2U);
}

/* A TA(1) Table 61 forbids (b4 set), historical bytes at NULL, or no ATS: -EINVAL, radio untouched.
 */
ZTEST(ce_apdu, test_a_bad_caller_ats_is_refused)
{
	const struct nfcs_discovery_cfg c1 = {.listen = &apdu_card_ats_rfu};
	const struct nfcs_discovery_cfg c2 = {.listen = &apdu_card_ats_null_hist};
	const struct nfcs_discovery_cfg c3 = {.listen = &apdu_card_ats_none};

	zassert_equal(nfcs_start(&ce_stack, &c1), -EINVAL, "TA(1) b4 is RFU");
	zassert_equal(nfcs_start(&ce_stack, &c2), -EINVAL, "historical bytes at NULL");
	zassert_equal(nfcs_start(&ce_stack, &c3), -EINVAL, "no ATS");
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

/*
 * The caller's FSCI (ce.h, struct nfcs_ce_ats): announced in T0 when not above the stack's own,
 * the stack's own otherwise and when not stated (0). A listener announces FSCI 2h to Ch: Table 60
 * codes Dh to Fh RFU, and FSC_T4AT,MIN of a listener is 32 bytes (Table 114, Req 14.6.2.13).
 */
static const struct nfcs_ce_ats ats_fsci_2 = {.fsci = 0x2};
static const struct nfcs_ce_ats ats_fsci_c = {.fsci = 0xC};
static const struct nfcs_ce_ats ats_fsci_none = {.ta1 = 0x80};
static const struct nfcs_ce_ats ats_fsci_1 = {.fsci = 0x1};
static const struct nfcs_ce_ats ats_fsci_d = {.fsci = 0xD};
static const struct nfcs_ce_ats ats_fsci_f = {.fsci = 0xF};
NFCS_CE_APDU_A_ATS_DEFINE(apdu_fsci_2, &t4p_id, &ats_fsci_2, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_fsci_c, &t4p_id, &ats_fsci_c, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_fsci_none, &t4p_id, &ats_fsci_none, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_fsci_1, &t4p_id, &ats_fsci_1, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_fsci_d, &t4p_id, &ats_fsci_d, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_fsci_f, &t4p_id, &ats_fsci_f, handler, NULL);

ZTEST(ce_apdu, test_ats_carries_the_callers_fsci)
{
	const struct {
		const struct nfcs_ce_profile *p;
		uint8_t stated;
	} given[] = {{&apdu_fsci_2, 0x2}, {&apdu_fsci_c, 0xC}, {&apdu_fsci_none, 0x0}};
	const struct nfcs_ce_profile *const refused[] = {&apdu_fsci_1, &apdu_fsci_d, &apdu_fsci_f};
	const struct fake_rf_sent *s;
	struct t4p r;
	uint8_t own;

	/* The stack's own: the FSCI of a profile that states none, as today. */
	t4p_start(&r, &ce_stack, &apdu_card);
	own = rats(&r, T4P_PARAM)->tx[1] & 0x0FU;
	zassert_true((own >= 0x2U) && (own <= 0x8U), "own FSCI %x", own);
	zassert_equal(nfcs_stop(&ce_stack), 0);

	ARRAY_FOR_EACH(given, i) {
		const uint8_t expect = (given[i].stated == 0U) ? own : MIN(given[i].stated, own);

		t4p_start(&r, &ce_stack, given[i].p);
		s = rats(&r, T4P_PARAM);
		zassert_equal(s->tx[1] & 0x0FU, expect, "stated %x: FSCI %x, own %x",
			      given[i].stated, s->tx[1] & 0x0FU, own);
		zassert_equal(nfcs_stop(&ce_stack), 0);
	}

	fake_rf_reset_all(&ce_fake);
	ARRAY_FOR_EACH(refused, i) {
		const struct nfcs_discovery_cfg c = {.listen = refused[i]};

		zassert_equal(nfcs_start(&ce_stack, &c), -EINVAL, "profile %zu", i);
	}
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

/*
 * The caller's TB(1) (ce.h, struct nfcs_ce_ats): the larger of its FWI and the stack's own, so the
 * frame waiting time announced is never shorter than the radio needs (Digital 2.3 Req 14.8.1.4),
 * and its SFGI as given. Not stated (0) is the stack's own byte. A listener sets FWI and SFGI to 8
 * at most (Table 114; 15 RFU, Table 62): a nibble above 8 is refused.
 */
static const struct nfcs_ce_ats ats_tb1_81 = {.tb1 = 0x81};
static const struct nfcs_ce_ats ats_tb1_70 = {.tb1 = 0x70};
static const struct nfcs_ce_ats ats_tb1_12 = {.tb1 = 0x12};
static const struct nfcs_ce_ats ats_tb1_08 = {.tb1 = 0x08};
static const struct nfcs_ce_ats ats_tb1_none = {.ta1 = 0x80};
static const struct nfcs_ce_ats ats_tb1_90 = {.tb1 = 0x90};
static const struct nfcs_ce_ats ats_tb1_f0 = {.tb1 = 0xF0};
static const struct nfcs_ce_ats ats_tb1_09 = {.tb1 = 0x09};
static const struct nfcs_ce_ats ats_tb1_0f = {.tb1 = 0x0F};
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_81, &t4p_id, &ats_tb1_81, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_70, &t4p_id, &ats_tb1_70, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_12, &t4p_id, &ats_tb1_12, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_08, &t4p_id, &ats_tb1_08, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_none, &t4p_id, &ats_tb1_none, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_90, &t4p_id, &ats_tb1_90, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_f0, &t4p_id, &ats_tb1_f0, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_09, &t4p_id, &ats_tb1_09, handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(apdu_tb1_0f, &t4p_id, &ats_tb1_0f, handler, NULL);

ZTEST(ce_apdu, test_ats_carries_the_callers_tb1)
{
	const struct {
		const struct nfcs_ce_profile *p;
		uint8_t stated;
	} given[] = {{&apdu_tb1_81, 0x81},
		     {&apdu_tb1_70, 0x70},
		     {&apdu_tb1_12, 0x12},
		     {&apdu_tb1_08, 0x08},
		     {&apdu_tb1_none, 0x00}};
	const struct nfcs_ce_profile *const refused[] = {&apdu_tb1_90, &apdu_tb1_f0, &apdu_tb1_09,
							 &apdu_tb1_0f};
	const struct fake_rf_sent *s;
	struct t4p r;
	uint8_t own;

	/* The stack's own: the FWI of the radio's reply time with SFGI 0, as today. */
	t4p_start(&r, &ce_stack, &apdu_card);
	own = rats(&r, T4P_PARAM)->tx[3];
	zassert_equal(own & 0x0FU, 0x0U, "own TB(1) %02x", own);
	zassert_true((own >> 4) < 0x7U, "own FWI %x leaves no stated FWI above it", own >> 4);
	zassert_equal(nfcs_stop(&ce_stack), 0);

	ARRAY_FOR_EACH(given, i) {
		const uint8_t fwi = MAX(given[i].stated >> 4, own >> 4);
		const uint8_t expect = (uint8_t)((fwi << 4) | (given[i].stated & 0x0FU));

		t4p_start(&r, &ce_stack, given[i].p);
		s = rats(&r, T4P_PARAM);
		zassert_equal(s->tx[3], expect, "stated %02x: TB(1) %02x, own %02x",
			      given[i].stated, s->tx[3], own);
		zassert_equal(nfcs_stop(&ce_stack), 0);
	}

	fake_rf_reset_all(&ce_fake);
	ARRAY_FOR_EACH(refused, i) {
		const struct nfcs_discovery_cfg c = {.listen = refused[i]};

		zassert_equal(nfcs_start(&ce_stack, &c), -EINVAL, "profile %zu", i);
	}
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

ZTEST(ce_apdu, test_without_historical_bytes_the_ats_is_five_bytes)
{
	struct t4p r;

	t4p_start(&r, &ce_stack, &apdu_card_bare);
	(void)t4p_rats(&r, T4P_PARAM);
}

ZTEST(ce_apdu, test_the_historical_bytes_are_cut_to_fsd)
{
	const struct fake_rf_sent *s;
	struct t4p r;

	/* FSDI 0h: FSD 16, so the ATS is at most 14 bytes without CRC_A (Table 56). */
	t4p_start(&r, &ce_stack, &apdu_card15);
	s = rats(&r, 0x00);
	zassert_equal(s->tx_bits, 14U * 8U, "ATS of %zu bits", s->tx_bits);
	zassert_equal(s->tx[0], 14U, "TL");
	zassert_mem_equal(&s->tx[5], hist15, 9U);
}

ZTEST(ce_apdu, test_the_handler_gets_the_command_and_its_response_is_sent)
{
	uint8_t rsp[8];
	size_t len;
	struct t4p r;

	h.rsp[0] = 0x6F;
	h.rsp[1] = 0x00;
	h.rsp[2] = 0x90;
	h.rsp[3] = 0x00;
	h.rsp_len = 4U;
	start_4a(&r, &apdu_card);
	zassert_equal(t4p_apdu(&r, select_cmd, sizeof(select_cmd), rsp, sizeof(rsp), &len), 0);
	zassert_equal(h.calls, 1U);
	zassert_equal_ptr(h.user, &user_token);
	zassert_equal(h.cmd_len, sizeof(select_cmd));
	zassert_mem_equal(h.cmd, select_cmd, sizeof(select_cmd));
	zassert_equal(h.rsp_cap, CONFIG_NFC_STACK_CE_APDU_MAX);
	zassert_equal(len, 4U);
	zassert_mem_equal(rsp, h.rsp, 4U);
}

ZTEST(ce_apdu, test_a_chained_command_reaches_the_handler_whole)
{
	uint8_t cmd[CONFIG_NFC_STACK_CE_APDU_MAX];
	uint8_t rsp[8];
	size_t len;
	struct t4p r;

	for (size_t i = 0; i < sizeof(cmd); i++) {
		cmd[i] = (uint8_t)(i * 7U);
	}
	start_4a(&r, &apdu_card);
	zassert_equal(t4p_apdu(&r, cmd, sizeof(cmd), rsp, sizeof(rsp), &len), 0);
	zassert_true(r.reader_chained > 0U, "the command was not chained");
	zassert_equal(h.calls, 1U);
	zassert_equal(h.cmd_len, sizeof(cmd));
	zassert_mem_equal(h.cmd, cmd, MIN(sizeof(cmd), sizeof(h.cmd)));
}

ZTEST(ce_apdu, test_a_long_response_is_chained)
{
	uint8_t rsp[CONFIG_NFC_STACK_CE_APDU_MAX];
	size_t len;
	struct t4p r;

	h.rsp_len = MIN(sizeof(h.rsp), (size_t)CONFIG_NFC_STACK_CE_APDU_MAX);
	for (size_t i = 0; i < h.rsp_len; i++) {
		h.rsp[i] = (uint8_t)(0xA5U ^ i);
	}
	start_4a(&r, &apdu_card);
	zassert_equal(t4p_apdu(&r, select_cmd, sizeof(select_cmd), rsp, sizeof(rsp), &len), 0);
	zassert_true(r.card_chained > 0U, "the response was not chained");
	zassert_equal(len, h.rsp_len);
	zassert_mem_equal(rsp, h.rsp, len);
}

ZTEST(ce_apdu, test_a_command_longer_than_the_buffer_is_6700_without_the_handler)
{
	static uint8_t cmd[CONFIG_NFC_STACK_CE_APDU_MAX + 1];
	uint8_t rsp[8];
	size_t len;
	struct t4p r;

	start_4a(&r, &apdu_card);
	zassert_equal(t4p_apdu(&r, cmd, sizeof(cmd), rsp, sizeof(rsp), &len), 0);
	zassert_equal(h.calls, 0U, "the handler was called");
	zassert_equal(len, 2U);
	zassert_equal(rsp[0], 0x67);
	zassert_equal(rsp[1], 0x00);
}

ZTEST(ce_apdu, test_an_empty_i_block_is_answered_without_the_handler)
{
	uint8_t rsp[8];
	size_t len;
	struct t4p r;

	start_4a(&r, &apdu_card);
	zassert_equal(t4p_apdu(&r, NULL, 0U, rsp, sizeof(rsp), &len), 0);
	zassert_equal(len, 0U);
	zassert_equal(h.calls, 0U);
}

ZTEST(ce_apdu, test_silent_leaves_the_block_unanswered_and_it_comes_again)
{
	uint8_t blk[16];
	const struct fake_rf_sent *s;
	uint8_t rsp[8];
	size_t len;
	struct t4p r;

	start_4a(&r, &apdu_card);
	h.action = NFCS_CE_SILENT;
	blk[0] = T4P_I | r.bn;
	memcpy(&blk[1], select_cmd, sizeof(select_cmd));
	zassert_is_null(t4p_frame(&r, blk, 1U + sizeof(select_cmd)), "an answer was sent");
	zassert_equal(r.left, 0U, "the apdu_card left");
	zassert_equal(h.calls, 1U);
	/* The reader's R(NAK): the apdu_card has sent nothing for this block, so R(ACK) (rule 12).
	 */
	blk[0] = T4P_R_NAK | r.bn;
	s = t4p_frame(&r, blk, 1U);
	zassert_not_null(s);
	zassert_equal(s->tx[0], T4P_R_ACK | (r.bn ^ 1U), "PCB %02x", s->tx[0]);
	/* The reader sends its I-block again; now the handler answers. */
	h.action = NFCS_CE_SEND;
	zassert_equal(t4p_apdu(&r, select_cmd, sizeof(select_cmd), rsp, sizeof(rsp), &len), 0);
	zassert_equal(h.calls, 2U);
	zassert_equal(len, 2U);
}

ZTEST(ce_apdu, test_silent_on_a_chained_command_keeps_the_chain_for_the_resend)
{
	static uint8_t cmd[CONFIG_NFC_STACK_CE_APDU_MAX];
	uint8_t blk[FAKE_RF_FRAME_MAX];
	const struct fake_rf_sent *s;
	uint8_t rsp[8];
	size_t len;
	size_t inf;
	size_t last;
	struct t4p r;

	for (size_t i = 0; i < sizeof(cmd); i++) {
		cmd[i] = (uint8_t)(0x5AU ^ i);
	}
	start_4a(&r, &apdu_card);
	h.action = NFCS_CE_SILENT;
	/* The whole chain; the card leaves its last block unanswered. */
	zassert_equal(t4p_apdu(&r, cmd, sizeof(cmd), rsp, sizeof(rsp), &len), -ETIMEDOUT);
	zassert_true(r.reader_chained > 0U, "the command was not chained");
	zassert_equal(h.calls, 1U);
	zassert_equal(h.cmd_len, sizeof(cmd));
	/* The reader sends its last block again (the same number); now the handler answers. */
	inf = MIN((size_t)r.fsc - 2U, sizeof(blk)) - 1U;
	last = ((sizeof(cmd) - 1U) / inf) * inf;
	blk[0] = T4P_I | r.bn;
	memcpy(&blk[1], &cmd[last], sizeof(cmd) - last);
	h.action = NFCS_CE_SEND;
	s = t4p_frame(&r, blk, 1U + sizeof(cmd) - last);
	zassert_not_null(s, "no answer to the resent block");
	zassert_equal(s->tx[0], T4P_I | r.bn, "PCB %02x", s->tx[0]);
	zassert_equal(h.calls, 2U);
	zassert_equal(h.cmd_len, sizeof(cmd), "the handler got %zu bytes", h.cmd_len);
	zassert_mem_equal(h.cmd, cmd, MIN(sizeof(cmd), sizeof(h.cmd)));
}

static void expect_leaves(enum nfcs_ce_action action, enum fake_rf_listener listener)
{
	uint8_t blk[16];
	struct t4p r;

	start_4a(&r, &apdu_card);
	h.action = action;
	blk[0] = T4P_I | r.bn;
	memcpy(&blk[1], select_cmd, sizeof(select_cmd));
	zassert_is_null(t4p_frame(&r, blk, 1U + sizeof(select_cmd)), "an answer was sent");
	zassert_equal(r.left, 1U, "no deactivation reported");
	zassert_equal(ce_fake.listener, listener, "listener %d", ce_fake.listener);
}

ZTEST(ce_apdu, test_go_idle_sends_nothing_and_leaves)
{
	expect_leaves(NFCS_CE_GO_IDLE, FAKE_RF_LISTENER_IDLE);
}

ZTEST(ce_apdu, test_go_sleep_sends_nothing_and_sleeps)
{
	expect_leaves(NFCS_CE_GO_SLEEP, FAKE_RF_LISTENER_SLEEP);
}

ZTEST(ce_apdu, test_a_response_longer_than_the_buffer_is_not_sent)
{
	uint8_t blk[16];
	struct t4p r;

	start_4a(&r, &apdu_card);
	h.rsp_len = CONFIG_NFC_STACK_CE_APDU_MAX + 1U;
	blk[0] = T4P_I | r.bn;
	memcpy(&blk[1], select_cmd, sizeof(select_cmd));
	zassert_is_null(t4p_frame(&r, blk, 1U + sizeof(select_cmd)), "an answer was sent");
	zassert_equal(r.left, 0U);
}

ZTEST(ce_apdu, test_a_late_handler_answer_is_not_sent)
{
	uint8_t blk[16];
	struct t4p r;

	start_4a(&r, &apdu_card);
	/* Past the fake's reply time: the radio refuses to send (rf.h, -ETIMEDOUT). */
	h.advance_us = CE_REPLY_US + 1U;
	blk[0] = T4P_I | r.bn;
	memcpy(&blk[1], select_cmd, sizeof(select_cmd));
	zassert_is_null(t4p_frame(&r, blk, 1U + sizeof(select_cmd)), "a late answer was sent");
	zassert_equal(h.calls, 1U);
	zassert_equal(r.left, 0U, "the session ends on a late answer");
}

ZTEST(ce_apdu, test_s_deselect_sends_the_card_to_sleep)
{
	const uint8_t desel[1] = {T4P_S_DESL};
	const struct fake_rf_sent *s;
	struct t4p r;

	start_4a(&r, &apdu_card);
	s = t4p_frame(&r, desel, 1U);
	zassert_not_null(s);
	zassert_equal(s->tx[0], T4P_S_DESL);
	zassert_equal(r.left, 1U);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP);
}

ZTEST(ce_apdu, test_a_new_activation_starts_from_rats)
{
	uint8_t rsp[8];
	size_t len;
	struct t4p r;

	start_4a(&r, &apdu_card);
	zassert_equal(t4p_apdu(&r, select_cmd, sizeof(select_cmd), rsp, sizeof(rsp), &len), 0);
	ce_step(FAKE_RF_STEP_FIELD_OFF, NULL, 0U);
	ce_expect_event(&ce_stack, NFCS_EVT_CE_DEACTIVATED);
	ce_expect_event(&ce_stack, NFCS_EVT_FIELD);
	ce_activate(&ce_stack);
	(void)rats(&r, T4P_PARAM);
	zassert_equal(t4p_apdu(&r, select_cmd, sizeof(select_cmd), rsp, sizeof(rsp), &len), 0);
	zassert_equal(h.calls, 2U);
}

ZTEST(ce_apdu, test_frames_too_small_for_iso_dep_are_refused)
{
	const struct nfcs_discovery_cfg c = {.listen = &apdu_card};

	zassert_equal(nfcs_start(&ce_small_stack, &c), -ENOTSUP);
}

ZTEST_SUITE(ce_apdu, NULL, NULL, before, ce_after, NULL);
