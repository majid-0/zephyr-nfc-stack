/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T) sections 4.1, 4.4, 5.1.2, 7.5
 *          and Tables 3, 4, 17 and 18; subsys/nfc_stack/tag/t5t.h (the contract under test);
 *          include/nfc_stack/errors.h
 */

/*
 * The Type 5 tag layer on a tag whose memory is mutated (fixed seed): the CC and the TLVs with
 * their length fields, and the answers it reads. Every call returns 0 or a code of the table,
 * writes only inside its buffers, and sends no command the tag would drop as malformed.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"
#include "mutate.h"

/* Bytes of the memory that are mutated: the CC and the first TLVs. */
#define MUT_BYTES 64U
/* Bytes of each seed's memory that are kept and put back for every variant. */
#define KEEP      2048U
#define SEEDS     2U
#define MSG_LEN   8U
#define CAP       48U

struct seed {
	uint8_t mem[KEEP];
	size_t mem_len;
	uint32_t blocks;
	uint8_t blen;
	size_t cc_len;
};

static struct seed seeds[SEEDS];
static uint8_t variant[MUT_BYTES];

static uint8_t gbuf[MUTATE_GUARD + CAP + MUTATE_GUARD];
#define BUF (&gbuf[MUTATE_GUARD])

static void keep_seed(size_t i, const struct fx *f)
{
	seeds[i].blocks = tag.blocks;
	seeds[i].blen = tag.blen;
	seeds[i].cc_len = fx_cc_len(f);
	seeds[i].mem_len = MIN((size_t)KEEP, (size_t)tag.blocks * tag.blen);
	memcpy(seeds[i].mem, tag.mem, seeds[i].mem_len);
}

static void *setup(void)
{
	/* T5T Table 3 (4-byte CC) with a 20-byte message; Table 4 (8-byte CC), the 3-byte L field.
	 */
	tlvs_ndef_term(20U, 1U);
	fx_load(&fx_t64, &tlvs);
	keep_seed(0U, &fx_t64);
	tlvs_ndef_term(40U, 3U);
	fx_load(&fx_t512, &tlvs);
	keep_seed(1U, &fx_t512);
	return NULL;
}

/* Load variant @p n into the model: its memory and shape, a clean state (the log is not wiped). */
static void load(struct mutate *m, uint32_t n)
{
	const struct seed *s = &seeds[n % SEEDS];
	/* The MLEN byte of the CC, or the first TLV's length byte. T5T Tables 3 and 4, section 4.4.
	 */
	const size_t len_at = (((n / 4U) % 2U) == 0U) ? 2U : (s->cc_len + 1U);
	const size_t out = mutate_variant(m, s->mem, MUT_BYTES, len_at, variant, n);

	tag.blocks = s->blocks;
	tag.blen = s->blen;
	memcpy(tag.mem, s->mem, s->mem_len);
	memcpy(tag.mem, variant, out);
	/* What a cut variant lost reads as 00h. */
	memset(&tag.mem[out], 0, MUT_BYTES - out);
	/*
	 * The commands the tag carries follow its CC as the fixtures make them (fx_load()): the
	 * 2-byte commands with magic E2h (T5T Req 9.8), READ_MULTIPLE_BLOCK with MBREAD
	 * (Req 12.21).
	 */
	tag.ext = (tag.mem[0] == 0xE2U);
	tag.multi = (tag.mem[3] & 0x01U) != 0U;
	memset(&tag.fault, 0, sizeof(tag.fault));
	tag.exchanges = 0U;
	tag.reads = 0U;
	tag.writes = 0U;
	tag.writes_done = 0U;
	tag.bad_cmds = 0U;
	tag.uid_mismatch = 0U;
	tag.not_addressed = 0U;
	tag.log_overflow = false;
}

/* What every call must leave: only commands the tag takes as well formed, and a bounded count. */
static void check_after(uint32_t n, int ret, bool may_write)
{
	zassert_true(mutate_is_code(ret), "variant %u: returned %d", n, ret);
	zassert_equal(tag.bad_cmds, 0U, "variant %u: %u bad commands", n, tag.bad_cmds);
	zassert_equal(tag.uid_mismatch, 0U, "variant %u: a command with another UID", n);
	zassert_false(tag.log_overflow, "variant %u: more than %u exchanges", n, T5T_TAG_LOG_MAX);
	if (!may_write) {
		zassert_equal(tag.writes, 0U, "variant %u: a WRITE", n);
	}
}

ZTEST(t5t_mutate, test_cc_parse_gives_0_or_a_code)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const struct seed *s = &seeds[n % SEEDS];
		struct nfcs_t5t_cc out;
		size_t len;
		const uint8_t *cc;
		int ret;

		/* The CC is its own buffer here, at the end of the guarded one. */
		len = mutate_variant(&m, s->mem, s->cc_len, (n % 2U) ? 2U : 1U, variant, n);
		memset(gbuf, MUTATE_GUARD_BYTE, sizeof(gbuf));
		memcpy(&BUF[CAP - len], variant, len);
		cc = &BUF[CAP - len];
		memset(&out, 0xA5, sizeof(out));
		ret = nfcs_t5t_cc_parse(cc, len, &out);
		zassert_true((ret == 0) || (ret == -EINVAL) || (ret == -ENOENT) ||
				     (ret == -ENOTSUP),
			     "variant %u: returned %d", n, ret);
		if (ret == 0) {
			passed++;
			zassert_true((out.len == NFCS_T5T_CC_LEN_SHORT) ||
					     (out.len == NFCS_T5T_CC_LEN_LONG),
				     "variant %u: CC length %u", n, out.len);
			zassert_true(out.len <= len, "variant %u: CC longer than its bytes", n);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(t5t_mutate, test_resp_check_gives_0_or_a_code)
{
	/* A READ answer: RES_FLAG 00h and 4 data bytes. T5T section 5.1.2. */
	static const uint8_t answer[] = {0x00, 1, 2, 3, 4};
	static const int rets[] = {0, 0, 0, -EMSGSIZE, -ETIMEDOUT, -EIO};
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const uint32_t x = mutate_rand(&m);
		const size_t len = mutate_variant(&m, answer, sizeof(answer), 0U, variant, n);
		struct nfcs_xfer xfer = {0};
		int ret;

		memset(gbuf, MUTATE_GUARD_BYTE, sizeof(gbuf));
		memcpy(&BUF[CAP - len], variant, len);
		xfer.rx = &BUF[CAP - len];
		xfer.rx_cap = len;
		xfer.rx_len = len;
		xfer.rx_last_bits = (uint8_t)((x >> 16) % 8U);
		ret = nfcs_t5t_resp_check((x & 1U) ? NFCS_T5T_READ : NFCS_T5T_WRITE,
					  rets[(x >> 8) % ARRAY_SIZE(rets)], &xfer,
					  (size_t)((x >> 24) % 5U) * 4U);
		zassert_true(mutate_is_code(ret), "variant %u: returned %d", n, ret);
	}
}

ZTEST(t5t_mutate, test_detect_gives_0_or_a_code)
{
	static struct nfcs_t5t_tag info;
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		int ret;

		load(&m, n);
		ret = nfcs_t5t_detect(t5t_tag_exchange, &tag, test_uid, &info);
		check_after(n, ret, false);
		if (ret == 0) {
			passed++;
			/* E may lie past the memory (T5T: NB_MAX x BLEN); a read there is refused.
			 */
			zassert_true(info.area_end <= (uint32_t)NFCS_T5T_BLOCKS_2B * tag.blen,
				     "variant %u: area end %u", n, info.area_end);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(t5t_mutate, test_read_ndef_writes_inside_its_buffer)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		size_t len = 0xA5U;
		int ret;

		load(&m, n);
		mutate_guard_set(BUF, CAP);
		ret = nfcs_t5t_read_ndef(t5t_tag_exchange, &tag, test_uid, BUF, CAP, &len);
		check_after(n, ret, false);
		zassert_true(mutate_guard_ok(BUF, CAP), "variant %u: guard hit", n);
		if (ret == 0) {
			zassert_true(len <= CAP, "variant %u: length %zu", n, len);
		}
	}
}

ZTEST(t5t_mutate, test_write_ndef_gives_0_or_a_code)
{
	static const uint8_t msg[MSG_LEN] = {0xD0, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05};
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		int ret;

		load(&m, n);
		ret = nfcs_t5t_write_ndef(t5t_tag_exchange, &tag, test_uid, msg, sizeof(msg));
		check_after(n, ret, true);
	}
}

ZTEST_SUITE(t5t_mutate, NULL, setup, NULL, NULL, NULL);
