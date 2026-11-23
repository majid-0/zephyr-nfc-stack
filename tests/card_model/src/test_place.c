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
	struct nfcs_card_model b;

	zassert_ok(nfcs_card_model_init_t2t(&one, &a, mem, sizeof(mem), false));
	zassert_equal(nfcs_card_model_place(not_a_reader, &one), -ENODEV);
	zassert_equal(nfcs_card_model_on(not_a_reader), NULL);
	b = one;
	b.tech = NFCS_CARD_MODEL_TECH_B;
	zassert_equal(nfcs_card_model_place(st, &b), -ENOTSUP);
	zassert_equal(nfcs_card_model_place(nci, &b), -ENOTSUP);
}

ZTEST_SUITE(card_model_place, NULL, NULL, NULL, after, NULL);
