/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Tables 8, 12, 13, 18, 20 (detection,
 *          collision resolution, selection), 54 and 58 (RATS, ATS), 75 (I-block PCB);
 *          NFC Forum Type 2 Tag Operation 1.1 section 5 (READ, WRITE, ACK); ISO/IEC
 *          14443-4:2018 section 7.6.4 (Rules C and D)
 */

/*
 * The provider against card models of <nfc_stack/test/card_model.h> on the
 * emulated chip's antenna: what a reader's frames of rf.h get from a Type 2
 * card, an ISO-DEP card and a frame-level card, damaged and missing answers
 * included.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/test/card_model.h>

#include "st25r3916_emul.h"
#include "target.h"

#define CHIP_NODE DT_NODELABEL(nfc)

static const struct nfcs_rf *const rf = NFCS_RF_DT_GET(CHIP_NODE);
static const struct device *const chip = DEVICE_DT_GET(CHIP_NODE);

/* Wait far above FDT_A,LISTEN,MIN (Digital 2.3 Table 22); chosen. */
#define FWT_FC 65536U

static struct nfcs_card_model card;
static uint8_t mem[64];
static uint8_t rx[300];
static const struct nfcs_card_model_a t2_id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x00U,
	.nfcid1 = {0x04U, 0x10U, 0x20U, 0x30U, 0x40U, 0x50U, 0x60U},
	.nfcid1_len = 7U,
};
static const struct nfcs_card_model_a iso_id = {
	.sens_res = {0x04U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1 = {0x08U, 0x11U, 0x22U, 0x33U},
	.nfcid1_len = 4U,
	.fwi = 6U,
};

static void before(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	target_far_end_reset();
	st25r3916_emul_listeners_clear(target_emul);
}

static void after(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_rf_release(rf);
	(void)nfcs_card_model_remove(chip);
}

ZTEST_SUITE(rf_st25r3916_card_model, NULL, NULL, before, after, NULL);

static int xfer(uint32_t flags, const uint8_t *tx, size_t tx_bits, size_t *rx_bits)
{
	struct nfcs_rf_frame f = {
		.flags = flags,
		.tx = tx,
		.tx_bits = tx_bits,
		.fwt_fc = FWT_FC,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	int ret = nfcs_rf_transceive(rf, &f);

	*rx_bits = f.rx_bits;
	return ret;
}

static void poll_a(void)
{
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				    NFCS_BITRATE_106));
	zassert_ok(nfcs_rf_field(rf, true));
}

/* SENS_REQ, then SDD_REQ and SEL_REQ at each level; returns SEL_RES. Digital 2.3 6.7. */
static uint8_t activate(const struct nfcs_card_model_a *a)
{
	static const uint8_t sel_cmd[2] = {0x93U, 0x95U};
	const uint8_t sens = 0x26U;
	const uint8_t levels = (a->nfcid1_len == 4U) ? 1U : 2U;
	size_t bits;

	zassert_ok(xfer(NFCS_RF_SHORT_FRAME, &sens, 7U, &bits));
	zassert_equal(bits, 16U);
	zassert_mem_equal(rx, a->sens_res, 2);
	for (uint8_t l = 0U; l < levels; l++) {
		const uint8_t sdd[2] = {sel_cmd[l], 0x20U};
		uint8_t sel[7] = {sel_cmd[l], 0x70U};

		zassert_ok(xfer(NFCS_RF_SDD_FRAME, sdd, 16U, &bits));
		zassert_equal(bits, 40U);
		if (l + 1U < levels) {
			zassert_equal(rx[0], 0x88U, "cascade tag");
			zassert_mem_equal(&rx[1], a->nfcid1, 3);
		} else {
			zassert_mem_equal(rx, &a->nfcid1[3U * l], 4);
		}
		(void)memcpy(&sel[2], rx, 5);
		zassert_ok(xfer(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, sel, 56U, &bits));
		zassert_equal(bits, 8U);
	}
	return rx[0];
}

ZTEST(rf_st25r3916_card_model, test_t2t_activation_read_write)
{
	static const uint8_t read[2] = {0x30U, 0x02U};
	static const uint8_t write[6] = {0xA2U, 0x06U, 0xDEU, 0xADU, 0xBEU, 0xEFU};
	size_t bits;

	for (size_t i = 0U; i < sizeof(mem); i++) {
		mem[i] = (uint8_t)(0xA0U ^ i);
	}
	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, mem, sizeof(mem), false));
	zassert_ok(nfcs_card_model_place(chip, &card));
	poll_a();
	zassert_equal(activate(&t2_id), 0x00U);
	zassert_ok(xfer(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, read, 16U, &bits));
	zassert_equal(bits, 128U);
	zassert_mem_equal(rx, &mem[8], 16);
	zassert_ok(xfer(NFCS_RF_TX_CRC, write, 48U, &bits));
	zassert_equal(bits, 4U, "ACK is 4 bits");
	zassert_equal(rx[0] & 0x0FU, 0x0AU);
	zassert_mem_equal(&mem[24], &write[2], 4);
}

ZTEST(rf_st25r3916_card_model, test_isodep_rats_and_apdu)
{
	static const uint8_t rats[2] = {0xE0U, 0x80U};
	static const uint8_t sel_app[] = {0x02U, 0x00U, 0xA4U, 0x04U, 0x00U, 0x07U, 0xD2U,
					  0x76U, 0x00U, 0x00U, 0x85U, 0x01U, 0x01U, 0x00U};
	static uint8_t file[32];
	static struct nfcs_card_model_t4t t4;
	size_t bits;

	zassert_ok(nfcs_card_model_t4t_init(&t4, file, sizeof(file), false));
	zassert_ok(nfcs_card_model_init_apdu(&card, &iso_id, nfcs_card_model_t4t_apdu, &t4));
	zassert_ok(nfcs_card_model_place(chip, &card));
	poll_a();
	zassert_equal(activate(&iso_id), 0x20U);
	zassert_ok(xfer(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, rats, 16U, &bits));
	zassert_equal(bits, 5U * 8U, "TL T0 TA TB TC");
	zassert_equal(rx[0], 5U);
	zassert_equal(rx[3], 0x60U, "FWI 6");
	zassert_ok(xfer(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, sel_app, sizeof(sel_app) * 8U, &bits));
	zassert_equal(bits, 3U * 8U);
	zassert_equal(rx[0], 0x02U, "Rules C, D");
	zassert_equal(rx[1], 0x90U);
	zassert_equal(rx[2], 0x00U);
}

static enum nfcs_card_model_action nak_all(void *user, const uint8_t *cmd, size_t cmd_len,
					   uint8_t *rsp, size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp_cap);
	rsp[0] = 0x05U;
	*rsp_bits = 4U;
	return NFCS_CARD_MODEL_SEND;
}

ZTEST(rf_st25r3916_card_model, test_frame_card_short_answer)
{
	static const uint8_t cmd[2] = {0x60U, 0x00U};
	size_t bits;

	zassert_ok(nfcs_card_model_init_frame(&card, &t2_id, nak_all, NULL));
	zassert_ok(nfcs_card_model_place(chip, &card));
	poll_a();
	zassert_equal(activate(&t2_id), 0x00U);
	zassert_ok(xfer(NFCS_RF_TX_CRC, cmd, 16U, &bits));
	zassert_equal(bits, 4U);
	zassert_equal(rx[0] & 0x0FU, 0x05U);
}

ZTEST(rf_st25r3916_card_model, test_faults_reach_the_reader)
{
	static const uint8_t read[2] = {0x30U, 0x00U};
	size_t bits;

	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, mem, sizeof(mem), false));
	zassert_ok(nfcs_card_model_place(chip, &card));
	poll_a();
	zassert_equal(activate(&t2_id), 0x00U);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_CORRUPT, 0U, 1U);
	zassert_equal(xfer(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, read, 16U, &bits), -EBADMSG);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_SILENT, 0U, 1U);
	zassert_equal(xfer(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC, read, 16U, &bits), -ETIMEDOUT);
}

ZTEST(rf_st25r3916_card_model, test_removed_card_is_silent)
{
	const uint8_t sens = 0x26U;
	size_t bits;

	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, mem, sizeof(mem), false));
	zassert_ok(nfcs_card_model_place(chip, &card));
	poll_a();
	zassert_ok(xfer(NFCS_RF_SHORT_FRAME, &sens, 7U, &bits));
	zassert_ok(nfcs_card_model_remove(chip));
	zassert_equal(xfer(NFCS_RF_SHORT_FRAME, &sens, 7U, &bits), -ETIMEDOUT);
	zassert_ok(nfcs_card_model_place(chip, &card), "back on the antenna");
	zassert_ok(xfer(NFCS_RF_SHORT_FRAME, &sens, 7U, &bits));
	zassert_equal(bits, 16U);
}
