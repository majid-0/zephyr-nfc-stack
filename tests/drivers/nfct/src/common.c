/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.6.3 (Table 10), 6.7.2 (NFCID1) and 6.8.2
 *          (SEL_RES)
 */

#include <errno.h>
#include <string.h>

#include "common.h"

const struct device *const t_dev = DEVICE_DT_GET(DT_NODELABEL(nfct));
volatile bool t_cancel;
volatile unsigned int t_cancel_asked;
uint8_t t_rx[300];
struct nfct_evt t_evt;

/* SENS_RES byte 1: size bits b8 b7, bit frame SDD 00100b; SEL_RES ISO-DEP (b6). */
const struct nfct_id t_id4 = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4,
	.nfcid1 = {0x01, 0x02, 0x03, 0x04},
};
const struct nfct_id t_id7 = {
	.sens_res = {0x44, 0x03},
	.sel_res = 0x00,
	.nfcid1_len = 7,
	.nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
};
const struct nfct_id t_id10 = {
	.sens_res = {0x81, 0x0F},
	.sel_res = 0x60,
	.nfcid1_len = 10,
	.nfcid1 = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0},
};

static bool t_cancel_fn(const void *ctx)
{
	ARG_UNUSED(ctx);
	t_cancel_asked++;
	return t_cancel;
}

int t_wait(k_timeout_t timeout)
{
	memset(&t_evt, 0, sizeof(t_evt));
	return nfct_wait(t_dev, &t_evt, t_rx, sizeof(t_rx), timeout);
}

void t_expect(enum nfct_evt_type type)
{
	int ret = t_wait(T_WAIT);

	zassert_equal(ret, 0, "wait: %d", ret);
	zassert_equal(t_evt.type, type, "event %d, wanted %d", t_evt.type, type);
}

void t_open(void)
{
	zassert_equal(nfct_open(t_dev, t_cancel_fn, NULL), 0);
}

void t_listen(const struct nfct_id *id)
{
	t_open();
	zassert_equal(nfct_listen_start(t_dev, id), 0);
}

void t_selected(const struct nfct_id *id)
{
	uint8_t sel_res = 0xFF;

	t_listen(id);
	nfct_model_field(true);
	t_expect(NFCT_EVT_FIELD_ON);
	zassert_equal(nfct_model_reader_activate(&sel_res), 0);
	zassert_equal(sel_res, id->sel_res);
	t_expect(NFCT_EVT_SELECTED);
}

void t_send(const uint8_t *data, size_t bits, uint32_t flags)
{
	uint8_t resp[8];
	size_t resp_bits;

	zassert_equal(nfct_model_reader_send(data, bits, flags, resp, sizeof(resp), &resp_bits), 0);
}

void t_frame(const uint8_t *data, size_t len)
{
	t_send(data, len * 8U, NFCT_MODEL_CRC);
	t_expect(NFCT_EVT_FRAME);
	zassert_equal(t_evt.rx_bits, len * 8U);
	zassert_mem_equal(t_rx, data, len);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfct_close(t_dev);
	nfct_model_reset();
	t_cancel = false;
	t_cancel_asked = 0U;
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	zassert_equal(nfct_model_violations(), 0U, "model: %s", nfct_model_violation_reason());
	(void)nfct_close(t_dev);
	zassert_false(nfct_model_clock_on(), "the crystal oscillator is still requested");
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED);
}

#if CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US == 0
/* Every case of this suite expects activation at the field event. */
ZTEST_SUITE(nfct, NULL, NULL, before, after, NULL);
#else
/* With the activation delay: only the cases of test_activation.c are built. */
ZTEST_SUITE(nfct_delay, NULL, NULL, before, after, NULL);
#endif
