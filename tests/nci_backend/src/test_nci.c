/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 5.2, 6.2, 7.1-7.3, 8.2, 8.3, Tables 48, 49, 66, 77, 80,
 *          129, 133, 134; NFC Forum Digital Protocol 2.3 (2021-08-03) Table 17 (nfcid10) and
 *          Table 21 (SLP_REQ); NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) Table 10;
 *          NXP UM11495 Rev 1.8 sections 5.3.5 (Table 14) and 7.3.3 (Table 73), as the emulated
 *          chip's description gives them
 */

/*
 * What the NCI backend sends the controller and how it reads its answers,
 * against the emulated PN7160 (nci_backend.h states each step).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/xfer.h>

#include "fixture.h"
#include "pn7160_emul.h"

/* RF Management opcodes. NCI 2.0 Table 139. */
#define DOC_OID_MAP        0x00U
#define DOC_OID_DISCOVER   0x03U
#define DOC_OID_SELECT     0x04U
#define DOC_OID_DEACTIVATE 0x06U
#define DOC_OID_PRESENCE   0x10U

/* Deactivation Types. NCI 2.0 Table 80. */
#define DOC_IDLE      0x00U
#define DOC_SLEEP     0x01U
#define DOC_DISCOVERY 0x03U

/* RF Protocols and RF Interfaces. NCI 2.0 Tables 133, 134. */
#define DOC_PROTO_T2T     0x02U
#define DOC_PROTO_ISO_DEP 0x04U
#define DOC_INTF_FRAME    0x01U
#define DOC_INTF_ISO_DEP  0x02U

/* TOTAL_DURATION of the emulated chip's description, 1 s (UM11495 Table 14), twice. */
#define DOC_FORGET_MS 2000

/* NDEF Tag Application Select. T4TOP Table 10. */
static const uint8_t select_app[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
				     0x00, 0x00, 0x85, 0x01, 0x01, 0x00};
static const uint8_t read0[] = {0x30, 0x00};

static int xchg(const uint8_t *tx, size_t n, k_timeout_t timeout)
{
	uint8_t rx[64];
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = n,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = timeout,
	};

	return fx_be->api->exchange(fx_be, &x);
}

static void expect_quiet(k_timeout_t t)
{
	struct nfcs_backend_event evt = {0};

	zassert_equal(fx_be->api->wait_event(fx_be, &evt, t), -EAGAIN, "event %d", evt.type);
}

static struct nfcs_nci_emul_rf_stats rf_stats(void)
{
	struct nfcs_nci_emul_rf_stats st;

	nfcs_nci_emul_rf_stats_get(fx_nci(), &st);

	return st;
}

/*
 * NCI 2.0 section 6.2, Tables 48 and 49: T2T and ISO-DEP in Poll Mode on the
 * Frame and the ISO-DEP RF Interface; section 7.1, Table 66: NFC-A passive
 * poll in every period.
 */
ZTEST(nci_backend, test_start_maps_and_discovers)
{
	/* With the chip part's vendor interface, its mapping follows (test_vendor.c). */
	static const uint8_t map[] = {IS_ENABLED(CONFIG_NFC_STACK_PN7160_TAGCMD) ? 3 : 2,
				      DOC_PROTO_T2T,
				      0x01,
				      DOC_INTF_FRAME,
				      DOC_PROTO_ISO_DEP,
				      0x01,
				      DOC_INTF_ISO_DEP};
	static const uint8_t disc[] = {1, 0x00, 0x01};
	uint8_t buf[32];
	size_t n;

	fx_start();
	fx_rf_cmd_last(DOC_OID_MAP, buf, sizeof(buf), &n);
	zassert_equal(n, sizeof(map) + (IS_ENABLED(CONFIG_NFC_STACK_PN7160_TAGCMD) ? 3U : 0U));
	zassert_mem_equal(buf, map, sizeof(map));
	fx_rf_cmd_last(DOC_OID_DISCOVER, buf, sizeof(buf), &n);
	zassert_equal(n, sizeof(disc));
	zassert_mem_equal(buf, disc, sizeof(disc));
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_DISCOVERY);
	zassert_equal(rf_stats().map_cmds, 1U);
	zassert_equal(rf_stats().discover_cmds, 1U);
}

/* RF Technology and Mode of a Poll Mode discovery. NCI 2.0 Table 131. */
#define DOC_MODE_A_POLL 0x00U
#define DOC_MODE_B_POLL 0x01U
#define DOC_MODE_F_POLL 0x02U
#define DOC_MODE_V_POLL 0x06U

/* RF Protocols. NCI 2.0 Table 133. */
#define DOC_PROTO_T3T 0x03U
#define DOC_PROTO_T5T 0x06U

static void start_techs(uint32_t techs)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = techs};

	zassert_ok(fx_be->api->discovery_start(fx_be, &cfg));
}

/*
 * NCI 2.0 Table 66: one configuration for each technology asked for, in every
 * period; Table 48: NFC-V with Type 5 on the Frame RF Interface, beside the
 * NFC-A and NFC-F entries; NFC-B with ISO-DEP shares the ISO-DEP entry.
 */
ZTEST(nci_backend, test_start_polls_every_technology)
{
	static const uint8_t disc[] = {4,    DOC_MODE_A_POLL, 0x01, DOC_MODE_B_POLL,
				       0x01, DOC_MODE_F_POLL, 0x01, DOC_MODE_V_POLL,
				       0x01};
	static const uint8_t map_body[] = {
		DOC_PROTO_T2T, 0x01, DOC_INTF_FRAME, DOC_PROTO_T3T,     0x01, DOC_INTF_FRAME,
		DOC_PROTO_T5T, 0x01, DOC_INTF_FRAME, DOC_PROTO_ISO_DEP, 0x01, DOC_INTF_ISO_DEP};
	uint8_t buf[40];
	size_t n;

	start_techs(NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B) |
		    NFCS_TECH_BIT(NFCS_TECH_F) | NFCS_TECH_BIT(NFCS_TECH_V));
	fx_rf_cmd_last(DOC_OID_DISCOVER, buf, sizeof(buf), &n);
	zassert_equal(n, sizeof(disc));
	zassert_mem_equal(buf, disc, sizeof(disc));
	fx_rf_cmd_last(DOC_OID_MAP, buf, sizeof(buf), &n);
	zassert_true(n >= 1U + sizeof(map_body));
	zassert_mem_equal(&buf[1], map_body, sizeof(map_body));
}

/* A technology alone is polled alone: NFC-A is not added to it. */
ZTEST(nci_backend, test_start_one_technology)
{
	static const uint8_t disc_b[] = {1, DOC_MODE_B_POLL, 0x01};
	static const uint8_t disc_v[] = {1, DOC_MODE_V_POLL, 0x01};
	uint8_t buf[16];
	size_t n;

	start_techs(NFCS_TECH_BIT(NFCS_TECH_B));
	fx_rf_cmd_last(DOC_OID_DISCOVER, buf, sizeof(buf), &n);
	zassert_equal(n, sizeof(disc_b));
	zassert_mem_equal(buf, disc_b, sizeof(disc_b));
	zassert_ok(fx_be->api->stop(fx_be));
	start_techs(NFCS_TECH_BIT(NFCS_TECH_V));
	fx_rf_cmd_last(DOC_OID_DISCOVER, buf, sizeof(buf), &n);
	zassert_equal(n, sizeof(disc_v));
	zassert_mem_equal(buf, disc_v, sizeof(disc_v));
}

static struct nci_rf_t4t b_join;
static const uint8_t b_pupi[4] = {0x1AU, 0x2BU, 0x3CU, 0x4DU};

/* NFC-B Poll Mode parameters of the targets below: SENSB_RES Response of 11 octets, Table 70. */
static const uint8_t fb_pupi[4] = {0x5AU, 0x6BU, 0x7CU, 0x8DU};
static const uint8_t fb_answer[2] = {0xCAU, 0xFEU};
static uint8_t fb_last[16];
static size_t fb_last_len;
static uint32_t fb_frames;

/* A frame of the NFC-B target without protocol: noted as the controller hands it over, answered. */
static enum nfcs_nci_emul_rf_result fb_frame(void *ctx, const uint8_t *cmd, size_t len,
					     uint8_t *ans, size_t cap, size_t *ans_len,
					     uint8_t *last_bits)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(cap);
	fb_last_len = MIN(len, sizeof(fb_last));
	memcpy(fb_last, cmd, fb_last_len);
	fb_frames++;
	memcpy(ans, fb_answer, sizeof(fb_answer));
	*ans_len = sizeof(fb_answer);
	*last_bits = 0U;

	return NFCS_NCI_EMUL_RF_ANSWER;
}

static void fb_add(uint8_t slot)
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_FRAME_B,
		.sensb_res_len = 11U,
		.frame = fb_frame,
	};

	memcpy(t.sensb_res, fb_pupi, sizeof(fb_pupi));
	fb_frames = 0U;
	zassert_ok(nfcs_nci_emul_rf_add(fx_nci(), slot, &t));
}

/*
 * NCI 2.0 Table 133 (PROTOCOL_UNDETERMINED), sections 6.2, 8.2.1, 8.2.3.2: an NFC-B device the
 * controller found no protocol for is reported with NFCS_PROTO_NONE, its NFCID0 and SENSB_RES, on
 * the Frame RF Interface (the default mapping), and its frames go through as they are.
 */
ZTEST(nci_backend, test_nfcb_without_protocol_is_reported_as_none)
{
	static const uint8_t cmd[] = {0x05U, 0x00U, 0x08U};
	struct nfcs_backend_event evt = {0};
	uint8_t rx[16];
	struct nfcs_xfer x = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(500),
	};

	fb_add(0);
	start_techs(NFCS_TECH_BIT(NFCS_TECH_B));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.tech, NFCS_TECH_B);
	zassert_equal(evt.target.protocol, NFCS_PROTO_NONE);
	zassert_equal(evt.target.id_len, 4U);
	zassert_mem_equal(evt.target.id, fb_pupi, 4U);
	zassert_equal(evt.nfcb.sensb_res_len, 11U);
	zassert_mem_equal(evt.nfcb.sensb_res, fb_pupi, 4U);
	zassert_equal(evt.nfcb.attrib_res_len, 0U);
	zassert_equal(evt.iso_dep.ats_len, 0U);
	zassert_not_equal(evt.target.max_xfer, NFCS_NCI_BACKEND_APDU_MAX);
	zassert_equal(fx_rf_cmds(DOC_OID_SELECT), 0U);
	zassert_ok(fx_be->api->exchange(fx_be, &x));
	zassert_equal(x.rx_len, sizeof(fb_answer));
	zassert_mem_equal(rx, fb_answer, sizeof(fb_answer));
	zassert_equal(fb_frames, 1U);
	zassert_equal(fb_last_len, sizeof(cmd));
	zassert_mem_equal(fb_last, cmd, sizeof(cmd));
}

/*
 * NFC-B is polled without the ISO-DEP RF Interface too (NCI 2.0 section 6.2): the start goes
 * through, a device without protocol is found and an ISO-DEP card, which needs that interface, is
 * not.
 */
ZTEST(nci_backend, test_nfcb_polled_without_isodep_interface)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_B)};
	struct nfcs_nci_emul_init_info ii;
	struct nfcs_backend_event evt = {0};

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	ii.intf_count = 1U;
	ii.intf[0] = DOC_INTF_FRAME;
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	zassert_ok(nci_rf_t4t_b_add(fx_nci(), 0, &b_join, &conf_t4t[0], b_pupi));
	zassert_ok(fx_be->api->discovery_start(fx_be, &cfg));
	zassert_equal(fx_rf_cmds(DOC_OID_DISCOVER), 1U);
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(300)), -EAGAIN);
	nfcs_nci_emul_rf_remove(fx_nci(), 0);
	fb_add(1);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.tech, NFCS_TECH_B);
	zassert_equal(evt.target.protocol, NFCS_PROTO_NONE);
	zassert_mem_equal(evt.target.id, fb_pupi, 4U);
}

/*
 * Two NFC-B devices, one with ISO-DEP and one without: both are candidates, the second with
 * NFCS_PROTO_NONE, and selecting it names PROTOCOL_UNDETERMINED and the Frame RF Interface.
 */
ZTEST(nci_backend, test_nfcb_candidates_with_and_without_protocol)
{
	struct nfcs_backend_event evt = {0};
	struct nfcs_candidate c[4] = {0};
	uint8_t count = 0U;
	uint8_t buf[8];
	size_t n;

	zassert_ok(nci_rf_t4t_b_add(fx_nci(), 0, &b_join, &conf_t4t[0], b_pupi));
	fb_add(1);
	start_techs(NFCS_TECH_BIT(NFCS_TECH_B));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_ok(fx_be->api->candidates(fx_be, c, ARRAY_SIZE(c), &count));
	zassert_equal(count, 2U);
	zassert_equal(c[0].protocols, BIT(NFCS_PROTO_ISO_DEP));
	zassert_equal(c[1].tech, NFCS_TECH_B);
	zassert_equal(c[1].protocols, BIT(NFCS_PROTO_NONE));
	zassert_mem_equal(c[1].id, fb_pupi, 4U);
	zassert_equal(c[1].nfcb.sensb_res_len, 11U);
	zassert_equal(fx_be->api->select(fx_be, 1U, NFCS_PROTO_ISO_DEP), -EINVAL);
	zassert_ok(fx_be->api->select(fx_be, 1U, NFCS_PROTO_NONE));
	fx_rf_cmd_last(DOC_OID_SELECT, buf, sizeof(buf), &n);
	zassert_equal(n, 3U);
	zassert_equal(buf[0], 2U);
	zassert_equal(buf[1], 0x00U);
	zassert_equal(buf[2], DOC_INTF_FRAME);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_NONE);
}

/* What the controller offers: all four technologies of Poll Mode. */
ZTEST(nci_backend, test_caps_poll_techs)
{
	struct nfcs_backend_caps caps = {0};

	zassert_ok(fx_be->api->get_caps(fx_be, &caps));
	zassert_equal(caps.poll_techs, NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B) |
					       NFCS_TECH_BIT(NFCS_TECH_F) |
					       NFCS_TECH_BIT(NFCS_TECH_V));
}

static struct nci_rf_t5t v_join;
static struct t5t_tag v_tag;
static const uint8_t v_uid[8] = {0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0xE0U};

static void v_add(uint8_t slot)
{
	t5t_tag_init(&v_tag, 16U, 4U, v_uid);
	zassert_ok(nci_rf_t5t_add(fx_nci(), slot, &v_join, &v_tag, 0x5AU));
}

/*
 * NCI 2.0 Table 70 (SENSB_RES Response), Table 96 (ATTRIB Response), section
 * 8.3: an NFC-B card activated on the ISO-DEP RF Interface; its NFCID0, its
 * SENSB_RES and its ATTRIB Response reach the event, and APDUs go through.
 */
ZTEST(nci_backend, test_nfcb_card_activated)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(nci_rf_t4t_b_add(fx_nci(), 0, &b_join, &conf_t4t[0], b_pupi));
	start_techs(NFCS_TECH_BIT(NFCS_TECH_B));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.tech, NFCS_TECH_B);
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(evt.target.id_len, 4U);
	zassert_mem_equal(evt.target.id, b_pupi, 4U);
	zassert_equal(evt.target.max_xfer, NFCS_NCI_BACKEND_APDU_MAX);
	zassert_equal(evt.nfcb.sensb_res_len, 11U);
	zassert_mem_equal(evt.nfcb.sensb_res, b_pupi, 4U);
	zassert_equal(evt.nfcb.attrib_res_len, 1U);
	zassert_equal(evt.nfcb.attrib_res[0], 0x00U);
	zassert_equal(evt.iso_dep.ats_len, 0U);
	zassert_equal(fx_rf_cmds(DOC_OID_SELECT), 0U);
	zassert_ok(xchg(select_app, sizeof(select_app), K_MSEC(500)));
	zassert_equal(b_join.apdus, 1U);
}

/* A card that answers nothing: the cases that only activate it. */
static enum nfcs_nci_emul_rf_result silent_frame(void *ctx, const uint8_t *cmd, size_t len,
						 uint8_t *ans, size_t cap, size_t *ans_len,
						 uint8_t *last_bits)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(cmd);
	ARG_UNUSED(len);
	ARG_UNUSED(ans);
	ARG_UNUSED(cap);
	ARG_UNUSED(ans_len);
	ARG_UNUSED(last_bits);

	return NFCS_NCI_EMUL_RF_SILENT;
}

/*
 * NCI 2.0 Table 96: an ATTRIB Response longer than the event holds (the 16 octets of
 * NFCS_NFCB_ATTRIB_RES_MAX) is cut to them, its length the 16.
 */
ZTEST(nci_backend, test_nfcb_attrib_response_cut)
{
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_ISO_DEP_B,
		.sensb_res_len = 11U,
		.attrib_res_len = NFCS_NCI_EMUL_RF_RATS_MAX,
		.frame = silent_frame,
	};
	struct nfcs_backend_event evt = {0};

	memcpy(t.sensb_res, b_pupi, sizeof(b_pupi));
	for (uint8_t i = 0U; i < NFCS_NCI_EMUL_RF_RATS_MAX; i++) {
		t.attrib_res[i] = (uint8_t)(0x40U + i);
	}
	zassert_ok(nfcs_nci_emul_rf_add(fx_nci(), 0, &t));
	start_techs(NFCS_TECH_BIT(NFCS_TECH_B));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.nfcb.attrib_res_len, NFCS_NFCB_ATTRIB_RES_MAX);
	zassert_mem_equal(evt.nfcb.attrib_res, t.attrib_res, NFCS_NFCB_ATTRIB_RES_MAX);
}

/*
 * NCI 2.0 Table 74 (NFC-V Poll Mode parameters), section 8.2.1.1: an NFC-V tag
 * activated on the Frame RF Interface as PROTOCOL_T5T; its UID as INVENTORY_RES
 * carries it; the DH sets the High Data Rate flag and clears the Single
 * Subcarrier flag of every request.
 */
ZTEST(nci_backend, test_nfcv_tag_activated)
{
	/* Flags: Single Subcarrier set, High Data Rate clear; READ_SINGLE_BLOCK, block 0. */
	static const uint8_t read_block0[] = {T5T_TAG_RQ_SUBCARRIER, T5T_TAG_READ_SINGLE, 0x00U};
	struct nfcs_backend_event evt = {0};
	uint8_t rx[16];
	struct nfcs_xfer x = {
		.tx = read_block0,
		.tx_len = sizeof(read_block0),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(500),
	};

	v_add(0);
	start_techs(NFCS_TECH_BIT(NFCS_TECH_V));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.tech, NFCS_TECH_V);
	zassert_equal(evt.target.protocol, NFCS_PROTO_T5T);
	zassert_equal(evt.target.id_len, 8U);
	zassert_mem_equal(evt.target.id, v_uid, 8U);
	zassert_equal(evt.target.max_xfer, 64U);
	zassert_ok(fx_be->api->exchange(fx_be, &x));
	/* The answer from the response flags on: 00h and the four bytes of block 0. */
	zassert_equal(x.rx_len, 5U);
	zassert_equal(rx[0], T5T_TAG_RS_OK);
	for (uint32_t i = 0U; i < 4U; i++) {
		zassert_equal(rx[1U + i], t5t_pattern(i));
	}
	/* Asked with Single Subcarrier set and High Data Rate clear; sent the other way round. */
	zassert_equal(v_tag.exchanges, 1U);
	zassert_equal(v_tag.log[0].tx[0], T5T_TAG_RQ_HIGH_RATE);
	zassert_equal(v_join.frames, 1U);
	/* A request over what the frame holds is not sent. */
	x.tx_len = 65U;
	zassert_equal(fx_be->api->exchange(fx_be, &x), -EMSGSIZE);
}

/* Two targets of two technologies: both are candidates, with what each answered. */
ZTEST(nci_backend, test_nfcb_and_nfcv_candidates)
{
	struct nfcs_backend_event evt = {0};
	struct nfcs_candidate c[4] = {0};
	uint8_t count = 0U;

	zassert_ok(nci_rf_t4t_b_add(fx_nci(), 0, &b_join, &conf_t4t[0], b_pupi));
	v_add(1);
	start_techs(NFCS_TECH_BIT(NFCS_TECH_B) | NFCS_TECH_BIT(NFCS_TECH_V));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_ok(fx_be->api->candidates(fx_be, c, ARRAY_SIZE(c), &count));
	zassert_equal(count, 2U);
	zassert_equal(c[0].tech, NFCS_TECH_B);
	zassert_equal(c[0].protocols, BIT(NFCS_PROTO_ISO_DEP));
	zassert_equal(c[0].id_len, 4U);
	zassert_mem_equal(c[0].id, b_pupi, 4U);
	zassert_equal(c[0].nfcb.sensb_res_len, 11U);
	zassert_equal(c[1].tech, NFCS_TECH_V);
	zassert_equal(c[1].protocols, BIT(NFCS_PROTO_T5T));
	zassert_equal(c[1].id_len, 8U);
	zassert_mem_equal(c[1].id, v_uid, 8U);
	zassert_ok(fx_be->api->select(fx_be, 1U, NFCS_PROTO_T5T));
	zassert_equal(fx_rf_cmds(DOC_OID_SELECT), 1U);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(2)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.tech, NFCS_TECH_V);
}

/* A controller without the ISO-DEP RF Interface: only T2T is mapped; an ISO-DEP card is not. */
ZTEST(nci_backend, test_no_isodep_interface)
{
	static const uint8_t map[] = {1, DOC_PROTO_T2T, 0x01, DOC_INTF_FRAME};
	struct nfcs_nci_emul_init_info ii;
	uint8_t buf[32];
	size_t n;

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	ii.intf_count = 1U;
	ii.intf[0] = DOC_INTF_FRAME;
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	fx_rf_cmd_last(DOC_OID_MAP, buf, sizeof(buf), &n);
	zassert_equal(n, sizeof(map));
	zassert_mem_equal(buf, map, sizeof(map));
	/* Activated on the Frame RF Interface (NCI 2.0 section 6.2): not reported, deactivated. */
	expect_quiet(K_MSEC(50));
	zassert_true(rf_stats().polls > 0U);
	zassert_true(rf_stats().activations > 0U);
	zassert_true(rf_stats().deactivate_cmds[DOC_DISCOVERY] > 0U);
	zassert_equal(fx_t4t_join[0].apdus, 0U);
}

/* NCI 2.0 Table 77: RF Discovery ID, RF Protocol and the interface of its protocol. */
ZTEST(nci_backend, test_select_command)
{
	struct nfcs_backend_event evt = {0};
	uint8_t buf[8];
	size_t n;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t4t_add(fx_nci(), 1, &fx_t4t_join[1], &conf_t4t[1], conf_id7, 7));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_ok(fx_be->api->select(fx_be, 1U, test_cand_proto(fx_be, 1U)));
	fx_rf_cmd_last(DOC_OID_SELECT, buf, sizeof(buf), &n);
	zassert_equal(n, 3U);
	zassert_equal(buf[0], 2U, "RF Discovery ID %u", buf[0]);
	zassert_equal(buf[1], DOC_PROTO_ISO_DEP);
	zassert_equal(buf[2], DOC_INTF_ISO_DEP);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	zassert_ok(xchg(select_app, sizeof(select_app), K_MSEC(100)));
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	/* The other candidate of the series is reported again (nci_backend.h, SLEPT). */
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 1U);
	zassert_ok(fx_be->api->select(fx_be, 0U, test_cand_proto(fx_be, 0U)));
	fx_rf_cmd_last(DOC_OID_SELECT, buf, sizeof(buf), &n);
	zassert_equal(buf[0], 1U);
	zassert_equal(buf[1], DOC_PROTO_T2T);
	zassert_equal(buf[2], DOC_INTF_FRAME);
	zassert_equal(rf_stats().discover_ntfs, 2U);
	zassert_equal(rf_stats().select_cmds, 2U);
	zassert_equal(fx_t4t_join[1].activations, 1U);
}

/* NCI 2.0 Tables 68, 133: the candidates of a series, with NFCID1, SENS_RES, SEL_RES, protocol. */
ZTEST(nci_backend, test_candidates_listed)
{
	struct nfcs_candidate c[4] = {0};
	struct nfcs_backend_event evt = {0};
	uint8_t n = 0U;

	zassert_equal(fx_be->api->candidates(fx_be, c, ARRAY_SIZE(c), &n), -EBUSY);
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t4t_add(fx_nci(), 1, &fx_t4t_join[1], &conf_t4t[1], conf_id7, 7));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.count, 2U);
	zassert_ok(fx_be->api->candidates(fx_be, c, ARRAY_SIZE(c), &n));
	zassert_equal(n, 2U);
	zassert_equal(c[0].tech, NFCS_TECH_A);
	zassert_equal(c[0].id_len, 4U);
	zassert_mem_equal(c[0].id, conf_id4, 4U);
	zassert_equal(c[0].nfca.sens_res[0], 0x01U);
	zassert_equal(c[0].nfca.sel_res, 0x00U);
	zassert_equal(c[0].protocols, BIT(NFCS_PROTO_T2T));
	zassert_equal(c[1].id_len, 7U);
	zassert_mem_equal(c[1].id, conf_id7, 7U);
	zassert_equal(c[1].nfca.sel_res, 0x20U);
	zassert_equal(c[1].protocols, BIT(NFCS_PROTO_ISO_DEP));
	/* A smaller array gets the first; the count is the total. */
	n = 0U;
	zassert_ok(fx_be->api->candidates(fx_be, c, 1U, &n));
	zassert_equal(n, 2U);
}

/* A protocol the candidate does not offer is refused, without a command; its own works. */
ZTEST(nci_backend, test_select_protocol_checked)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t4t_add(fx_nci(), 1, &fx_t4t_join[1], &conf_t4t[1], conf_id7, 7));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(fx_be->api->select(fx_be, 0U, NFCS_PROTO_ISO_DEP), -EINVAL);
	zassert_equal(fx_rf_cmds(DOC_OID_SELECT), 0U);
	zassert_ok(fx_be->api->select(fx_be, 0U, NFCS_PROTO_T2T));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_T2T);
}

static void start_manual(void)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
					       .flags = NFCS_DISCOVERY_SELECT_MANUAL};

	zassert_ok(fx_be->api->discovery_start(fx_be, &cfg));
}

/*
 * NXP RN00185 section 4, as the emulated PN7160 models it: an RF_DISCOVER_CMD sent
 * less than 25 ms after an RF_DEACTIVATE_RSP is answered STATUS_OK and does not
 * poll; sent after 25 ms it does. Raw commands, no backend in between.
 */
ZTEST(nci_backend, test_emulator_floor_after_deactivate)
{
	static const uint8_t idle[] = {DOC_IDLE};
	static const uint8_t disc[] = {1, 0x00, 0x01};
	uint8_t rsp[8];
	size_t n = 0U;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	zassert_ok(nfcs_nci_cmd(fx_dev, NFCS_NCI_EMUL_GID_RF, DOC_OID_DEACTIVATE, idle,
				sizeof(idle), rsp, sizeof(rsp), &n));
	zassert_ok(nfcs_nci_cmd(fx_dev, NFCS_NCI_EMUL_GID_RF, DOC_OID_DISCOVER, disc, sizeof(disc),
				rsp, sizeof(rsp), &n));
	zassert_equal(rsp[0], 0x00U, "RF_DISCOVER_RSP Status 0x%02x", rsp[0]);
	k_sleep(K_MSEC(100));
	zassert_equal(rf_stats().polls, 0U, "polling was not executed");

	zassert_ok(nfcs_nci_cmd(fx_dev, NFCS_NCI_EMUL_GID_RF, DOC_OID_DEACTIVATE, idle,
				sizeof(idle), rsp, sizeof(rsp), &n));
	k_sleep(K_MSEC(30));
	zassert_ok(nfcs_nci_cmd(fx_dev, NFCS_NCI_EMUL_GID_RF, DOC_OID_DISCOVER, disc, sizeof(disc),
				rsp, sizeof(rsp), &n));
	k_sleep(K_MSEC(100));
	zassert_true(rf_stats().polls > 0U, "polling after the floor");
}

/*
 * The floor on every path that starts discovery again after an RF_DEACTIVATE_CMD:
 * the controller polls, so the target is found again. Restart: candidates not
 * selected (NCI 2.0 section 5.2.4).
 */
ZTEST(nci_backend, test_floor_restart)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t4t_add(fx_nci(), 1, &fx_t4t_join[1], &conf_t4t[1], conf_id7, 7));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "listed again after the restart");
	zassert_equal(evt.count, 2U);
	zassert_equal(fx_rf_cmds(DOC_OID_DISCOVER), 2U);
}

/* Field reset: tFIELD_OFF is 5.1 ms, the floor 25 ms; the target is found again. */
ZTEST(nci_backend, test_floor_field_reset)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_FIELD_RESET));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(rf_stats().deactivate_cmds[DOC_IDLE], 1U);
}

/*
 * Manual selection, several targets (NCI 2.0 section 7.3): the series of
 * RF_DISCOVER_NTFs is the list, nothing is activated until the choice, and the
 * choice is RF_DISCOVER_SELECT_CMD with its RF Discovery ID, RF Protocol and
 * RF Interface (Table 77).
 */
ZTEST(nci_backend, test_manual_several_targets)
{
	struct nfcs_backend_event evt = {0};
	uint8_t buf[8];
	size_t n;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t4t_add(fx_nci(), 1, &fx_t4t_join[1], &conf_t4t[1], conf_id7, 7));
	start_manual();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
	zassert_equal(rf_stats().activations, 0U, "nothing is activated before the choice");
	zassert_ok(fx_be->api->select(fx_be, 1U, test_cand_proto(fx_be, 1U)));
	fx_rf_cmd_last(DOC_OID_SELECT, buf, sizeof(buf), &n);
	zassert_equal(n, 3U);
	zassert_equal(buf[0], 2U, "RF Discovery ID %u", buf[0]);
	zassert_equal(buf[1], DOC_PROTO_ISO_DEP);
	zassert_equal(buf[2], DOC_INTF_ISO_DEP);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
	zassert_equal(evt.target.id_len, 7U);
	zassert_ok(xchg(select_app, sizeof(select_app), K_MSEC(100)));
}

/*
 * Manual selection, one target: the controller activates it by itself, with
 * no RF_DISCOVER_NTF series (NCI 2.0 sections 5.2.2, 7.3). The backend holds
 * it as a list of one, so that the application sees one shape: select(0) with
 * its protocol sends nothing and hands the activation out.
 */
ZTEST(nci_backend, test_manual_one_target)
{
	struct nfcs_candidate c[2] = {0};
	struct nfcs_backend_event evt = {0};
	uint8_t n = 0U;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	start_manual();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 1U);
	zassert_ok(fx_be->api->candidates(fx_be, c, ARRAY_SIZE(c), &n));
	zassert_equal(n, 1U);
	zassert_equal(c[0].tech, NFCS_TECH_A);
	zassert_equal(c[0].id_len, 4U);
	zassert_mem_equal(c[0].id, conf_id4, 4U);
	zassert_equal(c[0].protocols, BIT(NFCS_PROTO_T2T));
	zassert_equal(fx_be->api->select(fx_be, 1U, NFCS_PROTO_T2T), -EINVAL);
	zassert_equal(fx_be->api->select(fx_be, 0U, NFCS_PROTO_ISO_DEP), -EINVAL);
	zassert_ok(fx_be->api->select(fx_be, 0U, NFCS_PROTO_T2T));
	zassert_equal(fx_rf_cmds(DOC_OID_SELECT), 0U, "the controller activated it already");
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.protocol, NFCS_PROTO_T2T);
	zassert_equal(evt.target.id_len, 4U);
	zassert_mem_equal(evt.target.id, conf_id4, 4U);
	zassert_ok(xchg(read0, sizeof(read0), K_MSEC(100)));
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
}

/*
 * A choice not made by the next wait_event() (the next nfcs_process()) sends the
 * controller back to discovery: RF_DEACTIVATE_CMD (Discovery) for the target the
 * controller had activated, NCI 2.0 section 5.2.5, Table 80; it is listed again.
 */
ZTEST(nci_backend, test_manual_unselected_goes_back)
{
	struct nfcs_backend_event evt = {0};

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	start_manual();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(rf_stats().deactivate_cmds[DOC_DISCOVERY], 0U);
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "listed again");
	zassert_equal(evt.count, 1U);
	zassert_equal(rf_stats().deactivate_cmds[DOC_DISCOVERY], 1U);
	zassert_equal(rf_stats().activations, 2U);
	/* stop() from there ends the activation the controller holds. */
	zassert_ok(fx_be->api->stop(fx_be));
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_IDLE);
}

/*
 * NCI 2.0 section 7.1: RF Discovery IDs hold within one series. Released
 * with DROP, two tags come back as a new series each time: 2 candidates,
 * and select() names an ID of that series.
 */
ZTEST(nci_backend, test_drop_two_targets_rounds)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t2t_add(fx_nci(), 1, &fx_t2t_join[1], &conf_t2t[1], conf_id7, 7));
	fx_start();
	for (uint8_t round = 0U; round < 4U; round++) {
		struct nfcs_backend_event evt = {0};
		uint8_t buf[8];
		size_t n;

		zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED, "round %u", round);
		zassert_equal(evt.count, 2U, "round %u: %u candidates", round, evt.count);
		zassert_ok(
			fx_be->api->select(fx_be, round % 2U, test_cand_proto(fx_be, round % 2U)));
		fx_rf_cmd_last(DOC_OID_SELECT, buf, sizeof(buf), &n);
		zassert_true(buf[0] == 1U || buf[0] == 2U, "RF Discovery ID %u", buf[0]);
		zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
		zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
		zassert_equal(evt.target.id_len, (buf[0] == 1U) ? 4U : 7U);
		zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	}
	zassert_equal(rf_stats().select_cmds, 4U);
	zassert_equal(fx_t2t_join[0].activations + fx_t2t_join[1].activations, 4U);
}

/* The device limit of the description (UM11495 Table 14, 2): caps and candidates. */
ZTEST(nci_backend, test_devices_limit)
{
	struct nfcs_backend_caps caps;
	struct nfcs_backend_event evt = {0};

	zassert_ok(fx_be->api->get_caps(fx_be, &caps));
	zassert_equal(caps.max_targets, 2U);
	for (uint8_t i = 0U; i < 3U; i++) {
		uint8_t id[4] = {0x21, 0x22, 0x23, (uint8_t)(0x30U + i)};

		zassert_ok(nci_rf_t2t_add(fx_nci(), i, &fx_t2t_join[i], &conf_t2t[i], id, 4));
	}
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2U);
}

/*
 * Release. DROP: RF_DEACTIVATE_CMD Discovery (NCI 2.0 section 5.2.5). SLEEP
 * on the Frame RF Interface: SLP_REQ from the host first (section 8.2.3.3,
 * Digital 2.3 Table 21), then Sleep Mode; on the ISO-DEP RF Interface Sleep
 * Mode alone (section 8.3.2.3).
 */
ZTEST(nci_backend, test_release_commands)
{
	struct nfcs_nci_emul_rf_stats st;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	st = rf_stats();
	zassert_equal(st.last_deactivate, DOC_DISCOVERY);
	zassert_equal(st.slp_reqs, 0U);
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_DISCOVERY);

	(void)fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	st = rf_stats();
	zassert_equal(st.slp_reqs, 1U);
	zassert_equal(fx_t2t_join[0].slp_reqs, 1U);
	zassert_equal(fx_t2t_join[0].frames, 1U, "only SLP_REQ was sent");
	zassert_equal(st.last_deactivate, DOC_SLEEP);
	zassert_equal(conf_t2t[0].bad_cmds, 0U);
	zassert_ok(fx_be->api->stop(fx_be));

	nfcs_nci_emul_rf_remove(fx_nci(), 0);
	zassert_ok(nci_rf_t4t_add(fx_nci(), 1, &fx_t4t_join[1], &conf_t4t[1], conf_id7, 7));
	fx_start();
	(void)fx_find();
	st = rf_stats();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	zassert_equal(rf_stats().last_deactivate, DOC_SLEEP);
	zassert_equal(rf_stats().exchanges, st.exchanges, "data sent on the ISO-DEP RF Interface");
	zassert_equal(fx_t4t_join[1].apdus, 0U);
}

/* stop(): Idle Mode, RFST_IDLE (NCI 2.0 section 5.2.5), from every state. */
ZTEST(nci_backend, test_stop_idles_rf)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	zassert_ok(fx_be->api->stop(fx_be));
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_IDLE);
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->stop(fx_be));
	zassert_equal(rf_stats().last_deactivate, DOC_IDLE);
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_IDLE);
}

/*
 * nci_backend.h, Power: with runtime PM the controller is powered down after
 * stop() (VEN low, the chip part's suspend) and up again for the next start;
 * without it, it stays up with RF idle.
 */
ZTEST(nci_backend, test_stop_power)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	zassert_true(pn7160_emul_ven(fx_emul));
	(void)fx_find();
	zassert_ok(fx_be->api->stop(fx_be));
	zassert_equal(pn7160_emul_ven(fx_emul), !IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME));
	fx_start();
	zassert_true(pn7160_emul_ven(fx_emul));
	(void)fx_find();
}

/* RF_DEACTIVATE_NTF (Discovery, RF_Link_Loss) from the controller: the target is gone. */
ZTEST(nci_backend, test_link_loss)
{
	uint32_t deact;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(nfcs_nci_emul_rf_link_loss(fx_nci()));
	zassert_equal(xchg(read0, sizeof(read0), K_MSEC(100)), -ENOTCONN);
	zassert_equal(xchg(read0, sizeof(read0), K_MSEC(100)), -ENOTCONN);
	zassert_equal(fx_be->api->presence(fx_be), -ENOTCONN);
	deact = rf_stats().deactivate_cmds[DOC_DISCOVERY];
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	zassert_equal(rf_stats().deactivate_cmds[DOC_DISCOVERY], deact, "a command was sent");
	(void)fx_find();
	zassert_ok(xchg(read0, sizeof(read0), K_MSEC(100)));
}

/*
 * The link is lost just before the controller takes the host's
 * RF_DEACTIVATE_CMD: its RF_DEACTIVATE_NTF (Discovery, RF_Link_Loss) comes
 * ahead of the response, and from RFST_DISCOVERY the command is answered
 * with the response only and RFST_IDLE (NCI 2.0 section 5.2.2). That
 * notification is not the answer: one that follows the command carries
 * DH_Request (section 7.3.2, below Table 81). Discovery must be started
 * again, after a release and after a release to sleep.
 */
ZTEST(nci_backend, test_link_loss_ahead_of_the_deactivate_response)
{
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_link_loss_before_deactivate(fx_nci());
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_DISCOVERY,
		      "controller state %d", (int)nfcs_nci_emul_rf_state(fx_nci()));
	(void)fx_find();
	zassert_ok(xchg(read0, sizeof(read0), K_MSEC(100)));

	nfcs_nci_emul_rf_link_loss_before_deactivate(fx_nci());
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_DISCOVERY,
		      "controller state %d", (int)nfcs_nci_emul_rf_state(fx_nci()));
}

/*
 * A card that has left fails Sleep Mode (reason "DH request failed due to
 * error", NCI 2.0 section 5.2.5): the backend deactivates with Discovery.
 */
ZTEST(nci_backend, test_failed_sleep)
{
	struct nfcs_nci_emul_rf_stats st;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_remove(fx_nci(), 0);
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	st = rf_stats();
	zassert_equal(st.deactivate_cmds[DOC_SLEEP], 1U);
	zassert_equal(st.deactivate_cmds[DOC_DISCOVERY], 1U);
	zassert_equal(st.last_deactivate, DOC_DISCOVERY);
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_DISCOVERY);
	expect_quiet(K_MSEC(50));
}

/* NCI 2.0 section 8.3.2.4: the interface errors and what they mean (nci_backend.h). */
ZTEST(nci_backend, test_interface_errors)
{
	static const struct {
		enum nfcs_nci_emul_rf_fault f;
		int code;
	} cases[] = {
		{NFCS_NCI_EMUL_RF_FAULT_SILENT, -ETIMEDOUT},
		{NFCS_NCI_EMUL_RF_FAULT_CORRUPT, -EBADMSG},
		{NFCS_NCI_EMUL_RF_FAULT_PROTOCOL, -EPROTO},
	};

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	ARRAY_FOR_EACH(cases, i) {
		(void)fx_find();
		nfcs_nci_emul_rf_fault(fx_nci(), 0, cases[i].f, 0U, 1U);
		zassert_equal(xchg(select_app, sizeof(select_app), K_MSEC(100)), cases[i].code,
			      "case %zu", i);
		zassert_equal(xchg(select_app, sizeof(select_app), K_MSEC(100)), -EPROTO);
		zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	}
}

/*
 * xfer.h: the timeout of an ISO-DEP exchange is the budget of the whole
 * answer; the controller answers every waiting time extension (NCI 2.0
 * section 8.3.2.4), so the backend ends the wait itself.
 */
ZTEST(nci_backend, test_isodep_budget)
{
	int64_t t0;
	int64_t dt;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_NO_NTF, 0U, 1U);
	t0 = k_uptime_get();
	zassert_equal(xchg(select_app, sizeof(select_app), K_MSEC(50)), -ETIMEDOUT);
	dt = k_uptime_get() - t0;
	zassert_true(dt >= 50 && dt < 80, "%lld ms", dt);
	zassert_equal(xchg(select_app, sizeof(select_app), K_MSEC(50)), -EPROTO);
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_DROP));
	(void)fx_find();
	zassert_ok(xchg(select_app, sizeof(select_app), K_MSEC(50)));
}

/* A Frame answer that comes after the caller's timeout is dropped before the next command. */
ZTEST(nci_backend, test_late_frame_answer_dropped)
{
	uint8_t rx[16];
	static const uint8_t read4[] = {0x30, 0x04};
	struct nfcs_xfer x = {
		.tx = read4,
		.tx_len = sizeof(read4),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	nfcs_nci_emul_rf_answer_delay(fx_nci(), 30000U);
	zassert_equal(xchg(read0, sizeof(read0), K_MSEC(10)), -ETIMEDOUT);
	k_sleep(K_MSEC(40));
	nfcs_nci_emul_rf_answer_delay(fx_nci(), 0U);
	zassert_ok(fx_be->api->exchange(fx_be, &x));
	zassert_equal(x.rx_len, 16U);
	zassert_mem_equal(rx, &conf_t2t[0].mem[16], 16U, "the late answer was taken");
}

/* A Type 2 READ or WRITE of block 4 and the exchange it makes, with a timeout of 100 ms. */
static int t2t_xchg(const uint8_t *tx, size_t n, uint8_t *rx, size_t cap, size_t *rx_len)
{
	struct nfcs_xfer x = {
		.tx = tx,
		.tx_len = n,
		.rx = rx,
		.rx_cap = cap,
		.timeout = K_MSEC(100),
	};
	int ret = fx_be->api->exchange(fx_be, &x);

	*rx_len = x.rx_len;

	return ret;
}

/*
 * Digital 2.3 Req 12.6.1.2: after a Timeout Error to a READ or WRITE the reader activates the tag
 * again and sends the command once more, as the digital backend does (nci_backend.h, exchange()).
 */
ZTEST(nci_backend, test_t2t_timeout_activates_again_and_sends_once_more)
{
	static const uint8_t read4[] = {0x30, 0x04};
	static const uint8_t write4[] = {0xA2, 0x04, 0x11, 0x22, 0x33, 0x44};
	uint8_t rx[16];
	size_t n;
	struct nfcs_nci_emul_rf_stats before;
	struct nfcs_nci_emul_rf_stats st;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();

	/* READ: no answer once; the tag is selected again and the READ answered. */
	before = rf_stats();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_SILENT, 0U, 1U);
	zassert_ok(t2t_xchg(read4, sizeof(read4), rx, sizeof(rx), &n));
	zassert_equal(n, 16U);
	zassert_mem_equal(rx, &conf_t2t[0].mem[16], 16U);
	st = rf_stats();
	zassert_equal(st.select_cmds - before.select_cmds, 1U, "activated again");
	zassert_equal(st.deactivate_cmds[DOC_SLEEP] - before.deactivate_cmds[DOC_SLEEP], 1U);
	/* The READ, the SLP_REQ of the new activation, the READ again. */
	zassert_equal(st.exchanges - before.exchanges, 3U);
	zassert_equal(st.slp_reqs - before.slp_reqs, 1U);

	/* WRITE: the same; the block is written once, the answer is an ACK. */
	before = rf_stats();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_SILENT, 0U, 1U);
	zassert_ok(t2t_xchg(write4, sizeof(write4), rx, sizeof(rx), &n));
	zassert_equal(n, 1U);
	zassert_equal(rx[0] & 0x0FU, 0x0AU);
	zassert_mem_equal(&conf_t2t[0].mem[16], &write4[2], 4U);
	st = rf_stats();
	zassert_equal(st.select_cmds - before.select_cmds, 1U);
	zassert_equal(st.exchanges - before.exchanges, 3U);
}

/* Once only: a second timeout is the call's result, with the one activation behind it. */
ZTEST(nci_backend, test_t2t_second_timeout_is_the_result)
{
	static const uint8_t read4[] = {0x30, 0x04};
	uint8_t rx[16];
	size_t n;
	struct nfcs_nci_emul_rf_stats before;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	before = rf_stats();
	/* The READ, the SLP_REQ of the new activation, and the READ again are silent. */
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_SILENT, 0U, 3U);
	zassert_equal(t2t_xchg(read4, sizeof(read4), rx, sizeof(rx), &n), -ETIMEDOUT);
	zassert_equal(rf_stats().select_cmds - before.select_cmds, 1U);
	zassert_equal(rf_stats().exchanges - before.exchanges, 3U);
}

/*
 * After a SECTOR SELECT packet the tag's sector is not known (the activation puts it in sector 0):
 * a READ that times out is not activated again and not sent again.
 */
ZTEST(nci_backend, test_t2t_timeout_after_sector_select_is_not_repeated)
{
	static const uint8_t sector_select[] = {0xC2, 0xFF};
	static const uint8_t read4[] = {0x30, 0x04};
	uint8_t rx[16];
	size_t n;
	struct nfcs_nci_emul_rf_stats before;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	/* The reply of the model to packet 1 does not matter here. */
	(void)t2t_xchg(sector_select, sizeof(sector_select), rx, sizeof(rx), &n);
	before = rf_stats();
	nfcs_nci_emul_rf_fault(fx_nci(), 0, NFCS_NCI_EMUL_RF_FAULT_SILENT, 0U, 1U);
	zassert_equal(t2t_xchg(read4, sizeof(read4), rx, sizeof(rx), &n), -ETIMEDOUT);
	zassert_equal(rf_stats().select_cmds - before.select_cmds, 0U);
	zassert_equal(rf_stats().exchanges - before.exchanges, 1U);
}

/*
 * The presence octet is the chip description's (nak_presence_ok): the
 * emulated PN7160 codes "answered" as STATUS_OK, 0x00, and "gone" as
 * STATUS_FAILED, 0x03 (NCI 2.0 section 8.3.2.5, Table 129), as the chip does
 * on firmware 12.50.11. With UM11495 Table 73's coding (0x01 still in the
 * field) a card that answered reads as gone.
 */
ZTEST(nci_backend, test_presence_octet)
{
	uint8_t buf[4];
	size_t n;

	zassert_ok(nci_rf_t4t_add(fx_nci(), 0, &fx_t4t_join[0], &conf_t4t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->presence(fx_be));
	fx_rf_cmd_last(DOC_OID_PRESENCE, buf, sizeof(buf), &n);
	zassert_equal(n, 0U);
	zassert_equal(rf_stats().presence_cmds, 1U);
	nfcs_nci_emul_rf_config(fx_nci(), 2U, 5000U, 0x01U, 0x00U, 255U, 1U);
	zassert_equal(fx_be->api->presence(fx_be), -ENOTCONN);
	nfcs_nci_emul_rf_config(fx_nci(), 2U, 5000U, 0x00U, 0x03U, 255U, 1U);
	zassert_ok(fx_be->api->presence(fx_be));
	nfcs_nci_emul_rf_remove(fx_nci(), 0);
	zassert_equal(fx_be->api->presence(fx_be), -ENOTCONN);
}

/*
 * The sleep list (nci_backend.h): a target released with SLEEP that leaves
 * is forgotten after two periods of discovering and reported when it is back.
 */
ZTEST(nci_backend, test_sleep_list_forgets)
{
	struct nfcs_target t;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id7, 7));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	expect_quiet(K_MSEC(DOC_FORGET_MS / 2));
	nfcs_nci_emul_rf_remove(fx_nci(), 0);
	expect_quiet(K_MSEC(DOC_FORGET_MS + 200));
	nfcs_nci_emul_rf_return(fx_nci(), 0);
	t = fx_find();
	zassert_mem_equal(t.id, conf_id7, 7U);
}

/*
 * Only time spent discovering counts: a slept target stays hidden while
 * another is active for longer than the forget time (stack.h, "also when
 * other targets lie beside it").
 */
ZTEST(nci_backend, test_sleep_list_while_other_active)
{
	struct nfcs_target a;
	struct nfcs_target b;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t2t_add(fx_nci(), 1, &fx_t2t_join[1], &conf_t2t[1], conf_id7, 7));
	fx_start();
	a = fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	b = fx_find();
	zassert_not_equal(a.id_len, b.id_len);
	k_sleep(K_MSEC(DOC_FORGET_MS + 500));
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	expect_quiet(K_MSEC(300));
}

/* A random NFCID1 (nfcid10 08h, Digital 2.3 Table 17) is not remembered: reported again. */
ZTEST(nci_backend, test_random_nfcid1_not_remembered)
{
	static const uint8_t rid[4] = {0x08, 0x9A, 0xBC, 0xDE};
	struct nfcs_target t;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], rid, 4));
	fx_start();
	(void)fx_find();
	zassert_ok(fx_be->api->deactivate(fx_be, NFCS_RELEASE_SLEEP));
	t = fx_find();
	zassert_mem_equal(t.id, rid, 4U);
}

/*
 * A selected target that left: CORE_GENERIC_ERROR_NTF
 * DISCOVERY_TARGET_ACTIVATION_FAILED (NCI 2.0 section 5.2.4), discovery
 * again, the other target found.
 */
ZTEST(nci_backend, test_activation_failed)
{
	struct nfcs_backend_event evt = {0};
	uint8_t buf[8];
	size_t n;
	uint8_t idx;

	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	zassert_ok(nci_rf_t2t_add(fx_nci(), 1, &fx_t2t_join[1], &conf_t2t[1], conf_id7, 7));
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_ok(fx_be->api->select(fx_be, 0U, test_cand_proto(fx_be, 0U)));
	fx_rf_cmd_last(DOC_OID_SELECT, buf, sizeof(buf), &n);
	idx = buf[0] - 1U;
	zassert_ok(fx_be->api->stop(fx_be));
	/*
	 * The emulated tags are in the field again only after a reset of the
	 * controller (the model does not return a selected tag when RF goes idle),
	 * so this start is made a full one.
	 */
	nfcs_nci_power_lost(fx_dev);
	/* Again, with the one to be selected gone between the series and the select. */
	fx_start();
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	nfcs_nci_emul_rf_remove(fx_nci(), idx);
	zassert_ok(fx_be->api->select(fx_be, 0U, test_cand_proto(fx_be, 0U)));
	zassert_ok(fx_be->api->wait_event(fx_be, &evt, K_SECONDS(1)));
	zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
	zassert_equal(evt.target.id_len, (idx == 0U) ? 7U : 4U);
}

/* A CORE_RESET_NTF the controller sends on its own is -EIO (nci.h); stop() and start recover. */
ZTEST(nci_backend, test_controller_reset)
{
	struct nfcs_backend_event evt = {0};

	fx_start();
	zassert_ok(pn7160_emul_assert_reset(fx_emul, 0x01U, 0x1234U));
	zassert_equal(fx_be->api->wait_event(fx_be, &evt, K_MSEC(100)), -EIO);
	(void)fx_be->api->stop(fx_be);
	zassert_ok(nci_rf_t2t_add(fx_nci(), 0, &fx_t2t_join[0], &conf_t2t[0], conf_id4, 4));
	fx_start();
	(void)fx_find();
}

ZTEST_SUITE(nci_backend, NULL, NULL, conf_before, conf_after, NULL);
