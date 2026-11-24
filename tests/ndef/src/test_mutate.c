/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.3.1, 2.3.3, 3.1,
 *          3.2 to 3.2.11, Figures 3 and 4; include/nfc_stack/ndef.h (the contract under test);
 *          include/nfc_stack/errors.h
 */

/* Mutated messages into the NDEF parser and the calls that read its records (fixed seed). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"
#include "mutate.h"

/* The message sits at the end of its buffer, so a read past it lands on the guard bytes. */
#define BODY    128U
/* More than the passing vectors there are. */
#define VEC_MAX 32U

static uint8_t gmsg[MUTATE_GUARD + BODY + MUTATE_GUARD];
#define MSG (&gmsg[MUTATE_GUARD])

static uint8_t gout[MUTATE_GUARD + 64U + MUTATE_GUARD];
#define OUT (&gout[MUTATE_GUARD])

static uint8_t variant[BODY];

/* The valid messages the variants are made from: the passing parser vectors and the builder ones.
 */
static const struct ndef_vec *seed_of(size_t i)
{
	const struct ndef_vec *pass[VEC_MAX];
	size_t n = 0U;

	for (size_t k = 0U; k < ndef_vec_count; k++) {
		if ((ndef_vecs[k].ret == 0) && (ndef_vecs[k].len > 0U) && (n < VEC_MAX)) {
			pass[n++] = &ndef_vecs[k];
		}
	}
	for (size_t k = 0U; k < ndef_build_vec_count; k++) {
		if (n < VEC_MAX) {
			pass[n++] = &ndef_build_vecs[k];
		}
	}
	return pass[i % n];
}

/* Variant @p n of its seed, flush against the trailing guard; gives the message and its length. */
static const uint8_t *make(struct mutate *m, uint32_t n, size_t *len)
{
	const struct ndef_vec *s = seed_of(n);
	/* TYPE_LENGTH (1) and the short PAYLOAD_LENGTH (2), or the length of a normal layout. */
	const size_t len_at = (((n / 4U) % 2U) == 0U) ? 1U : 2U;

	zassert_true(s->len <= BODY);
	*len = mutate_variant(m, s->bytes, s->len, len_at, variant, n);
	memset(MSG, MUTATE_GUARD_BYTE, BODY);
	memcpy(&MSG[BODY - *len], variant, *len);
	return &MSG[BODY - *len];
}

/* All of a record lies in [msg, msg + len]. */
static void record_inside(const struct nfcs_ndef_record *r, const uint8_t *msg, size_t len,
			  uint32_t n)
{
	const uint8_t *end = msg + len;

	zassert_true(r->offset < len, "variant %u: offset %zu", n, r->offset);
	zassert_true((r->type == NULL) ||
			     ((r->type >= msg) && (r->type_len <= (size_t)(end - r->type))),
		     "variant %u: type outside", n);
	zassert_true((r->id == NULL) || ((r->id >= msg) && (r->id_len <= (size_t)(end - r->id))),
		     "variant %u: id outside", n);
	zassert_true((r->payload == NULL) || ((r->payload >= msg) &&
					      (r->payload_len <= (size_t)(end - r->payload))),
		     "variant %u: payload outside", n);
}

ZTEST(ndef_mutate, test_iter_init_gives_0_or_a_code_and_an_empty_walk_on_a_fault)
{
	struct mutate m;
	uint32_t passed = 0U;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_ndef_iter it;
		struct nfcs_ndef_record r;
		struct nfcs_ndef_error err;
		size_t len;
		const uint8_t *msg = make(&m, n, &len);
		int ret;

		memset(&err, TEST_SENTINEL, sizeof(err));
		ret = nfcs_ndef_iter_init(&it, msg, len, &err);
		zassert_true((ret == 0) || (ret == -EPROTO), "variant %u: returned %d", n, ret);
		if (ret == 0) {
			passed++;
		} else {
			zassert_false(nfcs_ndef_next(&it, &r), "variant %u: walk not empty", n);
			zassert_true(err.offset <= len, "variant %u: fault offset %zu of %zu", n,
				     err.offset, len);
		}
	}
	/* Both outcomes are reached: the generator is not all bad bytes, nor all good ones. */
	zassert_true(passed > 0U);
	zassert_true(passed < MUTATE_N);
}

ZTEST(ndef_mutate, test_next_gives_records_inside_the_message)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_ndef_iter it;
		struct nfcs_ndef_record r;
		size_t len;
		const uint8_t *msg = make(&m, n, &len);
		size_t count = 0U;
		size_t last = 0U;

		if (nfcs_ndef_iter_init(&it, msg, len, NULL) != 0) {
			continue;
		}
		while (nfcs_ndef_next(&it, &r)) {
			record_inside(&r, msg, len, n);
			zassert_true((count == 0U) || (r.offset > last), "variant %u: offset", n);
			last = r.offset;
			count++;
			zassert_true(count <= (len / 3U), "variant %u: %zu records", n, count);
		}
	}
}

ZTEST(ndef_mutate, test_next_on_a_message_changed_after_the_check_stays_inside)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const struct ndef_vec *s = seed_of(n);
		struct nfcs_ndef_iter it;
		struct nfcs_ndef_record r;
		const uint8_t *msg = &MSG[BODY - s->len];
		size_t count = 0U;

		/* The valid message passes; then it changes, its length does not. */
		memset(MSG, MUTATE_GUARD_BYTE, BODY);
		memcpy((uint8_t *)msg, s->bytes, s->len);
		zassert_ok(nfcs_ndef_iter_init(&it, msg, s->len, NULL));
		(void)mutate_variant(&m, s->bytes, s->len, 2U, variant, n);
		memcpy((uint8_t *)msg, variant, s->len);
		while (nfcs_ndef_next(&it, &r)) {
			record_inside(&r, msg, s->len, n);
			count++;
			zassert_true(count <= (s->len / 3U), "variant %u: %zu records", n, count);
		}
	}
}

ZTEST(ndef_mutate, test_payload_copy_gives_0_or_einval_and_writes_inside_its_buffer)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_ndef_iter it;
		struct nfcs_ndef_record r;
		size_t len;
		const uint8_t *msg = make(&m, n, &len);

		if (nfcs_ndef_iter_init(&it, msg, len, NULL) != 0) {
			continue;
		}
		while (nfcs_ndef_next(&it, &r)) {
			const uint32_t x = mutate_rand(&m);
			const size_t cap = x % 65U;
			const size_t off = (x >> 8) % (r.payload_len + 2U);
			size_t copied = TEST_SENTINEL;
			int ret;

			mutate_guard_set(OUT, 64U);
			ret = nfcs_ndef_payload_copy(&r, off, OUT, cap, &copied);
			zassert_true((ret == 0) || (ret == -EINVAL), "variant %u: returned %d", n,
				     ret);
			zassert_true(mutate_guard_ok(OUT, 64U), "variant %u: guard hit", n);
			if (ret == 0) {
				zassert_true(copied <= cap, "variant %u: %zu of %zu", n, copied,
					     cap);
				zassert_true(copied <= (r.payload_len - off), "variant %u", n);
			}
		}
	}
}

ZTEST(ndef_mutate, test_the_type_checks_never_match_outside_the_record)
{
	struct mutate m;

	mutate_init(&m);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		struct nfcs_ndef_iter it;
		struct nfcs_ndef_record r;
		size_t len;
		const uint8_t *msg = make(&m, n, &len);

		if (nfcs_ndef_iter_init(&it, msg, len, NULL) != 0) {
			continue;
		}
		while (nfcs_ndef_next(&it, &r)) {
			/* Either may be true or false; neither may read past TYPE (guard bytes). */
			(void)nfcs_ndef_is_wkt(&r, "T");
			(void)nfcs_ndef_is_wkt(&r, "U");
			(void)nfcs_ndef_is_ext(&r, "example.com:f");
			(void)nfcs_ndef_is_ext(&r, "a:b");
			zassert_false(nfcs_ndef_is_wkt(&r, "text/plain"), "variant %u", n);
		}
	}
}

ZTEST_SUITE(ndef_mutate, NULL, NULL, NULL, NULL, NULL);
