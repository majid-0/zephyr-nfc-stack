/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 3.1, 6.3, 6.4, 6.7, 6.8, 6.10 and
 *          B.2 (Table 109); NFC Forum Activity 2.3 (2023-02-03) Appendix C (Table 26);
 *          ST25R3916 public header (collision count and split-byte assumptions); ST DS12484 Rev 8
 *          Tables 48 and 68; DS13541 Rev 11 Table 68
 */

/*
 * The functions of digital_nfca.h and digital_backend.h that touch no chip:
 * CRC_A, the collision-count conversion, the split-byte join, the SEL_RES
 * tests and the sleep list.
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_pure, NULL, NULL, test_before_any, test_after, NULL);

/*
 * CRC_A against the card model's own computation (preset 6363h, no final
 * inversion, Digital 2.3 Req 6.4.1.3; the shared polynomial assumption of
 * digital_nfca.h), and the residue property: over a payload and its CRC_A,
 * low byte first, the register ends at 0.
 */
DTEST(digital_pure, test_crc_a)
{
	uint8_t buf[40] = {0};

	zassert_equal(nfcs_dig_nfca_crc_a(buf, 0), NFCS_DIG_NFCA_CRC_A_PRESET);
	for (size_t len = 1; len <= 32; len++) {
		uint16_t crc;

		for (size_t i = 0; i < len; i++) {
			buf[i] = (uint8_t)(len * 53 + i * 29 + 7);
		}
		crc = nfcs_dig_nfca_crc_a(buf, len);
		zassert_equal(crc, nfca_card_crc_a(buf, len), "len %u", len);
		buf[len] = crc & 0xFF;
		buf[len + 1] = crc >> 8;
		zassert_equal(nfcs_dig_nfca_crc_a(buf, len + 2), 0, "len %u", len);
	}
}

/*
 * SEL_PAR, Digital 2.3 Tables 14 and 15: 20h with no data bit; at most 48
 * bits in an SDD_REQ, 60h (Reqs 6.3.4.2, 6.7.1.5).
 */
DTEST(digital_pure, test_sel_par_and_constants)
{
	zassert_equal(NFCS_DIG_NFCA_SEL_PAR(16), 0x20);
	zassert_equal(NFCS_DIG_NFCA_SEL_PAR(16 + 14), 0x36, "Digital 2.3 Figure 7's SEL_PAR 36h");
	zassert_equal(NFCS_DIG_NFCA_SEL_PAR(48), 0x60);
	/* FDT_A,POLL,MIN 6780 fc, 500 us (Digital 2.3 Table 109). */
	zassert_equal(NFCS_DIG_NFCA_FDT_POLL_MIN_FC, 6780);
	zassert_equal(NFCS_DIG_NFCA_FDT_POLL_MIN_US, DOC_FDT_POLL_US);
	/* bd 128 fc; FDT_A,LISTEN,MIN 1172 and 1236 fc (Digital 2.3 section 3.1, Tables 22, 23). */
	zassert_equal(NFCS_DIG_NFCA_BD_FC, DOC_BD_FC);
	zassert_equal(NFCS_DIG_NFCA_FDT_LISTEN_FC(0), 1172);
	zassert_equal(NFCS_DIG_NFCA_FDT_LISTEN_FC(1), 1236);
	/* The least ignore window, FDT_A,LISTEN,MIN - 128/fc (Digital 2.3 Req 6.10.1.5). */
	zassert_equal(NFCS_DIG_NFCA_IGNORE_0_FC, 1172 - 128);
	zassert_equal(NFCS_DIG_NFCA_IGNORE_1_FC, 1236 - 128);
	/*
	 * What goes to the chip, which rounds down to its 64/fc step (st25r3916.h,
	 * mask_rx_fc; ST DS12484 Rev 8 Table 48): at least that window, whole
	 * steps, below FDT_A,LISTEN,MIN, the earliest answer (Tables 19, 20).
	 */
	zassert_equal(ST25R3916_NFCA_MASK_RX_STEP_FC, TEST_MASK_STEP_FC);
	zassert_equal(ST25R3916_NFCA_MASK_RX_FC_MIN, TEST_MASK_MIN_FC);
	zassert_equal(ST25R3916_NFCA_MASK_RX_FC_MAX, TEST_MASK_MAX_FC);
	/*
	 * The mask actually handed to the chip: 768/fc, CHOSEN in digital_nfca.h
	 * (a KNOWN DEPARTURE from Req 4.10.1.6). From the documents: whole steps,
	 * in the chip's range, before an on-time answer under both readings of
	 * where the chip's EoF ends (st25r3916_emul.h). The earliest on-time
	 * answer, without the pause, is the header's 916/fc.
	 */
	zassert_equal(NFCS_DIG_NFCA_MASK_RX_FC, 768, "CHOSEN");
	zassert_equal(NFCS_DIG_NFCA_MASK_RX_FC % TEST_MASK_STEP_FC, 0);
	zassert_true(NFCS_DIG_NFCA_MASK_RX_FC >= TEST_MASK_MIN_FC &&
		     NFCS_DIG_NFCA_MASK_RX_FC <= TEST_MASK_MAX_FC);
	zassert_true(NFCS_DIG_NFCA_MASK_RX_FC < TEST_ON_TIME_EARLIEST_FC);
	zassert_equal(NFCS_DIG_NFCA_ANSWER_EARLIEST_FC,
		      DOC_FDT_LISTEN_0 - TEST_EOF_OFFSET_FC(0, 2, 0));
	/* GT_A and tFIELD_OFF, 5.1 ms (Activity 2.3 Table 26). */
	zassert_equal(NFCS_ACT_GT_A_US, DOC_GT_A_US);
	zassert_equal(NFCS_ACT_FIELD_OFF_US, DOC_FIELD_OFF_US);
	/* SENS_REQ 26h, ALL_REQ 52h, 7 bits (Digital 2.3 Tables 8, 7, section 6.3.2). */
	zassert_equal(NFCS_DIG_NFCA_SENS_REQ, 0x26);
	zassert_equal(NFCS_DIG_NFCA_ALL_REQ, 0x52);
	zassert_equal(NFCS_DIG_NFCA_SHORT_FRAME_BITS, 7);
}

/*
 * nfcs_dig_nfca_last_bit(): the bit before EoF (Digital 2.3 Figure 8). REQA
 * and WUPA end in b7 of 26h and 52h (no parity, section 6.3.2); a split
 * SDD_REQ in its last data bit (section 6.3.4); a whole-byte frame in the
 * odd parity bit of its last byte (Req 6.3.3.1), CRC_A2 when the chip adds
 * CRC_A.
 */
DTEST(digital_pure, test_last_bit)
{
	struct st25r3916_nfca_frame f = {.kind = ST25R3916_NFCA_TX_REQA};
	uint8_t tx[8];

	zassert_equal(nfcs_dig_nfca_last_bit(&f), 0, "26h: b7 is 0");
	f.kind = ST25R3916_NFCA_TX_WUPA;
	zassert_equal(nfcs_dig_nfca_last_bit(&f), 1, "52h: b7 is 1");

	/* Split SDD_REQ: 93h, 25h and 5 bits; the 5th bit decides. */
	f = (struct st25r3916_nfca_frame){.kind = ST25R3916_NFCA_TX_DATA,
					  .flags = ST25R3916_NFCA_ANTICOLLISION,
					  .tx = tx,
					  .tx_len = 3,
					  .tx_last_bits = 5};
	tx[0] = 0x93;
	tx[1] = 0x25;
	tx[2] = 0x10;
	zassert_equal(nfcs_dig_nfca_last_bit(&f), 1);
	tx[2] = 0xEF;
	zassert_equal(nfcs_dig_nfca_last_bit(&f), 0, "bits above the 5th are not sent");

	/* Whole bytes, no CRC: the parity bit of the last byte, 1 for an even count of 1s. */
	f = (struct st25r3916_nfca_frame){.kind = ST25R3916_NFCA_TX_DATA, .tx = tx, .tx_len = 2};
	tx[0] = 0x93;
	tx[1] = 0x20;
	zassert_equal(nfcs_dig_nfca_last_bit(&f), 0, "20h has one 1: parity 0");
	tx[1] = 0x30;
	zassert_equal(nfcs_dig_nfca_last_bit(&f), 1, "30h has two: parity 1");
	tx[1] = 0x01;
	zassert_equal(nfcs_dig_nfca_last_bit(&f), 0, "b8 of 01h is 0, its parity too");

	/* With CRC_A added by the chip: the parity bit of CRC_A2. */
	for (uint8_t v = 0; v < 64; v++) {
		uint16_t crc;

		tx[0] = 0x30;
		tx[1] = v;
		f = (struct st25r3916_nfca_frame){.kind = ST25R3916_NFCA_TX_DATA,
						  .flags = ST25R3916_NFCA_TX_CRC,
						  .tx = tx,
						  .tx_len = 2};
		crc = nfca_card_crc_a(tx, 2);
		zassert_equal(nfcs_dig_nfca_last_bit(&f), (POPCOUNT(crc >> 8) % 2) == 0 ? 1 : 0,
			      "READ %02x: CRC_A2 %02x", v, crc >> 8);
	}
}

/* SEL_RES b3 and b7 b6. Digital 2.3 Table 20, Req 6.8.2.3. */
DTEST(digital_pure, test_sel_res)
{
	zassert_true(nfcs_dig_nfca_sel_res_t2t(0x00));
	/* Any value in b8, b5, b4, b2, b1. */
	zassert_true(nfcs_dig_nfca_sel_res_t2t(0x80 | 0x18 | 0x03));
	zassert_false(nfcs_dig_nfca_sel_res_t2t(0x20), "Type 4A");
	zassert_false(nfcs_dig_nfca_sel_res_t2t(0x40), "NFC-DEP");
	zassert_false(nfcs_dig_nfca_sel_res_t2t(0x60));
	zassert_false(nfcs_dig_nfca_sel_res_t2t(0x04), "NFCID1 not complete");
	zassert_false(nfcs_dig_nfca_sel_res_complete(0x04 | 0x20));
	zassert_true(nfcs_dig_nfca_sel_res_complete(0x60));
}

/*
 * The collision position: frame bit p = 8 x collision_bytes + collision_bits,
 * counted from the first bit sent; CLn bits known = p - 16. digital_nfca.h,
 * nfcs_dig_nfca_sdd_collision(). Neither datasheet says where c_byte and
 * c_bit count from nor promises a valid position, and a framing error can be
 * reported as a collision (DS12484 and DS13541 Table 68), so a position that
 * does not fit the 56-bit SDD frame (Digital 2.3 section 6.3.4) or falls in
 * the bits sent is damage on air, -EBADMSG. Only a c_bit above 7, which the
 * chip's 3-bit field cannot hold (Table 68), is -EIO. A position in the BCC
 * (CLn bits 32 to 39) is 0 with all 32 CLn bits known: the BCC is verified
 * only for an answer without collision (Digital 2.3 Reqs 6.7.2.10 and
 * 6.7.2.14), so it is no Transmission Error (activity_nfca.h step 1, CHOSEN;
 * digital_nfca.h, nfcs_dig_nfca_sdd_collision()).
 */
DTEST(digital_pure, test_sdd_collision)
{
	uint8_t known;

	for (uint8_t sent = 0; sent <= 32; sent++) {
		for (unsigned int k = sent; k < 32; k++) {
			unsigned int p = 16 + k;

			known = 0xFF;
			zassert_ok(nfcs_dig_nfca_sdd_collision(sent, p / 8, p % 8, &known));
			zassert_equal(known, k, "sent %u, p %u", sent, p);
		}
		/* In the BCC, CLn bits 32 to 39: every CLn bit known. */
		for (unsigned int k = MAX(sent, 32); k < 40; k++) {
			unsigned int p = 16 + k;

			known = 0xFF;
			zassert_ok(nfcs_dig_nfca_sdd_collision(sent, p / 8, p % 8, &known),
				   "sent %u, k %u", sent, k);
			zassert_equal(known, 32, "sent %u, k %u: known %u", sent, k, known);
		}
		/* Inside the bits sent: Transmission Error. */
		for (unsigned int p = 0; p < 16U + sent; p++) {
			zassert_equal(nfcs_dig_nfca_sdd_collision(sent, p / 8, p % 8, &known),
				      -EBADMSG, "sent %u, p %u", sent, p);
		}
		/* Past the 56-bit SDD frame, up to the highest c_byte and c_bit: the same. */
		for (unsigned int p = 56; p <= 8U * 15U + 7U; p++) {
			zassert_equal(nfcs_dig_nfca_sdd_collision(sent, p / 8, p % 8, &known),
				      -EBADMSG, "sent %u, p %u", sent, p);
		}
	}
	/* collision_bits above 7, which c_bit<2:0> cannot hold: the chip misbehaves. */
	zassert_equal(nfcs_dig_nfca_sdd_collision(0, 3, 8, &known), -EIO);
	zassert_equal(nfcs_dig_nfca_sdd_collision(0, 7, 8, &known), -EIO);
	zassert_equal(nfcs_dig_nfca_sdd_collision(33, 6, 0, &known), -EINVAL);
}

static struct st25r3916_nfca_frame answer_frame(const uint8_t *rx, size_t len, uint8_t last_bits)
{
	struct st25r3916_nfca_frame f = {
		.rx = (uint8_t *)rx,
		.rx_cap = NFCS_DIG_NFCA_SDD_RES_LEN,
		.rx_len = len,
		.rx_last_bits = last_bits,
	};

	return f;
}

static bool bit_of(const uint8_t *b, unsigned int i)
{
	return (b[i / 8] & BIT(i % 8)) != 0;
}

/*
 * The split-byte join without a collision: bits from @p sent come from the
 * answer, rx[0] bits sent % 8 to 7 for a split byte, its lower bits ignored;
 * bits before @p sent untouched. digital_nfca.h, nfcs_dig_nfca_sdd_res().
 */
DTEST(digital_pure, test_sdd_res_join)
{
	static const uint8_t cln[5] = {0xB2, 0x5C, 0x91, 0x3E, 0xB2 ^ 0x5C ^ 0x91 ^ 0x3E};

	for (uint8_t sent = 0; sent <= 32; sent++) {
		uint8_t rx[5] = {0};
		uint8_t sdd[5];
		uint8_t known = 0;
		size_t len = 5 - sent / 8;
		struct st25r3916_nfca_frame f;
		int ret;

		/* The answer as the chip header's assumption lays it out. */
		memcpy(rx, &cln[sent / 8], len);
		if ((sent % 8) != 0) {
			/* Undefined lower bits: the opposite of the true ones. */
			rx[0] = (rx[0] & ~BIT_MASK(sent % 8)) |
				(~cln[sent / 8] & BIT_MASK(sent % 8));
		}
		f = answer_frame(rx, len, 0);
		memset(sdd, 0, sizeof(sdd));
		for (unsigned int i = 0; i < sent; i++) {
			WRITE_BIT(sdd[i / 8], i % 8, bit_of(cln, i));
		}
		zassert_ok(nfcs_dig_nfca_sdd_res(sdd, sent, &f, &known), "sent %u", sent);
		zassert_equal(known, 40);
		zassert_mem_equal(sdd, cln, 5, "sent %u", sent);

		/* Bits before sent are left as they are. */
		memset(sdd, 0, sizeof(sdd));
		zassert_ok(nfcs_dig_nfca_sdd_res(sdd, sent, &f, &known));
		for (unsigned int i = 0; i < sent; i++) {
			zassert_false(bit_of(sdd, i), "sent %u: bit %u written", sent, i);
		}

		/* Not 40 - sent bits: Syntax Error, a Protocol Error (Digital 2.3 Req 6.7.2.12). */
		f = answer_frame(rx, len - 1, 0);
		ret = nfcs_dig_nfca_sdd_res(sdd, sent, &f, &known);
		zassert_equal(ret, -EPROTO, "sent %u, %u bytes: %d", sent, len - 1, ret);
		/* No bit at all, with or without a collision: -EPROTO. */
		f = answer_frame(rx, 0, 0);
		zassert_equal(nfcs_dig_nfca_sdd_res(sdd, sent, &f, &known), -EPROTO);
		/* A collision at the first bit not sent (inside CLn, so not a BCC case). */
		if (sent < 32) {
			f.collision = true;
			f.collision_bytes = (16 + sent) / 8;
			f.collision_bits = (16 + sent) % 8;
			ret = nfcs_dig_nfca_sdd_res(sdd, sent, &f, &known);
			zassert_equal(ret, -EPROTO, "sent %u, empty with a collision: %d", sent,
				      ret);
		}
		f = answer_frame(rx, len, 3);
		zassert_equal(nfcs_dig_nfca_sdd_res(sdd, sent, &f, &known), -EPROTO);
	}
}

/*
 * With a collision: bits sent up to the collided one taken, from it to bit
 * 39 cleared; the position from nfcs_dig_nfca_sdd_collision(). A collision
 * in the BCC: the four CLn bytes taken, the BCC byte cleared, known 32
 * (digital_nfca.h, nfcs_dig_nfca_sdd_collision()), with the answer
 * as the bench showed it (four bytes, the collision at frame byte 6 bit 0)
 * and with all five bytes.
 */
DTEST(digital_pure, test_sdd_res_collision)
{
	static const uint8_t cln[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0x00};
	uint8_t rx[5];
	uint8_t sdd[5];
	uint8_t known;
	struct st25r3916_nfca_frame f;

	/* sent 0, collision at CLn bit 10: frame bit 26. */
	memcpy(rx, cln, 5);
	f = answer_frame(rx, 5, 0);
	f.collision = true;
	f.collision_bytes = 26 / 8;
	f.collision_bits = 26 % 8;
	memset(sdd, 0xAA, sizeof(sdd));
	zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 0, &f, &known));
	zassert_equal(known, 10);
	zassert_mem_equal(sdd, ((uint8_t[]){0xFF, 0x03, 0, 0, 0}), 5);

	/* sent 13, collision at CLn bit 20. */
	memset(sdd, 0, sizeof(sdd));
	sdd[0] = 0x5A;
	sdd[1] = 0x0F & BIT_MASK(5);
	f = answer_frame(rx, 4, 0);
	f.collision = true;
	f.collision_bytes = 36 / 8;
	f.collision_bits = 36 % 8;
	zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 13, &f, &known));
	zassert_equal(known, 20);
	zassert_mem_equal(sdd, ((uint8_t[]){0x5A, 0x0F | 0xE0, 0x0F, 0, 0}), 5);

	/*
	 * The bits before the collision are not all in the answer: a position
	 * past the bits received, damage on air (Table 68), -EBADMSG.
	 */
	f = answer_frame(rx, 1, 0);
	f.collision = true;
	f.collision_bytes = 36 / 8;
	f.collision_bits = 36 % 8;
	zassert_equal(nfcs_dig_nfca_sdd_res(sdd, 0, &f, &known), -EBADMSG);

	/* In the BCC, four bytes received, frame byte 6 bit 0. */
	{
		static const uint8_t four[4] = {0x00, 0x00, 0x00, 0x00};

		f = answer_frame(four, 4, 0);
		f.collision = true;
		f.collision_bytes = 6;
		f.collision_bits = 0;
		memset(sdd, 0xAA, sizeof(sdd));
		known = 0;
		zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 0, &f, &known));
		zassert_equal(known, 32);
		zassert_mem_equal(sdd, ((uint8_t[]){0x00, 0x00, 0x00, 0x00, 0}), 5);
	}
	/*
	 * In the BCC, but fewer than the 32 CLn bits received: the bits before
	 * the collision are not all in the answer, -EBADMSG (digital_nfca.h,
	 * nfcs_dig_nfca_sdd_res()). Three bytes after an SDD_REQ with no data
	 * bit, and two after one with 8; with 8 sent, three bytes are all 32 and
	 * pass. Catches CLn bytes taken that were never received.
	 */
	{
		static const uint8_t four[4] = {0x00, 0x00, 0x00, 0x00};

		f = answer_frame(four, 3, 0);
		f.collision = true;
		f.collision_bytes = 6;
		f.collision_bits = 0;
		zassert_equal(nfcs_dig_nfca_sdd_res(sdd, 0, &f, &known), -EBADMSG);
		f = answer_frame(&four[1], 2, 0);
		f.collision = true;
		f.collision_bytes = 6;
		f.collision_bits = 0;
		memset(sdd, 0, sizeof(sdd));
		sdd[0] = 0x88;
		zassert_equal(nfcs_dig_nfca_sdd_res(sdd, 8, &f, &known), -EBADMSG);
		f = answer_frame(&four[1], 3, 0);
		f.collision = true;
		f.collision_bytes = 6;
		f.collision_bits = 0;
		known = 0;
		zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 8, &f, &known));
		zassert_equal(known, 32);
		zassert_mem_equal(sdd, ((uint8_t[]){0x00, 0x00, 0x00, 0x00, 0}), 5);
	}
	/* In the BCC, five bytes received, frame byte 6 bit 2. */
	f = answer_frame(rx, 5, 0);
	f.collision = true;
	f.collision_bytes = 50 / 8;
	f.collision_bits = 50 % 8;
	memset(sdd, 0xAA, sizeof(sdd));
	known = 0;
	zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 0, &f, &known));
	zassert_equal(known, 32);
	zassert_mem_equal(sdd, ((uint8_t[]){0xFF, 0xFF, 0xFF, 0xFF, 0}), 5);
	/* sent above 32: -EINVAL. */
	zassert_equal(nfcs_dig_nfca_sdd_res(sdd, 33, &f, &known), -EINVAL);
}

static struct nfcs_act_nfca_device dev_of(const uint8_t *id, uint8_t len)
{
	struct nfcs_act_nfca_device d = {.nfcid1_len = len};

	memcpy(d.nfcid1, id, len);

	return d;
}

/* The sleep list: digital_backend.h, nfcs_digital_slept_add() and _poll(). */
DTEST(digital_pure, test_sleep_list)
{
	static struct nfcs_digital_data data;
	struct nfcs_act_nfca_device d[6];

	for (uint8_t i = 0; i < 6; i++) {
		d[i] = dev_of((const uint8_t[]){0x10 + i, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}, 7);
	}

	memset(&data, 0, sizeof(data));
	zassert_equal(nfcs_digital_slept_poll(&data, d, 4, true), 0, "empty list");
	nfcs_digital_slept_add(&data, &d[1]);
	zassert_equal(nfcs_digital_slept_poll(&data, d, 4, false), BIT(1));

	/* Length and bytes both count: the same first four bytes as a single size is not it. */
	{
		struct nfcs_act_nfca_device s = dev_of(d[1].nfcid1, 4);

		zassert_equal(nfcs_digital_slept_poll(&data, &s, 1, false), 0);
	}

	/* An incomplete poll changes nothing; a complete one forgets what it did not see. */
	zassert_equal(nfcs_digital_slept_poll(&data, &d[2], 1, false), 0);
	zassert_equal(nfcs_digital_slept_poll(&data, d, 2, false), BIT(1));
	zassert_equal(nfcs_digital_slept_poll(&data, &d[2], 1, true), 0);
	zassert_equal(nfcs_digital_slept_poll(&data, d, 4, true), 0, "forgotten");

	/* Nothing answered at all: a complete poll with no device forgets all. */
	nfcs_digital_slept_add(&data, &d[0]);
	zassert_equal(nfcs_digital_slept_poll(&data, NULL, 0, true), 0);
	zassert_equal(nfcs_digital_slept_poll(&data, d, 1, false), 0);

	/* A random NFCID1 (single size, 08h) is never remembered (Digital 2.3 Table 17). */
	{
		struct nfcs_act_nfca_device r = dev_of((const uint8_t[]){0x08, 1, 2, 3}, 4);

		nfcs_digital_slept_add(&data, &r);
		zassert_equal(nfcs_digital_slept_poll(&data, &r, 1, false), 0);
		/* 08h starting a 7-byte NFCID1 is not random. */
		r = dev_of((const uint8_t[]){0x08, 1, 2, 3, 4, 5, 6}, 7);
		nfcs_digital_slept_add(&data, &r);
		zassert_equal(nfcs_digital_slept_poll(&data, &r, 1, false), BIT(0));
		zassert_equal(nfcs_digital_slept_poll(&data, NULL, 0, true), 0);
	}

	/*
	 * A full list drops its oldest entry; one already in it is not added
	 * twice: with 0, 1, 2, then 0 again, then 3 and 4, a list that kept a
	 * second 0 would have lost 1, not 0.
	 */
	nfcs_digital_slept_add(&data, &d[0]);
	nfcs_digital_slept_add(&data, &d[1]);
	nfcs_digital_slept_add(&data, &d[2]);
	nfcs_digital_slept_add(&data, &d[0]);
	nfcs_digital_slept_add(&data, &d[3]);
	zassert_equal(nfcs_digital_slept_poll(&data, d, 4, false), 0x0F, "four fit");
	nfcs_digital_slept_add(&data, &d[4]);
	zassert_equal(nfcs_digital_slept_poll(&data, d, 4, false), 0x0E, "oldest dropped");
	zassert_equal(nfcs_digital_slept_poll(&data, &d[1], 4, false), 0x0F, "1 to 4 kept");
}

/*
 * A fixed non-unique NFCID1 (single size, nfcid1_0 = xFh, Digital 2.3 Table
 * 17) is never remembered (digital_backend.h, the sleep list), whatever x;
 * the values next to it are: 08h no (random), x8h for x not 0 (fixed
 * diversified), xEh, F8h (RFU, still a valid NFCID1 by Req 6.7.2.1), and 0Fh
 * starting a double-size NFCID1 are remembered.
 */
DTEST(digital_pure, test_sleep_list_nonunique)
{
	static struct nfcs_digital_data data;
	static const uint8_t kept[] = {0x18, 0x78, 0xE8, 0x0E, 0xFE, 0xF8, 0x00};

	memset(&data, 0, sizeof(data));
	for (unsigned int x = 0; x < 16; x++) {
		struct nfcs_act_nfca_device d =
			dev_of((const uint8_t[]){(uint8_t)((x << 4) | 0x0F), 0x22, 0x33, 0x44}, 4);

		nfcs_digital_slept_add(&data, &d);
		zassert_equal(data.slept_count, 0, "nfcid1_0 %02x remembered", d.nfcid1[0]);
		zassert_equal(nfcs_digital_slept_poll(&data, &d, 1, false), 0);
	}
	for (size_t i = 0; i < ARRAY_SIZE(kept); i++) {
		struct nfcs_act_nfca_device d =
			dev_of((const uint8_t[]){kept[i], 0x22, 0x33, 0x44}, 4);

		memset(&data, 0, sizeof(data));
		nfcs_digital_slept_add(&data, &d);
		zassert_equal(data.slept_count, 1, "nfcid1_0 %02x not remembered", kept[i]);
		zassert_equal(nfcs_digital_slept_poll(&data, &d, 1, false), BIT(0));
	}
	{
		struct nfcs_act_nfca_device d =
			dev_of((const uint8_t[]){0x0F, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}, 7);

		memset(&data, 0, sizeof(data));
		nfcs_digital_slept_add(&data, &d);
		zassert_equal(nfcs_digital_slept_poll(&data, &d, 1, false), BIT(0), "double size");
	}
}
