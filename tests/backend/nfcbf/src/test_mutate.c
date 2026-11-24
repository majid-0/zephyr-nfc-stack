/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 (Reqs 7.6.2.1 to 7.6.2.35,
 *          Tables 28 to 36), 7.9, 8.4, 8.6 (Table 45, Reqs 8.6.2.14 to 8.6.2.18) and 15.6
 *          (Reqs 15.6.2.5 to 15.6.2.8); backend/digital/digital_nfcb.h and digital_nfcf.h (the
 *          contracts under test)
 */

/* Mutated SENSB_RES, SLPB_RES, ATTRIB Response and SENSF_RES into their parsers (fixed seed). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "mutate.h"

#if defined(CONFIG_NFC_STACK_POLL_B)
#include "digital_nfcb.h"
#endif
#if defined(CONFIG_NFC_STACK_POLL_F)
#include "digital_nfcf.h"
#endif

#if defined(CONFIG_NFC_STACK_POLL_B) || defined(CONFIG_NFC_STACK_POLL_F)
/* The answer sits at the end of its buffer, so a read past it lands on the guard bytes. */
#define BODY 32U

static uint8_t gbuf[MUTATE_GUARD + BODY + MUTATE_GUARD];
#define BUF (&gbuf[MUTATE_GUARD])

static uint8_t variant[BODY];

/* Variant @p n of @p seed, flush against the trailing guard; gives its start and length. */
static const uint8_t *make(struct mutate *m, const uint8_t *seed, size_t seed_len, size_t len_at,
			   uint32_t n, size_t *len)
{
	*len = mutate_variant(m, seed, seed_len, len_at, variant, n);
	memset(gbuf, MUTATE_GUARD_BYTE, sizeof(gbuf));
	memcpy(&BUF[BODY - *len], variant, *len);
	return &BUF[BODY - *len];
}
#endif

#if defined(CONFIG_NFC_STACK_POLL_B)
/* SENSB_RES: 50h, NFCID0, Application Data, Protocol Info (FSCI 8, Type 4B, FWI 4, DID). Table 28.
 */
static const uint8_t sensb_seed[] = {0x50, 0x01, 0x02, 0x03, 0x04, 0xAA,
				     0xBB, 0xCC, 0xDD, 0x00, 0x81, 0x41};
/* The extended form, one more byte: SFGI 3. Table 28. */
static const uint8_t sensb_ext_seed[] = {0x50, 0x01, 0x02, 0x03, 0x04, 0xAA, 0xBB,
					 0xCC, 0xDD, 0x00, 0x81, 0x41, 0x30};

ZTEST(nfcbf_mutate, test_sensb_parse_gives_0_or_eproto)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const bool ext = (n % 2U) != 0U;
		struct nfcs_dig_nfcb_sensb res;
		size_t len;
		const uint8_t *rx = make(&m, ext ? sensb_ext_seed : sensb_seed,
					 ext ? sizeof(sensb_ext_seed) : sizeof(sensb_seed),
					 (n % 3U == 0U) ? 0U : 11U, n, &len);
		int ret;

		memset(&res, 0xA5, sizeof(res));
		ret = nfcs_dig_nfcb_sensb_parse(rx, len, &res);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == 0) {
			passed++;
			zassert_true((len == 12U) || (len == 13U), "variant %u: length %zu", n,
				     len);
			zassert_equal(rx[0], 0x50U, "variant %u", n);
			zassert_true(res.fsci <= 0x0CU, "variant %u: FSCI %u", n, res.fsci);
			/* Table 32: 16 to 4096 bytes, FSCI 0 to Ch. */
			zassert_true((res.fsc >= 16U) && (res.fsc <= 4096U), "variant %u: FSC %u",
				     n, res.fsc);
			zassert_true(res.fwi <= 14U, "variant %u: FWI %u", n, res.fwi);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(nfcbf_mutate, test_attrib_is_built_inside_its_buffer_from_a_parsed_sensb_res)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_dig_nfcb_sensb res;
		size_t len;
		const uint8_t *rx = make(&m, sensb_seed, sizeof(sensb_seed), 11U, n, &len);
		const uint32_t x = mutate_rand(&m);
		uint8_t out[NFCS_DIG_NFCB_ATTRIB_LEN + 2U * MUTATE_GUARD];
		uint8_t *buf = &out[MUTATE_GUARD];
		size_t built;

		if (nfcs_dig_nfcb_sensb_parse(rx, len, &res) != 0) {
			continue;
		}
		mutate_guard_set(buf, NFCS_DIG_NFCB_ATTRIB_LEN);
		built = nfcs_dig_nfcb_attrib(buf, &res, (uint8_t)(x % 16U),
					     (uint8_t)((x >> 8) % 20U));
		zassert_true((built == 0U) || (built == NFCS_DIG_NFCB_ATTRIB_LEN),
			     "variant %u: built %zu", n, built);
		zassert_true(mutate_guard_ok(buf, NFCS_DIG_NFCB_ATTRIB_LEN),
			     "variant %u: guard hit", n);
		/* The timing helpers read only the fields the parser filled. */
		(void)nfcs_dig_nfcb_attrib_fwt_fc(&res);
		(void)nfcs_dig_nfcb_after_attrib_fc(&res);
		(void)nfcs_dig_nfcb_attrib_did(&res, (uint8_t)(x >> 16));
	}
}

ZTEST(nfcbf_mutate, test_attrib_check_and_slpb_check_give_0_or_eproto)
{
	/* ATTRIB Response: MBLI and DID in one byte, then a Higher layer Response. Table 71. */
	static const uint8_t attrib_seed[] = {0x03, 0xAA, 0xBB};
	static const uint8_t slpb_seed[] = {0x00};
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const uint32_t x = mutate_rand(&m);
		size_t len;
		const uint8_t *rx;
		uint8_t mbli = 0xA5U;
		int ret;

		rx = make(&m, attrib_seed, sizeof(attrib_seed), 0U, n, &len);
		ret = nfcs_dig_nfcb_attrib_check(rx, len, (uint8_t)(x % 15U), &mbli);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == 0) {
			zassert_true(mbli <= 0x0FU, "variant %u: MBLI %u", n, mbli);
		}
		rx = make(&m, slpb_seed, sizeof(slpb_seed), 0U, n, &len);
		ret = nfcs_dig_nfcb_slpb_check(rx, len);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
	}
}
#endif /* CONFIG_NFC_STACK_POLL_B */

#if defined(CONFIG_NFC_STACK_POLL_F)
/* SENSF_RES: LEN 12h, 01h, NFCID2, PAD0, PAD1, MRTICHECK, MRTIUPDATE, PAD2. Table 45. */
static const uint8_t sensf_seed[] = {0x12, 0x01, 0x01, 0xFE, 0x11, 0x22, 0x33, 0x44, 0x55,
				     0x66, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
/* With RD, two bytes more: LEN 14h. Table 45. */
static const uint8_t sensf_rd_seed[] = {0x14, 0x01, 0x02, 0x0F, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
					0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0xFC};

ZTEST(nfcbf_mutate, test_sensf_parse_gives_0_or_eproto)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const bool rd = (n % 2U) != 0U;
		const uint32_t x = mutate_rand(&m);
		struct nfcs_dig_nfcf_sensf res;
		size_t len;
		/* LEN, the first byte, is the length field mutated. */
		const uint8_t *rx =
			make(&m, rd ? sensf_rd_seed : sensf_seed,
			     rd ? sizeof(sensf_rd_seed) : sizeof(sensf_seed), 0U, n, &len);
		int ret;

		memset(&res, 0xA5, sizeof(res));
		ret = nfcs_dig_nfcf_sensf_parse(rx, len, (uint8_t)(x % 4U), &res);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == 0) {
			passed++;
			zassert_equal(rx[0], (uint8_t)len, "variant %u: LEN is not the length", n);
			zassert_true((len == NFCS_DIG_NFCF_RES_LEN) ||
					     (len == NFCS_DIG_NFCF_RES_LEN_RD),
				     "variant %u: length %zu", n, len);
			zassert_equal(res.has_rd, (len == NFCS_DIG_NFCF_RES_LEN_RD), "variant %u",
				      n);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}
#endif /* CONFIG_NFC_STACK_POLL_F */

ZTEST_SUITE(nfcbf_mutate, NULL, NULL, NULL, NULL, NULL);
