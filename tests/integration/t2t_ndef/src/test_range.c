/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.3, 5.1, 5.3, 6.1
 *          item 3, 6.4.1, 6.4.2; NFC Forum Digital Protocol 2.3 (2021-08-03) Reqs 6.4.1.4,
 *          12.6.1.1; include/nfc_stack/rw.h ("The length of the message, and a part of it",
 *          "Sectors, on a Type 2 tag")
 */

/*
 * nfcs_rw_ndef_len() and nfcs_rw_read_ndef_range() from the application
 * down to the card's memory.
 */

#include <string.h>

#include "itest.h"
#include "nfca_card_emul.h"

#define UNTOUCHED 0xEEU
#define CHUNK     64U

/* rw.h: a Type 2 message is at most 2036 bytes (T2TOP 6.1 item 3, less T and a 3-byte L). */
#define DOC_MSG_MAX (255U * 8U - 1U - 3U)

static struct img im;
static uint8_t whole[2100];
static uint8_t streamed[2100];
static uint8_t chunk[CHUNK];

/* CC2 FFh, no area, the TLV at data index 0: message byte j at ByteAddr 20 + j. */
static void build(uint16_t n)
{
	img_start(&im, 0xFF);
	img_ndef(&im, 3U, n, NULL);
	if (4U + n < im.d) {
		t2t_tlvs_byte(&im.s, DOC_TERMINATOR);
	}
	/*
	 * The whole data area of CC2 FFh, to ByteAddr 2055 (block 513 = B), and
	 * the READ of block 512 (t2t.h "READs"), within the memory: a message
	 * that grows between calls lies in it.
	 */
	im.blocks = 516U;
	img_commit(&im);
}

/*
 * The usage of rw.h: the length, then chunks until it is reached, each
 * checked against the length (the tag may change between calls). Returns
 * the bytes streamed.
 */
static size_t stream_by_length(void)
{
	size_t total = 0U;
	size_t offset = 0U;

	zassert_ok(nfcs_rw_ndef_len(&it_stack, &total));
	while (offset < total) {
		size_t got = 0U;
		size_t now = 0U;
		int ret = nfcs_rw_read_ndef_range(&it_stack, offset, chunk, sizeof(chunk), &got,
						  &now);

		zassert_ok(ret, "offset %zu: %d", offset, ret);
		zassert_equal(now, total, "offset %zu: the length changed", offset);
		zassert_equal(got, MIN(sizeof(chunk), total - offset));
		memcpy(&streamed[offset], chunk, got);
		offset += got;
	}

	return offset;
}

/*
 * rw.h "Edges": no length first; stop on *len < cap. When n is a multiple
 * of the chunk the call at offset n reads 0 bytes, with *msg_len = n.
 */
static size_t stream_until_short(void)
{
	size_t offset = 0U;

	for (;;) {
		size_t got = 0U;
		size_t now = 0U;
		int ret = nfcs_rw_read_ndef_range(&it_stack, offset, chunk, sizeof(chunk), &got,
						  &now);

		zassert_ok(ret, "offset %zu: %d", offset, ret);
		if (got == 0U) {
			zassert_equal(now, offset, "0 bytes at %zu, *msg_len %zu", offset, now);
			zassert_equal(offset % sizeof(chunk), 0U);
		}
		memcpy(&streamed[offset], chunk, got);
		offset += got;
		if (got < sizeof(chunk)) {
			zassert_equal(offset, now);
			break;
		}
	}

	return offset;
}

/*
 * The longest message, 2036 bytes into sector 2, streamed in
 * chunks of 64 bytes: equal to the message nfcs_rw_read_ndef() reads; the
 * tag in sector 0 after every call (rw.h "Sectors"); nothing written.
 */
ZTEST(it_range, test_stream_the_longest_message)
{
	size_t len = 0U;

	build(DOC_MSG_MAX);
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_start();
	(void)it_find(it_id0, sizeof(it_id0));

	zassert_ok(nfcs_rw_read_ndef(&it_stack, whole, sizeof(whole), &len));
	zassert_equal(len, DOC_MSG_MAX);
	for (size_t k = 0U; k < len; k++) {
		zassert_equal(whole[k], msg_pattern(k), "byte %zu", k);
	}

	memset(streamed, UNTOUCHED, sizeof(streamed));
	zassert_equal(stream_by_length(), DOC_MSG_MAX);
	zassert_mem_equal(streamed, whole, DOC_MSG_MAX);
	zassert_equal(tag.sector, 0U);

	memset(streamed, UNTOUCHED, sizeof(streamed));
	zassert_equal(stream_until_short(), DOC_MSG_MAX);
	zassert_mem_equal(streamed, whole, DOC_MSG_MAX);

	zassert_equal(tag.writes, 0U);
	zassert_equal(tag.bad_cmds, 0U);
	zassert_equal(tag.sector, 0U);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	it_stop_idle();
}

/* rw.h "Edges": on 31 whole chunks the walk ends on the read of 0 bytes at offset 1984. */
ZTEST(it_range, test_stream_a_whole_number_of_chunks)
{
	build(31U * CHUNK);
	it_card_add(0, it_id1, sizeof(it_id1), &tag);
	it_start();
	(void)it_find(it_id1, sizeof(it_id1));

	memset(streamed, UNTOUCHED, sizeof(streamed));
	zassert_equal(stream_until_short(), 31U * CHUNK);
	for (size_t k = 0U; k < 31U * CHUNK; k++) {
		zassert_equal(streamed[k], msg_pattern(k), "byte %zu", k);
	}
	zassert_equal(stream_by_length(), 31U * CHUNK);
	it_stop_idle();
}

/*
 * rw.h "CHOSEN: nothing is kept between calls": the
 * card's memory changed between range calls. A new length shows in
 * *msg_len; a range now past the end is -EINVAL with *msg_len (rw.h "Edges");
 * no message is -ENOENT; a change that keeps the length is not seen, and
 * the bytes read are those on the tag at each call.
 */
ZTEST(it_range, test_the_message_changes_between_calls)
{
	size_t got = 0U;
	size_t now = 0U;

	build(300U);
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_start();
	(void)it_find(it_id0, sizeof(it_id0));

	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 0U, chunk, sizeof(chunk), &got, &now));
	zassert_equal(now, 300U);
	zassert_equal(got, CHUNK);

	/* Grows to 400 bytes (L FFh 01h 90h, T2TOP 2.3). */
	tag.mem[18] = 0x01U;
	tag.mem[19] = 0x90U;
	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 290U, chunk, sizeof(chunk), &got, &now));
	zassert_equal(now, 400U);
	zassert_equal(got, CHUNK);
	zassert_mem_equal(chunk, &tag.mem[20U + 290U], CHUNK);

	/* The same length, other bytes: not detected; this call reads them. */
	tag.mem[20U + 100U] ^= 0xFFU;
	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 64U, chunk, sizeof(chunk), &got, &now));
	zassert_equal(now, 400U);
	zassert_equal(chunk[36], (uint8_t)(msg_pattern(100U) ^ 0xFFU));

	/* Shrinks to 50, below the offset 128. */
	tag.mem[18] = 0x00U;
	tag.mem[19] = 50U;
	memset(chunk, UNTOUCHED, sizeof(chunk));
	now = 0U;
	zassert_equal(nfcs_rw_read_ndef_range(&it_stack, 128U, chunk, sizeof(chunk), &got, &now),
		      -EINVAL);
	zassert_equal(now, 50U);
	zassert_equal(chunk[0], UNTOUCHED);
	zassert_ok(nfcs_rw_ndef_len(&it_stack, &got));
	zassert_equal(got, 50U);

	/* Emptied: L 0 (RQ_T2T_MEM_031). */
	tag.mem[19] = 0x00U;
	zassert_equal(nfcs_rw_read_ndef_range(&it_stack, 0U, chunk, sizeof(chunk), &got, &now),
		      -ENOENT);
	zassert_equal(nfcs_rw_ndef_len(&it_stack, &got), -ENOENT);
	zassert_equal(tag.writes, 0U);
	it_stop_idle();
}

/* Answers of the T2T kind (READ data, ACK, NACK: nfca_card.h) before log entry @p upto. */
static uint8_t answers_before(unsigned int upto)
{
	unsigned int n = 0U;

	for (unsigned int k = 0U; k < upto; k++) {
		const struct t2t_log_entry *e = &tag.log[k];

		if ((t2t_log_is_read(e) && (e->ret == 0)) ||
		    (t2t_log_is_sel1(e) && (e->ret == 0))) {
			n++;
		}
	}

	return (uint8_t)n;
}

/*
 * A range in sector 1 whose READ answer arrives with a wrong
 * CRC_A, and so does its one retry (Digital 2.3 Reqs 6.4.1.4, 12.6.1.1):
 * -EBADMSG. rw.h "Sectors": the call still selects sector 0 before it
 * returns, and after -EBADMSG the application releases the target before
 * the next NDEF call; found again, the range is read.
 */
ZTEST(it_range, test_a_damaged_answer_in_sector_1)
{
	struct nfca_card_fault crc = {
		.flags = NFCA_CARD_FAULT_CRC, .on = NFCA_CARD_ON_T2T, .repeat = 1};
	unsigned int first = 0U;
	size_t got = 0U;
	size_t now = 0U;
	int ret;

	/* Message bytes 1100 to 1199 at ByteAddr 1120 to 1219: sector 1. */
	build(1500U);
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_start();
	(void)it_find(it_id0, sizeof(it_id0));

	t2t_tag_clear_log(&tag);
	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 1100U, whole, 100U, &got, &now));
	for (unsigned int k = 0U; k < MIN(tag.exchanges, T2T_TAG_LOG_MAX); k++) {
		if (t2t_log_is_read(&tag.log[k]) && (tag.log[k].sector == 1U)) {
			first = k;
			break;
		}
	}
	zassert_true(first > 0U, "no READ in sector 1");

	crc.skip = answers_before(first);
	t2t_tag_clear_log(&tag);
	nfca_card_emul_set_fault(it_emul, &it_cards[0].card, &crc);
	memset(whole, UNTOUCHED, sizeof(whole));
	got = 0x1234U;
	now = 0x1234U;
	ret = nfcs_rw_read_ndef_range(&it_stack, 1100U, whole, 100U, &got, &now);
	zassert_equal(ret, -EBADMSG, "%d", ret);
	zassert_equal(got, 0x1234U, "*len written on 0 only");
	zassert_equal(now, 0x1234U, "*msg_len written on 0 only");
	zassert_equal(tag.sector, 0U, "rw.h: sector 0 selected again before the return");
	for (size_t k = 100U; k < sizeof(whole); k++) {
		zassert_equal(whole[k], UNTOUCHED, "byte %zu", k);
	}

	zassert_ok(nfcs_rw_release(&it_stack, NFCS_RELEASE_DROP));
	(void)it_find(it_id0, sizeof(it_id0));
	zassert_ok(nfcs_rw_read_ndef_range(&it_stack, 1100U, whole, 100U, &got, &now));
	zassert_equal(got, 100U);
	zassert_equal(now, 1500U);
	for (size_t k = 0U; k < 100U; k++) {
		zassert_equal(whole[k], msg_pattern(1100U + k), "byte %zu", k);
	}
	zassert_equal(tag.sector, 0U);
	it_stop_idle();
}

ZTEST_SUITE(it_range, NULL, NULL, it_before, it_after, NULL);
