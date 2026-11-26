/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.1, 5.4, 5.5,
 *          Tables 4, 10, 15, 17, 21, 25 (the NDEF detection, read and update procedures);
 *          ISO/IEC 7816-4:2020 section 5.6, Table 6 (6700h); NFC Forum NCI 2.0 sections
 *          5.2.6, 8.3.3 (the controller in Listen Mode); include/nfc_stack/ce.h and stack.h
 *          (the contract under test)
 */

/*
 * End to end: the application defines a Type 4 tag with NFCS_CE_T4T_DEFINE()
 * and starts it on the emulated PN7160; a remote reader of the controller's
 * RF side (nci_emul_rf.h) runs the NDEF procedures of T4TOP against it. An
 * ISO-DEP card whose APDUs go to a handler of the test is read the same
 * way, and the kinds a controller does not emulate are refused.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/stack.h>

#include "nci.h"
#include "nci_emul.h"
#include "nci_emul_rf.h"
#include "pn7160_emul.h"

#define CHIP_NODE DT_NODELABEL(nfc)

NFCS_STACK_DT_DEFINE(card, CHIP_NODE);

static const struct emul *const chip = EMUL_DT_GET(CHIP_NODE);

#define WAIT K_SECONDS(2)

/* SEL_RES 20h: Type 4A (Digital 2.3 Table 20). */
static const struct nfcs_listen_a id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U},
};
#define CAP 100U
static uint8_t msg[CAP];
static size_t msg_len;

NFCS_CE_T4T_DEFINE(tag, &id, msg, sizeof(msg), &msg_len, false);

static const struct nfcs_listen_a id2 = {
	.sens_res = {0x04U, 0x00U},
	.sel_res = 0x00U,
	.nfcid1_len = 4U,
	.nfcid1 = {0x01U, 0x02U, 0x03U, 0x04U},
};
static uint8_t t2_mem[64];

NFCS_CE_T2T_DEFINE(t2, &id2, t2_mem, sizeof(t2_mem), false);

static const struct nfcs_discovery_cfg listen_cfg = {.listen = &tag};

/* Malformed Type 4 profiles: no identity; the SEL_RES of a Type 2 tag. */
NFCS_CE_T4T_DEFINE(no_id, NULL, msg, sizeof(msg), &msg_len, false);
NFCS_CE_T4T_DEFINE(t2_sel, &id2, msg, sizeof(msg), &msg_len, false);

/* An NDEF message: one empty record (TNF 0, MB ME SR). NDEF 1.0 section 3.2. */
static const uint8_t ndef[] = {0xD0U, 0x00U, 0x00U};

/*
 * The commands of T4TOP: CLA 00h; Select by name (Table 10: P1 04h, P2 00h,
 * the NDEF Tag Application name D2760000850101h), Select by file identifier
 * (Table 15: P1 00h, P2 0Ch; the CC file E103h, Table 4, and the NDEF file the
 * profile holds, E104h, ce.h), ReadBinary B0h and UpdateBinary D6h (Tables
 * 17, 25).
 */
#define CLA        0x00U
#define INS_SELECT 0xA4U
#define INS_READ   0xB0U
#define INS_UPDATE 0xD6U
#define P1_NAME    0x04U
#define P2_FIRST   0x00U
#define P1_FILE    0x00U
#define P2_NO_FCI  0x0CU
#define APP_NAME   0xD2U, 0x76U, 0x00U, 0x00U, 0x85U, 0x01U, 0x01U
#define FID_CC     0xE1U, 0x03U
#define FID_NDEF   0xE1U, 0x04U

static const uint8_t sel_app[] = {CLA, INS_SELECT, P1_NAME, P2_FIRST, 7U, APP_NAME, 0x00U};
static const uint8_t sel_cc[] = {CLA, INS_SELECT, P1_FILE, P2_NO_FCI, 2U, FID_CC};
static const uint8_t read_cc[] = {CLA, INS_READ, 0x00U, 0x00U, 15U};
static const uint8_t sel_ndef[] = {CLA, INS_SELECT, P1_FILE, P2_NO_FCI, 2U, FID_NDEF};
static const uint8_t read_nlen[] = {CLA, INS_READ, 0x00U, 0x00U, 2U};
static const uint8_t read_msg[] = {CLA, INS_READ, 0x00U, 0x02U, sizeof(ndef)};

static const uint8_t sw_ok[] = {0x90U, 0x00U};

static struct nfcs_nci_emul *nci(void)
{
	return pn7160_emul_nci(chip);
}

static void reader(uint8_t tech, const struct nfcs_nci_emul_rf_apdu *cmds, uint8_t count,
		   enum nfcs_nci_emul_rf_reader_end end)
{
	struct nfcs_nci_emul_rf_reader r = {
		.tech = tech,
		.cmds = cmds,
		.count = count,
		.end = end,
		/* RATS PARAM (Table 98), or ATTRIB from byte 2 (Table 99). */
		.act = {0x80U},
		.act_len = 1U,
	};

	if (tech != 0x00U) {
		static const uint8_t attrib[] = {0x11U, 0x22U, 0x33U, 0x44U,
						 0x00U, 0x08U, 0x01U, 0x00U};

		memcpy(r.act, attrib, sizeof(attrib));
		r.act_len = sizeof(attrib);
	}
	zassert_ok(nfcs_nci_emul_rf_reader_start(nci(), &r));
}

static void expect_ce_evt(enum nfcs_event_type type)
{
	struct nfcs_nci_emul_rf_reader_state st;
	struct nfcs_event evt;
	int ret = nfcs_process(&card, &evt, WAIT);

	nfcs_nci_emul_rf_reader_state(nci(), &st);
	zassert_ok(ret, "nfcs_process: %d (reader refused: %s)", ret,
		   (st.refused != NULL) ? st.refused : "no");
	zassert_equal(evt.type, type, "event %d, not %d", evt.type, type);
}

/* Answer @p i of the reader is @p data followed by 9000h. */
static void expect_answer(uint8_t i, const uint8_t *data, size_t n)
{
	uint8_t a[NFCS_NCI_EMUL_RF_READER_RSP_MAX];
	size_t len = 0U;

	zassert_ok(nfcs_nci_emul_rf_reader_answer(nci(), i, a, sizeof(a), &len), "answer %u", i);
	zassert_equal(len, n + 2U, "answer %u: %zu bytes", i, len);
	if (n > 0U) {
		zassert_mem_equal(a, data, n, "answer %u", i);
	}
	zassert_mem_equal(&a[n], sw_ok, 2U, "answer %u: status %02x%02x", i, a[n], a[n + 1U]);
}

static void start(void)
{
	zassert_ok(nfcs_start(&card, &listen_cfg));
}

/* The NDEF detection and read procedures (T4TOP sections 5.4.1, 5.4.2) over NFC-A. */
ZTEST(pn7160_ce, test_read_over_nfc_a)
{
	/* CC: CCLEN 000Fh, mapping 2.0, MLe and MLc 00FFh, NDEF File Control TLV (Table 4). */
	static const uint8_t cc[] = {0x00U, 0x0FU, 0x20U, 0x00U, 0xFFU,    0x00U, 0xFFU, 0x04U,
				     0x06U, 0xE1U, 0x04U, 0x00U, CAP + 2U, 0x00U, 0x00U};
	static const uint8_t nlen[] = {0x00U, sizeof(ndef)};
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{sel_app, sizeof(sel_app)},     {sel_cc, sizeof(sel_cc)},
		{read_cc, sizeof(read_cc)},     {sel_ndef, sizeof(sel_ndef)},
		{read_nlen, sizeof(read_nlen)}, {read_msg, sizeof(read_msg)},
	};
	struct nfcs_nci_emul_rf_reader_state st;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_T4T);
	memcpy(msg, ndef, sizeof(ndef));
	msg_len = sizeof(ndef);
	reader(0x00U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_DESELECT);
	start();
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);

	nfcs_nci_emul_rf_reader_state(nci(), &st);
	zassert_true(st.done);
	expect_answer(0U, NULL, 0U);
	expect_answer(1U, NULL, 0U);
	expect_answer(2U, cc, sizeof(cc));
	expect_answer(3U, NULL, 0U);
	expect_answer(4U, nlen, sizeof(nlen));
	expect_answer(5U, ndef, sizeof(ndef));
}

/* The same tag over NFC-B (ce.h, Controller); the field goes after the CC. */
ZTEST(pn7160_ce, test_read_over_nfc_b)
{
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{sel_app, sizeof(sel_app)},
		{sel_cc, sizeof(sel_cc)},
		{read_cc, sizeof(read_cc)},
	};
	uint8_t a[32];
	size_t len = 0U;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_T4T);
	reader(0x01U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_FIELD_OFF);
	start();
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);
	zassert_ok(nfcs_nci_emul_rf_reader_answer(nci(), 2U, a, sizeof(a), &len));
	zassert_equal(len, 15U + 2U);
}

/* The NDEF update procedure (T4TOP section 5.5.7): NLEN 0, the message, NLEN. */
ZTEST(pn7160_ce, test_update_reports_written)
{
	static const uint8_t nlen0[] = {CLA, INS_UPDATE, 0x00U, 0x00U, 2U, 0x00U, 0x00U};
	static const uint8_t body[] = {CLA,   INS_UPDATE, 0x00U, 0x02U, 4U,
				       0xD1U, 0x01U,      0x00U, 0x54U};
	static const uint8_t nlen4[] = {CLA, INS_UPDATE, 0x00U, 0x00U, 2U, 0x00U, 0x04U};
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{sel_app, sizeof(sel_app)}, {sel_ndef, sizeof(sel_ndef)}, {nlen0, sizeof(nlen0)},
		{body, sizeof(body)},       {nlen4, sizeof(nlen4)},
	};

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_T4T);
	reader(0x00U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_STAY);
	start();
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_NDEF_WRITTEN);
	zassert_equal(msg_len, 4U);
	zassert_mem_equal(msg, &body[5], 4U);
	expect_answer(4U, NULL, 0U);
}

#if defined(CONFIG_NFC_STACK_CE_T4T)
/* A command longer than CONFIG_NFC_STACK_CE_T4T_APDU_MAX: 6700h (ce.h; 7816-4 Table 6). */
ZTEST(pn7160_ce, test_long_command_refused)
{
	static uint8_t big[CONFIG_NFC_STACK_CE_T4T_APDU_MAX + 1U];
	const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{big, sizeof(big)},
		{sel_app, sizeof(sel_app)},
	};
	uint8_t a[8];
	size_t len = 0U;

	memset(big, 0x00U, sizeof(big));
	reader(0x00U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_DESELECT);
	start();
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);
	zassert_ok(nfcs_nci_emul_rf_reader_answer(nci(), 0U, a, sizeof(a), &len));
	zassert_equal(len, 2U);
	zassert_equal(a[0], 0x67U);
	zassert_equal(a[1], 0x00U);
	expect_answer(1U, NULL, 0U);
}
#endif

/* nfcs_stop() between two calls of the pump while a reader is in session: RFST_IDLE. */
ZTEST(pn7160_ce, test_stop_in_session)
{
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {{sel_app, sizeof(sel_app)}};
	struct nfcs_event evt;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_T4T);
	reader(0x00U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_STAY);
	start();
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	zassert_ok(nfcs_stop(&card));
	zassert_equal(nfcs_nci_emul_rf_state(nci()), NFCS_NCI_EMUL_RFST_IDLE);
	zassert_equal(nfcs_process(&card, &evt, K_NO_WAIT), -EBUSY);
	/* And it starts again. */
	start();
}

/* ce.h, Controller: a reader that leaves before the answer is sent is a deactivation. */
ZTEST(pn7160_ce, test_reader_leaves_before_answer)
{
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {{sel_app, sizeof(sel_app)}};

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_T4T);
	reader(0x00U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_LEAVE);
	start();
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);
}

static K_THREAD_STACK_DEFINE(stopper_stack, 8192);
static struct k_thread stopper;

static void stopper_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_msleep(50);
	zassert_ok(nfcs_stop(&card));
}

/* stack.h nfcs_stop(): from another thread while the pump waits for a reader. */
ZTEST(pn7160_ce, test_stop_from_thread_while_waiting)
{
	struct nfcs_event evt;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_T4T);
	start();
	(void)k_thread_create(&stopper, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack),
			      stopper_entry, NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	zassert_equal(nfcs_process(&card, &evt, K_FOREVER), -ECANCELED);
	zassert_ok(k_thread_join(&stopper, K_SECONDS(2)));
	zassert_equal(nfcs_nci_emul_rf_state(nci()), NFCS_NCI_EMUL_RFST_IDLE);
	zassert_equal(nfcs_process(&card, &evt, K_NO_WAIT), -EBUSY);
}

/* ce.h, Controller: a Type 2 profile is -ENOTSUP; without the Type 4 tag or CE, so is Type 4. */
ZTEST(pn7160_ce, test_refusals)
{
	const struct nfcs_discovery_cfg t2_cfg = {.listen = &t2};

	zassert_equal(nfcs_start(&card, &t2_cfg), -ENOTSUP);
	if (!IS_ENABLED(CONFIG_NFC_STACK_CE_T4T)) {
		zassert_equal(nfcs_start(&card, &listen_cfg), -ENOTSUP);
	}
	if (IS_ENABLED(CONFIG_NFC_STACK_CE_T4T)) {
		const struct nfcs_discovery_cfg no_id_cfg = {.listen = &no_id};
		const struct nfcs_discovery_cfg t2_sel_cfg = {.listen = &t2_sel};
		struct nfcs_nci_emul_init_info ii;

		/* ce.h NFCS_CE_T4T_DEFINE(): an identity, SEL_RES b7 and b6 01b. */
		zassert_equal(nfcs_start(&card, &no_id_cfg), -EINVAL);
		zassert_equal(nfcs_start(&card, &t2_sel_cfg), -EINVAL);
		/* A controller without the ISO-DEP RF Interface (nci_backend.h). */
		nfcs_nci_emul_init_info_get(nci(), &ii);
		ii.intf_count = 1U;
		ii.intf[0] = 0x01U;
		nfcs_nci_emul_init_info_set(nci(), &ii);
		zassert_equal(nfcs_start(&card, &listen_cfg), -ENOTSUP);
	}
	msg_len = CAP + 1U;
	if (IS_ENABLED(CONFIG_NFC_STACK_CE_T4T)) {
		/* A message length above the buffer. ce.h, NFCS_CE_T4T_DEFINE(). */
		zassert_equal(nfcs_start(&card, &listen_cfg), -EINVAL);
	}
}

/* The APDU handler: the command's INS byte, then 9000h. */
static unsigned int apdu_calls;

static enum nfcs_ce_action echo_ins(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				    size_t rsp_cap, size_t *rsp_len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(rsp_cap);
	apdu_calls++;
	rsp[0] = (cmd_len >= 2U) ? cmd[1] : 0x00U;
	rsp[1] = 0x90U;
	rsp[2] = 0x00U;
	*rsp_len = 3U;
	return NFCS_CE_SEND;
}

static enum nfcs_ce_action frame_fn(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				    size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_cap);
	*rsp_bits = 0U;
	return NFCS_CE_SILENT;
}

static enum nfcs_ce_action raw_fn(void *user, const uint8_t *cmd, const uint8_t *cmd_par,
				  size_t cmd_bits, uint8_t *rsp, uint8_t *rsp_par, size_t rsp_cap,
				  size_t *rsp_bits)
{
	(void)cmd_par;
	(void)rsp_par;
	return frame_fn(user, cmd, cmd_bits, rsp, rsp_cap, rsp_bits);
}

NFCS_CE_APDU_A_DEFINE(apdu_card, &id, NULL, 0U, echo_ins, NULL);

/* ce.h, Controller: each command the controller hands over goes to the handler. */
ZTEST(pn7160_ce, test_apdu_card_over_nfc_a)
{
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{sel_app, sizeof(sel_app)},
		{read_cc, sizeof(read_cc)},
	};
	const struct nfcs_discovery_cfg cfg = {.listen = &apdu_card};
	struct nfcs_nci_emul_rf_reader_state st;
	struct nfcs_ce_latency lat = {0};
	static const uint8_t sel_ins[] = {INS_SELECT};
	static const uint8_t read_ins[] = {INS_READ};

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_APDU);
	apdu_calls = 0U;
	zassert_ok(nfcs_ce_latency_attach(&card, &lat));
	reader(0x00U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_DESELECT);
	zassert_ok(nfcs_start(&card, &cfg));
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);
	nfcs_nci_emul_rf_reader_state(nci(), &st);
	zassert_true(st.done);
	zassert_equal(apdu_calls, 2U);
	expect_answer(0U, sel_ins, sizeof(sel_ins));
	expect_answer(1U, read_ins, sizeof(read_ins));
	zassert_equal(lat.count, 2U, "%u answers recorded", lat.count);
	zassert_ok(nfcs_ce_latency_attach(&card, NULL));
}

/* ce.h, Controller: the controller listens on NFC-B too, with an NFCID0 of its own. */
ZTEST(pn7160_ce, test_apdu_card_over_nfc_b)
{
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {{sel_app, sizeof(sel_app)}};
	const struct nfcs_discovery_cfg cfg = {.listen = &apdu_card};
	static const uint8_t sel_ins[] = {INS_SELECT};

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_APDU);
	apdu_calls = 0U;
	reader(0x01U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_FIELD_OFF);
	zassert_ok(nfcs_start(&card, &cfg));
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);
	zassert_equal(apdu_calls, 1U);
	expect_answer(0U, sel_ins, sizeof(sel_ins));
}

static const struct nfcs_listen_b id_b = {
	.nfcid0 = {0x01U, 0x02U, 0x03U, 0x04U},
	.application_data = {0xA0U, 0xA1U, 0xA2U, 0xA3U},
};
static const struct nfcs_listen_f id_f = {.system_code = {0x12U, 0xFCU}, .nfcid2 = {0x02U, 0xFEU}};
static const struct nfcs_listen_v id_v = {.uid = {1U, 2U, 3U, 4U, 5U, 6U, 7U, 0xE0U}};
NFCS_CE_FRAME_A_DEFINE(frame_a, &id2, frame_fn, NULL);
NFCS_CE_FRAME_B_DEFINE(frame_b, &id_b, frame_fn, NULL);
NFCS_CE_FRAME_F_DEFINE(frame_f, &id_f, frame_fn, NULL);
NFCS_CE_FRAME_V_DEFINE(frame_v, &id_v, frame_fn, NULL);
NFCS_CE_RAW_A_DEFINE(raw_a, &id2, raw_fn, NULL);
NFCS_CE_APDU_B_DEFINE(apdu_b, &id_b, echo_ins, NULL);

/*
 * ce.h, Controller: an ISO-DEP card on NFC-B, its own identity on air (the Listen B parameters
 * of NCI 2.0 Table 35), activated by a reader on NFC-B, each command to the handler.
 */
ZTEST(pn7160_ce, test_apdu_card_b_over_nfc_b)
{
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{sel_app, sizeof(sel_app)},
		{read_cc, sizeof(read_cc)},
	};
	const struct nfcs_discovery_cfg cfg = {.listen = &apdu_b};
	static const uint8_t sel_ins[] = {INS_SELECT};
	static const uint8_t read_ins[] = {INS_READ};
	uint8_t v[8];
	size_t len = 0U;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_APDU);
	apdu_calls = 0U;
	reader(0x01U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_DESELECT);
	zassert_ok(nfcs_start(&card, &cfg));
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);
	zassert_equal(apdu_calls, 2U);
	expect_answer(0U, sel_ins, sizeof(sel_ins));
	expect_answer(1U, read_ins, sizeof(read_ins));
	/* LB_NFCID0 and LB_APPLICATION_DATA (NCI 2.0 Table 138: 39h, 3Ah) are the profile's. */
	zassert_ok(nfcs_nci_emul_cfg_get(nci(), 0x39U, v, sizeof(v), &len));
	zassert_equal(len, 4U);
	zassert_mem_equal(v, id_b.nfcid0, 4U);
	zassert_ok(nfcs_nci_emul_cfg_get(nci(), 0x3AU, v, sizeof(v), &len));
	zassert_equal(len, 4U);
	zassert_mem_equal(v, id_b.application_data, 4U);
}

/*
 * ce.h, Controller: an NFC-A ISO-DEP card with its ATS (NFCS_CE_APDU_A_ATS_DEFINE()), served to a
 * reader, its historical bytes in LI_A_HIST_BY and the bit rate its TA(1) offers in
 * LI_A_BIT_RATE (NCI 2.0 Tables 42, 138: 59h, 5Bh). TA(1) A2h offers D=4 from the card (Digital
 * 2.3 Table 61): 424 kbit/s, 02h (Table 132).
 */
static const uint8_t hist_ats[] = {0x80U, 0x31U, 0x80U, 0x66U};
static const struct nfcs_ce_ats ats_a2 = {
	.ta1 = 0xA2U, .hist = hist_ats, .hist_len = sizeof(hist_ats)};
NFCS_CE_APDU_A_ATS_DEFINE(apdu_ats, &id, &ats_a2, echo_ins, NULL);

ZTEST(pn7160_ce, test_apdu_card_ats_on_the_controller)
{
	static const struct nfcs_nci_emul_rf_apdu cmds[] = {{sel_app, sizeof(sel_app)}};
	const struct nfcs_discovery_cfg cfg = {.listen = &apdu_ats};
	static const uint8_t sel_ins[] = {INS_SELECT};
	uint8_t v[NFCS_CE_HIST_MAX];
	size_t len = 0U;

	Z_TEST_SKIP_IFNDEF(CONFIG_NFC_STACK_CE_APDU);
	apdu_calls = 0U;
	reader(0x00U, cmds, ARRAY_SIZE(cmds), NFCS_NCI_EMUL_RF_READER_DESELECT);
	zassert_ok(nfcs_start(&card, &cfg));
	expect_ce_evt(NFCS_EVT_CE_ACTIVATED);
	expect_ce_evt(NFCS_EVT_CE_DEACTIVATED);
	zassert_equal(apdu_calls, 1U);
	expect_answer(0U, sel_ins, sizeof(sel_ins));
	zassert_ok(nfcs_nci_emul_cfg_get(nci(), 0x59U, v, sizeof(v), &len));
	zassert_equal(len, sizeof(hist_ats));
	zassert_mem_equal(v, hist_ats, sizeof(hist_ats));
	zassert_ok(nfcs_nci_emul_cfg_get(nci(), 0x5BU, v, sizeof(v), &len));
	zassert_equal(len, 1U);
	zassert_equal(v[0], 0x02U, "LI_A_BIT_RATE %02x", v[0]);
}

/* ce.h, Controller: frame and raw profiles are -ENOTSUP, before the chip. */
ZTEST(pn7160_ce, test_refusals_of_the_handler_kinds)
{
	const struct nfcs_ce_profile *const refused[] = {&frame_a, &frame_b, &frame_f, &frame_v,
							 &raw_a};

	for (size_t i = 0; i < ARRAY_SIZE(refused); i++) {
		const struct nfcs_discovery_cfg cfg = {.listen = refused[i]};

		zassert_equal(nfcs_start(&card, &cfg), -ENOTSUP, "profile %zu", i);
	}
}

static void before(void *f)
{
	ARG_UNUSED(f);
	(void)nfcs_stop(&card);
	pn7160_emul_restart(chip);
	/* An emulator restart is a power loss for the host. */
	nfcs_nci_power_lost(DEVICE_DT_GET(CHIP_NODE));
	memset(msg, 0, sizeof(msg));
	msg_len = 0U;
}

static void after(void *f)
{
	struct nfcs_nci_emul_stats st;

	ARG_UNUSED(f);
	(void)nfcs_stop(&card);
	nfcs_nci_emul_stats_get(nci(), &st);
	zassert_equal(st.violations, 0U, "emulator: %s", nfcs_nci_emul_violation(nci()));
}

ZTEST_SUITE(pn7160_ce, NULL, NULL, before, after, NULL);
