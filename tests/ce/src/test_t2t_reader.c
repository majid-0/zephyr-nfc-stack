/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.3.4 and 2.3.6 (NDEF
 *          Message and Terminator TLV), 6.1 (CC); NFC Forum NDEF 1.0 (2006-07-24) section 3.2
 *          (record layout); NFC Forum Text RTD 1.0 (2006-07-24) section 3.2.1;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.7.2.1 and Table 55
 */

/*
 * A reader reads and writes the emulated Type 2 tag end to end: the
 * reader-side tag layer of the stack (subsys/nfc_stack/tag/t2t.c) drives,
 * through an exchange function that hands each command to the fake radio as
 * a frame of the remote reader and takes back what the emulation sent.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"
#include "t2t.h"

static uint8_t mem64[64];
static uint8_t mem128[128];
static uint8_t mem_ro[64];
NFCS_CE_T2T_DEFINE(rd_tag64, &ce_id_t2t, mem64, sizeof(mem64), false);
NFCS_CE_T2T_DEFINE(rd_tag128, &ce_id_t2t, mem128, sizeof(mem128), false);
NFCS_CE_T2T_DEFINE(rd_tag_ro, &ce_id_t2t, mem_ro, sizeof(mem_ro), true);

/* A Text record "hi", language "en": MB ME SR, TNF 1, type "T". */
static const uint8_t msg_hi[] = {0xD1, 0x01, 0x05, 0x54, 0x02, 0x65, 0x6E, 0x68, 0x69};

static unsigned int reactivations;

/* The remote reader: one command out as a frame, the emulation's answer back. */
static int reader_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	struct nfcs_stack *stack = ctx;
	const struct fake_rf_sent *s;
	bool left;

	s = ce_frame(stack, xfer->tx, xfer->tx_len * 8U, &left);
	if (left) {
		/* The card went to idle: the reader activates it again, as Req 12.6.1.2 asks. */
		reactivations++;
		ce_activate(stack);
	}
	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		return 0;
	}
	if (s == NULL) {
		return -ETIMEDOUT;
	}
	if ((s->tx_bits == 4U) && ((s->tx[0] & 0x0FU) != 0x0AU)) {
		/* A NACK is a Protocol Error, as a backend reports it (Digital 1.0 Req 9.7.2.1). */
		return -EPROTO;
	}
	xfer->rx_len = DIV_ROUND_UP(s->tx_bits, 8U);
	if (xfer->rx_len > xfer->rx_cap) {
		return -EMSGSIZE;
	}
	memcpy(xfer->rx, s->tx, xfer->rx_len);
	xfer->rx_last_bits = (uint8_t)(s->tx_bits % 8U);
	return 0;
}

static void format(uint8_t *mem, size_t len, uint8_t cc2)
{
	memset(mem, 0, len);
	for (size_t i = 0U; i < 10U; i++) {
		mem[i] = (uint8_t)(0x04U + i);
	}
	/* CC: E1h, mapping 1.0, CC2 x 8 data bytes, read and write (T2TOP 6.1). */
	mem[12] = 0xE1;
	mem[13] = 0x10;
	mem[14] = cc2;
	mem[15] = 0x00;
	/* Empty NDEF Message TLV, Terminator TLV (T2TOP 2.3.4, 2.3.6). */
	mem[16] = 0x03;
	mem[17] = 0x00;
	mem[18] = 0xFE;
}

static void before(void *f)
{
	ce_before(f);
	reactivations = 0U;
	format(mem64, sizeof(mem64), 0x06);
	format(mem128, sizeof(mem128), 0x0C);
	format(mem_ro, sizeof(mem_ro), 0x06);
}

static void start(const struct nfcs_ce_profile *p)
{
	const struct nfcs_discovery_cfg cfg = {.listen = p};

	zassert_equal(nfcs_start(&ce_stack, &cfg), 0);
	ce_step(FAKE_RF_STEP_FIELD_ON, NULL, 0U);
	ce_expect_event(&ce_stack, NFCS_EVT_FIELD);
	ce_activate(&ce_stack);
}

ZTEST(ce_t2t_reader, test_an_empty_tag_has_no_message)
{
	uint8_t buf[64];
	size_t len = 0U;

	start(&rd_tag64);
	zassert_equal(nfcs_t2t_read_ndef(reader_exchange, &ce_stack, buf, sizeof(buf), &len),
		      -ENOENT);
}

ZTEST(ce_t2t_reader, test_a_reader_writes_and_reads_back_a_message)
{
	uint8_t buf[64];
	size_t len = 0U;
	int ret;

	start(&rd_tag64);
	ret = nfcs_t2t_write_ndef(reader_exchange, &ce_stack, msg_hi, sizeof(msg_hi));
	zassert_equal(ret, 0, "write: %d", ret);
	ret = nfcs_t2t_read_ndef(reader_exchange, &ce_stack, buf, sizeof(buf), &len);
	zassert_equal(ret, 0, "read: %d", ret);
	zassert_equal(len, sizeof(msg_hi));
	zassert_mem_equal(buf, msg_hi, sizeof(msg_hi));
	/* The image holds it: NDEF Message TLV at byte 16. */
	zassert_equal(mem64[16], 0x03);
	zassert_equal(mem64[17], sizeof(msg_hi));
	zassert_mem_equal(&mem64[18], msg_hi, sizeof(msg_hi));
	zassert_equal(reactivations, 0U);
}

ZTEST(ce_t2t_reader, test_a_dynamic_tag_takes_a_longer_message)
{
	uint8_t msg[80];
	uint8_t buf[96];
	size_t len = 0U;
	int ret;

	/* One short record of 76 payload bytes, TNF 2 (media), type "a". */
	msg[0] = 0xD2;
	msg[1] = 0x01;
	msg[2] = 76U;
	msg[3] = 'a';
	for (size_t i = 4U; i < sizeof(msg); i++) {
		msg[i] = (uint8_t)i;
	}
	start(&rd_tag128);
	ret = nfcs_t2t_write_ndef(reader_exchange, &ce_stack, msg, sizeof(msg));
	zassert_equal(ret, 0, "write: %d", ret);
	ret = nfcs_t2t_read_ndef(reader_exchange, &ce_stack, buf, sizeof(buf), &len);
	zassert_equal(ret, 0, "read: %d", ret);
	zassert_equal(len, sizeof(msg));
	zassert_mem_equal(buf, msg, sizeof(msg));
	zassert_equal(mem128[112], 0x00, "a dynamic lock byte was written");
}

ZTEST(ce_t2t_reader, test_a_read_only_tag_refuses_the_write)
{
	int ret;

	start(&rd_tag_ro);
	ret = nfcs_t2t_write_ndef(reader_exchange, &ce_stack, msg_hi, sizeof(msg_hi));
	zassert_equal(ret, -EACCES, "write: %d", ret);
	zassert_equal(mem_ro[17], 0x00, "the image changed");
	zassert_true(reactivations >= 1U, "a NACK sends the card to idle");
}

ZTEST(ce_t2t_reader, test_a_locked_tag_refuses_the_write)
{
	int ret;

	mem64[10] = 0xFF;
	mem64[11] = 0xFF;
	start(&rd_tag64);
	ret = nfcs_t2t_write_ndef(reader_exchange, &ce_stack, msg_hi, sizeof(msg_hi));
	zassert_equal(ret, -EACCES, "write: %d", ret);
	zassert_equal(mem64[17], 0x00, "the image changed");
}

/*
 * A WRITE lands only once its ACK is out (T-42, decided): a radio that cannot
 * send the 4-bit ACK (the ST25R3916B in passive target mode, DS13541 Table 71
 * with Table 28 note 1) leaves the reader told nothing, so the block must
 * stay as it was.
 */
ZTEST(ce_t2t_reader, test_a_write_whose_ack_is_not_sent_does_not_land)
{
	const uint8_t w[6] = {0xA2, 0x05, 0xA1, 0xA2, 0xA3, 0xA4};
	uint8_t img[sizeof(mem64)];
	struct nfcs_event evt;

	start(&rd_tag64);
	memcpy(img, mem64, sizeof(img));
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SEND, -EIO);
	ce_step(FAKE_RF_STEP_FRAME, w, sizeof(w) * 8U);
	(void)nfcs_process(&ce_stack, &evt, K_NO_WAIT);
	zassert_mem_equal(mem64, img, sizeof(img), "a WRITE whose ACK was not sent landed");
}

/*
 * A radio that refuses the 4-bit ACK (-ENOTSUP, rf.h): nothing is sent, the
 * card stays activated and goes on, and the WRITE does not land. The reader
 * then reads the block as it was.
 */
ZTEST(ce_t2t_reader, test_a_refused_ack_leaves_the_card_listening_and_the_block_as_it_was)
{
	const uint8_t w[6] = {0xA2, 0x05, 0xA1, 0xA2, 0xA3, 0xA4};
	const uint8_t r[2] = {0x30, 0x05};
	const struct fake_rf_sent *s;
	uint8_t img[sizeof(mem64)];
	struct nfcs_event evt;
	bool left;

	start(&rd_tag64);
	memcpy(img, mem64, sizeof(img));
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SEND, -ENOTSUP);
	ce_step(FAKE_RF_STEP_FRAME, w, sizeof(w) * 8U);
	zassert_equal(nfcs_process(&ce_stack, &evt, K_NO_WAIT), -EAGAIN, "the card did not go on");
	zassert_mem_equal(mem64, img, sizeof(img), "a WRITE whose ACK was refused landed");
	s = ce_frame(&ce_stack, r, sizeof(r) * 8U, &left);
	zassert_false(left);
	zassert_not_null(s, "the READ after it was not answered");
	zassert_equal(s->tx_bits, 128U);
	zassert_mem_equal(s->tx, &img[20], 16);
}

ZTEST_SUITE(ce_t2t_reader, NULL, NULL, before, ce_after, NULL);
