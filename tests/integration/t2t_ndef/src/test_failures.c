/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 6.1 and 6.4 and
 *          Appendices B.1 and B.2; NFC Forum Digital Protocol 2.3 (2021-08-03) Reqs 6.4.1.4,
 *          12.6.1.1 and 12.6.1.2; NFC Forum Digital Protocol 1.0 (2010-11-17) Table 53 (NACK);
 *          include/nfc_stack/stack.h ("After -EIO") and rw.h
 */

/*
 * Failures through the whole stack: the code the application gets, and what
 * the tag holds afterwards, as rw.h states it for each code.
 */

#include <string.h>

#include "itest.h"
#include "nfca_card_emul.h"

/* Three poll periods: long enough for a poll that would find a tag. */
#define QUIET_TIMEOUT K_MSEC(3 * CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS)

/* CC3 of a READ-ONLY tag: read free, no write access. T2TOP section 6.1 item 4, RQ_T2T_NDA_008. */
#define CC3_READ_ONLY 0x0FU

/* A byte the messages below never hold at the position checked, for "not written". */
#define UNTOUCHED 0xEEU

/* The usual old and new message on a static tag of Appendix B.1, and the WRITEs expected. */
static struct img im;
static struct exp_writes x;
static uint8_t old_msg[30];
static uint8_t new_msg[20];

static void static_old_new(void)
{
	it_msg_fill(12, old_msg, sizeof(old_msg));
	it_msg_fill(13, new_msg, sizeof(new_msg));
	it_img_b1(&im, old_msg, sizeof(old_msg));
	oracle_write(&pristine, &im, new_msg, sizeof(new_msg), &x);
	zassert_true(x.count >= 2, "the write takes %zu WRITEs", x.count);
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
}

/* The length byte at data index t + 1 of `tag`. */
static uint8_t length_byte(void)
{
	uint8_t l;

	t2t_tag_get(&tag, &im.areas, im.t + 1U, &l, 1U);

	return l;
}

/*
 * The tag refuses the first WRITE (NACK) every time: the backend activates
 * it again and sends the WRITE once more (Digital 2.3 Req 12.6.1.2), which
 * it refuses again: -EACCES, the same WRITE twice on air with one recovery
 * between, and the tag unchanged (rw.h).
 */
ZTEST(it_fail, test_nack_first_write)
{
	static_old_new();
	t2t_tag_refuse(&tag, x.bno[0]);
	pristine = tag;

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	zassert_equal(nfcs_rw_write_ndef(&it_stack, new_msg, sizeof(new_msg)), -EACCES);
	(void)it_check_air(0, true);
	zassert_equal(it_air_writes(), 2, "the refused WRITE and its one resend");
	zassert_equal(it_air_recoveries(), 1);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "tag changed");
	it_read_expect(old_msg, sizeof(old_msg));
	it_stop_idle();
}

/*
 * The tag refuses the second WRITE every time: after the recovery and the
 * resend (Digital 2.3 Req 12.6.1.2), -EACCES, the old message gone and the
 * tag showing an empty NDEF Message TLV (rw.h), so a read is -ENOENT.
 */
ZTEST(it_fail, test_nack_later_write)
{
	size_t len = 0;
	uint8_t buf[64];

	static_old_new();
	/* The second WRITE's block is written by no other WRITE before it. */
	zassert_not_equal(x.bno[1], x.bno[0]);
	t2t_tag_refuse(&tag, x.bno[1]);
	pristine = tag;

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	zassert_equal(nfcs_rw_write_ndef(&it_stack, new_msg, sizeof(new_msg)), -EACCES);
	(void)it_check_air(0, true);
	zassert_equal(it_air_writes(), 3, "WRITE 1, WRITE 2 and its one resend");
	zassert_equal(it_air_recoveries(), 1);
	it_replay_prefix(&x, 1);
	zassert_mem_equal(tag.mem, replay.mem, sizeof(tag.mem), "not the first WRITE alone");
	zassert_equal(length_byte(), 0x00U);
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
	it_stop_idle();
}

/*
 * The tag refuses the second WRITE once (a NACK), then falls back to IDLE
 * (NOTE to Digital 2.3 Req 12.6.1.2): the backend activates it again and
 * sends the WRITE once more, which it takes. The whole write succeeds, and
 * the tag holds the new message; the same WRITE went out twice.
 */
ZTEST(it_fail, test_nack_once_recovered)
{
	static_old_new();

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	/* After it_air_begin(), which clears the tag model's fault with its log. */
	tag.fault = (struct t2t_fault){
		.at = 2, .on = T2T_ON_WRITE, .kind = T2T_FAULT_ERRNO, .ret = -EPROTO};
	zassert_ok(nfcs_rw_write_ndef(&it_stack, new_msg, sizeof(new_msg)));
	(void)it_check_air(0, true);
	zassert_equal(it_air_writes(), x.count + 1);
	zassert_equal(it_air_recoveries(), 1);
	zassert_mem_equal(tag.mem, x.final, tag.blocks * T2T_TAG_BLOCK, "image after the write");
	it_read_expect(new_msg, sizeof(new_msg));
	it_stop_idle();
}

/* A READ-ONLY tag (CC3 = 0Fh): read as usual; a write is -EACCES with nothing sent (rw.h). */
ZTEST(it_fail, test_read_only)
{
	static_old_new();
	t2t_tag_set_cc(&tag, 0xE1U, 0x10U, 0x06U, CC3_READ_ONLY);
	pristine = tag;

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	it_read_expect(old_msg, sizeof(old_msg));
	zassert_equal(nfcs_rw_write_ndef(&it_stack, new_msg, sizeof(new_msg)), -EACCES);
	(void)it_check_air(0, false);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem), "tag changed");
	it_stop_idle();
}

/*
 * The tag leaves the field after the first READ of a read: -ETIMEDOUT (rw.h:
 * a target that has left shows as -ETIMEDOUT or -ENOTCONN). It stays the
 * active target until released; then no poll finds it. Back in the field,
 * it is found again and its message is whole.
 */
ZTEST(it_fail, test_removed_mid_read)
{
	uint8_t msg[80];
	uint8_t buf[sizeof(msg)];
	size_t len = 0;
	struct nfcs_event evt;

	it_msg_fill(14, msg, sizeof(msg));
	it_img_b2(&im, 0x0CU, msg, sizeof(msg));
	it_card_add(0, it_id1, sizeof(it_id1), &tag);

	it_start();
	(void)it_find(it_id1, sizeof(it_id1));
	t2t_card_leave_after(it_emul, &it_cards[0], 1);
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ETIMEDOUT);
	zassert_equal(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP), 0);
	zassert_equal(nfcs_process(&it_stack, &evt, QUIET_TIMEOUT), -EAGAIN);

	nfca_card_emul_set_present(it_emul, &it_cards[0].card, true);
	(void)it_find(it_id1, sizeof(it_id1));
	it_read_expect(msg, sizeof(msg));
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	it_stop_idle();
}

/*
 * The tag leaves the field just before the second WRITE: -ETIMEDOUT; the
 * first WRITE was carried out, so the tag shows an empty NDEF Message TLV
 * (rw.h), and once back in the field it reads as holding no message.
 */
ZTEST(it_fail, test_removed_mid_write)
{
	uint8_t buf[64];
	size_t len = 0;
	uint32_t j;

	static_old_new();
	j = it_write_exchange_index(new_msg, sizeof(new_msg), 1);

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	t2t_card_leave_after(it_emul, &it_cards[0], j);
	zassert_equal(nfcs_rw_write_ndef(&it_stack, new_msg, sizeof(new_msg)), -ETIMEDOUT);
	it_replay_prefix(&x, 1);
	zassert_mem_equal(tag.mem, replay.mem, sizeof(tag.mem), "not the first WRITE alone");
	zassert_equal(length_byte(), 0x00U);
	zassert_equal(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP), 0);

	nfca_card_emul_set_present(it_emul, &it_cards[0].card, true);
	(void)it_find(it_id0, sizeof(it_id0));
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
	it_stop_idle();
}

/*
 * The second READ answer of a read arrives with a wrong CRC_A (a
 * Transmission Error, Digital 2.3 Req 6.4.1.4), and so does the answer to
 * its one retry (Req 12.6.1.1): -EBADMSG; the buffer holds a part of the
 * message from its first byte at most (rw.h); a second read gets the whole
 * message.
 */
ZTEST(it_fail, test_bad_crc_mid_read)
{
	const struct nfca_card_fault crc = {
		.flags = NFCA_CARD_FAULT_CRC, .on = NFCA_CARD_ON_T2T, .skip = 1, .repeat = 1};
	uint8_t msg[80];
	uint8_t buf[sizeof(msg)];
	size_t len = 0;
	size_t k = 0;

	it_msg_fill(15, msg, sizeof(msg));
	it_img_b2(&im, 0x0CU, msg, sizeof(msg));
	it_card_add(0, it_id1, sizeof(it_id1), &tag);

	it_start();
	(void)it_find(it_id1, sizeof(it_id1));
	nfca_card_emul_set_fault(it_emul, &it_cards[0].card, &crc);
	memset(buf, UNTOUCHED, sizeof(buf));
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -EBADMSG);
	while (k < sizeof(msg) && buf[k] == msg[k]) {
		k++;
	}
	zassert_true(k < sizeof(msg), "the whole message read after a damaged answer");
	for (size_t i = k; i < sizeof(buf); i++) {
		zassert_equal(buf[i], UNTOUCHED, "byte %zu written out of order", i);
	}

	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	(void)it_check_air(0, false);
	it_stop_idle();
}

/*
 * The second READ answer of a read arrives with a wrong CRC_A once: the READ
 * is sent again (Digital 2.3 Req 12.6.1.1) and the read gets the whole
 * message; that READ is twice on air, and nothing else is.
 */
ZTEST(it_fail, test_bad_crc_once_retried)
{
	const struct nfca_card_fault crc = {
		.flags = NFCA_CARD_FAULT_CRC, .on = NFCA_CARD_ON_T2T, .skip = 1};
	uint8_t msg[80];
	uint32_t frames;
	uint32_t reads;

	it_msg_fill(15, msg, sizeof(msg));
	it_img_b2(&im, 0x0CU, msg, sizeof(msg));
	it_card_add(0, it_id1, sizeof(it_id1), &tag);

	it_start();
	(void)it_find(it_id1, sizeof(it_id1));
	it_air_begin();
	it_read_expect(msg, sizeof(msg));
	reads = tag.reads;
	frames = it_check_air(0, false);
	zassert_equal(it_air_recoveries(), 0);

	it_air_begin();
	nfca_card_emul_set_fault(it_emul, &it_cards[0].card, &crc);
	it_read_expect(msg, sizeof(msg));
	zassert_equal(it_check_air(0, false), frames + 1, "not one READ more");
	zassert_equal(tag.reads, reads + 1);
	zassert_equal(it_air_recoveries(), 0);
	it_stop_idle();
}

/* The empty tag of Appendix B.1 (NDEF Message TLV of length 0): -ENOENT (rw.h). */
ZTEST(it_fail, test_empty_tag)
{
	uint8_t buf[16];
	size_t len = 0;

	t2t_tag_load_b1(&tag);
	pristine = tag;
	it_card_add(0, it_id0, sizeof(it_id0), &tag);

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
	(void)it_check_air(0, false);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	it_stop_idle();
}

/*
 * A Type 2 tag that is not NDEF-formatted (CC0 00h, not the magic number
 * E1h, T2TOP section 6.1 item 1): read and write are -ENOENT, nothing is
 * written (rw.h).
 */
ZTEST(it_fail, test_not_formatted)
{
	uint8_t buf[16];
	uint8_t msg[8];
	size_t len = 0;

	it_msg_fill(16, msg, sizeof(msg));
	t2t_tag_init(&tag, 16);
	pristine = tag;
	it_card_add(0, it_id0, sizeof(it_id0), &tag);

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
	zassert_equal(nfcs_rw_write_ndef(&it_stack, msg, sizeof(msg)), -ENOENT);
	(void)it_check_air(0, false);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	it_stop_idle();
}

/*
 * The chip fails on the command that would send the second WRITE: -EIO.
 * stack.h "After -EIO": the stack is in FAULT and the target is dropped; stop,
 * then start. The first WRITE was carried out, so the tag reads as holding
 * no message; a new write and a read then work.
 */
ZTEST(it_fail, test_chip_failure_mid_write)
{
	uint8_t buf[64];
	size_t len = 0;
	uint32_t j;

	static_old_new();
	j = it_write_exchange_index(new_msg, sizeof(new_msg), 1);

	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	/* Each exchange is one Transmit with CRC (digital_t2t.h); the j-th after this fails. */
	st25r3916_emul_fail_cmd(it_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, j, 1);
	zassert_equal(nfcs_rw_write_ndef(&it_stack, new_msg, sizeof(new_msg)), -EIO);
	it_replay_prefix(&x, 1);
	zassert_mem_equal(tag.mem, replay.mem, sizeof(tag.mem), "not the first WRITE alone");

	/* stack.h "After -EIO", nfcs_rw_write_ndef(): stop, which drops the target, then start. */
	it_stop_idle();
	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	zassert_equal(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len), -ENOENT);
	zassert_ok(nfcs_rw_write_ndef(&it_stack, new_msg, sizeof(new_msg)));
	zassert_mem_equal(tag.mem, x.final, tag.blocks * T2T_TAG_BLOCK, "image after the write");
	it_read_expect(new_msg, sizeof(new_msg));
	it_stop_idle();
}

ZTEST_SUITE(it_fail, NULL, NULL, it_before, it_after, NULL);
