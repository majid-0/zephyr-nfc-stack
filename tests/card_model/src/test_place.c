/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Which card is on which antenna: the two emulated readers of the image. */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <nfc_stack/test/card_model.h>

static const struct device *const st = DEVICE_DT_GET(DT_NODELABEL(nfc_st));
static const struct device *const nci = DEVICE_DT_GET(DT_NODELABEL(nfc_nci));
static const struct device *const not_a_reader = DEVICE_DT_GET(DT_NODELABEL(emul_gpio));

static uint8_t mem[64];
static struct nfcs_card_model one;
static struct nfcs_card_model two;
static const struct nfcs_card_model_a a = {
	.sens_res = {0x04U, 0x00U},
	.nfcid1 = {0x08U, 0x01U, 0x02U, 0x03U},
	.nfcid1_len = 4U,
};

static void after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_card_model_remove(st);
	(void)nfcs_card_model_remove(nci);
}

ZTEST(card_model_place, test_place_and_remove_on_both)
{
	zassert_ok(nfcs_card_model_init_t2t(&one, &a, mem, sizeof(mem), false));
	zassert_ok(nfcs_card_model_init_t2t(&two, &a, mem, sizeof(mem), false));
	zassert_is_null(nfcs_card_model_on(st));
	zassert_ok(nfcs_card_model_place(st, &one));
	zassert_equal(nfcs_card_model_on(st), &one);
	zassert_ok(nfcs_card_model_place(nci, &two));
	zassert_equal(nfcs_card_model_on(nci), &two);
	zassert_equal(nfcs_card_model_place(nci, &one), -EBUSY, "one antenna at a time");
	zassert_ok(nfcs_card_model_place(st, &one), "again on its own antenna");
	zassert_equal(nfcs_card_model_place(st, &two), -EBUSY);
	zassert_ok(nfcs_card_model_remove(nci));
	zassert_ok(nfcs_card_model_place(st, &two), "one replaced by two");
	zassert_equal(nfcs_card_model_on(st), &two);
	zassert_ok(nfcs_card_model_place(nci, &one), "one is free again");
	zassert_ok(nfcs_card_model_remove(st));
	zassert_is_null(nfcs_card_model_on(st));
	zassert_ok(nfcs_card_model_place(st, NULL));
}

ZTEST(card_model_place, test_refusals)
{
	zassert_ok(nfcs_card_model_init_t2t(&one, &a, mem, sizeof(mem), false));
	zassert_equal(nfcs_card_model_place(not_a_reader, &one), -ENODEV);
	zassert_equal(nfcs_card_model_on(not_a_reader), NULL);
}

static enum nfcs_card_model_action no_answer(void *user, const uint8_t *cmd, size_t n, uint8_t *rsp,
					     size_t cap, size_t *bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(n);
	ARG_UNUSED(rsp);
	ARG_UNUSED(cap);
	ARG_UNUSED(bits);
	return NFCS_CARD_MODEL_SILENT;
}

/* NFC-B and NFC-V cards go on the emulated ST25R3916 and on the emulated controller. */
ZTEST(card_model_place, test_nfc_b_and_v_cards_go_on_both)
{
	static const struct nfcs_card_model_b b_id = {
		.nfcid0 = {0x08U, 0x01U, 0x02U, 0x03U},
		.slot = 1U,
		.fsci = 5U,
		.fwi = 4U,
	};
	static const struct nfcs_card_model_v v_id = {
		.uid = {0x13U, 0x11U, 0x11U, 0x11U, 0x11U, 0x11U, 0x04U, 0xE0U},
	};

	zassert_ok(nfcs_card_model_init_b_frame(&one, &b_id, no_answer, NULL));
	zassert_ok(nfcs_card_model_init_v_frame(&two, &v_id, no_answer, NULL));
	zassert_ok(nfcs_card_model_place(st, &one));
	zassert_equal(nfcs_card_model_on(st), &one);
	zassert_ok(nfcs_card_model_place(st, &two), "V in place of B");
	zassert_equal(nfcs_card_model_on(st), &two);
	zassert_ok(nfcs_card_model_place(nci, &one));
	zassert_equal(nfcs_card_model_on(nci), &one);
	zassert_equal(nfcs_card_model_place(nci, &two), -EBUSY, "one antenna at a time");
	zassert_ok(nfcs_card_model_remove(st));
	zassert_is_null(nfcs_card_model_on(st));
	zassert_ok(nfcs_card_model_place(nci, &two), "V in place of B");
	zassert_equal(nfcs_card_model_on(nci), &two);
}

/* An NFC-F card goes on the emulated ST25R3916 and on the emulated controller. */
ZTEST(card_model_place, test_nfc_f_card_goes_on_both)
{
	static const struct nfcs_card_model_f f_id = {
		.system_code = {0x12U, 0xFCU},
		.nfcid2 = {0x02U, 0xFEU, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U},
	};

	zassert_ok(nfcs_card_model_init_f_frame(&one, &f_id, no_answer, NULL));
	zassert_ok(nfcs_card_model_place(st, &one));
	zassert_equal(nfcs_card_model_on(st), &one);
	zassert_ok(nfcs_card_model_remove(st));
	zassert_ok(nfcs_card_model_place(nci, &one));
	zassert_equal(nfcs_card_model_on(nci), &one);
}

ZTEST_SUITE(card_model_place, NULL, NULL, NULL, after, NULL);
