/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6.2 (SENSB_RES, Table 28),
 *          8.6.2 (SENSF_RES, Table 45) and 9.6.2 (INVENTORY_RES, Table 52): the identities
 */

/*
 * The frame kind on NFC-B, NFC-F and NFC-V over the fake radio that listens
 * on all four technologies: the listener each starts, what reaches the
 * handler, what is sent, and what the actions do there.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static struct {
	enum nfcs_ce_action action;
	uint8_t rsp[CONFIG_NFC_STACK_CE_FRAME_MAX];
	size_t rsp_bits;
	unsigned int calls;
	uint8_t cmd[CONFIG_NFC_STACK_CE_FRAME_MAX];
	size_t cmd_len;
} h;

static enum nfcs_ce_action handler(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	h.calls++;
	h.cmd_len = cmd_len;
	memcpy(h.cmd, cmd, MIN(cmd_len, sizeof(h.cmd)));
	memcpy(rsp, h.rsp, MIN(rsp_cap, sizeof(h.rsp)));
	*rsp_bits = h.rsp_bits;
	return h.action;
}

/* Identities: any values do (the test's own choice). */
static const struct nfcs_listen_b id_b = {
	.nfcid0 = {0x11, 0x22, 0x33, 0x44},
	.application_data = {0x00, 0x00, 0x00, 0x00},
};
static const struct nfcs_listen_f id_f = {
	.system_code = {0x12, 0xFC},
	.nfcid2 = {0x02, 0xFE, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06},
	.pad = {0},
};
static const struct nfcs_listen_v id_v = {
	.dsfid = 0x00,
	.uid = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0xE0},
};

/*
 * With a Protocol Info (Table 30): 106 kbit/s only; FSCI 8, Type 4B; FWI 7, ADC 01b, DID; SFGI 3.
 * And Protocol Info of lengths Table 28 does not allow (2 and 5 bytes).
 */
static const struct nfcs_listen_b id_b_pi = {
	.nfcid0 = {0x11, 0x22, 0x33, 0x44},
	.application_data = {0xA1, 0xA2, 0xA3, 0xA4},
	.protocol_info = {0x00, 0x81, 0x75, 0x30},
	.protocol_info_len = 4U,
};
static const struct nfcs_listen_b id_b_pi_short = {
	.nfcid0 = {0x11, 0x22, 0x33, 0x44},
	.protocol_info = {0x00, 0x81},
	.protocol_info_len = 2U,
};
static const struct nfcs_listen_b id_b_pi_long = {
	.nfcid0 = {0x11, 0x22, 0x33, 0x44},
	.protocol_info = {0x00, 0x81, 0x75, 0x30},
	.protocol_info_len = 5U,
};

NFCS_CE_FRAME_B_DEFINE(bfv_card_b, &id_b, handler, NULL);
NFCS_CE_FRAME_B_DEFINE(bfv_card_b_pi, &id_b_pi, handler, NULL);
NFCS_CE_FRAME_B_DEFINE(bfv_card_b_pi_short, &id_b_pi_short, handler, NULL);
NFCS_CE_FRAME_B_DEFINE(bfv_card_b_pi_long, &id_b_pi_long, handler, NULL);
NFCS_CE_FRAME_F_DEFINE(bfv_card_f, &id_f, handler, NULL);
NFCS_CE_FRAME_V_DEFINE(bfv_card_v, &id_v, handler, NULL);
NFCS_CE_FRAME_B_DEFINE(bfv_card_b_no_id, NULL, handler, NULL);
NFCS_CE_FRAME_F_DEFINE(bfv_card_f_no_id, NULL, handler, NULL);
NFCS_CE_FRAME_V_DEFINE(bfv_card_v_no_id, NULL, handler, NULL);
NFCS_CE_FRAME_F_DEFINE(bfv_card_f_no_fn, &id_f, NULL, NULL);
NFCS_CE_FRAME_A_DEFINE(bfv_card_a, &ce_id_t2t, handler, NULL);

/* A frame: for NFC-F its LEN byte first (rf.h); any payload does. */
static const uint8_t cmd[6] = {0x06, 0x06, 0x02, 0xFE, 0x01, 0x02};

static void before(void *f)
{
	ce_before(f);
	memset(&h, 0, sizeof(h));
	h.action = NFCS_CE_SEND;
	h.rsp[0] = 0x03;
	h.rsp[1] = 0x07;
	h.rsp[2] = 0x00;
	h.rsp_bits = 24U;
}

static void start_active(const struct nfcs_ce_profile *p)
{
	const struct nfcs_discovery_cfg cfg = {.listen = p};

	zassert_equal(nfcs_start(&ce_bfv_stack, &cfg), 0);
	ce_activate(&ce_bfv_stack);
}

static void expect_listener(const struct nfcs_ce_profile *p, enum nfcs_tech tech,
			    enum fake_rf_op op, enum nfcs_bitrate rate)
{
	start_active(p);
	zassert_equal(nfcs_ce_profile_kind(p), NFCS_CE_FRAME);
	zassert_equal(nfcs_ce_profile_tech(p), tech);
	zassert_equal(ce_fake.calls[op], 1U, "the listener of the technology was not started");
	if (op != FAKE_RF_OP_LISTEN_START_A) {
		zassert_equal(ce_fake.calls[FAKE_RF_OP_LISTEN_START_A], 0U);
	}
	zassert_equal(ce_fake.listen_tech, tech);
	zassert_equal(ce_fake.tech, tech);
	zassert_equal(ce_fake.tx_rate, rate, "tx rate %u", ce_fake.tx_rate);
	zassert_equal(ce_fake.rx_rate, rate, "rx rate %u", ce_fake.rx_rate);
}

ZTEST(ce_frame_bfv, test_nfc_b_listens_with_its_identity)
{
	expect_listener(&bfv_card_b, NFCS_TECH_B, FAKE_RF_OP_LISTEN_START_B, NFCS_BITRATE_106);
	zassert_mem_equal(ce_fake.id_b.nfcid0, id_b.nfcid0, 4);
	/* No Protocol Info stated: the radio chooses it (rf.h, struct nfcs_listen_b). */
	zassert_equal(ce_fake.id_b.protocol_info_len, 0U);
}

/* rf.h, struct nfcs_listen_b: a stated Protocol Info reaches the radio with the identity. */
ZTEST(ce_frame_bfv, test_nfc_b_protocol_info_reaches_the_radio)
{
	expect_listener(&bfv_card_b_pi, NFCS_TECH_B, FAKE_RF_OP_LISTEN_START_B, NFCS_BITRATE_106);
	zassert_mem_equal(ce_fake.id_b.nfcid0, id_b_pi.nfcid0, 4);
	zassert_mem_equal(ce_fake.id_b.application_data, id_b_pi.application_data, 4);
	zassert_equal(ce_fake.id_b.protocol_info_len, 4U);
	zassert_mem_equal(ce_fake.id_b.protocol_info, id_b_pi.protocol_info, 4);
}

/* Table 28: Protocol Info is 3 or 4 bytes; any other stated length is -EINVAL, radio untouched. */
ZTEST(ce_frame_bfv, test_a_protocol_info_of_another_length_is_einval)
{
	const struct nfcs_discovery_cfg c1 = {.listen = &bfv_card_b_pi_short};
	const struct nfcs_discovery_cfg c2 = {.listen = &bfv_card_b_pi_long};

	zassert_equal(nfcs_start(&ce_bfv_stack, &c1), -EINVAL);
	zassert_equal(nfcs_start(&ce_bfv_stack, &c2), -EINVAL);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

ZTEST(ce_frame_bfv, test_nfc_f_listens_at_212_with_its_identity)
{
	expect_listener(&bfv_card_f, NFCS_TECH_F, FAKE_RF_OP_LISTEN_START_F, NFCS_BITRATE_212);
	zassert_mem_equal(ce_fake.id_f.nfcid2, id_f.nfcid2, 8);
}

ZTEST(ce_frame_bfv, test_nfc_v_listens_with_its_identity)
{
	expect_listener(&bfv_card_v, NFCS_TECH_V, FAKE_RF_OP_LISTEN_START_V, NFCS_BITRATE_V_26);
	zassert_mem_equal(ce_fake.id_v.uid, id_v.uid, 8);
}

ZTEST(ce_frame_bfv, test_an_identity_and_a_handler_are_required)
{
	const struct nfcs_discovery_cfg c1 = {.listen = &bfv_card_b_no_id};
	const struct nfcs_discovery_cfg c2 = {.listen = &bfv_card_f_no_id};
	const struct nfcs_discovery_cfg c3 = {.listen = &bfv_card_v_no_id};
	const struct nfcs_discovery_cfg c4 = {.listen = &bfv_card_f_no_fn};

	zassert_equal(nfcs_start(&ce_bfv_stack, &c1), -EINVAL);
	zassert_equal(nfcs_start(&ce_bfv_stack, &c2), -EINVAL);
	zassert_equal(nfcs_start(&ce_bfv_stack, &c3), -EINVAL);
	zassert_equal(nfcs_start(&ce_bfv_stack, &c4), -EINVAL);
	zassert_equal(ce_fake.calls_total, 0U, "the radio was touched");
}

static void expect_exchange(const struct nfcs_ce_profile *p)
{
	const struct fake_rf_sent *s;
	bool left;

	start_active(p);
	s = ce_frame(&ce_bfv_stack, cmd, sizeof(cmd) * 8U, &left);
	zassert_equal(h.calls, 1U);
	zassert_equal(h.cmd_len, sizeof(cmd));
	zassert_mem_equal(h.cmd, cmd, sizeof(cmd));
	zassert_not_null(s);
	zassert_false(left);
	zassert_equal(s->flags, NFCS_RF_TX_CRC, "flags %x", s->flags);
	zassert_equal(s->tx_bits, 24U);
	zassert_mem_equal(s->tx, h.rsp, 3);
}

ZTEST(ce_frame_bfv, test_nfc_b_frames_go_to_the_handler)
{
	expect_exchange(&bfv_card_b);
}

ZTEST(ce_frame_bfv, test_nfc_f_frames_go_to_the_handler)
{
	expect_exchange(&bfv_card_f);
}

ZTEST(ce_frame_bfv, test_nfc_v_frames_go_to_the_handler)
{
	expect_exchange(&bfv_card_v);
}

ZTEST(ce_frame_bfv, test_a_frame_that_looks_like_slp_req_goes_to_the_handler_on_nfc_b)
{
	/* 50h 00h is SLP_REQ on NFC-A only; NFC-B gets no NFC-A rule (ce.h). */
	static const uint8_t slp[2] = {0x50, 0x00};
	bool left;

	start_active(&bfv_card_b);
	zassert_not_null(ce_frame(&ce_bfv_stack, slp, 16U, &left));
	zassert_equal(h.calls, 1U);
	zassert_false(left);
}

ZTEST(ce_frame_bfv, test_a_short_answer_is_not_sent_outside_nfc_a)
{
	bool left;

	h.rsp_bits = 4U;
	start_active(&bfv_card_f);
	zassert_is_null(ce_frame(&ce_bfv_stack, cmd, sizeof(cmd) * 8U, &left));
	zassert_false(left);
}

ZTEST(ce_frame_bfv, test_go_sleep_on_nfc_b_sleeps)
{
	bool left;

	h.action = NFCS_CE_GO_SLEEP;
	start_active(&bfv_card_b);
	zassert_is_null(ce_frame(&ce_bfv_stack, cmd, sizeof(cmd) * 8U, &left));
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_SLEEP);
}

ZTEST(ce_frame_bfv, test_go_sleep_on_nfc_f_and_nfc_v_is_idle)
{
	bool left;

	h.action = NFCS_CE_GO_SLEEP;
	start_active(&bfv_card_f);
	zassert_is_null(ce_frame(&ce_bfv_stack, cmd, sizeof(cmd) * 8U, &left));
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE);
	zassert_equal(nfcs_stop(&ce_bfv_stack), 0);
	fake_rf_reset_all(&ce_fake);

	start_active(&bfv_card_v);
	zassert_is_null(ce_frame(&ce_bfv_stack, cmd, sizeof(cmd) * 8U, &left));
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE);
}

ZTEST(ce_frame_bfv, test_go_idle_and_silent)
{
	bool left;

	h.action = NFCS_CE_SILENT;
	start_active(&bfv_card_v);
	zassert_is_null(ce_frame(&ce_bfv_stack, cmd, sizeof(cmd) * 8U, &left));
	zassert_false(left);
	h.action = NFCS_CE_GO_IDLE;
	zassert_is_null(ce_frame(&ce_bfv_stack, cmd, sizeof(cmd) * 8U, &left));
	zassert_true(left);
	zassert_equal(ce_fake.listener, FAKE_RF_LISTENER_IDLE);
}

ZTEST(ce_frame_bfv, test_nfc_a_frame_kind_still_listens_on_nfc_a)
{
	expect_listener(&bfv_card_a, NFCS_TECH_A, FAKE_RF_OP_LISTEN_START_A, NFCS_BITRATE_106);
}

ZTEST_SUITE(ce_frame_bfv, NULL, NULL, before, ce_after, NULL);
