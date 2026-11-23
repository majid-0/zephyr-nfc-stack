/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 1.11, 6.8.2, 14.6, 14.8,
 *          16.1, 16.2.2 and B.7, B.9 (Tables 20, 54 to 63, 74 to 80, 114, 116)
 */

/*
 * The pure helpers and constants of digital_isodep.h against the tables of
 * the documents. Expected values are written from the documents; where the
 * header makes a choice the documents do not, the header's sentence is
 * named.
 */

#include <string.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

ZTEST_SUITE(digital_isodep_pure, NULL, NULL, NULL, NULL, NULL);

/* Constants, written out. */
ZTEST(digital_isodep_pure, test_constants)
{
	/* RATS E0h, PARAM FSDI 8h DID 0 = 80h, two bytes. Tables 54 to 56, Req 14.6.1.8. */
	zassert_equal(NFCS_DIG_ISODEP_RATS_CMD, 0xE0);
	zassert_equal(NFCS_DIG_ISODEP_RATS_PARAM, 0x80);
	zassert_equal(NFCS_DIG_ISODEP_RATS_LEN, 2);
	zassert_equal(NFCS_DIG_ISODEP_FSD, doc_frame_size[NFCS_DIG_ISODEP_FSDI]);
	zassert_equal(NFCS_DIG_ISODEP_FSD, 256, "FSD_T4AT,MIN, Table 114");
	/*
	 * FSD counts PCB and CRC_A (Reqs 14.6.1.4 and 14.6.2.9 count the data
	 * bytes of the frame, section 6.4 counts CRC_A among them): 254-byte
	 * blocks, a 508-byte buffer.
	 */
	zassert_equal(NFCS_DIG_ISODEP_BLOCK_MAX, 254);
	zassert_equal(NFCS_DIG_ISODEP_BUF_SIZE, 508);
	zassert_equal(NFCS_DIG_ISODEP_INF_MAX(16), 13);
	zassert_equal(NFCS_DIG_ISODEP_INF_MAX(256), 253);
	/* T0, TA(1), TB(1) bits. Tables 59, 61, 62. */
	zassert_equal(NFCS_DIG_ISODEP_T0_TA, 0x10);
	zassert_equal(NFCS_DIG_ISODEP_T0_TB, 0x20);
	zassert_equal(NFCS_DIG_ISODEP_T0_TC, 0x40);
	zassert_equal(NFCS_DIG_ISODEP_T0_FSCI, 0x0F);
	zassert_equal(NFCS_DIG_ISODEP_TA_RFU, 0x08);
	zassert_equal(NFCS_DIG_ISODEP_TB_FWI, 0xF0);
	zassert_equal(NFCS_DIG_ISODEP_TB_SFGI, 0x0F);
	/* Defaults: FSCI 2, FWI 4, SFGI 0 (section 14.6.2); FWI_T4AT,MAX 14 (Table 114). */
	zassert_equal(NFCS_DIG_ISODEP_FSCI_DEFAULT, 2);
	zassert_equal(NFCS_DIG_ISODEP_FWI_DEFAULT, 4);
	zassert_equal(NFCS_DIG_ISODEP_SFGI_DEFAULT, 0);
	zassert_equal(NFCS_DIG_ISODEP_FWI_MAX, DOC_FWI_MAX);
	/* Timing. Sections 14.8.1, 14.8.2; Tables 114 and 116. */
	zassert_equal(NFCS_DIG_ISODEP_FWT_UNIT_FC, 4096);
	zassert_equal(NFCS_DIG_ISODEP_FWT_MAX_FC, 67108864);
	zassert_equal(NFCS_DIG_ISODEP_DSFGT_UNIT_FC, 384);
	zassert_equal(NFCS_DIG_ISODEP_FWT_ACTIVATION_FC, DOC_FWT_ACT_FC);
	zassert_equal(NFCS_DIG_ISODEP_FWT_DEACTIVATION_FC, DOC_FWT_DEACT_FC);
	zassert_equal(NFCS_DIG_ISODEP_DFWT_FC, DOC_DFWT_FC);
	zassert_equal(NFCS_DIG_ISODEP_DFWT_FC, 49152);
	zassert_equal(NFCS_DIG_ISODEP_DTPOLL_FC, DOC_DTPOLL_FC);
	zassert_equal(NFCS_DIG_ISODEP_DTPOLL_FC, 222384, "16.4 ms at 13.56 MHz");
	zassert_equal(NFCS_DIG_ISODEP_NRT_MARGIN_FC, TEST_ISO_MARGIN_FC, "CHOSEN, 1 ms");
	/* PCB. Tables 74 to 77. */
	zassert_equal(NFCS_DIG_ISODEP_PCB_TYPE, 0xC0);
	zassert_equal(NFCS_DIG_ISODEP_PCB_TYPE_I, 0x00);
	zassert_equal(NFCS_DIG_ISODEP_PCB_TYPE_R, 0x80);
	zassert_equal(NFCS_DIG_ISODEP_PCB_TYPE_S, 0xC0);
	zassert_equal(NFCS_DIG_ISODEP_PCB_TYPE_NA, 0x40);
	zassert_equal(NFCS_DIG_ISODEP_PCB_CHAIN, 0x10);
	zassert_equal(NFCS_DIG_ISODEP_PCB_NAK, 0x10);
	zassert_equal(NFCS_DIG_ISODEP_PCB_DID, 0x08);
	zassert_equal(NFCS_DIG_ISODEP_PCB_NAD, 0x04);
	zassert_equal(NFCS_DIG_ISODEP_PCB_B2, 0x02);
	zassert_equal(NFCS_DIG_ISODEP_PCB_BN, 0x01);
	zassert_equal(NFCS_DIG_ISODEP_PCB_I_B6, 0x20);
	zassert_equal(NFCS_DIG_ISODEP_PCB_R_B6, 0x20);
	zassert_equal(NFCS_DIG_ISODEP_PCB_S_B1, 0x01);
	zassert_equal(NFCS_DIG_ISODEP_PCB_S_KIND, 0x30);
	zassert_equal(NFCS_DIG_ISODEP_PCB_S_DESELECT, 0x00);
	zassert_equal(NFCS_DIG_ISODEP_PCB_S_WTX, 0x30);
	/* DID field: power level b8 b7, Fixed Value b6 b5, DID b4 to b1. Table 78. */
	zassert_equal(NFCS_DIG_ISODEP_DID_FIXED, 0x30);
	zassert_equal(NFCS_DIG_ISODEP_DID_DID, 0x0F);
	zassert_equal(NFCS_DIG_ISODEP_DESELECT, 0xC2);
	zassert_equal(NFCS_DIG_ISODEP_WTX, 0xF2);
	zassert_equal(NFCS_DIG_ISODEP_WTX_LEN, 2);
	/* S(WTX) INF: Tables 79, 80; WTXM 1 to 59, Req 16.2.2.8. */
	zassert_equal(NFCS_DIG_ISODEP_WTX_POWER, 0xC0);
	zassert_equal(NFCS_DIG_ISODEP_WTX_WTXM, 0x3F);
	zassert_equal(NFCS_DIG_ISODEP_WTXM_MIN, 1, "Req 16.2.2.8");
	zassert_equal(NFCS_DIG_ISODEP_WTXM_MAX, 59, "Req 16.2.2.8");
	/*
	 * Retries (Table 116, CHOSEN in the header): nISODEP,RETRY,ACK and
	 * nISODEP,RETRY,WTX 2, the least; R(NAK) at most 3 in a row, the first
	 * and 2 more. 3 sends of one I-block, Req 16.2.5.4.
	 */
	zassert_equal(NFCS_DIG_ISODEP_N_RETRY_NAK, 2);
	zassert_equal(NFCS_DIG_ISODEP_N_RETRY_ACK, 2);
	zassert_equal(NFCS_DIG_ISODEP_N_RETRY_WTX, 2);
	zassert_equal(NFCS_DIG_ISODEP_I_SENDS_MAX, 3);
	zassert_equal(NFCS_DIG_ISODEP_MAX_XFER, 512, "CHOSEN");
}

/*
 * Every wait macro, from the formulas of Reqs 14.8.1.1, 14.8.1.3, 16.3.2.1,
 * 16.2.7.3 and 16.2.7.7: at least the time the reader SHALL wait
 * (FWT_T4AT,ACTIVATION, FWT + Delta FWT_T4AT, FWT_ISODEP,DEACTIVATION), and,
 * after the chip's rounding, no later than the point where it SHALL raise a
 * Timeout Error (the same + Delta T_T4AT,POLL; for S(DESELECT)
 * FWT_ISODEP,DEACTIVATION itself). The waits run to the answer's first edge;
 * the chip's timer, which also holds its detection delay (TEST_CHIP_LAST_EDGE_FC),
 * is compared by the latest first edge it still takes.
 */
ZTEST(digital_isodep_pure, test_wait_macros)
{
	zassert_equal(NFCS_DIG_ISODEP_RATS_WAIT_FC, 71680 + 49152 + 222384 - 13560);
	zassert_equal(NFCS_DIG_ISODEP_RATS_WAIT_FC, 329656);
	zassert_true(NFCS_DIG_ISODEP_RATS_WAIT_FC >= DOC_FWT_ACT_FC + DOC_DFWT_FC,
		     "the RATS window without Delta FWT_T4AT");
	zassert_true(TEST_CHIP_LAST_EDGE_FC(NFCS_DIG_ISODEP_RATS_WAIT_FC) <=
			     DOC_FWT_ACT_FC + DOC_DFWT_FC + DOC_DTPOLL_FC,
		     "RATS: after the chip's rounding, past the last moment allowed");
	/*
	 * S(DESELECT): at least FWT_ISODEP,DEACTIVATION (Req 16.2.7.3), and,
	 * after the chip's rounding, no later than the same point, where Req
	 * 16.2.7.7 has the Timeout Error: 71680 fc exactly.
	 */
	zassert_equal(NFCS_DIG_ISODEP_DESELECT_WAIT_FC, 71680);
	zassert_true(NFCS_DIG_ISODEP_DESELECT_WAIT_FC >= DOC_FWT_DEACT_FC);
	zassert_true(TEST_CHIP_LAST_EDGE_FC(NFCS_DIG_ISODEP_DESELECT_WAIT_FC) <= DOC_FWT_DEACT_FC,
		     "S(DESELECT): after the chip's rounding, past the last moment allowed");
	for (uint8_t fwi = 0; fwi <= 14; fwi++) {
		uint32_t fwt = DOC_FWT_FC(fwi);

		zassert_equal(NFCS_DIG_ISODEP_BLOCK_WAIT_FC(fwt), fwt + 49152 + 222384 - 13560,
			      "FWI %u", fwi);
		zassert_equal(NFCS_DIG_ISODEP_BLOCK_WAIT_FC(fwt), fwt + 257976, "FWI %u", fwi);
		zassert_true(NFCS_DIG_ISODEP_BLOCK_WAIT_FC(fwt) >= fwt + DOC_DFWT_FC,
			     "at least FWT + Delta FWT");
		zassert_true(TEST_CHIP_LAST_EDGE_FC(NFCS_DIG_ISODEP_BLOCK_WAIT_FC(fwt)) <=
				     fwt + DOC_DFWT_FC + DOC_DTPOLL_FC,
			     "FWI %u: after the chip's rounding, past the last moment allowed",
			     fwi);
	}
	zassert_equal(NFCS_DIG_ISODEP_BLOCK_WAIT_FC(NFCS_DIG_ISODEP_FWT_MAX_FC), 67366840);
	zassert_true(NFCS_DIG_ISODEP_BLOCK_WAIT_FC(NFCS_DIG_ISODEP_FWT_MAX_FC) <=
		     ST25R3916_NFCA_NO_RESPONSE_FC_MAX);
}

/*
 * SEL_RES: ISO-DEP when b3 = 0 (NFCID1 complete) and b6 = 1, so b7 b6 = 01b
 * or 11b, whatever the other bits. Digital 2.3 Table 20, Reqs 6.8.2.4, 6.8.2.8.
 */
ZTEST(digital_isodep_pure, test_sel_res_all)
{
	for (unsigned int v = 0; v < 256; v++) {
		bool expect = (v & BIT(2)) == 0 && (v & BIT(5)) != 0;

		zassert_equal(nfcs_dig_isodep_sel_res((uint8_t)v), expect, "SEL_RES %02x", v);
		if (expect) {
			zassert_false(nfcs_dig_nfca_sel_res_t2t((uint8_t)v), "SEL_RES %02x", v);
		}
	}
}

/*
 * FSCI to bytes, all 16 codes; only b4 to b1 used. Table 60 gives 0h to Ch
 * (Dh to Fh RFU, read as Ch, Req 14.6.2.14); the header holds every FSC above
 * 256 to 256 (CHOSEN, NFCS_DIG_ISODEP_FSCI_MAX), so 9h to Fh give 256.
 */
ZTEST(digital_isodep_pure, test_fsc_all)
{
	for (unsigned int c = 0; c < 16; c++) {
		zassert_equal(nfcs_dig_isodep_fsc(c), iso_reader_fsc(c), "FSCI %x", c);
		zassert_equal(nfcs_dig_isodep_fsc(0xF0 | c), iso_reader_fsc(c), "FSCI %x, b8-b5",
			      c);
	}
	for (unsigned int c = 0; c <= 8; c++) {
		zassert_equal(nfcs_dig_isodep_fsc(c), doc_frame_size[c], "FSCI %x", c);
	}
	for (unsigned int c = 9; c < 16; c++) {
		zassert_equal(nfcs_dig_isodep_fsc(c), 256, "FSCI %x: CHOSEN cap", c);
	}
}

/*
 * FWT = 4096 x 2^FWI fc for FWI 0 to 14 (section 14.8.1; FWI 0 is in the
 * range of the TB(1) text of section 14.6.2), 15 read as 4 (Req 14.6.2.25),
 * above 15 as 15.
 */
ZTEST(digital_isodep_pure, test_fwt_all)
{
	zassert_equal(nfcs_dig_isodep_fwt_fc(0), 4096, "FWI 0");
	for (unsigned int fwi = 0; fwi <= 14; fwi++) {
		zassert_equal(nfcs_dig_isodep_fwt_fc(fwi), DOC_FWT_FC(fwi), "FWI %u", fwi);
	}
	zassert_equal(nfcs_dig_isodep_fwt_fc(15), DOC_FWT_FC(4));
	zassert_equal(nfcs_dig_isodep_fwt_fc(16), DOC_FWT_FC(4));
	zassert_equal(nfcs_dig_isodep_fwt_fc(255), DOC_FWT_FC(4));
}

/*
 * SFGT + Delta SFGT_T4AT = 4480 x 2^SFGI fc (Req 14.8.2.1); 0 gives 0 (Req
 * 14.8.2.3); 15 as 0 (Req 14.6.2.28).
 */
ZTEST(digital_isodep_pure, test_sfgt_all)
{
	zassert_equal(nfcs_dig_isodep_sfgt_fc(0), 0);
	for (unsigned int s = 1; s <= 14; s++) {
		zassert_equal(nfcs_dig_isodep_sfgt_fc(s), DOC_SFGT_FC(s), "SFGI %u", s);
	}
	zassert_equal(nfcs_dig_isodep_sfgt_fc(14), 73400320);
	zassert_equal(nfcs_dig_isodep_sfgt_fc(1), 8960);
	zassert_equal(nfcs_dig_isodep_sfgt_fc(15), 0, "Req 14.6.2.28");
	zassert_equal(nfcs_dig_isodep_sfgt_fc(16), 0);
	zassert_equal(nfcs_dig_isodep_sfgt_fc(200), 0);
}

/* FWT_TEMP = FWT x WTXM (section 16.2.2), cut to 4096 x 2^14 (CHOSEN; Req 16.2.2.10). */
ZTEST(digital_isodep_pure, test_fwt_temp_all)
{
	for (unsigned int fwi = 0; fwi <= 14; fwi++) {
		for (unsigned int m = 1; m <= 59; m++) {
			uint64_t want = MIN((uint64_t)DOC_FWT_FC(fwi) * m, DOC_FWT_FC(14));

			zassert_equal(nfcs_dig_isodep_fwt_temp_fc(DOC_FWT_FC(fwi), m), want,
				      "FWI %u WTXM %u", fwi, m);
		}
	}
}

static int parse(const uint8_t *ats, size_t len, struct nfcs_dig_isodep_ats *out)
{
	memset(out, 0xEE, sizeof(*out));

	return nfcs_dig_isodep_ats_parse(ats, len, out);
}

#define PARSE(out, ...)                                                                            \
	parse((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}), out)

static void expect_ats(const struct nfcs_dig_isodep_ats *a, uint16_t fsc, uint8_t fwi, uint8_t sfgi,
		       const char *what)
{
	zassert_equal(a->fsc, fsc, "%s: fsc %u, want %u", what, a->fsc, fsc);
	zassert_equal(a->fwi, fwi, "%s: fwi %u, want %u", what, a->fwi, fwi);
	zassert_equal(a->sfgi, sfgi, "%s: sfgi %u, want %u", what, a->sfgi, sfgi);
}

/*
 * The ATS parser: lengths, TL (Reqs 14.6.2.3, 14.6.2.4), and the defaults (Req
 * 14.6.2.15; section 14.6.2).
 */
ZTEST(digital_isodep_pure, test_ats_lengths)
{
	struct nfcs_dig_isodep_ats a;
	uint8_t big[NFCS_DIG_ISODEP_BLOCK_MAX];

	zassert_equal(parse((const uint8_t[]){0x00}, 0, &a), -EPROTO, "len 0");
	zassert_equal(a.fsc, 0xEEEE, "written on an error");
	zassert_equal(PARSE(&a, 0x00), -EPROTO, "TL 0");
	zassert_equal(PARSE(&a, 0x02), -EPROTO, "TL 2, one byte");
	zassert_equal(PARSE(&a, 0x01, 0x78), -EPROTO, "TL 1, two bytes");
	zassert_equal(PARSE(&a, 0x06, 0x78, 0x00, 0x40, 0x00), -EPROTO, "TL one more");
	zassert_equal(PARSE(&a, 0x04, 0x78, 0x00, 0x40, 0x00), -EPROTO, "TL one less");
	zassert_equal(a.fsc, 0xEEEE, "written on an error");
	/* TL 1: no T0, every field takes its default (prescribed by Req 14.6.2.15). */
	zassert_ok(PARSE(&a, 0x01));
	expect_ats(&a, 32, 4, 0, "TL 1");
	/* TL 2: T0 only. */
	zassert_ok(PARSE(&a, 0x02, 0x05));
	expect_ats(&a, 64, 4, 0, "TL 2");
	/* The whole default form. */
	zassert_ok(PARSE(&a, 0x05, 0x78, 0x00, 0x40, 0x00));
	expect_ats(&a, 256, 4, 0, "05 78 00 40 00");
	/* 15 historical bytes (TL 20), and more than 20 (Req 14.6.2.5 MAY), up to 254. */
	for (size_t n = 20; n <= sizeof(big); n += (n < 30 ? 1 : 56)) {
		memset(big, 0x33, sizeof(big));
		big[0] = (uint8_t)n;
		big[1] = 0x70 | 0x01;
		big[2] = 0x00;
		big[3] = 0x83;
		big[4] = 0x02;
		zassert_ok(parse(big, n, &a), "TL %u", (unsigned int)n);
		expect_ats(&a, 24, 8, 3, "historical bytes");
	}
	big[0] = sizeof(big);
	zassert_ok(parse(big, sizeof(big), &a), "TL 254");
}

/*
 * Every combination of TA(1), TB(1), TC(1) flags, with and without their
 * bytes; the order TA, TB, TC (Table 58); too few bytes is -EPROTO.
 */
ZTEST(digital_isodep_pure, test_ats_interface_bytes)
{
	struct nfcs_dig_isodep_ats a;

	for (unsigned int flags = 0; flags < 8; flags++) {
		uint8_t ats[8];
		size_t n = 0;
		unsigned int count = POPCOUNT(flags);
		uint8_t fwi = 4;
		uint8_t sfgi = 0;

		ats[n++] = 0;
		ats[n++] = (uint8_t)(flags << 4) | 0x04;
		if ((flags & 1) != 0) {
			ats[n++] = 0xF7; /* TA(1): any rate bits, b4 0. */
		}
		if ((flags & 2) != 0) {
			ats[n++] = 0x93; /* FWI 9, SFGI 3. */
			fwi = 9;
			sfgi = 3;
		}
		if ((flags & 4) != 0) {
			ats[n++] = 0xFF; /* TC(1): every bit, not used. */
		}
		ats[0] = (uint8_t)n;
		zassert_ok(parse(ats, n, &a), "flags %x", flags);
		expect_ats(&a, 48, fwi, sfgi, "interface bytes");
		/* Historical bytes after them are not read. */
		ats[n] = 0x5A;
		ats[0] = (uint8_t)(n + 1);
		zassert_ok(parse(ats, n + 1, &a), "flags %x + 1 historical byte", flags);
		expect_ats(&a, 48, fwi, sfgi, "with a historical byte");
		/* Every count of missing interface bytes. */
		for (unsigned int missing = 1; missing <= count; missing++) {
			ats[0] = (uint8_t)(n - missing);
			zassert_equal(parse(ats, n - missing, &a), -EPROTO, "flags %x, %u missing",
				      flags, missing);
		}
	}
}

/*
 * Field values: FSCI all 16 (Table 60, Req 14.6.2.14, the CHOSEN cap), FWI and
 * SFGI all 16 (15 read as 4 and 0, Reqs 14.6.2.25, 14.6.2.28), T0 b8 and TA(1)
 * b4 RFU (Tables 59, 61).
 */
ZTEST(digital_isodep_pure, test_ats_values)
{
	struct nfcs_dig_isodep_ats a;

	for (unsigned int c = 0; c < 16; c++) {
		zassert_ok(PARSE(&a, 0x02, c));
		zassert_equal(a.fsc, iso_reader_fsc(c), "FSCI %x", c);
	}
	for (unsigned int fwi = 0; fwi < 16; fwi++) {
		for (unsigned int s = 0; s < 16; s++) {
			zassert_ok(PARSE(&a, 0x03, 0x22, (uint8_t)(fwi << 4 | s)));
			expect_ats(&a, 32, fwi == 15 ? 4 : fwi, s == 15 ? 0 : s, "TB(1)");
		}
	}
	zassert_ok(PARSE(&a, 0x02, 0x88));
	zassert_equal(a.fsc, 256, "T0 b8 RFU ignored (Req 1.9.3.2)");
	zassert_ok(PARSE(&a, 0x03, 0x92, 0x08));
	zassert_equal(a.fsc, 32, "TA(1) b4 set (Req 14.6.2.20)");
	zassert_ok(PARSE(&a, 0x05, 0xF8, 0x77, 0x00, 0x00));
	expect_ats(&a, 256, 0, 0, "T0 b8 with every flag");
}

/* Reader PCBs, Fixed Values as given (Req 1.9.3.3). Tables 75 and 76. */
ZTEST(digital_isodep_pure, test_pcb_build)
{
	zassert_equal(nfcs_dig_isodep_pcb_i(false, 0), 0x02);
	zassert_equal(nfcs_dig_isodep_pcb_i(false, 1), 0x03);
	zassert_equal(nfcs_dig_isodep_pcb_i(true, 0), 0x12);
	zassert_equal(nfcs_dig_isodep_pcb_i(true, 1), 0x13);
	zassert_equal(nfcs_dig_isodep_pcb_i(false, 2), 0x02, "only bit 0 of bn");
	zassert_equal(nfcs_dig_isodep_pcb_i(true, 0xFF), 0x13, "only bit 0 of bn");
	zassert_equal(nfcs_dig_isodep_pcb_r(false, 0), 0xA2);
	zassert_equal(nfcs_dig_isodep_pcb_r(false, 1), 0xA3);
	zassert_equal(nfcs_dig_isodep_pcb_r(true, 0), 0xB2);
	zassert_equal(nfcs_dig_isodep_pcb_r(true, 1), 0xB3);
	zassert_equal(nfcs_dig_isodep_pcb_r(true, 0xFE), 0xB2, "only bit 0 of bn");
}

/*
 * What block_parse() must give for a block, from Digital 2.3 Tables 74 to 78
 * and section 16.1, written apart from the header's list: every coding error
 * is a Syntax Error (Reqs 1.9.3.4, 1.9.3.6), so -EPROTO.
 */
static int expect_parse(const uint8_t *blk, size_t len, struct nfcs_dig_isodep_block *want)
{
	uint8_t pcb = blk[0];
	size_t off = 1;
	size_t rest;

	memset(want, 0, sizeof(*want));
	switch (pcb & 0xC0) {
	case 0x00:
		/* Table 75: b6 Fixed 0, b2 Fixed 1. */
		if ((pcb & BIT(5)) != 0 || (pcb & BIT(1)) == 0) {
			return -EPROTO;
		}
		break;
	case 0x80:
		/* Table 76: b6 Fixed 1, b3 Fixed 0, b2 Fixed 1. */
		if ((pcb & BIT(5)) == 0 || (pcb & BIT(2)) != 0 || (pcb & BIT(1)) == 0) {
			return -EPROTO;
		}
		break;
	case 0xC0:
		/* Table 77: b6 b5 00b or 11b, b3 Fixed 0, b2 Fixed 1, b1 Fixed 0. */
		if ((pcb & 0x30) == 0x10 || (pcb & 0x30) == 0x20 || (pcb & BIT(2)) != 0 ||
		    (pcb & BIT(1)) == 0 || (pcb & BIT(0)) != 0) {
			return -EPROTO;
		}
		break;
	default:
		/* Table 74: 01b Not Allowed. */
		return -EPROTO;
	}
	/* Figure 38: [DID] [NAD] after the PCB. Req 16.1.2.5, Table 78; Req 16.1.2.12: DID 0. */
	if ((pcb & BIT(3)) != 0) {
		if (len <= off || (blk[off] & 0x30) != 0 || (blk[off] & 0x0F) != 0) {
			return -EPROTO;
		}
		off++;
	}
	/* Req 16.1.2.7: a NAD in an I-block. */
	if ((pcb & 0xC0) == 0x00 && (pcb & BIT(2)) != 0) {
		if (len <= off) {
			return -EPROTO;
		}
		off++;
	}
	rest = len - off;
	switch (pcb & 0xC0) {
	case 0x00:
		want->kind = NFCS_DIG_ISODEP_I;
		want->chaining = (pcb & BIT(4)) != 0;
		want->bn = pcb & 1;
		want->inf_len = rest;
		want->inf = rest == 0 ? NULL : &blk[off];
		return 0;
	case 0x80:
		if (rest != 0) {
			return -EPROTO;
		}
		want->kind = (pcb & BIT(4)) != 0 ? NFCS_DIG_ISODEP_R_NAK : NFCS_DIG_ISODEP_R_ACK;
		want->bn = pcb & 1;
		return 0;
	default:
		if ((pcb & 0x30) == 0x00 && rest == 0) {
			want->kind = NFCS_DIG_ISODEP_S_DESELECT;
			return 0;
		}
		/* Tables 79, 80 and Req 16.2.2.8: one INF byte, WTXM 1 to 59. */
		if ((pcb & 0x30) == 0x30 && rest == 1 && (blk[off] & 0x3F) >= 1 &&
		    (blk[off] & 0x3F) <= 59) {
			want->kind = NFCS_DIG_ISODEP_S_WTX;
			want->wtxm = blk[off] & 0x3F;
			return 0;
		}
		return -EPROTO;
	}
}

/* Parse @p blk and compare with expect_parse(). */
static void check_parse(const uint8_t *blk, size_t len)
{
	struct nfcs_dig_isodep_block got;
	struct nfcs_dig_isodep_block want;
	int w = expect_parse(blk, len, &want);
	int r;

	memset(&got, 0xEE, sizeof(got));
	r = nfcs_dig_isodep_block_parse(blk, len, &got);
	zassert_equal(r, w, "%02x %02x %02x %02x len %u: %d, want %d", blk[0], blk[1], blk[2],
		      blk[3], (unsigned int)len, r, w);
	if (r != 0) {
		zassert_equal(got.inf_len, (size_t)0xEEEEEEEEEEEEEEEEULL,
			      "out written on an error");
		return;
	}
	zassert_equal(got.kind, want.kind, "%02x len %u kind", blk[0], (unsigned int)len);
	zassert_equal(got.chaining, want.chaining, "%02x chaining", blk[0]);
	zassert_equal(got.bn, want.bn, "%02x bn", blk[0]);
	zassert_equal(got.wtxm, want.wtxm, "%02x %02x %02x wtxm", blk[0], blk[1], blk[2]);
	zassert_equal(got.inf_len, want.inf_len, "%02x %02x inf_len", blk[0], blk[1]);
	zassert_equal_ptr(got.inf, want.inf, "%02x %02x len %u: inf", blk[0], blk[1],
			  (unsigned int)len);
}

/*
 * Every PCB with lengths 1 to 4: every second byte (a DID field, a NAD, an
 * S(WTX) INF or the first INF byte), and for longer blocks a set of second
 * and third bytes that are right and wrong DID fields (Table 78), NADs and
 * WTXM values.
 */
ZTEST(digital_isodep_pure, test_block_parse_all)
{
	static const uint8_t bytes[] = {0x00, 0xC0, 0x40, 0x10, 0x20, 0x01, 0x0F, 0x3B, 0x7F};
	struct nfcs_dig_isodep_block got;

	zassert_equal(nfcs_dig_isodep_block_parse((const uint8_t[]){0x02}, 0, &got), -EPROTO);
	for (unsigned int pcb = 0; pcb < 256; pcb++) {
		uint8_t blk[4] = {(uint8_t)pcb, 0x77, 0x77, 0x77};

		check_parse(blk, 1);
		for (unsigned int b1 = 0; b1 < 256; b1++) {
			blk[1] = (uint8_t)b1;
			check_parse(blk, 2);
			for (size_t k = 0; k < ARRAY_SIZE(bytes); k++) {
				blk[2] = bytes[k];
				check_parse(blk, 3);
			}
		}
		for (size_t j = 0; j < ARRAY_SIZE(bytes); j++) {
			for (size_t k = 0; k < ARRAY_SIZE(bytes); k++) {
				blk[1] = bytes[j];
				blk[2] = bytes[k];
				blk[3] = 0x05;
				check_parse(blk, 4);
			}
		}
	}
	/* A long I-block: INF is the rest. */
	{
		uint8_t blk[NFCS_DIG_ISODEP_BLOCK_MAX] = {0x13};

		zassert_ok(nfcs_dig_isodep_block_parse(blk, sizeof(blk), &got));
		zassert_equal(got.inf_len, NFCS_DIG_ISODEP_BLOCK_MAX - 1);
		zassert_true(got.chaining);
		zassert_equal(got.bn, 1);
	}
}

/*
 * Each Fixed Value of each block kind (Tables 75 to 77), wrong in a block
 * that is valid otherwise, is a Syntax Error (Req 1.9.3.4): -EPROTO. Catches
 * a parser that ignores a Fixed Value, as Digital 1.0 had these bits RFU.
 */
ZTEST(digital_isodep_pure, test_block_parse_fixed_values)
{
	static const struct {
		const char *what;
		uint8_t good[2];
		uint8_t len;
		uint8_t flip;
	} cases[] = {
		{"I-block b6", {0x02, 0x41}, 2, BIT(5)}, {"I-block b2", {0x03, 0x41}, 2, BIT(1)},
		{"R(ACK) b6", {0xA2}, 1, BIT(5)},        {"R(ACK) b3", {0xA3}, 1, BIT(2)},
		{"R(ACK) b2", {0xA2}, 1, BIT(1)},        {"R(NAK) b2", {0xB3}, 1, BIT(1)},
		{"S(WTX) b3", {0xF2, 0x01}, 2, BIT(2)},  {"S(WTX) b2", {0xF2, 0x01}, 2, BIT(1)},
		{"S(WTX) b1", {0xF2, 0x01}, 2, BIT(0)},  {"S(DESELECT) b3", {0xC2}, 1, BIT(2)},
		{"S(DESELECT) b2", {0xC2}, 1, BIT(1)},   {"S(DESELECT) b1", {0xC2}, 1, BIT(0)},
	};
	struct nfcs_dig_isodep_block got;

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		uint8_t blk[2] = {cases[k].good[0], cases[k].good[1]};

		zassert_ok(nfcs_dig_isodep_block_parse(blk, cases[k].len, &got), "%s: the block",
			   cases[k].what);
		blk[0] ^= cases[k].flip;
		zassert_equal(nfcs_dig_isodep_block_parse(blk, cases[k].len, &got), -EPROTO,
			      "%s wrong: PCB %02x taken", cases[k].what, blk[0]);
	}
}

/*
 * The DID and NAD fields of a card block (Figure 38, Table 78; Reqs 16.1.2.5,
 * 16.1.2.7, 16.1.2.12, 16.1.2.15): taken off before INF; DID 0 with any power
 * level accepted; another DID or a Fixed Value b6 b5 other than 00b, -EPROTO;
 * a block that ends before a field its PCB announces, -EPROTO.
 */
ZTEST(digital_isodep_pure, test_block_parse_did_nad)
{
	static const struct {
		const char *what;
		uint8_t b[5];
		uint8_t len;
		int ret;
		enum nfcs_dig_isodep_kind kind;
		uint8_t inf_len;
		uint8_t inf_off;
	} cases[] = {
		{"I, NAD", {0x06, 0x12, 0xA1, 0xA2}, 4, 0, NFCS_DIG_ISODEP_I, 2, 2},
		{"I, NAD, no INF", {0x07, 0x12}, 2, 0, NFCS_DIG_ISODEP_I, 0, 0},
		{"I, DID 0", {0x0A, 0x00, 0xA1}, 3, 0, NFCS_DIG_ISODEP_I, 1, 2},
		{"I, DID 0, power level 11b", {0x0B, 0xC0, 0xA1}, 3, 0, NFCS_DIG_ISODEP_I, 1, 2},
		{"I, DID 0 and NAD", {0x0E, 0x40, 0x12, 0xA1, 0xA2}, 5, 0, NFCS_DIG_ISODEP_I, 2, 3},
		{"R(ACK), DID 0", {0xAB, 0x80}, 2, 0, NFCS_DIG_ISODEP_R_ACK, 0, 0},
		{"S(WTX), DID 0", {0xFA, 0x00, 0x05}, 3, 0, NFCS_DIG_ISODEP_S_WTX, 0, 0},
		{"S(DESELECT), DID 0", {0xCA, 0x00}, 2, 0, NFCS_DIG_ISODEP_S_DESELECT, 0, 0},
		{"I, DID 1", {0x0A, 0x01, 0xA1}, 3, -EPROTO},
		{"I, DID 14", {0x0A, 0x0E, 0xA1}, 3, -EPROTO},
		{"I, DID b5 set", {0x0A, 0x10, 0xA1}, 3, -EPROTO},
		{"I, DID b6 set", {0x0A, 0x20, 0xA1}, 3, -EPROTO},
		{"R(ACK), DID 1", {0xAA, 0x01}, 2, -EPROTO},
		{"S(DESELECT), DID b5 set", {0xCA, 0x10}, 2, -EPROTO},
		{"I, DID announced, none", {0x0A}, 1, -EPROTO},
		{"I, NAD announced, none", {0x06}, 1, -EPROTO},
		{"I, DID and NAD announced, NAD missing", {0x0E, 0x00}, 2, -EPROTO},
		{"R(ACK), DID announced, none", {0xAA}, 1, -EPROTO},
		{"S(WTX), DID 0, INF missing", {0xFA, 0x00}, 2, -EPROTO},
		{"S(DESELECT), DID announced, none", {0xCA}, 1, -EPROTO},
		{"R(ACK), b3 set (Fixed 0, not a NAD)", {0xA6, 0x12}, 2, -EPROTO},
		{"S(WTX), b3 set (Fixed 0, not a NAD)", {0xF6, 0x12, 0x01}, 3, -EPROTO},
	};

	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		struct nfcs_dig_isodep_block got;
		int r;

		memset(&got, 0xEE, sizeof(got));
		r = nfcs_dig_isodep_block_parse(cases[k].b, cases[k].len, &got);
		zassert_equal(r, cases[k].ret, "%s: %d", cases[k].what, r);
		if (r != 0) {
			continue;
		}
		zassert_equal(got.kind, cases[k].kind, "%s: kind", cases[k].what);
		zassert_equal(got.inf_len, cases[k].inf_len, "%s: inf_len %u", cases[k].what,
			      (unsigned int)got.inf_len);
		if (cases[k].inf_len != 0) {
			zassert_equal_ptr(got.inf, &cases[k].b[cases[k].inf_off], "%s: INF",
					  cases[k].what);
		}
		if (cases[k].kind == NFCS_DIG_ISODEP_S_WTX) {
			zassert_equal(got.wtxm, 5, "%s: WTXM", cases[k].what);
		}
	}
}
