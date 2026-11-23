/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.3.1,
 *          4.4.1, 5.1 to 5.3, 5.5 to 5.7, 5.9, Tables 7 to 9, 14 to 22, 25 to 34 and Appendix
 *          C.1; ISO/IEC 15693-3:2019 clauses 6, 7.2, 7.4.3, 9.6, 10.4.4, 10.4.18
 */

/*
 * Self-tests of the tag model against the documents, so that a wrong model
 * does not hide a wrong layer. Nothing here calls the layer; this suite is
 * also the one that runs without the layer built.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "t5t_tag.h"

static struct t5t_tag m;

static const uint8_t uid[T5T_TAG_UID_LEN] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0x04, 0xE0};

static uint8_t rx[300];

static int send(struct t5t_tag *tg, const uint8_t *tx, size_t tx_len, size_t cap,
		struct nfcs_xfer *x)
{
	memset(rx, 0xAA, sizeof(rx));
	*x = (struct nfcs_xfer){
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = cap,
		.timeout = K_MSEC(100),
	};

	return t5t_tag_exchange(tg, x);
}

/* An addressed request: 22h, @p code, the UID, then @p n parameter bytes. */
static size_t req(uint8_t *tx, uint8_t flags, uint8_t code, const uint8_t *p, size_t n)
{
	tx[0] = flags;
	tx[1] = code;
	memcpy(&tx[2], uid, T5T_TAG_UID_LEN);
	if (n > 0U) {
		memcpy(&tx[10], p, n);
	}

	return 10U + n;
}

static void setup_mem(uint32_t blocks, uint8_t blen)
{
	t5t_tag_init(&m, blocks, blen, uid);
	for (uint32_t a = 0U; a < blocks * blen; a++) {
		m.mem[a] = (uint8_t)a;
	}
}

ZTEST(t5t_model, test_pattern_never_terminator_or_ndef)
{
	for (uint32_t a = 0U; a < T5T_TAG_MEM_MAX; a++) {
		uint8_t p = t5t_pattern(a);

		zassert_true((p >= 0x40U) && (p <= 0xBFU), "addr %u: %02x", a, p);
	}
	zassert_not_equal(t5t_pattern(0U), t5t_pattern(1U));
}

ZTEST(t5t_model, test_appendix_c1_read_of_the_cc)
{
	/* T5T Appendix C.1: CC E1h 40h 06h 00h; block 1 03h 03h D0h 00h. */
	static const uint8_t blk1[4] = {0x03, 0x03, 0xD0, 0x00};
	/* Table 40, non-addressed: 02h 20h 00h. */
	static const uint8_t tx[3] = {0x02, 0x20, 0x00};
	static const uint8_t tx1[3] = {0x02, 0x20, 0x01};
	struct nfcs_xfer x;

	t5t_tag_init(&m, 16U, 4U, uid);
	t5t_tag_cc4(&m, 0xE1U, 0x40U, 0x06U, 0x00U);
	t5t_tag_put(&m, 4U, blk1, sizeof(blk1));

	zassert_equal(send(&m, tx, sizeof(tx), 33U, &x), 0);
	/* Table 41: 00h then E1h 40h 06h 00h; BLEN 4 from the data length (C.1.2). */
	zassert_equal(x.rx_len, 5U);
	zassert_equal(x.rx_last_bits, 0U);
	zassert_mem_equal(rx, ((uint8_t[]){0x00, 0xE1, 0x40, 0x06, 0x00}), 5);
	/* Tables 42, 44. */
	zassert_equal(send(&m, tx1, sizeof(tx1), 33U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x00, 0x03, 0x03, 0xD0, 0x00}), 5);
	/* Non-addressed requests are carried out and counted (assumption 1). */
	zassert_equal(m.not_addressed, 2U);
}

ZTEST(t5t_model, test_cc_layouts_tables_7_to_9)
{
	t5t_tag_init(&m, 16U, 4U, uid);
	t5t_tag_cc4(&m, 0xE1U, 0x40U, 0x20U, 0x00U);
	zassert_mem_equal(m.mem, ((uint8_t[]){0xE1, 0x40, 0x20, 0x00}), 4, "Table 7");
	t5t_tag_cc8(&m, 0xE1U, 0x40U, 0x01U, 0x03FFU);
	zassert_mem_equal(m.mem, ((uint8_t[]){0xE1, 0x40, 0x00, 0x01, 0x00, 0x00, 0x03, 0xFF}), 8,
			  "Table 8");
	t5t_tag_cc8(&m, 0xE2U, 0x40U, 0x01U, 0x03FFU);
	zassert_mem_equal(m.mem, ((uint8_t[]){0xE2, 0x40, 0x00, 0x01, 0x00, 0x00, 0x03, 0xFF}), 8,
			  "Table 9");
}

ZTEST(t5t_model, test_tlv_builder_l_forms)
{
	static struct t5t_tlvs s;
	static const uint8_t v[2] = {0xAB, 0xCD};

	t5t_tlvs_reset(&s);
	t5t_tlvs_tlv(&s, 0x03U, 2U, 1U, v, 2U);
	t5t_tlvs_tlv(&s, 0xFDU, 0x0123U, 3U, NULL, 0U);
	t5t_tlvs_byte(&s, 0xFEU);
	/* T5T section 4.4.1, Figure 2: 1-byte L; FFh and 2 bytes, most significant first. */
	zassert_equal(s.len, 9U);
	zassert_mem_equal(s.b, ((uint8_t[]){0x03, 0x02, 0xAB, 0xCD, 0xFD, 0xFF, 0x01, 0x23, 0xFE}),
			  9);
}

ZTEST(t5t_model, test_read_single_addressed)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(64U, 8U);
	n = req(tx, 0x22U, 0x20U, (uint8_t[]){5U}, 1U);
	/* T5T Table 19: 11 bytes; Table 20: RES_FLAG and BLEN data bytes. */
	zassert_equal(n, 11U);
	zassert_equal(send(&m, tx, n, 9U, &x), 0);
	zassert_equal(x.rx_len, 9U);
	zassert_equal(rx[0], 0x00U);
	zassert_mem_equal(&rx[1], &m.mem[40], 8);
	zassert_equal(m.log[0].kind, T5T_LOG_READ);
	zassert_equal(m.log[0].block, 5U);
	zassert_equal(m.log[0].count, 1U);
	zassert_equal(m.log[0].rx_cap, 9U);
	zassert_equal(m.reads, 1U);
	zassert_equal(m.not_addressed + m.bad_cmds + m.uid_mismatch, 0U);
}

ZTEST(t5t_model, test_read_multiple_nb_plus_one_blocks)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(64U, 4U);
	/* T5T section 5.5, ISO/IEC 15693-3 clause 10.4.4: NB 06h reads 7 blocks. */
	n = req(tx, 0x22U, 0x23U, (uint8_t[]){3U, 6U}, 2U);
	zassert_equal(send(&m, tx, n, 1U + 28U, &x), 0);
	zassert_equal(x.rx_len, 29U);
	zassert_mem_equal(&rx[1], &m.mem[12], 28);
	zassert_equal(m.log[0].count, 7U);
	/* NB 00h: one block. */
	n = req(tx, 0x22U, 0x23U, (uint8_t[]){3U, 0U}, 2U);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(x.rx_len, 5U);
	/* Without READ_MULTIPLE_BLOCK: error 01h (assumption 3). */
	m.multi = false;
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(x.rx_len, 2U);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x01}), 2);
	zassert_equal(m.bad_cmds, 1U);
}

ZTEST(t5t_model, test_extended_commands_lsb_first)
{
	uint8_t tx[48];
	uint8_t d[4] = {0x11, 0x22, 0x33, 0x44};
	struct nfcs_xfer x;
	size_t n;

	setup_mem(600U, 4U);
	/* T5T Table 27: 2-byte BNo, LSB first (Req 17.14; ISO/IEC 15693-3 clause 7.1 g). */
	n = req(tx, 0x22U, 0x30U, (uint8_t[]){0x2C, 0x01}, 2U);
	zassert_equal(n, 12U);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(m.log[0].block, 300U);
	zassert_mem_equal(&rx[1], &m.mem[1200], 4);
	/* Table 33: 2-byte NB (ISO/IEC 15693-3 Table 76): 0002h is 3 blocks. */
	n = req(tx, 0x22U, 0x33U, (uint8_t[]){0x00, 0x01, 0x02, 0x00}, 4U);
	zassert_equal(n, 14U);
	zassert_equal(send(&m, tx, n, 13U, &x), 0);
	zassert_equal(m.log[1].block, 256U);
	zassert_equal(m.log[1].count, 3U);
	zassert_mem_equal(&rx[1], &m.mem[1024], 12);
	/* Table 29: 2-byte BNo and BLEN data. */
	memcpy(&tx[12], d, 4);
	tx[1] = 0x31U;
	tx[10] = 0x57U;
	tx[11] = 0x02U;
	zassert_equal(send(&m, tx, 16U, 2U, &x), 0);
	zassert_equal(x.rx_len, 1U);
	zassert_equal(rx[0], 0x00U);
	zassert_mem_equal(&m.mem[2396], d, 4);
	zassert_equal(m.log[2].kind, T5T_LOG_WRITE);
	zassert_equal(m.log[2].block, 599U);
	/* Without the 2-byte commands: error 01h. */
	m.ext = false;
	n = req(tx, 0x22U, 0x30U, (uint8_t[]){0x2C, 0x01}, 2U);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x01}), 2);
}

ZTEST(t5t_model, test_write_single_and_locks)
{
	uint8_t tx[48];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(16U, 4U);
	/* T5T Table 21: 11 + BLEN bytes; Table 22: RES_FLAG alone. */
	n = req(tx, 0x22U, 0x21U, (uint8_t[]){2U, 0xDE, 0xAD, 0xBE, 0xEF}, 5U);
	zassert_equal(n, 15U);
	zassert_equal(send(&m, tx, n, 2U, &x), 0);
	zassert_equal(x.rx_len, 1U);
	zassert_equal(rx[0], 0x00U);
	zassert_mem_equal(&m.mem[8], ((uint8_t[]){0xDE, 0xAD, 0xBE, 0xEF}), 4);
	zassert_equal(m.writes_done, 1U);

	/* A locked block: error 12h, nothing changed (T5T Table 18). */
	t5t_tag_lock(&m, 3U);
	n = req(tx, 0x22U, 0x21U, (uint8_t[]){3U, 1, 2, 3, 4}, 5U);
	zassert_equal(send(&m, tx, n, 2U, &x), 0);
	zassert_equal(x.rx_len, 2U);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x12}), 2);
	zassert_mem_equal(&m.mem[12], ((uint8_t[]){12, 13, 14, 15}), 4);
	zassert_equal(m.writes_done, 1U);

	/* A block past the end: error 10h (T5T Table 18). */
	n = req(tx, 0x22U, 0x21U, (uint8_t[]){16U, 1, 2, 3, 4}, 5U);
	zassert_equal(send(&m, tx, n, 2U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x10}), 2);

	/* An error answer that does not fit rx_cap: -EMSGSIZE, not carried out. */
	n = req(tx, 0x22U, 0x21U, (uint8_t[]){4U, 9, 9, 9, 9}, 5U);
	zassert_equal(send(&m, tx, n, 1U, &x), -EMSGSIZE);
	zassert_equal(m.mem[16], 16U);
}

ZTEST(t5t_model, test_read_past_end_and_rx_cap)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(16U, 4U);
	/* Assumption 4: any block past the end refuses the whole READ with 10h. */
	n = req(tx, 0x22U, 0x23U, (uint8_t[]){14U, 2U}, 2U);
	zassert_equal(send(&m, tx, n, 13U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x10}), 2);
	n = req(tx, 0x22U, 0x20U, (uint8_t[]){16U}, 1U);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x10}), 2);
	/* Assumption 8: an answer longer than rx_cap. */
	n = req(tx, 0x22U, 0x20U, (uint8_t[]){1U}, 1U);
	zassert_equal(send(&m, tx, n, 4U, &x), -EMSGSIZE);
}

ZTEST(t5t_model, test_read_with_option_flag_returns_security_status)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(16U, 4U);
	t5t_tag_lock(&m, 3U);
	/* ISO/IEC 15693-3 clause 10.4.4, clause 6 Table 4: status then data, block by block. */
	n = req(tx, 0x62U, 0x23U, (uint8_t[]){2U, 1U}, 2U);
	zassert_equal(send(&m, tx, n, 11U, &x), 0);
	zassert_equal(x.rx_len, 11U);
	zassert_mem_equal(rx, ((uint8_t[]){0x00, 0x00, 8, 9, 10, 11, 0x01, 12, 13, 14, 15}), 11);
}

ZTEST(t5t_model, test_addressing_modes)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(16U, 4U);
	/* Another UID: silence (T5T Req 17.6). */
	n = req(tx, 0x22U, 0x20U, (uint8_t[]){0U}, 1U);
	tx[2] ^= 0x01U;
	zassert_equal(send(&m, tx, n, 5U, &x), -ETIMEDOUT);
	zassert_equal(m.uid_mismatch, 1U);
	/* The UID in the other byte order is another UID. */
	for (int k = 0; k < 8; k++) {
		tx[2 + k] = uid[7 - k];
	}
	zassert_equal(send(&m, tx, n, 5U, &x), -ETIMEDOUT);
	zassert_equal(m.uid_mismatch, 2U);
	/* Select mode while not SELECTED: silence (T5T Req 17.8). */
	zassert_equal(send(&m, (uint8_t[]){0x12, 0x20, 0x00}, 3U, 5U, &x), -ETIMEDOUT);
	zassert_equal(m.not_addressed, 1U);
	/* AMS and SMS together: ignored (T5T Req 17.12). */
	n = req(tx, 0x32U, 0x20U, (uint8_t[]){0U}, 1U);
	zassert_equal(send(&m, tx, n, 5U, &x), -ETIMEDOUT);
	/* RFU bit b7, Inventory, Protocol Extension: disregarded (ISO/IEC 15693-3 clause 7.1 i). */
	n = req(tx, 0xA2U, 0x20U, (uint8_t[]){0U}, 1U);
	zassert_equal(send(&m, tx, n, 5U, &x), -ETIMEDOUT);
	n = req(tx, 0x26U, 0x20U, (uint8_t[]){0U}, 1U);
	zassert_equal(send(&m, tx, n, 5U, &x), -ETIMEDOUT);
	n = req(tx, 0x2AU, 0x20U, (uint8_t[]){0U}, 1U);
	zassert_equal(send(&m, tx, n, 5U, &x), -ETIMEDOUT);
	zassert_equal(m.bad_cmds, 4U);
	/* Low data rate and two subcarriers are still answered (assumption 2). */
	n = req(tx, 0x21U, 0x20U, (uint8_t[]){0U}, 1U);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(m.log[m.exchanges - 1U].tx[0], 0x21U);
}

ZTEST(t5t_model, test_malformed_and_unsupported)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(16U, 4U);
	/* An unknown code: 01h; a wrong length: 02h (T5T Table 18, Req 18.4). */
	n = req(tx, 0x22U, 0x2BU, (uint8_t[]){0U}, 0U);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x01}), 2);
	n = req(tx, 0x22U, 0x20U, (uint8_t[]){0U, 0U}, 2U);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x02}), 2);
	zassert_equal(m.log[1].kind, T5T_LOG_OTHER);
	/* Silent instead. */
	m.silent_bad = true;
	zassert_equal(send(&m, tx, n, 5U, &x), -ETIMEDOUT);
	zassert_equal(m.bad_cmds, 3U);
}

ZTEST(t5t_model, test_write_needs_option_flag)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(16U, 4U);
	m.write_needs_option = true;
	/* ISO/IEC 15693-3 clause 9.6: an unsupported setting is answered with an error. */
	n = req(tx, 0x22U, 0x21U, (uint8_t[]){1U, 7, 7, 7, 7}, 5U);
	zassert_equal(send(&m, tx, n, 2U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x03}), 2);
	zassert_equal(m.mem[4], 4U);
	/* With the Option flag set it is carried out. */
	n = req(tx, 0x62U, 0x21U, (uint8_t[]){1U, 7, 7, 7, 7}, 5U);
	zassert_equal(send(&m, tx, n, 2U, &x), 0);
	zassert_equal(x.rx_len, 1U);
	zassert_mem_equal(&m.mem[4], ((uint8_t[]){7, 7, 7, 7}), 4);
}

ZTEST(t5t_model, test_faults)
{
	uint8_t tx[16];
	uint8_t w[16];
	struct nfcs_xfer x;
	size_t n;
	size_t nw;

	setup_mem(16U, 4U);
	n = req(tx, 0x22U, 0x20U, (uint8_t[]){1U}, 1U);
	nw = req(w, 0x22U, 0x21U, (uint8_t[]){2U, 9, 9, 9, 9}, 5U);

	/* An errno on the second exchange of any kind, for two exchanges. */
	m.fault =
		(struct t5t_fault){.at = 2U, .kind = T5T_FAULT_ERRNO, .ret = -EBADMSG, .count = 2};
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(send(&m, tx, n, 5U, &x), -EBADMSG);
	zassert_true(m.log[1].faulted);
	zassert_equal(send(&m, tx, n, 5U, &x), -EBADMSG);
	zassert_equal(send(&m, tx, n, 5U, &x), 0);

	/* Counted over WRITEs; not carried out, then carried out (a lost answer). */
	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){
		.at = 1U, .on = T5T_ON_WRITE, .kind = T5T_FAULT_ERRNO, .ret = -ETIMEDOUT};
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(send(&m, w, nw, 2U, &x), -ETIMEDOUT);
	zassert_equal(m.mem[8], 8U);
	m.fault.at = 2U;
	m.fault.performed = true;
	zassert_equal(send(&m, w, nw, 2U, &x), -ETIMEDOUT);
	zassert_equal(m.mem[8], 9U);

	/* Answers. */
	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){
		.at = 1U, .on = T5T_ON_READ, .kind = T5T_FAULT_ERROR, .code = 0x0FU};
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_mem_equal(rx, ((uint8_t[]){0x01, 0x0F}), 2);
	zassert_equal(x.rx_len, 2U);

	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){.at = 1U, .kind = T5T_FAULT_FLAGS, .rx0 = 0x02U};
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(x.rx_len, 5U);
	zassert_mem_equal(rx, ((uint8_t[]){0x02, 4, 5, 6, 7}), 5);

	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){.at = 1U, .kind = T5T_FAULT_SHORT};
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(x.rx_len, 4U);

	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){.at = 1U, .kind = T5T_FAULT_LONG, .rx0 = 0x55U};
	zassert_equal(send(&m, tx, n, 5U, &x), -EMSGSIZE);
	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){.at = 1U, .kind = T5T_FAULT_LONG, .rx0 = 0x55U};
	zassert_equal(send(&m, tx, n, 6U, &x), 0);
	zassert_equal(x.rx_len, 6U);
	zassert_equal(rx[5], 0x55U);

	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){.at = 1U, .kind = T5T_FAULT_LAST_BITS, .last_bits = 3U};
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(x.rx_last_bits, 3U);

	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){.at = 1U, .kind = T5T_FAULT_RAW, .raw = {0x01}, .raw_len = 1U};
	zassert_equal(send(&m, tx, n, 5U, &x), 0);
	zassert_equal(x.rx_len, 1U);
	zassert_equal(rx[0], 0x01U);

	/* A WRITE answer one byte short: nothing at all. */
	t5t_tag_clear_log(&m);
	m.fault = (struct t5t_fault){.at = 1U, .kind = T5T_FAULT_SHORT};
	zassert_equal(send(&m, w, nw, 2U, &x), 0);
	zassert_equal(x.rx_len, 0U);
}

ZTEST(t5t_model, test_log_records_and_overflows)
{
	uint8_t tx[16];
	struct nfcs_xfer x;
	size_t n;

	setup_mem(16U, 4U);
	n = req(tx, 0x22U, 0x20U, (uint8_t[]){1U}, 1U);
	zassert_equal(send(&m, tx, n, 7U, &x), 0);
	zassert_equal(m.log[0].tx_len, 11U);
	zassert_mem_equal(m.log[0].tx, tx, 11);
	zassert_equal(m.log[0].rx_cap, 7U);
	zassert_true(K_TIMEOUT_EQ(m.log[0].timeout, K_MSEC(100)));
	zassert_equal(m.log[0].ret, 0);
	zassert_equal(m.log[0].rx_len, 5U);
	zassert_false(m.log_overflow);

	for (unsigned int k = 1U; k <= T5T_TAG_LOG_MAX; k++) {
		(void)send(&m, tx, n, 7U, &x);
	}
	zassert_true(m.log_overflow);
	t5t_tag_clear_log(&m);
	zassert_false(m.log_overflow);
	zassert_equal(m.exchanges, 0U);
}

ZTEST_SUITE(t5t_model, NULL, NULL, NULL, NULL, NULL);
