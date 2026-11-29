/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 4.1, 4.3, 5.2.6, 5.2.7, 6.1.8, 6.1.9, 6.2, 6.3.2, 7.1,
 *          8.3.3, Tables 10, 11, 33-37, 42, 43, 48-55, 59, 66, 78-81, 98, 130-134, 138;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6.2, 14.6.2, Tables 30,
 *          31 (Protocol Info), Table 10 (SENS_RES byte 1); NXP UM11495 Rev 1.8 section
 *          5.3.5, Table 14 (the Listen B defaults); NXP UM11495 Rev 1.8 section 6.1, Table 34
 *          (Keep Configuration) and chapter 11
 *          (every CORE_SET_CONFIG_CMD is an EEPROM write); subsys/nfc_stack/backend/backend.h
 *          and nci_backend.h (the contract under test); NXP UM11495 Rev 1.8 section 10.6.1,
 *          Table 93 (Standby mode)
 */

/*
 * The NCI backend's listen side against the emulated PN7160 and a remote
 * reader of its RF side (nci_emul_rf.h): host card emulation over the
 * ISO-DEP RF Interface in Listen Mode, one APDU each way.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/stack.h>

#include "fixture.h"
#include "pn7160_emul.h"

/* Opcodes. NCI 2.0 Table 139. */
#define OID_MAP        0x00U
#define OID_ROUTING    0x01U
#define OID_DISCOVER   0x03U
#define OID_DEACTIVATE 0x06U
#define OID_CORE_RESET 0x00U
#define OID_CORE_SET   0x02U
#define OID_CORE_GET   0x03U

/* Table 138 tags. */
#define LA_BIT_FRAME_SDD   0x30U
#define LA_PLATFORM_CONFIG 0x31U
#define LA_SEL_INFO        0x32U
#define LA_NFCID1          0x33U
#define LB_SENSB_INFO      0x38U
#define LB_NFCID0          0x39U
#define LB_APP_DATA        0x3AU
#define LB_SFGI            0x3BU
#define LB_FWI_ADC_FO      0x3CU
#define LB_BIT_RATE        0x3EU
#define LI_A_RATS_TB1      0x58U
#define LI_A_RATS_TC1      0x5CU
#define LI_A_HIST_BY       0x59U
#define LI_A_BIT_RATE      0x5BU

/* NFC_A/B_PASSIVE_LISTEN_MODE, Table 131; PROTOCOL_ISO_DEP, Table 133; ISO-DEP RF Interface. */
#define MODE_A_LISTEN 0x80U
#define MODE_B_LISTEN 0x81U
#define PROTO_ISO_DEP 0x04U
#define INTF_ISO_DEP  0x02U
#define MAP_LISTEN    0x02U

#define WAIT K_SECONDS(2)

static const struct nfcs_listen_a id = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U},
};
static uint8_t msg[64];
static size_t msg_len;

NFCS_CE_T4T_DEFINE(listen_tag, &id, msg, sizeof(msg), &msg_len, false);

/* The backend does not call the handler; the core does. */
static enum nfcs_ce_action no_apdu(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_cap);
	*rsp_len = 0U;
	return NFCS_CE_SILENT;
}

/*
 * An NFC-B card with a Protocol Info (Digital 2.3 Table 30): byte 1 offers D=2 and D=4 both ways
 * (Table 31), so 424 kbit/s at most; byte 2 FSCI 8, Type 4B; byte 3 FWI 9, ADC b3 0, NAD and DID
 * not; byte 4 SFGI 5. Each host field but the ISO-DEP bit differs from the PN7160's defaults
 * (UM11495 Table 14).
 */
static const struct nfcs_listen_b id_b = {
	.nfcid0 = {0x08U, 0x51U, 0x52U, 0x53U},
	.application_data = {0x10U, 0x20U, 0x30U, 0x40U},
	.protocol_info = {0x33U, 0x81U, 0x90U, 0x50U},
	.protocol_info_len = 4U,
};
/* One without a Protocol Info: the controller's defaults. */
static const struct nfcs_listen_b id_b_plain = {
	.nfcid0 = {0x08U, 0x61U, 0x62U, 0x63U},
	.application_data = {0x01U, 0x02U, 0x03U, 0x04U},
};

NFCS_CE_APDU_B_DEFINE(listen_card_b, &id_b, no_apdu, NULL);
NFCS_CE_APDU_B_DEFINE(listen_card_b_plain, &id_b_plain, no_apdu, NULL);

/*
 * An NFC-A card with its ATS (ce.h, NFCS_CE_APDU_A_ATS_DEFINE()): TA(1) 91h offers D=2 both ways
 * (Digital 2.3 Table 61), so LI_A_BIT_RATE 01h, 212 kbit/s (NCI 2.0 Table 132); three historical
 * bytes. Both differ from the PN7160's defaults (UM11495 Table 14: empty, 00h).
 */
static const uint8_t hist3[] = {0x31U, 0xC0U, 0x64U};
static const struct nfcs_ce_ats ats_212 = {.ta1 = 0x91U, .hist = hist3, .hist_len = sizeof(hist3)};

NFCS_CE_APDU_A_ATS_DEFINE(listen_card_ats, &id, &ats_212, no_apdu, NULL);

/* Two commands; the backend does not read them. A Select by name of the NDEF Tag Application
 * and a ReadBinary of 15 bytes (T4TOP Tables 10, 17), as a reader sends them.
 */
#define APP_NAME 0xD2U, 0x76U, 0x00U, 0x00U, 0x85U, 0x01U, 0x01U
static const uint8_t cmd0[] = {0x00U, 0xA4U, 0x04U, 0x00U, 7U, APP_NAME, 0x00U};
static const uint8_t cmd1[] = {0x00U, 0xB0U, 0x00U, 0x00U, 15U};
static uint8_t long_cmd[261];

static const struct nfcs_nci_emul_rf_apdu two[] = {
	{cmd0, sizeof(cmd0)},
	{cmd1, sizeof(cmd1)},
};

static const struct nfcs_backend_api *api(void)
{
	return fx_be->api;
}

static void listen_start(void)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};

	zassert_ok(api()->discovery_start(fx_be, &cfg));
}

static void reader(uint8_t tech, const struct nfcs_nci_emul_rf_apdu *cmds, uint8_t count,
		   enum nfcs_nci_emul_rf_reader_end end)
{
	struct nfcs_nci_emul_rf_reader r = {
		.tech = tech,
		.cmds = cmds,
		.count = count,
		.end = end,
	};

	if (tech == 0x00U) {
		/* RATS PARAM: FSDI 8, DID 0. Table 98. */
		r.act[0] = 0x80U;
		r.act_len = 1U;
	} else {
		/* ATTRIB from byte 2: NFCID0 and Param 1 to 4. Table 99. */
		static const uint8_t attrib[] = {0x01U, 0x02U, 0x03U, 0x04U,
						 0x00U, 0x08U, 0x01U, 0x00U};

		memcpy(r.act, attrib, sizeof(attrib));
		r.act_len = sizeof(attrib);
	}
	zassert_ok(nfcs_nci_emul_rf_reader_start(fx_nci(), &r));
}

static struct nfcs_backend_event wait_evt(uint8_t *rx, size_t cap)
{
	struct nfcs_backend_event evt = {.rx = rx, .rx_cap = cap};
	int ret = api()->wait_event(fx_be, &evt, WAIT);

	zassert_ok(ret, "wait_event: %d", ret);
	return evt;
}

static void expect_type(const struct nfcs_backend_event *evt, enum nfcs_backend_event_type t)
{
	struct nfcs_nci_emul_rf_reader_state st;

	nfcs_nci_emul_rf_reader_state(fx_nci(), &st);
	zassert_equal(evt->type, t, "event %d, not %d (reader refused: %s)", evt->type, t,
		      (st.refused != NULL) ? st.refused : "no");
}

static bool has_param(const uint8_t *p, size_t len, uint8_t mode)
{
	/* RF_DISCOVER_CMD: count, then pairs of mode and frequency. Table 66. */
	for (size_t i = 0U; (i < p[0]) && ((1U + 2U * i) < len); i++) {
		if (p[1U + 2U * i] == mode) {
			return true;
		}
	}
	return false;
}

static void cfg_expect(uint8_t tag, const uint8_t *v, size_t n)
{
	uint8_t buf[16];
	size_t len = 0U;

	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), tag, buf, sizeof(buf), &len));
	zassert_equal(len, n, "parameter 0x%02x: %zu bytes", tag, len);
	zassert_mem_equal(buf, v, n, "parameter 0x%02x", tag);
}

/* nci_backend.h get_caps(): listen NFC-A and NFC-B. */
ZTEST(nci_listen, test_caps_listen)
{
	struct nfcs_backend_caps caps = {0};

	zassert_ok(api()->get_caps(fx_be, &caps));
	zassert_equal(caps.listen_techs, NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_B));
}

/* discovery_start() with a profile: Keep Configuration, configuration, map, route, discover. */
ZTEST(nci_listen, test_start_configures)
{
	/* The SDD bits and, for the 7-byte NFCID1, the double-size bits (Digital 2.3 Table 10). */
	static const uint8_t sdd[] = {0x44U};
	static const uint8_t plat[] = {0x00U};
	static const uint8_t sel[] = {0x20U};
	uint8_t p[64];
	size_t n = 0U;
	struct nfcs_nci_emul_cmd c;
	uint8_t v = 0U;
	size_t vl = 0U;
	int i;

	listen_start();

	/* Keep Configuration (NCI 2.0 Table 5; UM11495 Table 34): the listen parameters stay. */
	i = nfcs_nci_emul_cmd_find_last(fx_nci(), NFCS_NCI_EMUL_GID_CORE, OID_CORE_RESET);
	zassert_true(i >= 0);
	zassert_ok(nfcs_nci_emul_cmd_get(fx_nci(), (uint32_t)i, &c));
	zassert_equal(c.payload[0], 0x00U, "Reset Type %u", c.payload[0]);

	/* The profile's identity (Tables 33, 34). */
	cfg_expect(LA_BIT_FRAME_SDD, sdd, 1U);
	cfg_expect(LA_PLATFORM_CONFIG, plat, 1U);
	cfg_expect(LA_SEL_INFO, sel, 1U);
	cfg_expect(LA_NFCID1, id.nfcid1, id.nfcid1_len);
	/* ISO-DEP on NFC-B (Table 36). */
	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), LB_SENSB_INFO, &v, 1U, &vl));
	zassert_true((v & BIT(0)) != 0U);

	/* ISO-DEP in Listen Mode to the ISO-DEP RF Interface (Tables 48, 49). */
	fx_rf_cmd_last(OID_MAP, p, sizeof(p), &n);
	zassert_equal(n, 4U);
	zassert_equal(p[0], 1U);
	zassert_equal(p[1], PROTO_ISO_DEP);
	zassert_equal(p[2], MAP_LISTEN);
	zassert_equal(p[3], INTF_ISO_DEP);

	/* Protocol-based route of ISO-DEP to the DH, switched on (Tables 50, 52, 55, 59, 116). */
	fx_rf_cmd_last(OID_ROUTING, p, sizeof(p), &n);
	zassert_equal(n, 7U);
	zassert_equal(p[0], 0x00U);
	zassert_equal(p[1], 1U);
	zassert_equal(p[2], 0x01U);
	zassert_equal(p[3], 3U);
	zassert_equal(p[4], 0x00U);
	zassert_equal(p[5], 0x01U);
	zassert_equal(p[6], PROTO_ISO_DEP);

	/* An NFC-A card listens on NFC-A alone: no answer to an NFC-B poll (Tables 66, 131). */
	fx_rf_cmd_last(OID_DISCOVER, p, sizeof(p), &n);
	zassert_equal(p[0], 1U, "%u configurations", p[0]);
	zassert_true(has_param(p, n, MODE_A_LISTEN));
	zassert_false(has_param(p, n, MODE_B_LISTEN), "an NFC-A card listens on NFC-A alone");
	zassert_false(has_param(p, n, 0x00U), "no poll while listening");
}

/*
 * ce.h, Controller; nci_backend.h, Listen: LI_A_RATS_TC1 offers DID (NCI 2.0 Table 43), as the
 * stack's own ISO-DEP sends TC(1) 02h on a radio; the emulated chip starts with it clear.
 */
ZTEST(nci_listen, test_listen_tc1_offers_did)
{
	uint8_t v = 0U;
	size_t vl = 0U;

	listen_start();
	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), LI_A_RATS_TC1, &v, 1U, &vl));
	zassert_equal(v & BIT(1), BIT(1), "LI_A_RATS_TC1 0x%02x", v);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_RATS_TC1), 1U);
}

/* CORE_SET_CONFIG_CMD is an EEPROM write (UM11495 chapter 11): read, compare, write on difference.
 */
ZTEST(nci_listen, test_config_written_once)
{
	struct nfcs_nci_emul_stats st;
	uint32_t after_first;

	listen_start();
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	zassert_true(st.cfg_sets >= 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LB_SENSB_INFO), 0U,
		      "LB_SENSB_INFO already announces ISO-DEP: not written");
	after_first = st.cfg_sets;
	/* A write to a non-volatile controller: reset and initialised again (nci_backend.h). */
	zassert_equal(st.resets, 2U, "%u resets", st.resets);
	zassert_ok(api()->stop(fx_be));

	listen_start();
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	zassert_equal(st.cfg_sets, after_first, "a second start wrote the configuration again");
	/*
	 * Nothing written: one reset only after a power-down (runtime PM), none when
	 * the controller stayed initialised.
	 */
	zassert_equal(st.resets, pm_device_runtime_is_enabled(fx_dev) ? 3U : 2U, "%u resets",
		      st.resets);
}

/* The controller's own bits of LB_SENSB_INFO are written back as read (NCI 2.0 Table 36). */
ZTEST(nci_listen, test_controller_bits_kept)
{
	static const uint8_t no_isodep[] = {0x80U};
	uint8_t v = 0U;
	size_t n = 0U;

	zassert_ok(nfcs_nci_emul_cfg_set(fx_nci(), LB_SENSB_INFO, no_isodep, 1U));
	listen_start();
	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), LB_SENSB_INFO, &v, 1U, &n));
	zassert_equal(v, 0x81U, "LB_SENSB_INFO 0x%02x", v);
}

/* An activation on another interface is not reported, and its data are dropped. */
ZTEST(nci_listen, test_other_activation_not_reported)
{
	/* NFC-A listen on the Frame RF Interface (NCI 2.0 Tables 78, 131, 134). */
	static const uint8_t act[] = {0x01U, 0x01U,         PROTO_ISO_DEP, MODE_A_LISTEN, 255U, 1U,
				      0U,    MODE_A_LISTEN, 0x00U,         0x00U,         0U};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt = {.rx = rx, .rx_cap = sizeof(rx)};

	listen_start();
	zassert_ok(nfcs_nci_emul_queue_activated(fx_nci(), act, sizeof(act), 0U));
	zassert_ok(nfcs_nci_emul_queue_data(fx_nci(), 0U, 0U, cmd1, sizeof(cmd1), 0U));
	zassert_equal(api()->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
}

/* NCI 2.0 section 6.3.2: a routing table not smaller than Max Routing Table Size. */
ZTEST(nci_listen, test_routing_too_large)
{
	struct nfcs_nci_emul_init_info ii;
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	/* One protocol-based entry is 5 octets (Tables 52, 55). */
	ii.max_routing_table = 5U;
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	zassert_equal(api()->discovery_start(fx_be, &cfg), -ENOTSUP);
	zassert_equal(fx_rf_cmds(OID_ROUTING), 0U);
}

/* A reader on NFC-A: activation, APDUs both ways, S(DESELECT), and a wake-up from sleep. */
ZTEST(nci_listen, test_reader_a_session)
{
	static const uint8_t rsp0[] = {0x90U, 0x00U};
	static const uint8_t rsp1[] = {0x00U, 0x0FU, 0x20U, 0x90U, 0x00U};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_nci_emul_rf_reader_state st;
	struct nfcs_backend_event evt;
	uint8_t a[16];
	size_t al = 0U;

	listen_start();
	reader(0x00U, two, 2U, NFCS_NCI_EMUL_RF_READER_DESELECT);

	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);

	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_false(evt.rx_overflow);
	zassert_equal(evt.rx_len, sizeof(cmd0));
	zassert_mem_equal(rx, cmd0, sizeof(cmd0));
	zassert_ok(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT));

	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_equal(evt.rx_len, sizeof(cmd1));
	zassert_mem_equal(rx, cmd1, sizeof(cmd1));
	zassert_ok(api()->send(fx_be, rsp1, sizeof(rsp1), WAIT));

	/* RF_DEACTIVATE_NTF (Sleep Mode, Endpoint_Request). NCI 2.0 section 8.3.3.3. */
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_DEACTIVATED);
	nfcs_nci_emul_rf_reader_state(fx_nci(), &st);
	zassert_true(st.done);
	zassert_equal(st.answers, 2U);
	zassert_ok(nfcs_nci_emul_rf_reader_answer(fx_nci(), 1U, a, sizeof(a), &al));
	zassert_equal(al, sizeof(rsp1));
	zassert_mem_equal(a, rsp1, sizeof(rsp1));
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_LISTEN_SLEEP);

	/* Not activated: nothing to answer. */
	zassert_equal(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT), -ENOTCONN);

	/* Woken from RFST_LISTEN_SLEEP. NCI 2.0 section 5.2.7. */
	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_ok(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT));
}

/* An NFC-A card is not served to a reader on NFC-B: discovery does not listen there. */
ZTEST(nci_listen, test_nfc_a_card_not_served_on_nfc_b)
{
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt = {.rx = rx, .rx_cap = sizeof(rx)};

	listen_start();
	reader(0x01U, two, 1U, NFCS_NCI_EMUL_RF_READER_STAY);
	zassert_equal(api()->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
}

/* The reader's field goes: RF_DEACTIVATE_NTF (Discovery, RF_Link_Loss); listening goes on. */
ZTEST(nci_listen, test_field_off_then_next_reader)
{
	static const uint8_t rsp0[] = {0x90U, 0x00U};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;

	listen_start();
	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_FIELD_OFF);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_ok(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT));
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_DEACTIVATED);

	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
}

/*
 * A controller that deactivates to RFST_IDLE on its own in listen, against NCI 2.0 section 5.2.6:
 * the backend reports the deactivation and starts discovery again with RF_DISCOVER_CMD (section
 * 5.2.1), so the next reader is served. Sleep and Discovery types need no command (sections
 * 5.2.6, 5.2.7).
 */
ZTEST(nci_listen, test_idle_deactivation_restarts_listen)
{
	static const uint8_t rsp0[] = {0x90U, 0x00U};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;
	uint32_t discovers;

	listen_start();
	discovers = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DISCOVER);
	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_IDLE);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_ok(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT));
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_DEACTIVATED);
	zassert_equal(nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DISCOVER),
		      discovers + 1U, "no RF_DISCOVER_CMD after the Idle deactivation");

	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_FIELD_OFF);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_ok(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT));
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_DEACTIVATED);
	zassert_equal(nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DISCOVER),
		      discovers + 1U, "RF_DISCOVER_CMD after a Discovery deactivation");
}

/*
 * An Idle Mode notification with reason DH_Request in listen is the answer to a command of the
 * host's (NCI 2.0 section 5.2.6), not one of this run: the controller is still discovering, so
 * no RF_DISCOVER_CMD follows and the stop still sends RF_DEACTIVATE_CMD (Idle Mode), which leaves
 * it in RFST_IDLE (section 5.2.2).
 */
ZTEST(nci_listen, test_idle_deactivation_of_the_host_not_restarted)
{
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt = {.rx = rx, .rx_cap = sizeof(rx)};
	uint32_t discovers;
	uint32_t deacts;

	listen_start();
	discovers = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DISCOVER);
	deacts = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DEACTIVATE);
	/* Idle Mode, DH_Request; the emulated controller's RF state stays RFST_DISCOVERY. */
	zassert_ok(nfcs_nci_emul_deactivate(fx_nci(), 0x00U, 0x00U, 0U));
	zassert_equal(api()->wait_event(fx_be, &evt, K_MSEC(20)), -EAGAIN);
	zassert_equal(nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DISCOVER),
		      discovers, "RF_DISCOVER_CMD after a deactivation of the host's");
	zassert_ok(api()->stop(fx_be));
	zassert_equal(nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DEACTIVATE),
		      deacts + 1U, "no RF_DEACTIVATE_CMD at the stop");
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_IDLE);
}

/* The reader leaves after its command: send() is -ENOTCONN, and listening goes on. */
ZTEST(nci_listen, test_reader_leaves_before_answer)
{
	static const uint8_t rsp0[] = {0x90U, 0x00U};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;

	listen_start();
	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_LEAVE);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	/* Let the deactivation arrive before the answer. */
	k_sleep(K_MSEC(5));
	zassert_equal(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT), -ENOTCONN);
	/* Its notification does not report a second deactivation; the next reader is served. */
	reader(0x00U, two, 0U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
}

/* A command longer than the caller's buffer: LISTEN_DATA with rx_overflow, the session goes on. */
ZTEST(nci_listen, test_command_too_long)
{
	static const uint8_t sw[] = {0x67U, 0x00U};
	const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{long_cmd, sizeof(long_cmd)},
		{cmd1, sizeof(cmd1)},
	};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;

	memset(long_cmd, 0x5AU, sizeof(long_cmd));
	listen_start();
	reader(0x00U, cmds, 2U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_true(evt.rx_overflow);
	zassert_ok(api()->send(fx_be, sw, sizeof(sw), WAIT));
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_false(evt.rx_overflow);
	zassert_equal(evt.rx_len, sizeof(cmd1));
}

/* Longer than the backend holds: dropped by the NCI core, still LISTEN_DATA with rx_overflow. */
ZTEST(nci_listen, test_command_beyond_backend)
{
	static uint8_t huge[300];
	const struct nfcs_nci_emul_rf_apdu cmds[] = {
		{huge, sizeof(huge)},
		{cmd1, sizeof(cmd1)},
	};
	static const uint8_t sw[] = {0x67U, 0x00U};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;

	listen_start();
	reader(0x00U, cmds, 2U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_true(evt.rx_overflow);
	zassert_ok(api()->send(fx_be, sw, sizeof(sw), WAIT));
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_equal(evt.rx_len, sizeof(cmd1));
}

/* stop() in RFST_LISTEN_ACTIVE: Idle Mode and its notification; RFST_IDLE. */
ZTEST(nci_listen, test_stop_while_active)
{
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;
	uint8_t p[4];
	size_t n = 0U;

	listen_start();
	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	/* No polled target to release. nci_backend.h deactivate(). */
	zassert_equal(api()->deactivate(fx_be, NFCS_RELEASE_DROP), -ENOTCONN);
	zassert_ok(api()->stop(fx_be));
	fx_rf_cmd_last(OID_DEACTIVATE, p, sizeof(p), &n);
	zassert_equal(p[0], 0x00U);
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_IDLE);
	/* A poll start after it works as before. */
	fx_start();
}

/* NCI 2.0 section 6.3.2: only routing the controller announces. Technology-based only. */
ZTEST(nci_listen, test_technology_routing)
{
	struct nfcs_nci_emul_init_info ii;
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;
	uint8_t p[32];
	size_t n = 0U;

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	ii.features[1] = BIT(1);
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	listen_start();
	fx_rf_cmd_last(OID_ROUTING, p, sizeof(p), &n);
	/* More 0, one entry: NFC-A to the DH (Tables 52, 54, 130). */
	zassert_equal(n, 7U);
	zassert_equal(p[1], 1U);
	zassert_equal(p[2], 0x00U);
	zassert_equal(p[6], 0x00U);
	reader(0x00U, two, 0U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
}

/* No routing announced: no RF_SET_LISTEN_MODE_ROUTING_CMD at all. */
ZTEST(nci_listen, test_no_routing_announced)
{
	struct nfcs_nci_emul_init_info ii;

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	ii.features[1] = 0U;
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	listen_start();
	zassert_equal(fx_rf_cmds(OID_ROUTING), 0U);
}

/* Refusals: no ISO-DEP RF Interface, poll and listen at once, a profile without an identity. */
ZTEST(nci_listen, test_start_refusals)
{
	struct nfcs_nci_emul_init_info ii;
	const struct nfcs_discovery_cfg both = {
		.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
		.listen = &listen_tag,
	};
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};

	zassert_equal(api()->discovery_start(fx_be, &both), -ENOTSUP);

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	ii.intf_count = 1U;
	ii.intf[0] = 0x01U;
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	zassert_equal(api()->discovery_start(fx_be, &cfg), -ENOTSUP);
	/* Idle again: a start works once the interface is back. */
	ii.intf_count = 2U;
	ii.intf[1] = INTF_ISO_DEP;
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	listen_start();
}

/*
 * The listen start's own CORE_GET_CONFIG_CMD or CORE_SET_CONFIG_CMD (@p oid)
 * gets a response with Status
 * STATUS_FAILED (NCI 2.0 Table 129): the start is -EIO.
 */
static void config_rsp_fails(uint8_t oid)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};
	/* Response, GID 0, @p oid, 2 octets: STATUS_FAILED, no parameter. NCI 2.0 Tables 11, 12. */
	const uint8_t failed[] = {0x40U, oid, 0x02U, 0x03U, 0x00U};
	const struct nfcs_nci_emul_pkt pkt = {.data = failed, .len = sizeof(failed)};
	const struct nfcs_nci_emul_script fail = {
		.gid = NFCS_NCI_EMUL_GID_CORE,
		.oid = oid,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};
	uint32_t n;

	/* How many the start sends from the defaults: the chip part's own come first. */
	listen_start();
	n = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_CORE, oid);
	zassert_ok(api()->stop(fx_be));
	conf->reset();
	/*
	 * The start from the defaults writes, so it initialises twice: the chip
	 * part's own commands come before the listen one and again after it, n =
	 * 2k + 1. The first k pass.
	 */
	zassert_true((n % 2U) == 1U, "%u commands", n);
	if (n > 1U) {
		const struct nfcs_nci_emul_script pass = {.gid = NFCS_NCI_EMUL_GID_CORE,
							  .oid = oid,
							  .times = (uint8_t)((n - 1U) / 2U)};

		zassert_ok(nfcs_nci_emul_script(fx_nci(), &pass));
	}
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &fail));
	zassert_equal(api()->discovery_start(fx_be, &cfg), -EIO);
}

/* CORE_GET_CONFIG_RSP and CORE_SET_CONFIG_RSP with a Status other than STATUS_OK: -EIO. */
ZTEST(nci_listen, test_config_refused)
{
	config_rsp_fails(OID_CORE_GET);
	conf->reset();
	config_rsp_fails(OID_CORE_SET);
}

/*
 * Reader and card mode in turn: after the first listen start wrote the
 * listen parameters, poll starts keep them (Keep Configuration), so no later
 * switch writes (UM11495 chapter 11: every write is an EEPROM write).
 */
ZTEST(nci_listen, test_poll_listen_switch_writes_once)
{
	struct nfcs_nci_emul_stats st;
	uint32_t first;
	uint8_t v = 0U;
	size_t n = 0U;

	fx_start();
	zassert_ok(api()->stop(fx_be));
	listen_start();
	zassert_ok(api()->stop(fx_be));
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	first = st.cfg_sets;
	zassert_true(first >= 1U);
	for (int i = 0; i < 2; i++) {
		fx_start();
		zassert_ok(api()->stop(fx_be));
		listen_start();
		zassert_ok(api()->stop(fx_be));
	}
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	zassert_equal(st.cfg_sets, first, "%u CORE_SET_CONFIG_CMD after the first listen start",
		      st.cfg_sets - first);
	/* And the poll starts kept them. */
	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), LA_SEL_INFO, &v, 1U, &n));
	zassert_equal(v, 0x20U);
}

/*
 * CORE_GET_CONFIG_RSP with STATUS_INVALID_PARAM (NCI 2.0 section 4.3.2): the
 * backend reads the parameters one by one, and leaves out the one the
 * controller does not have; the start goes on.
 */
ZTEST(nci_listen, test_invalid_param_read_one_by_one)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};
	/* Response GID 0 OID 03h: STATUS_INVALID_PARAM, 1 parameter, LI_A_RATS_TC1 with Len 0. */
	static const uint8_t invalid[] = {0x40U, 0x03U, 0x04U, 0x09U, 0x01U, LI_A_RATS_TC1, 0x00U};
	const struct nfcs_nci_emul_pkt pkt = {.data = invalid, .len = sizeof(invalid)};
	const struct nfcs_nci_emul_script raw = {
		.gid = NFCS_NCI_EMUL_GID_CORE,
		.oid = OID_CORE_GET,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};
	uint32_t n;

	/* The chip part's own reads before the listen one, as in config_rsp_fails(). */
	listen_start();
	n = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_CORE, OID_CORE_GET);
	zassert_ok(api()->stop(fx_be));
	conf->reset();
	zassert_true((n % 2U) == 1U, "%u commands", n);
	if (n > 1U) {
		const struct nfcs_nci_emul_script pass = {.gid = NFCS_NCI_EMUL_GID_CORE,
							  .oid = OID_CORE_GET,
							  .times = (uint8_t)((n - 1U) / 2U)};

		zassert_ok(nfcs_nci_emul_script(fx_nci(), &pass));
	}
	/*
	 * The batch read, then the ten readable ones one by one (four of Listen A, six of Listen
	 * B), then LI_A_RATS_TC1 refused.
	 */
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &raw));
	{
		const struct nfcs_nci_emul_script ten = {
			.gid = NFCS_NCI_EMUL_GID_CORE, .oid = OID_CORE_GET, .times = 10U};

		zassert_ok(nfcs_nci_emul_script(fx_nci(), &ten));
	}
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &raw));
	zassert_ok(api()->discovery_start(fx_be, &cfg));
	/* The others written, the one the controller does not have left out. */
	zassert_true(nfcs_nci_emul_cfg_writes(fx_nci(), LA_SEL_INFO) >= 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_RATS_TC1), 0U);
}

/* discovery_start() while listening: -EBUSY. */
ZTEST(nci_listen, test_start_twice)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};

	listen_start();
	zassert_equal(api()->discovery_start(fx_be, &cfg), -EBUSY);
}

/*
 * nci_backend.h, Power: a listen session keeps the PN7160 out of Standby mode
 * from before its discovery (Mode 0x00, UM11495 Table 93, sent in RFST_IDLE):
 * the chip refuses the mode command once a reader has activated the card
 * (STATUS_SEMANTIC_ERROR, Table 95, seen on the bench) and may NACK the host
 * while in Standby (section 4.2.3). The activation sends no mode command. The
 * session ends as a poll session does: suspended with runtime PM, Standby mode
 * on without.
 */
ZTEST(nci_listen, test_session_power)
{
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;
	struct pn7160_emul_stats st;
	uint32_t modes;
	int mode_at;
	int disc_at;

	listen_start();
	zassert_true(pn7160_emul_ven(fx_emul));
	zassert_false(pn7160_emul_standby(fx_emul), "Standby mode on while listening");
	mode_at = nfcs_nci_emul_cmd_find_last(fx_nci(), NFCS_NCI_EMUL_GID_PROP, 0x00U);
	disc_at = nfcs_nci_emul_cmd_find_last(fx_nci(), NFCS_NCI_EMUL_GID_RF, OID_DISCOVER);
	zassert_true((mode_at >= 0) && (mode_at < disc_at), "mode %d, discover %d", mode_at,
		     disc_at);
	pn7160_emul_stats_get(fx_emul, &st);
	modes = st.power_modes;
	reader(0x00U, two, 2U, NFCS_NCI_EMUL_RF_READER_DESELECT);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	zassert_false(pn7160_emul_standby(fx_emul), "Standby mode on with a reader on the card");
	pn7160_emul_stats_get(fx_emul, &st);
	zassert_equal(st.power_modes, modes, "a mode command at the activation");
	zassert_ok(api()->stop(fx_be));
	if (pm_device_runtime_is_enabled(fx_dev)) {
		zassert_false(pn7160_emul_ven(fx_emul));
	} else {
		zassert_true(pn7160_emul_ven(fx_emul));
		zassert_true(pn7160_emul_standby(fx_emul), "Standby mode off after the stop");
	}
}

/*
 * The emulated PN7160 as the chip on the bench: CORE_SET_POWER_MODE_CMD in
 * RFST_LISTEN_ACTIVE is STATUS_SEMANTIC_ERROR (UM11495 section 10.6.1, Table 95)
 * and the mode does not change.
 */
ZTEST(nci_listen, test_power_mode_refused_with_a_reader_on_the_card)
{
	static const uint8_t on = 0x01U;
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;
	uint8_t rsp[4];
	size_t len = 0U;

	listen_start();
	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	zassert_equal(nfcs_nci_emul_rf_state(fx_nci()), NFCS_NCI_EMUL_RFST_LISTEN_ACTIVE);
	zassert_ok(nfcs_nci_cmd(fx_dev, NFCS_NCI_GID_PROPRIETARY, 0x00U, &on, 1U, rsp, sizeof(rsp),
				&len));
	zassert_equal(len, 1U);
	zassert_equal(rsp[0], 0x06U, "Status 0x%02x", rsp[0]);
	zassert_false(pn7160_emul_standby(fx_emul), "the refused mode was applied");
}

/*
 * A listen start with the controller still initialised after a stop (no runtime
 * PM): no hard reset and no CORE_RESET_CMD (UM11495 Table 34: a reset reboots the
 * chip), the stored listen configuration compared and not written again, and
 * the controller listens as after a cold start.
 */
ZTEST(nci_listen, test_warm_listen_start)
{
	struct nfcs_nci_emul_stats before;
	struct nfcs_nci_emul_stats after;
	struct nfcs_backend_event evt;
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];

	if (pm_device_runtime_is_enabled(fx_dev)) {
		ztest_test_skip();
	}
	listen_start();
	zassert_ok(api()->stop(fx_be));
	nfcs_nci_emul_stats_get(fx_nci(), &before);

	listen_start();
	nfcs_nci_emul_stats_get(fx_nci(), &after);
	zassert_equal(after.hard_resets, before.hard_resets, "a hard reset on a warm start");
	zassert_equal(after.resets, before.resets, "a CORE_RESET_CMD on a warm start");
	zassert_equal(after.cfg_sets, before.cfg_sets, "a configuration write on a warm start");
	reader(0x00U, two, 2U, NFCS_NCI_EMUL_RF_READER_DESELECT);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
}

static void start_profile(const struct nfcs_ce_profile *p)
{
	const struct nfcs_discovery_cfg cfg = {.listen = p};

	zassert_ok(api()->discovery_start(fx_be, &cfg));
}

/*
 * nci_backend.h, Listen: LA_BIT_FRAME_SDD carries the UID-size bits b8b7 of SENS_RES byte 1 as
 * the NFCID1 length gives them (Digital 2.3 Table 10: 00b single, 01b double, 10b triple), beside
 * the profile's SDD bits, whatever size bits its SENS_RES holds; the PN7160 does not form them
 * itself. b6, RFU, stays the controller's.
 */
static const struct nfcs_listen_a id_single = {
	.sens_res = {0x04U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1_len = 4U,
	.nfcid1 = {0x5AU, 0x11U, 0x22U, 0x33U},
};
static const struct nfcs_listen_a id_triple = {
	.sens_res = {0x82U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1_len = 10U,
	.nfcid1 = {0x04U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U, 0x99U},
};

/* Size bits that disagree with the length, as in a copy read through a radio that lost them. */
static const struct nfcs_listen_a id_double_as_single = {
	.sens_res = {0x04U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04U, 0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U},
};
static const struct nfcs_listen_a id_single_as_double = {
	.sens_res = {0x44U, 0x00U},
	.sel_res = 0x20U,
	.nfcid1_len = 4U,
	.nfcid1 = {0x5AU, 0x11U, 0x22U, 0x33U},
};

NFCS_CE_APDU_A_DEFINE(listen_card_single, &id_single, NULL, 0U, no_apdu, NULL);
NFCS_CE_APDU_A_DEFINE(listen_card_triple, &id_triple, NULL, 0U, no_apdu, NULL);
NFCS_CE_APDU_A_DEFINE(listen_card_double_as_single, &id_double_as_single, NULL, 0U, no_apdu, NULL);
NFCS_CE_APDU_A_DEFINE(listen_card_single_as_double, &id_single_as_double, NULL, 0U, no_apdu, NULL);

ZTEST(nci_listen, test_listen_sdd_carries_the_uid_size)
{
	static const uint8_t single[] = {0x04U};
	static const uint8_t dbl[] = {0x44U};
	static const uint8_t triple[] = {0x82U};
	static const uint8_t own_rfu[] = {0x21U};
	static const uint8_t dbl_rfu[] = {0x64U};

	start_profile(&listen_card_triple);
	cfg_expect(LA_BIT_FRAME_SDD, triple, 1U);
	zassert_ok(api()->stop(fx_be));

	start_profile(&listen_card_single);
	cfg_expect(LA_BIT_FRAME_SDD, single, 1U);
	zassert_ok(api()->stop(fx_be));

	listen_start();
	cfg_expect(LA_BIT_FRAME_SDD, dbl, 1U);
	zassert_ok(api()->stop(fx_be));

	/* The size bits follow the NFCID1 length, not SENS_RES as given. */
	start_profile(&listen_card_double_as_single);
	cfg_expect(LA_BIT_FRAME_SDD, dbl, 1U);
	zassert_ok(api()->stop(fx_be));
	start_profile(&listen_card_single_as_double);
	cfg_expect(LA_BIT_FRAME_SDD, single, 1U);
	zassert_ok(api()->stop(fx_be));

	/* The controller's b6 written back as read. */
	zassert_ok(nfcs_nci_emul_cfg_set(fx_nci(), LA_BIT_FRAME_SDD, own_rfu, 1U));
	listen_start();
	cfg_expect(LA_BIT_FRAME_SDD, dbl_rfu, 1U);
}

static void expect_lb(const uint8_t *nfcid0, const uint8_t *app, uint8_t sfgi, uint8_t fwi_adc_fo,
		      uint8_t bit_rate)
{
	uint8_t v = 0U;
	size_t n = 0U;

	cfg_expect(LB_NFCID0, nfcid0, 4U);
	cfg_expect(LB_APP_DATA, app, 4U);
	cfg_expect(LB_SFGI, &sfgi, 1U);
	cfg_expect(LB_FWI_ADC_FO, &fwi_adc_fo, 1U);
	cfg_expect(LB_BIT_RATE, &bit_rate, 1U);
	/* ISO-DEP on NFC-B (Table 36). */
	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), LB_SENSB_INFO, &v, 1U, &n));
	zassert_true((v & BIT(0)) != 0U, "LB_SENSB_INFO 0x%02x", v);
}

/*
 * An NFC-B ISO-DEP card (ce.h, Controller): NFCID0, Application Data and the host's fields of its
 * Protocol Info in the Listen B parameters (NCI 2.0 Tables 35 to 37): LB_BIT_RATE 02h, 424 kbit/s
 * (Table 132); LB_FWI_ADC_FO FWI 9, ADC b3 0, DID 0, the controller's bits as read (05h has none
 * set); LB_SFGI 5. Discovery listens on NFC-B alone, ISO-DEP is routed to the host, and a reader on
 * NFC-B is served.
 */
ZTEST(nci_listen, test_nfc_b_card_presents_the_profiles_identity)
{
	static const uint8_t rsp0[] = {0x90U, 0x00U};
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;
	uint8_t p[64];
	size_t n = 0U;

	start_profile(&listen_card_b);
	expect_lb(id_b.nfcid0, id_b.application_data, 0x05U, 0x90U, 0x02U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LB_SENSB_INFO), 0U,
		      "LB_SENSB_INFO already announces ISO-DEP: not written");
	/* The NFC-A identity is not this card's: neither compared nor written. */
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LA_NFCID1), 0U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LA_SEL_INFO), 0U);

	fx_rf_cmd_last(OID_MAP, p, sizeof(p), &n);
	zassert_equal(n, 4U);
	zassert_equal(p[1], PROTO_ISO_DEP);
	zassert_equal(p[2], MAP_LISTEN);
	fx_rf_cmd_last(OID_ROUTING, p, sizeof(p), &n);
	zassert_equal(n, 7U);
	zassert_equal(p[6], PROTO_ISO_DEP);
	fx_rf_cmd_last(OID_DISCOVER, p, sizeof(p), &n);
	zassert_equal(p[0], 1U, "%u configurations", p[0]);
	zassert_true(has_param(p, n, MODE_B_LISTEN));
	zassert_false(has_param(p, n, MODE_A_LISTEN), "an NFC-B card listens on NFC-B alone");

	reader(0x01U, two, 1U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_DATA);
	zassert_mem_equal(rx, cmd0, sizeof(cmd0));
	zassert_ok(api()->send(fx_be, rsp0, sizeof(rsp0), WAIT));
}

/* The NFC-B card's configuration is written once: a second start reads, compares, writes nothing.
 */
ZTEST(nci_listen, test_nfc_b_card_config_written_once)
{
	struct nfcs_nci_emul_stats st;
	uint32_t first;

	start_profile(&listen_card_b);
	zassert_ok(api()->stop(fx_be));
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	first = st.cfg_sets;
	zassert_true(first >= 1U);
	start_profile(&listen_card_b);
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	zassert_equal(st.cfg_sets, first, "a second start wrote the configuration again");
}

/* An NFC-B card is not served to a reader on NFC-A: discovery does not listen there. */
ZTEST(nci_listen, test_nfc_b_card_not_served_on_nfc_a)
{
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt = {.rx = rx, .rx_cap = sizeof(rx)};

	start_profile(&listen_card_b);
	reader(0x00U, two, 1U, NFCS_NCI_EMUL_RF_READER_STAY);
	zassert_equal(api()->wait_event(fx_be, &evt, K_MSEC(50)), -EAGAIN);
}

/* Technology-based routing only (NCI 2.0 Table 10): an NFC-B card routes NFC-B alone (Table 54). */
ZTEST(nci_listen, test_nfc_b_card_technology_routing)
{
	struct nfcs_nci_emul_init_info ii;
	uint8_t rx[CONFIG_NFC_STACK_CE_T4T_APDU_MAX];
	struct nfcs_backend_event evt;
	uint8_t p[32];
	size_t n = 0U;

	nfcs_nci_emul_init_info_get(fx_nci(), &ii);
	ii.features[1] = BIT(1);
	nfcs_nci_emul_init_info_set(fx_nci(), &ii);
	start_profile(&listen_card_b);
	fx_rf_cmd_last(OID_ROUTING, p, sizeof(p), &n);
	/* More 0, one entry: NFC-B to the DH (Tables 52, 54, 130). */
	zassert_equal(n, 7U);
	zassert_equal(p[1], 1U);
	zassert_equal(p[2], 0x00U);
	zassert_equal(p[6], 0x01U);
	reader(0x01U, two, 0U, NFCS_NCI_EMUL_RF_READER_STAY);
	evt = wait_evt(rx, sizeof(rx));
	expect_type(&evt, NFCS_BE_EVT_LISTEN_ACTIVATED);
}

/*
 * Nothing left behind (nci_backend.h, Listen): an NFC-A card started after an NFC-B one presents
 * on NFC-B the chip's defaults, not the NFC-B card's identity: LB_NFCID0, LB_SFGI and
 * LB_FWI_ADC_FO from the chip's description (UM11495 Table 14: 00000000h, 00h, 05h),
 * LB_APPLICATION_DATA and LB_BIT_RATE as NCI 2.0 Table 35 gives them (00000000h, 106 kbit/s).
 */
ZTEST(nci_listen, test_nfc_a_card_after_nfc_b_presents_none_of_it)
{
	static const uint8_t zero4[] = {0x00U, 0x00U, 0x00U, 0x00U};

	start_profile(&listen_card_b);
	zassert_ok(api()->stop(fx_be));
	listen_start();
	expect_lb(zero4, zero4, 0x00U, 0x05U, 0x00U);
	cfg_expect(LA_NFCID1, id.nfcid1, id.nfcid1_len);
}

/* An NFC-B card without a Protocol Info after one with it: the chip's defaults, not the last's. */
ZTEST(nci_listen, test_nfc_b_card_without_protocol_info_inherits_none)
{
	start_profile(&listen_card_b);
	zassert_ok(api()->stop(fx_be));
	start_profile(&listen_card_b_plain);
	expect_lb(id_b_plain.nfcid0, id_b_plain.application_data, 0x00U, 0x05U, 0x00U);
}

/*
 * nci_backend.h, Listen: a Listen B parameter the controller does not have (STATUS_INVALID_PARAM,
 * NCI 2.0 section 4.3.2), here LB_BIT_RATE, is neither compared nor written; the others are.
 */
ZTEST(nci_listen, test_nfc_b_card_param_absent_left_out)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_card_b};
	/* Response GID 0 OID 03h: STATUS_INVALID_PARAM, 1 parameter, LB_BIT_RATE with Len 0. */
	static const uint8_t invalid[] = {0x40U, 0x03U, 0x04U, 0x09U, 0x01U, LB_BIT_RATE, 0x00U};
	const struct nfcs_nci_emul_pkt pkt = {.data = invalid, .len = sizeof(invalid)};
	const struct nfcs_nci_emul_script raw = {
		.gid = NFCS_NCI_EMUL_GID_CORE,
		.oid = OID_CORE_GET,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};
	const struct nfcs_nci_emul_script five = {
		.gid = NFCS_NCI_EMUL_GID_CORE, .oid = OID_CORE_GET, .times = 5U};
	uint32_t n;

	/* The chip part's own reads before the listen one, as in config_rsp_fails(). */
	start_profile(&listen_card_b);
	n = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_CORE, OID_CORE_GET);
	zassert_ok(api()->stop(fx_be));
	conf->reset();
	zassert_true((n % 2U) == 1U, "%u commands", n);
	if (n > 1U) {
		const struct nfcs_nci_emul_script pass = {.gid = NFCS_NCI_EMUL_GID_CORE,
							  .oid = OID_CORE_GET,
							  .times = (uint8_t)((n - 1U) / 2U)};

		zassert_ok(nfcs_nci_emul_script(fx_nci(), &pass));
	}
	/* The batch read, the five others one by one, then LB_BIT_RATE refused. */
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &raw));
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &five));
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &raw));
	zassert_ok(api()->discovery_start(fx_be, &cfg));
	zassert_true(nfcs_nci_emul_cfg_writes(fx_nci(), LB_NFCID0) >= 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LB_BIT_RATE), 0U);
}

/* The controller's own bits of LB_FWI_ADC_FO (b3, b1) are written back as read (Table 37). */
ZTEST(nci_listen, test_nfc_b_card_controller_bits_kept)
{
	static const uint8_t own[] = {0x0FU};
	uint8_t v = 0U;
	size_t n = 0U;

	zassert_ok(nfcs_nci_emul_cfg_set(fx_nci(), LB_FWI_ADC_FO, own, 1U));
	start_profile(&listen_card_b);
	zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), LB_FWI_ADC_FO, &v, 1U, &n));
	zassert_equal(v, 0x9AU, "LB_FWI_ADC_FO 0x%02x", v);
}

/*
 * ce.h, Controller; nci_backend.h, Listen: an NFC-A card's listen start writes its historical
 * bytes (LI_A_HIST_BY) and the highest bit rate its TA(1) offers (LI_A_BIT_RATE), only where the
 * value read differs; a profile without them (a Type 4 tag) started next writes them away, to
 * the PN7160's defaults (UM11495 Table 14), also when the controller held a value longer than
 * any the host writes.
 */
ZTEST(nci_listen, test_listen_writes_the_profiles_ats)
{
	static const uint8_t rate_212 = 0x01U;
	const uint8_t rate_106 = 0x00U;
	static uint8_t long_hist[20];
	struct nfcs_nci_emul_stats st;
	uint32_t first;

	start_profile(&listen_card_ats);
	cfg_expect(LI_A_HIST_BY, hist3, sizeof(hist3));
	cfg_expect(LI_A_BIT_RATE, &rate_212, 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_HIST_BY), 1U);
	zassert_ok(api()->stop(fx_be));

	/* The same card again: read, compared, nothing written. */
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	first = st.cfg_sets;
	start_profile(&listen_card_ats);
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	zassert_equal(st.cfg_sets, first, "a second start wrote the configuration again");
	zassert_ok(api()->stop(fx_be));

	/* A Type 4 tag next: no historical bytes, 106 kbit/s. */
	listen_start();
	cfg_expect(LI_A_HIST_BY, long_hist, 0U);
	cfg_expect(LI_A_BIT_RATE, &rate_106, 1U);
	zassert_ok(api()->stop(fx_be));

	/* A value longer than the backend keeps is not taken for empty: written away. */
	memset(long_hist, 0x5A, sizeof(long_hist));
	zassert_ok(nfcs_nci_emul_cfg_set(fx_nci(), LI_A_HIST_BY, long_hist, sizeof(long_hist)));
	listen_start();
	cfg_expect(LI_A_HIST_BY, long_hist, 0U);
}

/*
 * ce.h, Controller; nci_backend.h, Listen: the TB(1) an ATS states (struct nfcs_ce_ats, tb1) goes
 * to LI_A_RATS_TB1 as given (NCI 2.0 Table 42), compared first and written where it differs; a
 * profile that states none leaves the parameter as the controller holds it (the emulated chip
 * starts at 04h, UM11495 Table 14).
 */
static const struct nfcs_ce_ats ats_tb1_81 = {.tb1 = 0x81U};
static const struct nfcs_ce_ats ats_tb1_70 = {.tb1 = 0x70U};

NFCS_CE_APDU_A_ATS_DEFINE(listen_card_tb1_81, &id, &ats_tb1_81, no_apdu, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(listen_card_tb1_70, &id, &ats_tb1_70, no_apdu, NULL);

ZTEST(nci_listen, test_listen_writes_the_callers_tb1)
{
	static const uint8_t tb1_04 = 0x04U;
	static const uint8_t tb1_81 = 0x81U;
	static const uint8_t tb1_70 = 0x70U;
	struct nfcs_nci_emul_stats st;
	uint32_t first;

	/* Not stated: not written, the chip's own kept. */
	start_profile(&listen_card_ats);
	cfg_expect(LI_A_RATS_TB1, &tb1_04, 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_RATS_TB1), 0U);
	zassert_ok(api()->stop(fx_be));

	start_profile(&listen_card_tb1_81);
	cfg_expect(LI_A_RATS_TB1, &tb1_81, 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_RATS_TB1), 1U);
	zassert_ok(api()->stop(fx_be));

	/* The same card again: read, compared, nothing written. */
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	first = st.cfg_sets;
	start_profile(&listen_card_tb1_81);
	nfcs_nci_emul_stats_get(fx_nci(), &st);
	zassert_equal(st.cfg_sets, first, "a second start wrote the configuration again");
	zassert_ok(api()->stop(fx_be));

	start_profile(&listen_card_tb1_70);
	cfg_expect(LI_A_RATS_TB1, &tb1_70, 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_RATS_TB1), 2U);
	zassert_ok(api()->stop(fx_be));

	/* A Type 4 tag next states none: the controller keeps what it holds. */
	listen_start();
	cfg_expect(LI_A_RATS_TB1, &tb1_70, 1U);
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_RATS_TB1), 2U);
}

/*
 * nci_backend.h, Listen: LI_A_HIST_BY on a controller that does not have it (STATUS_INVALID_PARAM,
 * NCI 2.0 section 4.3.2) is neither compared nor written; LI_A_BIT_RATE after it is.
 */
ZTEST(nci_listen, test_listen_hist_absent_left_out)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_card_ats};
	/* Response GID 0 OID 03h: STATUS_INVALID_PARAM, 1 parameter, LI_A_HIST_BY with Len 0. */
	static const uint8_t invalid[] = {0x40U, 0x03U, 0x04U, 0x09U, 0x01U, LI_A_HIST_BY, 0x00U};
	const struct nfcs_nci_emul_pkt pkt = {.data = invalid, .len = sizeof(invalid)};
	const struct nfcs_nci_emul_script raw = {
		.gid = NFCS_NCI_EMUL_GID_CORE,
		.oid = OID_CORE_GET,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};
	/* Four of Listen A, six of Listen B and LI_A_RATS_TC1 before it. */
	const struct nfcs_nci_emul_script eleven = {
		.gid = NFCS_NCI_EMUL_GID_CORE, .oid = OID_CORE_GET, .times = 11U};
	static const uint8_t rate_212 = 0x01U;
	uint32_t n;

	/* The chip part's own reads before the listen one, as in config_rsp_fails(). */
	start_profile(&listen_card_ats);
	n = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_CORE, OID_CORE_GET);
	zassert_ok(api()->stop(fx_be));
	conf->reset();
	zassert_true((n % 2U) == 1U, "%u commands", n);
	if (n > 1U) {
		const struct nfcs_nci_emul_script pass = {.gid = NFCS_NCI_EMUL_GID_CORE,
							  .oid = OID_CORE_GET,
							  .times = (uint8_t)((n - 1U) / 2U)};

		zassert_ok(nfcs_nci_emul_script(fx_nci(), &pass));
	}
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &raw));
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &eleven));
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &raw));
	zassert_ok(api()->discovery_start(fx_be, &cfg));
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_HIST_BY), 0U);
	cfg_expect(LI_A_BIT_RATE, &rate_212, 1U);
}

/*
 * A CORE_GET_CONFIG_RSP with STATUS_OK that leaves a parameter out (against NCI 2.0 section
 * 4.3.2): what it did not report is not taken for what the host wants, so even an empty
 * LI_A_HIST_BY of a Type 4 tag is written.
 */
ZTEST(nci_listen, test_listen_param_not_reported_is_written)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_tag};
	/* Response GID 0 OID 03h: STATUS_OK, 0 parameters. */
	static const uint8_t none[] = {0x40U, 0x03U, 0x02U, 0x00U, 0x00U};
	const struct nfcs_nci_emul_pkt pkt = {.data = none, .len = sizeof(none)};
	const struct nfcs_nci_emul_script raw = {
		.gid = NFCS_NCI_EMUL_GID_CORE,
		.oid = OID_CORE_GET,
		.mode = NFCS_NCI_EMUL_RAW,
		.raw = &pkt,
		.raw_count = 1U,
	};
	uint32_t n;

	/* The chip part's own reads before the listen one, as in config_rsp_fails(). */
	listen_start();
	n = nfcs_nci_emul_cmd_count_of(fx_nci(), NFCS_NCI_EMUL_GID_CORE, OID_CORE_GET);
	zassert_ok(api()->stop(fx_be));
	conf->reset();
	zassert_true((n % 2U) == 1U, "%u commands", n);
	if (n > 1U) {
		const struct nfcs_nci_emul_script pass = {.gid = NFCS_NCI_EMUL_GID_CORE,
							  .oid = OID_CORE_GET,
							  .times = (uint8_t)((n - 1U) / 2U)};

		zassert_ok(nfcs_nci_emul_script(fx_nci(), &pass));
	}
	zassert_ok(nfcs_nci_emul_script(fx_nci(), &raw));
	zassert_ok(api()->discovery_start(fx_be, &cfg));
	zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), LI_A_HIST_BY), 1U);
}

/*
 * nci_backend.h, Listen: the longest CORE_SET_CONFIG_CMD of a listen start (NCI 2.0 Table 11), an
 * NFC-A card with a 10-byte NFCID1, an ATS with TB(1) and 15 historical bytes (Digital 2.3 section
 * 14.6.2), against a controller whose every listen parameter differs: all fourteen written in one
 * command, 43 value octets.
 */
static const uint8_t hist15[NFCS_CE_HIST_MAX] = {0x80U, 0x01U, 0x02U, 0x03U, 0x04U,
						 0x05U, 0x06U, 0x07U, 0x08U, 0x09U,
						 0x0AU, 0x0BU, 0x0CU, 0x0DU, 0x0EU};
static const struct nfcs_ce_ats ats_longest = {
	.ta1 = 0x91U, .tb1 = 0x81U, .hist = hist15, .hist_len = sizeof(hist15)};

NFCS_CE_APDU_A_ATS_DEFINE(listen_card_longest, &id_triple, &ats_longest, no_apdu, NULL);

ZTEST(nci_listen, test_listen_longest_config_written)
{
	static const uint8_t tags[] = {
		LA_BIT_FRAME_SDD, LA_PLATFORM_CONFIG, LA_SEL_INFO,  LA_NFCID1,     LB_SENSB_INFO,
		LB_NFCID0,        LB_APP_DATA,        LB_SFGI,      LB_FWI_ADC_FO, LB_BIT_RATE,
		LI_A_RATS_TC1,    LI_A_RATS_TB1,      LI_A_HIST_BY, LI_A_BIT_RATE};
	const struct nfcs_discovery_cfg cfg = {.listen = &listen_card_longest};
	const uint8_t tc1_no_did = 0x00U;

	/* Every value the controller holds turned into another one of the same length. */
	ARRAY_FOR_EACH(tags, i) {
		uint8_t v[NFCS_NCI_EMUL_CFG_VAL_MAX];
		size_t n = 0U;

		zassert_ok(nfcs_nci_emul_cfg_get(fx_nci(), tags[i], v, sizeof(v), &n));
		for (size_t k = 0U; k < n; k++) {
			v[k] = (uint8_t)~v[k];
		}
		zassert_ok(nfcs_nci_emul_cfg_set(fx_nci(), tags[i], v, (uint8_t)n));
	}
	/* The host's bit of LI_A_RATS_TC1, b1 (DID), clear: the complement may have set it. */
	zassert_ok(nfcs_nci_emul_cfg_set(fx_nci(), LI_A_RATS_TC1, &tc1_no_did, 1U));
	zassert_ok(api()->discovery_start(fx_be, &cfg));
	ARRAY_FOR_EACH(tags, i) {
		zassert_equal(nfcs_nci_emul_cfg_writes(fx_nci(), tags[i]), 1U,
			      "parameter 0x%02x not written", tags[i]);
	}
	cfg_expect(LA_NFCID1, id_triple.nfcid1, id_triple.nfcid1_len);
	cfg_expect(LI_A_HIST_BY, hist15, sizeof(hist15));
}

static void before(void *f)
{
	ARG_UNUSED(f);
	conf->reset();
	msg_len = 0U;
}

ZTEST_SUITE(nci_listen, NULL, NULL, before, conf_after, NULL);
