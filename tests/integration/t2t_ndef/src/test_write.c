/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.1, 2.3, 6.4.3 and
 *          Appendices B and C; include/nfc_stack/rw.h, subsys/nfc_stack/tag/t2t.h
 */

/*
 * nfcs_rw_write_ndef() then nfcs_rw_read_ndef(), from the application down to
 * the tag's memory. What the tag holds afterwards and the order of the WRITEs
 * come from the Type 2 tag suite's reference of the procedure t2t.h gives
 * (tests/tag/t2t/src/common.c, oracle_write()): the length to 00h first, the
 * message and the Terminator in ascending block order, the length last.
 */

#include <string.h>

#include "itest.h"

/* Write @p msg, check the WRITEs on air and in the tag, the image, then read it back. */
static void write_then_read(const struct img *im, const uint8_t *msg, size_t n)
{
	static struct exp_writes x;
	int ret;

	oracle_write(&pristine, im, msg, n, &x);

	it_start();
	(void)it_find(NULL, 0);
	it_air_begin();
	ret = nfcs_rw_write_ndef(&it_stack, msg, n);
	zassert_ok(ret, "nfcs_rw_write_ndef() returned %d", ret);

	(void)it_check_air(0, true);
	it_check_air_writes(&x);
	check_write_log(&tag, &x);
	zassert_equal(tag.bad_cmds, 0);
	/* rw.h: the block holding the first length byte is written last. */
	zassert_true(x.count >= 2);
	zassert_equal(x.bno[x.count - 1],
		      img_phys(im, im->areas.count, im->t + 1U) / T2T_TAG_BLOCK);

	it_air_begin();
	it_read_expect(msg, n);
	(void)it_check_air(0, false);
	it_stop_idle();
}

/* Static layout, Appendix B.1, a 1-byte length: a 20-byte message over an older 30-byte one. */
ZTEST(it_write, test_write_static_short)
{
	static struct img im;
	uint8_t old[30];
	uint8_t msg[20];

	it_msg_fill(3, old, sizeof(old));
	it_msg_fill(4, msg, sizeof(msg));
	it_img_b1(&im, old, sizeof(old));
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	write_then_read(&im, msg, sizeof(msg));
}

/*
 * Static layout, a 3-byte length: a message of 255 bytes needs one (T2TOP
 * RQ_T2T_MEM_014) and cannot fit the 48 bytes of the static layout (T2TOP
 * section 2.1). -ENOSPC, the tag unchanged, no WRITE on air (rw.h).
 */
ZTEST(it_write, test_write_static_long_no_room)
{
	static struct img im;
	static uint8_t msg[255];
	uint8_t old[10];

	it_msg_fill(5, old, sizeof(old));
	it_msg_fill(6, msg, sizeof(msg));
	it_img_b1(&im, old, sizeof(old));
	it_card_add(0, it_id0, sizeof(it_id0), &tag);

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)), -ENOSPC);
	(void)it_check_air(0, false);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "tag changed");
	it_air_begin();
	it_read_expect(old, sizeof(old));
	it_stop_idle();
}

/* Dynamic layout, Appendix B.2, a 1-byte length: 80 bytes on the empty tag of Figure 6. */
ZTEST(it_write, test_write_dynamic_short)
{
	static struct img im;
	uint8_t msg[80];

	it_msg_fill(7, msg, sizeof(msg));
	it_img_b2(&im, 0x0CU, NULL, 0);
	it_card_add(0, it_id1, sizeof(it_id1), &tag);
	write_then_read(&im, msg, sizeof(msg));
}

/*
 * Dynamic layout, a 3-byte length: the areas of Appendix B.2 on a larger
 * tag, CC2 24h, D = 288 bytes (T2TOP section 6.1 item 3), 80 blocks. A
 * 260-byte message replaces a 10-byte one with a 1-byte length; data
 * indexes 14 to 273 run over the lock and reserved bytes at ByteAddr 112
 * to 127, which keep their content (T2TOP RQ_T2T_NDA_021).
 */
ZTEST(it_write, test_write_dynamic_long)
{
	static struct img im;
	static uint8_t msg[260];
	uint8_t old[10];

	it_msg_fill(8, old, sizeof(old));
	it_msg_fill(9, msg, sizeof(msg));
	it_img_b2(&im, 0x24U, old, sizeof(old));
	zassert_equal(tag.blocks, 80U);
	it_card_add(0, it_id1, sizeof(it_id1), &tag);
	write_then_read(&im, msg, sizeof(msg));
	zassert_mem_equal(&tag.mem[112], &pristine.mem[112], 16, "areas changed");
}

ZTEST_SUITE(it_write, NULL, NULL, it_before, it_after, NULL);
