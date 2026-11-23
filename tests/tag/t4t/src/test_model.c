/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 4.2.1, 5.1,
 *          5.1.2.2, 5.2, 5.5.2 to 5.5.7, Tables 8, 10 to 17, 20 to 25, 28 to 30, Appendices C, E
 *          and F
 */

/*
 * Self-tests of the tag model against the document, so that a wrong model
 * does not hide a wrong layer. Nothing here calls the layer.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "t4t_tag.h"

static struct t4t_tag m;
static uint8_t rx[600];
static size_t rx_len;
static uint8_t rx_bits;

static int send_cap(struct t4t_tag *tg, const uint8_t *tx, size_t tx_len, size_t cap)
{
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = cap,
		.timeout = K_MSEC(5000),
	};
	int ret;

	memset(rx, 0xEE, sizeof(rx));
	ret = t4t_tag_exchange(tg, &x);
	rx_len = x.rx_len;
	rx_bits = x.rx_last_bits;

	return ret;
}

static int send(struct t4t_tag *tg, const uint8_t *tx, size_t tx_len)
{
	return send_cap(tg, tx, tx_len, sizeof(rx));
}

#define SEND(tg, ...)                                                                              \
	send(tg, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static uint16_t sw(void)
{
	return (rx_len >= 2U) ? (uint16_t)((rx[rx_len - 2U] << 8) | rx[rx_len - 1U]) : 0U;
}

/* The commands of T4TOP Appendix E.1. */
static int select_app(struct t4t_tag *tg)
{
	return SEND(tg, 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01,
		    0x00);
}

static int select_fid(struct t4t_tag *tg, uint8_t p2, uint16_t fid)
{
	return SEND(tg, 0x00, 0xA4, 0x00, p2, 0x02, (uint8_t)(fid >> 8), (uint8_t)fid);
}

static int read_bin(struct t4t_tag *tg, uint16_t off, uint8_t le)
{
	return SEND(tg, 0x00, 0xB0, (uint8_t)(off >> 8), (uint8_t)off, le);
}

static int update_bin(struct t4t_tag *tg, uint16_t off, const uint8_t *d, uint8_t lc)
{
	uint8_t tx[5 + 255] = {0x00, 0xD6, (uint8_t)(off >> 8), (uint8_t)off, lc};

	memcpy(&tx[5], d, lc);

	return send(tg, tx, 5U + lc);
}

static void select_ndef(struct t4t_tag *tg)
{
	zassert_ok(select_app(tg));
	zassert_ok(select_fid(tg, 0x0C, tg->ndef_fid));
	zassert_equal(sw(), 0x9000);
}

ZTEST(t4t_model, test_appendix_c_files_are_tables_29_and_30)
{
	/* T4TOP Table 29 and the CC bytes of Appendix E.1's third answer. */
	static const uint8_t cc[] = {0x00, 0x0F, 0x20, 0x00, 0x3B, 0x00, 0x34, 0x04,
				     0x06, 0xE1, 0x04, 0x00, 0x32, 0x00, 0x00};

	t4t_tag_load_b(&m);
	zassert_equal(m.cc_size, 15U);
	zassert_mem_equal(m.cc, cc, sizeof(cc));
	zassert_equal(m.ndef_fid, 0xE104U);
	/* Maximum NDEF file size 0032h: 50 bytes. */
	zassert_equal(m.ndef_size, 50U);
	/* Table 30: NLEN 0003h, D00000h. */
	zassert_mem_equal(m.ndef, ((uint8_t[]){0x00, 0x03, 0xD0, 0x00, 0x00}), 5);
	zassert_equal(t4t_tag_nlen(&m), 3U);
	zassert_equal(t4t_tag_mle(&m), 59U);
	zassert_equal(t4t_tag_mlc(&m), 52U);
	zassert_equal(t4t_tag_max_size(&m), 50U);
}

ZTEST(t4t_model, test_appendix_c1_flow)
{
	t4t_tag_load_b(&m);

	/* E.1 first command: UU..UU 90 00, no FCI by default. */
	zassert_ok(select_app(&m));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), 0x9000);
	zassert_equal(rx_bits, 0U);

	/* Second: 90 00. */
	zassert_ok(select_fid(&m, 0x0C, 0xE103));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), 0x9000);

	/* Third: the 15 CC bytes and 90 00. */
	zassert_ok(read_bin(&m, 0x0000, 0x0F));
	zassert_equal(rx_len, 17U);
	zassert_mem_equal(rx,
			  ((uint8_t[]){0x00, 0x0F, 0x20, 0x00, 0x3B, 0x00, 0x34, 0x04, 0x06, 0xE1,
				       0x04, 0x00, 0x32, 0x00, 0x00, 0x90, 0x00}),
			  17);

	/* Fourth: 90 00. */
	zassert_ok(select_fid(&m, 0x0C, 0xE104));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), 0x9000);

	/*
	 * Fifth: NLEN and 90 00. Appendix E.1 prints 00 0F 90 00; Table 30,
	 * the file of the Appendix C tag that Appendix E uses, holds 0003h, and
	 * so does E.2's answer. The model follows Table 30.
	 */
	zassert_ok(read_bin(&m, 0x0000, 0x02));
	zassert_mem_equal(rx, ((uint8_t[]){0x00, 0x03, 0x90, 0x00}), 4);
	zassert_equal(rx_len, 4U);
}

ZTEST(t4t_model, test_appendix_c2_and_c3)
{
	t4t_tag_load_b(&m);
	select_ndef(&m);

	/* E.2: 00 B0 00 00 0F gives 00 03 D0 00 00 Byte5..Byte14 90 00. */
	zassert_ok(read_bin(&m, 0x0000, 0x0F));
	zassert_equal(rx_len, 17U);
	zassert_mem_equal(rx, ((uint8_t[]){0x00, 0x03, 0xD0, 0x00, 0x00}), 5);
	zassert_mem_equal(&rx[5], &m.ndef[5], 10);
	zassert_equal(sw(), 0x9000);

	/* E.3: 00 D6 00 00 05 00 03 D0 00 00 gives 90 00 and five bytes at offset 0. */
	memset(m.ndef, 0x11, 5);
	zassert_ok(update_bin(&m, 0x0000, (uint8_t[]){0x00, 0x03, 0xD0, 0x00, 0x00}, 5));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), 0x9000);
	zassert_mem_equal(m.ndef, ((uint8_t[]){0x00, 0x03, 0xD0, 0x00, 0x00}), 5);
	zassert_equal(m.updates_done, 1U);
}

ZTEST(t4t_model, test_not_found_is_6a82h)
{
	/* Tables 12, 15, 23: 6A82h with no data. */
	t4t_tag_load_b(&m);
	m.app_present = false;
	zassert_ok(select_app(&m));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), 0x6A82);

	t4t_tag_load_b(&m);
	m.cc_present = false;
	zassert_ok(select_app(&m));
	zassert_ok(select_fid(&m, 0x0C, 0xE103));
	zassert_equal(sw(), 0x6A82);
	zassert_equal(rx_len, 2U);

	t4t_tag_load_b(&m);
	m.ndef_present = false;
	zassert_ok(select_app(&m));
	zassert_ok(select_fid(&m, 0x0C, 0xE104));
	zassert_equal(sw(), 0x6A82);

	/* A file that is not there. */
	t4t_tag_load_b(&m);
	zassert_ok(select_app(&m));
	zassert_ok(select_fid(&m, 0x0C, 0xE105));
	zassert_equal(sw(), 0x6A82);

	/* Another application name, and the 1.0 name without a 1.0 application. */
	zassert_ok(SEND(&m, 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x02,
			0x00));
	zassert_equal(sw(), 0x6A82);
	zassert_ok(
		SEND(&m, 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x00));
	zassert_equal(sw(), 0x6A82);
	zassert_equal(m.selects_v1, 1U);
}

ZTEST(t4t_model, test_the_1_0_application)
{
	/* Appendix F: only the 1.0 application; the 2.0 select fails, the 1.0 one (no Le) works. */
	t4t_tag_load_b(&m);
	m.app_present = false;
	m.app_v1 = true;
	zassert_ok(select_app(&m));
	zassert_equal(sw(), 0x6A82);
	zassert_ok(
		SEND(&m, 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x00));
	zassert_equal(sw(), 0x9000);
	zassert_equal(m.selects_v1, 1U);
	zassert_equal(m.bad_cmds, 0U);
}

ZTEST(t4t_model, test_selection_state_switches)
{
	uint8_t d[2] = {0x12, 0x34};

	/* Default: no file selected at the start; ReadBinary refused with sw_no_file. */
	t4t_tag_load_b(&m);
	zassert_ok(read_bin(&m, 0, 2));
	zassert_equal(sw(), T4T_TAG_SW_NO_FILE);
	zassert_ok(update_bin(&m, 0, d, 2));
	zassert_equal(sw(), T4T_TAG_SW_NO_FILE);

	/* Default: a file select without an application is not found. */
	zassert_ok(select_fid(&m, 0x0C, 0xE103));
	zassert_equal(sw(), 0x6A82);
	m.file_select_without_app = true;
	zassert_ok(select_fid(&m, 0x0C, 0xE103));
	zassert_equal(sw(), 0x9000);
	zassert_equal(m.sel, T4T_SEL_CC);

	/* Default: the application select clears the file selection. */
	zassert_ok(select_app(&m));
	zassert_equal(m.sel, T4T_SEL_NONE);
	m.app_select_keeps_file = true;
	zassert_ok(select_fid(&m, 0x0C, 0xE104));
	zassert_ok(select_app(&m));
	zassert_equal(m.sel, T4T_SEL_NDEF);

	/* Default: a failed select keeps the selection; with the switch it clears it. */
	zassert_ok(select_fid(&m, 0x0C, 0x0001));
	zassert_equal(sw(), 0x6A82);
	zassert_equal(m.sel, T4T_SEL_NDEF);
	zassert_true(m.app_selected);
	m.failed_select_clears = true;
	zassert_ok(select_fid(&m, 0x0C, 0x0001));
	zassert_equal(m.sel, T4T_SEL_NONE);
	zassert_false(m.app_selected);
}

ZTEST(t4t_model, test_p2_switches)
{
	static const struct {
		enum t4t_p2 mode;
		bool ok_0c;
		bool ok_00;
	} cases[] = {
		{T4T_P2_BOTH, true, true},
		{T4T_P2_ONLY_0C, true, false},
		{T4T_P2_ONLY_00, false, true},
	};

	for (size_t c = 0U; c < ARRAY_SIZE(cases); c++) {
		for (int ndef = 0; ndef <= 1; ndef++) {
			uint16_t fid = ndef ? 0xE104U : 0xE103U;
			uint16_t want_0c = T4T_TAG_SW_P2;
			uint16_t want_00 = T4T_TAG_SW_P2;

			t4t_tag_load_b(&m);
			if (ndef) {
				m.p2_ndef = cases[c].mode;
			} else {
				m.p2_cc = cases[c].mode;
			}
			zassert_ok(select_app(&m));
			if (cases[c].ok_0c) {
				want_0c = 0x9000;
			}
			if (cases[c].ok_00) {
				want_00 = 0x9000;
			}
			zassert_ok(select_fid(&m, 0x0C, fid));
			zassert_equal(sw(), want_0c, "case %zu", c);
			zassert_ok(select_fid(&m, 0x00, fid));
			zassert_equal(sw(), want_00, "case %zu", c);
			/* Another P2 is never taken. */
			zassert_ok(select_fid(&m, 0x04, fid));
			zassert_not_equal(sw(), 0x9000);
		}
	}
}

ZTEST(t4t_model, test_fci_switches)
{
	t4t_tag_load_b(&m);
	m.fci_len = 5U;
	zassert_ok(select_app(&m));
	zassert_equal(rx_len, 7U);
	zassert_equal(sw(), 0x9000);
	m.file_fci_len = 3U;
	zassert_ok(select_fid(&m, 0x0C, 0xE103));
	zassert_equal(rx_len, 5U);
	zassert_equal(sw(), 0x9000);

	/* An answer longer than rx_cap: -EMSGSIZE (xfer.h); the select happened (assumption 8). */
	m.fci_len = 257U;
	m.sel = T4T_SEL_CC;
	zassert_equal(send_cap(&m,
			       (const uint8_t[]){0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00,
						 0x00, 0x85, 0x01, 0x01, 0x00},
			       13U, 258U),
		      -EMSGSIZE);
	zassert_equal(m.sel, T4T_SEL_NONE);
	m.fci_len = 256U;
	zassert_ok(send_cap(&m,
			    (const uint8_t[]){0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00,
					      0x85, 0x01, 0x01, 0x00},
			    13U, 258U));
	zassert_equal(rx_len, 258U);
}

ZTEST(t4t_model, test_read_switches)
{
	/* File of 50 bytes, MLe 59 (Table 29). */
	t4t_tag_load_b(&m);
	select_ndef(&m);

	/* Within the file. */
	zassert_ok(read_bin(&m, 40, 10));
	zassert_equal(rx_len, 12U);
	zassert_mem_equal(rx, &m.ndef[40], 10);
	zassert_equal(m.reads_past_end, 0U);

	/* Past the end: short (default), refused, filled. */
	zassert_ok(read_bin(&m, 45, 10));
	zassert_equal(rx_len, 7U);
	zassert_equal(sw(), 0x9000);
	zassert_ok(read_bin(&m, 50, 1));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), 0x9000);
	zassert_equal(m.reads_past_end, 2U);
	m.read_past_end = T4T_READ_PAST_REFUSE;
	zassert_ok(read_bin(&m, 45, 10));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), T4T_TAG_SW_READ_PAST);
	m.read_past_end = T4T_READ_PAST_FILL;
	m.fill = 0xFE;
	zassert_ok(read_bin(&m, 45, 10));
	zassert_equal(rx_len, 12U);
	zassert_mem_equal(rx, &m.ndef[45], 5);
	zassert_mem_equal(&rx[5], ((uint8_t[]){0xFE, 0xFE, 0xFE, 0xFE, 0xFE}), 5);

	/* Above MLe: served (default), clipped, refused. File grown to 100 bytes. */
	m.ndef_size = 100U;
	m.read_past_end = T4T_READ_PAST_SHORT;
	zassert_ok(read_bin(&m, 0, 60));
	zassert_equal(rx_len, 62U);
	zassert_equal(m.reads_over_mle, 1U);
	m.read_over_mle = T4T_READ_MLE_CLIP;
	zassert_ok(read_bin(&m, 0, 60));
	zassert_equal(rx_len, 61U);
	zassert_equal(sw(), 0x9000);
	m.read_over_mle = T4T_READ_MLE_REFUSE;
	zassert_ok(read_bin(&m, 0, 60));
	zassert_equal(sw(), T4T_TAG_SW_READ_MLE);
	zassert_ok(read_bin(&m, 0, 59));
	zassert_equal(rx_len, 61U);

	/* Le 00h: refused (default) or up to 256 bytes. */
	zassert_ok(read_bin(&m, 0, 0));
	zassert_equal(sw(), T4T_TAG_SW_READ_LE0);
	m.read_le0 = T4T_READ_LE0_256;
	m.read_over_mle = T4T_READ_MLE_SERVE;
	zassert_ok(read_bin(&m, 0, 0));
	zassert_equal(rx_len, 102U);
	zassert_equal(m.reads_le0, 2U);

	/* The CC file is read the same way; refused with cc_readable false. */
	zassert_ok(select_fid(&m, 0x0C, 0xE103));
	zassert_ok(read_bin(&m, 0, 15));
	zassert_equal(rx_len, 17U);
	m.cc_readable = false;
	zassert_ok(read_bin(&m, 0, 15));
	zassert_equal(sw(), T4T_TAG_SW_CC_READ);

	/* Read access byte not 00h: refused by default. */
	t4t_tag_load_b(&m);
	m.cc[13] = 0x80;
	select_ndef(&m);
	zassert_ok(read_bin(&m, 0, 2));
	zassert_equal(sw(), T4T_TAG_SW_READ_DENIED);
	m.read_access_enforced = false;
	zassert_ok(read_bin(&m, 0, 2));
	zassert_equal(sw(), 0x9000);
}

ZTEST(t4t_model, test_update_switches)
{
	uint8_t d[60];

	for (size_t k = 0U; k < sizeof(d); k++) {
		d[k] = (uint8_t)(k + 1U);
	}

	/* MLc 52, file 50 bytes (Table 29). */
	t4t_tag_load_b(&m);
	select_ndef(&m);

	/* Past the end: refused (default), nothing written; clipped. */
	zassert_ok(update_bin(&m, 45, d, 10));
	zassert_equal(sw(), T4T_TAG_SW_WRITE_PAST);
	zassert_equal(m.updates_done, 0U);
	zassert_equal(m.updates_past_end, 1U);
	m.write_past_end = T4T_WRITE_PAST_CLIP;
	zassert_ok(update_bin(&m, 45, d, 10));
	zassert_equal(sw(), 0x9000);
	zassert_mem_equal(&m.ndef[45], d, 5);
	zassert_equal(m.ndef[50], t4t_pattern(50));

	/* Above MLc: accepted (default) or refused. */
	m.ndef_size = 100U;
	zassert_ok(update_bin(&m, 0, d, 53));
	zassert_equal(sw(), 0x9000);
	zassert_equal(m.updates_over_mlc, 1U);
	m.write_over_mlc_refused = true;
	zassert_ok(update_bin(&m, 0, d, 53));
	zassert_equal(sw(), T4T_TAG_SW_WRITE_MLC);
	zassert_ok(update_bin(&m, 0, d, 52));
	zassert_equal(sw(), 0x9000);

	/* Write access not 00h: refused by default for every value. */
	for (unsigned int w = 1U; w <= 0xFFU; w++) {
		t4t_tag_load_b(&m);
		m.cc[14] = (uint8_t)w;
		select_ndef(&m);
		zassert_ok(update_bin(&m, 2, d, 3));
		zassert_equal(sw(), T4T_TAG_SW_WRITE_DENIED, "write access %02x", w);
		zassert_equal(m.ndef[2], 0xD0);
	}
	m.write_access_enforced = false;
	zassert_ok(update_bin(&m, 2, d, 3));
	zassert_equal(sw(), 0x9000);

	/* The CC file is read-only (RQ_T4T_NDA_001). */
	t4t_tag_load_b(&m);
	zassert_ok(select_app(&m));
	zassert_ok(select_fid(&m, 0x0C, 0xE103));
	zassert_ok(update_bin(&m, 0, d, 2));
	zassert_equal(sw(), T4T_TAG_SW_CC_WRITE);
	zassert_equal(m.cc[0], 0x00);

	/* t4t_tag_apply_update() follows the same rules. */
	t4t_tag_load_b(&m);
	zassert_equal(t4t_tag_apply_update(&m, 2, d, 3), 0x9000);
	zassert_mem_equal(&m.ndef[2], d, 3);
	zassert_equal(t4t_tag_apply_update(&m, 48, d, 3), T4T_TAG_SW_WRITE_PAST);
	zassert_equal(t4t_tag_apply_update(&m, 0x8000, d, 3), T4T_TAG_SW_BAD_CMD);
	zassert_equal(m.updates, 0U);
}

ZTEST(t4t_model, test_bad_commands_are_counted)
{
	t4t_tag_load_b(&m);
	select_ndef(&m);

	/* ReadBinary with Lc and data: RQ_T4T_NDA_043, _044. */
	zassert_ok(SEND(&m, 0x00, 0xB0, 0x00, 0x00, 0x01, 0x00, 0x02));
	zassert_equal(sw(), T4T_TAG_SW_BAD_CMD);
	/* Offset with bit 15 set: Table 17. */
	zassert_ok(read_bin(&m, 0x8000, 2));
	zassert_equal(sw(), T4T_TAG_SW_BAD_CMD);
	/*
	 * UpdateBinary with Lc 00h (t4t_tag.h assumption 9: the start of an
	 * extended Lc, section 4.2.1, which the model does not parse), and with
	 * an Le byte (RQ_T4T_NDA_060).
	 */
	zassert_ok(SEND(&m, 0x00, 0xD6, 0x00, 0x00, 0x00));
	zassert_ok(SEND(&m, 0x00, 0xD6, 0x00, 0x00, 0x01, 0xAA, 0x00));
	/* File select with Le: RQ_T4T_NDA_038. */
	zassert_ok(SEND(&m, 0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x03, 0x00));
	/* CLA not 00h: RQ_T4T_CSE_004. */
	zassert_ok(SEND(&m, 0x80, 0xB0, 0x00, 0x00, 0x02));
	/* Unknown INS. */
	zassert_ok(SEND(&m, 0x00, 0xCA, 0x00, 0x00, 0x00));
	zassert_equal(m.bad_cmds, 7U);
	zassert_equal(m.updates_done, 0U);
	zassert_equal(m.ndef[2], 0xD0);
	zassert_equal(m.sel, T4T_SEL_NDEF);
}

ZTEST(t4t_model, test_faults_hit_the_nth_exchange)
{
	uint8_t d[3] = {1, 2, 3};

	/* T4T_ON_READ, the 2nd ReadBinary: an exchange error. */
	t4t_tag_load_b(&m);
	m.fault = (struct t4t_fault){
		.at = 2, .on = T4T_ON_READ, .kind = T4T_FAULT_ERRNO, .ret = -ETIMEDOUT};
	select_ndef(&m);
	zassert_ok(read_bin(&m, 0, 2));
	zassert_equal(read_bin(&m, 0, 2), -ETIMEDOUT);
	zassert_ok(read_bin(&m, 0, 2));

	/* SW only. */
	t4t_tag_load_b(&m);
	m.fault = (struct t4t_fault){
		.at = 1, .on = T4T_ON_SELECT, .kind = T4T_FAULT_SW, .sw = 0x6A82};
	zassert_ok(select_app(&m));
	zassert_equal(rx_len, 2U);
	zassert_equal(sw(), 0x6A82);
	zassert_false(m.app_selected, "not performed");

	/* No SW, one byte, partial byte. */
	t4t_tag_load_b(&m);
	m.fault = (struct t4t_fault){.at = 1, .on = T4T_ON_ANY, .kind = T4T_FAULT_NO_SW};
	zassert_ok(select_app(&m));
	zassert_equal(rx_len, 0U);
	m.fault = (struct t4t_fault){.at = 2, .on = T4T_ON_ANY, .kind = T4T_FAULT_ONE_BYTE};
	zassert_ok(select_app(&m));
	zassert_equal(rx_len, 1U);
	zassert_equal(rx[0], 0x90);
	m.fault =
		(struct t4t_fault){.at = 3, .on = T4T_ON_ANY, .kind = T4T_FAULT_PARTIAL, .bits = 4};
	zassert_ok(select_app(&m));
	zassert_equal(rx_len, 2U);
	zassert_equal(rx_bits, 4U);

	/* Too long and too short ReadBinary answers. */
	t4t_tag_load_b(&m);
	select_ndef(&m);
	m.fault = (struct t4t_fault){.at = 1, .on = T4T_ON_READ, .kind = T4T_FAULT_TOO_LONG};
	zassert_ok(read_bin(&m, 0, 2));
	zassert_equal(rx_len, 5U);
	zassert_equal(sw(), 0x9000);
	m.fault = (struct t4t_fault){.at = 2, .on = T4T_ON_READ, .kind = T4T_FAULT_TOO_SHORT};
	zassert_ok(read_bin(&m, 0, 2));
	zassert_equal(rx_len, 3U);
	zassert_equal(sw(), 0x9000);
	/* Too long beyond rx_cap: -EMSGSIZE. */
	m.fault = (struct t4t_fault){.at = 3, .on = T4T_ON_READ, .kind = T4T_FAULT_TOO_LONG};
	zassert_equal(send_cap(&m, (const uint8_t[]){0x00, 0xB0, 0x00, 0x00, 0x02}, 5U, 4U),
		      -EMSGSIZE);

	/* A scripted answer. */
	m.fault = (struct t4t_fault){.at = 4,
				     .on = T4T_ON_READ,
				     .kind = T4T_FAULT_ANSWER,
				     .rx_len = 3,
				     .rx = {0x00, 0x90, 0x00}};
	zassert_ok(read_bin(&m, 0, 2));
	zassert_equal(rx_len, 3U);

	/* Performed or not, on an UpdateBinary. */
	t4t_tag_load_b(&m);
	select_ndef(&m);
	m.fault = (struct t4t_fault){
		.at = 1, .on = T4T_ON_UPDATE, .kind = T4T_FAULT_ERRNO, .ret = -ETIMEDOUT};
	zassert_equal(update_bin(&m, 2, d, 3), -ETIMEDOUT);
	zassert_equal(m.ndef[2], 0xD0, "not performed: unchanged");
	m.fault = (struct t4t_fault){.at = 2,
				     .on = T4T_ON_UPDATE,
				     .kind = T4T_FAULT_ERRNO,
				     .ret = -ETIMEDOUT,
				     .performed = true};
	zassert_equal(update_bin(&m, 2, d, 3), -ETIMEDOUT);
	zassert_mem_equal(&m.ndef[2], d, 3, "performed: written");
	zassert_equal(m.updates_done, 1U);
}

ZTEST(t4t_model, test_log_records_every_exchange)
{
	uint8_t tx[5] = {0x00, 0xB0, 0x00, 0x00, 0x02};
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = sizeof(tx),
		.rx = rx,
		.rx_cap = 4U,
		.flags = 0U,
		.timeout = K_MSEC(123),
	};

	t4t_tag_load_b(&m);
	select_ndef(&m);
	zassert_ok(t4t_tag_exchange(&m, &x));
	zassert_equal(m.exchanges, 3U);
	zassert_true(t4t_log_is_select_app(&m.log[0]));
	zassert_true(t4t_log_is_select_file(&m.log[1], 0xE104));
	zassert_true(t4t_log_is_read(&m.log[2], 0x0000, 2));
	zassert_equal(m.log[2].rx_cap, 4U);
	zassert_true(K_TIMEOUT_EQ(m.log[2].timeout, K_MSEC(123)));
	zassert_equal(m.log[2].kind, T4T_CMD_READ);
	zassert_equal(m.log[2].ret, 0);
	zassert_equal(m.log[2].rx_len, 4U);
	zassert_equal(m.log[2].sw, 0x9000);

	/* Bad pointers are refused. */
	zassert_equal(t4t_tag_exchange(NULL, &x), -EINVAL);
	zassert_equal(t4t_tag_exchange(&m, NULL), -EINVAL);
	x.rx = NULL;
	zassert_equal(t4t_tag_exchange(&m, &x), -EINVAL);

	/* t4t_tag_clear_log() keeps the files, forgets the selection. */
	t4t_tag_clear_log(&m);
	zassert_equal(m.exchanges, 0U);
	zassert_equal(m.sel, T4T_SEL_NONE);
	zassert_equal(t4t_tag_nlen(&m), 3U);
}

ZTEST(t4t_model, test_overlapping_buffers_are_refused)
{
	/* An UpdateBinary of NLEN, 00 D6 00 00 02 AB CD (Table 24), 7 bytes. */
	static const uint8_t cmd[] = {0x00, 0xD6, 0x00, 0x00, 0x02, 0xAB, 0xCD};
	static uint8_t mem[32];
	static const struct {
		size_t tx_off;
		size_t rx_off;
		size_t rx_cap;
		bool overlaps;
	} cases[] = {
		/* The command at 8 to 14. */
		{8U, 8U, 2U, true},   /* the same buffer */
		{8U, 14U, 2U, true},  /* over the command's last byte */
		{8U, 6U, 3U, true},   /* reaching its first byte from before */
		{8U, 0U, 32U, true},  /* around all of it */
		{8U, 15U, 2U, false}, /* right after it */
		{8U, 6U, 2U, false},  /* ending right before it */
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		uint8_t *tx = &mem[cases[k].tx_off];
		struct nfcs_xfer x = {
			.tx = tx,
			.tx_len = sizeof(cmd),
			.rx = &mem[cases[k].rx_off],
			.rx_cap = cases[k].rx_cap,
			.timeout = K_MSEC(5000),
		};

		t4t_tag_load_b(&m);
		select_ndef(&m);
		memset(mem, 0xEE, sizeof(mem));
		memcpy(tx, cmd, sizeof(cmd));
		m.fault = (struct t4t_fault){
			.at = 3, .on = T4T_ON_ANY, .kind = T4T_FAULT_ERRNO, .ret = -ETIMEDOUT};

		if (cases[k].overlaps) {
			/* Assumption 12: -EFAULT, counted, nothing carried out, no fault played. */
			zassert_equal(t4t_tag_exchange(&m, &x), -EFAULT, "case %zu", k);
			zassert_equal(m.buf_overlaps, 1U, "case %zu", k);
			zassert_equal(t4t_tag_nlen(&m), 3U, "case %zu: carried out", k);
			zassert_equal(m.updates, 0U, "case %zu", k);
			zassert_equal(m.log[2].kind, T4T_CMD_BAD, "case %zu", k);
			zassert_equal(m.log[2].ret, -EFAULT, "case %zu", k);
			zassert_mem_equal(tx, cmd, sizeof(cmd), "case %zu: command changed", k);
			continue;
		}

		/* Apart: the fault is played, then the next one is carried out. */
		zassert_equal(t4t_tag_exchange(&m, &x), -ETIMEDOUT, "case %zu", k);
		zassert_ok(t4t_tag_exchange(&m, &x), "case %zu", k);
		zassert_equal(m.buf_overlaps, 0U, "case %zu", k);
		zassert_equal(t4t_tag_nlen(&m), 0xABCDU, "case %zu", k);
		zassert_mem_equal(x.rx, ((uint8_t[]){0x90, 0x00}), 2U, "case %zu", k);
		zassert_mem_equal(tx, cmd, sizeof(cmd), "case %zu: command changed", k);
	}

	/* t4t_tag_clear_log() clears the count. */
	m.buf_overlaps = 4U;
	t4t_tag_clear_log(&m);
	zassert_equal(m.buf_overlaps, 0U);
}

ZTEST(t4t_model, test_cc_spec_and_extra_tlvs)
{
	struct t4t_cc_spec s = {
		.cclen = 0x0017,
		.version = 0x2F,
		.mle = 0xFFFF,
		.mlc = 0x0001,
		.t = 0x04,
		.l = 0x06,
		.fid = 0x0001,
		.max_size = 0xFFFE,
		.read_access = 0x00,
		.write_access = 0xFF,
	};
	/* A Proprietary File Control TLV, T 05h L 06h (T4TOP section 5.1.2.2). */
	static const uint8_t ptlv[] = {0x05, 0x06, 0xE1, 0x05, 0x00, 0x10, 0x00, 0x00};

	t4t_tag_load(&m, &s, 0U);
	zassert_mem_equal(m.cc,
			  ((uint8_t[]){0x00, 0x17, 0x2F, 0xFF, 0xFF, 0x00, 0x01, 0x04, 0x06, 0x00,
				       0x01, 0xFF, 0xFE, 0x00, 0xFF}),
			  15);
	zassert_equal(m.ndef_size, T4T_TAG_FILE_MAX, "a file larger than the model is cut");
	zassert_equal(m.ndef_fid, 0x0001);
	zassert_equal(t4t_tag_nlen(&m), 0U);
	t4t_tag_cc_append(&m, ptlv, sizeof(ptlv));
	zassert_equal(m.cc_size, 23U);
	zassert_mem_equal(&m.cc[15], ptlv, sizeof(ptlv));
}

ZTEST_SUITE(t4t_model, NULL, NULL, NULL, NULL, NULL);
