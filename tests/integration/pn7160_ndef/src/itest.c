/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.3 (Tables 2) and
 *          6.1 (CC); NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) section 5.1.2,
 *          Table 4; NFC Forum Type 5 Tag 1.0 (T5T) sections 4.3, 4.4, Table 3;
 *          include/nfc_stack/stack.h and rw.h (the contract under test)
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>

#include "itest.h"
#include "pn7160_emul.h"

#define CHIP_NODE DT_NODELABEL(nfc)

/* The backend the stack defines for the node (subsys/nfc_stack/backend/nci_dt.c). */
#define CHIP_BACKEND NFCS_BACKEND_DT_NAME(CHIP_NODE)
extern const struct nfcs_backend CHIP_BACKEND;

/* The application's side: one stack on that backend. */
NFCS_STACK_DEFINE(it_stack, &CHIP_BACKEND);

const struct emul *const it_emul = EMUL_DT_GET(CHIP_NODE);

struct t2t_tag it_t2t;
struct t4t_tag it_t4t;
struct t5t_tag it_t5t;
struct nci_rf_t2t it_t2t_join;
struct nci_rf_t4t it_t4t_join;
struct nci_rf_t5t it_t5t_join;

const uint8_t it_id_t2t[7] = {0x04, 0x51, 0x62, 0x73, 0x84, 0x95, 0xA6};
const uint8_t it_id_t4t[4] = {0x31, 0x42, 0x53, 0x64};
const uint8_t it_id_t5t[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x07, 0xE0};

/*
 * CC of a Type 5 tag with 4-byte blocks: magic E1h, mapping 1.0 and read/write
 * access (40h), MLEN 10h in units of 8 bytes. T5T sections 4.3, Table 3.
 */
#define DOC_T5T_MAGIC  0xE1U
#define DOC_T5T_ACCESS 0x40U
#define DOC_T5T_MLEN   0x10U
/* NDEF Message TLV 03h, Terminator TLV FEh. T5T section 4.4. */
#define DOC_T5T_NDEF   0x03U
#define DOC_T5T_TERM   0xFEU

/* CC of a Type 2 tag: magic E1h, mapping 1.0, read and write access 00h. T2TOP section 6.1. */
#define DOC_T2T_MAGIC   0xE1U
#define DOC_T2T_VERSION 0x10U
/* NDEF Message TLV 03h, Terminator TLV FEh. T2TOP section 2.3, Table 2. */
#define DOC_T2T_NDEF    0x03U
#define DOC_T2T_TERM    0xFEU

struct nfcs_nci_emul *it_nci(void)
{
	return pn7160_emul_nci(it_emul);
}

void it_msg_fill(unsigned int which, uint8_t *buf, size_t n)
{
	/* Any bytes will do; these differ from message to message and from byte to byte. */
	for (size_t i = 0; i < n; i++) {
		buf[i] = (uint8_t)(0x41U + which * 0x5BU + i * 0x0BU + (i >> 5));
	}
}

void it_t2t_add(uint16_t data_bytes, const uint8_t *msg, size_t n)
{
	uint8_t tlv[260];
	size_t k = 0U;

	zassert_true(n < 0xFFU && n + 3U <= data_bytes, "test message too long");
	t2t_tag_init(&it_t2t, 4U + data_bytes / 4U);
	t2t_tag_set_cc(&it_t2t, DOC_T2T_MAGIC, DOC_T2T_VERSION, (uint8_t)(data_bytes / 8U), 0x00U);
	tlv[k++] = DOC_T2T_NDEF;
	tlv[k++] = (uint8_t)n;
	memcpy(&tlv[k], msg, n);
	k += n;
	tlv[k++] = DOC_T2T_TERM;
	t2t_tag_put(&it_t2t, NULL, 0U, tlv, k);
	zassert_ok(nci_rf_t2t_add(it_nci(), 0, &it_t2t_join, &it_t2t, it_id_t2t, 7U));
}

void it_t4t_add(uint16_t file_size, const uint8_t *msg, size_t n)
{
	struct t4t_cc_spec spec = t4t_spec_b;

	spec.mle = 0x00FFU;
	spec.mlc = 0x00FFU;
	spec.max_size = file_size;
	t4t_tag_load(&it_t4t, &spec, 0U);
	if (n > 0U) {
		t4t_tag_set_msg(&it_t4t, msg, n);
	}
	zassert_ok(nci_rf_t4t_add(it_nci(), 1, &it_t4t_join, &it_t4t, it_id_t4t, 4U));
}

void it_t5t_add(const uint8_t *msg, size_t n)
{
	uint8_t tlv[100];
	size_t k = 0U;

	zassert_true(n < sizeof(tlv) - 3U, "test message too long");
	t5t_tag_init(&it_t5t, 64U, 4U, it_id_t5t);
	t5t_tag_cc4(&it_t5t, DOC_T5T_MAGIC, DOC_T5T_ACCESS, DOC_T5T_MLEN, 0x00U);
	tlv[k++] = DOC_T5T_NDEF;
	tlv[k++] = (uint8_t)n;
	memcpy(&tlv[k], msg, n);
	k += n;
	tlv[k++] = DOC_T5T_TERM;
	t5t_tag_put(&it_t5t, 4U, tlv, k);
	zassert_ok(nci_rf_t5t_add(it_nci(), 2, &it_t5t_join, &it_t5t, 0x00U));
}

void it_start_techs(uint32_t techs)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = techs};

	zassert_ok(nfcs_start(&it_stack, &cfg));
}

void it_start(void)
{
	it_start_techs(NFCS_TECH_BIT(NFCS_TECH_A));
}

const struct nfcs_target *it_find(void)
{
	struct nfcs_event evt;
	int ret = nfcs_process(&it_stack, &evt, IT_FIND_TIMEOUT);

	zassert_ok(ret, "nfcs_process: %d", ret);
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND);
	zassert_not_null(evt.target);

	return evt.target;
}

void it_read_expect(const uint8_t *msg, size_t n)
{
	static uint8_t buf[IT_MSG_MAX];
	size_t len = 0U;
	int ret = nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len);

	zassert_ok(ret, "nfcs_rw_read_ndef: %d", ret);
	zassert_equal(len, n, "length %zu, expected %zu", len, n);
	zassert_mem_equal(buf, msg, n);
}

void it_before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&it_stack);
	pn7160_emul_restart(it_emul);
	/* An emulator restart is a power loss for the host. */
	nfcs_nci_power_lost(DEVICE_DT_GET(CHIP_NODE));
}

void it_after(void *fixture)
{
	struct nfcs_nci_emul_stats st;

	ARG_UNUSED(fixture);

	(void)nfcs_stop(&it_stack);
	nfcs_nci_emul_stats_get(it_nci(), &st);
	zassert_equal(st.violations, 0U, "emulator: %s", nfcs_nci_emul_violation(it_nci()));
	zassert_equal(it_t2t.bad_cmds, 0U, "%u commands the Type 2 tag could not parse",
		      it_t2t.bad_cmds);
	zassert_equal(it_t4t.bad_cmds, 0U, "%u commands the Type 4 tag could not parse",
		      it_t4t.bad_cmds);
	zassert_equal(it_t5t.bad_cmds, 0U, "%u commands the Type 5 tag could not parse",
		      it_t5t.bad_cmds);
}
