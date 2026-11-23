/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2, 5.1 and 5.4 to 5.5,
 *          Tables 4, 10 to 25; ISO/IEC 7816-4:2020 section 5.6 (status bytes)
 */

/* The ready-made Type 4 tag, called as the APDU function it is. */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <nfc_stack/test/card_model.h>

static struct nfcs_card_model_t4t t4;
static uint8_t file[64];
static uint8_t rsp[CONFIG_NFC_STACK_TEST_CARD_MODEL_APDU_MAX];
static size_t rsp_len;

static uint16_t run(const uint8_t *cmd, size_t n)
{
	zassert_equal(nfcs_card_model_t4t_apdu(&t4, cmd, n, rsp, sizeof(rsp), &rsp_len),
		      NFCS_CARD_MODEL_SEND);
	zassert_true(rsp_len >= 2U);
	return (uint16_t)((rsp[rsp_len - 2U] << 8) | rsp[rsp_len - 1U]);
}

/* The NDEF Tag Application name (T4TOP Table 11) and the file identifiers of the CC and the
 * NDEF file the tag uses.
 */
static const uint8_t app_name[7] = {0xD2U, 0x76U, 0x00U, 0x00U, 0x85U, 0x01U, 0x01U};
#define FID_CC   0xE103U
#define FID_NDEF 0xE104U

/* SELECT (INS A4h) by name, P1 04h, with Le (T4TOP Table 10). */
static uint16_t select_app(void)
{
	uint8_t c[5U + sizeof(app_name) + 1U] = {0x00U, 0xA4U, 0x04U, 0x00U, sizeof(app_name)};

	(void)memcpy(&c[5], app_name, sizeof(app_name));
	c[sizeof(c) - 1U] = 0x00U;
	return run(c, sizeof(c));
}

/* SELECT by file identifier, P1 00h, P2 0Ch, no Le (T4TOP Table 14). */
static uint16_t select_fid(uint16_t fid)
{
	const uint8_t c[7] = {
		0x00U, 0xA4U, 0x00U, 0x0CU, 0x02U, (uint8_t)(fid >> 8), (uint8_t)(fid & 0xFFU)};

	return run(c, sizeof(c));
}

static void setup(bool ro)
{
	static const uint8_t msg[] = {0x00, 0x05, 0xD1, 0x01, 0x01, 0x54, 0x00};

	(void)memset(file, 0, sizeof(file));
	(void)memcpy(file, msg, sizeof(msg));
	zassert_ok(nfcs_card_model_t4t_init(&t4, file, sizeof(file), ro));
}

ZTEST(card_model_t4t, test_init_checks)
{
	zassert_equal(nfcs_card_model_t4t_init(&t4, file, 2U, false), -EINVAL);
	zassert_equal(nfcs_card_model_t4t_init(&t4, NULL, 16U, false), -EINVAL);
}

ZTEST(card_model_t4t, test_read_procedure)
{
	static const uint8_t rd_cc[] = {0x00, 0xB0, 0x00, 0x00, 0x0F};
	static const uint8_t rd_nlen[] = {0x00, 0xB0, 0x00, 0x00, 0x02};
	static const uint8_t rd_msg[] = {0x00, 0xB0, 0x00, 0x02, 0x05};
	const uint8_t cc[15] = {0x00, 0x0F, 0x20, 0x00, 0xFF, 0x00, 0xFF, 0x04,
				0x06, 0xE1, 0x04, 0x00, 0x40, 0x00, 0x00};

	setup(false);
	zassert_equal(select_fid(FID_CC), 0x6A82U, "application not selected");
	zassert_equal(select_app(), 0x9000U);
	zassert_equal(run(rd_cc, sizeof(rd_cc)), 0x6986U, "no file selected");
	zassert_equal(select_fid(FID_CC), 0x9000U);
	zassert_equal(run(rd_cc, sizeof(rd_cc)), 0x9000U);
	zassert_equal(rsp_len, 17U);
	zassert_mem_equal(rsp, cc, sizeof(cc));
	zassert_equal(select_fid(FID_NDEF), 0x9000U);
	zassert_equal(run(rd_nlen, sizeof(rd_nlen)), 0x9000U);
	zassert_equal(rsp[1], 0x05U);
	zassert_equal(run(rd_msg, sizeof(rd_msg)), 0x9000U);
	zassert_mem_equal(rsp, &file[2], 5);
}

ZTEST(card_model_t4t, test_update_procedure)
{
	static const uint8_t zero[] = {0x00, 0xD6, 0x00, 0x00, 0x02, 0x00, 0x00};
	static const uint8_t body[] = {0x00, 0xD6, 0x00, 0x02, 0x03, 0xAA, 0xBB, 0xCC};
	static const uint8_t nlen[] = {0x00, 0xD6, 0x00, 0x00, 0x02, 0x00, 0x03};
	static const uint8_t past[] = {0x00, 0xD6, 0x00, 0x3F, 0x02, 0x01, 0x02};

	setup(false);
	zassert_equal(select_app(), 0x9000U);
	zassert_equal(select_fid(FID_NDEF), 0x9000U);
	zassert_equal(run(zero, sizeof(zero)), 0x9000U);
	zassert_equal(run(body, sizeof(body)), 0x9000U);
	zassert_equal(run(nlen, sizeof(nlen)), 0x9000U);
	zassert_equal(file[1], 3U);
	zassert_mem_equal(&file[2], &body[5], 3);
	zassert_equal(run(past, sizeof(past)), 0x6A84U);
	zassert_equal(nfcs_card_model_t4t_updates(&t4), 3U);
	zassert_equal(select_fid(FID_CC), 0x9000U);
	zassert_equal(run(zero, sizeof(zero)), 0x6982U, "the CC is read only");
}

ZTEST(card_model_t4t, test_read_only)
{
	static const uint8_t zero[] = {0x00, 0xD6, 0x00, 0x00, 0x02, 0x00, 0x00};
	static const uint8_t rd_cc[] = {0x00, 0xB0, 0x00, 0x0E, 0x01};

	setup(true);
	zassert_equal(select_app(), 0x9000U);
	zassert_equal(select_fid(FID_CC), 0x9000U);
	zassert_equal(run(rd_cc, sizeof(rd_cc)), 0x9000U);
	zassert_equal(rsp[0], 0xFFU, "write access FFh");
	zassert_equal(select_fid(FID_NDEF), 0x9000U);
	zassert_equal(run(zero, sizeof(zero)), 0x6982U);
	zassert_equal(file[1], 5U);
}

ZTEST(card_model_t4t, test_refusals)
{
	static const uint8_t bad_cla[] = {0x80, 0xB0, 0x00, 0x00, 0x01};
	static const uint8_t bad_ins[] = {0x00, 0xCA, 0x00, 0x00, 0x01};
	uint8_t bad_name[13] = {0x00, 0xA4, 0x04, 0x00, 0x07};
	static const uint8_t bad_p1p2[] = {0x00, 0xA4, 0x02, 0x0C, 0x02, 0xE1, 0x04};
	static const uint8_t short_cmd[] = {0x00, 0xB0, 0x00};
	static const uint8_t far[] = {0x00, 0xB0, 0x00, 0x40, 0x01};

	(void)memcpy(&bad_name[5], app_name, sizeof(app_name));
	bad_name[11] = 0x02U; /* another version */
	setup(false);
	zassert_equal(run(bad_cla, sizeof(bad_cla)), 0x6E00U);
	zassert_equal(run(bad_ins, sizeof(bad_ins)), 0x6D00U);
	zassert_equal(run(bad_name, sizeof(bad_name)), 0x6A82U);
	zassert_equal(run(short_cmd, sizeof(short_cmd)), 0x6700U);
	zassert_equal(select_app(), 0x9000U);
	zassert_equal(run(bad_p1p2, sizeof(bad_p1p2)), 0x6A86U);
	zassert_equal(select_fid(FID_NDEF + 1U), 0x6A82U);
	zassert_equal(select_fid(FID_NDEF), 0x9000U);
	zassert_equal(run(far, sizeof(far)), 0x6B00U);
}

ZTEST_SUITE(card_model_t4t, NULL, NULL, NULL, NULL, NULL);
