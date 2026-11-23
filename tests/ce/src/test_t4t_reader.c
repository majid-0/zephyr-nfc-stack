/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 5.4 and 5.5; NFC Forum NDEF
 *          1.0 (2006-07-24) section 3.2 (record layout)
 */

/*
 * A reader reads and writes the emulated Type 4 tag end to end: the
 * reader-side Type 4 tag layer of the stack (subsys/nfc_stack/tag/t4t.c)
 * drives, through the test's ISO-DEP poller (t4t_poller.h) and the fake
 * radio. The stack's own ISO-DEP poller (backend/digital/digital_isodep.c)
 * runs on an ST25R3916 chip device, not on a radio of rf.h, so it cannot be
 * wired to the fake here.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "t4t.h"
#include "t4t_poller.h"

static uint8_t msg[300];
static size_t msg_len;
static uint8_t ro_msg[64];
static size_t ro_len;
NFCS_CE_T4T_DEFINE(rd4_tag, &t4p_id, msg, sizeof(msg), &msg_len, false);
NFCS_CE_T4T_DEFINE(rd4_ro_tag, &t4p_id, ro_msg, sizeof(ro_msg), &ro_len, true);

/* A Text record "hi", language "en": MB ME SR, TNF 1, type "T". */
static const uint8_t msg_hi[] = {0xD1, 0x01, 0x05, 0x54, 0x02, 0x65, 0x6E, 0x68, 0x69};

static struct t4p rd;

static void before(void *f)
{
	ce_before(f);
	memset(msg, 0, sizeof(msg));
	msg_len = 0U;
	memcpy(ro_msg, msg_hi, sizeof(msg_hi));
	ro_len = sizeof(msg_hi);
}

static void start(const struct nfcs_ce_profile *p, uint8_t param)
{
	t4p_start(&rd, &ce_stack, p);
	(void)t4p_rats(&rd, param);
}

ZTEST(ce_t4t_reader, test_detection_finds_an_initialized_tag)
{
	struct nfcs_t4t_tag tag;
	int ret;

	start(&rd4_tag, T4P_PARAM);
	ret = nfcs_t4t_detect(t4p_exchange, &rd, &tag);
	zassert_equal(ret, 0, "detect: %d", ret);
	zassert_equal(tag.nlen, 0U);
	zassert_equal(tag.cc.max_size, sizeof(msg) + 2U);
	zassert_equal(tag.cc.fid, 0xE104U);
	zassert_equal(tag.cc.write_access, 0x00U);
}

ZTEST(ce_t4t_reader, test_a_reader_writes_and_reads_back_a_message)
{
	uint8_t buf[64];
	size_t len = 0U;
	int ret;

	start(&rd4_tag, T4P_PARAM);
	ret = nfcs_t4t_write_ndef(t4p_exchange, &rd, msg_hi, sizeof(msg_hi));
	zassert_equal(ret, 0, "write: %d", ret);
	zassert_equal(rd.written, 1U, "one write event");
	zassert_equal(msg_len, sizeof(msg_hi));
	zassert_mem_equal(msg, msg_hi, sizeof(msg_hi));
	ret = nfcs_t4t_read_ndef(t4p_exchange, &rd, buf, sizeof(buf), &len);
	zassert_equal(ret, 0, "read: %d", ret);
	zassert_equal(len, sizeof(msg_hi));
	zassert_mem_equal(buf, msg_hi, sizeof(msg_hi));
}

ZTEST(ce_t4t_reader, test_a_long_message_in_chained_frames_at_the_smallest_fsd)
{
	static uint8_t big[290];
	static uint8_t buf[300];
	size_t len = 0U;
	int ret;

	/* One record, TNF 2 (media), type "a", long payload (SR clear). */
	big[0] = 0xC2;
	big[1] = 0x01;
	big[2] = 0x00;
	big[3] = 0x00;
	big[4] = 0x01;
	big[5] = (uint8_t)(sizeof(big) - 7U);
	big[6] = 'a';
	for (size_t i = 7U; i < sizeof(big); i++) {
		big[i] = (uint8_t)(i * 7U);
	}
	start(&rd4_tag, 0x00);
	ret = nfcs_t4t_write_ndef(t4p_exchange, &rd, big, sizeof(big));
	zassert_equal(ret, 0, "write: %d", ret);
	ret = nfcs_t4t_read_ndef(t4p_exchange, &rd, buf, sizeof(buf), &len);
	zassert_equal(ret, 0, "read: %d", ret);
	zassert_equal(len, sizeof(big));
	zassert_mem_equal(buf, big, sizeof(big));
	zassert_true(rd.card_chained > 0U, "the card never chained");
	/* An UpdateBinary of MLc bytes is longer than one block of FSC (ce.h). */
	if (MIN(CONFIG_NFC_STACK_CE_T4T_APDU_MAX, 255 + 5) > rd.fsc - 3U) {
		zassert_true(rd.reader_chained > 0U, "the reader never chained");
	}
}

ZTEST(ce_t4t_reader, test_a_read_only_tag_is_read_and_refuses_the_write)
{
	uint8_t buf[64];
	size_t len = 0U;
	int ret;

	start(&rd4_ro_tag, T4P_PARAM);
	ret = nfcs_t4t_read_ndef(t4p_exchange, &rd, buf, sizeof(buf), &len);
	zassert_equal(ret, 0, "read: %d", ret);
	zassert_equal(len, sizeof(msg_hi));
	ret = nfcs_t4t_write_ndef(t4p_exchange, &rd, msg_hi, 3U);
	zassert_equal(ret, -EACCES, "write: %d", ret);
	zassert_equal(ro_len, sizeof(msg_hi));
	zassert_equal(rd.written, 0U);
}

ZTEST(ce_t4t_reader, test_a_reader_with_a_did_reads_the_tag)
{
	uint8_t buf[64];
	size_t len = 0U;
	int ret;

	memcpy(msg, msg_hi, sizeof(msg_hi));
	msg_len = sizeof(msg_hi);
	start(&rd4_tag, 0x85);
	rd.use_did = true;
	ret = nfcs_t4t_read_ndef(t4p_exchange, &rd, buf, sizeof(buf), &len);
	zassert_equal(ret, 0, "read: %d", ret);
	zassert_equal(len, sizeof(msg_hi));
	zassert_mem_equal(buf, msg_hi, sizeof(msg_hi));
}

ZTEST(ce_t4t_reader, test_a_message_longer_than_the_buffer_is_refused_by_the_reader)
{
	static uint8_t big[sizeof(msg) + 1U];
	int ret;

	big[0] = 0xD0;
	start(&rd4_tag, T4P_PARAM);
	ret = nfcs_t4t_write_ndef(t4p_exchange, &rd, big, sizeof(big));
	zassert_not_equal(ret, 0, "write of %zu bytes", sizeof(big));
	zassert_equal(msg_len, 0U);
}

ZTEST_SUITE(ce_t4t_reader, NULL, NULL, before, ce_after, NULL);
