/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: include/nfc_stack/errors.h (the table of codes)
 */

/*
 * The generator is xorshift32 (Marsaglia, "Xorshift RNGs", 2003), seeded with
 * MUTATE_SEED, 4E464353h. It is not random: a test run is the same as the one
 * before it.
 */

#include <errno.h>
#include <string.h>

#include "mutate.h"

#define KIND_FLIP  0U
#define KIND_BYTE  1U
#define KIND_CUT   2U
#define KIND_LEN   3U
#define KIND_COUNT 4U

void mutate_init(struct mutate *m)
{
	m->state = MUTATE_SEED;
}

uint32_t mutate_rand(struct mutate *m)
{
	uint32_t x = m->state;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	m->state = x;
	return x;
}

static void flip_bit(struct mutate *m, uint8_t *buf, size_t len)
{
	const uint32_t r = mutate_rand(m);

	if (len > 0U) {
		buf[(size_t)(r >> 3) % len] ^= (uint8_t)(1U << (r & 7U));
	}
}

size_t mutate_variant(struct mutate *m, const uint8_t *src, size_t len, size_t len_at, uint8_t *dst,
		      uint32_t n)
{
	size_t out = len;

	memcpy(dst, src, len);
	if (len == 0U) {
		return 0U;
	}
	switch (n % KIND_COUNT) {
	case KIND_FLIP:
		flip_bit(m, dst, out);
		break;
	case KIND_BYTE:
		dst[mutate_rand(m) % out] = ((mutate_rand(m) & 1U) != 0U) ? 0xFFU : 0x00U;
		break;
	case KIND_CUT:
		out = mutate_rand(m) % len;
		break;
	case KIND_LEN:
	default:
		if (len_at < len) {
			uint8_t v = (uint8_t)mutate_rand(m);

			/* Always another value than the one there. */
			dst[len_at] = (v == dst[len_at]) ? (uint8_t)(v + 1U) : v;
		} else {
			flip_bit(m, dst, out);
		}
		break;
	}
	if ((n >= (MUTATE_N / 2U)) && (out > 0U)) {
		flip_bit(m, dst, out);
	}
	return out;
}

void mutate_guard_set(uint8_t *buf, size_t cap)
{
	memset(buf - MUTATE_GUARD, MUTATE_GUARD_BYTE, MUTATE_GUARD);
	memset(buf + cap, MUTATE_GUARD_BYTE, MUTATE_GUARD);
}

bool mutate_guard_ok(const uint8_t *buf, size_t cap)
{
	for (size_t i = 0U; i < MUTATE_GUARD; i++) {
		if ((buf[(ptrdiff_t)i - (ptrdiff_t)MUTATE_GUARD] != MUTATE_GUARD_BYTE) ||
		    (buf[cap + i] != MUTATE_GUARD_BYTE)) {
			return false;
		}
	}
	return true;
}

bool mutate_is_code(int ret)
{
	switch (-ret) {
	case 0:
	case EINVAL:
	case ENOTSUP:
	case EMSGSIZE:
	case EALREADY:
	case EBUSY:
	case EPERM:
	case ENOTCONN:
	case EAGAIN:
	case ETIMEDOUT:
	case EBADMSG:
	case EPROTO:
	case ENOENT:
	case ENOSPC:
	case EACCES:
	case ECANCELED:
	case EIO:
	case ENODEV:
		return true;
	default:
		return false;
	}
}
