/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 (SENSB_RES), 9.5.2 and 9.6
 *          (NFC-V UID, INVENTORY_RES) and 15.6 (ATTRIB); NFC Forum Type 4 Tag Operation 3.0
 *          (2014-01-23) section 4.3 (NLEN); NFC Forum NDEF 1.0 section 3.2 and RTD Text 1.0
 *          section 3 (the record of the cases); ISO/IEC 15693-3:2019 clause 7.3 (READ SINGLE
 *          BLOCK, code 20h); NFC Forum Digital Protocol 2.3 sections 8.4 (LEN) and 8.6.2 (NFCID2,
 *          Table 46)
 */

/*
 * An application's test: NFC-B, NFC-F and NFC-V cards of the public card model in the field of the
 * emulated ST25R3916B and of the emulated PN7160, found and used through the public calls only.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/test/card_model.h>

#define FIND_TIMEOUT K_SECONDS(5)

/* The stacks of test_ndef.c: a node has one stack (stack.h). */
extern struct nfcs_stack st_stack;
extern struct nfcs_stack nci_stack;

static const struct device *const st = DEVICE_DT_GET(DT_NODELABEL(nfc_st));
static const struct device *const nci = DEVICE_DT_GET(DT_NODELABEL(nfc_nci));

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

static const struct nfcs_target *find(struct nfcs_stack *stack, const struct device *reader,
				      uint32_t techs, enum nfcs_tech tech, enum nfcs_protocol proto)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = techs};
	struct nfcs_event evt = {0};
	int ret;

	zassert_ok(nfcs_card_model_place(reader, &card));
	zassert_ok(nfcs_start(stack, &cfg));
	ret = nfcs_process(stack, &evt, FIND_TIMEOUT);
	zassert_ok(ret, "nfcs_process: %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND, "event %d", evt.type);
	zassert_equal(evt.target->tech, tech);
	zassert_equal(evt.target->protocol, proto, "protocol %d", evt.target->protocol);
	return evt.target;
}

static void end(struct nfcs_stack *stack, const struct device *reader)
{
	zassert_ok(nfcs_stop(stack));
	zassert_ok(nfcs_card_model_remove(reader));
}

/* A Type 4B card: found with NFC-B, its SENSB_RES and ATTRIB response as data, NDEF read. */
static void type_4b_card_is_found_and_read(struct nfcs_stack *stack, const struct device *reader)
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

	t = find(stack, reader, NFCS_TECH_BIT(NFCS_TECH_B), NFCS_TECH_B, NFCS_PROTO_ISO_DEP);
	zassert_equal(t->id_len, 4U);
	zassert_mem_equal(t->id, b_id.nfcid0, 4U);
	b = nfcs_target_nfcb(t);
	zassert_not_null(b);
	zassert_equal(b->sensb_res_len, 11U);
	zassert_mem_equal(b->sensb_res, b_id.nfcid0, 4U);
	zassert_mem_equal(&b->sensb_res[4], b_id.app, 4U);
	zassert_equal(b->attrib_res_len, 1U);
	zassert_equal(b->attrib_res[0], 0x00U);

	zassert_ok(nfcs_rw_read_ndef(stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(msg_hi));
	zassert_mem_equal(buf, msg_hi, sizeof(msg_hi));
	end(stack, reader);
}

ZTEST(card_model_bv, test_type_4b_card_is_found_and_read)
{
	type_4b_card_is_found_and_read(&st_stack, st);
}

ZTEST(card_model_bv, test_pn7160_type_4b_card_is_found_and_read)
{
	type_4b_card_is_found_and_read(&nci_stack, nci);
}

/* A Type B card without ISO-DEP: no protocol above NFC-B, its frames carried as they are. */
static void type_b_card_without_iso_dep(struct nfcs_stack *stack, const struct device *reader)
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
	t = find(stack, reader, NFCS_TECH_BIT(NFCS_TECH_B), NFCS_TECH_B, NFCS_PROTO_NONE);
	zassert_mem_equal(t->id, b_id.nfcid0, 4U);
	b = nfcs_target_nfcb(t);
	zassert_not_null(b);
	zassert_equal(b->sensb_res_len, 11U);
	zassert_equal(b->attrib_res_len, 0U, "no ATTRIB was sent");

	zassert_ok(nfcs_rw_exchange(stack, &xfer));
	zassert_equal(xfer.rx_len, 2U);
	zassert_equal(rx[0], 0xC5U);
	zassert_equal(rx[1], 0x02U);
	end(stack, reader);
}

ZTEST(card_model_bv, test_type_b_card_without_iso_dep_is_found_and_exchanged)
{
	type_b_card_without_iso_dep(&st_stack, st);
}

ZTEST(card_model_bv, test_pn7160_type_b_card_without_iso_dep_is_found_and_exchanged)
{
	type_b_card_without_iso_dep(&nci_stack, nci);
}

/* An NFC-V card: found by INVENTORY_REQ, its UID as the identifier, a command answered. */
static void nfc_v_card(struct nfcs_stack *stack, const struct device *reader)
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
	t = find(stack, reader, NFCS_TECH_BIT(NFCS_TECH_V), NFCS_TECH_V, NFCS_PROTO_T5T);
	zassert_equal(t->id_len, 8U);
	zassert_mem_equal(t->id, v_id.uid, 8U);

	zassert_ok(nfcs_rw_exchange(stack, &xfer));
	zassert_equal(xfer.rx_len, 2U);
	zassert_equal(rx[0], 0xDDU);
	zassert_equal(rx[1], 0x04U);
	end(stack, reader);
}

ZTEST(card_model_bv, test_nfc_v_card_is_found_and_exchanged)
{
	nfc_v_card(&st_stack, st);
}

ZTEST(card_model_bv, test_pn7160_nfc_v_card_is_found_and_exchanged)
{
	nfc_v_card(&nci_stack, nci);
}

/* A command of an NFC-F card, LEN first: the answer is LEN, the code + 1 and the last byte. */
static enum nfcs_card_model_action echo_f(void *user, const uint8_t *cmd, size_t n, uint8_t *rsp,
					  size_t cap, size_t *bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cap);
	rsp[0] = 3U;
	rsp[1] = (uint8_t)(cmd[1] + 1U);
	rsp[2] = cmd[n - 1U];
	*bits = 24U;
	return NFCS_CARD_MODEL_SEND;
}

/*
 * An NFC-F card: found by SENSF_REQ, its NFCID2 as the identifier (02FEh: Type 3 Tag Platform,
 * Digital 2.3 Table 46), a command answered: the card sees and answers it LEN first (section
 * 8.4), the application above the stack without LEN.
 */
static void nfc_f_card(struct nfcs_stack *stack, const struct device *reader)
{
	static const struct nfcs_card_model_f f_id = {
		.system_code = {0x12U, 0xFCU},
		.nfcid2 = {0x02U, 0xFEU, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U, 0x36U},
		.pad = {0x00U, 0xF0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U},
	};
	/* The payload: the stack puts LEN in front and takes it off the answer. */
	static const uint8_t cmd[] = {0x06U, 0x01U, 0x09U};
	uint8_t rx[8];
	struct nfcs_xfer xfer = {.tx = cmd,
				 .tx_len = sizeof(cmd),
				 .rx = rx,
				 .rx_cap = sizeof(rx),
				 .timeout = K_MSEC(100)};
	const struct nfcs_target *t;

	zassert_ok(nfcs_card_model_init_f_frame(&card, &f_id, echo_f, NULL));
	t = find(stack, reader, NFCS_TECH_BIT(NFCS_TECH_F), NFCS_TECH_F, NFCS_PROTO_T3T);
	zassert_equal(t->id_len, 8U);
	zassert_mem_equal(t->id, f_id.nfcid2, 8U);

	zassert_ok(nfcs_rw_exchange(stack, &xfer));
	zassert_equal(xfer.rx_len, 2U, "%zu bytes", xfer.rx_len);
	zassert_equal(rx[0], 0x07U);
	zassert_equal(rx[1], 0x09U);
	end(stack, reader);
}

ZTEST(card_model_bv, test_nfc_f_card_is_found_and_exchanged)
{
	nfc_f_card(&st_stack, st);
}

ZTEST(card_model_bv, test_pn7160_nfc_f_card_is_found_and_exchanged)
{
	nfc_f_card(&nci_stack, nci);
}

static void after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_stop(&st_stack);
	(void)nfcs_stop(&nci_stack);
	(void)nfcs_card_model_remove(st);
	(void)nfcs_card_model_remove(nci);
}

ZTEST_SUITE(card_model_bv, NULL, NULL, NULL, after, NULL);
