/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 4.2, 5.1, 5.1.2.1, 5.5
 *          (Tables 4, 8, 10 to 25, 28); ISO/IEC 7816-4:2020 section 5.6 (status bytes);
 *          subsys/nfc_stack/tag/t4t.h (the contract under test); include/nfc_stack/errors.h
 */

/*
 * The Type 4 tag layer on a tag whose files are mutated (fixed seed): the CC file, NLEN and the
 * start of the message, and the answers it reads. Every call returns 0 or a code of the table,
 * writes only inside its buffers, and sends no command the tag would refuse as malformed.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"
#include "mutate.h"

/* Bytes of the NDEF file that are mutated beside the CC file: NLEN and the message's start. */
#define NDEF_BYTES 32U
#define SEEDS      2U
#define MSG_LEN    8U
#define CAP        48U

struct seed {
	uint8_t cc[T4T_TAG_CC_MAX];
	size_t cc_size;
	uint8_t ndef[NDEF_BYTES];
	size_t ndef_size;
	uint16_t fid;
};

static struct seed seeds[SEEDS];
static uint8_t image[T4T_TAG_CC_MAX + NDEF_BYTES];
static uint8_t variant[T4T_TAG_CC_MAX + NDEF_BYTES];

static uint8_t gbuf[MUTATE_GUARD + CAP + MUTATE_GUARD];
#define BUF (&gbuf[MUTATE_GUARD])

static void keep_seed(size_t i)
{
	seeds[i].cc_size = tag.cc_size;
	memcpy(seeds[i].cc, tag.cc, sizeof(seeds[i].cc));
	seeds[i].ndef_size = tag.ndef_size;
	memcpy(seeds[i].ndef, tag.ndef, NDEF_BYTES);
	seeds[i].fid = tag.ndef_fid;
}

static void *setup(void)
{
	/* T4TOP Appendix C: the CC of Table 29, the NDEF file of Table 30. */
	t4t_tag_load_b(&tag);
	keep_seed(0U);
	/* The same CC, a message of 30 bytes. */
	load_tag(&t4t_spec_b, 30U);
	keep_seed(1U);
	return NULL;
}

/* Load variant @p n of the CC file and the start of the NDEF file into the model. */
static void load(struct mutate *m, uint32_t n)
{
	const struct seed *s = &seeds[n % SEEDS];
	const size_t total = s->cc_size + NDEF_BYTES;
	size_t len_at;
	size_t out;
	size_t cc_len;

	/* CCLEN's low byte, MLe's, or NLEN's low byte. T4TOP Tables 4 and 8. */
	switch ((n / 4U) % 3U) {
	case 0U:
		len_at = 1U;
		break;
	case 1U:
		len_at = 4U;
		break;
	default:
		len_at = s->cc_size + 1U;
		break;
	}
	memcpy(image, s->cc, s->cc_size);
	memcpy(&image[s->cc_size], s->ndef, NDEF_BYTES);
	out = mutate_variant(m, image, total, len_at, variant, n);

	t4t_tag_init(&tag);
	cc_len = MIN(out, s->cc_size);
	memset(tag.cc, 0, sizeof(tag.cc));
	memcpy(tag.cc, variant, cc_len);
	tag.cc_size = cc_len;
	tag.ndef_fid = s->fid;
	tag.ndef_size = s->ndef_size;
	memset(tag.ndef, 0, NDEF_BYTES);
	if (out > cc_len) {
		memcpy(tag.ndef, &variant[cc_len], out - cc_len);
	}
	/* The file beyond the mutated start holds what the model's pattern gives. */
	for (size_t i = NDEF_BYTES; i < tag.ndef_size; i++) {
		tag.ndef[i] = t4t_pattern((uint32_t)i);
	}
}

/* What every call must leave: only commands the tag accepts as well formed, a bounded count. */
static void check_after(uint32_t n, int ret)
{
	zassert_true(mutate_is_code(ret), "variant %u: returned %d", n, ret);
	zassert_equal(tag.bad_cmds, 0U, "variant %u: %u bad commands", n, tag.bad_cmds);
	zassert_equal(tag.buf_overlaps, 0U, "variant %u: command and answer buffers overlap", n);
	zassert_true(tag.exchanges < T4T_TAG_LOG_MAX, "variant %u: %u exchanges", n, tag.exchanges);
}

ZTEST(t4t_mutate, test_cc_parse_gives_0_or_a_code_and_fills_its_output)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const struct seed *s = &seeds[n % SEEDS];
		uint8_t cc[NFCS_T4T_CC_READ_LEN] = {0};
		struct nfcs_t4t_cc out;
		size_t len;
		int ret;

		/* The layer hands the parser exactly 15 bytes; a cut CC reads as zeros. */
		len = mutate_variant(&m, s->cc, NFCS_T4T_CC_READ_LEN, (n % 2U) ? 1U : 4U, variant,
				     n);
		memcpy(cc, variant, len);
		memset(&out, 0xA5, sizeof(out));
		ret = nfcs_t4t_cc_parse(cc, &out);
		zassert_true((ret == 0) || (ret == -EPROTO) || (ret == -ENOTSUP),
			     "variant %u: returned %d", n, ret);
		/* t4t.h: written in full whatever the result. */
		zassert_equal(out.cclen, (uint16_t)((cc[0] << 8) | cc[1]), "variant %u: CCLEN", n);
		zassert_equal(out.version, cc[2], "variant %u: version", n);
		if (ret == 0) {
			passed++;
			zassert_equal(out.version >> 4, NFCS_T4T_MAJOR, "variant %u", n);
			zassert_true(out.mle >= NFCS_T4T_MLE_MIN, "variant %u: MLe %u", n, out.mle);
			zassert_true(out.mlc >= NFCS_T4T_MLC_MIN, "variant %u: MLc %u", n, out.mlc);
			zassert_true((out.max_size >= NFCS_T4T_FILE_SIZE_MIN) &&
					     (out.max_size <= NFCS_T4T_FILE_SIZE_MAX),
				     "variant %u: size %u", n, out.max_size);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(t4t_mutate, test_resp_check_gives_0_or_a_code)
{
	/* A ReadBinary answer: 6 data bytes and the status word 9000h. T4TOP section 4.2.2. */
	static const uint8_t answer[] = {1, 2, 3, 4, 5, 6, 0x90, 0x00};
	static const int rets[] = {0, 0, 0, -EMSGSIZE, -ETIMEDOUT, -EIO};
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const uint32_t x = mutate_rand(&m);
		const size_t len =
			mutate_variant(&m, answer, sizeof(answer), sizeof(answer) - 2U, variant, n);
		struct nfcs_xfer xfer = {0};
		int ret;

		memset(gbuf, MUTATE_GUARD_BYTE, sizeof(gbuf));
		memcpy(&BUF[CAP - len], variant, len);
		xfer.rx = &BUF[CAP - len];
		xfer.rx_cap = len;
		xfer.rx_len = len;
		xfer.rx_last_bits = (uint8_t)((x >> 16) % 8U);
		ret = nfcs_t4t_resp_check((enum nfcs_t4t_cmd)(x % 5U),
					  rets[(x >> 8) % ARRAY_SIZE(rets)], &xfer,
					  (uint8_t)(x >> 24));
		/* A command value that is none gives -EINVAL, a code of the table. */
		zassert_true(mutate_is_code(ret), "variant %u: returned %d", n, ret);
	}
}

ZTEST(t4t_mutate, test_detect_gives_0_or_a_code)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_t4t_tag info;
		int ret;

		load(&m, n);
		memset(&info, 0xA5, sizeof(info));
		ret = nfcs_t4t_detect(t4t_tag_exchange, &tag, &info);
		check_after(n, ret);
		zassert_equal(tag.updates, 0U, "variant %u: an UpdateBinary", n);
		if (ret == 0) {
			passed++;
			zassert_true(info.nlen <= info.cc.max_size, "variant %u: NLEN %u", n,
				     info.nlen);
		}
	}
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(t4t_mutate, test_read_ndef_writes_inside_its_buffer)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		size_t len = 0xA5U;
		int ret;

		load(&m, n);
		mutate_guard_set(BUF, CAP);
		ret = nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, BUF, CAP, &len);
		check_after(n, ret);
		zassert_equal(tag.updates, 0U, "variant %u: an UpdateBinary", n);
		zassert_true(mutate_guard_ok(BUF, CAP), "variant %u: guard hit", n);
		if (ret == 0) {
			zassert_true(len <= CAP, "variant %u: length %zu", n, len);
		}
	}
}

ZTEST(t4t_mutate, test_ndef_len_gives_0_or_a_code)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		size_t len = 0xA5U;
		int ret;

		load(&m, n);
		ret = nfcs_t4t_ndef_len(t4t_tag_exchange, &tag, &len);
		check_after(n, ret);
	}
}

ZTEST(t4t_mutate, test_read_ndef_range_writes_inside_its_buffer)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const uint32_t x = mutate_rand(&m);
		const size_t cap = x % 17U;
		size_t len = 0xA5U;
		size_t msg_len = 0xA5U;
		int ret;

		load(&m, n);
		mutate_guard_set(BUF, CAP);
		ret = nfcs_t4t_read_ndef_range(t4t_tag_exchange, &tag, (x >> 8) % 64U, BUF, cap,
					       &len, &msg_len);
		check_after(n, ret);
		zassert_true(mutate_guard_ok(BUF, CAP), "variant %u: guard hit", n);
		if (ret == 0) {
			zassert_true(len <= cap, "variant %u: length %zu of %zu", n, len, cap);
		}
	}
}

ZTEST(t4t_mutate, test_write_ndef_gives_0_or_a_code)
{
	static const uint8_t msg[MSG_LEN] = {0xD0, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05};
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		int ret;

		load(&m, n);
		ret = nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, msg, sizeof(msg));
		check_after(n, ret);
	}
}

ZTEST_SUITE(t4t_mutate, NULL, setup, NULL, NULL, NULL);
