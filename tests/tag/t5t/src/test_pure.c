/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.3.1, 5.1.1, 5.1.2, 7.2, Tables 3 to 9, 14, 15, 16 to 21, 25, 27, 29, 33, Reqs 6,
 *          9, 11, 35, 40; Digital Protocol 2.3 Reqs 9.3.1.3, 9.3.1.5; ISO/IEC 15693-3:2019
 *          clauses 7.1, 10.4.4, 10.4.18; subsys/nfc_stack/tag/t5t.h
 */

/*
 * nfcs_t5t_cc_parse(), nfcs_t5t_area_end(), nfcs_t5t_build_read(),
 * nfcs_t5t_build_write() and nfcs_t5t_resp_check().
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

static const struct nfcs_t5t_cc sentinel = {
	.magic = 0x5AU, .access = 0x5AU, .features = 0x5AU, .len = 0x5AU, .area_size = 0xDEADU};

static int parse(const uint8_t *cc, size_t len, struct nfcs_t5t_cc *out)
{
	*out = sentinel;

	return nfcs_t5t_cc_parse(cc, len, out);
}

static void untouched(const struct nfcs_t5t_cc *out)
{
	zassert_mem_equal(out, &sentinel, sizeof(*out), "out written on an error");
}

ZTEST(t5t_pure, test_cc_parse_4_byte_appendix_c1)
{
	struct nfcs_t5t_cc cc;

	/* T5T Appendix C.1.2: E1h 40h 06h 00h, a T5T_Area of 48 bytes (Req 11.17). */
	zassert_equal(parse((uint8_t[]){0xE1, 0x40, 0x06, 0x00}, 4U, &cc), 0);
	zassert_equal(cc.magic, 0xE1U);
	zassert_equal(cc.access, 0x40U);
	zassert_equal(cc.features, 0x00U);
	zassert_equal(cc.len, 4U);
	zassert_equal(cc.area_size, 48U);

	/* Table 7: 20h is 256 bytes; Req 11 example: FFh is 2040 bytes. */
	zassert_equal(parse((uint8_t[]){0xE1, 0x40, 0x20, 0x00}, 4U, &cc), 0);
	zassert_equal(cc.area_size, 256U);
	zassert_equal(parse((uint8_t[]){0xE2, 0x40, 0xFF, 0x11}, 8U, &cc), 0);
	zassert_equal(cc.area_size, 2040U);
	zassert_equal(cc.len, 4U, "byte 2 not 00h is a 4-byte CC whatever len is given");
	zassert_equal(cc.features, 0x11U);
}

ZTEST(t5t_pure, test_cc_parse_8_byte_tables_8_and_9)
{
	struct nfcs_t5t_cc cc;

	/* T5T Table 8. */
	zassert_equal(parse((uint8_t[]){0xE1, 0x40, 0x00, 0x01, 0x00, 0x00, 0x03, 0xFF}, 8U, &cc),
		      0);
	zassert_equal(cc.magic, 0xE1U);
	zassert_equal(cc.len, 8U);
	zassert_equal(cc.area_size, 8184U);
	zassert_equal(cc.features, 0x01U);
	/* Table 9 (the example of the header). */
	zassert_equal(parse((uint8_t[]){0xE2, 0x40, 0x00, 0x01, 0x00, 0x00, 0x03, 0xFF}, 8U, &cc),
		      0);
	zassert_equal(cc.magic, 0xE2U);
	zassert_equal(cc.area_size, 8184U);
	/* MLEN most significant byte in byte 6 (Req 11.16): FFFFh x 8. */
	zassert_equal(parse((uint8_t[]){0xE2, 0x40, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF}, 8U, &cc),
		      0);
	zassert_equal(cc.area_size, 524280U);
	zassert_equal(parse((uint8_t[]){0xE2, 0x40, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00}, 8U, &cc),
		      0);
	zassert_equal(cc.area_size, 2048U);
	/* Bytes 4 and 5 (RFU) are not examined. */
	zassert_equal(parse((uint8_t[]){0xE2, 0x40, 0x00, 0x00, 0xAA, 0x55, 0x00, 0x02}, 8U, &cc),
		      0);
	zassert_equal(cc.area_size, 16U);
	/* MLEN 0000h: an area of 0 bytes is a CC parse accepts. */
	zassert_equal(parse((uint8_t[]){0xE2, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 8U, &cc),
		      0);
	zassert_equal(cc.area_size, 0U);
}

ZTEST(t5t_pure, test_cc_parse_magic_not_e1_e2_is_enoent)
{
	static const uint8_t magics[] = {0x00, 0xE0, 0xE3, 0xFF, 0x1E};
	struct nfcs_t5t_cc cc;

	/* T5T Req 40 symbol 2. */
	for (size_t k = 0U; k < ARRAY_SIZE(magics); k++) {
		zassert_equal(parse((uint8_t[]){magics[k], 0x40, 0x06, 0x00}, 4U, &cc), -ENOENT,
			      "magic %02x", magics[k]);
		untouched(&cc);
	}
}

ZTEST(t5t_pure, test_cc_parse_versions)
{
	struct nfcs_t5t_cc cc;

	/* T5T Req 35: major 0, 2 and 3 are not implemented. */
	zassert_equal(parse((uint8_t[]){0xE1, 0x00, 0x06, 0x00}, 4U, &cc), -ENOTSUP);
	untouched(&cc);
	zassert_equal(parse((uint8_t[]){0xE1, 0x80, 0x06, 0x00}, 4U, &cc), -ENOTSUP);
	zassert_equal(parse((uint8_t[]){0xE1, 0xC0, 0x06, 0x00}, 4U, &cc), -ENOTSUP);
	/* Minor versions 1 to 3 are not examined (Req 35 items 1, 2). */
	zassert_equal(parse((uint8_t[]){0xE1, 0x50, 0x06, 0x00}, 4U, &cc), 0);
	zassert_equal(parse((uint8_t[]){0xE1, 0x60, 0x06, 0x00}, 4U, &cc), 0);
	zassert_equal(parse((uint8_t[]){0xE1, 0x70, 0x06, 0x00}, 4U, &cc), 0);
	zassert_equal(cc.access, 0x70U);
	/* Write access and the RFU bits of byte 3 are not examined. */
	zassert_equal(parse((uint8_t[]){0xE1, 0x43, 0x06, 0xEE}, 4U, &cc), 0);
	zassert_equal(cc.access, 0x43U);
	zassert_equal(cc.features, 0xEEU);
}

ZTEST(t5t_pure, test_cc_parse_read_access_not_always_is_enoent)
{
	struct nfcs_t5t_cc cc;

	/* T5T Table 5 read access 01b, 10b, 11b; Req 40 symbol 2: b3b2 must be 00b. */
	zassert_equal(parse((uint8_t[]){0xE1, 0x44, 0x06, 0x00}, 4U, &cc), -ENOENT);
	untouched(&cc);
	zassert_equal(parse((uint8_t[]){0xE1, 0x48, 0x06, 0x00}, 4U, &cc), -ENOENT);
	zassert_equal(parse((uint8_t[]){0xE2, 0x4C, 0x00, 0x00, 0, 0, 0, 1}, 8U, &cc), -ENOENT);
}

ZTEST(t5t_pure, test_cc_parse_arguments_and_order)
{
	static const uint8_t ok[8] = {0xE1, 0x40, 0x06, 0x00};
	struct nfcs_t5t_cc cc;

	/* Step 1. */
	zassert_equal(nfcs_t5t_cc_parse(NULL, 4U, &cc), -EINVAL);
	zassert_equal(nfcs_t5t_cc_parse(ok, 4U, NULL), -EINVAL);
	zassert_equal(parse(ok, 3U, &cc), -EINVAL);
	untouched(&cc);
	/* Step 5: byte 2 00h needs 8 bytes. */
	zassert_equal(parse((uint8_t[]){0xE1, 0x40, 0x00, 0x00}, 4U, &cc), -EINVAL);
	untouched(&cc);
	zassert_equal(parse((uint8_t[]){0xE1, 0x40, 0x00, 0x00, 0, 0, 0}, 7U, &cc), -EINVAL);

	/* The order of the steps: the first failing one decides. */
	zassert_equal(parse((uint8_t[]){0x00, 0x00, 0x06, 0x00}, 3U, &cc), -EINVAL, "1 before 2");
	zassert_equal(parse((uint8_t[]){0x00, 0x0C, 0x00, 0x00}, 4U, &cc), -ENOENT, "2 before 3");
	zassert_equal(parse((uint8_t[]){0xE1, 0x0C, 0x00, 0x00}, 4U, &cc), -ENOTSUP, "3 before 4");
	zassert_equal(parse((uint8_t[]){0xE1, 0x4C, 0x00, 0x00}, 4U, &cc), -ENOENT, "4 before 5");
}

ZTEST(t5t_pure, test_area_end)
{
	struct nfcs_t5t_cc cc = {.magic = 0xE1U, .len = 4U, .area_size = 2040U};

	/* t5t.h examples: E1h capped at 256 blocks; E2h not. */
	zassert_equal(nfcs_t5t_area_end(&cc, 4U), 1024U);
	cc.magic = 0xE2U;
	cc.len = 8U;
	zassert_equal(nfcs_t5t_area_end(&cc, 4U), 2048U);
	/* Uncapped E1h: L_CC + area. */
	cc = (struct nfcs_t5t_cc){.magic = 0xE1U, .len = 4U, .area_size = 248U};
	zassert_equal(nfcs_t5t_area_end(&cc, 4U), 252U);
	cc.area_size = 2040U;
	zassert_equal(nfcs_t5t_area_end(&cc, 8U), 2044U);
	zassert_equal(nfcs_t5t_area_end(&cc, 32U), 2044U);
	/* E1h with an 8-byte CC (Table 8) and BLEN 8: 8 + 8184 against 2048. */
	cc = (struct nfcs_t5t_cc){.magic = 0xE1U, .len = 8U, .area_size = 8184U};
	zassert_equal(nfcs_t5t_area_end(&cc, 8U), 2048U);
	zassert_equal(nfcs_t5t_area_end(&cc, 32U), 8192U);
	/* E2h capped at 65536 blocks (T5T section 4.1). */
	cc = (struct nfcs_t5t_cc){.magic = 0xE2U, .len = 8U, .area_size = 524280U};
	zassert_equal(nfcs_t5t_area_end(&cc, 4U), 262144U);
	zassert_equal(nfcs_t5t_area_end(&cc, 32U), 524288U);
	/* An empty area ends at L_CC. */
	cc.area_size = 0U;
	zassert_equal(nfcs_t5t_area_end(&cc, 4U), 8U);
}

static void expect_hdr(const uint8_t *cmd, uint8_t code)
{
	/* REQ_FLAG 22h (T5T Table 15, Req 17.5), CMD_CODE, UID as given (Table 14). */
	zassert_equal(cmd[0], 0x22U);
	zassert_equal(cmd[1], code);
	zassert_mem_equal(&cmd[2], test_uid, 8);
}

ZTEST(t5t_pure, test_build_read_layouts)
{
	uint8_t cmd[NFCS_T5T_CMD_MAX];

	/* T5T Table 19: READ_SINGLE_BLOCK, 1-byte BNo, 11 bytes. */
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 0U, 1U), 11);
	expect_hdr(cmd, 0x20U);
	zassert_equal(cmd[10], 0x00U);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 255U, 1U), 11);
	zassert_equal(cmd[10], 0xFFU);

	/* Table 27: EXTENDED_READ_SINGLE_BLOCK, 2-byte BNo LSB first (Digital 2.3 9.3.1). */
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 256U, 1U), 12);
	expect_hdr(cmd, 0x30U);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0x00, 0x01}), 2);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 0x1234U, 1U), 12);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0x34, 0x12}), 2);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 65535U, 1U), 12);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0xFF, 0xFF}), 2);

	/* Table 25: READ_MULTIPLE_BLOCK, NB = count - 1 (ISO/IEC 15693-3 clause 10.4.4). */
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 3U, 16U), 12);
	expect_hdr(cmd, 0x23U);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0x03, 0x0F}), 2);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 0U, 256U), 12);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0x00, 0xFF}), 2);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 254U, 2U), 12);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0xFE, 0x01}), 2);

	/* Table 33: EXTENDED_READ_MULTIPLE_BLOCK, NB on 2 bytes (ISO Table 76), 14 bytes. */
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 256U, 2U), 14);
	expect_hdr(cmd, 0x33U);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0x00, 0x01, 0x01, 0x00}), 4);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 300U, 300U), 14);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0x2C, 0x01, 0x2B, 0x01}), 4);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 65534U, 2U), 14);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0xFE, 0xFF, 0x01, 0x00}), 4);
}

ZTEST(t5t_pure, test_build_read_refusals)
{
	uint8_t cmd[NFCS_T5T_CMD_MAX];

	zassert_equal(nfcs_t5t_build_read(NULL, test_uid, 0U, 1U), -EINVAL);
	zassert_equal(nfcs_t5t_build_read(cmd, NULL, 0U, 1U), -EINVAL);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 0U, 0U), -EINVAL, "count 0");
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 300U, 0U), -EINVAL, "count 0");
	/* No READ_MULTIPLE_BLOCK spans blocks 255 and 256 (ISO/IEC 15693-3 clause 10.4.4). */
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 255U, 2U), -EINVAL);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 200U, 100U), -EINVAL);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 0U, 257U), -EINVAL);
	/* Beyond block 65535. */
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 65535U, 2U), -EINVAL);
	zassert_equal(nfcs_t5t_build_read(cmd, test_uid, 65536U, 1U), -EINVAL);
}

ZTEST(t5t_pure, test_build_write_layouts)
{
	static const uint8_t d4[4] = {0xDE, 0xAD, 0xBE, 0xEF};
	uint8_t d32[32];
	uint8_t cmd[NFCS_T5T_CMD_MAX];

	msg_fill(d32, sizeof(d32), 7U);

	/* T5T Table 21: 22h 21h UID BNo DATA (Req 20.5: BLEN bytes, first byte first). */
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 5U, d4, 4U), 15);
	expect_hdr(cmd, 0x21U);
	zassert_equal(cmd[10], 0x05U);
	zassert_mem_equal(&cmd[11], d4, 4);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 255U, d32, 32U), 43);
	zassert_equal(cmd[1], 0x21U);
	zassert_mem_equal(&cmd[11], d32, 32);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d32, 8U), 19);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d32, 16U), 27);

	/* Table 29: 22h 31h UID BNo_lo BNo_hi DATA; the longest is NFCS_T5T_CMD_MAX. */
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 256U, d4, 4U), 16);
	expect_hdr(cmd, 0x31U);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0x00, 0x01, 0xDE, 0xAD, 0xBE, 0xEF}), 6);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 65535U, d32, 32U), 44);
	zassert_equal(NFCS_T5T_CMD_MAX, 44U);
	zassert_mem_equal(&cmd[10], ((uint8_t[]){0xFF, 0xFF}), 2);
	zassert_mem_equal(&cmd[12], d32, 32);
}

ZTEST(t5t_pure, test_build_write_refusals)
{
	static const uint8_t d[32];
	uint8_t cmd[NFCS_T5T_CMD_MAX];

	zassert_equal(nfcs_t5t_build_write(NULL, test_uid, 1U, d, 4U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, NULL, 1U, d, 4U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, NULL, 4U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 65536U, d, 4U), -EINVAL);
	/* T5T Req 6.1: BLEN 4, 8, 16 or 32. */
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d, 0U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d, 2U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d, 5U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d, 12U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d, 33U), -EINVAL);
	zassert_equal(nfcs_t5t_build_write(cmd, test_uid, 1U, d, 64U), -EINVAL);
}

static int check(enum nfcs_t5t_cmd cmd, int ret, const uint8_t *rx, size_t rx_len,
		 uint8_t last_bits, size_t data_len)
{
	static uint8_t buf[80];
	struct nfcs_xfer x = {
		.tx = buf,
		.tx_len = 1U,
		.rx = buf,
		.rx_cap = sizeof(buf),
		.rx_len = rx_len,
		.rx_last_bits = last_bits,
	};

	memset(buf, 0x00, sizeof(buf));
	if (rx != NULL) {
		memcpy(buf, rx, MIN(rx_len, sizeof(buf)));
	}

	return nfcs_t5t_resp_check(cmd, ret, &x, data_len);
}

ZTEST(t5t_pure, test_resp_check_exchange_errors)
{
	static const int pass[] = {-ETIMEDOUT, -EBADMSG, -EIO,    -ECANCELED,
				   -ENOTCONN,  -EBUSY,   -EPROTO, -EINVAL};

	/* Step 1: any code but -EMSGSIZE unchanged, for both commands; xfer not read. */
	for (size_t k = 0U; k < ARRAY_SIZE(pass); k++) {
		zassert_equal(check(NFCS_T5T_READ, pass[k], NULL, 0U, 5U, 4U), pass[k]);
		zassert_equal(check(NFCS_T5T_WRITE, pass[k], NULL, 0U, 5U, 0U), pass[k]);
	}
	zassert_equal(check(NFCS_T5T_READ, -EMSGSIZE, NULL, 0U, 0U, 4U), -EPROTO);
	zassert_equal(check(NFCS_T5T_WRITE, -EMSGSIZE, NULL, 0U, 0U, 0U), -EPROTO);
}

ZTEST(t5t_pure, test_resp_check_bits_and_empty)
{
	/* Step 2: Digital 2.3 Reqs 9.3.1.3, 9.3.1.5: whole bytes only, at least one. */
	zassert_equal(check(NFCS_T5T_READ, 0, NULL, 0U, 0U, 4U), -EPROTO);
	zassert_equal(check(NFCS_T5T_WRITE, 0, NULL, 0U, 0U, 0U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, (uint8_t[]){0, 1, 2, 3, 4}, 5U, 3U, 4U), -EPROTO);
	zassert_equal(check(NFCS_T5T_WRITE, 0, (uint8_t[]){0}, 1U, 7U, 0U), -EPROTO);
	/* A 2-byte error answer with a partial last byte is still step 2. */
	zassert_equal(check(NFCS_T5T_WRITE, 0, (uint8_t[]){1, 0x12}, 2U, 4U, 0U), -EPROTO);
}

ZTEST(t5t_pure, test_resp_check_error_flag)
{
	static const uint8_t codes[] = {0x01, 0x02, 0x03, 0x04, 0x0F, 0x10, 0x12,
					0x13, 0x15, 0x40, 0xA0, 0xDF, 0xFF};

	/* Step 3: T5T Table 16: RES_FLAG with ERROR then exactly one code byte. */
	for (size_t k = 0U; k < ARRAY_SIZE(codes); k++) {
		const uint8_t a[2] = {0x01, codes[k]};

		zassert_equal(check(NFCS_T5T_READ, 0, a, 2U, 0U, 4U), -EPROTO, "%02x", codes[k]);
		zassert_equal(check(NFCS_T5T_READ, 0, a, 2U, 0U, 0U), -EPROTO, "%02x", codes[k]);
		zassert_equal(check(NFCS_T5T_WRITE, 0, a, 2U, 0U, 0U), -EACCES, "%02x", codes[k]);
	}
	/* Not 2 bytes: -EPROTO for both. */
	zassert_equal(check(NFCS_T5T_WRITE, 0, (uint8_t[]){0x01}, 1U, 0U, 0U), -EPROTO);
	zassert_equal(check(NFCS_T5T_WRITE, 0, (uint8_t[]){0x01, 0x12, 0x00}, 3U, 0U, 0U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, (uint8_t[]){0x01, 0x10, 0, 0, 0}, 5U, 0U, 4U),
		      -EPROTO);
	/*
	 * ERROR together with an RFU bit, 2 bytes: step 3 comes before step 4,
	 * so a WRITE is -EACCES as the header orders the steps.
	 */
	zassert_equal(check(NFCS_T5T_WRITE, 0, (uint8_t[]){0x03, 0x12}, 2U, 0U, 0U), -EACCES);
	zassert_equal(check(NFCS_T5T_READ, 0, (uint8_t[]){0x81, 0x10}, 2U, 0U, 4U), -EPROTO);
}

ZTEST(t5t_pure, test_resp_check_rfu_bits)
{
	/* Step 4: T5T Table 17 b1 to b7 RFU; ISO/IEC 15693-3 clause 7.1 i: disregarded. */
	for (unsigned int bit = 1U; bit < 8U; bit++) {
		const uint8_t rd[5] = {(uint8_t)BIT(bit), 1, 2, 3, 4};
		const uint8_t wr[1] = {(uint8_t)BIT(bit)};

		zassert_equal(check(NFCS_T5T_READ, 0, rd, 5U, 0U, 4U), -EPROTO, "b%u", bit);
		zassert_equal(check(NFCS_T5T_WRITE, 0, wr, 1U, 0U, 0U), -EPROTO, "b%u", bit);
	}
}

ZTEST(t5t_pure, test_resp_check_lengths)
{
	static uint8_t a[34];

	memset(a, 0x00, sizeof(a));
	/* Step 5, READ of block 0: rx_len - 1 must be a BLEN (T5T Req 6.1, 6.3). */
	zassert_equal(check(NFCS_T5T_READ, 0, a, 5U, 0U, 0U), 0);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 9U, 0U, 0U), 0);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 17U, 0U, 0U), 0);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 33U, 0U, 0U), 0);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 1U, 0U, 0U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 3U, 0U, 0U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 6U, 0U, 0U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 13U, 0U, 0U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 34U, 0U, 0U), -EPROTO);
	/* Known data length: exactly 1 + data_len. */
	zassert_equal(check(NFCS_T5T_READ, 0, a, 9U, 0U, 8U), 0);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 8U, 0U, 8U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 10U, 0U, 8U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 5U, 0U, 8U), -EPROTO);
	zassert_equal(check(NFCS_T5T_READ, 0, a, 1U, 0U, 8U), -EPROTO);
	/* WRITE: RES_FLAG alone; data_len ignored. */
	zassert_equal(check(NFCS_T5T_WRITE, 0, a, 1U, 0U, 0U), 0);
	zassert_equal(check(NFCS_T5T_WRITE, 0, a, 1U, 0U, 32U), 0);
	zassert_equal(check(NFCS_T5T_WRITE, 0, a, 2U, 0U, 0U), -EPROTO);
}

ZTEST_SUITE(t5t_pure, NULL, NULL, NULL, NULL, NULL);
