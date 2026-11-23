/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 20 and 54
 */

/*
 * Without CONFIG_NFC_STACK_DIGITAL_ISODEP: devices whose SEL_RES names
 * ISO-DEP are found and left alone, as before the ISO-DEP step, and Type 2
 * tags work as ever (Kconfig help of NFC_STACK_DIGITAL_ISODEP, and the
 * scenario of testcase.yaml that builds without it).
 */

#include "isodep_fixture.h"

ZTEST_SUITE(digital_isodep_off, NULL, NULL, iso_before, iso_after, NULL);

static const uint8_t id_a[] = {0x04, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36};
static const uint8_t id_b[] = {0x04, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46};

/* No frame starts with RATS's E0h (Digital 2.3 Table 54). */
static void expect_no_rats(uint32_t from)
{
	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		zassert_false(ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.tx_crc && ev.len == 2 &&
				      ev.bytes[0] == 0xE0,
			      "RATS sent at event %u", i);
	}
}

/* An ISO-DEP card alone: no event, no RATS, field off between polls. */
DTEST(digital_isodep_off, test_isodep_card_left_alone)
{
	iso_card_add(0, id_a, sizeof(id_a), DOC_SEL_RES_T4A);
	test_start();
	test_wait(K_MSEC(3 * TEST_PERIOD_MS), -EAGAIN);
	expect_no_rats(0);
	zassert_true(nfca_card_stats(&iso_cards[0].card)->activated >= 1, "it was selected");
	zassert_equal(iso_stats(0)->rats, 0);
	test_expect_idle_power();
}

/* An ISO-DEP card and a Type 2 tag: the tag is reported as before, as Type 2. */
DTEST(digital_isodep_off, test_type2_unaffected)
{
	struct nfcs_backend_event evt;
	uint8_t rx[16];

	iso_card_add(0, id_a, sizeof(id_a), DOC_SEL_RES_T4A_DEP);
	test_card_add(0, id_b, sizeof(id_b), NFCA_CARD_SEL_RES_T2T);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	test_expect_activated(&evt, id_b, sizeof(id_b));
	zassert_ok(test_read(4, rx, K_MSEC(100)));
	zassert_mem_equal(rx, &test_memory[0][16], 16);
	zassert_ok(BE_API->deactivate(&test_be, NFCS_RELEASE_DROP));
	expect_no_rats(0);
	zassert_equal(iso_stats(0)->rats, 0);
}
