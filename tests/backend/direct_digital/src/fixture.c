/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Table 10 (SENS_RES of a double-size
 *          NFCID1); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1
 */

#include <string.h>

#include "fixture.h"

#define CHIP_NODE DT_NODELABEL(nfc)

NFCS_STACK_DT_DEFINE(dd_stack, CHIP_NODE);

const struct emul *const dd_emul = EMUL_DT_GET(CHIP_NODE);

struct nfca_card dd_cards[DD_CARDS];
struct nfca_card_config dd_cfgs[DD_CARDS];
uint8_t dd_memory[DD_CARDS][DD_MEMORY];

struct dd_frame dd_tap_log[DD_TAP_MAX];
size_t dd_tap_count;
size_t dd_tap_lost;

/* SENS_RES of a double-size NFCID1, bit frame SDD b1. Digital 2.3 Table 10. */
#define SENS_RES_7 0x41U

void dd_tap(void *user, bool tx, const uint8_t *data, size_t bits, uint32_t rx_status)
{
	struct dd_frame *f;

	ARG_UNUSED(user);
	if (dd_tap_count >= DD_TAP_MAX) {
		dd_tap_lost++;
		return;
	}
	f = &dd_tap_log[dd_tap_count++];
	f->tx = tx;
	f->bits = bits;
	f->rx_status = rx_status;
	f->thread = k_current_get();
	memset(f->data, 0, sizeof(f->data));
	if (data != NULL) {
		memcpy(f->data, data, MIN(sizeof(f->data), DIV_ROUND_UP(bits, 8U)));
	}
}

void dd_card_add(size_t i, uint8_t last, uint8_t sel_res)
{
	struct nfca_card_config *cfg = &dd_cfgs[i];
	static const uint8_t id[7] = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x00};

	memset(cfg, 0, sizeof(*cfg));
	memcpy(cfg->nfcid1, id, sizeof(id));
	cfg->nfcid1[6] = last;
	cfg->nfcid1_len = 7U;
	cfg->sens_res[0] = SENS_RES_7;
	cfg->sel_res = sel_res;
	cfg->memory = dd_memory[i];
	cfg->memory_size = DD_MEMORY;
	for (size_t b = 0; b < DD_MEMORY; b++) {
		dd_memory[i][b] = (uint8_t)(b * 13U + i * 41U + 7U);
	}
	nfca_card_init(&dd_cards[i], cfg);
	zassert_ok(nfca_card_emul_attach(dd_emul, &dd_cards[i]));
}

void dd_start(uint32_t techs)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = techs};

	zassert_ok(nfcs_start(&dd_stack, &cfg));
}

const struct nfcs_target *dd_find(void)
{
	struct nfcs_event evt;
	int ret = nfcs_process(&dd_stack, &evt, DD_FIND_TIMEOUT);

	zassert_ok(ret, "nfcs_process: %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
	return evt.target;
}

int dd_read(uint8_t block, uint8_t *rx)
{
	const uint8_t cmd[] = {DD_T2T_READ, block};
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = 16U,
		.timeout = K_MSEC(50),
	};

	return nfcs_rw_exchange(&dd_stack, &xfer);
}

uint32_t dd_air_count(void)
{
	return st25r3916_emul_air_count(dd_emul);
}

struct st25r3916_emul_air_event dd_air(uint32_t i)
{
	struct st25r3916_emul_air_event ev = {0};

	zassert_ok(st25r3916_emul_air_get(dd_emul, i, &ev), "air event %u", i);
	return ev;
}

void dd_before(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfcs_stop(&dd_stack);
	zassert_ok(nfcs_set_frame_tap(&dd_stack, NULL, NULL));
	zassert_ok(nfcs_set_event_cb(&dd_stack, NULL, NULL));
	st25r3916_emul_listeners_clear(dd_emul);
	st25r3916_emul_air_clear(dd_emul);
	dd_tap_count = 0U;
	dd_tap_lost = 0U;
	/* Every card starts from power-off: tFIELD_OFF since the last field. */
	k_msleep(10);
}

void dd_after(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfcs_stop(&dd_stack);
	(void)nfcs_set_frame_tap(&dd_stack, NULL, NULL);
}
