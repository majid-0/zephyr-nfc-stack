/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: include/nfc_stack/errors.h (the table of codes)
 */

/**
 * @file
 * @brief A fixed-seed mutation generator for the tests of every parser of received bytes.
 *
 * From one valid input it yields as many variants as the caller asks for: a
 * bit flipped, a byte set to 00h or FFh, the input cut short, or a length
 * field changed. The same seed gives the same variants on every run and every
 * host, so a failing variant is a number the log names and the test repeats.
 * Native fuzzers do not build here; this is the level that does.
 */

#ifndef NFC_STACK_TEST_MUTATE_H_
#define NFC_STACK_TEST_MUTATE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** Variants per entry point. */
#define MUTATE_N 2000U

/** The seed of every generator. It is fixed: a run is the same as the one before. */
#define MUTATE_SEED 0x4E464353U

/** Bytes of guard before and after a buffer a parser may write to. */
#define MUTATE_GUARD      8U
/** Their value. */
#define MUTATE_GUARD_BYTE 0xE7U

/** Pass as @c len_at when the input has no length field to change. */
#define MUTATE_NO_LEN SIZE_MAX

/** The generator: a 32-bit state, set by mutate_init(). */
struct mutate {
	uint32_t state;
};

/** Start the generator at MUTATE_SEED. */
void mutate_init(struct mutate *m);

/** The next pseudo-random 32-bit value. */
uint32_t mutate_rand(struct mutate *m);

/**
 * @brief Make variant @p n of @p src in @p dst.
 *
 * The kind follows @p n: 0 flips one bit, 1 sets one byte to 00h or FFh, 2
 * cuts the input to a shorter length, 3 sets the byte at @p len_at to another
 * value (a bit is flipped when @p len_at is MUTATE_NO_LEN or past the input).
 * From @p n = MUTATE_N / 2 on, one more bit is flipped in what is left.
 *
 * @param m      The generator.
 * @param src    The valid input, @p len bytes.
 * @param len    Its length.
 * @param len_at Index of a one-byte length field in @p src, or MUTATE_NO_LEN.
 * @param dst    Where to write the variant: at least @p len bytes.
 * @param n      Number of the variant, 0 up.
 *
 * @return The length of the variant, 0 to @p len.
 */
size_t mutate_variant(struct mutate *m, const uint8_t *src, size_t len, size_t len_at, uint8_t *dst,
		      uint32_t n);

/** Fill the MUTATE_GUARD bytes before and after the @p cap bytes at @p buf with the guard byte. */
void mutate_guard_set(uint8_t *buf, size_t cap);

/** True when the guard bytes around the @p cap bytes at @p buf are as mutate_guard_set() left them.
 */
bool mutate_guard_ok(const uint8_t *buf, size_t cap);

/** True for 0 and for the negative of a code of the table of errors.h. */
bool mutate_is_code(int ret);

#endif /* NFC_STACK_TEST_MUTATE_H_ */
