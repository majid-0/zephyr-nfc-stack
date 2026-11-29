/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 5.1 to 5.4 (READ, WRITE,
 *          SECTOR SELECT); NFC Forum Digital Protocol 2.3 (2021-08-03) sections 14.6 and 16
 *          (RATS, blocks); ISO/IEC 14443-4:2018 sections 5.7.2 and 7 (PPS, blocks); NFC Forum
 *          Type 4 Tag Operation 3.0 (2014-01-23) section 5 (Tables 10 to 25)
 */

/*
 * The parsers of card emulation on reader frames that are mutated (fixed seed, mutate.h): the
 * Type 2 command logic, and ISO-DEP with the Type 4 NDEF Tag Application below it. For every
 * variant the answer fits its buffer, nothing is written outside the image or the message
 * buffer, a Type 2 tag's blocks 0 and 1 never change, and a Type 4 tag's length never passes
 * its buffer.
 */

#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "ce_t2t.h"
#include "common.h"
#include "mutate.h"

#define T2T_MEM 64U
/* An answer: 16 bytes of a READ, or a 4-bit ACK or NACK. */
#define T2T_RSP 16U

static uint8_t t2t_gmem[MUTATE_GUARD + T2T_MEM + MUTATE_GUARD];
#define T2T_MEM_AT (&t2t_gmem[MUTATE_GUARD])
NFCS_CE_T2T_DEFINE(mut_t2t, &ce_id_t2t, T2T_MEM_AT, T2T_MEM, false);

static uint8_t t2t_grsp[MUTATE_GUARD + T2T_RSP + MUTATE_GUARD];
#define T2T_RSP_AT (&t2t_grsp[MUTATE_GUARD])

/* A Type 2 image: UID and internal bytes, lock bytes 0, CC E1h 10h 06h 00h, an NDEF TLV. */
static const uint8_t t2t_image[16] = {0x04, 0x11, 0x22, 0xBF, 0x33, 0x44, 0x55, 0x66,
				      0xDD, 0x48, 0x00, 0x00, 0xE1, 0x10, 0x06, 0x00};

/* READ, WRITE and SECTOR SELECT packet 1 (T2TOP Tables 2, 3, 5). */
static const uint8_t t2t_seeds[][6] = {
	{0x30, 0x04},
	{0xA2, 0x05, 0x03, 0x03, 0xD0, 0x00},
	{0xC2, 0xFF},
};
static const size_t t2t_seed_len[] = {2U, 6U, 2U};

ZTEST(ce_mutate, test_type_2_commands)
{
	struct mutate m;
	uint8_t cmd[6];
	uint8_t head[8];
	size_t len;
	size_t bits;
	enum nfcs_ce_t2t_result r;

	mutate_init(&m);
	memcpy(head, t2t_image, sizeof(head));
	mutate_guard_set(T2T_MEM_AT, T2T_MEM);
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const size_t s = n % ARRAY_SIZE(t2t_seeds);

		/* A fresh image per variant: a mutated WRITE may set lock bits. */
		memset(T2T_MEM_AT, 0, T2T_MEM);
		memcpy(T2T_MEM_AT, t2t_image, sizeof(t2t_image));
		nfcs_ce_t2t_start(&mut_t2t);

		len = mutate_variant(&m, t2t_seeds[s], t2t_seed_len[s], 1U, cmd, n);
		mutate_guard_set(T2T_RSP_AT, T2T_RSP);
		bits = 0U;
		r = nfcs_ce_t2t_command(&mut_t2t, cmd, len * 8U, T2T_RSP_AT, &bits);
		zassert_true(mutate_guard_ok(T2T_RSP_AT, T2T_RSP), "variant %u: answer overrun", n);
		switch (r) {
		case NFCS_CE_T2T_ANSWER:
			zassert_equal(bits, T2T_RSP * 8U, "variant %u: READ answer of %zu bits", n,
				      bits);
			break;
		case NFCS_CE_T2T_ANSWER_WRITE:
			zassert_equal(bits, 4U, "variant %u: ACK of %zu bits", n, bits);
			nfcs_ce_t2t_write(&mut_t2t, cmd);
			break;
		case NFCS_CE_T2T_ANSWER_LEAVE:
			zassert_equal(bits, 4U, "variant %u: NACK of %zu bits", n, bits);
			break;
		case NFCS_CE_T2T_OTHER:
			break;
		default:
			ztest_test_fail();
			break;
		}
		zassert_true(mutate_guard_ok(T2T_MEM_AT, T2T_MEM), "variant %u: image overrun", n);
		zassert_mem_equal(T2T_MEM_AT, head, sizeof(head), "variant %u: block 0 or 1", n);
		nfcs_ce_t2t_stop(&mut_t2t);
	}
}

#if defined(CONFIG_NFC_STACK_CE_T4T)
#include "ce_isodep.h"

#define T4T_CAP   40U
/* The largest frame the ISO-DEP layer may build, CRC_A not counted. */
#define T4T_FRAME MAX(NFCS_CE_ISODEP_FRAME_MIN, 62U)

static uint8_t t4t_gmsg[MUTATE_GUARD + T4T_CAP + MUTATE_GUARD];
#define T4T_MSG_AT (&t4t_gmsg[MUTATE_GUARD])
static size_t t4t_len;
NFCS_CE_T4T_DEFINE(mut_t4t, &ce_id_t2t, T4T_MSG_AT, T4T_CAP, &t4t_len, false);

static uint8_t t4t_gtx[MUTATE_GUARD + T4T_FRAME + MUTATE_GUARD];
#define T4T_TX_AT (&t4t_gtx[MUTATE_GUARD])

/* I-blocks, block number 0: SELECT by name, SELECT E104h, UpdateBinary of NLEN and data. */
static const uint8_t sel_app[] = {0x02, 0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2,
				  0x76, 0x00, 0x00, 0x85, 0x01, 0x01, 0x00};
static const uint8_t sel_file[] = {0x03, 0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x04};

struct t4t_seed {
	uint8_t frame[16];
	size_t len;
	size_t len_at;
};

/* The frame after the selections: block number 0 again. */
static const struct t4t_seed t4t_seeds[] = {
	/* UpdateBinary at 0: NLEN 0003h and a message (Lc at 5). */
	{{0x02, 0x00, 0xD6, 0x00, 0x00, 0x05, 0x00, 0x03, 0xD0, 0x00, 0x00}, 11U, 5U},
	/* ReadBinary at 0, Le 0Fh. */
	{{0x02, 0x00, 0xB0, 0x00, 0x00, 0x0F}, 6U, 5U},
	/* A chained I-block, R(NAK), S(DESELECT), and PPS (first frame after the ATS only). */
	{{0x12, 0x00, 0xD6, 0x00, 0x02}, 5U, MUTATE_NO_LEN},
	{{0xB2}, 1U, MUTATE_NO_LEN},
	{{0xC2}, 1U, MUTATE_NO_LEN},
	{{0xD0, 0x11, 0x00}, 3U, MUTATE_NO_LEN},
	/* RATS. */
	{{0xE0, 0x80}, 2U, 1U},
};

static enum nfcs_ce_isodep_result t4t_frame(const uint8_t *rx, size_t len, uint32_t n)
{
	struct nfcs_ce_isodep_out out = {0};
	enum nfcs_ce_isodep_result r;

	r = nfcs_ce_isodep_frame(&mut_t4t, rx, len * 8U, T4T_TX_AT, &out);
	zassert_true(mutate_guard_ok(T4T_TX_AT, T4T_FRAME), "variant %u: answer overrun", n);
	zassert_true(mutate_guard_ok(T4T_MSG_AT, T4T_CAP), "variant %u: message overrun", n);
	zassert_true(t4t_len <= T4T_CAP, "variant %u: length %zu", n, t4t_len);
	if ((r == NFCS_CE_ISODEP_SEND) || (r == NFCS_CE_ISODEP_SEND_SLEEP)) {
		zassert_true(out.len <= T4T_FRAME, "variant %u: answer of %zu bytes", n, out.len);
	}
	if (r == NFCS_CE_ISODEP_SEND) {
		/* As the engine does once the answer has gone out. */
		nfcs_ce_isodep_sent(&mut_t4t);
	}
	return r;
}

ZTEST(ce_mutate, test_iso_dep_and_type_4_frames)
{
	const uint8_t rats[2] = {0xE0, 0x80};
	struct mutate m;
	uint8_t frame[16];
	size_t len;

	mutate_init(&m);
	memset(T4T_MSG_AT, 0, T4T_CAP);
	mutate_guard_set(T4T_MSG_AT, T4T_CAP);
	t4t_len = 0U;
	zassert_ok(nfcs_ce_isodep_start(&mut_t4t, T4T_FRAME, CE_REPLY_US));
	for (uint32_t n = 0U; n < MUTATE_N; n++) {
		const struct t4t_seed *s = &t4t_seeds[n % ARRAY_SIZE(t4t_seeds)];

		mutate_guard_set(T4T_TX_AT, T4T_FRAME);
		nfcs_ce_isodep_activated(&mut_t4t);
		zassert_equal(t4t_frame(rats, sizeof(rats), n), NFCS_CE_ISODEP_SEND);
		if (s->frame[0] != 0xD0U) {
			/* The PPS seed is the first frame after the ATS; the others follow SELECTs.
			 */
			zassert_equal(t4t_frame(sel_app, sizeof(sel_app), n), NFCS_CE_ISODEP_SEND);
			zassert_equal(t4t_frame(sel_file, sizeof(sel_file), n),
				      NFCS_CE_ISODEP_SEND);
		}
		len = mutate_variant(&m, s->frame, s->len, s->len_at, frame, n);
		(void)t4t_frame(frame, len, n);
	}
}
#endif /* CONFIG_NFC_STACK_CE_T4T */

ZTEST_SUITE(ce_mutate, NULL, NULL, ce_before, ce_after, NULL);
