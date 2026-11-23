/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5.1, 5.2, 6.1
 *          and Appendices B and D, Tables 3 to 5; NFC Forum Digital Protocol 1.0 (2010-11-17)
 *          Tables 53 and 55 (NACK and ACK)
 */

/*
 * Self-tests of the tag model against the documents, so that a wrong model
 * does not hide a wrong layer. Nothing here calls the layer.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "t2t_tag.h"

static struct t2t_tag m;

static int read_block(struct t2t_tag *tg, uint8_t bno, uint8_t *rx, size_t *rx_len,
		      uint8_t *last_bits)
{
	uint8_t tx[2] = {0x30, bno};
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = sizeof(tx),
		.rx = rx,
		.rx_cap = 16U,
		.timeout = K_MSEC(100),
	};
	int ret = t2t_tag_exchange(tg, &x);

	*rx_len = x.rx_len;
	*last_bits = x.rx_last_bits;

	return ret;
}

static int write_block(struct t2t_tag *tg, uint8_t bno, const uint8_t d[4], uint8_t *rx,
		       size_t *rx_len, uint8_t *last_bits)
{
	uint8_t tx[6] = {0xA2, bno, d[0], d[1], d[2], d[3]};
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = sizeof(tx),
		.rx = rx,
		.rx_cap = 1U,
		.timeout = K_MSEC(100),
	};
	int ret = t2t_tag_exchange(tg, &x);

	*rx_len = x.rx_len;
	*last_bits = x.rx_last_bits;

	return ret;
}

ZTEST(t2t_model, test_b1_image_is_figure_5)
{
	t2t_tag_load_b1(&m);

	/* T2TOP Appendix B.1, Figure 5: 16 blocks. */
	zassert_equal(m.blocks, 16U);
	/* Lock0 = Lock1 = 00h, block 2 bytes 2 and 3. */
	zassert_equal(m.mem[10], 0x00);
	zassert_equal(m.mem[11], 0x00);
	/* CC E1h 10h 06h 00h. */
	zassert_mem_equal(&m.mem[12], ((uint8_t[]){0xE1, 0x10, 0x06, 0x00}), 4);
	/* Block 4: 03h 00h FEh. */
	zassert_mem_equal(&m.mem[16], ((uint8_t[]){0x03, 0x00, 0xFE}), 3);
}

ZTEST(t2t_model, test_b2_image_is_figure_6)
{
	struct t2t_layout l;

	t2t_tag_load_b2(&m, &l);

	/* T2TOP Appendix B.2, Figure 6: 32 blocks (k = 31). */
	zassert_equal(m.blocks, 32U);
	zassert_mem_equal(&m.mem[12], ((uint8_t[]){0xE1, 0x10, 0x0C, 0x00}), 4);
	/* Blocks 4 to 7. */
	zassert_mem_equal(&m.mem[16], ((uint8_t[]){0x01, 0x03, 0xE0, 0x06}), 4);
	zassert_mem_equal(&m.mem[20], ((uint8_t[]){0x33, 0x02, 0x03, 0xE1}), 4);
	zassert_mem_equal(&m.mem[24], ((uint8_t[]){0x0F, 0x03, 0x03, 0x00}), 4);
	zassert_equal(m.mem[28], 0xFE);
	/* Lock2 = 00h at block 28 byte 0, ByteAddr 112. */
	zassert_equal(m.mem[112], 0x00);
	/* Lock area 112 (1 byte), reserved area 113 to 127. */
	zassert_equal(l.count, 2U);
	zassert_equal(l.area[0].start, 112U);
	zassert_equal(l.area[0].len, 1U);
	zassert_equal(l.area[1].start, 113U);
	zassert_equal(l.area[1].len, 15U);
}

ZTEST(t2t_model, test_layout_mapping_follows_section_2_2_3)
{
	struct t2t_layout l;

	t2t_tag_load_b2(&m, &l);

	/* No area: data index 0 is ByteAddr 16 (RQ_T2T_MEM_003). */
	zassert_equal(t2t_layout_phys(NULL, 0U), 16U);
	zassert_equal(t2t_layout_phys(NULL, 47U), 63U);

	/*
	 * Appendix B.2: 4 x (31 - 3) - 1 - 15 = 96 data bytes (section 2.2.3),
	 * Data95 at block 27 byte 3 (ByteAddr 111), so data index 95 is 111 and
	 * the next data byte comes after the areas, at 128.
	 */
	zassert_equal(t2t_layout_phys(&l, 95U), 111U);
	zassert_equal(t2t_layout_phys(&l, 96U), 128U);

	/* Overlapping areas count once. */
	struct t2t_layout o = {
		.area = {{.start = 64U, .len = 8U}, {.start = 68U, .len = 8U}},
		.count = 2U,
	};

	zassert_equal(t2t_layout_phys(&o, 47U), 63U);
	zassert_equal(t2t_layout_phys(&o, 48U), 76U);
}

ZTEST(t2t_model, test_read_returns_16_bytes_from_bno)
{
	uint8_t rx[16];
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);

	/* T2TOP section 5.1: BNo 03h returns blocks 3, 4, 5 and 6. */
	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_equal(len, 16U);
	zassert_equal(bits, 0U);
	zassert_mem_equal(rx, &m.mem[12], 16);
	/* Appendix C.2.2 response: E1 10 06 00 03 00 FE ... */
	zassert_mem_equal(rx, ((uint8_t[]){0xE1, 0x10, 0x06, 0x00, 0x03, 0x00, 0xFE}), 7);
	zassert_equal(m.reads, 1U);
}

ZTEST(t2t_model, test_read_past_the_end_follows_the_switch)
{
	uint8_t rx[16];
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);

	/* Blocks 14, 15, then two past the end of 16 blocks. */
	m.past_end = T2T_PAST_ROLL;
	zassert_ok(read_block(&m, 14U, rx, &len, &bits));
	zassert_mem_equal(rx, &m.mem[56], 8);
	zassert_mem_equal(&rx[8], &m.mem[0], 8, "roll-over to block 0");

	m.past_end = T2T_PAST_FILL;
	m.fill = 0xA5U;
	zassert_ok(read_block(&m, 14U, rx, &len, &bits));
	zassert_mem_equal(rx, &m.mem[56], 8);
	for (int k = 8; k < 16; k++) {
		zassert_equal(rx[k], 0xA5);
	}

	m.past_end = T2T_PAST_NACK;
	zassert_equal(read_block(&m, 14U, rx, &len, &bits), -EPROTO);
	zassert_ok(read_block(&m, 12U, rx, &len, &bits), "a window inside the memory");

	/* BNo past the end: the same switch for all four blocks. */
	m.past_end = T2T_PAST_ROLL;
	zassert_ok(read_block(&m, 17U, rx, &len, &bits));
	zassert_mem_equal(rx, &m.mem[4], 16);
}

ZTEST(t2t_model, test_write_replaces_a_block_and_acks)
{
	static const uint8_t d[4] = {0x11, 0x22, 0x33, 0x44};
	uint8_t rx[1] = {0};
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);

	/* T2TOP section 5.2: 4 bytes at once; ACK Ah, 4 bits (Digital 1.0 Table 55). */
	zassert_ok(write_block(&m, 5U, d, rx, &len, &bits));
	zassert_equal(len, 1U);
	zassert_equal(bits, 4U);
	zassert_equal(rx[0], 0x0A);
	zassert_mem_equal(&m.mem[20], d, 4);
	zassert_equal(m.writes, 1U);
	zassert_equal(m.writes_done, 1U);

	/* A READ right after the WRITE returns it (assumption 6). */
	uint8_t r[16];

	zassert_ok(read_block(&m, 5U, r, &len, &bits));
	zassert_mem_equal(r, d, 4);
}

ZTEST(t2t_model, test_cc_and_lock_bytes_are_or_ed)
{
	uint8_t rx[1];
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);

	/* T2TOP section 6.1: the CC becomes old OR new; a 1b stays 1b. */
	zassert_ok(write_block(&m, 3U, (uint8_t[]){0x00, 0x00, 0x00, 0x0F}, rx, &len, &bits));
	zassert_mem_equal(&m.mem[12], ((uint8_t[]){0xE1, 0x10, 0x06, 0x0F}), 4);
	zassert_ok(write_block(&m, 3U, (uint8_t[]){0x00, 0x00, 0x00, 0x00}, rx, &len, &bits));
	zassert_mem_equal(&m.mem[12], ((uint8_t[]){0xE1, 0x10, 0x06, 0x0F}), 4);

	/* Static lock bytes: a lock bit never returns to 0b (section 2.1.2). */
	uint8_t internal8 = m.mem[8];

	zassert_ok(write_block(&m, 2U, (uint8_t[]){0x77, 0x66, 0x01, 0x80}, rx, &len, &bits));
	zassert_equal(m.mem[10], 0x01);
	zassert_equal(m.mem[11], 0x80);
	zassert_ok(write_block(&m, 2U, (uint8_t[]){0x77, 0x66, 0x00, 0x00}, rx, &len, &bits));
	zassert_equal(m.mem[10], 0x01);
	zassert_equal(m.mem[11], 0x80);
	/* Internal bytes are replaced (assumption 5). */
	zassert_not_equal(internal8, 0x77);
	zassert_equal(m.mem[8], 0x77);

	/* A dynamic lock byte marked as OR (section 2.2.2). */
	struct t2t_layout l;

	t2t_tag_load_b2(&m, &l);
	zassert_ok(write_block(&m, 28U, (uint8_t[]){0x3F, 0x01, 0x02, 0x03}, rx, &len, &bits));
	zassert_ok(write_block(&m, 28U, (uint8_t[]){0x00, 0x01, 0x02, 0x03}, rx, &len, &bits));
	zassert_equal(m.mem[112], 0x3F);
	zassert_equal(m.mem[113], 0x01);
}

ZTEST(t2t_model, test_refused_and_missing_blocks_nack)
{
	static const uint8_t d[4] = {1, 2, 3, 4};
	uint8_t rx[1];
	size_t len;
	uint8_t bits;
	uint8_t old[4];

	t2t_tag_load_b1(&m);
	t2t_tag_refuse(&m, 6U);
	memcpy(old, &m.mem[24], 4);

	/* A NACK is the exchange returning -EPROTO (t2t.h "Exchanges"). */
	zassert_equal(write_block(&m, 6U, d, rx, &len, &bits), -EPROTO);
	zassert_mem_equal(&m.mem[24], old, 4);
	/* A block past the last one (assumption 3). */
	zassert_equal(write_block(&m, 16U, d, rx, &len, &bits), -EPROTO);
	zassert_equal(m.writes_done, 0U);
}

ZTEST(t2t_model, test_all_static_lock_bits_make_blocks_3_to_15_read_only)
{
	static const uint8_t d[4] = {0x11, 0x22, 0x33, 0x44};
	uint8_t rx[1];
	size_t len;
	uint8_t bits;
	uint8_t old[4];

	/* Default (assumption 4): lock bits do not stop a WRITE. */
	t2t_tag_load_b1(&m);
	m.mem[10] = 0xFF;
	m.mem[11] = 0xFF;
	zassert_ok(write_block(&m, 4U, d, rx, &len, &bits));

	/* T2TOP s2.1.2: all static lock bits 1b, CC and data area read only. */
	t2t_tag_load_b1(&m);
	m.static_lock_enforced = true;
	zassert_ok(write_block(&m, 4U, d, rx, &len, &bits), "lock bits still 0b");
	m.mem[10] = 0xFF;
	m.mem[11] = 0xFF;
	for (uint8_t b = 3U; b <= 15U; b++) {
		memcpy(old, &m.mem[b * 4U], 4);
		zassert_equal(write_block(&m, b, d, rx, &len, &bits), -EPROTO, "block %u", b);
		zassert_mem_equal(&m.mem[b * 4U], old, 4, "block %u changed", b);
	}
	/* Blocks 0 to 2 are outside the CC and data area. */
	zassert_ok(write_block(&m, 1U, d, rx, &len, &bits));
	/* One lock bit short of all: no mapping is given, so WRITEs pass. */
	m.mem[11] = 0xFE;
	zassert_ok(write_block(&m, 5U, d, rx, &len, &bits));
}

ZTEST(t2t_model, test_a_scripted_answer)
{
	uint8_t rx[16];
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);
	m.fault = (struct t2t_fault){.at = 1U,
				     .on = T2T_ON_WRITE,
				     .kind = T2T_FAULT_ANSWER,
				     .rx_len = 2U,
				     .rx_last_bits = 4U,
				     .rx0 = 0x0AU};
	zassert_ok(write_block(&m, 5U, (uint8_t[]){1, 2, 3, 4}, rx, &len, &bits));
	zassert_equal(len, 2U);
	zassert_equal(bits, 4U);
	zassert_equal(rx[0], 0x0A);
	zassert_not_equal(m.mem[20], 1, "not performed");
}

/* T2T_FAULT_TAIL: the READ's bytes from the offset on replaced, once; the next READ is true. */
ZTEST(t2t_model, test_a_read_with_its_tail_replaced)
{
	uint8_t rx[16];
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);
	m.fault = (struct t2t_fault){
		.at = 1U, .on = T2T_ON_READ, .kind = T2T_FAULT_TAIL, .rx_len = 12U, .rx0 = 0xFEU};
	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_equal(len, 16U);
	zassert_equal(bits, 0U);
	zassert_mem_equal(rx, &m.mem[12], 12, "the bytes before the offset");
	for (size_t k = 12U; k < 16U; k++) {
		zassert_equal(rx[k], 0xFE, "byte %zu", k);
	}
	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_mem_equal(rx, &m.mem[12], 16, "the second READ");
}

ZTEST(t2t_model, test_other_commands_and_small_buffers)
{
	static const uint8_t other[] = {0x50, 0x00};
	uint8_t rx[16];
	struct nfcs_xfer x = {
		.tx = other,
		.tx_len = sizeof(other),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};

	t2t_tag_load_b1(&m);

	/* Assumption 7: no answer. */
	zassert_equal(t2t_tag_exchange(&m, &x), -ETIMEDOUT);
	zassert_equal(m.bad_cmds, 1U);
	/* A READ of 3 bytes is not a READ. */
	x.tx = (uint8_t[]){0x30, 0x04, 0x00};
	x.tx_len = 3U;
	zassert_equal(t2t_tag_exchange(&m, &x), -ETIMEDOUT);

	/* Assumption 8: the answer does not fit. */
	x.tx = (uint8_t[]){0x30, 0x04};
	x.tx_len = 2U;
	x.rx_cap = 15U;
	zassert_equal(t2t_tag_exchange(&m, &x), -EMSGSIZE);

	zassert_equal(t2t_tag_exchange(NULL, &x), -EINVAL);
	zassert_equal(t2t_tag_exchange(&m, NULL), -EINVAL);
}

ZTEST(t2t_model, test_faults_hit_the_nth_exchange)
{
	static const uint8_t d[4] = {9, 8, 7, 6};
	uint8_t rx[16];
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);
	m.fault = (struct t2t_fault){
		.at = 2U, .on = T2T_ON_ANY, .kind = T2T_FAULT_ERRNO, .ret = -EBADMSG};

	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_equal(write_block(&m, 5U, d, rx, &len, &bits), -EBADMSG);
	zassert_not_equal(m.mem[20], 9, "a fault without 'performed' changes nothing");
	zassert_ok(write_block(&m, 5U, d, rx, &len, &bits), "played once");

	/* A lost ACK: the WRITE is carried out, the exchange fails. */
	t2t_tag_load_b1(&m);
	m.fault = (struct t2t_fault){.at = 1U,
				     .on = T2T_ON_WRITE,
				     .kind = T2T_FAULT_ERRNO,
				     .ret = -ETIMEDOUT,
				     .performed = true};
	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_equal(write_block(&m, 5U, d, rx, &len, &bits), -ETIMEDOUT);
	zassert_mem_equal(&m.mem[20], d, 4);

	/* Malformed answers. */
	t2t_tag_load_b1(&m);
	m.fault = (struct t2t_fault){.at = 1U, .on = T2T_ON_READ, .kind = T2T_FAULT_SHORT};
	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_equal(len, 15U);

	m.fault = (struct t2t_fault){.at = 2U, .on = T2T_ON_READ, .kind = T2T_FAULT_PARTIAL};
	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_equal(len, 16U);
	zassert_equal(bits, 4U);

	m.fault = (struct t2t_fault){.at = 1U, .on = T2T_ON_WRITE, .kind = T2T_FAULT_FULL_BYTE};
	zassert_ok(write_block(&m, 5U, d, rx, &len, &bits));
	zassert_equal(len, 1U);
	zassert_equal(bits, 0U);
	zassert_equal(rx[0], 0x0A);

	m.fault = (struct t2t_fault){
		.at = 2U, .on = T2T_ON_WRITE, .kind = T2T_FAULT_ACK_HIGH, .performed = true};
	zassert_ok(write_block(&m, 6U, d, rx, &len, &bits));
	zassert_equal(rx[0], 0xFA);
	zassert_equal(bits, 4U);
	zassert_mem_equal(&m.mem[24], d, 4);
}

ZTEST(t2t_model, test_log_records_every_exchange)
{
	uint8_t rx[16];
	size_t len;
	uint8_t bits;

	t2t_tag_load_b1(&m);
	zassert_ok(read_block(&m, 3U, rx, &len, &bits));
	zassert_ok(write_block(&m, 4U, (uint8_t[]){1, 2, 3, 4}, rx, &len, &bits));

	zassert_equal(m.exchanges, 2U);
	zassert_true(t2t_log_is_read(&m.log[0]));
	zassert_equal(t2t_log_bno(&m.log[0]), 3U);
	zassert_equal(m.log[0].rx_cap, 16U);
	zassert_true(K_TIMEOUT_EQ(m.log[0].timeout, K_MSEC(100)));
	zassert_true(t2t_log_is_write(&m.log[1]));
	zassert_mem_equal(m.log[1].tx, ((uint8_t[]){0xA2, 4, 1, 2, 3, 4}), 6);
	zassert_equal(m.log[1].rx_cap, 1U);
	zassert_equal(m.log[1].ret, 0);
}

ZTEST(t2t_model, test_tlv_builder_codes_lengths_big_endian)
{
	struct t2t_tlvs s;

	t2t_tlvs_reset(&s);
	/* T2TOP section 2.3, Figure 3: FFh then the word, MSB first (section 2). */
	t2t_tlvs_tlv(&s, 0x03, 0x0123, 3U, NULL, 0U);
	t2t_tlvs_tlv(&s, 0xFD, 5U, 1U, NULL, 0U);
	t2t_tlvs_ctrl(&s, 0x02, 0xE1, 0x0F, 0x03);
	zassert_equal(s.len, 4U + 2U + 5U);
	zassert_mem_equal(
		s.b,
		((uint8_t[]){0x03, 0xFF, 0x01, 0x23, 0xFD, 0x05, 0x02, 0x03, 0xE1, 0x0F, 0x03}),
		11);
}

/* One SECTOR SELECT packet: @p len bytes of @p tx, a 1-byte answer buffer. */
static int sel_packet(struct t2t_tag *tg, const uint8_t *tx, size_t len)
{
	uint8_t rx[1];
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = len,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};

	return t2t_tag_exchange(tg, &x);
}

/*
 * Packet 2 is SecNo and three bytes 00h (T2TOP RQ_T2T_CSE_017, the sender's
 * duty). INFERRED (t2t_tag.h assumption 11): one with an RFU byte other than
 * 00h is no Valid packet 2: OTHER to the tag in
 * SECTOR_SELECT (Appendix D, Requirements 3), no answer, counted in
 * bad_cmds, the sector not selected, and packet 2 no longer due (t2t_tag.h
 * assumption 11). A Valid packet 2 then would be any other command. Catches
 * a model that does not look at the RFU bytes.
 */
ZTEST(t2t_model, test_packet_2_with_rfu_bytes_set_is_other)
{
	static const uint8_t ss1[] = {0xC2, 0xFF};
	static const uint8_t bad[][4] = {
		{0x01, 0xFF, 0x00, 0x00}, {0x01, 0x00, 0x01, 0x00}, {0x01, 0x00, 0x00, 0x80}};
	static const uint8_t good[] = {0x01, 0x00, 0x00, 0x00};

	for (size_t i = 0U; i < ARRAY_SIZE(bad); i++) {
		t2t_tag_init(&m, 2U * T2T_TAG_SECTOR_BLOCKS);
		zassert_ok(sel_packet(&m, ss1, sizeof(ss1)));
		zassert_true(m.pending);
		zassert_equal(sel_packet(&m, bad[i], sizeof(bad[i])), -ETIMEDOUT, "case %zu", i);
		zassert_equal(m.bad_cmds, 1U, "case %zu", i);
		zassert_equal(m.sel2s, 0U, "case %zu", i);
		zassert_equal(m.sector, 0U, "case %zu: sector %u selected", i, m.sector);
		zassert_false(m.pending, "case %zu", i);
		zassert_equal(sel_packet(&m, good, sizeof(good)), -ETIMEDOUT);
		zassert_equal(m.sector, 0U, "case %zu: packet 2 taken without packet 1", i);
		zassert_equal(m.bad_cmds, 2U, "case %zu", i);
	}
	t2t_tag_init(&m, 2U * T2T_TAG_SECTOR_BLOCKS);
	zassert_ok(sel_packet(&m, ss1, sizeof(ss1)));
	zassert_equal(sel_packet(&m, good, sizeof(good)), -ETIMEDOUT);
	zassert_equal(m.sector, 1U);
	zassert_equal(m.bad_cmds, 0U);
}

ZTEST_SUITE(t2t_model, NULL, NULL, NULL, NULL, NULL);
