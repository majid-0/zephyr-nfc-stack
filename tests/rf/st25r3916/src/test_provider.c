/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3.4 (Bit Oriented SDD Frame),
 *          6.4 (CRC_A), 6.7.1 and Tables 8, 12 to 15 and 18 (SENS_REQ, SDD_REQ, SEL_CMD, SEL_PAR,
 *          SEL_REQ), Tables 22, 23 (FDT_A,LISTEN,MIN); NFC Forum Type 2 Tag Operation 1.1
 *          section 5 (READ, Table 3);
 *          ST DS12484 Rev 8 and DS13541 Rev 11, section 4.3.1 (FIFO), Tables 48 to 51
 */

/*
 * The ST25R3916 provider's own cases: its capability values, how each frame
 * option of rf.h reaches the chip layer and comes back, cards that a reader
 * really activates, the chip's limits, power, and the one-user rule between
 * the provider and the digital backend.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#include "backend.h"
#include "mutate.h"
#include "nfca_card.h"
#include "nfca_card_emul.h"
#include "rf_provider.h"
#include "st25r3916_emul.h"
#include "st25r3916_emul_bfv.h"
#include "st25r3916_emul_listen.h"
#include "st25r3916_reg.h"
#include "target.h"

#define CHIP_NODE DT_NODELABEL(nfc)

static const struct nfcs_rf *const rf = NFCS_RF_DT_GET(CHIP_NODE);
static const struct nfcs_rf *const rf2 = NFCS_RF_DT_GET(DT_NODELABEL(nfc2));
static const struct nfcs_rf *const rf_unready = NFCS_RF_DT_GET(DT_NODELABEL(nfc_unready));
static const struct device *const chip = DEVICE_DT_GET(CHIP_NODE);

#define test_be NFCS_BACKEND_DT_NAME(CHIP_NODE)
extern const struct nfcs_backend test_be;

/*
 * SENS_REQ (Digital 2.3 Table 8); SEL_CMD of cascade level 1 (Table 13); SEL_PAR
 * of an SDD_REQ with no NFCID1 bit and of a SEL_REQ (section 6.7.1, Tables 12,
 * 14, 15 and 18).
 */
#define SENS_REQ   0x26U
#define SEL_CMD_1  0x93U
#define NVB_EMPTY  0x20U
#define NVB_SELECT 0x70U
/* READ. Type 2 Tag Operation 1.1 section 5, Table 3. */
#define T2T_READ   0x30U

/* A wait of 4096/fc, far above FDT_A,LISTEN,MIN (Digital 2.3 Table 22). Chosen. */
#define FWT_FC 4096U

/* CRC_A preset, low byte first on air. Digital 2.3 section 6.4. */
#define CRC_A_PRESET 0x6363U

/* Values the provider states, written out so that a changed one fails here. */
/* FIFO of 512 bytes (DS12484 section 4.3.1); an answer received whole fills it. */
#define DOC_MAX_FRAME 512U
/* 65535 steps of 4096/fc (DS12484 Tables 49 and 50). */
#define DOC_FWT_MAX   (65535U * 4096U)
/* The mask receive time, 12 steps of 64/fc (DS12484 Table 48), tuned on the bench. */
#define DOC_MASK_FC   768U
/* The shortest wait the provider loads: FDT_A,LISTEN,MIN after a 1 (Digital 2.3 Table 22). */
#define DOC_FWT_FLOOR 1236U
/* The chip's detection delay the chip layer adds, 4 x 128/fc (st25r3916.h). */
#define DOC_DETECT_FC 512U

static struct nfca_card cards[2];
static struct nfca_card_config cfgs[2];
static uint8_t memory[2][64];
static uint8_t rx[600];

/* Mutated NFC-F listen frames per run; each goes through the emulated air. */
#define LEN_VARIANTS 200U

static void provider_before(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	(void)nfcs_rf_release(rf2);
	(void)test_be.api->stop(&test_be);
	target_far_end_reset();
	st25r3916_emul_listeners_clear(target_emul);
}

static void provider_after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	(void)test_be.api->stop(&test_be);
	(void)nfcs_rf_detach(rf);
	st25r3916_emul_listeners_clear(target_emul);
	st25r3916_emul_answer_clear(target_emul);
	st25r3916_emul_rf_faults(target_emul, 0U);
}

ZTEST_SUITE(rf_st25r3916, NULL, NULL, provider_before, provider_after, NULL);

static void poll_a(const struct nfcs_rf *r)
{
	zassert_ok(nfcs_rf_claim(r));
	zassert_ok(nfcs_rf_set_mode(r, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(nfcs_rf_field(r, true));
}

static void card_add(size_t i, const uint8_t nfcid1[4])
{
	memset(&cfgs[i], 0, sizeof(cfgs[i]));
	memcpy(cfgs[i].nfcid1, nfcid1, 4);
	cfgs[i].nfcid1_len = 4;
	/* Single-size NFCID1, bit frame SDD b1 (Digital 2.3 Table 10); a Type 2 platform. */
	cfgs[i].sens_res[0] = 0x01;
	cfgs[i].sel_res = NFCA_CARD_SEL_RES_T2T;
	for (size_t b = 0; b < sizeof(memory[i]); b++) {
		memory[i][b] = (uint8_t)(b + 0x40U * i + 1U);
	}
	cfgs[i].memory = memory[i];
	cfgs[i].memory_size = sizeof(memory[i]);
	nfca_card_init(&cards[i], &cfgs[i]);
	zassert_ok(nfca_card_emul_attach(target_emul, &cards[i]));
}

static int xfer(struct nfcs_rf_frame *f)
{
	return nfcs_rf_transceive(rf, f);
}

static struct nfcs_rf_frame frame_of(uint32_t flags, const uint8_t *tx, size_t tx_bits)
{
	return (struct nfcs_rf_frame){
		.flags = flags,
		.tx = tx,
		.tx_bits = tx_bits,
		.fwt_fc = FWT_FC,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
}

/* Bits @p from to @p from + @p n - 1 of @p in, from bit 0 of out[0]. */
static void bits_from(const uint8_t *in, size_t from, size_t n, uint8_t *out)
{
	memset(out, 0, DIV_ROUND_UP(n, 8U));
	for (size_t i = 0; i < n; i++) {
		size_t s = from + i;

		if ((in[s / 8U] >> (s % 8U)) & 1U) {
			out[i / 8U] |= (uint8_t)BIT(i % 8U);
		}
	}
}

static struct st25r3916_emul_rf_frame last_rec(void)
{
	struct st25r3916_emul_rf_frame rec;

	zassert_ok(st25r3916_emul_rf_frame_get(target_emul, 0, &rec));
	return rec;
}

ZTEST(rf_st25r3916, test_capabilities)
{
	zassert_ok(nfcs_rf_provider_check(rf));
	zassert_ok(nfcs_rf_provider_check(rf2));
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, t), NFCS_TIER_RF, "tech %d", t);
	}
	/* Listen NFC-A, and NFC-F with its option: target modes ISO14443A and FeliCa only. */
	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A), NFCS_TIER_RF);
	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_B), 0U);
	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_V), 0U);
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_F), NFCS_TIER_RF);
	/* FeliCa at fc/64 and fc/32 (DS12484 Table 26). */
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, NFCS_TECH_F),
		      BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424));
#else
	/* Without the option the table offers no NFC-F listen. */
	zassert_equal(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_F), 0U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, NFCS_TECH_F), 0U);
#endif
	zassert_true(nfcs_rf_has(rf, NFCS_RF_FEAT_DIRECT_CLAIM));
	zassert_true(nfcs_rf_has(rf, NFCS_RF_FEAT_COLLISION_POS));
	zassert_true(nfcs_rf_has(rf, NFCS_RF_FEAT_POLL_CALLER_PARITY));
	/* Low-power card detection: the chip's Wake-up mode (DS12484 section 4.2.5). */
	zassert_true(nfcs_rf_has(rf, NFCS_RF_FEAT_LPCD));
	/* The chip answers collision resolution itself and reports the field (section 4.2.14). */
	zassert_true(nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD));
	zassert_true(nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_EXACT_A));
	zassert_true(nfcs_rf_has(rf, NFCS_RF_FEAT_FIELD_INFO));
	/* Caller parity in listen: reader modes only (DS12484 and DS13541 4.5.6, fn 1). */
	zassert_false(nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_CALLER_PARITY));
	/* HLTA is the host's (section 4.2.14): no automatic sleep. */
	zassert_false(nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SLEEP));
	/* The size is NFC_STACK_RF_FRAME_MAX; at its default it is the 512-byte FIFO. */
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_A),
		      CONFIG_NFC_STACK_RF_FRAME_MAX);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_B),
		      CONFIG_NFC_STACK_RF_FRAME_MAX);
	zassert_equal(CONFIG_NFC_STACK_RF_FRAME_MAX, DOC_MAX_FRAME);
	/* The frame image holds a frame of the limit with its CRC, the NFC-F and NFC-V frames too.
	 */
	zassert_true(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_A) <=
		     ST25R3916_FRAME_IMAGE_SIZE);
	zassert_true(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_F) + 2U <=
		     ST25R3916_FRAME_IMAGE_SIZE);
	zassert_true(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_V) + 2U <=
		     ST25R3916_POLL_V_FRAME_MAX);
	/* NFC-F: the largest LEN, 255 (Digital 2.3 Req 8.4.1.3); NFC-V: 127 less CRC_V. */
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_F), 255U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_V), 125U);
	/* 455 bytes of 9 bits in the 512-byte FIFO (DS12484 and DS13541 section 4.3.1). */
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY, NFCS_TECH_A), 455U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY, NFCS_TECH_B), 0U);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, NFCS_TECH_B),
		      BIT(NFCS_BITRATE_106));
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, NFCS_TECH_F),
		      BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424));
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, NFCS_TECH_V),
		      BIT(NFCS_BITRATE_V_26));
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_A), DOC_FWT_MAX);
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, NFCS_TECH_A),
		      BIT(NFCS_BITRATE_106));
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_LISTEN_BITRATES, NFCS_TECH_A),
		      BIT(NFCS_BITRATE_106));
	/* nfc_id: 4 or 7 bytes (DS12484 Table 36, DS13541 Table 37). */
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_NFCID1_MAX, NFCS_TECH_A), 7U);
	/* The chip layer's reply window (st25r3916_listen.c); none for NFC-F. */
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_REPLY_US, NFCS_TECH_A),
		      CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US);
#endif
	zassert_equal(nfcs_rf_limit(rf, NFCS_RF_LIMIT_REPLY_US, NFCS_TECH_F), 0U);
	zassert_true(nfcs_rf_limit(rf, NFCS_RF_LIMIT_TRANSPORT_MS, NFCS_TECH_A) > 0U);
}

/*
 * Caller parity at the chip's limit: 455 bytes go, as a 4095-bit stream of
 * 511 FIFO bytes and 7 bits (9 bits a byte, Digital 2.3 section 6.3.3, in the
 * 512-byte FIFO, DS12484 and DS13541 section 4.3.1); 456 are -EMSGSIZE and
 * are not sent, also with NFCS_RF_NO_RX, although NFCS_RF_LIMIT_MAX_FRAME is
 * higher: the limit is NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY.
 */
ZTEST(rf_st25r3916, test_caller_parity_frame_limit)
{
	static uint8_t tx[456];
	static uint8_t par[DIV_ROUND_UP(456, 8)];
	static uint8_t rx_par[DIV_ROUND_UP(sizeof(rx), 8)];
	struct nfcs_rf_frame f;
	struct st25r3916_emul_rf_frame r;
	uint32_t sent;

	poll_a(rf);
	f = (struct nfcs_rf_frame){.flags = NFCS_RF_CALLER_PARITY | NFCS_RF_NO_RX,
				   .tx = tx,
				   .tx_bits = 8U * 455U,
				   .tx_par = par};
	zassert_ok(xfer(&f));
	r = last_rec();
	zassert_true(r.no_tx_par && r.no_rx_par);
	zassert_equal(r.cmd, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
	zassert_equal(r.ntx, 511U);
	zassert_equal(r.last_bits, 7U);

	sent = st25r3916_emul_rf_frame_count(target_emul);
	f.tx_bits = 8U * 456U;
	zassert_equal(xfer(&f), -EMSGSIZE);
	f = (struct nfcs_rf_frame){.flags = NFCS_RF_CALLER_PARITY,
				   .tx = tx,
				   .tx_bits = 8U * 456U,
				   .tx_par = par,
				   .fwt_fc = FWT_FC,
				   .rx = rx,
				   .rx_cap = sizeof(rx),
				   .rx_par = rx_par};
	zassert_equal(xfer(&f), -EMSGSIZE);
	zassert_equal(st25r3916_emul_rf_frame_count(target_emul), sent);
}

/* Mode definition of an NFC-A reader: targ 0, om 0001b (DS12484 Tables 22, 23). */
#define MODE_READER 0x08U

ZTEST(rf_st25r3916, test_poll_after_listen_is_a_reader_again)
{
	static const uint8_t id[4] = {0x01, 0x02, 0x03, 0x04};
	static const uint8_t sens_req = SENS_REQ;
	uint32_t violations = st25r3916_emul_violations(target_emul);
	struct nfcs_rf_frame f = {
		.flags = NFCS_RF_SHORT_FRAME,
		.tx = &sens_req,
		.tx_bits = 7U,
		.fwt_fc = FWT_FC,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	uint8_t mode = 0U;

	card_add(0, id);
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION, &mode));
	zassert_true((mode & ST25R3916_BIT_TARG) != 0U);
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION, &mode));
	zassert_equal(mode, MODE_READER, "mode %02x", mode);
	zassert_ok(nfcs_rf_field(rf, true));
	zassert_ok(nfcs_rf_transceive(rf, &f));
	zassert_equal(f.rx_bits, 16U);
	zassert_ok(nfcs_rf_release(rf));
	zassert_equal(st25r3916_emul_violations(target_emul), violations, "%s",
		      st25r3916_emul_violation_reason(target_emul));
}

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
ZTEST(rf_st25r3916, test_listen_f_needs_one_rate_both_ways)
{
	zassert_ok(nfcs_rf_claim(rf));
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_F, NFCS_BITRATE_212,
				       NFCS_BITRATE_424),
		      -ENOTSUP);
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_F, NFCS_BITRATE_424,
				    NFCS_BITRATE_424));
	zassert_ok(nfcs_rf_release(rf));
}

/* CRC_F is compared by the provider (Digital 2.3 Req 8.4.1.8): a frame that fails is dropped. */
ZTEST(rf_st25r3916, test_listen_f_frame_with_bad_crc_f_is_dropped)
{
	static const struct nfcs_listen_f id = {
		.system_code = {0x12, 0xFC},
		.nfcid2 = {0x02, 0xFE, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
		.pad = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
	};
	/* SENSF_REQ for any System Code, one slot (Digital 2.3 Table 42). */
	static const uint8_t sensf_req[6] = {0x06, 0x00, 0xFF, 0xFF, 0x00, 0x00};
	static const uint8_t good[4] = {0x04, 0x06, 0xAA, 0xBB};
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};

	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_F, NFCS_BITRATE_212,
				    NFCS_BITRATE_212));
	zassert_ok(nfcs_rf_listen_start_f(rf, &id));
	st25r3916_emul_reader_field(target_emul, true);
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_FIELD);
	zassert_ok(st25r3916_emul_reader_send_f(target_emul, sensf_req, sizeof(sensf_req),
						ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_ACTIVATED);

	zassert_ok(st25r3916_emul_reader_send_f(
		target_emul, good, sizeof(good),
		ST25R3916_EMUL_READER_CRC | ST25R3916_EMUL_READER_BAD_CRC, NULL, 0U, NULL));
	zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_MSEC(50)), -EAGAIN);

	/* The receiver is armed again: a frame with the right CRC_F is delivered, CRC_F off. */
	zassert_ok(st25r3916_emul_reader_send_f(target_emul, good, sizeof(good),
						ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_DATA);
	zassert_equal(evt.rx_bits, 8U * sizeof(good));
	zassert_mem_equal(rx, good, sizeof(good));
	zassert_ok(nfcs_rf_release(rf));
}

/*
 * A frame whose LEN byte differs from its length is refused (Digital 2.3 Req 8.4.1.6: LEN is the
 * number of bytes of the frame, itself counted, CRC_F not): dropped, the receiver armed again.
 * Mutated frames, fixed seed: those whose LEN still equals their length are delivered.
 */
ZTEST(rf_st25r3916, test_listen_f_frame_whose_len_differs_is_dropped)
{
	static const struct nfcs_listen_f id = {
		.system_code = {0x12, 0xFC},
		.nfcid2 = {0x02, 0xFE, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
		.pad = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
	};
	static const uint8_t sensf_req[6] = {0x06, 0x00, 0xFF, 0xFF, 0x00, 0x00};
	static const uint8_t good[4] = {0x04, 0x06, 0xAA, 0xBB};
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};
	uint8_t frame[sizeof(good)];
	struct mutate m;
	uint32_t delivered = 0U;
	uint32_t dropped = 0U;

	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_F, NFCS_BITRATE_212,
				    NFCS_BITRATE_212));
	zassert_ok(nfcs_rf_listen_start_f(rf, &id));
	st25r3916_emul_reader_field(target_emul, true);
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_ok(st25r3916_emul_reader_send_f(target_emul, sensf_req, sizeof(sensf_req),
						ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_ACTIVATED);

	mutate_init(&m);
	for (uint32_t n = 0U; n < LEN_VARIANTS; n++) {
		const size_t len = mutate_variant(&m, good, sizeof(good), 0U, frame, n);
		const bool ok = (len > 0U) && (frame[0] == len);

		/* The emulated air takes a frame of LEN and one payload byte at least. */
		if (len < 2U) {
			continue;
		}
		zassert_ok(st25r3916_emul_reader_send_f(target_emul, frame, len,
							ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
		if (ok) {
			zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)), "variant %u", n);
			zassert_equal(evt.type, NFCS_RF_LISTEN_DATA, "variant %u", n);
			zassert_equal(evt.rx_bits, 8U * len, "variant %u", n);
			zassert_mem_equal(rx, frame, len, "variant %u", n);
			/* Left unanswered, the listener waits for the next frame. */
			zassert_ok(nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP), "variant %u", n);
			delivered++;
		} else {
			zassert_equal(nfcs_rf_listen_wait(rf, &evt, K_MSEC(5)), -EAGAIN,
				      "variant %u: LEN %u in a frame of %zu delivered", n, frame[0],
				      len);
			dropped++;
		}
	}
	/* Both outcomes were exercised, the dropped ones the more. */
	zassert_true(delivered > 0U);
	zassert_true(dropped > delivered);
	zassert_ok(nfcs_rf_release(rf));
}
#endif

ZTEST(rf_st25r3916, test_release_after_listen_leaves_a_reader)
{
	static const struct nfcs_listen_a id = {
		.sens_res = {0x04, 0x00},
		.sel_res = 0x00,
		.nfcid1_len = 4U,
		.nfcid1 = {0x01, 0x02, 0x03, 0x04},
	};
	uint8_t mode = 0U;

	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(nfcs_rf_listen_start_a(rf, &id, 0U));
	zassert_ok(nfcs_rf_release(rf));
	zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION, &mode));
	zassert_equal(mode, MODE_READER, "mode %02x", mode);
}

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
/*
 * rf.h: only a change of role or technology stops a listener. The same listen
 * mode set again while listening leaves the listener as it is, as rf.c records
 * it: the reader's field is still seen (finding 27).
 */
ZTEST(rf_st25r3916, test_same_listen_mode_again_keeps_the_listener)
{
	static const struct nfcs_listen_a id = {
		.sens_res = {0x04, 0x00},
		.sel_res = 0x00,
		.nfcid1_len = 4U,
		.nfcid1 = {0x01, 0x02, 0x03, 0x04},
	};
	uint8_t rx[16];
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};

	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(nfcs_rf_listen_start_a(rf, &id, 0U));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	st25r3916_emul_reader_field(target_emul, true);
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_FIELD);
	zassert_ok(st25r3916_emul_reader_activate(target_emul, false, NULL, NULL, NULL));
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_ACTIVATED);
	st25r3916_emul_reader_field(target_emul, false);
}

/* Listening on NFC-A, activated, with a frame for the caller (READ 04h). */
static void listen_a_with_a_frame(struct nfcs_rf_listen_evt *evt)
{
	static const struct nfcs_listen_a id = {
		.sens_res = {0x44, 0x00},
		.sel_res = 0x00,
		.nfcid1_len = 7U,
		.nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
	};

	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(nfcs_rf_listen_start_a(rf, &id, 0U));
	st25r3916_emul_reader_field(target_emul, true);
	zassert_ok(nfcs_rf_listen_wait(rf, evt, K_MSEC(200)));
	zassert_equal(evt->type, NFCS_RF_LISTEN_FIELD);
	zassert_ok(st25r3916_emul_reader_activate(target_emul, false, NULL, NULL, NULL));
	zassert_ok(nfcs_rf_listen_wait(rf, evt, K_MSEC(200)));
	zassert_equal(evt->type, NFCS_RF_LISTEN_ACTIVATED);
}

static void read_cmd_in(struct nfcs_rf_listen_evt *evt)
{
	static const uint8_t read4[2] = {0x30, 0x04};

	zassert_ok(st25r3916_emul_reader_send(target_emul, read4, 16U, ST25R3916_EMUL_READER_CRC,
					      NULL, 0U, NULL));
	zassert_ok(nfcs_rf_listen_wait(rf, evt, K_MSEC(200)));
	zassert_equal(evt->type, NFCS_RF_LISTEN_DATA);
}

static const uint8_t page[4] = {0xDE, 0xAD, 0xBE, 0xEF};

/*
 * An answer later than NFCS_RF_LIMIT_REPLY_US is -ETIMEDOUT (rf.h): nothing
 * sent, the frame no longer waits, and the session goes on: the reader's
 * retry is heard and answered.
 */
ZTEST(rf_st25r3916, test_listen_late_answer_is_etimedout_and_the_session_goes_on)
{
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};
	struct nfcs_rf_frame a = {.flags = NFCS_RF_TX_CRC, .tx = page, .tx_bits = 32U};
	uint32_t before;

	listen_a_with_a_frame(&evt);
	read_cmd_in(&evt);
	before = st25r3916_emul_reader_frame_count(target_emul);
	k_busy_wait(nfcs_rf_limit(rf, NFCS_RF_LIMIT_REPLY_US, NFCS_TECH_A) + 1000U);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -ETIMEDOUT);
	zassert_equal(st25r3916_emul_reader_frame_count(target_emul), before);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -EBUSY);

	read_cmd_in(&evt);
	zassert_ok(nfcs_rf_listen_send(rf, &a));
	zassert_equal(st25r3916_emul_reader_frame_count(target_emul), before + 1U);
	zassert_ok(nfcs_rf_release(rf));
}

/*
 * The field went before the answer: -ETIMEDOUT, nothing sent, and the next
 * waits report the deactivation and the field off (rf.h order).
 */
ZTEST(rf_st25r3916, test_listen_answer_after_the_field_went_is_etimedout)
{
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};
	struct nfcs_rf_frame a = {
		.flags = NFCS_RF_TX_CRC | NFCS_RF_THEN_SLEEP, .tx = page, .tx_bits = 32U};
	uint32_t before;

	listen_a_with_a_frame(&evt);
	read_cmd_in(&evt);
	before = st25r3916_emul_reader_frame_count(target_emul);
	st25r3916_emul_reader_field(target_emul, false);
	zassert_equal(nfcs_rf_listen_send(rf, &a), -ETIMEDOUT);
	zassert_equal(st25r3916_emul_reader_frame_count(target_emul), before);
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_DEACTIVATED);
	zassert_ok(nfcs_rf_listen_wait(rf, &evt, K_MSEC(200)));
	zassert_equal(evt.type, NFCS_RF_LISTEN_FIELD);
	zassert_false(evt.field_present);
	zassert_ok(nfcs_rf_release(rf));
}
#endif /* CONFIG_NFC_STACK_ST25R3916_LISTEN */

ZTEST(rf_st25r3916, test_unready_chip_is_enodev_and_second_chip_works)
{
	zassert_equal(nfcs_rf_claim(rf_unready), -ENODEV);
	zassert_equal(nfcs_rf_release(rf_unready), -EALREADY);
	nfcs_rf_abort(rf_unready);

	poll_a(rf2);
	zassert_ok(nfcs_rf_field(rf2, false));
	zassert_ok(nfcs_rf_release(rf2));
}

/* A real card, activated through the provider: SENS_REQ, SDD_REQ, SEL_REQ, then READ. */
ZTEST(rf_st25r3916, test_card_activation_and_read)
{
	static const uint8_t uid[4] = {0x04, 0x5A, 0x6B, 0x7C};
	static const uint8_t sens[1] = {SENS_REQ};
	static const uint8_t sdd[2] = {SEL_CMD_1, NVB_EMPTY};
	static const uint8_t read[2] = {T2T_READ, 0x00};
	uint8_t sel[7] = {SEL_CMD_1, NVB_SELECT};
	uint8_t bcc = uid[0] ^ uid[1] ^ uid[2] ^ uid[3];
	struct nfcs_rf_frame f;
	struct st25r3916_emul_rf_frame rec;

	card_add(0, uid);
	poll_a(rf);

	f = frame_of(NFCS_RF_SHORT_FRAME, sens, 7U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 16U);
	zassert_equal(rx[0], cfgs[0].sens_res[0]);
	rec = last_rec();
	zassert_equal(rec.cmd, ST25R3916_CMD_TRANSMIT_REQA);

	f = frame_of(NFCS_RF_SDD_FRAME, sdd, 16U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 40U);
	zassert_mem_equal(rx, uid, 4);
	zassert_equal(rx[4], bcc);
	rec = last_rec();
	zassert_true(rec.antcl && !rec.tx_crc);

	memcpy(&sel[2], uid, 4);
	sel[6] = bcc;
	f = frame_of(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, sel, 56U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 8U, "SEL_RES of %u bits", f.rx_bits);
	zassert_equal(rx[0], NFCA_CARD_SEL_RES_T2T);
	rec = last_rec();
	zassert_true(rec.tx_crc && rec.crc_check);

	f = frame_of(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, read, 16U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 128U);
	zassert_mem_equal(rx, memory[0], 16);
}

/*
 * Two cards whose NFCID1 first differ at bit 10 (byte 1, bit 2): the
 * collision position, then the split SDD_REQ that names bit 10 as 1 and the
 * rest of the one card that still answers, from bit 0 of rx[0].
 */
ZTEST(rf_st25r3916, test_two_cards_collision_then_split_sdd)
{
	static const uint8_t uid_a[4] = {0x01, 0x02, 0x03, 0x04};
	static const uint8_t uid_b[4] = {0x01, 0x06, 0x03, 0x04};
	static const uint8_t sens[1] = {SENS_REQ};
	static const uint8_t sdd[2] = {SEL_CMD_1, NVB_EMPTY};
	uint8_t stream_b[5];
	uint8_t want[4];
	/* SEL_CMD, SEL_PAR 3 bytes + 3 bits, nfcid10, bits 8 to 10 of B (Digital 2.3 Table 15). */
	uint8_t split[4] = {SEL_CMD_1, 0x33, 0x01, 0x06};
	struct nfcs_rf_frame f;

	memcpy(stream_b, uid_b, 4);
	stream_b[4] = uid_b[0] ^ uid_b[1] ^ uid_b[2] ^ uid_b[3];
	card_add(0, uid_a);
	card_add(1, uid_b);
	poll_a(rf);

	f = frame_of(NFCS_RF_SHORT_FRAME, sens, 7U);
	(void)xfer(&f);

	f = frame_of(NFCS_RF_SDD_FRAME, sdd, 16U);
	zassert_equal(xfer(&f), -EBADMSG);
	zassert_equal(f.rx_status, NFCS_RF_RX_COLLISION);
	zassert_equal(f.coll_bit, 10U, "collision at %u", f.coll_bit);
	zassert_equal(rx[0], 0x01U);
	zassert_equal(rx[1] & 0x03U, 0x02U);

	f = frame_of(NFCS_RF_SDD_FRAME, split, 27U);
	zassert_ok(xfer(&f), "rx_status 0x%x", f.rx_status);
	zassert_equal(f.rx_bits, 40U - 11U);
	bits_from(stream_b, 11U, 29U, want);
	zassert_mem_equal(rx, want, 3);
	zassert_equal(rx[3] & 0x1FU, want[3] & 0x1FU);
	zassert_equal(last_rec().last_bits, 3U);
}

ZTEST(rf_st25r3916, test_short_frames_other_than_wake_up_are_enotsup)
{
	static const uint8_t vals[3] = {0x35, 0x26, 0x52};
	struct nfcs_rf_frame f;
	uint32_t sent;

	poll_a(rf);
	sent = st25r3916_emul_rf_frame_count(target_emul);
	f = frame_of(NFCS_RF_SHORT_FRAME, &vals[0], 7U);
	zassert_equal(xfer(&f), -ENOTSUP);
	/* SENS_REQ's value in fewer bits is another frame. */
	f = frame_of(NFCS_RF_SHORT_FRAME, &vals[1], 6U);
	zassert_equal(xfer(&f), -ENOTSUP);
	f = frame_of(NFCS_RF_SHORT_FRAME | NFCS_RF_NO_RX, &vals[2], 4U);
	zassert_equal(xfer(&f), -ENOTSUP);
	zassert_equal(st25r3916_emul_rf_frame_count(target_emul), sent);
	/* Bit 7 of tx[0] is not sent: ALL_REQ with it set is still ALL_REQ. */
	{
		static const uint8_t all_req_b8[1] = {0xD2};

		f = frame_of(NFCS_RF_SHORT_FRAME | NFCS_RF_NO_RX, all_req_b8, 7U);
		zassert_ok(xfer(&f));
		zassert_equal(last_rec().cmd, ST25R3916_CMD_TRANSMIT_WUPA);
	}
}

ZTEST(rf_st25r3916, test_wait_and_mask_reach_the_chip)
{
	static const uint8_t tx[2] = {0x30, 0x00};
	struct nfcs_rf_frame f;
	struct st25r3916_emul_rf_frame rec;

	poll_a(rf);

	/* A wait above the floor: plus the detection delay, up to the 64/fc step. */
	f = frame_of(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, tx, 16U);
	f.fwt_fc = 100000U;
	zassert_equal(xfer(&f), -ETIMEDOUT);
	rec = last_rec();
	zassert_equal(rec.nrt_fc, ROUND_UP(100000U + DOC_DETECT_FC, 64U), "nrt %u", rec.nrt_fc);
	zassert_equal(rec.mrt_fc, DOC_MASK_FC);

	/* A wait below FDT_A,LISTEN,MIN is raised to it. */
	f.fwt_fc = 1U;
	zassert_equal(xfer(&f), -ETIMEDOUT);
	rec = last_rec();
	zassert_equal(rec.nrt_fc, ROUND_UP(DOC_FWT_FLOOR + DOC_DETECT_FC, 64U), "nrt %u",
		      rec.nrt_fc);

	/* The longest wait: the timer's longest count in its long step. */
	f.fwt_fc = DOC_FWT_MAX;
	f.flags |= NFCS_RF_NO_RX;
	zassert_ok(xfer(&f));
	f.flags &= ~NFCS_RF_NO_RX;
	f.fwt_fc = DOC_FWT_MAX + 1U;
	zassert_equal(xfer(&f), -EINVAL);
}

ZTEST(rf_st25r3916, test_no_rx_sends_and_takes_no_answer)
{
	static const uint8_t uid[4] = {0x04, 0x11, 0x22, 0x33};
	static const uint8_t sens[1] = {SENS_REQ};
	struct nfcs_rf_frame f = {
		.flags = NFCS_RF_SHORT_FRAME | NFCS_RF_NO_RX, .tx = sens, .tx_bits = 7U};

	uint32_t sent;

	card_add(0, uid);
	poll_a(rf);
	sent = st25r3916_emul_rf_frame_count(target_emul);
	/* The card answers; nothing is taken, and the call does not wait for it. */
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 0U);
	zassert_equal(f.rx_status, 0U);
	zassert_equal(st25r3916_emul_rf_frame_count(target_emul), sent + 1U);
}

static void scripted(const uint8_t *data, size_t len, uint8_t last_bits)
{
	const struct st25r3916_emul_answer a = {
		/* After the mask, before the shortest wait the provider loads. Chosen. */
		.delay_fc = 1000U,
		.data = data,
		.len = len,
		.last_bits = last_bits,
	};

	zassert_ok(st25r3916_emul_answer_push(target_emul, &a));
}

/* RX_CRC without TX_CRC: the chip is not asked to check; the provider checks CRC_A itself. */
ZTEST(rf_st25r3916, test_rx_crc_without_tx_crc)
{
	static const uint8_t tx[2] = {0x31, 0x42};
	uint8_t ans[4] = {0xA1, 0xB2};
	static const uint8_t ack[1] = {0x0A};
	struct nfcs_rf_frame f;

	sys_put_le16(crc16_ccitt(CRC_A_PRESET, ans, 2), &ans[2]);
	poll_a(rf);

	f = frame_of(NFCS_RF_RX_CRC, tx, 16U);
	scripted(ans, sizeof(ans), 0);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 16U);
	zassert_mem_equal(rx, ans, 2);
	zassert_false(last_rec().tx_crc);
	zassert_false(last_rec().crc_check);

	ans[3] ^= 0x01U;
	f = frame_of(NFCS_RF_RX_CRC, tx, 16U);
	scripted(ans, sizeof(ans), 0);
	memset(rx, 0, 2);
	zassert_equal(xfer(&f), -EBADMSG);
	zassert_equal(f.rx_status, NFCS_RF_RX_CRC_ERR);
	/* rf.h: rx_bits says how much of the damaged answer is at rx, the EoD not counted. */
	zassert_equal(f.rx_bits, 16U);
	zassert_mem_equal(rx, ans, 2);

	f = frame_of(NFCS_RF_RX_CRC, tx, 16U);
	scripted(ack, sizeof(ack), 4);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 4U);

	/* A whole-byte answer shorter than its CRC_A cannot be right. */
	f = frame_of(NFCS_RF_RX_CRC, tx, 16U);
	scripted(ans, 1, 0);
	zassert_equal(xfer(&f), -EBADMSG);
	zassert_equal(f.rx_status, NFCS_RF_RX_CRC_ERR);
}

ZTEST(rf_st25r3916, test_answer_longer_than_max_frame_is_emsgsize)
{
	static uint8_t big[ST25R3916_FIFO_SIZE + 1U];
	static const uint8_t tx[2] = {0x31, 0x42};
	struct nfcs_rf_frame f;

	poll_a(rf);
	f = frame_of(NFCS_RF_TX_CRC, tx, 16U);
	scripted(big, DOC_MAX_FRAME + 1U, 0);
	zassert_equal(xfer(&f), -EMSGSIZE);

	f = frame_of(NFCS_RF_TX_CRC, tx, 16U);
	scripted(big, DOC_MAX_FRAME, 0);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 8U * DOC_MAX_FRAME);
}

/* The one-user rule: a stack's backend and a direct claim never hold the chip at once. */
ZTEST(rf_st25r3916, test_backend_and_claim_exclude_each_other)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	uint32_t spi;

	poll_a(rf);
	zassert_equal(test_be.api->discovery_start(&test_be, &cfg), -EBUSY);
	/* A stop of the stack's backend leaves the claimed radio's chip alone. */
	spi = st25r3916_emul_frame_count(target_emul);
	zassert_ok(test_be.api->stop(&test_be));
	zassert_true(st25r3916_emul_field_is_on(target_emul));
	zassert_equal(st25r3916_emul_frame_count(target_emul), spi);
	zassert_ok(nfcs_rf_release(rf));

	zassert_ok(test_be.api->discovery_start(&test_be, &cfg));
	zassert_equal(nfcs_rf_claim(rf), -EBUSY);
	/* A radio abort meanwhile is not the backend's. */
	nfcs_rf_abort(rf);
	zassert_ok(test_be.api->stop(&test_be));
	zassert_ok(nfcs_rf_claim(rf));
	/* The other chip is not affected. */
	zassert_ok(nfcs_rf_claim(rf2));
}

/* The dwell the stack's power helper gives the radio between claims, in milliseconds. */
#if defined(CONFIG_NFC_STACK_PM_DWELL_MS)
#define RF_TEST_DWELL_MS CONFIG_NFC_STACK_PM_DWELL_MS
#else
#define RF_TEST_DWELL_MS 0
#endif

ZTEST(rf_st25r3916, test_power_follows_claim_and_release)
{
	enum pm_device_state state;

	poll_a(rf);
	zassert_ok(nfcs_rf_release(rf));
	zassert_false(st25r3916_emul_field_is_on(target_emul));
	if (!IS_ENABLED(CONFIG_PM_DEVICE)) {
		return;
	}
	zassert_ok(pm_device_state_get(chip, &state));
	if (IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		/*
		 * A direct claim ends with its release: suspended when the release returns, also
		 * with a dwell (rf.h, "Power").
		 */
		zassert_equal(state, PM_DEVICE_STATE_SUSPENDED);
		zassert_ok(nfcs_rf_claim(rf));
		zassert_ok(pm_device_state_get(chip, &state));
		zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
		/* The chip reset steps end with the chip awake. */
		zassert_ok(nfcs_rf_chip_reset(rf));
		zassert_ok(pm_device_state_get(chip, &state));
		zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
	} else {
		zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
	}
}

/* A stop between two claims suspends the chip: the detach ends a suspend the dwell delayed. */
ZTEST(rf_st25r3916, test_detach_finishes_a_delayed_suspend)
{
	enum pm_device_state state;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) || (RF_TEST_DWELL_MS == 0)) {
		ztest_test_skip();
		return;
	}
	zassert_ok(nfcs_rf_attach(rf));
	zassert_ok(nfcs_rf_claim_attached(rf));
	zassert_ok(nfcs_rf_release(rf));
	zassert_ok(pm_device_state_get(chip, &state));
	zassert_equal(state, PM_DEVICE_STATE_SUSPENDING);
	zassert_ok(nfcs_rf_detach(rf));
	zassert_ok(pm_device_state_get(chip, &state));
	zassert_equal(state, PM_DEVICE_STATE_SUSPENDED);
}

/*
 * A reference given back by someone else: the release that finds none counted fails, and the
 * next claim takes a reference again and resumes the chip.
 */
ZTEST(rf_st25r3916, test_claim_takes_a_reference_after_an_unbalanced_put)
{
	enum pm_device_state state;

	if (!IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
		return;
	}
	poll_a(rf);
	/* Not the stack's: an unbalanced put from outside, which suspends the chip. */
	zassert_ok(pm_device_runtime_put(chip));
	zassert_equal(nfcs_rf_release(rf), -EIO);
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(pm_device_state_get(chip, &state));
	zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
	zassert_equal(pm_device_runtime_usage(chip), 1);
}

ZTEST(rf_st25r3916, test_chip_reset_then_frames_work)
{
	static const uint8_t uid[4] = {0x04, 0x01, 0x02, 0x03};
	static const uint8_t sens[1] = {SENS_REQ};
	uint32_t violations = st25r3916_emul_violations(target_emul);
	struct nfcs_rf_frame f;

	card_add(0, uid);
	poll_a(rf);
	zassert_ok(nfcs_rf_chip_reset(rf));
	zassert_false(st25r3916_emul_field_is_on(target_emul));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(nfcs_rf_field(rf, true));
	f = frame_of(NFCS_RF_SHORT_FRAME, sens, 7U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 16U);
	zassert_equal(st25r3916_emul_violations(target_emul), violations, "%s",
		      st25r3916_emul_violation_reason(target_emul));
}

/* Whether Adjust regulators, the bring-up's own step, is among the last @p n commands. */
static bool adjusted_in_last(uint32_t n)
{
	for (uint32_t back = 0U; back < n; back++) {
		uint8_t cmd = 0U;

		if ((st25r3916_emul_cmd_get(target_emul, back, &cmd) == 0) &&
		    (cmd == ST25R3916_CMD_ADJUST_REGULATORS)) {
			return true;
		}
	}
	return false;
}

/*
 * The mild steps of the chip reset failing (here the field-off write) do not
 * stop it: the chip goes through Power-down and Ready mode again, with or
 * without device PM, and answers its identity (rf.h: the reset steps are tried
 * until one brings the chip back; finding 6).
 */
ZTEST(rf_st25r3916, test_chip_reset_power_cycles_past_a_failed_field_off)
{
	uint32_t cmds;

	poll_a(rf);
	cmds = st25r3916_emul_cmd_count(target_emul);
	/* Operation control written to en alone: the field off. */
	st25r3916_emul_fail_write(target_emul, ST25R3916_REG_OPERATION_CONTROL, 0xFFU,
				  ST25R3916_BIT_EN, 0U, 1U);
	zassert_ok(nfcs_rf_chip_reset(rf));
	st25r3916_emul_fail_write(target_emul, ST25R3916_REG_OPERATION_CONTROL, 0U, 0U, 0U, 0U);
	zassert_true(adjusted_in_last(st25r3916_emul_cmd_count(target_emul) - cmds),
		     "no power cycle");
	zassert_false(st25r3916_emul_field_is_on(target_emul));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
}

/* A second user that tries to take the chip all the time, from its own thread. */
#define THIEF_STACK_SIZE 1024
#define THIEF_PRIORITY   5

static K_THREAD_STACK_DEFINE(thief_stack, THIEF_STACK_SIZE);
static struct k_thread thief_thread;
static int thief_token;
static volatile bool thief_run;
static volatile bool thief_took;

static void thief_main(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (thief_run) {
		if (st25r3916_take(chip, &thief_token) == 0) {
			thief_took = true;
			st25r3916_give(chip, &thief_token);
		}
		k_msleep(1);
	}
}

/*
 * Without runtime PM the chip reset runs the chip's power-down and bring-up with the chip held:
 * no other user can take it at any time in between, and the radio still holds it after.
 */
ZTEST(rf_st25r3916, test_chip_reset_without_runtime_pm_never_frees_the_chip)
{
	k_tid_t tid;

	if (!IS_ENABLED(CONFIG_PM_DEVICE) || IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)) {
		ztest_test_skip();
		return;
	}
	poll_a(rf);
	/* A start-up that takes time: the other user has every chance to run meanwhile. */
	st25r3916_emul_set_osc_delay(target_emul, K_MSEC(20));
	thief_took = false;
	thief_run = true;
	tid = k_thread_create(&thief_thread, thief_stack, K_THREAD_STACK_SIZEOF(thief_stack),
			      thief_main, NULL, NULL, NULL, K_PRIO_PREEMPT(THIEF_PRIORITY), 0,
			      K_NO_WAIT);

	zassert_ok(nfcs_rf_chip_reset(rf));

	thief_run = false;
	zassert_ok(k_thread_join(tid, K_SECONDS(1)));
	st25r3916_emul_set_osc_delay(target_emul, K_MSEC(1));
	zassert_false(thief_took, "another user took the chip during the chip reset");
	zassert_equal(st25r3916_take(chip, &thief_token), -EBUSY, "the radio lost the chip");
}

static const struct nfcs_rf *timer_rf;

static void provider_abort_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	nfcs_rf_abort(timer_rf);
}

K_TIMER_DEFINE(provider_abort_timer, provider_abort_fn, NULL);

/* A working chip, no card, a long wait: an abort from an interrupt ends it within 30 ms. */
ZTEST(rf_st25r3916, test_abort_ends_a_long_wait_on_a_working_chip)
{
	static const uint8_t tx[2] = {0x30, 0x00};
	struct nfcs_rf_frame f;
	int64_t start;
	int64_t took;

	poll_a(rf);
	f = frame_of(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, tx, 16U);
	/* 1 s. */
	f.fwt_fc = ST25R3916_FC_HZ;
	timer_rf = rf;
	start = k_uptime_get();
	k_timer_start(&provider_abort_timer, K_MSEC(20), K_NO_WAIT);
	zassert_equal(xfer(&f), -ECANCELED);
	took = k_uptime_get() - start;
	zassert_true(took >= 19 && took <= 20 + 30, "returned after %lld ms", took);
	zassert_false(st25r3916_emul_rf_busy(target_emul));
	zassert_true(st25r3916_emul_field_is_on(target_emul));
	zassert_ok(nfcs_rf_reset(rf));
}

/* A V tag model for the cases below: answers INVENTORY_RES with the UID in @p ctx. */
static bool v_tag_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
			struct st25r3916_emul_card_tx *tx)
{
	const uint8_t *uid = ctx;

	if ((rx->data == NULL) || !rx->eod_ok || (rx->len < 3U) || (rx->data[1] != 0x01U)) {
		return false;
	}
	tx->data[0] = 0x00U;
	tx->data[1] = 0x00U;
	memcpy(&tx->data[2], uid, 8U);
	tx->len = 10U;
	return true;
}

/*
 * NFC-V through the provider: INVENTORY_REQ (Digital 2.3 Table 50) to two
 * tags whose UIDs first differ in bit 5 of uid[3] (the answer's byte 5, after
 * RES_FLAG and DSFID, Table 52): the first collided bit, 5 x 8 + 5 = 45, is reported
 * (rf.h, coll_bit), and with one tag the INVENTORY_RES is received.
 */
ZTEST(rf_st25r3916, test_nfc_v_collision_position)
{
	static const uint8_t uid1[8] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x04, 0xE0};
	static const uint8_t uid2[8] = {0x10, 0x20, 0x30, 0x60, 0x50, 0x60, 0x04, 0xE0};
	static const uint8_t req[3] = {0x26, 0x01, 0x00};
	struct st25r3916_emul_card c = {.tech = ST25R3916_EMUL_CARD_V, .frame = v_tag_frame};
	struct nfcs_rf_frame fr;
	uint8_t rx[16];

	st25r3916_emul_cards_clear(target_emul);
	c.ctx = (void *)uid1;
	zassert_ok(st25r3916_emul_card_add(target_emul, &c));
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_V, NFCS_BITRATE_V_26,
				    NFCS_BITRATE_V_26));
	zassert_ok(nfcs_rf_field(rf, true));
	fr = (struct nfcs_rf_frame){.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
				    .tx = req,
				    .tx_bits = 24U,
				    .fwt_fc = 8192U,
				    .rx = rx,
				    .rx_cap = sizeof(rx)};
	zassert_ok(nfcs_rf_transceive(rf, &fr));
	zassert_equal(fr.rx_bits, 80U);
	zassert_mem_equal(&rx[2], uid1, 8U);

	c.ctx = (void *)uid2;
	zassert_ok(st25r3916_emul_card_add(target_emul, &c));
	fr.rx_bits = 0U;
	zassert_equal(nfcs_rf_transceive(rf, &fr), -EBADMSG);
	zassert_equal(fr.rx_status, NFCS_RF_RX_COLLISION);
	zassert_equal(fr.coll_bit, 45U);
	zassert_ok(nfcs_rf_release(rf));
	target_far_end_reset();
}

/* NFC-F at two different rates is refused; the mode is as before. */
ZTEST(rf_st25r3916, test_nfc_f_rates_pair)
{
	zassert_ok(nfcs_rf_claim(rf));
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_F, NFCS_BITRATE_212,
				       NFCS_BITRATE_424),
		      -ENOTSUP);
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_F, NFCS_BITRATE_424,
				    NFCS_BITRATE_424));
	{
		uint8_t rate = 0U;

		/* fc/32 both ways (DS12484 Tables 25, 26). */
		zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_BIT_RATE_DEFINITION,
						  &rate));
		zassert_equal(rate, 0x22);
	}
	zassert_ok(nfcs_rf_release(rf));
}

/*
 * An abort whose chip-layer mark lands after the abort was cleared: the
 * dispatch flag is set and cleared by set_mode before the provider's
 * abort() reaches the chip layer (preemption between the two, or another
 * core). No abort is pending, so no frame may be cut short by the mark.
 */
ZTEST(rf_st25r3916, test_stale_abort_mark_before_the_frame_is_ignored)
{
	static const uint8_t uid[4] = {0x04, 0x5A, 0x6B, 0x7C};
	static const uint8_t sens[1] = {SENS_REQ};
	static const uint8_t sdd[2] = {SEL_CMD_1, NVB_EMPTY};
	struct nfcs_rf_frame f;

	card_add(0, uid);
	poll_a(rf);
	nfcs_rf_abort(rf);
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_false(nfcs_rf_abort_pending(rf));
	/* The abort's second half, late: the chip layer's mark for this radio. */
	st25r3916_abort(chip, rf->data);
	f = frame_of(NFCS_RF_SHORT_FRAME, sens, 7U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 16U);
	/* And the frame after it. */
	f = frame_of(NFCS_RF_SDD_FRAME, sdd, 16U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 40U);
	zassert_mem_equal(rx, uid, 4);
}

static void stale_mark_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	st25r3916_abort(chip, rf->data);
}

K_TIMER_DEFINE(stale_mark_timer, stale_mark_fn, NULL);

/* The same mark landing while a frame waits for its answer: not -ECANCELED. */
ZTEST(rf_st25r3916, test_stale_abort_mark_during_the_frame_is_not_ecanceled)
{
	static const uint8_t tx[2] = {0x30, 0x00};
	static const uint8_t uid[4] = {0x04, 0x5A, 0x6B, 0x7C};
	static const uint8_t sens[1] = {SENS_REQ};
	struct nfcs_rf_frame f;

	poll_a(rf);
	f = frame_of(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, tx, 16U);
	/* 100 ms, no card. */
	f.fwt_fc = ST25R3916_FC_HZ / 10U;
	k_timer_start(&stale_mark_timer, K_MSEC(20), K_NO_WAIT);
	zassert_equal(xfer(&f), -ETIMEDOUT);
	zassert_false(nfcs_rf_abort_pending(rf));
	card_add(0, uid);
	f = frame_of(NFCS_RF_SHORT_FRAME, sens, 7U);
	zassert_ok(xfer(&f));
}

/*
 * rf.h, nfcs_rf_transceive(): the call returns within fwt_fc, the air time
 * and NFCS_RF_LIMIT_TRANSPORT_MS, also when the chip stops reporting. The
 * end of the transmission never comes: the chip layer's wait runs out (its
 * margin and the system ticks it adds) and the frame is -EIO.
 */
ZTEST(rf_st25r3916, test_transport_bound_holds_when_the_chip_stops_reporting)
{
	static const uint8_t sens[1] = {SENS_REQ};
	uint32_t limit = nfcs_rf_limit(rf, NFCS_RF_LIMIT_TRANSPORT_MS, NFCS_TECH_A);
	struct nfcs_rf_frame f;
	int64_t start;
	int64_t took;

	poll_a(rf);
	st25r3916_emul_rf_faults(target_emul, ST25R3916_EMUL_RF_NO_TXE);
	f = frame_of(NFCS_RF_SHORT_FRAME, sens, 7U);
	start = k_uptime_get();
	zassert_equal(xfer(&f), -EIO);
	took = k_uptime_get() - start;
	/* FWT_FC and the air time of a short frame are below 1 ms; one more for k_uptime_get(). */
	zassert_true(took <= (int64_t)limit + 2, "returned after %lld ms, bound %u ms", took,
		     limit);
	st25r3916_emul_rf_faults(target_emul, 0U);
	zassert_ok(nfcs_rf_reset(rf));
}

/*
 * rf.h: on return from lpcd_wait the radio is in the poll mode set before.
 * After NFC-B, NFC-F at 424 kbit/s or NFC-V the chip is in that mode again,
 * not in NFC-A (finding 27).
 */
ZTEST(rf_st25r3916, test_lpcd_wait_restores_the_poll_mode_set)
{
	static const struct {
		enum nfcs_tech tech;
		enum nfcs_bitrate rate;
	} modes[] = {
		{NFCS_TECH_B, NFCS_BITRATE_106},
		{NFCS_TECH_F, NFCS_BITRATE_424},
		{NFCS_TECH_V, NFCS_BITRATE_V_26},
	};

	if (!IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_WAKE_UP)) {
		ztest_test_skip();
		return;
	}
	zassert_ok(nfcs_rf_claim(rf));
	for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
		uint8_t before[2];
		uint8_t after[2];

		zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, modes[i].tech, modes[i].rate,
					    modes[i].rate),
			   "tech %d", (int)modes[i].tech);
		zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION,
						  &before[0]));
		zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_BIT_RATE_DEFINITION,
						  &before[1]));
		zassert_equal(nfcs_rf_lpcd_wait(rf, K_MSEC(5)), -EAGAIN);
		zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_MODE_DEFINITION,
						  &after[0]));
		zassert_ok(st25r3916_emul_reg_get(target_emul, ST25R3916_REG_BIT_RATE_DEFINITION,
						  &after[1]));
		zassert_mem_equal(after, before, sizeof(before), "tech %d: %02x %02x",
				  (int)modes[i].tech, after[0], after[1]);
	}
}

/*
 * rf.h, Abort: a blocked call returns -ECANCELED within 30 ms. An abort of
 * the Wake-up mode wait must not wait for the oscillator, which may take
 * long to start (here 60 ms; the chip layer allows it 100 ms). The radio is
 * brought back to poll by the call that clears the abort.
 */
ZTEST(rf_st25r3916, test_abort_during_lpcd_does_not_wait_for_the_oscillator)
{
	static const uint8_t uid[4] = {0x04, 0x5A, 0x6B, 0x7C};
	static const uint8_t sens[1] = {SENS_REQ};
	struct nfcs_rf_frame f;
	int64_t start;
	int64_t took;

	card_add(0, uid);
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	st25r3916_emul_set_osc_delay(target_emul, K_MSEC(60));
	timer_rf = rf;
	start = k_uptime_get();
	k_timer_start(&provider_abort_timer, K_MSEC(20), K_NO_WAIT);
	zassert_equal(nfcs_rf_lpcd_wait(rf, K_SECONDS(1)), -ECANCELED);
	took = k_uptime_get() - start;
	zassert_true(took <= 20 + 30, "returned after %lld ms", took);
	/* The call that clears the abort brings the chip back; then frames work. */
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	st25r3916_emul_set_osc_delay(target_emul, K_MSEC(1));
	zassert_ok(nfcs_rf_field(rf, true));
	f = frame_of(NFCS_RF_SHORT_FRAME, sens, 7U);
	zassert_ok(xfer(&f));
	zassert_equal(f.rx_bits, 16U);
}
