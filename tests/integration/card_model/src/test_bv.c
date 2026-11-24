/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 (SENSB_RES), 9.5.2 and 9.6
 *          (NFC-V UID, INVENTORY_RES) and 15.6 (ATTRIB); NFC Forum Type 4 Tag Operation 3.0
 *          (2014-01-23) section 4.3 (NLEN); NFC Forum NDEF 1.0 section 3.2 and RTD Text 1.0
 *          section 3 (the record of the cases); ISO/IEC 15693-3:2019 clause 7.3 (READ SINGLE
 *          BLOCK, code 20h)
 */

/*
 * An application's test: NFC-B and NFC-V cards of the public card model in the field of the
 * emulated ST25R3916B, found and used through the public calls only.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/test/card_model.h>

#define FIND_TIMEOUT K_SECONDS(5)

/* The stack of test_ndef.c: a node has one stack (stack.h). */
extern struct nfcs_stack st_stack;

static const struct device *const reader = DEVICE_DT_GET(DT_NODELABEL(nfc_st));

/* A Text record "hi", language "en": NDEF 1.0 section 3.2, RTD Text 1.0 section 3. */
static const uint8_t msg_hi[] = {0xD1, 0x01, 0x05, 0x54, 0x02, 0x65, 0x6E, 0x68, 0x69};

static const struct nfcs_card_model_b b_id = {
	.nfcid0 = {0x08U, 0x41U, 0x42U, 0x43U},
	.app = {0xA0U, 0xA1U, 0xA2U, 0xA3U},
	.slot = 1U,
	.fsci = 8U,
	.fwi = 8U,
};
static const struct nfcs_card_model_v v_id = {
	.uid = {0x13U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0x04U, 0xE0U},
	.dsfid = 0x07U,
};

static struct nfcs_card_model card;
static uint8_t t4_file[128];
static struct nfcs_card_model_t4t t4;

/* Frame level: the card returns the command's first byte complemented and its last byte. */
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

static const struct nfcs_target *find(uint32_t techs, enum nfcs_tech tech, enum nfcs_protocol proto)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = techs};
	struct nfcs_event evt = {0};
	int ret;

	zassert_ok(nfcs_card_model_place(reader, &card));
	zassert_ok(nfcs_start(&st_stack, &cfg));
	ret = nfcs_process(&st_stack, &evt, FIND_TIMEOUT);
	zassert_ok(ret, "nfcs_process: %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND, "event %d", evt.type);
	zassert_equal(evt.target->tech, tech);
	zassert_equal(evt.target->protocol, proto, "protocol %d", evt.target->protocol);
	return evt.target;
}

static void end(void)
{
	zassert_ok(nfcs_stop(&st_stack));
	zassert_ok(nfcs_card_model_remove(reader));
}

/* A Type 4B card: found with NFC-B, its SENSB_RES and ATTRIB response as data, NDEF read. */
ZTEST(card_model_bv, test_type_4b_card_is_found_and_read)
{
	const struct nfcs_nfcb_params *b;
	const struct nfcs_target *t;
	uint8_t buf[64];
	size_t len = 0U;

	(void)memset(t4_file, 0, sizeof(t4_file));
	t4_file[1] = sizeof(msg_hi); /* NLEN */
	(void)memcpy(&t4_file[2], msg_hi, sizeof(msg_hi));
	zassert_ok(nfcs_card_model_t4t_init(&t4, t4_file, sizeof(t4_file), false));
	zassert_ok(nfcs_card_model_init_b_apdu(&card, &b_id, nfcs_card_model_t4t_apdu, &t4));

	t = find(NFCS_TECH_BIT(NFCS_TECH_B), NFCS_TECH_B, NFCS_PROTO_ISO_DEP);
	zassert_equal(t->id_len, 4U);
	zassert_mem_equal(t->id, b_id.nfcid0, 4U);
	b = nfcs_target_nfcb(t);
	zassert_not_null(b);
	zassert_equal(b->sensb_res_len, 11U);
	zassert_mem_equal(b->sensb_res, b_id.nfcid0, 4U);
	zassert_mem_equal(&b->sensb_res[4], b_id.app, 4U);
	zassert_equal(b->attrib_res_len, 1U);
	zassert_equal(b->attrib_res[0], 0x00U);

	zassert_ok(nfcs_rw_read_ndef(&st_stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(msg_hi));
	zassert_mem_equal(buf, msg_hi, sizeof(msg_hi));
	end();
}

/* A Type B card without ISO-DEP: no protocol above NFC-B, its frames carried as they are. */
ZTEST(card_model_bv, test_type_b_card_without_iso_dep_is_found_and_exchanged)
{
	static const uint8_t cmd[] = {0x3AU, 0x01U, 0x02U};
	const struct nfcs_nfcb_params *b;
	const struct nfcs_target *t;
	uint8_t rx[8];
	struct nfcs_xfer xfer = {.tx = cmd,
				 .tx_len = sizeof(cmd),
				 .rx = rx,
				 .rx_cap = sizeof(rx),
				 .timeout = K_MSEC(100)};

	zassert_ok(nfcs_card_model_init_b_frame(&card, &b_id, echo, NULL));
	t = find(NFCS_TECH_BIT(NFCS_TECH_B), NFCS_TECH_B, NFCS_PROTO_NONE);
	zassert_mem_equal(t->id, b_id.nfcid0, 4U);
	b = nfcs_target_nfcb(t);
	zassert_not_null(b);
	zassert_equal(b->sensb_res_len, 11U);
	zassert_equal(b->attrib_res_len, 0U, "no ATTRIB was sent");

	zassert_ok(nfcs_rw_exchange(&st_stack, &xfer));
	zassert_equal(xfer.rx_len, 2U);
	zassert_equal(rx[0], 0xC5U);
	zassert_equal(rx[1], 0x02U);
	end();
}

/* An NFC-V card: found by INVENTORY_REQ, its UID as the identifier, a command answered. */
ZTEST(card_model_bv, test_nfc_v_card_is_found_and_exchanged)
{
	/* READ_SINGLE_BLOCK, addressed, block 4: flags 22h, code 20h, the UID, the block number. */
	uint8_t cmd[11] = {0x22U, 0x20U};
	uint8_t rx[8];
	struct nfcs_xfer xfer = {.tx = cmd,
				 .tx_len = sizeof(cmd),
				 .rx = rx,
				 .rx_cap = sizeof(rx),
				 .timeout = K_MSEC(100)};
	const struct nfcs_target *t;

	(void)memcpy(&cmd[2], v_id.uid, sizeof(v_id.uid));
	cmd[10] = 0x04U;
	zassert_ok(nfcs_card_model_init_v_frame(&card, &v_id, echo, NULL));
	t = find(NFCS_TECH_BIT(NFCS_TECH_V), NFCS_TECH_V, NFCS_PROTO_T5T);
	zassert_equal(t->id_len, 8U);
	zassert_mem_equal(t->id, v_id.uid, 8U);

	zassert_ok(nfcs_rw_exchange(&st_stack, &xfer));
	zassert_equal(xfer.rx_len, 2U);
	zassert_equal(rx[0], 0xDDU);
	zassert_equal(rx[1], 0x04U);
	end();
}

static void after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_stop(&st_stack);
	(void)nfcs_card_model_remove(reader);
}

ZTEST_SUITE(card_model_bv, NULL, NULL, NULL, after, NULL);
