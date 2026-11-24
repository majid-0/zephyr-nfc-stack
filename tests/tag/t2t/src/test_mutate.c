/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.2, 2.3, 6.1, 6.4.1
 *          and Appendices B and C; subsys/nfc_stack/tag/t2t.h (the contract under test);
 *          include/nfc_stack/errors.h
 */

/*
 * The Type 2 tag layer on a tag whose memory is mutated (fixed seed): the CC, the TLVs and their
 * length fields. Detection and every read return 0 or a code of the table, write only inside their
 * buffers, and send no command the tag would drop.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"
#include "mutate.h"

/* Bytes of the image that are mutated: the CC, the control TLVs and the first TLVs. */
#define MUT_BYTES 128U
#define SEEDS     4U

/* Where the CC2 byte and the first TLV's length byte lie in the seeds. T2TOP 6.1, 2.3. */
#define CC2_AT     14U
#define TLV_LEN_AT 17U

/* The message the write test gives, and the cap of the read tests. */
#define MSG_LEN 8U
#define CAP     48U

static uint8_t seed_mem[SEEDS][MUT_BYTES];
static size_t seed_blocks[SEEDS];
static size_t seed_len[SEEDS];
static uint8_t variant[MUT_BYTES];

static uint8_t gbuf[MUTATE_GUARD + CAP + MUTATE_GUARD];
#define BUF (&gbuf[MUTATE_GUARD])

static void keep_seed(size_t i)
{
	seed_blocks[i] = tag.blocks;
	seed_len[i] = MIN(MUT_BYTES, tag.blocks * T2T_TAG_BLOCK);
	memset(seed_mem[i], 0, MUT_BYTES);
	memcpy(seed_mem[i], tag.mem, seed_len[i]);
}

static void *setup(void)
{
	/* Static: the 2 KB TLV buffer of an image does not fit the main thread's stack. */
	static struct t2t_layout l;
	static struct img im;
	static const uint8_t term[] = {0xFE};

	/* T2TOP Appendix B.1 and B.2. */
	t2t_tag_load_b1(&tag);
	keep_seed(0U);
	t2t_tag_load_b2(&tag, &l);
	keep_seed(1U);
	/* A message of 20 bytes in a 1-byte L field, and one of 40 in the 3-byte form. */
	img_start(&im, 0x0C);
	img_ndef(&im, 1U, 20U, NULL);
	t2t_tlvs_raw(&im.s, term, sizeof(term));
	img_commit(&im);
	keep_seed(2U);
	img_start(&im, 0x0C);
	img_ndef(&im, 3U, 40U, NULL);
	t2t_tlvs_raw(&im.s, term, sizeof(term));
	img_commit(&im);
	keep_seed(3U);
	return NULL;
}

/* Load variant @p n into the model: its memory, then a clean state (no log wipe, it is large). */
static void load(struct mutate *m, uint32_t n)
{
	const size_t s = n % SEEDS;
	const size_t len_at = (((n / 4U) % 2U) == 0U) ? CC2_AT : TLV_LEN_AT;
	const size_t out = mutate_variant(m, seed_mem[s], seed_len[s], len_at, variant, n);

	t2t_tag_init(&tag, seed_blocks[s]);
	memcpy(tag.mem, variant, out);
	/* What a cut variant lost reads as 00h. */
	memset(&tag.mem[out], 0, seed_len[s] - out);
	tag.past_end = (enum t2t_past_end)(n % 3U);
	tag.fill = 0x00U;
}

/* What every call must leave: no command the tag drops, no WRITE, a bounded number of exchanges. */
static void check_after(uint32_t n, int ret, bool may_write)
{
	zassert_true(mutate_is_code(ret), "variant %u: returned %d", n, ret);
	zassert_equal(tag.bad_cmds, 0U, "variant %u: %u commands the tag drops", n, tag.bad_cmds);
	if (!may_write) {
		zassert_equal(tag.writes, 0U, "variant %u: a WRITE", n);
	}
	zassert_true(tag.exchanges < T2T_TAG_LOG_MAX, "variant %u: %u exchanges", n, tag.exchanges);
}

ZTEST(t2t_mutate, test_detect_gives_0_or_a_code)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_t2t_tag info;
		int ret;

		load(&m, n);
		memset(&info, 0xA5, sizeof(info));
		ret = nfcs_t2t_detect(t2t_tag_exchange, &tag, &info);
		check_after(n, ret, false);
		if (ret == 0) {
			passed++;
			zassert_true(info.area_count <= TEST_AREAS_MAX, "variant %u: areas", n);
			zassert_equal(info.data_size, (uint16_t)(info.cc[2] * 8U), "variant %u: D",
				      n);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(t2t_mutate, test_read_ndef_writes_inside_its_buffer)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		size_t len = 0xA5U;
		int ret;

		load(&m, n);
		mutate_guard_set(BUF, CAP);
		ret = nfcs_t2t_read_ndef(t2t_tag_exchange, &tag, BUF, CAP, &len);
		check_after(n, ret, false);
		zassert_true(mutate_guard_ok(BUF, CAP), "variant %u: guard hit", n);
		if (ret == 0) {
			zassert_true(len <= CAP, "variant %u: length %zu", n, len);
		}
	}
}

ZTEST(t2t_mutate, test_ndef_len_gives_0_or_a_code)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		size_t len = 0xA5U;
		int ret;

		load(&m, n);
		ret = nfcs_t2t_ndef_len(t2t_tag_exchange, &tag, &len);
		check_after(n, ret, false);
	}
}

ZTEST(t2t_mutate, test_read_ndef_range_writes_inside_its_buffer)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const uint32_t x = mutate_rand(&m);
		const size_t cap = (x % 17U);
		size_t len = 0xA5U;
		size_t msg_len = 0xA5U;
		int ret;

		load(&m, n);
		mutate_guard_set(BUF, CAP);
		ret = nfcs_t2t_read_ndef_range(t2t_tag_exchange, &tag, (x >> 8) % 64U, BUF, cap,
					       &len, &msg_len);
		check_after(n, ret, false);
		zassert_true(mutate_guard_ok(BUF, CAP), "variant %u: guard hit", n);
		if (ret == 0) {
			zassert_true(len <= cap, "variant %u: length %zu of %zu", n, len, cap);
		}
	}
}

ZTEST(t2t_mutate, test_write_ndef_gives_0_or_a_code)
{
	static const uint8_t msg[MSG_LEN] = {0xD0, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05};
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		int ret;

		load(&m, n);
		ret = nfcs_t2t_write_ndef(t2t_tag_exchange, &tag, msg, sizeof(msg));
		check_after(n, ret, true);
	}
}

ZTEST_SUITE(t2t_mutate, NULL, setup, NULL, NULL, NULL);
