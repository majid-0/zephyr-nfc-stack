/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 4.1 and 6.1 to 6.7;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3 to 6.10, 12.3, 12.4 and 12.6;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK);
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5 and Appendix D
 */

/*
 * The NFC-A card model of tests/support on its own: its state machine, its
 * answers bit by bit and its faults, against the listen-side requirements.
 * The backend tests rest on this model, so it is checked here first.
 */

#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "nfca_card.h"

/* Digital 2.3 Tables 7, 8, 13, 18, 21; Type 2: T2TOP 1.1 Tables 3 to 5, Digital 1.0 Tables 53, 55.
 */
#define SENS_REQ 0x26
#define ALL_REQ  0x52
#define CL1      0x93
#define CL2      0x95
#define CL3      0x97
#define CT       0x88
#define ACK      0xA
#define NACK     0x0

/* FDT_A,LISTEN,MIN, n = 9: 1236/fc after a last bit 1, 1172/fc after a 0. Digital 2.3 Table 22. */
#define FDT_1 (9 * 128 + 84)
#define FDT_0 (9 * 128 + 20)

static uint8_t memory[2048];

static const struct nfca_card_config cfg4 = {
	.nfcid1 = {0x12, 0x34, 0x56, 0x78},
	.nfcid1_len = 4,
	.sens_res = {0x04, 0x00},
	.sel_res = NFCA_CARD_SEL_RES_T2T,
	.memory = memory,
	.memory_size = 64,
};

static const struct nfca_card_config cfg7 = {
	.nfcid1 = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6},
	.nfcid1_len = 7,
	.sens_res = {0x44, 0x00},
	.sel_res = NFCA_CARD_SEL_RES_T2T,
	.memory = memory,
	.memory_size = sizeof(memory),
};

static const struct nfca_card_config cfg10 = {
	.nfcid1 = {0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x99, 0xAA},
	.nfcid1_len = 10,
	.sens_res = {0x84, 0x00},
	.sel_res = NFCA_CARD_SEL_RES_T4A,
};

static const struct nfca_card_config cfg_random = {
	.nfcid1_len = 4,
	.random_nfcid1 = true,
	.seed = 7,
	.sens_res = {0x04, 0x00},
	.sel_res = NFCA_CARD_SEL_RES_T2T,
};

static struct nfca_card card;
static struct nfca_card_tx tx;
static uint8_t rx_buf[16];

static bool send_bits(const uint8_t *data, uint16_t bits)
{
	const struct nfca_card_rx rx = {.data = data, .bits = bits, .parity_ok = true};

	return nfca_card_frame(&card, &rx, &tx);
}

static bool send_short(uint8_t cmd)
{
	rx_buf[0] = cmd;
	return send_bits(rx_buf, 7);
}

/* A standard frame with CRC_A appended. */
static bool send_crc(const uint8_t *bytes, size_t len)
{
	uint16_t crc = nfca_card_crc_a(bytes, len);

	memcpy(rx_buf, bytes, len);
	rx_buf[len] = crc & 0xFF;
	rx_buf[len + 1] = crc >> 8;

	return send_bits(rx_buf, (len + 2) * 8);
}

#define SEND_CRC(...)                                                                              \
	send_crc((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

/* SDD_REQ with the first @p n bits of @p cln. Digital 2.3 Tables 12, 14, 15. */
static bool send_sdd(uint8_t sel_cmd, const uint8_t *cln, unsigned int n)
{
	unsigned int bits = 16 + n;

	memset(rx_buf, 0, sizeof(rx_buf));
	rx_buf[0] = sel_cmd;
	rx_buf[1] = ((bits / 8) << 4) | (bits % 8);
	for (unsigned int i = 0; i < n; i++) {
		if ((cln[i / 8] & BIT(i % 8)) != 0) {
			rx_buf[2 + (16 + i - 16) / 8] |= BIT(i % 8);
		}
	}

	return send_bits(rx_buf, bits);
}

static bool send_sel(uint8_t sel_cmd, const uint8_t cln[4])
{
	uint8_t f[7] = {sel_cmd, 0x70, cln[0], cln[1], cln[2], cln[3]};

	f[6] = cln[0] ^ cln[1] ^ cln[2] ^ cln[3];

	return send_crc(f, sizeof(f));
}

static bool slot(unsigned int i)
{
	return (tx.sym[i / 8] & BIT(i % 8)) != 0;
}

/*
 * The data bits of the answer into @p out, starting at bit @p first, with each
 * parity bit checked: odd over the whole byte (Digital 2.3 Reqs 6.3.3.1,
 * 6.3.4.1), the bits of @p out before @p first included. Bits from @p first
 * on are cleared first. Returns the data bits read.
 */
static unsigned int answer_data(unsigned int first, uint8_t *out, size_t size, bool parity)
{
	unsigned int bit = first;
	unsigned int s = 0;
	unsigned int count = 0;

	for (unsigned int i = first; i < size * 8; i++) {
		out[i / 8] &= ~BIT(i % 8);
	}
	while (s < tx.slots) {
		if (slot(s++)) {
			out[bit / 8] |= BIT(bit % 8);
		}
		count++;
		bit++;
		if (parity && (bit % 8) == 0 && s < tx.slots) {
			uint8_t byte = out[bit / 8 - 1];

			zassert_equal((POPCOUNT(byte) + (slot(s) ? 1 : 0)) % 2, 1,
				      "parity of byte %u wrong", bit / 8 - 1);
			s++;
		}
	}

	return count;
}

static void expect_answer_bytes(const uint8_t *expect, size_t len)
{
	uint8_t got[20];

	zassert_equal(tx.slots, len * 9, "%u bit periods", tx.slots);
	zassert_equal(answer_data(0, got, sizeof(got), true), len * 8);
	zassert_mem_equal(got, expect, len);
}

#define EXPECT_ANSWER(...)                                                                         \
	expect_answer_bytes((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

/* An answer with CRC_A: the payload, then its CRC_A, low byte first. Digital 2.3 Req 6.4.1.3. */
static void expect_answer_crc(const uint8_t *payload, size_t len)
{
	uint8_t full[20];
	uint16_t crc = nfca_card_crc_a(payload, len);

	memcpy(full, payload, len);
	full[len] = crc & 0xFF;
	full[len + 1] = crc >> 8;
	expect_answer_bytes(full, len + 2);
}

static void expect_ack(uint8_t code)
{
	uint8_t got[1];

	/* Four data bits, no parity. Digital 2.3 Reqs 12.3.1.1, 12.4.1.1. */
	zassert_equal(tx.slots, 4);
	answer_data(0, got, sizeof(got), false);
	zassert_equal(got[0], code);
}

static void cln_of(const struct nfca_card_config *cfg, unsigned int level, uint8_t cln[5])
{
	unsigned int levels = cfg->nfcid1_len == 4 ? 1 : cfg->nfcid1_len == 7 ? 2 : 3;
	const uint8_t *id = &cfg->nfcid1[3 * (level - 1)];

	if (level < levels) {
		cln[0] = CT;
		memcpy(&cln[1], id, 3);
	} else {
		memcpy(cln, id, 4);
	}
	cln[4] = cln[0] ^ cln[1] ^ cln[2] ^ cln[3];
}

static void power(const struct nfca_card_config *cfg)
{
	nfca_card_init(&card, cfg);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_OFF);
	nfca_card_field(&card, true);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
}

/* Through every cascade level to ACTIVE_A. */
static void select_card(const struct nfca_card_config *cfg)
{
	unsigned int levels = cfg->nfcid1_len == 4 ? 1 : cfg->nfcid1_len == 7 ? 2 : 3;
	static const uint8_t cmds[] = {CL1, CL2, CL3};
	uint8_t cln[5];

	zassert_true(send_short(SENS_REQ));
	for (unsigned int l = 1; l <= levels; l++) {
		cln_of(cfg, l, cln);
		zassert_true(send_sel(cmds[l - 1], cln));
	}
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
}

static void card_before(void *f)
{
	ARG_UNUSED(f);
	for (size_t i = 0; i < sizeof(memory); i++) {
		memory[i] = (uint8_t)i;
	}
}

ZTEST_SUITE(nfca_card, NULL, NULL, card_before, NULL, NULL);

/*
 * nfca_card_miss_fields(): of the coming field-on periods, the card takes
 * part in the first @p after, is off through the next @p count (no answer to
 * SENS_REQ), and is back after; the counts follow.
 */
ZTEST(nfca_card, test_miss_fields)
{
	static const bool in[] = {true, false, false, true, true};

	nfca_card_init(&card, &cfg4);
	nfca_card_miss_fields(&card, 1, 2);
	for (size_t i = 0; i < ARRAY_SIZE(in); i++) {
		nfca_card_field(&card, true);
		zassert_equal(nfca_card_state(&card), in[i] ? NFCA_CARD_IDLE : NFCA_CARD_OFF,
			      "period %u", i);
		zassert_equal(send_short(0x26), in[i], "period %u: answer", i);
		nfca_card_field(&card, false);
		zassert_equal(nfca_card_state(&card), NFCA_CARD_OFF);
	}
	zassert_equal(nfca_card_stats(&card)->field_ons, ARRAY_SIZE(in));
	zassert_equal(nfca_card_stats(&card)->missed, 2);
}

/* Activity 2.3 Reqs 4.1.1.1, 6.1.1.1, 4.1.1.5. */
ZTEST(nfca_card, test_power)
{
	nfca_card_init(&card, &cfg4);
	zassert_false(send_short(SENS_REQ), "no field, no answer");
	nfca_card_field(&card, true);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	nfca_card_set_present(&card, false);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_OFF);
	zassert_false(send_short(SENS_REQ));
	nfca_card_set_present(&card, true);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	select_card(&cfg4);
	nfca_card_field(&card, false);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_OFF);
	nfca_card_field(&card, true);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	zassert_equal(nfca_card_stats(&card)->powered, 3);
}

/* SENS_RES to SENS_REQ and ALL_REQ in IDLE; FDT_A,LISTEN,MIN. Activity 2.3 Reqs 6.2.1.3-4. */
ZTEST(nfca_card, test_sens_res)
{
	power(&cfg7);
	zassert_true(send_short(SENS_REQ));
	EXPECT_ANSWER(0x44, 0x00);
	/* 26h ends in b7 = 0: 9 bd + 20/fc. Digital 2.3 Tables 8, 22, 23. */
	zassert_equal(tx.delay_fc, FDT_0);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_READY_1);

	power(&cfg7);
	zassert_true(send_short(ALL_REQ));
	EXPECT_ANSWER(0x44, 0x00);
	zassert_equal(tx.delay_fc, FDT_1);

	/* Any other short frame is OTHER in IDLE: no answer, stays. Req 6.2.1.17. */
	power(&cfg7);
	zassert_false(send_short(0x35));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	zassert_false(SEND_CRC(0x30, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
}

/*
 * SDD_REQ with every prefix length up to 48 bits in all (Digital 2.3
 * Req 6.3.4.2), for every cascade level of a triple-size NFCID1: the
 * remaining 40 - n bits; ignored when the prefix differs. Digital 2.3 Reqs
 * 6.7.2.13, 6.3.4.3; Activity 2.3 Reqs 6.3.1.1, 6.4.1.1, 6.5.1.1.
 */
ZTEST(nfca_card, test_sdd_every_prefix)
{
	static const uint8_t cmds[] = {CL1, CL2, CL3};
	const struct nfca_card_config *cfgs[] = {&cfg4, &cfg7, &cfg10};

	for (size_t c = 0; c < ARRAY_SIZE(cfgs); c++) {
		const struct nfca_card_config *cfg = cfgs[c];
		unsigned int levels = cfg->nfcid1_len == 4 ? 1 : cfg->nfcid1_len == 7 ? 2 : 3;

		for (unsigned int l = 1; l <= levels; l++) {
			uint8_t cln[5];
			uint8_t got[5];
			uint8_t wrong[5];

			cln_of(cfg, l, cln);
			for (unsigned int n = 0; n <= 32; n++) {
				power(cfg);
				zassert_true(send_short(SENS_REQ));
				for (unsigned int k = 1; k < l; k++) {
					uint8_t prev[5];

					cln_of(cfg, k, prev);
					zassert_true(send_sel(cmds[k - 1], prev));
				}
				zassert_true(send_sdd(cmds[l - 1], cln, n), "level %u n %u", l, n);
				/* 40 - n data bits; a parity bit ends each of bytes n / 8 to 4. */
				zassert_equal(tx.slots, 40 - n + 5 - n / 8,
					      "level %u n %u: %u slots", l, n, tx.slots);
				memcpy(got, cln, sizeof(got));
				zassert_equal(answer_data(n, got, sizeof(got), true), 40 - n);
				for (unsigned int i = 0; i < n; i++) {
					WRITE_BIT(got[i / 8], i % 8, (cln[i / 8] >> (i % 8)) & 1);
				}
				zassert_mem_equal(got, cln, 5, "level %u n %u", l, n);
				zassert_equal(nfca_card_state(&card), NFCA_CARD_READY_1 + l - 1);

				/* A prefix that differs in its last bit is ignored, state kept. */
				if (n > 0) {
					memcpy(wrong, cln, sizeof(wrong));
					wrong[(n - 1) / 8] ^= BIT((n - 1) % 8);
					zassert_false(send_sdd(cmds[l - 1], wrong, n));
					zassert_equal(nfca_card_state(&card),
						      NFCA_CARD_READY_1 + l - 1);
				}
			}
		}
	}
}

/*
 * SEL_PAR outside 20h to 60h, or not the frame's length, or SEL_CMD outside
 * Table 13: Syntax Error, OTHER (Digital 2.3 Reqs 6.7.1.4, 6.7.1.6). An
 * SDD_REQ of 49 to 55 bits, SEL_PAR 61h to 67h, which Digital 1.0 allowed,
 * is longer than Req 6.3.4.2 allows and is OTHER too (byte count 6 with a
 * bit count other than 0, which Req 6.7.1.6 lets a listener refuse).
 */
ZTEST(nfca_card, test_sdd_bad_sel_par)
{
	static const uint8_t bad[][2] = {{CL1, 0x10}, {CL1, 0x28}, {CL1, 0x30}, {0x91, 0x20}};
	uint8_t cln[5];

	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		power(&cfg4);
		zassert_true(send_short(SENS_REQ));
		zassert_false(send_bits(bad[i], 16), "%02x %02x", bad[i][0], bad[i][1]);
		zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	}
	cln_of(&cfg4, 1, cln);
	for (unsigned int n = 33; n <= 39; n++) {
		power(&cfg4);
		zassert_true(send_short(SENS_REQ));
		zassert_false(send_sdd(CL1, cln, n), "SEL_PAR %02x", 0x60 + n - 32);
		zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	}
	/* SDD_REQ of another cascade level in READY_A: OTHER. */
	power(&cfg7);
	zassert_true(send_short(SENS_REQ));
	zassert_false(send_bits((const uint8_t[]){CL2, 0x20}, 16));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
}

/*
 * SEL_REQ through the levels, SEL_RES b3 and b7 b6. Digital 2.3 Table 20, Reqs 6.8.2.4-6.8.2.9
 * and the NOTE after Req 6.8.2.9.
 */
ZTEST(nfca_card, test_sel_res_each_size)
{
	const struct nfca_card_config *cfgs[] = {&cfg4, &cfg7, &cfg10};
	static const uint8_t cmds[] = {CL1, CL2, CL3};

	for (size_t c = 0; c < ARRAY_SIZE(cfgs); c++) {
		const struct nfca_card_config *cfg = cfgs[c];
		unsigned int levels = cfg->nfcid1_len == 4 ? 1 : cfg->nfcid1_len == 7 ? 2 : 3;
		uint8_t cln[5];

		power(cfg);
		zassert_true(send_short(SENS_REQ));
		for (unsigned int l = 1; l <= levels; l++) {
			uint8_t res;

			cln_of(cfg, l, cln);
			zassert_true(send_sel(cmds[l - 1], cln));
			res = l < levels ? 0x04 : cfg->sel_res;
			expect_answer_crc(&res, 1);
			/*
			 * The last bit on air before EoF is the odd parity bit of CRC_A2
			 * (Digital 2.3 Figure 8, Req 6.3.3.1): 1 when CRC_A2 has an even
			 * number of 1s.
			 */
			zassert_equal(tx.delay_fc, (POPCOUNT(rx_buf[8]) % 2) == 0 ? FDT_1 : FDT_0,
				      "CRC_A2 %02x: %u fc", rx_buf[8], tx.delay_fc);
		}
		zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
		zassert_equal(nfca_card_stats(&card)->activated, 1);
	}
}

/* A SEL_REQ that does not match, or with a wrong BCC or CRC_A, is OTHER: IDLE. */
ZTEST(nfca_card, test_sel_mismatch)
{
	uint8_t cln[5];
	uint8_t f[7];

	cln_of(&cfg4, 1, cln);
	power(&cfg4);
	zassert_true(send_short(SENS_REQ));
	cln[1] ^= 1;
	zassert_false(send_sel(CL1, cln));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);

	cln_of(&cfg4, 1, cln);
	power(&cfg4);
	zassert_true(send_short(SENS_REQ));
	f[0] = CL1;
	f[1] = 0x70;
	memcpy(&f[2], cln, 4);
	f[6] = cln[4] ^ 0x01;
	zassert_false(send_crc(f, sizeof(f)));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);

	power(&cfg4);
	zassert_true(send_short(SENS_REQ));
	f[6] = cln[4];
	memcpy(rx_buf, f, 7);
	rx_buf[7] = 0x00;
	rx_buf[8] = 0x00;
	zassert_false(send_bits(rx_buf, 72), "wrong CRC_A");
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
}

/*
 * SLP_REQ, SLEEP_A, the starred sub-states and OTHER from each. Activity 2.3
 * Reqs 6.6.1.1, 6.7.1.1, 6.7.1.2, 6.3.1.5, 6.4.1.4, 6.6.1.5.
 */
ZTEST(nfca_card, test_sleep_and_starred)
{
	uint8_t cln[5];

	power(&cfg7);
	select_card(&cfg7);
	zassert_false(SEND_CRC(0x50, 0x00), "SLP_REQ has no answer (Digital 2.3 Req 6.9.2.2)");
	zassert_equal(nfca_card_state(&card), NFCA_CARD_SLEEP);
	zassert_false(send_short(SENS_REQ), "SLEEP_A ignores SENS_REQ");
	zassert_false(SEND_CRC(0x50, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_SLEEP);
	zassert_true(send_short(ALL_REQ));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_READY_1);
	zassert_true(nfca_card_starred(&card));
	/* OTHER in READY_A*: SLEEP_A. */
	zassert_false(send_short(SENS_REQ));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_SLEEP);

	/* READY_A'*: OTHER back to SLEEP_A too. */
	zassert_true(send_short(ALL_REQ));
	cln_of(&cfg7, 1, cln);
	zassert_true(send_sel(CL1, cln));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_READY_2);
	zassert_false(send_short(ALL_REQ));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_SLEEP);

	/* ACTIVE_A*: Type 2 commands answered; OTHER to SLEEP_A. */
	zassert_true(send_short(ALL_REQ));
	zassert_true(send_sel(CL1, cln));
	cln_of(&cfg7, 2, cln);
	zassert_true(send_sel(CL2, cln));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
	zassert_true(nfca_card_starred(&card));
	zassert_true(SEND_CRC(0x30, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
	zassert_false(send_short(ALL_REQ));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_SLEEP);

	/* ACTIVE_A unstarred: OTHER to IDLE. */
	power(&cfg4);
	select_card(&cfg4);
	zassert_false(send_short(ALL_REQ));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	zassert_equal(nfca_card_stats(&card)->slept, 0);
}

/*
 * nfca_card_ignore_slp_req(): with a count of 1 the first Valid SLP_REQ in
 * ACTIVE_A leaves the card there and the second puts it in SLEEP_A
 * (Activity 2.3 Req 6.6.1.1); a SENS_REQ in ACTIVE_A is OTHER, no answer and
 * IDLE (Req 6.6.1.5). An SLP_REQ in READY_A is not counted (OTHER there, Req
 * 6.3.1.5). With NFCA_CARD_SLP_IGNORE_ALL no SLP_REQ takes effect.
 */
ZTEST(nfca_card, test_ignore_slp_req)
{
	power(&cfg4);
	nfca_card_ignore_slp_req(&card, 1);
	zassert_true(send_short(SENS_REQ));
	zassert_false(SEND_CRC(0x50, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE, "READY_A: OTHER");
	zassert_equal(nfca_card_stats(&card)->slp_ignored, 0);
	select_card(&cfg4);
	zassert_false(SEND_CRC(0x50, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE, "the first SLP_REQ took effect");
	zassert_false(send_short(SENS_REQ), "SENS_REQ answered in ACTIVE_A");
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	select_card(&cfg4);
	zassert_false(SEND_CRC(0x50, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_SLEEP, "the second SLP_REQ ignored");
	zassert_equal(nfca_card_stats(&card)->slp_ignored, 1);

	power(&cfg4);
	nfca_card_ignore_slp_req(&card, NFCA_CARD_SLP_IGNORE_ALL);
	for (int i = 0; i < 5; i++) {
		select_card(&cfg4);
		zassert_false(SEND_CRC(0x50, 0x00));
		zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE, "SLP_REQ %d took effect",
			      i);
		zassert_false(send_short(SENS_REQ));
	}
	zassert_equal(nfca_card_stats(&card)->slp_ignored, 5);
	nfca_card_ignore_slp_req(&card, 0);
	select_card(&cfg4);
	zassert_false(SEND_CRC(0x50, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_SLEEP, "0 did not cancel");
}

/* A card that is not Type 2 does not take Type 2 commands: OTHER. */
ZTEST(nfca_card, test_not_type2)
{
	power(&cfg10);
	select_card(&cfg10);
	zassert_false(SEND_CRC(0x30, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
}

/* READ 16 bytes from BNo with CRC_A; NACK outside the memory. T2TOP 5.1; NACK Digital 1.0 Table 53.
 */
ZTEST(nfca_card, test_t2t_read)
{
	power(&cfg4);
	select_card(&cfg4);
	zassert_true(SEND_CRC(0x30, 0x03));
	expect_answer_crc(&memory[12], 16);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
	/* Block 14 of 16: the last 8 bytes are past the memory, read as 00h (chosen). */
	zassert_true(SEND_CRC(0x30, 14));
	expect_answer_crc((const uint8_t[]){56, 57, 58, 59, 60, 61, 62, 63, 0, 0, 0, 0, 0, 0, 0, 0},
			  16);
	zassert_true(SEND_CRC(0x30, 16));
	expect_ack(NACK);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
}

/* WRITE one block, ACK; NACK outside. T2TOP 5.2; ACK, NACK Digital 1.0 Tables 55, 53. */
ZTEST(nfca_card, test_t2t_write)
{
	power(&cfg4);
	select_card(&cfg4);
	zassert_true(SEND_CRC(0xA2, 0x05, 0xDE, 0xAD, 0xBE, 0xEF));
	expect_ack(ACK);
	zassert_mem_equal(&memory[20], ((const uint8_t[]){0xDE, 0xAD, 0xBE, 0xEF}), 4);
	zassert_true(SEND_CRC(0xA2, 16, 1, 2, 3, 4));
	expect_ack(NACK);
	/* A WRITE without its CRC_A is a Transmission Error: OTHER. */
	zassert_false(send_bits((const uint8_t[]){0xA2, 0x05, 1, 2, 3, 4, 0, 0}, 64));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
}

/* SECTOR SELECT: ACK then passive ACK, or NACK. T2TOP 5.3; Digital 1.0 Req 9.8.3.3. */
ZTEST(nfca_card, test_t2t_sector_select)
{
	power(&cfg4);
	select_card(&cfg4);
	zassert_true(SEND_CRC(0xC2, 0xFF));
	expect_ack(NACK);

	power(&cfg7);
	select_card(&cfg7);
	zassert_true(SEND_CRC(0xC2, 0xFF));
	expect_ack(ACK);
	zassert_false(SEND_CRC(0x01, 0x00, 0x00, 0x00), "passive ACK");
	zassert_true(SEND_CRC(0x30, 0x00));
	expect_answer_crc(&memory[1024], 16);
	zassert_true(SEND_CRC(0xC2, 0xFF));
	zassert_true(SEND_CRC(0x02, 0x00, 0x00, 0x00));
	expect_ack(NACK);
}

/* What hook_fn answers next: bits of the answer, and the 4-bit value or the byte count. */
static uint16_t hook_bits;

static uint16_t hook_fn(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	memset(ans, 0x11, NFCA_CARD_T2T_ANSWER_MAX);
	if (hook_bits < 8) {
		ans[0] = ACK;
	}

	return hook_bits;
}

/*
 * t2t_error_idle, the NOTE to Digital 2.3 Req 12.6.1.2: after an error in
 * answer to READ, WRITE or SECTOR SELECT the tag leaves ACTIVE_A for IDLE,
 * and is in sector 0 again (T2TOP 1.1 RQ_T2T_CSE_017). Packet 2: its silence
 * is the passive ACK (no fall); any answer to it, its own NACK for a sector
 * past the memory or, through the hook, an ACK or whole bytes, is a Protocol
 * Error (Digital 1.0 Req 9.8.3.3): the tag falls. A NACK to a WRITE meant for
 * sector 1 leaves sector 0 untouched. To a READ an ACK and 15 bytes are
 * Protocol Errors (T2TOP 1.1 Table 3) and no answer is a Timeout Error: each
 * a fall; 16 bytes damaged on air (a fault) are not. Catches a model that
 * keeps the tag active after an answer to packet 2, keeps the sector after a
 * fall, or falls on a damaged answer.
 */
ZTEST(nfca_card, test_t2t_error_fall)
{
	/* A command, what the hook answers it (bits), and whether the tag falls. */
	static const struct {
		uint8_t cmd[6];
		uint8_t len;
		uint16_t bits;
		bool fall;
	} cases[] = {
		{{0x30, 0x00}, 2, 4, true},
		{{0x30, 0x00}, 2, 15 * 8, true},
		{{0x30, 0x00}, 2, 16 * 8, false},
		{{0xA2, 0x05, 1, 2, 3, 4}, 6, 4, false},
		{{0x01, 0x00, 0x00, 0x00}, 4, 4, true},
		{{0x01, 0x00, 0x00, 0x00}, 4, 16 * 8, true},
	};
	struct nfca_card_config cfg = cfg7;
	struct nfca_card_config hooked = cfg7;
	enum nfca_card_state want;
	uint8_t sector0[4];

	cfg.t2t_error_idle = true;
	/* Sector 1 holds 64 bytes, blocks 0 to 15 of it. */
	cfg.memory_size = 1024 + 64;
	power(&cfg);
	select_card(&cfg);
	zassert_true(SEND_CRC(0xC2, 0xFF));
	expect_ack(ACK);
	zassert_false(SEND_CRC(0x01, 0x00, 0x00, 0x00), "passive ACK");
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE, "fell on the passive ACK");
	zassert_true(SEND_CRC(0x30, 0x00));
	expect_answer_crc(&memory[1024], 16);

	/* Packet 2 for sector 2, past the memory: its NACK, then IDLE, sector 0. */
	zassert_true(SEND_CRC(0xC2, 0xFF));
	zassert_true(SEND_CRC(0x02, 0x00, 0x00, 0x00));
	expect_ack(NACK);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE, "an answer to packet 2");
	select_card(&cfg);
	zassert_true(SEND_CRC(0x30, 0x00));
	expect_answer_crc(&memory[0], 16);

	/* WRITE block 20 of sector 1 (past the memory): NACK, IDLE, sector 0 block 20 as it was. */
	memcpy(sector0, &memory[80], sizeof(sector0));
	zassert_true(SEND_CRC(0xC2, 0xFF));
	zassert_false(SEND_CRC(0x01, 0x00, 0x00, 0x00));
	zassert_true(SEND_CRC(0xA2, 20, 1, 2, 3, 4));
	expect_ack(NACK);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	zassert_mem_equal(&memory[80], sector0, sizeof(sector0), "sector 0 written");
	select_card(&cfg);
	zassert_true(SEND_CRC(0x30, 20));
	expect_answer_crc(&memory[80], 16);

	/* No answer to a READ (a fault), and a READ answer damaged on air. */
	nfca_card_set_fault(&card, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_SILENT,
							     .on = NFCA_CARD_ON_T2T});
	zassert_false(SEND_CRC(0x30, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE, "no answer to a READ");
	select_card(&cfg);
	nfca_card_set_fault(&card, &(struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC,
							     .on = NFCA_CARD_ON_T2T});
	zassert_true(SEND_CRC(0x30, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE, "fell on a damaged answer");

	/* Through the hook: an ACK to packet 1 makes the next 4-byte frame packet 2. */
	hooked.t2t_error_idle = true;
	hooked.t2t_fn = hook_fn;
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		power(&hooked);
		select_card(&hooked);
		if (cases[i].len == 4) {
			hook_bits = 4;
			zassert_true(SEND_CRC(0xC2, 0xFF));
		}
		hook_bits = cases[i].bits;
		zassert_true(send_crc(cases[i].cmd, cases[i].len), "case %u", i);
		if (cases[i].fall) {
			want = NFCA_CARD_IDLE;
		} else {
			want = NFCA_CARD_ACTIVE;
		}
		zassert_equal(nfca_card_state(&card), want, "case %u", i);
	}
}

/*
 * T2TOP 1.1 Appendix D: a Valid packet 1 takes the card into SECTOR_SELECT,
 * ACKed or NACKed (Requirements 1 and 2), and there anything but a Valid
 * packet 2 is OTHER: no answer, back to IDLE (Requirements 3). A 4-byte
 * command whose bytes 2 to 4 are not 00h is no Valid packet 2 (INFERRED,
 * nfca_card.h: RQ_T2T_CSE_017 has the sender set them to 00h). The card is
 * in sector 1 when packet 1 comes and does not fall back on errors here
 * (t2t_error_idle false), so each IDLE is the OTHER's, counted once. After
 * it the card reads sector 0, the sector after a protocol infringement
 * (RQ_T2T_CSE_017), and with t2t_sector_kept still sector 1 (nfca_card.h).
 * With t2t_error_idle the NACK to packet 1 is a Protocol Error and the card
 * falls back at once (NOTE to Digital 2.3 Req 12.6.1.2). Catches a READ,
 * WRITE or packet 1 answered or carried out while packet 2 is due, RFU bytes
 * not looked at, the wrong sector after the OTHER under either setting, and
 * a NACKed packet 1 that leaves the card in ACTIVE_A.
 */
ZTEST(nfca_card, test_t2t_sector_select_substate)
{
	static const struct {
		uint8_t cmd[6];
		uint8_t len;
	} others[] = {
		{{0x30, 0x00}, 2},
		{{0xA2, 0x05, 1, 2, 3, 4}, 6},
		{{0xC2, 0xFF}, 2},
		{{0x00, 0xFF, 0x00, 0x00}, 4},
		{{0x00, 0x00, 0x01, 0x00}, 4},
		{{0x00, 0x00, 0x00, 0x80}, 4},
	};
	struct nfca_card_config small = cfg4;
	uint8_t block5[4];

	/* Sector 1 unlike sector 0, so that a READ shows which one the card is in. */
	memset(&memory[1024], 0xEE, 1024);
	memcpy(block5, &memory[20], sizeof(block5));
	for (int kept = 0; kept < 2; kept++) {
		struct nfca_card_config cfg = cfg7;

		cfg.t2t_sector_kept = kept != 0;
		for (size_t i = 0; i < ARRAY_SIZE(others); i++) {
			power(&cfg);
			select_card(&cfg);
			zassert_true(SEND_CRC(0xC2, 0xFF));
			zassert_false(SEND_CRC(0x01, 0x00, 0x00, 0x00), "passive ACK");
			zassert_true(SEND_CRC(0xC2, 0xFF));
			expect_ack(ACK);
			zassert_false(send_crc(others[i].cmd, others[i].len), "case %u answered",
				      i);
			zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE, "case %u", i);
			zassert_equal(nfca_card_stats(&card)->other, 1, "case %u", i);
			select_card(&cfg);
			zassert_true(SEND_CRC(0x30, 0x00));
			expect_answer_crc(&memory[kept != 0 ? 1024 : 0], 16);
		}
	}
	zassert_mem_equal(&memory[20], block5, sizeof(block5), "the WRITE was carried out");
	zassert_mem_equal(&memory[1024 + 20], ((uint8_t[]){0xEE, 0xEE, 0xEE, 0xEE}), 4,
			  "the WRITE was carried out in sector 1");

	/* A packet 1 NACKed (64 bytes): SECTOR_SELECT all the same; a READ next is OTHER. */
	power(&small);
	select_card(&small);
	zassert_true(SEND_CRC(0xC2, 0xFF));
	expect_ack(NACK);
	zassert_false(SEND_CRC(0x30, 0x00), "READ answered after the NACK");
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE);
	/* A Valid packet 2 for sector 0 after it: the passive ACK, CARD_EMULATION_2. */
	select_card(&small);
	zassert_true(SEND_CRC(0xC2, 0xFF));
	expect_ack(NACK);
	zassert_false(SEND_CRC(0x00, 0x00, 0x00, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
	zassert_true(SEND_CRC(0x30, 0x00));
	expect_answer_crc(&memory[0], 16);
	small.t2t_error_idle = true;
	power(&small);
	select_card(&small);
	zassert_true(SEND_CRC(0xC2, 0xFF));
	expect_ack(NACK);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE, "no fall on the NACK");
}

/*
 * A card with a hook that answers nothing (nfca_card.h, nfca_card_t2t_fn):
 * - waiting for packet 2 after the hook's ACK, a READ is OTHER (T2TOP 1.1
 *   Appendix D, Requirements 3): no answer, IDLE, one OTHER counted; so is
 *   a 4-byte command with an RFU byte not 00h (INFERRED, nfca_card.h);
 * - in ACTIVE_A, a SEL_REQ, which is none of the Type 2 commands, is OTHER
 *   (Activity 2.3 Req 6.6.1.5): no answer, IDLE;
 * - in ACTIVE_A, a READ the hook does not answer leaves the card active (no
 *   answer to a Type 2 command is not OTHER; t2t_error_idle false).
 * Catches an OTHER counted twice, a SEL_REQ left to the hook with the card
 * still active, and a hook's silence to a READ taken as OTHER.
 */
ZTEST(nfca_card, test_t2t_hook_unanswered)
{
	static const uint8_t frames[][4] = {{0x30, 0x00}, {0x01, 0xFF, 0x00, 0x00}};
	static const uint8_t lens[] = {2, 4};
	struct nfca_card_config hooked = cfg7;
	uint8_t cln[5];

	hooked.t2t_fn = hook_fn;
	for (size_t i = 0; i < ARRAY_SIZE(frames); i++) {
		power(&hooked);
		select_card(&hooked);
		hook_bits = 4;
		zassert_true(SEND_CRC(0xC2, 0xFF));
		hook_bits = 0;
		zassert_false(send_crc(frames[i], lens[i]), "case %u", i);
		zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE, "case %u", i);
		zassert_equal(nfca_card_stats(&card)->other, 1, "case %u: %u OTHER", i,
			      nfca_card_stats(&card)->other);
	}

	power(&hooked);
	select_card(&hooked);
	hook_bits = 0;
	cln_of(&hooked, 1, cln);
	zassert_false(send_sel(CL1, cln));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_IDLE, "SEL_REQ left the card active");
	zassert_equal(nfca_card_stats(&card)->other, 1);

	power(&hooked);
	select_card(&hooked);
	zassert_false(SEND_CRC(0x30, 0x00));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_ACTIVE);
	zassert_equal(nfca_card_stats(&card)->other, 0);
}

/* The first grid point not before the configured Type 2 delay. Digital 2.3 Req 6.10.1.2. */
ZTEST(nfca_card, test_t2t_delay)
{
	struct nfca_card_config cfg = cfg4;

	cfg.t2t_delay_fc = 27000;
	power(&cfg);
	select_card(&cfg);
	zassert_true(SEND_CRC(0x30, 0x00));
	zassert_true(tx.delay_fc >= 27000 && tx.delay_fc < 27000 + 128, "%u", tx.delay_fc);
	zassert_true((tx.delay_fc - 20) % 128 == 0 || (tx.delay_fc - 84) % 128 == 0);
}

/* A random NFCID1: 08h and three new bytes at each power-up. Digital 2.3 Table 17, Req 6.7.2.3. */
ZTEST(nfca_card, test_random_nfcid1)
{
	uint8_t a[10];
	uint8_t b[10];

	power(&cfg_random);
	zassert_equal(nfca_card_nfcid1(&card, a), 4);
	zassert_equal(a[0], 0x08);
	nfca_card_field(&card, true);
	nfca_card_nfcid1(&card, b);
	zassert_mem_equal(a, b, 4, "same power-up, same NFCID1");
	nfca_card_field(&card, false);
	nfca_card_field(&card, true);
	nfca_card_nfcid1(&card, b);
	zassert_equal(b[0], 0x08);
	zassert_true(memcmp(&a[1], &b[1], 3) != 0);
}

/* The faults, each one-shot, aimed at a kind and a level. */
ZTEST(nfca_card, test_faults)
{
	struct nfca_card_fault f = {.flags = NFCA_CARD_FAULT_SILENT, .on = NFCA_CARD_ON_SENS_RES};
	uint8_t cln[5];
	uint8_t got[5];

	power(&cfg7);
	nfca_card_set_fault(&card, &f);
	zassert_false(send_short(SENS_REQ));
	zassert_equal(nfca_card_state(&card), NFCA_CARD_READY_1, "state moves while silent");
	power(&cfg7);
	nfca_card_set_fault(&card, &f);
	zassert_false(send_short(SENS_REQ));
	zassert_false(send_short(SENS_REQ), "OTHER in READY_A");
	zassert_true(send_short(SENS_REQ), "one-shot");

	/* Wrong BCC at level 2 only. */
	f = (struct nfca_card_fault){
		.flags = NFCA_CARD_FAULT_BCC, .on = NFCA_CARD_ON_SDD_RES, .level = 2};
	power(&cfg7);
	nfca_card_set_fault(&card, &f);
	zassert_true(send_short(SENS_REQ));
	cln_of(&cfg7, 1, cln);
	zassert_true(send_sdd(CL1, cln, 0));
	answer_data(0, got, 5, true);
	zassert_mem_equal(got, cln, 5);
	zassert_true(send_sel(CL1, cln));
	cln_of(&cfg7, 2, cln);
	zassert_true(send_sdd(CL2, cln, 0));
	answer_data(0, got, 5, true);
	zassert_mem_equal(got, cln, 4);
	zassert_equal(got[4], cln[4] ^ 0xFF);

	/* Wrong CRC, parity, late, cut, skip. */
	f = (struct nfca_card_fault){.flags = NFCA_CARD_FAULT_CRC, .on = NFCA_CARD_ON_SEL_RES};
	power(&cfg4);
	nfca_card_set_fault(&card, &f);
	zassert_true(send_short(SENS_REQ));
	cln_of(&cfg4, 1, cln);
	zassert_true(send_sel(CL1, cln));
	answer_data(0, got, 3, true);
	zassert_equal(got[2], (nfca_card_crc_a((const uint8_t[]){0x00}, 1) >> 8) ^ 0xFF);

	f = (struct nfca_card_fault){.flags = NFCA_CARD_FAULT_PARITY | NFCA_CARD_FAULT_LATE,
				     .on = NFCA_CARD_ON_ANY,
				     .skip = 1,
				     .late_fc = 1000};
	power(&cfg4);
	nfca_card_set_fault(&card, &f);
	zassert_true(send_short(SENS_REQ));
	zassert_equal(tx.delay_fc, FDT_0, "skipped");
	cln_of(&cfg4, 1, cln);
	zassert_true(send_sdd(CL1, cln, 0));
	zassert_equal(tx.delay_fc, FDT_0 + 1000);
	zassert_equal(slot(8), (POPCOUNT(cln[0]) % 2) != 0, "parity of byte 0 inverted");

	/* The cascade bit inverted at level 1, CRC_A correct; the card goes on to READY_A'. */
	f = (struct nfca_card_fault){
		.flags = NFCA_CARD_FAULT_CASCADE, .on = NFCA_CARD_ON_SEL_RES, .level = 1};
	power(&cfg7);
	nfca_card_set_fault(&card, &f);
	zassert_true(send_short(SENS_REQ));
	cln_of(&cfg7, 1, cln);
	zassert_true(send_sel(CL1, cln));
	expect_answer_crc((const uint8_t[]){0x00}, 1);
	zassert_equal(nfca_card_state(&card), NFCA_CARD_READY_2);

	f = (struct nfca_card_fault){
		.flags = NFCA_CARD_FAULT_CUT, .on = NFCA_CARD_ON_T2T, .cut_slots = 20};
	power(&cfg4);
	select_card(&cfg4);
	nfca_card_set_fault(&card, &f);
	zassert_true(SEND_CRC(0x30, 0x00));
	zassert_equal(tx.slots, 20);
}

/*
 * CRC_A over a payload and its own CRC_A, low byte first, leaves 0: the
 * property of a CRC without final inversion, whatever the preset.
 */
ZTEST(nfca_card, test_crc_residue)
{
	uint8_t buf[34];

	for (size_t len = 0; len <= 32; len++) {
		uint16_t crc;

		for (size_t i = 0; i < len; i++) {
			buf[i] = (uint8_t)(len * 37 + i * 11);
		}
		crc = nfca_card_crc_a(buf, len);
		buf[len] = crc & 0xFF;
		buf[len + 1] = crc >> 8;
		zassert_equal(nfca_card_crc_a(buf, len + 2), 0, "len %u", len);
	}
	zassert_equal(nfca_card_crc_a(NULL, 0), 0x6363, "the preset, Req 6.4.1.3");
}
