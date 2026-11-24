/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.5.2, 9.6 (Tables 50 to 52),
 *          18.6;
 *          NFC Forum Activity 2.3 (2023-02-03) sections 9.2 and 9.3.7;
 *          NFC Forum Type 5 Tag 1.0 (2018) Tables 3, 10, 13 and 15
 */

/*
 * activity_nfcv.h over the ST25R3916B radio on the emulated chip, with NFC-V
 * tags (tests/support/nfcv_tag.h) in its field, and the Type 5 tag layer
 * reading and writing through nfcs_dig_nfcv_exchange().
 */

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rf.h>

#include "activity_nfcv.h"
#include "nfcv_tag.h"
#include "st25r3916_emul_bfv.h"
#include "t5t.h"
#include "t5t_tag.h"

#define CHIP_NODE DT_NODELABEL(nfc)

static const struct nfcs_rf *const rf = NFCS_RF_DT_GET(CHIP_NODE);
static const struct emul *const chip = EMUL_DT_GET(CHIP_NODE);

static struct nfcv_tag tags[3];
static struct t5t_tag mem;

/* UIDs, least significant byte first; the low nibbles of byte 0 give the 16 slot mode slot. */
static const uint8_t uid_a[8] = {0x13, 0x11, 0x11, 0x11, 0x11, 0x11, 0x04, 0xE0};
static const uint8_t uid_b[8] = {0x17, 0x22, 0x22, 0x22, 0x22, 0x22, 0x04, 0xE0};
/* Shares uid_a's slot in the first round (nibble 3), differs in the next (2 against 1). */
static const uint8_t uid_c[8] = {0x23, 0x33, 0x33, 0x33, 0x33, 0x33, 0x04, 0xE0};

static void field_up(void)
{
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_act_nfcv_mode(rf));
	zassert_ok(nfcs_rf_field(rf, true));
	/* GTV (Digital 2.3 Table 112). */
	k_usleep(NFCS_DIG_NFCV_GT_US);
}

static void nfcv_before(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	st25r3916_emul_cards_clear(chip);
}

static void nfcv_after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	st25r3916_emul_cards_clear(chip);
}

ZTEST_SUITE(nfcv, NULL, NULL, nfcv_before, nfcv_after, NULL);

/* Table 50 and Reqs 9.6.1.6, 9.6.1.8, 9.6.1.10. */
ZTEST(nfcv, test_inventory_req_bytes)
{
	uint8_t b[NFCS_DIG_NFCV_INV_REQ_MAX];

	zassert_equal(nfcs_dig_nfcv_inventory_req(b, true, 0U, 0U), 3);
	zassert_mem_equal(b, ((uint8_t[]){0x26, 0x01, 0x00}), 3);
	zassert_equal(nfcs_dig_nfcv_inventory_req(b, false, 4U, 0xFAU), 4);
	zassert_mem_equal(b, ((uint8_t[]){0x06, 0x01, 0x04, 0x0A}), 4, "padded with 0");
	zassert_equal(nfcs_dig_nfcv_inventory_req(b, false, 12U, 0xABCU), 5);
	zassert_mem_equal(b, ((uint8_t[]){0x06, 0x01, 0x0C, 0xBC, 0x0A}), 5);
	zassert_equal(nfcs_dig_nfcv_inventory_req(b, false, 60U, UINT64_MAX), 11);
	zassert_equal(b[10], 0x0F);
	zassert_equal(nfcs_dig_nfcv_inventory_req(b, false, 61U, 0U), -EINVAL);
	zassert_equal(nfcs_dig_nfcv_inventory_req(b, true, 64U, UINT64_MAX), 11);
	zassert_equal(b[10], 0xFF);
	zassert_equal(nfcs_dig_nfcv_inventory_req(b, true, 65U, 0U), -EINVAL);
	zassert_equal(nfcs_dig_nfcv_inventory_req(NULL, true, 0U, 0U), -EINVAL);
}

/* Table 52, Reqs 9.6.2.1, 9.6.2.3, 9.6.2.5. */
ZTEST(nfcv, test_inventory_res_check)
{
	uint8_t r[10] = {0x00, 0x5A, 0x13, 0x11, 0x11, 0x11, 0x11, 0x11, 0x04, 0xE0};
	struct nfcs_act_nfcv_device d;

	zassert_ok(nfcs_dig_nfcv_inventory_res(r, sizeof(r), &d));
	zassert_equal(d.dsfid, 0x5A);
	zassert_mem_equal(d.uid, uid_a, 8);
	zassert_equal(nfcs_dig_nfcv_inventory_res(r, 9U, &d), -EPROTO);
	r[0] = 0x01;
	zassert_equal(nfcs_dig_nfcv_inventory_res(r, sizeof(r), &d), -EPROTO);
	r[0] = 0x00;
	r[9] = 0xE1;
	zassert_equal(nfcs_dig_nfcv_inventory_res(r, sizeof(r), &d), -EPROTO);
}

/* Type 5 Tag 1.0 Table 13. */
ZTEST(nfcv, test_write_alike)
{
	static const uint8_t yes[] = {0x21, 0x22, 0x31, 0x32};
	static const uint8_t no[] = {0x01, 0x20, 0x23, 0x2B, 0x30, 0x33};

	for (size_t i = 0; i < ARRAY_SIZE(yes); i++) {
		zassert_true(nfcs_dig_nfcv_write_alike((const uint8_t[]){0x22, yes[i]}, 2));
	}
	for (size_t i = 0; i < ARRAY_SIZE(no); i++) {
		zassert_false(nfcs_dig_nfcv_write_alike((const uint8_t[]){0x22, no[i]}, 2));
	}
	zassert_false(nfcs_dig_nfcv_write_alike((const uint8_t[]){0x22}, 1));
}

/* Activity 2.3 section 9.2: none, one, and two tags (a collision is an answer). */
ZTEST(nfcv, test_detect)
{
	field_up();
	zassert_equal(nfcs_act_nfcv_detect(rf), -ETIMEDOUT);
	nfcv_tag_init(&tags[0], uid_a, NULL);
	zassert_ok(nfcv_tag_add(chip, &tags[0]));
	zassert_ok(nfcs_act_nfcv_detect(rf));
	nfcv_tag_init(&tags[1], uid_b, NULL);
	zassert_ok(nfcv_tag_add(chip, &tags[1]));
	zassert_ok(nfcs_act_nfcv_detect(rf));
}

/* One tag: Symbols 0, 2, 18, one INVENTORY_REQ. */
ZTEST(nfcv, test_resolve_one)
{
	struct nfcs_act_nfcv_result res;

	nfcv_tag_init(&tags[0], uid_a, NULL);
	tags[0].dsfid = 0x77;
	zassert_ok(nfcv_tag_add(chip, &tags[0]));
	field_up();
	zassert_ok(nfcs_act_nfcv_resolve(rf, 4U, &res));
	zassert_equal(res.count, 1U);
	zassert_false(res.coll_pend);
	zassert_mem_equal(res.dev[0].uid, uid_a, 8);
	zassert_equal(res.dev[0].dsfid, 0x77);
	zassert_equal(tags[0].inventories, 1U);
	zassert_equal(tags[0].eofs, 0U);

	/* Nothing in the field. */
	st25r3916_emul_cards_clear(chip);
	zassert_ok(nfcs_act_nfcv_resolve(rf, 4U, &res));
	zassert_equal(res.count, 0U);
}

/* Two tags in different slots: one round of 16 slots finds both. */
ZTEST(nfcv, test_resolve_two_in_one_round)
{
	struct nfcs_act_nfcv_result res;

	nfcv_tag_init(&tags[0], uid_a, NULL);
	nfcv_tag_init(&tags[1], uid_b, NULL);
	zassert_ok(nfcv_tag_add(chip, &tags[0]));
	zassert_ok(nfcv_tag_add(chip, &tags[1]));
	field_up();
	zassert_ok(nfcs_act_nfcv_resolve(rf, 4U, &res));
	zassert_equal(res.count, 2U);
	zassert_false(res.coll_pend);
	/* Slot 3 before slot 7. */
	zassert_mem_equal(res.dev[0].uid, uid_a, 8);
	zassert_mem_equal(res.dev[1].uid, uid_b, 8);
	/* The 1 slot INVENTORY_REQ, the 16 slot one, 15 Isolated EoFs. */
	zassert_equal(tags[0].inventories, 2U);
	zassert_equal(tags[0].eofs, 15U);
}

/* Two tags share slot 3: a second round with MASK_LEN 4, mask 3, separates them. */
ZTEST(nfcv, test_resolve_slot_collision)
{
	struct nfcs_act_nfcv_result res;

	nfcv_tag_init(&tags[0], uid_a, NULL);
	nfcv_tag_init(&tags[1], uid_b, NULL);
	nfcv_tag_init(&tags[2], uid_c, NULL);
	for (size_t i = 0; i < 3; i++) {
		zassert_ok(nfcv_tag_add(chip, &tags[i]));
	}
	field_up();
	zassert_ok(nfcs_act_nfcv_resolve(rf, 4U, &res));
	zassert_equal(res.count, 3U);
	zassert_false(res.coll_pend);
	zassert_mem_equal(res.dev[0].uid, uid_b, 8, "slot 7 in round 1");
	zassert_mem_equal(res.dev[1].uid, uid_a, 8, "slot 1 in round 2");
	zassert_mem_equal(res.dev[2].uid, uid_c, 8, "slot 2 in round 2");
	zassert_equal(tags[2].inventories, 3U);
}

/* CON_DEVICES_LIMIT_V: 1 stops at the first, 0 only reports the collision. */
ZTEST(nfcv, test_resolve_limits)
{
	struct nfcs_act_nfcv_result res;

	nfcv_tag_init(&tags[0], uid_a, NULL);
	nfcv_tag_init(&tags[1], uid_b, NULL);
	zassert_ok(nfcv_tag_add(chip, &tags[0]));
	zassert_ok(nfcv_tag_add(chip, &tags[1]));
	field_up();
	zassert_ok(nfcs_act_nfcv_resolve(rf, 1U, &res));
	zassert_equal(res.count, 1U);
	zassert_ok(nfcs_act_nfcv_resolve(rf, 0U, &res));
	zassert_equal(res.count, 0U);
	zassert_true(res.coll_pend);
	zassert_equal(nfcs_act_nfcv_resolve(rf, NFCS_ACT_NFCV_DEVICES_MAX + 1U, &res), -EINVAL);
}

/*
 * A Type 5 tag of 64 blocks of 4 bytes: CC E1h 40h 10h 00h, NDEF Message TLV
 * of 5 bytes, Terminator (Type 5 Tag 1.0 Tables 3, 10).
 */
static void t5t_up(void)
{
	static const uint8_t tlvs[] = {0x03, 0x05, 0xD1, 0x01, 0x01, 0x54, 0x00, 0xFE};

	t5t_tag_init(&mem, 64U, 4U, uid_a);
	t5t_tag_cc4(&mem, 0xE1, 0x40, 0x10, 0x00);
	t5t_tag_put(&mem, 4U, tlvs, sizeof(tlvs));
	nfcv_tag_init(&tags[0], uid_a, &mem);
	zassert_ok(nfcv_tag_add(chip, &tags[0]));
	field_up();
}

/* The Type 5 layer over the exchange: found by inventory, read, written, read back. */
ZTEST(nfcv, test_type_5_read_and_write)
{
	static const uint8_t msg[] = {0xD1, 0x01, 0x03, 0x54, 0x02, 0x65, 0x6E};
	struct nfcs_act_nfcv_result res;
	uint8_t buf[32];
	size_t len = 0U;

	t5t_up();
	zassert_ok(nfcs_act_nfcv_resolve(rf, 1U, &res));
	zassert_equal(res.count, 1U);
	zassert_ok(nfcs_t5t_read_ndef(nfcs_dig_nfcv_exchange, (void *)rf, res.dev[0].uid, buf,
				      sizeof(buf), &len));
	zassert_equal(len, 5U);
	zassert_mem_equal(buf, ((uint8_t[]){0xD1, 0x01, 0x01, 0x54, 0x00}), 5);
	zassert_ok(nfcs_t5t_write_ndef(nfcs_dig_nfcv_exchange, (void *)rf, res.dev[0].uid, msg,
				       sizeof(msg)));
	zassert_ok(nfcs_t5t_read_ndef(nfcs_dig_nfcv_exchange, (void *)rf, res.dev[0].uid, buf,
				      sizeof(buf), &len));
	zassert_equal(len, sizeof(msg));
	zassert_mem_equal(buf, msg, sizeof(msg));
	zassert_equal(mem.uid_mismatch, 0U);
}

/*
 * Two Type 5 tags in the field, both kept by the resolution: every command carries a UID, so
 * the second can be read while the first answers none of them.
 */
ZTEST(nfcv, test_type_5_second_of_two_is_read_by_its_uid)
{
	static const uint8_t tlvs_a[] = {0x03, 0x05, 0xD1, 0x01, 0x01, 0x54, 0x00, 0xFE};
	static const uint8_t tlvs_b[] = {0x03, 0x04, 0xD1, 0x01, 0x00, 0x54, 0xFE};
	static struct t5t_tag mem_b;
	struct nfcs_act_nfcv_result res;
	uint8_t buf[32];
	size_t len = 0U;

	t5t_tag_init(&mem, 64U, 4U, uid_a);
	t5t_tag_cc4(&mem, 0xE1, 0x40, 0x10, 0x00);
	t5t_tag_put(&mem, 4U, tlvs_a, sizeof(tlvs_a));
	t5t_tag_init(&mem_b, 64U, 4U, uid_b);
	t5t_tag_cc4(&mem_b, 0xE1, 0x40, 0x10, 0x00);
	t5t_tag_put(&mem_b, 4U, tlvs_b, sizeof(tlvs_b));
	nfcv_tag_init(&tags[0], uid_a, &mem);
	nfcv_tag_init(&tags[1], uid_b, &mem_b);
	zassert_ok(nfcv_tag_add(chip, &tags[0]));
	zassert_ok(nfcv_tag_add(chip, &tags[1]));
	field_up();

	zassert_ok(nfcs_act_nfcv_resolve(rf, 4U, &res));
	zassert_equal(res.count, 2U);
	zassert_ok(nfcs_t5t_read_ndef(nfcs_dig_nfcv_exchange, (void *)rf, res.dev[1].uid, buf,
				      sizeof(buf), &len));
	zassert_equal(len, 4U);
	zassert_mem_equal(buf, ((uint8_t[]){0xD1, 0x01, 0x00, 0x54}), 4);
	zassert_equal(mem.reads, 0U, "the first tag was not read");
	zassert_true(mem.uid_mismatch > 0U, "and stayed silent");
	zassert_true(mem_b.reads > 0U);
	zassert_equal(mem_b.uid_mismatch, 0U);
	zassert_ok(nfcs_t5t_read_ndef(nfcs_dig_nfcv_exchange, (void *)rf, res.dev[0].uid, buf,
				      sizeof(buf), &len));
	zassert_equal(len, 5U);
	zassert_true(mem.reads > 0U);
}

/* Digital 2.3 section 18.6: two resends after a timeout; a third silence is -ETIMEDOUT. */
ZTEST(nfcv, test_exchange_retries)
{
	uint8_t cmd[NFCS_T5T_CMD_MAX];
	uint8_t rx[8];
	struct nfcs_xfer x = {
		.rx = rx, .rx_cap = sizeof(rx), .timeout = K_MSEC(NFCS_T5T_XFER_TIMEOUT_MS)};
	int n;

	t5t_up();
	n = nfcs_t5t_build_read(cmd, uid_a, 1U, 1U);
	zassert_true(n > 0);
	x.tx = cmd;
	x.tx_len = (size_t)n;

	tags[0].drop = NFCS_DIG_NFCV_RETRY;
	tags[0].requests = 0U;
	zassert_ok(nfcs_dig_nfcv_exchange((void *)rf, &x));
	zassert_equal(tags[0].requests, NFCS_DIG_NFCV_RETRY + 1U);
	zassert_equal(x.rx_len, 5U, "RES_FLAG and one block");

	tags[0].drop = NFCS_DIG_NFCV_RETRY + 1U;
	tags[0].requests = 0U;
	zassert_equal(nfcs_dig_nfcv_exchange((void *)rf, &x), -ETIMEDOUT);
	zassert_equal(tags[0].requests, NFCS_DIG_NFCV_RETRY + 1U);
}

/*
 * K_FOREVER and K_NO_WAIT are refused at the entry with -EINVAL, nothing sent
 * (ARCHITECTURE-target section 5, Timing; xfer.h): the wait is bounded by a
 * finite timeout or by nothing at all.
 */
ZTEST(nfcv, test_exchange_refuses_forever_and_no_wait)
{
	const k_timeout_t bad[] = {K_FOREVER, K_NO_WAIT};
	uint8_t cmd[NFCS_T5T_CMD_MAX];
	uint8_t rx[8];
	struct nfcs_xfer x = {.rx = rx, .rx_cap = sizeof(rx)};
	int n;

	t5t_up();
	n = nfcs_t5t_build_read(cmd, uid_a, 1U, 1U);
	zassert_true(n > 0);
	x.tx = cmd;
	x.tx_len = (size_t)n;
	for (size_t k = 0; k < ARRAY_SIZE(bad); k++) {
		x.timeout = bad[k];
		tags[0].requests = 0U;
		zassert_equal(nfcs_dig_nfcv_exchange((void *)rf, &x), -EINVAL, "timeout %u",
			      (unsigned int)k);
		zassert_equal(tags[0].requests, 0U, "a frame went out");
	}
	x.timeout = K_MSEC(NFCS_T5T_XFER_TIMEOUT_MS);
	zassert_ok(nfcs_dig_nfcv_exchange((void *)rf, &x), "the refusal changed the state");
}

/* A Write-Alike Command with the Option_flag needs a Special Frame, which this radio lacks. */
ZTEST(nfcv, test_option_flag_write_needs_special_frame)
{
	static const uint8_t data[4] = {1, 2, 3, 4};
	uint8_t cmd[NFCS_T5T_CMD_MAX];
	uint8_t rx[8];
	struct nfcs_xfer x = {
		.rx = rx, .rx_cap = sizeof(rx), .timeout = K_MSEC(NFCS_T5T_XFER_TIMEOUT_MS)};
	int n;

	t5t_up();
	n = nfcs_t5t_build_write(cmd, uid_a, 2U, data, 4U);
	zassert_true(n > 0);
	cmd[0] |= 0x40U;
	x.tx = cmd;
	x.tx_len = (size_t)n;
	tags[0].requests = 0U;
	zassert_equal(nfcs_dig_nfcv_exchange((void *)rf, &x), -ENOTSUP);
	zassert_equal(tags[0].requests, 0U);
}

static void v_abort_fire(struct k_timer *t)
{
	ARG_UNUSED(t);
	nfcs_rf_abort(rf);
}

static K_TIMER_DEFINE(v_abort_timer, v_abort_fire, NULL);

/*
 * An abort of the radio during a collision resolution of three tags (several
 * rounds of 16 slots) ends it with -ECANCELED within 30 ms, the run model's
 * bound.
 */
ZTEST(nfcv, test_resolve_aborted)
{
	struct nfcs_act_nfcv_result res;
	int64_t t0;

	nfcv_tag_init(&tags[0], uid_a, NULL);
	nfcv_tag_init(&tags[1], uid_b, NULL);
	nfcv_tag_init(&tags[2], uid_c, NULL);
	for (size_t i = 0; i < 3; i++) {
		zassert_ok(nfcv_tag_add(chip, &tags[i]));
	}
	field_up();
	k_timer_start(&v_abort_timer, K_USEC(500), K_NO_WAIT);
	t0 = k_uptime_get();
	zassert_equal(nfcs_act_nfcv_resolve(rf, 4U, &res), -ECANCELED);
	zassert_true(k_uptime_get() - t0 < 30);
}
