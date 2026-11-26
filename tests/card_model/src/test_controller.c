/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 8.2 and 8.3 (what the Frame and ISO-DEP RF Interfaces
 *          carry); NFC Forum Digital Protocol 2.3 (2021-08-03) Table 21
 */

/* The entry points a controller emulator calls: frames without CRC_A, whole APDUs. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "air.h"

static struct nfcs_card_model card;
static uint8_t mem[64];
static const struct nfcs_card_model_a t2_id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x00U,
	.nfcid1 = {0x04U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U},
	.nfcid1_len = 7U,
};
static const struct nfcs_card_model_a iso_id = {
	.sens_res = {0x04U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1 = {0x08U, 0x01U, 0x02U, 0x03U},
	.nfcid1_len = 4U,
	.fwi = 4U,
};

static enum nfcs_card_model_action sw(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				      size_t rsp_cap, size_t *rsp_len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(rsp_cap);
	rsp[0] = 0x90U;
	rsp[1] = (uint8_t)cmd_len;
	*rsp_len = 2U;
	return NFCS_CARD_MODEL_SEND;
}

ZTEST(card_model_controller, test_t2t_frames)
{
	uint8_t rsp[CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX];
	size_t bits = 0U;

	for (size_t i = 0U; i < sizeof(mem); i++) {
		mem[i] = (uint8_t)~i;
	}
	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, mem, sizeof(mem), false));
	zassert_equal(nfcs_card_model_frame_a(&card, (const uint8_t[]){0x30U, 0x00U}, 2U, rsp,
					      sizeof(rsp), &bits),
		      NFCS_CARD_MODEL_REPLY_NONE, "not selected");
	nfcs_card_model_field(&card, true);
	nfcs_card_model_activated(&card);
	zassert_equal(nfcs_card_model_frame_a(&card, (const uint8_t[]){0x30U, 0x01U}, 2U, rsp,
					      sizeof(rsp), &bits),
		      NFCS_CARD_MODEL_REPLY_SEND);
	zassert_equal(bits, 128U);
	zassert_mem_equal(rsp, &mem[4], 16);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_CORRUPT, 0U, 1U);
	zassert_equal(nfcs_card_model_frame_a(&card, (const uint8_t[]){0x30U, 0x01U}, 2U, rsp,
					      sizeof(rsp), &bits),
		      NFCS_CARD_MODEL_REPLY_CORRUPT);
	/* SLP_REQ on the Frame RF Interface: no answer, asleep. */
	zassert_equal(nfcs_card_model_frame_a(&card, (const uint8_t[]){0x50U, 0x00U}, 2U, rsp,
					      sizeof(rsp), &bits),
		      NFCS_CARD_MODEL_REPLY_NONE);
	zassert_equal(nfcs_card_model_frame_a(&card, (const uint8_t[]){0x30U, 0x01U}, 2U, rsp,
					      sizeof(rsp), &bits),
		      NFCS_CARD_MODEL_REPLY_NONE);
	nfcs_card_model_activated(&card);
	zassert_equal(nfcs_card_model_frame_a(&card, (const uint8_t[]){0x30U, 0x01U}, 2U, rsp,
					      sizeof(rsp), &bits),
		      NFCS_CARD_MODEL_REPLY_SEND);
}

ZTEST(card_model_controller, test_apdus)
{
	uint8_t rsp[CONFIG_NFC_STACK_TEST_CARD_MODEL_APDU_MAX];
	uint8_t ats[NFCS_CARD_MODEL_ATS_MAX];
	size_t n = 0U;
	struct nfcs_card_model_stats st;

	zassert_ok(nfcs_card_model_init_apdu(&card, &iso_id, sw, NULL));
	zassert_equal(nfcs_card_model_ats(&card, ats, sizeof(ats)), 4U);
	zassert_equal(ats[2], 0x40U, "TB(1): FWI 4, SFGI 0");
	nfcs_card_model_field(&card, true);
	zassert_equal(nfcs_card_model_apdu(&card, (const uint8_t[]){1U, 2U, 3U}, 3U, rsp,
					   sizeof(rsp), &n),
		      NFCS_CARD_MODEL_REPLY_NONE, "not activated");
	nfcs_card_model_activated(&card);
	zassert_equal(nfcs_card_model_apdu(&card, (const uint8_t[]){1U, 2U, 3U}, 3U, rsp,
					   sizeof(rsp), &n),
		      NFCS_CARD_MODEL_REPLY_SEND);
	zassert_equal(n, 2U);
	zassert_equal(rsp[1], 3U);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_SILENT, 0U, 1U);
	zassert_equal(nfcs_card_model_apdu(&card, (const uint8_t[]){1U}, 1U, rsp, sizeof(rsp), &n),
		      NFCS_CARD_MODEL_REPLY_NONE);
	nfcs_card_model_deactivated(&card);
	zassert_equal(nfcs_card_model_apdu(&card, (const uint8_t[]){1U}, 1U, rsp, sizeof(rsp), &n),
		      NFCS_CARD_MODEL_REPLY_NONE);
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.commands, 2U);
	zassert_equal(st.activations, 1U);
	zassert_equal(st.frames, 0U);
}

static enum nfcs_card_model_action echo(void *user, const uint8_t *cmd, size_t n, uint8_t *rsp,
					size_t cap, size_t *bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cap);
	rsp[0] = (uint8_t)~cmd[0];
	rsp[1] = cmd[n - 1U];
	*bits = 16U;
	return NFCS_CARD_MODEL_SEND;
}

static const struct nfcs_card_model_b b_id = {
	.nfcid0 = {0x08U, 0x41U, 0x42U, 0x43U},
	.app = {0xA0U, 0xA1U, 0xA2U, 0xA3U},
	.slot = 1U,
	.fsci = 8U,
	.fwi = 8U,
};
static const struct nfcs_card_model_f f_id = {
	.system_code = {0x12U, 0xFCU},
	.nfcid2 = {0x02U, 0xFEU, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U, 0x36U},
	.pad = {0x00U, 0xF0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U},
};
static const struct nfcs_card_model_v v_id = {
	.uid = {0x13U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0x04U, 0xE0U},
	.dsfid = 0x07U,
};

/*
 * What a controller's discovery reports of a card (NCI 2.0 Tables 70, 72, 74): the SENSB_RES from
 * byte 2 (Digital 2.3 Table 28: NFCID0, Application Data, Protocol Info of Tables 29 to 35), the
 * SENSF_RES bytes 2 to 17 (Table 45: NFCID2, PAD0 to PAD2), the INVENTORY_RES (Table 52). An NFC-A
 * card has none.
 */
ZTEST(card_model_controller, test_poll_res)
{
	uint8_t res[16];

	zassert_ok(nfcs_card_model_init_b_apdu(&card, &b_id, sw, NULL));
	zassert_equal(nfcs_card_model_poll_res(&card, res, sizeof(res)), 11U);
	zassert_mem_equal(res, b_id.nfcid0, 4U);
	zassert_mem_equal(&res[4], b_id.app, 4U);
	zassert_equal(res[8], 0x00U, "106 kbit/s only");
	/* FSCI is fitted to the frame buffer: only Protocol_Type is the card's own here. */
	zassert_equal(res[9] & 0x0FU, 0x01U, "Type 4B");
	zassert_equal(res[10], 0x80U, "FWI 8");
	zassert_ok(nfcs_card_model_init_b_frame(&card, &b_id, echo, NULL));
	zassert_equal(nfcs_card_model_poll_res(&card, res, sizeof(res)), 11U);
	zassert_equal(res[9] & 0x0FU, 0x00U, "no ISO-DEP");

	zassert_ok(nfcs_card_model_init_f_frame(&card, &f_id, echo, NULL));
	zassert_equal(nfcs_card_model_poll_res(&card, res, sizeof(res)), 16U);
	zassert_mem_equal(res, f_id.nfcid2, 8U);
	zassert_mem_equal(&res[8], f_id.pad, 8U);

	zassert_ok(nfcs_card_model_init_v_frame(&card, &v_id, echo, NULL));
	zassert_equal(nfcs_card_model_poll_res(&card, res, sizeof(res)), 10U);
	zassert_equal(res[0], 0x00U, "RES_FLAG");
	zassert_equal(res[1], v_id.dsfid);
	zassert_mem_equal(&res[2], v_id.uid, 8U);
	zassert_equal(nfcs_card_model_poll_res(&card, res, 9U), 0U, "no room");

	zassert_ok(nfcs_card_model_init_apdu(&card, &iso_id, sw, NULL));
	zassert_equal(nfcs_card_model_poll_res(&card, res, sizeof(res)), 0U);
}

/* An NFC-B ISO-DEP card the controller activated (it sent ATTRIB): APDUs to the function. */
ZTEST(card_model_controller, test_nfc_b_apdus)
{
	uint8_t rsp[CONFIG_NFC_STACK_TEST_CARD_MODEL_APDU_MAX];
	size_t n = 0U;

	zassert_ok(nfcs_card_model_init_b_apdu(&card, &b_id, sw, NULL));
	nfcs_card_model_field(&card, true);
	nfcs_card_model_activated(&card);
	zassert_equal(
		nfcs_card_model_apdu(&card, (const uint8_t[]){1U, 2U}, 2U, rsp, sizeof(rsp), &n),
		NFCS_CARD_MODEL_REPLY_SEND);
	zassert_equal(n, 2U);
	zassert_equal(rsp[1], 2U);
}

ZTEST_SUITE(card_model_controller, NULL, NULL, NULL, NULL, NULL);
