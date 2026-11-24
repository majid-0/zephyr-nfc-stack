/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3.4, 6.7.2 (Reqs 6.7.2.10 to
 *          6.7.2.14), 14.6.2 (Reqs 14.6.2.3 to 14.6.2.28, Tables 58 to 63) and 16.1 to 16.2
 *          (Tables 74 to 78); backend/digital/digital_nfca.h and digital_isodep.h (the contracts
 *          under test)
 */

/* Mutated SDD answers, ATS and ISO-DEP blocks into their parsers (fixed seed). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "digital_nfca.h"
#include "mutate.h"

#if defined(CONFIG_NFC_STACK_DIGITAL_ISODEP)
#include "digital_isodep.h"
#endif

/* The input sits at the end of its buffer, so a read past it lands on the guard bytes. */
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

/* An SDD_RES: NFCID1 CLn, four bytes, and its BCC. Digital 2.3 Req 6.7.2.13. */
static const uint8_t sdd_seed[] = {0x04, 0x11, 0x22, 0x33, 0x04 ^ 0x11 ^ 0x22 ^ 0x33};

ZTEST(digital_mutate, test_sdd_collision_gives_0_or_a_code)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const uint32_t x = mutate_rand(&m);
		const uint8_t sent = (uint8_t)(x % 36U);
		uint8_t known = 0xA5U;
		int ret;

		ret = nfcs_dig_nfca_sdd_collision(sent, (uint8_t)((x >> 8) % 9U),
						  (uint8_t)((x >> 16) % 10U), &known);
		zassert_true((ret == 0) || (ret == -EBADMSG) || (ret == -EIO) || (ret == -EINVAL),
			     "variant %u: returned %d", n, ret);
		if (ret == 0) {
			zassert_true((known >= sent) && (known <= 32U),
				     "variant %u: known %u of %u", n, known, sent);
		}
	}
}

ZTEST(digital_mutate, test_sdd_res_merges_inside_its_buffer)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const uint32_t x = mutate_rand(&m);
		const uint8_t sent = (uint8_t)(x % 34U);
		const bool collision = ((x >> 8) & 1U) != 0U;
		uint8_t out[NFCS_DIG_NFCA_SDD_RES_LEN + 2U * MUTATE_GUARD];
		uint8_t *sdd = &out[MUTATE_GUARD];
		struct nfcs_rf_frame frame = {0};
		uint8_t known = 0xA5U;
		size_t len;
		const uint8_t *rx = make(&m, sdd_seed, sizeof(sdd_seed), 0U, n, &len);
		int ret;

		mutate_guard_set(sdd, NFCS_DIG_NFCA_SDD_RES_LEN);
		memset(sdd, 0, NFCS_DIG_NFCA_SDD_RES_LEN);
		frame.rx = (uint8_t *)rx;
		frame.rx_cap = len;
		/* Bits of the answer: a whole number of bytes, or the bits the request left. */
		frame.rx_bits = ((x >> 16) % 3U == 0U) ? ((size_t)(40U - sent)) : (len * 8U);
		frame.rx_bits = MIN(frame.rx_bits, len * 8U);
		frame.coll_bit = (uint16_t)((x >> 20) % 48U);
		ret = nfcs_dig_nfca_sdd_res(sdd, sent, &frame, collision, &known);
		zassert_true((ret == 0) || (ret == -EPROTO) || (ret == -EBADMSG) || (ret == -EIO) ||
				     (ret == -EINVAL),
			     "variant %u: returned %d", n, ret);
		zassert_true(mutate_guard_ok(sdd, NFCS_DIG_NFCA_SDD_RES_LEN),
			     "variant %u: guard hit", n);
		if (ret == 0) {
			passed++;
			zassert_true(known <= 40U, "variant %u: known %u", n, known);
		}
	}
	zassert_true(passed > 0U);
}

#if defined(CONFIG_NFC_STACK_DIGITAL_ISODEP)
/* ATS: TL, T0 (FSCI 8, TA, TB, TC present), TA(1), TB(1), TC(1), two historical bytes. Table 58. */
static const uint8_t ats_seed[] = {0x07, 0x78, 0x80, 0x71, 0x02, 0xAB, 0xCD};

ZTEST(digital_mutate, test_ats_parse_gives_0_or_eproto_and_writes_only_on_0)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		/* TL, then T0 (the byte that says which interface bytes follow). */
		const size_t len_at = (((n / 4U) % 2U) == 0U) ? 0U : 1U;
		struct nfcs_dig_isodep_ats ats;
		struct nfcs_dig_isodep_ats sentinel;
		size_t len;
		const uint8_t *rx = make(&m, ats_seed, sizeof(ats_seed), len_at, n, &len);
		int ret;

		memset(&ats, 0xA5, sizeof(ats));
		memcpy(&sentinel, &ats, sizeof(ats));
		ret = nfcs_dig_isodep_ats_parse(rx, len, &ats);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == 0) {
			passed++;
			zassert_true((ats.fsc >= 16U) && (ats.fsc <= 256U), "variant %u: FSC %u", n,
				     ats.fsc);
			zassert_true(ats.fwi <= 14U, "variant %u: FWI %u", n, ats.fwi);
			zassert_true(ats.sfgi <= 14U, "variant %u: SFGI %u", n, ats.sfgi);
			zassert_equal(rx[0], (uint8_t)len, "variant %u: TL is not the length", n);
		} else {
			zassert_mem_equal(&ats, &sentinel, sizeof(ats), "variant %u: written", n);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

/* The blocks a card sends: an I-block with INF, R(ACK), S(WTX), S(DESELECT), I with DID and NAD. */
static const uint8_t iblock_seed[] = {0x02, 0x90, 0x00};
static const uint8_t rblock_seed[] = {0xA2};
static const uint8_t wtx_seed[] = {0xF2, 0x05};
static const uint8_t desel_seed[] = {0xC2};
static const uint8_t did_seed[] = {0x0E, 0x00, 0x42, 0x90, 0x00};

struct block_seed {
	const uint8_t *b;
	size_t len;
};

#define BSEED(a) {.b = (a), .len = sizeof(a)}

static const struct block_seed block_seeds[] = {BSEED(iblock_seed), BSEED(rblock_seed),
						BSEED(wtx_seed), BSEED(desel_seed),
						BSEED(did_seed)};

ZTEST(digital_mutate, test_block_parse_gives_0_or_eproto_and_a_payload_inside_the_block)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const struct block_seed *s = &block_seeds[n % ARRAY_SIZE(block_seeds)];
		struct nfcs_dig_isodep_block blk;
		size_t len;
		/* The PCB (byte 0) holds the kind and the optional fields. */
		const uint8_t *rx = make(&m, s->b, s->len, 0U, n, &len);
		int ret;

		memset(&blk, 0xA5, sizeof(blk));
		ret = nfcs_dig_isodep_block_parse(rx, len, &blk);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret != 0) {
			continue;
		}
		passed++;
		zassert_true(len > 0U, "variant %u: an empty block passed", n);
		zassert_true(blk.bn <= 1U, "variant %u: bn %u", n, blk.bn);
		zassert_true((blk.wtxm == 0U) || ((blk.wtxm >= 1U) && (blk.wtxm <= 59U)),
			     "variant %u: WTXM %u", n, blk.wtxm);
		zassert_true(blk.inf_len <= len, "variant %u: INF %zu of %zu", n, blk.inf_len, len);
		zassert_true((blk.inf_len == 0U) ||
				     ((blk.inf > rx) && (blk.inf + blk.inf_len <= rx + len)),
			     "variant %u: INF outside the block", n);
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}
#endif /* CONFIG_NFC_STACK_DIGITAL_ISODEP */

ZTEST_SUITE(digital_mutate, NULL, NULL, NULL, NULL, NULL);
