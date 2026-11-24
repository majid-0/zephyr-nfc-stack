/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>

#include <nfc_stack/stack.h>

#include "fixture.h"
#include "pn7160_emul.h"

#define NODE DT_NODELABEL(nfc)

/* The backend defined for the node (subsys/nfc_stack/backend/nci_dt.c). */
#define NODE_BACKEND NFCS_BACKEND_DT_NAME(NODE)
extern const struct nfcs_backend NODE_BACKEND;

const struct nfcs_backend *const fx_be = &NODE_BACKEND;
const struct device *const fx_dev = DEVICE_DT_GET(NODE);
const struct emul *const fx_emul = EMUL_DT_GET(NODE);

struct t2t_tag conf_t2t[4];
struct t4t_tag conf_t4t[4];
struct nci_rf_t2t fx_t2t_join[4];
struct nci_rf_t4t fx_t4t_join[4];

const uint8_t conf_id4[4] = {0x12, 0x34, 0x56, 0x78};
const uint8_t conf_id7[7] = {0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
const uint8_t conf_id10[10] = {0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99};

const struct conf_desc *conf = &fx_conf;

struct nfcs_nci_emul *fx_nci(void)
{
	return pn7160_emul_nci(fx_emul);
}

/*
 * The emulated chip is one that runs firmware 12.50.11, the first with the
 * crystal start-up settings, and already holds the kick boost, CLOCK_SEL_CFG
 * bit 4, as a chip does after its first start (UM11495 Table 98). A start
 * after Standby then finds the targets in the field at once, and the driver
 * writes nothing more, so no start of a test has an extra reset. Firmware
 * 12.50.05 would hold the targets back for many discovery periods after
 * Standby, as the chip does.
 */
#define DOC_FW_XTAL_CFG          0x11U
#define DOC_CLOCK_SEL_KICK_BOOST BIT(4)

static void nci_reset(void)
{
	struct nfcs_nci_emul_reset_info ri;
	uint8_t clock_sel[NFCS_NCI_EMUL_CFG_VAL_MAX];
	size_t n = 0U;

	(void)fx_be->api->stop(fx_be);
	pn7160_emul_restart(fx_emul);
	nfcs_nci_emul_reset_info_get(fx_nci(), &ri);
	ri.mfr[3] = DOC_FW_XTAL_CFG;
	nfcs_nci_emul_reset_info_set(fx_nci(), &ri);
	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), PN7160_EMUL_TAG_CLOCK_SEL, clock_sel,
					 sizeof(clock_sel), &n));
	zassert_true(n >= 1U);
	clock_sel[0] |= DOC_CLOCK_SEL_KICK_BOOST;
	zassert_ok(
		nfcs_nci_emul_cfg_set(fx_nci(), PN7160_EMUL_TAG_CLOCK_SEL, clock_sel, (uint8_t)n));
}

static int nci_add_t2t(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t2t_add(fx_nci(), slot, &fx_t2t_join[slot], tag, id, len);
}

static int nci_add_t4t(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len)
{
	return nci_rf_t4t_add(fx_nci(), slot, &fx_t4t_join[slot], tag, id, len);
}

static void nci_remove(uint8_t slot)
{
	nfcs_nci_emul_rf_remove(fx_nci(), slot);
}

static void nci_give_back(uint8_t slot)
{
	nfcs_nci_emul_rf_return(fx_nci(), slot);
}

static void nci_fault(uint8_t slot, enum conf_fault fault)
{
	static const enum nfcs_nci_emul_rf_fault map[] = {
		[CONF_FAULT_SILENT] = NFCS_NCI_EMUL_RF_FAULT_SILENT,
		[CONF_FAULT_CORRUPT] = NFCS_NCI_EMUL_RF_FAULT_CORRUPT,
		[CONF_FAULT_HANG] = NFCS_NCI_EMUL_RF_FAULT_NO_NTF,
	};

	nfcs_nci_emul_rf_fault(fx_nci(), slot, map[fault], 0U, 1U);
}

static uint32_t nci_violations(void)
{
	struct nfcs_nci_emul_stats st;

	nfcs_nci_emul_stats_get(fx_nci(), &st);

	return st.violations;
}

const struct conf_desc fx_conf = {
	.name = "nci/pn7160",
	.be = &NODE_BACKEND,
	.reset = nci_reset,
	.add_t2t = nci_add_t2t,
	.add_t4t = nci_add_t4t,
	.remove = nci_remove,
	.give_back = nci_give_back,
	.fault = nci_fault,
	.violations = nci_violations,
	.find_timeout = K_SECONDS(2),
	.quiet_timeout = K_MSEC(100),
	.isodep_max_xfer = NFCS_NCI_BACKEND_APDU_MAX,
	.t2t_retries = false,
	.isodep_no_rx_einval = true,
};

void fx_start(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};

	zassert_ok(fx_be->api->discovery_start(fx_be, &cfg));
}

enum nfcs_protocol fx_proto_of(uint8_t index)
{
	struct nfcs_candidate cands[4] = {0};
	uint8_t n = 0U;
	uint8_t p = 0U;

	zassert_ok(fx_be->api->candidates(fx_be, cands, ARRAY_SIZE(cands), &n));
	zassert_true(index < n, "candidate %u of %u", index, n);
	zassert_not_equal(cands[index].protocols, 0U, "candidate %u offers no protocol", index);
	while ((cands[index].protocols & BIT(p)) == 0U) {
		p++;
	}

	return (enum nfcs_protocol)p;
}

struct nfcs_target fx_find(void)
{
	struct nfcs_backend_event evt = {0};
	k_timepoint_t end = sys_timepoint_calc(conf->find_timeout);
	int ret;

	for (;;) {
		ret = fx_be->api->wait_event(fx_be, &evt, sys_timepoint_timeout(end));
		zassert_ok(ret, "wait_event: %d", ret);
		if (evt.type == NFCS_BE_EVT_DISCOVERED) {
			zassert_true(evt.count > 0U);
			zassert_ok(fx_be->api->select(fx_be, 0U, fx_proto_of(0U)));
			continue;
		}
		zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED, "event %d", evt.type);
		return evt.target;
	}
}

uint32_t fx_rf_cmds(uint8_t oid)
{
	return nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, oid);
}

void fx_rf_cmd_last(uint8_t oid, uint8_t *buf, size_t cap, size_t *len)
{
	struct nfcs_nci_emul_cmd c;
	int i = nfcs_nci_emul_cmd_find_last(fx_nci(), NFCS_NCI_EMUL_GID_RF, oid);

	zassert_true(i >= 0, "no RF command 0x%02x", oid);
	zassert_ok(nfcs_nci_emul_cmd_get(fx_nci(), (uint32_t)i, &c));
	zassert_true(c.len <= cap);
	memcpy(buf, c.payload, c.len);
	*len = c.len;
}

void conf_before(void *f)
{
	ARG_UNUSED(f);

	conf->reset();
	for (size_t i = 0; i < ARRAY_SIZE(conf_t2t); i++) {
		t2t_tag_init(&conf_t2t[i], 16U);
		t2t_tag_load_b1(&conf_t2t[i]);
		t4t_tag_load(&conf_t4t[i], &t4t_spec_b, 0U);
	}
}

void conf_after(void *f)
{
	ARG_UNUSED(f);

	(void)fx_be->api->stop(fx_be);
	zassert_equal(conf->violations(), 0U, "emulator: %s", nfcs_nci_emul_violation(fx_nci()));
}
