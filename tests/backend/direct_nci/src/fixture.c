/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1;
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 5.1.2, Table 4
 */

#include <string.h>

#include <zephyr/devicetree.h>

#include "fixture.h"
#include "pn7160_emul.h"

#define CHIP_NODE DT_NODELABEL(nfc)

NFCS_STACK_DT_DEFINE(dn_stack, CHIP_NODE);

const struct emul *const dn_emul = EMUL_DT_GET(CHIP_NODE);

struct t2t_tag dn_t2t;
struct nci_rf_t2t dn_t2t_join;
struct t4t_tag dn_t4t;
struct nci_rf_t4t dn_t4t_join;
const uint8_t dn_id_t2t[7] = {0x04, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76};
const uint8_t dn_id_t4t[4] = {0x08, 0x41, 0x52, 0x63};

struct dn_frame dn_tap_log[DN_TAP_MAX];
size_t dn_tap_count;

struct nfcs_nci_emul *dn_nci(void)
{
	return pn7160_emul_nci(dn_emul);
}

void dn_tap(void *user, bool tx, const uint8_t *data, size_t bits, uint32_t rx_status)
{
	struct dn_frame *f;

	ARG_UNUSED(user);
	if (dn_tap_count >= DN_TAP_MAX) {
		return;
	}
	f = &dn_tap_log[dn_tap_count++];
	f->tx = tx;
	f->bits = bits;
	f->rx_status = rx_status;
	f->thread = k_current_get();
	memset(f->data, 0, sizeof(f->data));
	if (data != NULL) {
		memcpy(f->data, data, MIN(sizeof(f->data), DIV_ROUND_UP(bits, 8U)));
	}
}

void dn_t2t_add(void)
{
	t2t_tag_init(&dn_t2t, 64U);
	zassert_ok(nci_rf_t2t_add(dn_nci(), 0, &dn_t2t_join, &dn_t2t, dn_id_t2t, 7U));
}

void dn_t4t_add(void)
{
	struct t4t_cc_spec spec = t4t_spec_b;

	spec.mle = 0x00FFU;
	spec.mlc = 0x00FFU;
	t4t_tag_load(&dn_t4t, &spec, 0U);
	zassert_ok(nci_rf_t4t_add(dn_nci(), 1, &dn_t4t_join, &dn_t4t, dn_id_t4t, 4U));
}

void dn_start(uint32_t techs)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = techs};

	zassert_ok(nfcs_start(&dn_stack, &cfg));
}

const struct nfcs_target *dn_find(void)
{
	struct nfcs_event evt;
	int ret = nfcs_process(&dn_stack, &evt, DN_FIND_TIMEOUT);

	zassert_ok(ret, "nfcs_process: %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
	return evt.target;
}

int dn_read(uint8_t block, uint8_t *rx)
{
	const uint8_t cmd[] = {DN_T2T_READ, block};
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = 16U,
		.timeout = K_MSEC(100),
	};

	return nfcs_rw_exchange(&dn_stack, &xfer);
}

void dn_before(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfcs_stop(&dn_stack);
	zassert_ok(nfcs_set_frame_tap(&dn_stack, NULL, NULL));
	zassert_ok(nfcs_set_event_cb(&dn_stack, NULL, NULL));
	pn7160_emul_restart(dn_emul);
	/* An emulator restart is a power loss for the host. */
	nfcs_nci_power_lost(DEVICE_DT_GET(CHIP_NODE));
	dn_tap_count = 0U;
}

void dn_after(void *fixture)
{
	struct nfcs_nci_emul_stats st;

	ARG_UNUSED(fixture);
	(void)nfcs_stop(&dn_stack);
	(void)nfcs_set_frame_tap(&dn_stack, NULL, NULL);
	nfcs_nci_emul_stats_get(dn_nci(), &st);
	zassert_equal(st.violations, 0U, "emulator: %s", nfcs_nci_emul_violation(dn_nci()));
}
