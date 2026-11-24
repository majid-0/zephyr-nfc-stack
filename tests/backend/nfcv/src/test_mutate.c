/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 9.6 (Table 50, Reqs 9.6.2.1,
 *          9.6.2.3 and 9.6.2.5); NFC Forum Type 5 Tag Technical Specification 1.0 Tables 13
 *          and 14; backend/digital/activity_nfcv.h (the contract under test)
 */

/* Mutated INVENTORY_RES and commands into the NFC-V parsers (fixed seed). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "activity_nfcv.h"
#include "mutate.h"

/* The answer sits at the end of its buffer, so a read past it lands on the guard bytes. */
#define BODY 16U

static uint8_t gbuf[MUTATE_GUARD + BODY + MUTATE_GUARD];
#define BUF (&gbuf[MUTATE_GUARD])

static uint8_t variant[BODY];

/* INVENTORY_RES: RES_FLAG 00h, DSFID, the UID, least significant byte first, E0h last. */
static const uint8_t inv_seed[] = {0x00, 0x1B, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0xE0};

ZTEST(nfcv_mutate, test_inventory_res_gives_0_or_eproto)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_act_nfcv_device dev;
		size_t len = mutate_variant(&m, inv_seed, sizeof(inv_seed), 0U, variant, n);
		const uint8_t *res;
		int ret;

		memset(gbuf, MUTATE_GUARD_BYTE, sizeof(gbuf));
		memcpy(&BUF[BODY - len], variant, len);
		res = &BUF[BODY - len];
		memset(&dev, 0xA5, sizeof(dev));
		ret = nfcs_dig_nfcv_inventory_res(res, len, &dev);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == 0) {
			passed++;
			zassert_equal(len, 10U, "variant %u: length %zu", n, len);
			zassert_equal(res[0], 0x00U, "variant %u: RES_FLAG", n);
			zassert_equal(dev.uid[7], 0xE0U, "variant %u: UID byte 8", n);
			zassert_equal(dev.dsfid, res[1], "variant %u: DSFID", n);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(nfcv_mutate, test_write_alike_reads_only_the_command_code)
{
	/* A command: flags, command code, UID (8 bytes), block number. Type 5 Tag Table 14. */
	static const uint8_t cmd_seed[] = {0x22, 0x21, 1,    2,    3,    4,    5,   6,
					   7,    0xE0, 0x05, 0xAA, 0xBB, 0xCC, 0xDD};
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const size_t len = mutate_variant(&m, cmd_seed, sizeof(cmd_seed), 1U, variant, n);
		bool alike;

		memset(gbuf, MUTATE_GUARD_BYTE, sizeof(gbuf));
		memcpy(&BUF[BODY - len], variant, len);
		alike = nfcs_dig_nfcv_write_alike(&BUF[BODY - len], len);
		/* Table 13: only the four Write-Alike codes, none without a code byte. */
		if (alike) {
			zassert_true(len >= 2U, "variant %u: no code byte", n);
			zassert_true((BUF[BODY - len + 1U] == 0x21U) ||
					     (BUF[BODY - len + 1U] == 0x22U) ||
					     (BUF[BODY - len + 1U] == 0x31U) ||
					     (BUF[BODY - len + 1U] == 0x32U),
				     "variant %u: code %02x", n, BUF[BODY - len + 1U]);
		}
	}
}

ZTEST_SUITE(nfcv_mutate, NULL, NULL, NULL, NULL, NULL);
