/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 2, 4.2, 4.2.1,
 *          4.2.2, 5.1, 5.1.1, 5.1.2, 5.1.2.1, 5.5.2, 5.5.4, 5.5.5, Tables 2 to 6, 8, 10 to 17,
 *          20 to 25, 28, 29, Appendices C, E; subsys/nfc_stack/tag/t4t.h
 */

/*
 * The pure helpers: the command builders, nfcs_t4t_cc_parse(),
 * nfcs_t4t_resp_check() and nfcs_t4t_pieces(), and the header's constants.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "common.h"

/* --- Constants ---------------------------------------------------------- */

ZTEST(t4t_pure, test_constants_are_the_document_values)
{
	static const uint8_t name[] = NFCS_T4T_APP_NAME;

	/* RQ_T4T_CSE_004; Tables 10, 13, 16, 21, 24; Tables 11, 14, 22. */
	zassert_equal(NFCS_T4T_CLA, 0x00);
	zassert_equal(NFCS_T4T_INS_SELECT, 0xA4);
	zassert_equal(NFCS_T4T_INS_READ, 0xB0);
	zassert_equal(NFCS_T4T_INS_UPDATE, 0xD6);
	zassert_equal(NFCS_T4T_P1_BY_NAME, 0x04);
	zassert_equal(NFCS_T4T_P2_APP, 0x00);
	zassert_equal(NFCS_T4T_P1_BY_FID, 0x00);
	zassert_equal(NFCS_T4T_P2_FILE, 0x0C);
	/* Table 10: Lc 07h, D2760000850101h, Le 00h; 13 bytes. */
	zassert_equal(NFCS_T4T_APP_NAME_LEN, 7);
	zassert_mem_equal(name, ((uint8_t[]){0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01}), 7);
	zassert_equal(sizeof(name), 7);
	zassert_equal(NFCS_T4T_LE_APP, 0x00);
	zassert_equal(NFCS_T4T_LC_FID, 0x02);
	zassert_equal(NFCS_T4T_SELECT_APP_LEN, 13);
	zassert_equal(NFCS_T4T_SELECT_FILE_LEN, 7);
	zassert_equal(NFCS_T4T_READ_CMD_LEN, 5);
	zassert_equal(NFCS_T4T_UPDATE_HDR_LEN, 5);
	/* Section 4.2.2 and Tables 12, 15, 20, 23, 28. */
	zassert_equal(NFCS_T4T_SW_LEN, 2);
	zassert_equal(NFCS_T4T_SW_OK, 0x9000);
	/* RQ_T4T_NDA_001; 15 bytes: section 5.5.4 items 1 and 2, NOTE under Table 17; Table 4. */
	zassert_equal(NFCS_T4T_CC_FID, 0xE103);
	zassert_equal(NFCS_T4T_CC_READ_LEN, 15);
	zassert_equal(NFCS_T4T_CC_CCLEN, 0);
	zassert_equal(NFCS_T4T_CC_VERSION, 2);
	zassert_equal(NFCS_T4T_CC_MLE, 3);
	zassert_equal(NFCS_T4T_CC_MLC, 5);
	zassert_equal(NFCS_T4T_CC_TLV, 7);
	zassert_equal(NFCS_T4T_CC_TLV_LEN, 8);
	zassert_equal(NFCS_T4T_CC_FID_OFF, 9);
	zassert_equal(NFCS_T4T_CC_SIZE_OFF, 11);
	zassert_equal(NFCS_T4T_CC_READ_OFF, 13);
	zassert_equal(NFCS_T4T_CC_WRITE_OFF, 14);
	/* Table 4 (CCLEN, MLe, MLc), section 5.1.1. */
	zassert_equal(NFCS_T4T_CCLEN_MIN, 0x000F);
	zassert_equal(NFCS_T4T_CCLEN_MAX, 0xFFFE);
	zassert_equal(NFCS_T4T_MAJOR, 2);
	zassert_equal(NFCS_T4T_MLE_MIN, 0x000F);
	zassert_equal(NFCS_T4T_MLC_MIN, 0x0001);
	/* Table 6, section 5.1.2.1. */
	zassert_equal(NFCS_T4T_TLV_NDEF_CTRL, 0x04);
	zassert_equal(NFCS_T4T_TLV_NDEF_CTRL_LEN, 0x06);
	zassert_equal(NFCS_T4T_FILE_SIZE_MIN, 0x0005);
	zassert_equal(NFCS_T4T_FILE_SIZE_MAX, 0xFFFE);
	zassert_equal(NFCS_T4T_ACCESS_FREE, 0x00);
	/* Table 8; Tables 17, 25. 255 and 260 follow the short Le and Lc t4t.h chose (4.2.1). */
	zassert_equal(NFCS_T4T_NLEN_LEN, 2);
	zassert_equal(NFCS_T4T_MSG_OFFSET, 2);
	zassert_equal(NFCS_T4T_OFFSET_MAX, 0x7FFF);
	zassert_equal(NFCS_T4T_PIECE_MAX, 255);
	zassert_equal(NFCS_T4T_BUF_LEN, 260);
	/* CHOSEN by t4t.h. */
	zassert_equal(NFCS_T4T_MLC_WRITE_MIN, 2);
	zassert_equal(NFCS_T4T_SELECT_RX_CAP, TEST_SELECT_RX_CAP);
	zassert_equal(NFCS_T4T_XFER_TIMEOUT_MS, TEST_XFER_TIMEOUT_MS);
	zassert_equal(NFCS_T4T_DETECT_XFERS, DOC_DETECT_XFERS);
	/* t4t.h "Memory": struct nfcs_t4t_tag is 16 bytes. */
	zassert_equal(sizeof(struct nfcs_t4t_tag), 16U);
}

/* --- Builders ----------------------------------------------------------- */

ZTEST(t4t_pure, test_build_select_app_is_table_10)
{
	uint8_t cmd[NFCS_T4T_SELECT_APP_LEN + 4];

	/* T4TOP Table 10 and Appendix E.1: 00 A4 04 00 07 D2 76 00 00 85 01 01 00. */
	memset(cmd, 0xEE, sizeof(cmd));
	zassert_equal(nfcs_t4t_build_select_app(cmd), 13);
	zassert_mem_equal(cmd,
			  ((uint8_t[]){0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85,
				       0x01, 0x01, 0x00}),
			  13);
	/* Nothing past the 13 bytes. */
	zassert_mem_equal(&cmd[13], ((uint8_t[]){0xEE, 0xEE, 0xEE, 0xEE}), 4);
	zassert_equal(nfcs_t4t_build_select_app(NULL), -EINVAL);
}

ZTEST(t4t_pure, test_build_select_file_tables_13_and_21)
{
	uint8_t cmd[NFCS_T4T_SELECT_FILE_LEN + 2];

	/* Appendix E.1: 00 A4 00 0C 02 E1 03 and 00 A4 00 0C 02 E1 04. */
	zassert_equal(nfcs_t4t_build_select_file(cmd, 0xE103), 7);
	zassert_mem_equal(cmd, ((uint8_t[]){0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x03}), 7);
	zassert_equal(nfcs_t4t_build_select_file(cmd, 0xE104), 7);
	zassert_mem_equal(cmd, ((uint8_t[]){0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x04}), 7);

	/* Every identifier, most significant byte first (section 2); fid not judged (t4t.h). */
	for (uint32_t fid = 0U; fid <= 0xFFFFU; fid++) {
		memset(cmd, 0xEE, sizeof(cmd));
		zassert_equal(nfcs_t4t_build_select_file(cmd, (uint16_t)fid), 7, "fid %04x", fid);
		zassert_mem_equal(cmd,
				  ((uint8_t[]){0x00, 0xA4, 0x00, 0x0C, 0x02, (uint8_t)(fid >> 8),
					       (uint8_t)fid, 0xEE, 0xEE}),
				  9, "fid %04x", fid);
	}

	zassert_equal(nfcs_t4t_build_select_file(NULL, 0xE103), -EINVAL);
}

ZTEST(t4t_pure, test_build_read_table_16)
{
	uint8_t cmd[NFCS_T4T_READ_CMD_LEN + 2];

	/* Appendix E.1: 00 B0 00 00 0F; 00 B0 00 00 02. */
	zassert_equal(nfcs_t4t_build_read(cmd, 0x0000, 0x0F), 5);
	zassert_mem_equal(cmd, ((uint8_t[]){0x00, 0xB0, 0x00, 0x00, 0x0F}), 5);
	zassert_equal(nfcs_t4t_build_read(cmd, 0x0000, 0x02), 5);
	zassert_mem_equal(cmd, ((uint8_t[]){0x00, 0xB0, 0x00, 0x00, 0x02}), 5);

	/* Table 17: every offset 0000h to 7FFFh, at both ends of a short Le, 01h to FFh. */
	for (uint32_t off = 0U; off <= DOC_OFFSET_MAX; off++) {
		for (uint32_t le = 1U; le <= 0xFFU; le += 0xFEU) {
			memset(cmd, 0xEE, sizeof(cmd));
			zassert_equal(nfcs_t4t_build_read(cmd, (uint16_t)off, (uint8_t)le), 5);
			zassert_mem_equal(cmd,
					  ((uint8_t[]){0x00, 0xB0, (uint8_t)(off >> 8),
						       (uint8_t)off, (uint8_t)le, 0xEE, 0xEE}),
					  7, "offset %04x le %02x", off, le);
		}
	}
	for (uint32_t le = 1U; le <= 0xFFU; le++) {
		zassert_equal(nfcs_t4t_build_read(cmd, 0x7FFF, (uint8_t)le), 5);
		zassert_mem_equal(cmd, ((uint8_t[]){0x00, 0xB0, 0x7F, 0xFF, (uint8_t)le}), 5);
	}

	/* Offset 8000h to FFFFh (Table 17), and le 0. t4t.h: -EINVAL, nothing written. */
	for (uint32_t off = 0x8000U; off <= 0xFFFFU; off++) {
		memset(cmd, 0xEE, sizeof(cmd));
		zassert_equal(nfcs_t4t_build_read(cmd, (uint16_t)off, 1U), -EINVAL, "off %04x",
			      off);
		zassert_mem_equal(cmd, ((uint8_t[]){0xEE, 0xEE, 0xEE, 0xEE, 0xEE}), 5);
	}
	memset(cmd, 0xEE, sizeof(cmd));
	zassert_equal(nfcs_t4t_build_read(cmd, 0x0000, 0U), -EINVAL);
	zassert_mem_equal(cmd, ((uint8_t[]){0xEE, 0xEE, 0xEE, 0xEE, 0xEE}), 5);
	zassert_equal(nfcs_t4t_build_read(NULL, 0x0000, 2U), -EINVAL);
}

ZTEST(t4t_pure, test_build_update_table_24)
{
	static uint8_t cmd[NFCS_T4T_UPDATE_HDR_LEN + 255 + 8];
	static uint8_t data[255];
	static const uint8_t untouched[8] = {0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE};

	for (size_t k = 0U; k < sizeof(data); k++) {
		data[k] = msg_pattern(k);
	}

	/* Appendix E.3: offset 0, data 00 03 D0 00 00 gives 00 D6 00 00 05 00 03 D0 00 00. */
	zassert_equal(nfcs_t4t_build_update(cmd, 10U, 0x0000,
					    (const uint8_t[]){0x00, 0x03, 0xD0, 0x00, 0x00}, 5U),
		      10);
	zassert_mem_equal(
		cmd, ((uint8_t[]){0x00, 0xD6, 0x00, 0x00, 0x05, 0x00, 0x03, 0xD0, 0x00, 0x00}), 10);

	/* Table 25: every short Lc 01h to FFh with cap exactly 5 + Lc, and one byte short. */
	for (uint32_t lc = 1U; lc <= 0xFFU; lc++) {
		memset(cmd, 0xEE, sizeof(cmd));
		zassert_equal(nfcs_t4t_build_update(cmd, 5U + lc, 0x1234, data, (uint8_t)lc),
			      (int)(5U + lc), "lc %u", lc);
		zassert_mem_equal(cmd, ((uint8_t[]){0x00, 0xD6, 0x12, 0x34, (uint8_t)lc}), 5);
		zassert_mem_equal(&cmd[5], data, lc, "lc %u", lc);
		zassert_mem_equal(&cmd[5 + lc], untouched, 8, "lc %u: past the command", lc);

		memset(cmd, 0xEE, sizeof(cmd));
		zassert_equal(nfcs_t4t_build_update(cmd, 5U + lc - 1U, 0x1234, data, (uint8_t)lc),
			      -ENOBUFS, "lc %u", lc);
		zassert_mem_equal(cmd, untouched, 8, "lc %u: written on -ENOBUFS", lc);
	}
	/* cap 0, and a cap far larger than the command. */
	zassert_equal(nfcs_t4t_build_update(cmd, 0U, 0x0000, data, 1U), -ENOBUFS);
	zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), 0x0000, data, 1U), 6);

	/* Offsets: 0000h and 7FFFh valid; 8000h to FFFFh -EINVAL, nothing written (Table 25). */
	zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), 0x7FFF, data, 2U), 7);
	zassert_mem_equal(cmd, ((uint8_t[]){0x00, 0xD6, 0x7F, 0xFF, 0x02}), 5);
	for (uint32_t off = 0x8000U; off <= 0xFFFFU; off++) {
		memset(cmd, 0xEE, sizeof(cmd));
		zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), (uint16_t)off, data, 2U),
			      -EINVAL, "off %04x", off);
		zassert_mem_equal(cmd, untouched, 8);
	}

	/* lc 0 (RQ_T4T_CSE_007: a short Lc is 01h to FFh) and NULL pointers: -EINVAL, unwritten. */
	memset(cmd, 0xEE, sizeof(cmd));
	zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), 0x0000, data, 0U), -EINVAL);
	zassert_mem_equal(cmd, untouched, 8);
	zassert_equal(nfcs_t4t_build_update(cmd, sizeof(cmd), 0x0000, NULL, 2U), -EINVAL);
	zassert_mem_equal(cmd, untouched, 8);
	zassert_equal(nfcs_t4t_build_update(NULL, sizeof(cmd), 0x0000, data, 2U), -EINVAL);
}

ZTEST(t4t_pure, test_build_update_with_data_next_to_the_command)
{
	static uint8_t mem[600];
	uint8_t *cmd = &mem[300];

	/* t4t.h: data may lie anywhere but inside cmd: right before it, and right after it. */
	for (size_t k = 0U; k < sizeof(mem); k++) {
		mem[k] = msg_pattern(k);
	}
	zassert_equal(nfcs_t4t_build_update(cmd, 260U, 0x0002, &mem[300 - 255], 255U), 260);
	for (size_t k = 0U; k < 255U; k++) {
		zassert_equal(cmd[5 + k], msg_pattern(300 - 255 + k));
	}

	for (size_t k = 0U; k < sizeof(mem); k++) {
		mem[k] = msg_pattern(k);
	}
	zassert_equal(nfcs_t4t_build_update(cmd, 10U, 0x0002, &mem[310], 5U), 10);
	for (size_t k = 0U; k < 5U; k++) {
		zassert_equal(cmd[5 + k], msg_pattern(310 + k));
	}
}

/* --- CC parse ----------------------------------------------------------- */

static uint8_t cc_b[15];

static void cc_reset(void)
{
	t4t_cc_bytes(&t4t_spec_b, cc_b);
}

static int parse(struct nfcs_t4t_cc *out)
{
	memset(out, 0xA5, sizeof(*out));

	return nfcs_t4t_cc_parse(cc_b, out);
}

/* t4t.h: @p out holds the fields of the bytes, whatever the result. */
static void check_fields(const struct nfcs_t4t_cc *o)
{
	zassert_equal(o->cclen, sys_get_be16(&cc_b[0]));
	zassert_equal(o->version, cc_b[2]);
	zassert_equal(o->mle, sys_get_be16(&cc_b[3]));
	zassert_equal(o->mlc, sys_get_be16(&cc_b[5]));
	zassert_equal(o->fid, sys_get_be16(&cc_b[9]));
	zassert_equal(o->max_size, sys_get_be16(&cc_b[11]));
	zassert_equal(o->read_access, cc_b[13]);
	zassert_equal(o->write_access, cc_b[14]);
}

ZTEST(t4t_pure, test_cc_parse_appendix_c)
{
	struct nfcs_t4t_cc o;

	/* Table 29, Appendix E.1: 00 0F 20 00 3B 00 34 04 06 E1 04 00 32 00 00. */
	static const uint8_t c1[15] = {0x00, 0x0F, 0x20, 0x00, 0x3B, 0x00, 0x34, 0x04,
				       0x06, 0xE1, 0x04, 0x00, 0x32, 0x00, 0x00};

	memcpy(cc_b, c1, sizeof(c1));
	zassert_ok(parse(&o));
	zassert_equal(o.cclen, 15);
	zassert_equal(o.version, 0x20);
	zassert_equal(o.mle, 59);
	zassert_equal(o.mlc, 52);
	zassert_equal(o.fid, 0xE104);
	zassert_equal(o.max_size, 50);
	zassert_equal(o.read_access, 0x00);
	zassert_equal(o.write_access, 0x00);
}

ZTEST(t4t_pure, test_cc_parse_cclen_every_value)
{
	struct nfcs_t4t_cc o;

	/* Table 4, CCLEN: 000Fh to FFFEh valid; 0000h to 000Eh and FFFFh RFU. */
	for (uint32_t v = 0U; v <= 0xFFFFU; v++) {
		cc_reset();
		sys_put_be16((uint16_t)v, &cc_b[0]);
		zassert_equal(parse(&o), ((v >= 0x000FU) && (v <= 0xFFFEU)) ? 0 : -EPROTO,
			      "CCLEN %04x", v);
		check_fields(&o);
	}
}

ZTEST(t4t_pure, test_cc_parse_version_every_value)
{
	struct nfcs_t4t_cc o;

	/*
	 * Section 5.1.1, Tables 4 and 5: major in bits 7..4; major 2 is
	 * accessed whatever the minor (cases 1, 2); any other major is rejected
	 * (case 3, mapping 3.x included, t4t.h "Scope"; case 4 without 1.0
	 * support): -ENOTSUP. All 16 x 16 values.
	 */
	for (uint32_t v = 0U; v <= 0xFFU; v++) {
		cc_reset();
		cc_b[2] = (uint8_t)v;
		zassert_equal(parse(&o), ((v >> 4) == 2U) ? 0 : -ENOTSUP, "version %02x", v);
		check_fields(&o);
	}
}

ZTEST(t4t_pure, test_cc_parse_mle_and_mlc_every_value)
{
	struct nfcs_t4t_cc o;

	for (uint32_t v = 0U; v <= 0xFFFFU; v++) {
		/* Table 4: MLe 000Fh to FFFFh; 0000h to 000Eh RFU. */
		cc_reset();
		sys_put_be16((uint16_t)v, &cc_b[3]);
		zassert_equal(parse(&o), (v >= 0x000FU) ? 0 : -EPROTO, "MLe %04x", v);
		check_fields(&o);

		/* Table 4: MLc 0001h to FFFFh; 0000h RFU. */
		cc_reset();
		sys_put_be16((uint16_t)v, &cc_b[5]);
		zassert_equal(parse(&o), (v >= 0x0001U) ? 0 : -EPROTO, "MLc %04x", v);
		check_fields(&o);
	}
}

ZTEST(t4t_pure, test_cc_parse_tlv_tag_and_length_every_value)
{
	struct nfcs_t4t_cc o;

	/* RQ_T4T_NDA_006, section 5.1.2.1: T 04h and L 06h at 0007h; FFh (3-byte L) refused too. */
	for (uint32_t v = 0U; v <= 0xFFU; v++) {
		cc_reset();
		cc_b[7] = (uint8_t)v;
		zassert_equal(parse(&o), (v == 0x04U) ? 0 : -EPROTO, "T %02x", v);
		check_fields(&o);

		cc_reset();
		cc_b[8] = (uint8_t)v;
		zassert_equal(parse(&o), (v == 0x06U) ? 0 : -EPROTO, "L %02x", v);
		check_fields(&o);
	}
}

static bool fid_reserved(uint32_t v)
{
	/* Section 5.1.2.1: 0000h, E102h, E103h, 3F00h, 3FFFh reserved; FFFFh RFU. */
	return (v == 0x0000U) || (v == 0xE102U) || (v == 0xE103U) || (v == 0x3F00U) ||
	       (v == 0x3FFFU) || (v == 0xFFFFU);
}

ZTEST(t4t_pure, test_cc_parse_file_identifier_every_value)
{
	struct nfcs_t4t_cc o;

	/*
	 * Section 5.1.2.1 lists the reserved and RFU values; every other value is
	 * accepted. (Its ranges "0001h to E101h, E104h to 3EFFh, 3F01h to 3FFEh
	 * and 4000h to FFFEh" cannot be read literally: E104h to 3EFFh is
	 * empty, and 0001h to E101h holds 3F00h and 3FFFh. The test follows
	 * the reserved list, as t4t.h nfcs_t4t_cc_parse() step 6 does.)
	 */
	for (uint32_t v = 0U; v <= 0xFFFFU; v++) {
		cc_reset();
		sys_put_be16((uint16_t)v, &cc_b[9]);
		zassert_equal(parse(&o), fid_reserved(v) ? -EPROTO : 0, "fid %04x", v);
		check_fields(&o);
	}
}

ZTEST(t4t_pure, test_cc_parse_maximum_file_size_every_value)
{
	struct nfcs_t4t_cc o;

	/* Section 5.1.2.1: 0005h to FFFEh; 0000h to 0004h and FFFFh RFU. */
	for (uint32_t v = 0U; v <= 0xFFFFU; v++) {
		cc_reset();
		sys_put_be16((uint16_t)v, &cc_b[11]);
		zassert_equal(parse(&o), ((v >= 0x0005U) && (v <= 0xFFFEU)) ? 0 : -EPROTO,
			      "size %04x", v);
		check_fields(&o);
	}
}

ZTEST(t4t_pure, test_cc_parse_access_bytes_every_value)
{
	struct nfcs_t4t_cc o;

	/* Section 5.1.2.1: every value is defined; t4t.h: not judged by the parser. */
	for (uint32_t r = 0U; r <= 0xFFU; r++) {
		for (uint32_t w = 0U; w <= 0xFFU; w++) {
			cc_reset();
			cc_b[13] = (uint8_t)r;
			cc_b[14] = (uint8_t)w;
			zassert_ok(parse(&o), "read %02x write %02x", r, w);
			check_fields(&o);
		}
	}
}

ZTEST(t4t_pure, test_cc_parse_order_of_checks)
{
	struct nfcs_t4t_cc o;

	/* t4t.h nfcs_t4t_cc_parse() steps 1 to 7: CCLEN, the version, then the rest. */
	cc_reset();
	sys_put_be16(0x000E, &cc_b[0]);
	cc_b[2] = 0x10;
	zassert_equal(parse(&o), -EPROTO, "CCLEN before the version");
	check_fields(&o);

	static const struct {
		size_t off;
		uint8_t hi;
		uint8_t lo;
	} later[] = {
		{3, 0x00, 0x0E},  /* MLe */
		{5, 0x00, 0x00},  /* MLc */
		{7, 0x05, 0x06},  /* T */
		{7, 0x04, 0xFF},  /* L */
		{9, 0xE1, 0x03},  /* fid */
		{11, 0x00, 0x04}, /* size */
	};

	for (size_t k = 0U; k < ARRAY_SIZE(later); k++) {
		for (uint32_t major = 0U; major <= 0xFU; major++) {
			cc_reset();
			cc_b[later[k].off] = later[k].hi;
			cc_b[later[k].off + 1U] = later[k].lo;
			cc_b[2] = (uint8_t)((major << 4) | 0x3U);
			zassert_equal(parse(&o), (major == 2U) ? -EPROTO : -ENOTSUP,
				      "field %zu, major %u", k, major);
			check_fields(&o);
		}
	}

	/* Every field wrong at once: CCLEN decides. */
	memset(cc_b, 0xFF, sizeof(cc_b));
	zassert_equal(parse(&o), -EPROTO);
	check_fields(&o);
	memset(cc_b, 0x00, sizeof(cc_b));
	zassert_equal(parse(&o), -EPROTO);
	check_fields(&o);
}

ZTEST(t4t_pure, test_cc_parse_null_pointers)
{
	struct nfcs_t4t_cc o;

	cc_reset();
	zassert_equal(nfcs_t4t_cc_parse(NULL, &o), -EINVAL);
	zassert_equal(nfcs_t4t_cc_parse(cc_b, NULL), -EINVAL);
}

/* --- Response check ----------------------------------------------------- */

static const enum nfcs_t4t_cmd all_cmds[] = {NFCS_T4T_CMD_SELECT_APP, NFCS_T4T_CMD_SELECT_FILE,
					     NFCS_T4T_CMD_READ, NFCS_T4T_CMD_UPDATE};

/* The code of a non-9000h SW per command kind. t4t.h "Exchanges". */
static int refusal_code(enum nfcs_t4t_cmd c)
{
	switch (c) {
	case NFCS_T4T_CMD_SELECT_APP:
		return -ENOENT;
	case NFCS_T4T_CMD_UPDATE:
		return -EACCES;
	default:
		return -EPROTO;
	}
}

static uint8_t rx[300];

static struct nfcs_xfer answer(size_t len, uint8_t bits)
{
	struct nfcs_xfer x = {
		.tx = (const uint8_t[]){0x00},
		.tx_len = 1U,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.rx_len = len,
		.rx_last_bits = bits,
		.timeout = K_MSEC(TEST_XFER_TIMEOUT_MS),
	};

	return x;
}

ZTEST(t4t_pure, test_resp_check_exchange_errors)
{
	static const int errs[] = {-ETIMEDOUT, -EBADMSG, -EIO,    -ENOTCONN, -ECANCELED,
				   -EBUSY,     -EPROTO,  -EINVAL, -ENOTSUP,  -EMSGSIZE};

	for (size_t c = 0U; c < ARRAY_SIZE(all_cmds); c++) {
		for (size_t k = 0U; k < ARRAY_SIZE(errs); k++) {
			int want = errs[k];

			/* t4t.h resp_check step 2: -EMSGSIZE is -EPROTO but for an UpdateBinary. */
			if ((errs[k] == -EMSGSIZE) && (all_cmds[c] != NFCS_T4T_CMD_UPDATE)) {
				want = -EPROTO;
			}
			/* xfer is not read: NULL is fine. */
			zassert_equal(nfcs_t4t_resp_check(all_cmds[c], errs[k], NULL, 2U), want,
				      "cmd %d err %d", all_cmds[c], errs[k]);

			struct nfcs_xfer x = answer(4U, 0U);

			sys_put_be16(0x9000, &rx[2]);
			zassert_equal(nfcs_t4t_resp_check(all_cmds[c], errs[k], &x, 2U), want);
		}
	}
}

ZTEST(t4t_pure, test_resp_check_short_and_partial_answers)
{
	for (size_t c = 0U; c < ARRAY_SIZE(all_cmds); c++) {
		struct nfcs_xfer x;

		/* Section 4.2.2, t4t.h resp_check step 4: rx_len 0 or 1 is -EPROTO, every command.
		 */
		memset(rx, 0x90, sizeof(rx));
		x = answer(0U, 0U);
		zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 0U), -EPROTO);
		x = answer(1U, 0U);
		rx[0] = 0x90;
		zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 0U), -EPROTO);
		x = answer(1U, 0U);
		rx[0] = 0x6A;
		zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 0U), -EPROTO,
			      "step 4 before step 5");

		/* A partial last byte, with 9000h and with another SW: -EPROTO. */
		for (uint8_t bits = 1U; bits <= 7U; bits++) {
			x = answer(2U, bits);
			sys_put_be16(0x9000, rx);
			zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 0U), -EPROTO,
				      "cmd %d bits %u", all_cmds[c], bits);
			sys_put_be16(0x6A82, rx);
			zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 0U), -EPROTO);
			/* With le data bytes for a ReadBinary. */
			x = answer(4U, bits);
			sys_put_be16(0x9000, &rx[2]);
			zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 2U), -EPROTO);
		}
	}
}

ZTEST(t4t_pure, test_resp_check_every_status_word)
{
	/* Tables 12, 15, 20, 23, 28: only 9000h is success. SW1 x 256 + SW2. */
	for (size_t c = 0U; c < ARRAY_SIZE(all_cmds); c++) {
		uint8_t le = (all_cmds[c] == NFCS_T4T_CMD_READ) ? 1U : 0U;
		size_t len = (all_cmds[c] == NFCS_T4T_CMD_READ) ? 3U : 2U;

		for (uint32_t sw = 0U; sw <= 0xFFFFU; sw++) {
			struct nfcs_xfer x = answer(len, 0U);

			rx[0] = 0x55;
			sys_put_be16((uint16_t)sw, &rx[len - 2U]);
			zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, le),
				      (sw == 0x9000U) ? 0 : refusal_code(all_cmds[c]),
				      "cmd %d SW %04x", all_cmds[c], sw);
		}
	}
}

ZTEST(t4t_pure, test_resp_check_the_sw_is_the_last_two_bytes)
{
	for (size_t c = 0U; c < ARRAY_SIZE(all_cmds); c++) {
		struct nfcs_xfer x;
		uint8_t le = 3U;

		/* 90 00 first, another SW last: a refusal. */
		x = answer(5U, 0U);
		memcpy(rx, ((uint8_t[]){0x90, 0x00, 0x00, 0x6A, 0x82}), 5);
		zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, le),
			      refusal_code(all_cmds[c]));
		/* 90 00 last. */
		memcpy(rx, ((uint8_t[]){0x6A, 0x82, 0x00, 0x90, 0x00}), 5);
		zassert_ok(nfcs_t4t_resp_check(all_cmds[c], 0, &x, le));
		/* Byte order: 00 90 is not 9000h. */
		x = answer(2U, 0U);
		memcpy(rx, ((uint8_t[]){0x00, 0x90}), 2);
		zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 0U),
			      refusal_code(all_cmds[c]));
	}
}

ZTEST(t4t_pure, test_resp_check_read_length)
{
	/* t4t.h resp_check step 6: a ReadBinary answer holds exactly Le data bytes and the SW. */
	for (uint32_t le = 1U; le <= 0xFFU; le++) {
		for (size_t len = 2U; len <= le + 4U; len++) {
			struct nfcs_xfer x = answer(len, 0U);

			sys_put_be16(0x9000, &rx[len - 2U]);
			zassert_equal(nfcs_t4t_resp_check(NFCS_T4T_CMD_READ, 0, &x, (uint8_t)le),
				      (len == le + 2U) ? 0 : -EPROTO, "le %u len %zu", le, len);
		}
	}
}

ZTEST(t4t_pure, test_resp_check_other_commands_ignore_the_data_and_le)
{
	/*
	 * t4t.h: bytes before the SW of a select are ignored (file control
	 * information, RQ_T4T_NDA_017, _037, section 5.5.5); step 6 is only for
	 * a ReadBinary, so an UpdateBinary answer of any length ending 9000h
	 * passes too (step 7, "Otherwise 0"); le is ignored.
	 */
	static const enum nfcs_t4t_cmd others[] = {NFCS_T4T_CMD_SELECT_APP,
						   NFCS_T4T_CMD_SELECT_FILE, NFCS_T4T_CMD_UPDATE};

	for (size_t c = 0U; c < ARRAY_SIZE(others); c++) {
		for (size_t len = 2U; len <= 258U; len++) {
			for (uint32_t le = 0U; le <= 0xFFU; le += 0x55U) {
				struct nfcs_xfer x = answer(len, 0U);

				memset(rx, 0x6A, len);
				sys_put_be16(0x9000, &rx[len - 2U]);
				zassert_ok(nfcs_t4t_resp_check(others[c], 0, &x, (uint8_t)le),
					   "cmd %d len %zu le %u", others[c], len, le);
			}
		}
	}
}

ZTEST(t4t_pure, test_resp_check_bad_arguments)
{
	struct nfcs_xfer x = answer(2U, 0U);
	const int minus_one = -1;
	const enum nfcs_t4t_cmd bad_cmd = (enum nfcs_t4t_cmd)minus_one;

	sys_put_be16(0x9000, rx);
	/* t4t.h: ret 0 and xfer or its rx NULL; cmd not an enum value. */
	for (size_t c = 0U; c < ARRAY_SIZE(all_cmds); c++) {
		zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, NULL, 2U), -EINVAL);
		x.rx = NULL;
		zassert_equal(nfcs_t4t_resp_check(all_cmds[c], 0, &x, 2U), -EINVAL);
		x.rx = rx;
	}
	zassert_equal(nfcs_t4t_resp_check((enum nfcs_t4t_cmd)4, 0, &x, 2U), -EINVAL);
	zassert_equal(nfcs_t4t_resp_check(bad_cmd, 0, &x, 2U), -EINVAL);
	zassert_equal(nfcs_t4t_resp_check((enum nfcs_t4t_cmd)100, 0, &x, 0U), -EINVAL);
}

ZTEST(t4t_pure, test_resp_check_judges_the_command_before_the_exchange_error)
{
	/*
	 * t4t.h nfcs_t4t_resp_check() step 1, before step 2 (the exchange's
	 * error): a cmd that is not an enum nfcs_t4t_cmd value is -EINVAL
	 * "whatever @p ret", -EMSGSIZE included, and with xfer NULL.
	 */
	static const int rets[] = {0,          -ETIMEDOUT, -EBADMSG, -EIO,      -ENOTCONN,
				   -ECANCELED, -EBUSY,     -EPROTO,  -EMSGSIZE, -ENOTSUP};
	const int minus_one = -1;
	const enum nfcs_t4t_cmd bad[] = {(enum nfcs_t4t_cmd)4, (enum nfcs_t4t_cmd)100,
					 (enum nfcs_t4t_cmd)minus_one};
	struct nfcs_xfer x = answer(2U, 0U);

	sys_put_be16(0x9000, rx);
	for (size_t c = 0U; c < ARRAY_SIZE(bad); c++) {
		for (size_t k = 0U; k < ARRAY_SIZE(rets); k++) {
			zassert_equal(nfcs_t4t_resp_check(bad[c], rets[k], &x, 0U), -EINVAL,
				      "cmd %d ret %d", (int)bad[c], rets[k]);
			zassert_equal(nfcs_t4t_resp_check(bad[c], rets[k], NULL, 0U), -EINVAL,
				      "cmd %d ret %d, xfer NULL", (int)bad[c], rets[k]);
		}
	}
}

/* --- Pieces ------------------------------------------------------------- */

/* Longest addressable message with piece size p: last piece offset 2 + (count - 1) p <= 7FFFh. */
static size_t longest(size_t p)
{
	return ((DOC_OFFSET_MAX - DOC_MSG_OFFSET) / p + 1U) * p;
}

ZTEST(t4t_pure, test_pieces_appendix_c_examples)
{
	uint8_t piece = 0U;
	size_t count = 0U;

	/* t4t.h example: n 3, ml 59: piece 59, count 1; n 100, ml 52: piece 52, count 2. */
	zassert_ok(nfcs_t4t_pieces(3U, 59U, &piece, &count));
	zassert_equal(piece, 59U);
	zassert_equal(count, 1U);
	zassert_ok(nfcs_t4t_pieces(100U, 52U, &piece, &count));
	zassert_equal(piece, 52U);
	zassert_equal(count, 2U);
}

ZTEST(t4t_pure, test_pieces_size_is_min_of_ml_and_255)
{
	static const uint16_t mls[] = {1, 2, 15, 52, 59, 254, 255, 256, 257, 1000, 0x7FFF, 0xFFFF};
	static const size_t ns[] = {1, 2, 14, 15, 16, 254, 255, 256, 510, 511, 1000, 32000};

	for (size_t a = 0U; a < ARRAY_SIZE(mls); a++) {
		size_t p = piece_of(mls[a]);

		for (size_t b = 0U; b < ARRAY_SIZE(ns); b++) {
			uint8_t piece = 0U;
			size_t count = 0U;
			size_t n = ns[b];
			int want = (n <= longest(p)) ? 0 : -ENOTSUP;

			zassert_equal(nfcs_t4t_pieces(n, mls[a], &piece, &count), want,
				      "n %zu ml %u", n, mls[a]);
			zassert_equal(piece, p, "n %zu ml %u", n, mls[a]);
			zassert_equal(count, DIV_ROUND_UP(n, p), "n %zu ml %u", n, mls[a]);
		}
	}
}

ZTEST(t4t_pure, test_pieces_offset_7fffh_for_every_piece_size)
{
	/* Tables 17, 25: offsets up to 7FFFh. For every p, the longest message and one more. */
	for (uint32_t ml = 1U; ml <= 300U; ml++) {
		size_t p = piece_of((uint16_t)ml);
		size_t l = longest(p);
		uint8_t piece = 0U;
		size_t count = 0U;

		zassert_ok(nfcs_t4t_pieces(l, (uint16_t)ml, &piece, &count), "ml %u n %zu", ml, l);
		zassert_equal(count, l / p);
		zassert_true(DOC_MSG_OFFSET + (count - 1U) * p <= DOC_OFFSET_MAX);

		piece = 0U;
		count = 0U;
		zassert_equal(nfcs_t4t_pieces(l + 1U, (uint16_t)ml, &piece, &count), -ENOTSUP,
			      "ml %u n %zu", ml, l + 1U);
		/* t4t.h: piece and count written on -ENOTSUP. */
		zassert_equal(piece, p);
		zassert_equal(count, l / p + 1U);
		zassert_true(DOC_MSG_OFFSET + (count - 1U) * p > DOC_OFFSET_MAX);
	}

	/* The header's own figures, recomputed: 32895 (p 255), 32775 (p 15), 32766 (p 2). */
	zassert_equal(longest(255U), 32895U);
	zassert_equal(longest(15U), 32775U);
	zassert_equal(longest(2U), 32766U);
}

ZTEST(t4t_pure, test_pieces_huge_n_and_bad_arguments)
{
	uint8_t piece = 0U;
	size_t count = 0U;

	zassert_equal(nfcs_t4t_pieces(SIZE_MAX, 255U, &piece, &count), -ENOTSUP);
	zassert_equal(piece, 255U);
	zassert_equal(nfcs_t4t_pieces(0x10000U, 0xFFFFU, &piece, &count), -ENOTSUP);

	/* t4t.h: NULL pointers, n 0 and ml 0 are -EINVAL. */
	zassert_equal(nfcs_t4t_pieces(0U, 59U, &piece, &count), -EINVAL);
	zassert_equal(nfcs_t4t_pieces(3U, 0U, &piece, &count), -EINVAL);
	zassert_equal(nfcs_t4t_pieces(3U, 59U, NULL, &count), -EINVAL);
	zassert_equal(nfcs_t4t_pieces(3U, 59U, &piece, NULL), -EINVAL);
}

ZTEST(t4t_pure, test_pieces_near_the_largest_size_t)
{
	/*
	 * t4t.h nfcs_t4t_pieces(): every n here is far past what can be
	 * addressed, so the result is -ENOTSUP, and count is written on
	 * -ENOTSUP with ceil(n / p), "computed without overflow for every n up
	 * to SIZE_MAX". (n + p - 1) / p would wrap round to a small number for
	 * these n.
	 */
	static const uint16_t mls[] = {1U, 2U, 15U, 254U, 255U, 0xFFFFU};

	for (size_t a = 0U; a < ARRAY_SIZE(mls); a++) {
		size_t p = piece_of(mls[a]);
		/* SIZE_MAX less 0 to 2p; the largest multiple of p, and one past the one below it.
		 */
		const size_t ns[] = {SIZE_MAX,
				     SIZE_MAX - 1U,
				     SIZE_MAX - (p - 1U),
				     SIZE_MAX - p,
				     SIZE_MAX - 2U * p,
				     (SIZE_MAX / p) * p,
				     (SIZE_MAX / p) * p - p + 1U,
				     SIZE_MAX / 2U};

		for (size_t b = 0U; b < ARRAY_SIZE(ns); b++) {
			size_t n = ns[b];
			/* ceil(n / p) without an addition that can wrap. */
			size_t want = n / p + (((n % p) != 0U) ? 1U : 0U);
			uint8_t piece = 0U;
			size_t count = 0U;

			zassert_equal(nfcs_t4t_pieces(n, mls[a], &piece, &count), -ENOTSUP,
				      "n %zu ml %u", n, mls[a]);
			zassert_equal(piece, p, "n %zu ml %u", n, mls[a]);
			zassert_equal(count, want, "n %zu ml %u: count %zu", n, mls[a], count);
		}
	}
}

ZTEST_SUITE(t4t_pure, NULL, NULL, NULL, NULL, NULL);
