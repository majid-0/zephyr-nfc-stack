/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9, 1.11, 6.3, 6.4, 6.6 to
 *          6.10 and 12.4; NFC Forum Activity 2.3 (2023-02-03) sections 9.2.3 and 9.3.4;
 *          ST DS12484 Rev 8 and DS13541 Rev 11 Table 68
 */

/*
 * The functions of digital_nfca.h, activity_nfca.h and digital_t2t.h called
 * directly on the emulated chip, resumed, set up and with its field on, as
 * their headers require. Answers are scripted on the chip
 * (st25r3916_emul_answer_push()) so that each code a header lists can be
 * produced exactly.
 */

#include <string.h>

#include "common.h"

ZTEST_SUITE(digital_direct, NULL, NULL, test_before_any, test_after, NULL);

static atomic_t no_cancel = ATOMIC_INIT(0);
static atomic_t cancelled = ATOMIC_INIT(1);

/* Script one answer, starting on time after either last bit (Digital 2.3 Table 22). */
static void script(const uint8_t *data, size_t len, uint8_t last_bits, uint32_t flags)
{
	const struct st25r3916_emul_answer a = {
		.delay_fc = DOC_FDT_LISTEN_1,
		.data = data,
		.len = len,
		.last_bits = last_bits,
		.flags = flags,
	};

	zassert_ok(st25r3916_emul_answer_push(test_emul, &a));
}

#define SCRIPT(lb, fl, ...)                                                                        \
	script((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}), lb, fl)

/* Script an answer with its CRC_A appended, as the FIFO holds it (DS12484 2.2.13). */
static void script_crc(const uint8_t *payload, size_t len, uint32_t flags)
{
	static uint8_t buf[ST25R3916_EMUL_ANSWER_MAX_LEN];
	uint16_t crc = nfca_card_crc_a(payload, len);

	memcpy(buf, payload, len);
	buf[len] = crc & 0xFF;
	buf[len + 1] = crc >> 8;
	script(buf, len + 2, 0, flags);
}

static uint32_t rf_count(void)
{
	return st25r3916_emul_rf_frame_count(test_emul);
}

/* CRC_A check values. */
ZTEST(digital_direct, test_crc_a_check_values)
{
	/*
	 * "123456789" gives BF05h: the check value of CRC-16/ISO-IEC-14443-3-A
	 * in the CRC catalogue that Zephyr's include/zephyr/sys/crc.h cites for
	 * crc16_ccitt(), whose parameters (poly 1021h reflected, init 6363h, no
	 * final XOR) are those Digital 2.3 Req 6.4.1.3 gives.
	 */
	zassert_equal(nfcs_dig_nfca_crc_a((const uint8_t *)"123456789", 9), 0xBF05);
	/* 00h 00h gives 1EA0h: computed with Zephyr's crc16_ccitt(), not taken from a document. */
	zassert_equal(nfcs_dig_nfca_crc_a((const uint8_t[]){0x00, 0x00}, 2), 0x1EA0);
}

/* SENS_RES byte 1, b5 to b1 (Digital 2.3 Table 10): the mask has the five bits. */
ZTEST(digital_direct, test_sens_res_sdd_mask)
{
	zassert_equal(NFCS_DIG_NFCA_SENS_RES_SDD, 0x1F);
	zassert_equal(NFCS_DIG_NFCA_SENS_RES_CONF, 0x0F, "byte 2 b4 to b1 (Table 11)");
	zassert_equal(NFCS_DIG_NFCA_SENS_RES_CONF_1100, 0x0C, "1100b (Req 6.6.3.9)");
}

/*
 * nfcs_dig_nfca_sens_req(): two whole bytes passing Req 6.6.3.9 are 0; a long
 * answer (the chip's -EMSGSIZE) or a short one is -EPROTO; a partial last
 * byte or a damaged answer is -EBADMSG; no answer -ETIMEDOUT; Req 6.6.3.9
 * failing -EPROTO; a cancel -ECANCELED with nothing sent. Out parameters
 * only on 0.
 */
ZTEST(digital_direct, test_sens_req_codes)
{
	uint8_t res[2];

	test_chip_up();
	SCRIPT(0, 0, 0x01, 0x00);
	zassert_ok(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res));
	zassert_mem_equal(res, ((uint8_t[]){0x01, 0x00}), 2);

	SCRIPT(0, 0, 0x01, 0x00, 0x00);
	res[0] = 0xEE;
	zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res), -EPROTO,
		      "three bytes");
	zassert_equal(res[0], 0xEE, "out parameter written on an error");
	SCRIPT(0, 0, 0x01);
	zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, true, res), -EPROTO,
		      "one byte");
	SCRIPT(3, 0, 0x01, 0x05);
	zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res), -EBADMSG,
		      "a partial last byte");
	SCRIPT(0, ST25R3916_EMUL_ANSWER_PARITY_ERROR, 0x01, 0x00);
	zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res), -EBADMSG);
	SCRIPT(0, 0, 0x00, 0x00);
	zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res), -EPROTO,
		      "b5 to b1 00000b without 1100b (Req 6.6.3.9)");
	zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res), -ETIMEDOUT);
	{
		uint32_t n = rf_count();

		zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &cancelled, false, res),
			      -ECANCELED);
		zassert_equal(rf_count(), n, "a frame was sent");
	}
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_REQA, 0, 1);
	zassert_equal(nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res), -EIO);
}

/*
 * Digital 2.3 Reqs 6.6.3.5 and 6.6.3.9: of all SENS_RES values, RFU ones
 * included, only those with b5 to b1 of byte 1 at 00000b and b4 to b1 of
 * byte 2 other than 1100b are refused, as a Syntax Error (-EPROTO); every
 * other value is 0 with the bytes as received. Every code of byte 1 b5 to b1
 * (bit frame SDD with one bit or none set, RFU, Table 10) with byte 2 b4 to
 * b1 at 0h, 5h, Ch and Fh (Table 11), and for the codes 00000b and 00001b
 * every value of byte 2 b4 to b1; RFU bits set in turn elsewhere (b8 b7 =
 * 11b, b6, byte 2 b8 to b5). Under Digital 1.0 a code with one bit set and
 * 1100b was refused too; 2.3 dropped that direction.
 */
static void sens_res_value(uint8_t sdd, uint8_t conf)
{
	static const uint8_t rfu1[] = {0x00, 0x20, 0xC0, 0xE0};
	uint8_t b1 = rfu1[(sdd + conf) % 4] | sdd;
	uint8_t b2 = (((sdd + conf) % 2) != 0 ? 0xF0 : 0x00) | conf;
	bool refused = sdd == 0 && conf != 0x0C;
	uint8_t res[2] = {0xEE, 0xEE};
	int ret;

	script((const uint8_t[]){b1, b2}, 2, 0, 0);
	ret = nfcs_dig_nfca_sens_req(test_chip, &no_cancel, (sdd % 2) != 0, res);
	if (refused) {
		zassert_equal(ret, -EPROTO, "SENS_RES %02x %02x: %d", b1, b2, ret);
	} else {
		zassert_ok(ret, "SENS_RES %02x %02x: %d", b1, b2, ret);
		zassert_mem_equal(res, ((uint8_t[]){b1, b2}), 2);
	}
}

ZTEST(digital_direct, test_sens_res_values)
{
	static const uint8_t confs[] = {0x0, 0x5, 0xC, 0xF};

	test_chip_up();
	for (uint8_t sdd = 0; sdd < 32; sdd++) {
		for (size_t c = 0; c < ARRAY_SIZE(confs); c++) {
			sens_res_value(sdd, confs[c]);
		}
	}
	for (uint8_t conf = 0; conf < 16; conf++) {
		sens_res_value(0x00, conf);
		sens_res_value(0x01, conf);
	}
}

/*
 * nfcs_act_nfca_detect() (Activity 2.3 Reqs 9.2.3.18 to 9.2.3.20, Symbols 17
 * to 19): any Response to the SENS_REQ is found (0) and is followed by one
 * SLP_REQ: a valid SENS_RES of each kind of Digital 2.3 Table 10 (bit frame
 * SDD with one bit or none set, an RFU code), one Req 6.6.3.9 refuses, one of
 * a single byte, and one with collisions (Req 9.2.3.19). No Response is
 * -ETIMEDOUT with no SLP_REQ; the chip failing on either frame -EIO; a cancel
 * -ECANCELED with nothing sent.
 */
ZTEST(digital_direct, test_detect_codes)
{
	static const uint8_t answers[][2] = {
		{0x01, 0x00}, {0x02, 0x00}, {0x04, 0x00},        {0x08, 0x00},
		{0x10, 0x00}, {0x00, 0x0C}, {0x01, 0x0C},        {0x03, 0x00},
		{0x1F, 0x00}, {0x00, 0x00}, {0xF0 | 0x04, 0xF5},
	};
	static const enum test_cmd found[] = {TEST_CMD_SENS_REQ, TEST_CMD_SLP_REQ};
	uint32_t mark;
	uint32_t n;

	test_chip_up();
	for (size_t i = 0; i < ARRAY_SIZE(answers); i++) {
		mark = test_air_count();
		script(answers[i], 2, 0, 0);
		zassert_ok(nfcs_act_nfca_detect(test_chip, &no_cancel), "SENS_RES %02x %02x",
			   answers[i][0], answers[i][1]);
		test_expect_frames(mark, found, ARRAY_SIZE(found));
	}
	mark = test_air_count();
	SCRIPT(0, 0, 0x01);
	zassert_ok(nfcs_act_nfca_detect(test_chip, &no_cancel), "a SENS_RES of one byte");
	test_expect_frames(mark, found, ARRAY_SIZE(found));
	mark = test_air_count();
	SCRIPT(0, ST25R3916_EMUL_ANSWER_COLLISION, 0x01, 0x00);
	zassert_ok(nfcs_act_nfca_detect(test_chip, &no_cancel), "a damaged SENS_RES is found");
	test_expect_frames(mark, found, ARRAY_SIZE(found));

	mark = test_air_count();
	zassert_equal(nfcs_act_nfca_detect(test_chip, &no_cancel), -ETIMEDOUT);
	test_expect_frames(mark, found, 1);
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_REQA, 0, 1);
	zassert_equal(nfcs_act_nfca_detect(test_chip, &no_cancel), -EIO);
	SCRIPT(0, 0, 0x01, 0x00);
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(nfcs_act_nfca_detect(test_chip, &no_cancel), -EIO, "the SLP_REQ failed");
	n = rf_count();
	zassert_equal(nfcs_act_nfca_detect(test_chip, &cancelled), -ECANCELED);
	zassert_equal(rf_count(), n, "a frame was sent");
}

/*
 * nfcs_act_nfca_resolve() when nothing answers its ALL_REQ (Activity 2.3
 * Reqs 9.3.4.1 and 9.3.4.2, Symbols 0 and 1): one ALL_REQ, nothing more, no
 * device, and complete (INT_COLL_PEND 0).
 */
ZTEST(digital_direct, test_resolve_no_answer)
{
	static const enum test_cmd all_req[] = {TEST_CMD_ALL_REQ};
	struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	uint8_t count = 0xEE;
	bool complete = false;

	test_chip_up();
	zassert_ok(nfcs_act_nfca_resolve(test_chip, &no_cancel, devs, &count, &complete));
	zassert_equal(count, 0);
	zassert_true(complete, "INT_COLL_PEND not 0 after no answer to ALL_REQ");
	test_expect_frames(0, all_req, ARRAY_SIZE(all_req));
}

/*
 * After SLP_REQ the next command starts no earlier than FDT_A,PP,SLP_REQ,MIN
 * = 1.1 ms after the end of the SLP_REQ (Digital 2.3 Req 6.10.2.1, Table 109),
 * measured on the emulated air: nfcs_dig_nfca_slp_req() followed at once by
 * each of the commands of digital_nfca.h, and nfcs_act_nfca_sleep() followed
 * by a SENS_REQ.
 */
ZTEST(digital_direct, test_slp_req_then_next_command)
{
	static const uint8_t cln[4] = {0x12, 0x34, 0x56, 0x78};
	struct nfcs_act_nfca_device dev = {.nfcid1 = {0x12, 0x34, 0x56, 0x78}, .nfcid1_len = 4};
	uint8_t res[2];
	uint8_t c[4] = {0};
	uint8_t bits = 0;
	uint8_t sel;

	test_chip_up();
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel));
	(void)nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel));
	(void)nfcs_dig_nfca_sens_req(test_chip, &no_cancel, true, res);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel));
	(void)nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 1, c, &bits);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel));
	(void)nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 1, cln, &sel);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel));
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel));
	zassert_ok(nfcs_act_nfca_sleep(test_chip, &no_cancel, &dev));
	zassert_true(dev.asleep, "asleep not set (Activity 2.3 Req 9.6.6.2)");
	(void)nfcs_dig_nfca_sens_req(test_chip, &no_cancel, false, res);
	zassert_equal(test_check_slp_req_gaps(0), 7, "a SLP_REQ without a frame after it");
}

/*
 * nfcs_dig_nfca_sdd_req(): argument checks (-EINVAL, nothing sent), a whole
 * SDD_RES 0 with 32 bits, a wrong BCC -EBADMSG (Req 6.7.2.10), an answer
 * longer than 40 bits (the chip's -EMSGSIZE) or shorter -EPROTO, none
 * -ETIMEDOUT, the chip failing -EIO.
 */
ZTEST(digital_direct, test_sdd_req_codes)
{
	static const uint8_t res[] = {0x12, 0x34, 0x56, 0x78, 0x12 ^ 0x34 ^ 0x56 ^ 0x78};
	uint8_t cln[4] = {0};
	uint8_t bits;
	uint32_t n;

	test_chip_up();
	n = rf_count();
	bits = 0;
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 0, cln, &bits), -EINVAL);
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 4, cln, &bits), -EINVAL);
	bits = 33;
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 1, cln, &bits), -EINVAL);
	zassert_equal(rf_count(), n, "a frame was sent");

	for (uint8_t level = 1; level <= 3; level++) {
		bits = 0;
		script(res, 5, 0, 0);
		zassert_ok(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, level, cln, &bits));
		zassert_equal(bits, 32);
		zassert_mem_equal(cln, res, 4);
	}
	bits = 0;
	SCRIPT(0, 0, 0x12, 0x34, 0x56, 0x78, 0x00);
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 1, cln, &bits), -EBADMSG,
		      "wrong BCC");
	bits = 0;
	SCRIPT(0, 0, 0x12, 0x34, 0x56, 0x78, 0x08, 0x00);
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 1, cln, &bits), -EPROTO,
		      "six bytes");
	bits = 0;
	SCRIPT(0, 0, 0x12, 0x34, 0x56, 0x78);
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 1, cln, &bits), -EPROTO,
		      "four bytes");
	bits = 0;
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 1, cln, &bits), -ETIMEDOUT);
	bits = 0;
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 1);
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &no_cancel, 1, cln, &bits), -EIO);
	zassert_equal(nfcs_dig_nfca_sdd_req(test_chip, &cancelled, 1, cln, &bits), -ECANCELED);
}

/*
 * nfcs_dig_nfca_sel_req(): level checks (-EINVAL), a SEL_RES with its CRC_A
 * 0, an answer longer than one byte (the chip's -EMSGSIZE) -EPROTO, only a
 * CRC_A or a wrong CRC_A -EBADMSG, none -ETIMEDOUT, the chip failing -EIO.
 */
ZTEST(digital_direct, test_sel_req_codes)
{
	static const uint8_t cln[4] = {0x12, 0x34, 0x56, 0x78};
	uint8_t res = 0xEE;
	uint32_t n;

	test_chip_up();
	n = rf_count();
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 0, cln, &res), -EINVAL);
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 4, cln, &res), -EINVAL);
	zassert_equal(rf_count(), n, "a frame was sent");

	script_crc((const uint8_t[]){0x00}, 1, 0);
	zassert_ok(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 2, cln, &res));
	zassert_equal(res, 0x00);
	res = 0xEE;
	script_crc((const uint8_t[]){0x00, 0x00}, 2, 0);
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 1, cln, &res), -EPROTO,
		      "two bytes and CRC_A");
	zassert_equal(res, 0xEE, "out parameter written on an error");
	script_crc((const uint8_t[]){0x00}, 0, 0);
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 1, cln, &res), -EBADMSG,
		      "only a CRC_A");
	SCRIPT(0, ST25R3916_EMUL_ANSWER_CRC_ERROR, 0x00, 0x00, 0x00);
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 1, cln, &res), -EBADMSG);
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 1, cln, &res), -ETIMEDOUT);
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &no_cancel, 1, cln, &res), -EIO);
	zassert_equal(nfcs_dig_nfca_sel_req(test_chip, &cancelled, 1, cln, &res), -ECANCELED);
}

/*
 * nfcs_dig_nfca_slp_req(): whatever comes back counts as sent, 0: nothing,
 * a clean byte, a damaged answer, an answer longer than the FIFO (Digital
 * 2.3 Req 6.9.2.1); only the chip failing is -EIO, a cancel -ECANCELED.
 */
ZTEST(digital_direct, test_slp_req_answers)
{
	static uint8_t big[ST25R3916_FIFO_SIZE + 4];

	test_chip_up();
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel), "no answer");
	SCRIPT(0, 0, 0x42);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel), "a clean answer");
	SCRIPT(0, ST25R3916_EMUL_ANSWER_PARITY_ERROR | ST25R3916_EMUL_ANSWER_CRC_ERROR, 0x42, 0x43);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel), "a damaged answer");
	SCRIPT(0, 0, 1, 2, 3, 4, 5, 6);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel), "an answer of six bytes");
	script(big, sizeof(big), 0, 0);
	zassert_ok(nfcs_dig_nfca_slp_req(test_chip, &no_cancel), "longer than the FIFO");
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(nfcs_dig_nfca_slp_req(test_chip, &no_cancel), -EIO);
	zassert_equal(nfcs_dig_nfca_slp_req(test_chip, &cancelled), -ECANCELED);
}

/*
 * nfcs_dig_nfca_frame(): the chip's -EINVAL for a malformed frame is -EIO,
 * a bus error of any code is -EIO, the chip's -EMSGSIZE passes up.
 */
ZTEST(digital_direct, test_frame_codes)
{
	static const uint8_t tx[] = {0x30, 0x00};
	uint8_t rx[4];
	struct st25r3916_nfca_frame f = {
		.kind = ST25R3916_NFCA_TX_DATA,
		.tx = tx,
		.tx_len = sizeof(tx),
		.no_response_fc = 13560,
		.mask_rx_fc = 1024,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	uint32_t n;

	test_chip_up();
	n = rf_count();
	f.no_response_fc = 0;
	zassert_equal(nfcs_dig_nfca_frame(test_chip, &no_cancel, &f), -EIO, "chip -EINVAL");
	zassert_equal(rf_count(), n);
	f.no_response_fc = 13560;
	st25r3916_emul_fail(test_emul, 0, 1, -ENXIO);
	zassert_equal(nfcs_dig_nfca_frame(test_chip, &no_cancel, &f), -EIO, "a bus error");
	st25r3916_emul_fail(test_emul, 0, 0, 0);
	SCRIPT(0, 0, 1, 2, 3, 4, 5, 6);
	zassert_equal(nfcs_dig_nfca_frame(test_chip, &no_cancel, &f), -EMSGSIZE);
	SCRIPT(0, 0, 1, 2);
	zassert_ok(nfcs_dig_nfca_frame(test_chip, &no_cancel, &f));
	zassert_equal(f.rx_len, 2);
	zassert_equal(nfcs_dig_nfca_frame(test_chip, &cancelled, &f), -ECANCELED);
}

/*
 * The end of the answer with a collision: the bits before the collided one
 * must all be in it, counting a partial last byte by rx_last_bits from bit 0
 * (the chip header) and the split offset of rx[0] (digital_nfca.h,
 * nfcs_dig_nfca_sdd_res()); one bit short is a position past the bits
 * received, damage on air (DS12484 and DS13541 Table 68), -EBADMSG. sent
 * above 32 is -EINVAL with and without a collision.
 */
ZTEST(digital_direct, test_sdd_res_end_of_answer)
{
	uint8_t rx[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
	uint8_t sdd[5];
	uint8_t known;
	struct st25r3916_nfca_frame f = {.rx = rx, .rx_cap = 5};

	/* sent 0, collision at CLn bit 12: bits 0 to 11 needed, one byte and 4 bits. */
	f.collision = true;
	f.collision_bytes = (16 + 12) / 8;
	f.collision_bits = (16 + 12) % 8;
	f.rx_len = 2;
	f.rx_last_bits = 4;
	zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 0, &f, &known));
	zassert_equal(known, 12);
	f.rx_last_bits = 3;
	zassert_equal(nfcs_dig_nfca_sdd_res(sdd, 0, &f, &known), -EBADMSG, "one bit short");

	/* sent 5, collision at CLn bit 10: rx[0] holds bits 5 to 7, rx[1] bits 8 and 9. */
	f.collision_bytes = (16 + 10) / 8;
	f.collision_bits = (16 + 10) % 8;
	f.rx_len = 2;
	f.rx_last_bits = 2;
	zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 5, &f, &known));
	zassert_equal(known, 10);
	f.rx_last_bits = 1;
	zassert_equal(nfcs_dig_nfca_sdd_res(sdd, 5, &f, &known), -EBADMSG, "one bit short");

	/* A partial first byte: sent 2, answer ending inside rx[0] at bit 7 (rx_last_bits 7). */
	f.collision_bytes = (16 + 7) / 8;
	f.collision_bits = (16 + 7) % 8;
	f.rx_len = 1;
	f.rx_last_bits = 7;
	zassert_ok(nfcs_dig_nfca_sdd_res(sdd, 2, &f, &known));
	zassert_equal(known, 7);
	f.rx_last_bits = 6;
	zassert_equal(nfcs_dig_nfca_sdd_res(sdd, 2, &f, &known), -EBADMSG);

	f.collision = false;
	f.rx_len = 1;
	f.rx_last_bits = 0;
	for (uint8_t sent = 33; sent <= 40; sent++) {
		zassert_equal(nfcs_dig_nfca_sdd_res(sdd, sent, &f, &known), -EINVAL, "sent %u",
			      sent);
	}
}

/*
 * nfcs_dig_t2t_exchange(): the answer room is buf_size (step 2): an answer
 * that fills it exactly is taken, one byte more is -EMSGSIZE. With
 * NFCS_XFER_NO_RX a cancel is -ECANCELED with nothing sent and the chip
 * failing is -EIO (step 3: every outcome but those two is 0). @p cut is
 * false in each: a READ with 100 ms, more than its wait, and NFCS_XFER_NO_RX
 * (step 1). It is set to true before each call, so a call that leaves it
 * alone fails.
 */
ZTEST(digital_direct, test_t2t_direct)
{
	static const uint8_t read[] = {NFCS_DIG_T2T_READ, 0};
	static uint8_t payload[16];
	uint8_t buf[18];
	uint8_t rx[16];
	struct nfcs_xfer x = {
		.tx = read, .tx_len = 2, .rx = rx, .rx_cap = 16, .timeout = K_MSEC(100)};
	bool cut;
	uint32_t n;

	test_chip_up();
	script_crc(payload, 16, 0);
	cut = true;
	zassert_ok(nfcs_dig_t2t_exchange(test_chip, &no_cancel, &x, buf, 18, &cut),
		   "18 bytes in 18");
	zassert_equal(x.rx_len, 16);
	zassert_false(cut);
	script_crc(payload, 16, 0);
	cut = true;
	zassert_equal(nfcs_dig_t2t_exchange(test_chip, &no_cancel, &x, buf, 17, &cut), -EMSGSIZE);
	zassert_false(cut);

	x.flags = NFCS_XFER_NO_RX;
	x.rx = NULL;
	x.rx_cap = 0;
	n = rf_count();
	cut = true;
	zassert_equal(nfcs_dig_t2t_exchange(test_chip, &cancelled, &x, buf, 18, &cut), -ECANCELED);
	zassert_equal(rf_count(), n, "a frame was sent");
	zassert_false(cut, "not written on -ECANCELED");
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	cut = true;
	zassert_equal(nfcs_dig_t2t_exchange(test_chip, &no_cancel, &x, buf, 18, &cut), -EIO);
	zassert_false(cut, "not written on -EIO");
}

/* One nfcs_dig_t2t_exchange() with @p timeout; *cut is first set to !@p want, then checked. */
static int t2t_cut_call(struct nfcs_xfer *x, const atomic_t *cancel, k_timeout_t timeout, bool want,
			uint32_t *mark)
{
	uint8_t buf[32];
	bool cut = !want;
	int ret;

	x->timeout = timeout;
	*mark = test_air_count();
	ret = nfcs_dig_t2t_exchange(test_chip, cancel, x, buf, sizeof(buf), &cut);
	zassert_equal(cut, want, "command %02x, flags %x, returned %d: cut %d", x->tx[0], x->flags,
		      ret, cut);

	return ret;
}

/*
 * nfcs_dig_t2t_exchange(), step 1: *cut is true exactly when the command is
 * READ, WRITE or SECTOR SELECT packet 1, NFCS_XFER_NO_RX is clear and T, the
 * time left of the timeout measured once (never below it, at most one tick
 * above it), is shorter than the wait W of the command (FDT_T2T,x,MAX +
 * Delta T_POLL less the margin, Digital 1.0 Req 9.9.1.3); false in every
 * other case, and written on every return. With n the least whole ticks not
 * below W, a timeout of n ticks is never cut: the wait handed to the chip is
 * W. One of n - 2 ticks (T at most n - 1 ticks, below W) always is, whether
 * the card answers or not: the wait is below W, and the retry of a damaged
 * READ (step 4) waits as long. n - 2 is left out when it is below one tick.
 * Any other command and NFCS_XFER_NO_RX are never cut, however short the
 * timeout; a cancel does not change the decision. Catches a cut that is not
 * reported, one reported for a full wait or for a command that has no wait
 * of its own, and a decision taken from the outcome.
 */
ZTEST(digital_direct, test_t2t_cut)
{
	static const uint8_t read[] = {NFCS_DIG_T2T_READ, 0};
	static const uint8_t write[] = {NFCS_DIG_T2T_WRITE, 4, 1, 2, 3, 4};
	static const uint8_t ss1[] = {NFCS_DIG_T2T_SECTOR_SELECT, NFCS_DIG_T2T_SECTOR_SELECT_2};
	static const uint8_t other[] = {0x60};
	static const struct {
		const uint8_t *cmd;
		size_t len;
		uint32_t fdt;
	} cmds[] = {
		{read, sizeof(read), DOC_T2T_READ_FC},
		{write, sizeof(write), DOC_T2T_WRITE_FC},
		{ss1, sizeof(ss1), DOC_T2T_SL_FC},
	};
	static uint8_t damaged[18];
	static uint8_t payload[16];
	uint8_t rx[16];
	uint32_t mark;

	test_chip_up();
	for (size_t c = 0; c < ARRAY_SIZE(cmds); c++) {
		uint32_t w = TEST_T2T_WAIT_FC(cmds[c].fdt);
		uint32_t n = TEST_FC_TICKS_CEIL(w);
		struct nfcs_xfer x = {
			.tx = cmds[c].cmd, .tx_len = cmds[c].len, .rx = rx, .rx_cap = sizeof(rx)};

		zassert_equal(t2t_cut_call(&x, &no_cancel, K_TICKS(n), false, &mark), -ETIMEDOUT,
			      "case %u", c);
		zassert_equal(test_air(mark).nrt_fc, test_chip_nrt(w), "case %u", c);
		if (n < 3) {
			TC_PRINT("case %u: W is %u ticks, no cut wait of a whole tick\n", c, n);
			continue;
		}
		zassert_equal(t2t_cut_call(&x, &no_cancel, K_TICKS(n - 2), true, &mark), -ETIMEDOUT,
			      "case %u", c);
		zassert_true(test_air(mark).nrt_fc < test_chip_nrt(w),
			     "case %u: the wait %u was not cut", c, test_air(mark).nrt_fc);
		zassert_equal(t2t_cut_call(&x, &cancelled, K_TICKS(n - 2), true, &mark), -ECANCELED,
			      "case %u", c);
	}

	/* READ, a cut wait: answered, and damaged then unanswered (the retry waits as long). */
	{
		uint32_t w = TEST_T2T_WAIT_FC(DOC_T2T_READ_FC);
		uint32_t n = TEST_FC_TICKS_CEIL(w);
		struct nfcs_xfer x = {.tx = read, .tx_len = 2, .rx = rx, .rx_cap = sizeof(rx)};

		zassert_true(n >= 3, "READ: W below three ticks");
		script_crc(payload, sizeof(payload), 0);
		zassert_ok(t2t_cut_call(&x, &no_cancel, K_TICKS(n - 2), true, &mark));
		script(damaged, sizeof(damaged), 0, ST25R3916_EMUL_ANSWER_PARITY_ERROR);
		zassert_equal(t2t_cut_call(&x, &no_cancel, K_TICKS(n - 2), true, &mark),
			      -ETIMEDOUT);
		zassert_equal(test_air_count() - mark, 2, "the READ was not sent again");
		zassert_equal(test_air(mark + 1).nrt_fc, test_air(mark).nrt_fc);
		zassert_true(test_air(mark).nrt_fc < test_chip_nrt(w));
	}

	/* Any other command, and NFCS_XFER_NO_RX, with one tick: never cut. */
	{
		struct nfcs_xfer x = {.tx = other, .tx_len = 1, .rx = rx, .rx_cap = sizeof(rx)};

		zassert_equal(t2t_cut_call(&x, &no_cancel, K_TICKS(1), false, &mark), -ETIMEDOUT);
		x.tx = read;
		x.tx_len = 2;
		x.flags = NFCS_XFER_NO_RX;
		x.rx = NULL;
		x.rx_cap = 0;
		zassert_ok(t2t_cut_call(&x, &no_cancel, K_TICKS(1), false, &mark));
		zassert_equal(test_air(mark).nrt_fc, test_chip_nrt(NFCS_DIG_T2T_NO_RX_FC));
	}
}

/* A READ that must give -EPROTO and leave @p x and its buffer as they were. */
static void read_proto_untouched(struct nfcs_xfer *x, const char *what)
{
	uint8_t buf[32];
	bool cut;

	memset(x->rx, 0xA5, x->rx_cap);
	x->rx_len = 0x5A;
	x->rx_last_bits = 0x5A;
	zassert_equal(nfcs_dig_t2t_exchange(test_chip, &no_cancel, x, buf, sizeof(buf), &cut),
		      -EPROTO, "%s", what);
	for (size_t i = 0; i < x->rx_cap; i++) {
		zassert_equal(x->rx[i], 0xA5, "%s: byte %u of the caller's buffer written", what,
			      i);
	}
	zassert_equal(x->rx_len, 0x5A, "%s: rx_len written", what);
	zassert_equal(x->rx_last_bits, 0x5A, "%s: rx_last_bits written", what);
}

/*
 * A READ answered by a 4-bit ACK or NACK, or by 15 or 17 bytes with
 * a correct CRC_A, is -EPROTO (step 3; a READ is answered by 16 bytes or a
 * NACK, Type 2 Tag Operation 1.1 Table 3), and nothing reaches the caller's
 * buffer or the out fields, which are written only on 0 (@p xfer). The
 * buffer has room for every one of these answers, so a copy made before the
 * check would show. Catches a copy made before the answer is judged.
 */
ZTEST(digital_direct, test_t2t_read_proto_untouched)
{
	static const uint8_t read[] = {NFCS_DIG_T2T_READ, 0};
	static uint8_t bytes[17];
	uint8_t rx[24];
	struct nfcs_xfer x = {
		.tx = read, .tx_len = 2, .rx = rx, .rx_cap = sizeof(rx), .timeout = K_MSEC(100)};

	test_chip_up();
	memset(bytes, 0x3C, sizeof(bytes));
	SCRIPT(4, 0, 0x0A);
	read_proto_untouched(&x, "ACK");
	SCRIPT(4, 0, 0x00);
	read_proto_untouched(&x, "NACK");
	script_crc(bytes, 15, 0);
	read_proto_untouched(&x, "15 bytes");
	script_crc(bytes, 17, 0);
	read_proto_untouched(&x, "17 bytes");
}
