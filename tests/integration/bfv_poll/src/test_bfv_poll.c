/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) section 9.2.3 (polling order);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6, 8.6, 9.6, 15.6;
 *          NFC Forum Type 5 Tag 1.0 (2018) Tables 3 and 10
 */

/*
 * The stack, on the digital backend over the ST25R3916B radio of the
 * emulated chip, finds NFC-B, NFC-F and NFC-V targets, and reads and writes
 * the NDEF message of a Type 5 tag through the public calls.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "nfcb_card.h"
#include "nfcf_card.h"
#include "nfcv_tag.h"
#include "st25r3916_emul.h"
#include "st25r3916_emul_bfv.h"
#include "t5t_tag.h"

#define CHIP_NODE DT_NODELABEL(nfc)

NFCS_STACK_DT_DEFINE(bfv_stack, CHIP_NODE);

static const struct emul *const chip = EMUL_DT_GET(CHIP_NODE);

static const uint8_t uid[8] = {0x13, 0x11, 0x11, 0x11, 0x11, 0x11, 0x04, 0xE0};
static struct nfcv_tag vtag;
static struct t5t_tag mem;
static struct nfcb_card bcard;
static struct nfcf_card fcard;

/* The card models of tests/backend/nfcbf behind the emulated chip's card interface. */
struct bridge {
	struct bf_card *card;
	enum nfcs_tech tech;
	enum nfcs_bitrate rate;
};
static struct bridge bridges[2];
static size_t nbridges;

static void bridge_field(void *ctx, bool on)
{
	struct bridge *b = ctx;

	if (b->card->field != NULL) {
		b->card->field(b->card, on);
	}
}

static bool bridge_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
			 struct st25r3916_emul_card_tx *tx)
{
	struct bridge *b = ctx;
	uint8_t ans[BF_FRAME_MAX];
	uint32_t start_fc = 0U;
	size_t n;

	if ((rx->data == NULL) || !rx->eod_ok) {
		return false;
	}
	n = b->card->frame(b->card, b->tech, b->rate, rx->data, rx->len, ans, &start_fc);
	if ((n == 0U) || (n > sizeof(tx->data))) {
		return false;
	}
	memcpy(tx->data, ans, n);
	tx->len = n;
	tx->delay_fc = MAX(start_fc, 1U);
	return true;
}

static void card_in(struct bf_card *card, enum nfcs_tech tech, enum nfcs_bitrate rate)
{
	struct bridge *b = &bridges[nbridges++];
	const struct st25r3916_emul_card c = {
		.tech = (tech == NFCS_TECH_B) ? ST25R3916_EMUL_CARD_B : ST25R3916_EMUL_CARD_F,
		.field = bridge_field,
		.frame = bridge_frame,
		.ctx = b,
	};

	b->card = card;
	b->tech = tech;
	b->rate = rate;
	zassert_ok(st25r3916_emul_card_add(chip, &c));
}

static void before(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_stop(&bfv_stack);
	st25r3916_emul_cards_clear(chip);
	st25r3916_emul_listeners_clear(chip);
	nbridges = 0U;
}

ZTEST_SUITE(bfv_poll, NULL, NULL, before, before, NULL);

static const struct nfcs_target *first_target(uint32_t techs)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = techs};
	struct nfcs_event ev;

	zassert_ok(nfcs_start(&bfv_stack, &cfg));
	for (int i = 0; i < 20; i++) {
		int ret = nfcs_process(&bfv_stack, &ev, K_MSEC(200));

		if ((ret == 0) && (ev.type == NFCS_EVT_TARGET_FOUND)) {
			return ev.target;
		}
	}
	zassert_unreachable("no target found");
	return NULL;
}

/* A Type 5 tag: found as NFC-V, its UID as the identifier, NDEF read and written. */
ZTEST(bfv_poll, test_type_5_through_the_stack)
{
	static const uint8_t tlvs[] = {0x03, 0x05, 0xD1, 0x01, 0x01, 0x54, 0x00, 0xFE};
	static const uint8_t msg[] = {0xD1, 0x01, 0x03, 0x54, 0x02, 0x65, 0x6E};
	const struct nfcs_target *t;
	uint8_t buf[32];
	size_t len = 0U;

	t5t_tag_init(&mem, 64U, 4U, uid);
	t5t_tag_cc4(&mem, 0xE1, 0x40, 0x10, 0x00);
	t5t_tag_put(&mem, 4U, tlvs, sizeof(tlvs));
	nfcv_tag_init(&vtag, uid, &mem);
	zassert_ok(nfcv_tag_add(chip, &vtag));

	t = first_target(NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_V));
	zassert_equal(t->tech, NFCS_TECH_V);
	zassert_equal(t->protocol, NFCS_PROTO_T5T);
	zassert_equal(t->id_len, 8U);
	zassert_mem_equal(t->id, uid, 8U);

	zassert_ok(nfcs_rw_read_ndef(&bfv_stack, buf, sizeof(buf), &len));
	zassert_equal(len, 5U);
	zassert_ok(nfcs_rw_write_ndef(&bfv_stack, msg, sizeof(msg)));
	zassert_ok(nfcs_rw_read_ndef(&bfv_stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(msg));
	zassert_mem_equal(buf, msg, sizeof(msg));
	zassert_ok(nfcs_rw_release(&bfv_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&bfv_stack));
}

/* Manual selection: an NFC-V tag is the one candidate, chosen with its protocol and read. */
ZTEST(bfv_poll, test_type_5_manual_selection)
{
	static const uint8_t tlvs[] = {0x03, 0x05, 0xD1, 0x01, 0x01, 0x54, 0x00, 0xFE};
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_V),
					       .flags = NFCS_DISCOVERY_SELECT_MANUAL};
	const struct nfcs_target *t = NULL;
	struct nfcs_candidate cand[2];
	struct nfcs_event ev;
	uint8_t buf[32];
	size_t count = 0U;
	size_t len = 0U;
	int ret = -EAGAIN;

	t5t_tag_init(&mem, 64U, 4U, uid);
	t5t_tag_cc4(&mem, 0xE1, 0x40, 0x10, 0x00);
	t5t_tag_put(&mem, 4U, tlvs, sizeof(tlvs));
	nfcv_tag_init(&vtag, uid, &mem);
	zassert_ok(nfcv_tag_add(chip, &vtag));

	zassert_ok(nfcs_start(&bfv_stack, &cfg));
	for (int i = 0; (i < 20) && (ret != 0); i++) {
		ret = nfcs_process(&bfv_stack, &ev, K_MSEC(200));
	}
	zassert_ok(ret);
	zassert_equal(ev.type, NFCS_EVT_TARGETS_FOUND);
	zassert_equal(ev.count, 1U);

	zassert_ok(nfcs_targets(&bfv_stack, cand, ARRAY_SIZE(cand), &count));
	zassert_equal(count, 1U);
	zassert_equal(cand[0].tech, NFCS_TECH_V);
	zassert_equal(cand[0].id_len, 8U);
	zassert_mem_equal(cand[0].id, uid, 8U);
	zassert_equal(cand[0].protocols, BIT(NFCS_PROTO_T5T));

	zassert_equal(nfcs_select(&bfv_stack, 0U, NFCS_PROTO_T2T, K_MSEC(200), &t), -EINVAL);
	zassert_ok(nfcs_select(&bfv_stack, 0U, NFCS_PROTO_T5T, K_MSEC(200), &t));
	zassert_equal(t->tech, NFCS_TECH_V);
	zassert_equal(t->protocol, NFCS_PROTO_T5T);
	zassert_mem_equal(t->id, uid, 8U);

	zassert_ok(nfcs_rw_read_ndef(&bfv_stack, buf, sizeof(buf), &len));
	zassert_equal(len, 5U);
	zassert_ok(nfcs_rw_release(&bfv_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&bfv_stack));
}

/* A Type 4B card: found as an ISO-DEP target of NFC-B after ATTRIB, its NFCID0 as the identifier.
 */
ZTEST(bfv_poll, test_type_4b_found)
{
	const struct nfcs_target *t;

	memset(&bcard, 0, sizeof(bcard));
	bcard.nfcid0[0] = 0x01U;
	bcard.nfcid0[1] = 0x11U;
	bcard.nfcid0[2] = 0x22U;
	bcard.nfcid0[3] = 0x33U;
	/* FSCI 8, Protocol_Type 1 (Type 4B); FWI 4, no DID (Digital 2.3 Table 30). */
	bcard.proto[1] = 0x81U;
	bcard.proto[2] = 0x41U;
	nfcb_card_init(&bcard);
	card_in(&bcard.base, NFCS_TECH_B, NFCS_BITRATE_106);

	t = first_target(NFCS_TECH_BIT(NFCS_TECH_B));
	zassert_equal(t->tech, NFCS_TECH_B);
	zassert_equal(t->protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(t->id_len, 4U);
	zassert_mem_equal(t->id, bcard.nfcid0, 4U);
	zassert_equal(bcard.attribs, 1U);
	zassert_ok(nfcs_rw_release(&bfv_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&bfv_stack));
}

/* A Type 3 card: found as NFC-F at 212 kbit/s, its NFCID2 as the identifier. */
ZTEST(bfv_poll, test_type_3_found)
{
	const struct nfcs_target *t;

	memset(&fcard, 0, sizeof(fcard));
	fcard.nfcid2[0] = 0x02U;
	fcard.nfcid2[1] = 0xFEU;
	fcard.nfcid2[7] = 0x01U;
	fcard.sc[0] = 0x12U;
	fcard.sc[1] = 0xFCU;
	nfcf_card_init(&fcard);
	card_in(&fcard.base, NFCS_TECH_F, NFCS_BITRATE_212);

	t = first_target(NFCS_TECH_BIT(NFCS_TECH_F) | NFCS_TECH_BIT(NFCS_TECH_V));
	zassert_equal(t->tech, NFCS_TECH_F);
	zassert_equal(t->protocol, NFCS_PROTO_T3T);
	zassert_equal(t->id_len, 8U);
	zassert_mem_equal(t->id, fcard.nfcid2, 8U);
	zassert_ok(nfcs_rw_release(&bfv_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&bfv_stack));
}

/* A bit that names no technology is an argument error (stack.h). */
ZTEST(bfv_poll, test_unknown_technology_refused)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = BIT(NFCS_TECH_COUNT)};

	zassert_equal(nfcs_start(&bfv_stack, &cfg), -EINVAL);
}
