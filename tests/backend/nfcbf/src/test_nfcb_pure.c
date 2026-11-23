/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 to 7.9 (Tables 25 to 40),
 *          15.6, 15.8, Appendix B.3 (Table 110), B.8 (Table 115)
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include "digital_nfcb.h"

ZTEST_SUITE(nfcb_pure, NULL, NULL, NULL, NULL, NULL);

/* Table 25, Table 26: 05h, AFI 00h, PARAM. */
ZTEST(nfcb_pure, test_req_bytes)
{
	uint8_t b[3];

	zassert_equal(nfcs_dig_nfcb_req(b, false, 0U, false), 3U);
	zassert_mem_equal(b, ((uint8_t[]){0x05, 0x00, 0x00}), 3);
	zassert_equal(nfcs_dig_nfcb_req(b, true, 0U, false), 3U);
	zassert_equal(b[2], 0x08U);
	zassert_equal(nfcs_dig_nfcb_req(b, false, 4U, true), 3U);
	zassert_equal(b[2], 0x14U);
	zassert_equal(nfcs_dig_nfcb_req(b, false, 5U, false), 0U, "NI 101b is RFU (Table 27)");
	zassert_equal(nfcs_dig_nfcb_slots(0U), 1U);
	zassert_equal(nfcs_dig_nfcb_slots(4U), 16U);
}

/* Table 38: b8 to b5 = 0001b for slot 2, 1111b for slot 16; low nibble 0101b. */
ZTEST(nfcb_pure, test_slot_marker)
{
	zassert_equal(nfcs_dig_nfcb_slot_marker(2U), 0x15U);
	zassert_equal(nfcs_dig_nfcb_slot_marker(16U), 0xF5U);
	zassert_equal(nfcs_dig_nfcb_slot_marker(1U), 0U);
	zassert_equal(nfcs_dig_nfcb_slot_marker(17U), 0U);
}

static const uint8_t sensb[13] = {0x50, 0xA1, 0xA2, 0xA3, 0xA4, 0x01, 0x02,
				  0x03, 0x04, 0x81, 0x95, 0x75, 0x30};

ZTEST(nfcb_pure, test_sensb_fields)
{
	struct nfcs_dig_nfcb_sensb r;

	zassert_ok(nfcs_dig_nfcb_sensb_parse(sensb, 12U, &r));
	zassert_mem_equal(r.nfcid0, &sensb[1], 4);
	zassert_mem_equal(r.app_data, &sensb[5], 4);
	zassert_equal(r.bit_rates, 0x81U);
	zassert_equal(r.fsci, 9U);
	zassert_equal(r.fsc, 512U, "Table 32");
	zassert_equal(r.protocol_type, 0x05U);
	zassert_true(r.t4b);
	/* b3 b2 = 10b: 5376/fc, below the default 6780/fc, which applies (Req 7.6.2.23). */
	zassert_equal(r.tr2_fc, 6780U);
	zassert_equal(r.fwi, 7U);
	zassert_equal(r.adc, 0x01U);
	zassert_equal(r.fo, 0x01U);
	zassert_false(r.ext);

	zassert_ok(nfcs_dig_nfcb_sensb_parse(sensb, 13U, &r));
	zassert_true(r.ext);
	zassert_equal(r.sfgi, 3U);
}

ZTEST(nfcb_pure, test_sensb_refused)
{
	struct nfcs_dig_nfcb_sensb r;
	uint8_t b[14];

	memcpy(b, sensb, 13);
	zassert_equal(nfcs_dig_nfcb_sensb_parse(b, 11U, &r), -EPROTO);
	zassert_equal(nfcs_dig_nfcb_sensb_parse(b, 14U, &r), -EPROTO);
	b[0] = 0x51U;
	zassert_equal(nfcs_dig_nfcb_sensb_parse(b, 12U, &r), -EPROTO, "byte 1 is 50h");
	memcpy(b, sensb, 13);
	b[10] = 0x89U;
	zassert_equal(nfcs_dig_nfcb_sensb_parse(b, 12U, &r), -EPROTO, "Req 7.6.2.25");
}

/* Reqs 7.6.2.14, 7.6.2.20, 7.6.2.28, 7.6.2.35; Table 34 b3 b2 = 11b. */
ZTEST(nfcb_pure, test_sensb_rfu_values)
{
	struct nfcs_dig_nfcb_sensb r;
	uint8_t b[13];

	memcpy(b, sensb, 13);
	b[9] = 0x89U;
	b[10] = 0xD6U;
	b[11] = 0xF0U;
	b[12] = 0xF0U;
	zassert_ok(nfcs_dig_nfcb_sensb_parse(b, 13U, &r));
	zassert_equal(r.bit_rates, 0U);
	zassert_equal(r.fsci, 0x0CU);
	zassert_equal(r.fsc, 4096U);
	zassert_equal(r.tr2_fc, 9472U);
	zassert_false(r.t4b);
	zassert_equal(r.fwi, 4U);
	zassert_equal(r.sfgi, 0U);
}

/* FWT = 4096 x 2^FWI plus delta FWTB 49152; ATTRIB: 71680 + 49152 after an extended SENSB_RES. */
ZTEST(nfcb_pure, test_times)
{
	struct nfcs_dig_nfcb_sensb r = {.fwi = 4U, .tr2_fc = 6780U};

	zassert_equal(nfcs_dig_nfcb_fwt_fc(0U), 4096U + 49152U);
	zassert_equal(nfcs_dig_nfcb_fwt_fc(14U), (4096U << 14) + 49152U);
	zassert_equal(nfcs_dig_nfcb_attrib_fwt_fc(&r), (4096U << 4) + 49152U);
	zassert_equal(nfcs_dig_nfcb_after_attrib_fc(&r), 6780U);
	r.ext = true;
	zassert_equal(nfcs_dig_nfcb_attrib_fwt_fc(&r), 71680U + 49152U);
	zassert_equal(nfcs_dig_nfcb_after_attrib_fc(&r), 6780U, "SFGI 0: FDTB,POLL,MIN");
	r.sfgi = 2U;
	zassert_equal(nfcs_dig_nfcb_after_attrib_fc(&r), (4096U << 2) + (384U << 2));
}

/* Table 65 to 72: 1Dh, NFCID0, Param 1 00h, Param 2 FSDI, Param 3, Param 4 DID. */
ZTEST(nfcb_pure, test_attrib_bytes)
{
	struct nfcs_dig_nfcb_sensb r;
	uint8_t b[9];
	uint8_t mbli = 0xFFU;

	zassert_ok(nfcs_dig_nfcb_sensb_parse(sensb, 12U, &r));
	zassert_equal(nfcs_dig_nfcb_attrib(b, &r, 8U, 3U), 9U);
	zassert_mem_equal(b, ((uint8_t[]){0x1D, 0xA1, 0xA2, 0xA3, 0xA4, 0x00, 0x08, 0x05, 0x03}),
			  9);
	r.fo = 0U;
	zassert_equal(nfcs_dig_nfcb_attrib(b, &r, 12U, 3U), 9U);
	zassert_equal(b[6], 0x0CU);
	zassert_equal(b[8], 0U, "no DID support: DID 0 (Req 15.6.1.26)");
	zassert_equal(nfcs_dig_nfcb_attrib(b, &r, 7U, 0U), 0U, "FSD below 256 (Req 15.6.1.19)");
	zassert_equal(nfcs_dig_nfcb_attrib(b, &r, 13U, 0U), 0U);
	zassert_equal(nfcs_dig_nfcb_attrib(b, &r, 8U, 15U), 0U);

	zassert_ok(nfcs_dig_nfcb_attrib_check((uint8_t[]){0x53}, 1U, 3U, &mbli));
	zassert_equal(mbli, 5U);
	zassert_ok(nfcs_dig_nfcb_attrib_check((uint8_t[]){0x03, 0x90, 0x00}, 3U, 3U, &mbli));
	zassert_equal(nfcs_dig_nfcb_attrib_check((uint8_t[]){0x02}, 1U, 3U, &mbli), -EPROTO);
	zassert_equal(nfcs_dig_nfcb_attrib_check((uint8_t[]){0x00}, 0U, 0U, &mbli), -EPROTO);
}

/* Tables 39, 40. */
ZTEST(nfcb_pure, test_slpb)
{
	uint8_t b[5];

	zassert_equal(nfcs_dig_nfcb_slpb_req(b, (uint8_t[]){1, 2, 3, 4}), 5U);
	zassert_mem_equal(b, ((uint8_t[]){0x50, 1, 2, 3, 4}), 5);
	zassert_ok(nfcs_dig_nfcb_slpb_check((uint8_t[]){0x00}, 1U));
	zassert_equal(nfcs_dig_nfcb_slpb_check((uint8_t[]){0x01}, 1U), -EPROTO);
	zassert_equal(nfcs_dig_nfcb_slpb_check((uint8_t[]){0x00, 0x00}, 2U), -EPROTO);
}
