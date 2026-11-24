/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8 (Req 6.8.2.3:
 *          SEL_RES of a Type 2 tag); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31)
 *          section 5.1 (READ)
 */

/*
 * One image, three radios, three stacks defined with NFCS_STACK_DT_DEFINE()
 * on their nodes: the ST25R3916B stack and the PN7160 stack each find a
 * Type 2 tag in their emulated chip's field, and the NFCT stack emulates a
 * Type 2 tag that the NFCT model, as the reader, activates and reads.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#include "nci.h"
#include "nci_rf_tags.h"
#include "nfct_model.h"
#include "pn7160_emul.h"
#include "t2t_card.h"
#include "t2t_tag.h"

NFCS_STACK_DT_DEFINE(st_stack, DT_NODELABEL(nfc_st));
NFCS_STACK_DT_DEFINE(nci_stack, DT_NODELABEL(nfc_nci));
NFCS_STACK_DT_DEFINE(nfct_stack, DT_NODELABEL(nfct));

#define FIND_TIMEOUT K_SECONDS(10)
#define WAIT         K_MSEC(200)

static const struct emul *const st_emul = EMUL_DT_GET(DT_NODELABEL(nfc_st));
static const struct emul *const nci_emul = EMUL_DT_GET(DT_NODELABEL(nfc_nci));

static const uint8_t st_id[4] = {0x11, 0x22, 0x33, 0x44};
static const uint8_t nci_id[7] = {0x04, 0x51, 0x62, 0x73, 0x84, 0x95, 0xA6};

static struct t2t_tag st_tag;
static struct t2t_card st_card;
static struct t2t_tag nci_tag;
static struct nci_rf_t2t nci_join;

/* SENS_RES 44h 00h: double-size NFCID1; SEL_RES 00h: Type 2 tag. Digital 2.3 Req 6.8.2.3. */
static const struct nfcs_listen_a card_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
};

static uint8_t card_mem[64];

NFCS_CE_T2T_DEFINE(card, &card_id, card_mem, sizeof(card_mem), false);

static const struct nfcs_discovery_cfg poll_a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
static const struct nfcs_discovery_cfg listen_card = {.listen = &card};

/* READ of block 0. T2TOP section 5.1, Table 6. */
static const uint8_t read_0[2] = {0x30, 0x00};
#define READ_RESPONSE_LEN 16U

/* CC of a Type 2 tag: magic E1h, mapping 1.0, 48 data bytes, read and write 00h. T2TOP 6.1. */
static void t2t_image_with_cc(struct t2t_tag *tag)
{
	t2t_tag_init(tag, 16U);
	t2t_tag_set_cc(tag, 0xE1U, 0x10U, 0x06U, 0x00U);
}

static void expect_found(struct nfcs_stack *stack, const uint8_t *id, uint8_t len)
{
	struct nfcs_event evt = {0};
	int ret = nfcs_process(stack, &evt, FIND_TIMEOUT);

	zassert_ok(ret, "nfcs_process: %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND, "event %d", evt.type);
	zassert_not_null(evt.target);
	zassert_equal(evt.target->tech, NFCS_TECH_A);
	zassert_equal(evt.target->protocol, NFCS_PROTO_T2T);
	zassert_equal(evt.target->id_len, len, "id_len %u", evt.target->id_len);
	zassert_mem_equal(evt.target->id, id, len);
}

static void next_event_is(struct nfcs_stack *stack, enum nfcs_event_type type)
{
	struct nfcs_event evt = {0};
	int ret = nfcs_process(stack, &evt, WAIT);

	zassert_ok(ret, "nfcs_process: %d", ret);
	zassert_equal(evt.type, type, "event %d, wanted %d", evt.type, type);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&nfct_stack);
	(void)nfcs_stop(&nci_stack);
	(void)nfcs_stop(&st_stack);
	pn7160_emul_restart(nci_emul);
	/* An emulator restart is a power loss for the host. */
	nfcs_nci_power_lost(DEVICE_DT_GET(DT_NODELABEL(nfc_nci)));
	nfct_model_reset();
}

ZTEST(three_radios, test_each_node_has_what_it_needs)
{
	zassert_not_null(st_stack.backend, "ST25R3916B: no backend");
	zassert_not_null(nci_stack.backend, "PN7160: no backend");
	zassert_is_null(nfct_stack.backend, "NFCT: a backend");
	zassert_not_null(nfct_stack.rf, "NFCT: no radio");
	/* A stack on a radio only cannot poll. */
	zassert_equal(nfcs_start(&nfct_stack, &poll_a), -ENOTSUP);
}

ZTEST(three_radios, test_two_poll_and_one_emulates_at_once)
{
	struct nfct_model_frame sent;
	uint8_t resp[8];
	size_t resp_bits = 0U;
	uint8_t sel_res = 0xFFU;
	size_t before_read;
	int ret;

	for (size_t i = 0U; i < sizeof(card_mem); i++) {
		card_mem[i] = (uint8_t)(0xA0U + i);
	}
	t2t_image_with_cc(&st_tag);
	zassert_ok(t2t_card_attach(st_emul, &st_card, st_id, sizeof(st_id), &st_tag));
	t2t_image_with_cc(&nci_tag);
	zassert_ok(nci_rf_t2t_add(pn7160_emul_nci(nci_emul), 0, &nci_join, &nci_tag, nci_id,
				  sizeof(nci_id)));

	/* All three started at once. */
	zassert_ok(nfcs_start(&st_stack, &poll_a));
	zassert_ok(nfcs_start(&nci_stack, &poll_a));
	zassert_ok(nfcs_start(&nfct_stack, &listen_card));

	/* Two find their tags. */
	expect_found(&st_stack, st_id, sizeof(st_id));
	expect_found(&nci_stack, nci_id, sizeof(nci_id));

	/* The third is found by a reader, and answers a READ from its image. */
	nfct_model_field(true);
	next_event_is(&nfct_stack, NFCS_EVT_FIELD);
	zassert_ok(nfct_model_reader_activate(&sel_res));
	zassert_equal(sel_res, card_id.sel_res, "SEL_RES %02x", sel_res);
	next_event_is(&nfct_stack, NFCS_EVT_CE_ACTIVATED);
	before_read = nfct_model_sent_count();
	zassert_ok(nfct_model_reader_send(read_0, 16U, NFCT_MODEL_CRC, resp, sizeof(resp),
					  &resp_bits));
	for (int i = 0; (i < 20) && (nfct_model_sent_count() == before_read); i++) {
		struct nfcs_event evt;

		ret = nfcs_process(&nfct_stack, &evt, K_MSEC(10));
		zassert_true((ret == 0) || (ret == -EAGAIN), "nfcs_process: %d", ret);
	}
	zassert_equal(nfct_model_sent_count(), before_read + 1U, "no answer to READ");
	zassert_true(nfct_model_sent(nfct_model_sent_count() - 1U, &sent));
	zassert_equal(sent.bits, READ_RESPONSE_LEN * 8U, "%zu bits", sent.bits);
	zassert_true(sent.crc);
	zassert_mem_equal(sent.data, card_mem, READ_RESPONSE_LEN);

	/* And all three stop. */
	zassert_ok(nfcs_stop(&nfct_stack));
	zassert_ok(nfcs_stop(&nci_stack));
	zassert_ok(nfcs_stop(&st_stack));
}

ZTEST_SUITE(three_radios, NULL, NULL, before, NULL, NULL);
