/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5 (READ, WRITE, ACK, NACK);
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 5.4.2 (NDEF Tag
 *          Application Select); NFC Forum NCI 2.0 sections 8.2 and 8.3
 */

/*
 * The backend's operations against card models of
 * <nfc_stack/test/card_model.h> on the emulated PN7160's antenna: the
 * same card a test puts on the ST25R3916, found and answered through the
 * controller's Frame and ISO-DEP RF Interfaces.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/ztest.h>

#include <nfc_stack/test/card_model.h>

#include "fixture.h"

#define XFER_TIMEOUT K_MSEC(500)

static struct nfcs_card_model card;
static uint8_t mem[64];
static uint8_t file[32];
static struct nfcs_card_model_t4t t4;
static const struct nfcs_card_model_a t2_id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x00U,
	.nfcid1 = {0x04U, 0x71U, 0x72U, 0x73U, 0x74U, 0x75U, 0x76U},
	.nfcid1_len = 7U,
};
static const struct nfcs_card_model_a iso_id = {
	.sens_res = {0x04U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1 = {0x08U, 0x61U, 0x62U, 0x63U},
	.nfcid1_len = 4U,
	.fwi = 7U,
	.hist = {0x80U},
	.hist_len = 1U,
};
/* SELECT by name of the NDEF Tag Application, with Le. T4TOP Tables 10 and 11. */
static uint8_t select_app[13] = {0x00U, 0xA4U, 0x04U, 0x00U, 0x07U, 0xD2U, 0x76U};

static void after(void *f)
{
	conf_after(f);
	(void)nfcs_card_model_remove(fx_dev);
}

ZTEST_SUITE(nci_card_model, NULL, NULL, conf_before, after, NULL);

static int xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t cap, size_t *rx_len,
		uint8_t *bits)
{
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = cap,
		.timeout = XFER_TIMEOUT,
	};
	int ret = fx_be->api->exchange(fx_be, &x);

	*rx_len = x.rx_len;
	*bits = x.rx_last_bits;
	return ret;
}

static struct nfcs_target place_and_find(void)
{
	zassert_ok(nfcs_card_model_place(fx_dev, &card));
	fx_start();
	return fx_find();
}

ZTEST(nci_card_model, test_t2t_read_write_nack)
{
	static const uint8_t read[2] = {0x30U, 0x01U};
	static const uint8_t write[6] = {0xA2U, 0x05U, 1U, 2U, 3U, 4U};
	static const uint8_t write0[6] = {0xA2U, 0x00U, 1U, 2U, 3U, 4U};
	uint8_t rx[16];
	size_t n;
	uint8_t bits;
	struct nfcs_target t;

	for (size_t i = 0U; i < sizeof(mem); i++) {
		mem[i] = (uint8_t)(i * 3U);
	}
	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, mem, sizeof(mem), false));
	t = place_and_find();
	zassert_equal(t.protocol, NFCS_PROTO_T2T);
	zassert_equal(t.id_len, 7U);
	zassert_mem_equal(t.id, t2_id.nfcid1, 7);
	zassert_ok(xchg(read, sizeof(read), rx, sizeof(rx), &n, &bits));
	zassert_equal(n, 16U);
	zassert_equal(bits, 0U);
	zassert_mem_equal(rx, &mem[4], 16);
	zassert_ok(xchg(write, sizeof(write), rx, sizeof(rx), &n, &bits));
	zassert_equal(bits, 4U);
	zassert_equal(rx[0] & 0x0FU, 0x0AU);
	zassert_mem_equal(&mem[20], &write[2], 4);
	zassert_equal(xchg(write0, sizeof(write0), rx, sizeof(rx), &n, &bits), -EPROTO, "NACK");
}

ZTEST(nci_card_model, test_t2t_silent_is_timeout)
{
	static const uint8_t read[2] = {0x30U, 0x00U};
	uint8_t rx[16];
	size_t n;
	uint8_t bits;

	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, mem, sizeof(mem), false));
	(void)place_and_find();
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_SILENT, 0U, 0U);
	zassert_equal(xchg(read, sizeof(read), rx, sizeof(rx), &n, &bits), -ETIMEDOUT);
}

ZTEST(nci_card_model, test_isodep_apdu_and_faults)
{
	uint8_t rx[64];
	size_t n;
	uint8_t bits;
	struct nfcs_target t;
	struct nfcs_card_model_stats st;

	select_app[9] = 0x85U; /* D2760000 85 0101: bytes 7 and 8 stay 00h */
	select_app[10] = 0x01U;
	select_app[11] = 0x01U;
	zassert_ok(nfcs_card_model_t4t_init(&t4, file, sizeof(file), false));
	zassert_ok(nfcs_card_model_init_apdu(&card, &iso_id, nfcs_card_model_t4t_apdu, &t4));
	t = place_and_find();
	zassert_equal(t.protocol, NFCS_PROTO_ISO_DEP);
	zassert_ok(xchg(select_app, sizeof(select_app), rx, sizeof(rx), &n, &bits));
	zassert_equal(n, 2U);
	zassert_equal(rx[0], 0x90U);
	nfcs_card_model_fault(&card, NFCS_CARD_MODEL_FAULT_CORRUPT, 0U, 1U);
	zassert_true(xchg(select_app, sizeof(select_app), rx, sizeof(rx), &n, &bits) < 0,
		     "a damaged answer fails the exchange");
	nfcs_card_model_stats_get(&card, &st);
	zassert_equal(st.commands, 2U);
	zassert_equal(st.faulted, 1U);
	zassert_equal(st.activations, 1U);
}

static enum nfcs_card_model_action four_bits(void *user, const uint8_t *cmd, size_t cmd_len,
					     uint8_t *rsp, size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp_cap);
	if (cmd[0] != 0x60U) {
		return NFCS_CARD_MODEL_SILENT;
	}
	rsp[0] = 0x0AU;
	*rsp_bits = 4U;
	return NFCS_CARD_MODEL_SEND;
}

ZTEST(nci_card_model, test_frame_card)
{
	static const uint8_t cmd[1] = {0x60U};
	uint8_t rx[16];
	size_t n;
	uint8_t bits;

	zassert_ok(nfcs_card_model_init_frame(&card, &t2_id, four_bits, NULL));
	(void)place_and_find();
	zassert_ok(xchg(cmd, sizeof(cmd), rx, sizeof(rx), &n, &bits));
	zassert_equal(n, 1U);
	zassert_equal(bits, 4U);
	zassert_equal(rx[0] & 0x0FU, 0x0AU);
}

ZTEST(nci_card_model, test_empty_antenna_is_quiet)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(nfcs_card_model_init_t2t(&card, &t2_id, mem, sizeof(mem), false));
	zassert_ok(nfcs_card_model_place(fx_dev, &card));
	zassert_ok(nfcs_card_model_remove(fx_dev));
	fx_start();
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, fx_conf.quiet_timeout), -EAGAIN);
}
