/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.2, 2.3.2, 2.3.3
 *          and Appendix B.2; subsys/nfc_stack/tag/t2t.h
 */

/* nfcs_t2t_phys_addr() and nfcs_t2t_ctl_area(). */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "t2t.h"

static void set_areas(struct nfcs_t2t_tag *t, const struct nfcs_t2t_area *a, uint8_t n)
{
	memset(t, 0, sizeof(*t));
	for (uint8_t k = 0U; k < n; k++) {
		t->area[k] = a[k];
	}
	t->area_count = n;
}

static struct nfcs_t2t_area ctl(uint8_t type, uint8_t v0, uint8_t v1, uint8_t v2, int *ret)
{
	const uint8_t v[3] = {v0, v1, v2};
	struct nfcs_t2t_area a = {.start = 0xDEADBEEFU, .len = 0xBEEFU};

	*ret = nfcs_t2t_ctl_area(type, v, &a);

	return a;
}

ZTEST(t2t_pure, test_phys_without_areas_counts_from_block_4)
{
	struct nfcs_t2t_tag t;

	set_areas(&t, NULL, 0U);

	/* Data index 0 is byte 0 of block 4, ByteAddr 16. T2TOP RQ_T2T_MEM_003, MEM_012. */
	zassert_equal(nfcs_t2t_phys_addr(&t, 0U), 16U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 47U), 63U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 1007U), 1023U);
	/* t2t.h: not limited to sector 0 or to the data area. */
	zassert_equal(nfcs_t2t_phys_addr(&t, 1008U), 1024U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 65535U), 65551U);
}

ZTEST(t2t_pure, test_phys_matches_appendix_b2)
{
	/* T2TOP Appendix B.2: lock area 112 (1 byte), reserved area 113 to 127. */
	static const struct nfcs_t2t_area a[] = {{112U, 1U}, {113U, 15U}};
	struct nfcs_t2t_tag t;

	set_areas(&t, a, 2U);

	/* Figure 6: Data95 at block 27 byte 3; section 2.2.3: 4 x 28 - 1 - 15 = 96 bytes. */
	zassert_equal(nfcs_t2t_phys_addr(&t, 0U), 16U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 95U), 111U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 96U), 128U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 97U), 129U);
}

ZTEST(t2t_pure, test_phys_with_adjacent_overlapping_and_nested_areas)
{
	struct nfcs_t2t_tag t;

	/* Adjacent: 64..67 and 68..71. Index 48 would be 64 without areas. */
	set_areas(&t, (struct nfcs_t2t_area[]){{64U, 4U}, {68U, 4U}}, 2U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 47U), 63U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 48U), 72U);

	/* Overlapping: 64..71 and 68..75 count once (t2t.h). */
	set_areas(&t, (struct nfcs_t2t_area[]){{64U, 8U}, {68U, 8U}}, 2U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 48U), 76U);

	/* One inside another. */
	set_areas(&t, (struct nfcs_t2t_area[]){{64U, 16U}, {70U, 2U}}, 2U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 48U), 80U);

	/* Not in address order: the later TLV names the lower area. */
	set_areas(&t, (struct nfcs_t2t_area[]){{100U, 4U}, {64U, 4U}}, 2U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 48U), 68U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 79U), 99U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 80U), 104U);

	/* Four areas, one of 256 bytes. */
	set_areas(&t, (struct nfcs_t2t_area[]){{64U, 1U}, {66U, 1U}, {68U, 256U}, {400U, 32U}}, 4U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 48U), 65U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 49U), 67U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 50U), 324U);
	/* 324 + 75 = 399, then 400..431 skipped. */
	zassert_equal(nfcs_t2t_phys_addr(&t, 125U), 399U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 126U), 432U);
}

ZTEST(t2t_pure, test_phys_with_areas_at_the_edges)
{
	struct nfcs_t2t_tag t;

	/* An area that reaches up to the end of sector 0. */
	set_areas(&t, (struct nfcs_t2t_area[]){{1020U, 4U}}, 1U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 1003U), 1019U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 1004U), 1024U);

	/* An area starting at the first data byte (the walk would refuse it; phys does not). */
	set_areas(&t, (struct nfcs_t2t_area[]){{16U, 4U}}, 1U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 0U), 20U);

	/* An area below block 4 that reaches into it: only ByteAddr >= 16 count. */
	set_areas(&t, (struct nfcs_t2t_area[]){{10U, 10U}}, 1U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 0U), 20U);

	/* An area entirely beyond the index's reach changes nothing. */
	set_areas(&t, (struct nfcs_t2t_area[]){{2048U, 256U}}, 1U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 100U), 116U);
}

ZTEST(t2t_pure, test_phys_reads_only_the_first_area_count_areas)
{
	struct nfcs_t2t_tag t;

	set_areas(&t, (struct nfcs_t2t_area[]){{64U, 4U}, {16U, 200U}}, 2U);
	t.area_count = 1U;

	/* t2t.h: only the first area_count areas. */
	zassert_equal(nfcs_t2t_phys_addr(&t, 0U), 16U);
	zassert_equal(nfcs_t2t_phys_addr(&t, 48U), 68U);
}

ZTEST(t2t_pure, test_ctl_area_appendix_b2)
{
	struct nfcs_t2t_area a;
	int ret;

	/* T2TOP Appendix B.2: Lock Control V = E0h 06h 33h: 14 x 2^3 + 0 = 112, 6 bits. */
	a = ctl(0x01, 0xE0, 0x06, 0x33, &ret);
	zassert_ok(ret);
	zassert_equal(a.start, 112U);
	zassert_equal(a.len, 1U);

	/* Memory Control V = E1h 0Fh 03h: 14 x 2^3 + 1 = 113, 15 bytes. */
	a = ctl(0x02, 0xE1, 0x0F, 0x03, &ret);
	zassert_ok(ret);
	zassert_equal(a.start, 113U);
	zassert_equal(a.len, 15U);
}

ZTEST(t2t_pure, test_ctl_area_page_exponents)
{
	struct nfcs_t2t_area a;
	int ret;

	/* PageAddr 1, ByteOffset 0: start = 2^e (RQ_T2T_MEM_023, MEM_028), e = 1..15. */
	for (uint8_t e = 1U; e <= 15U; e++) {
		a = ctl(0x02, 0x10, 0x01, e, &ret);
		zassert_ok(ret, "e %u", e);
		zassert_equal(a.start, 1UL << e, "e %u: %u", e, a.start);

		a = ctl(0x01, 0x10, 0x01, e, &ret);
		zassert_ok(ret, "e %u", e);
		zassert_equal(a.start, 1UL << e, "e %u: %u", e, a.start);
	}

	/* The largest position: 15 x 2^15 + 15. */
	a = ctl(0x02, 0xFF, 0x01, 0x0F, &ret);
	zassert_ok(ret);
	zassert_equal(a.start, 15U * 32768U + 15U);

	/* PageAddr 0: start = ByteOffset. */
	a = ctl(0x02, 0x07, 0x01, 0x02, &ret);
	zassert_ok(ret);
	zassert_equal(a.start, 7U);

	/* Exponent 0h is RFU: -EPROTO (RQ_T2T_MEM_024, MEM_029); area not written. */
	a = ctl(0x01, 0xE0, 0x06, 0x30, &ret);
	zassert_equal(ret, -EPROTO);
	zassert_equal(a.start, 0xDEADBEEFU);
	zassert_equal(a.len, 0xBEEFU);
	a = ctl(0x02, 0xE1, 0x0F, 0x00, &ret);
	zassert_equal(ret, -EPROTO);
	zassert_equal(a.start, 0xDEADBEEFU);
}

ZTEST(t2t_pure, test_ctl_area_every_position)
{
	struct nfcs_t2t_area a;
	int ret;

	/*
	 * Every page address p and byte offset o (0h to Fh) with every page
	 * exponent e (1h to Fh), for both TLVs: start = p x 2^e + o
	 * (RQ_T2T_MEM_023, RQ_T2T_MEM_028). The high nibble of V2 is set to
	 * values that change nothing (t2t.h: not examined).
	 */
	for (uint32_t p = 0U; p <= 15U; p++) {
		for (uint32_t o = 0U; o <= 15U; o++) {
			for (uint32_t e = 1U; e <= 15U; e++) {
				uint8_t v0 = (uint8_t)((p << 4) | o);
				uint32_t want = p * (1UL << e) + o;

				a = ctl(0x02, v0, 0x05, (uint8_t)((p << 4) | e), &ret);
				zassert_ok(ret);
				zassert_equal(a.start, want, "mem p %u o %u e %u: %u", p, o, e,
					      a.start);
				zassert_equal(a.len, 5U);
				a = ctl(0x01, v0, 0x05, (uint8_t)((o << 4) | e), &ret);
				zassert_ok(ret);
				zassert_equal(a.start, want, "lock p %u o %u e %u: %u", p, o, e,
					      a.start);
				zassert_equal(a.len, 1U);
			}
		}
	}
}

ZTEST(t2t_pure, test_ctl_area_sizes)
{
	struct nfcs_t2t_area a;
	int ret;

	/* Lock Control size in bits; bytes = ceil(bits / 8) (t2t.h, inferred). */
	static const struct {
		uint8_t bits;
		uint16_t bytes;
	} lock[] = {{1, 1}, {7, 1}, {8, 1}, {9, 2}, {16, 2}, {17, 3}, {255, 32}, {0, 32}};

	for (size_t k = 0U; k < ARRAY_SIZE(lock); k++) {
		a = ctl(0x01, 0xE0, lock[k].bits, 0x33, &ret);
		zassert_ok(ret);
		zassert_equal(a.len, lock[k].bytes, "%u bits: %u bytes", lock[k].bits, a.len);
	}

	/* Memory Control size in bytes, 00h = 256 (RQ_T2T_MEM_027). */
	a = ctl(0x02, 0xE1, 0x01, 0x03, &ret);
	zassert_equal(a.len, 1U);
	a = ctl(0x02, 0xE1, 0xFF, 0x03, &ret);
	zassert_equal(a.len, 255U);
	a = ctl(0x02, 0xE1, 0x00, 0x03, &ret);
	zassert_ok(ret);
	zassert_equal(a.len, 256U);
}

ZTEST(t2t_pure, test_ctl_area_ignores_the_high_nibble_of_v2)
{
	struct nfcs_t2t_area a;
	struct nfcs_t2t_area b;
	int ret;

	/*
	 * Memory Control V2 bits 7..4 are RFU (RQ_T2T_MEM_027); Lock Control
	 * V2 bits 7..4 are BytesLockedPerLockBit, 0h RFU (RQ_T2T_MEM_025). t2t.h:
	 * not examined.
	 */
	for (uint8_t hi = 0U; hi <= 0x0FU; hi++) {
		a = ctl(0x02, 0xE1, 0x0F, (uint8_t)((hi << 4) | 0x03U), &ret);
		zassert_ok(ret);
		zassert_equal(a.start, 113U);
		zassert_equal(a.len, 15U);

		b = ctl(0x01, 0xE0, 0x06, (uint8_t)((hi << 4) | 0x03U), &ret);
		zassert_ok(ret);
		zassert_equal(b.start, 112U);
		zassert_equal(b.len, 1U);
	}
}

ZTEST(t2t_pure, test_ctl_area_rejects_bad_arguments)
{
	static const uint8_t v[3] = {0xE0, 0x06, 0x33};
	struct nfcs_t2t_area a = {.start = 1U, .len = 2U};

	/* t2t.h: a type other than 01h or 02h, or a NULL pointer. */
	zassert_equal(nfcs_t2t_ctl_area(0x00, v, &a), -EINVAL);
	zassert_equal(nfcs_t2t_ctl_area(0x03, v, &a), -EINVAL);
	zassert_equal(nfcs_t2t_ctl_area(0xFD, v, &a), -EINVAL);
	zassert_equal(nfcs_t2t_ctl_area(0xFE, v, &a), -EINVAL);
	zassert_equal(nfcs_t2t_ctl_area(0x01, NULL, &a), -EINVAL);
	zassert_equal(nfcs_t2t_ctl_area(0x02, v, NULL), -EINVAL);
	zassert_equal(a.start, 1U);
	zassert_equal(a.len, 2U);
}

ZTEST_SUITE(t2t_pure, NULL, NULL, NULL, NULL, NULL);
