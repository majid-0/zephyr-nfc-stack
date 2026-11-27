/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.9 (Req 6.8.2.3, Table
 *          20, SLP_REQ Table 21), 14.6 (RATS, Tables 54 to 56), 16.1 and 16.2 (I-blocks, Tables 74
 *          to 76); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ); NFC Forum
 *          Type 4 Tag Operation 2.0 sections 5.4 (SELECT, READ BINARY), 6.4 (NDEF Tag Application
 *          name), 5.1 (CC file E103h); Digital 2.3 section 14.6.2 (historical bytes of the ATS)
 *          and sections 8.6.1 and 8.6.2 (SENSF_REQ, SENSF_RES)
 */

/*
 * Card emulation on the ST25R3916B through the public API: one stack defined
 * on the chip's node (with the digital backend off, the node has its radio
 * only) emulates a Type 2 tag, then a Type 4 tag, and the emulator's reader
 * model reads each as a reader on air would. An ISO-DEP card whose APDUs go
 * to a handler of the test is read the same way, an NFC-F frame profile
 * answers the reader where CONFIG_NFC_STACK_ST25R3916_LISTEN_F is set, and
 * the kinds the chip cannot listen for are refused.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/stack.h>

#include "st25r3916_emul_listen.h"

NFCS_STACK_DT_DEFINE(card, DT_NODELABEL(nfc));

static const struct emul *const emul = EMUL_DT_GET(DT_NODELABEL(nfc));

/* SENS_RES 44h 00h: double-size NFCID1; SEL_RES 00h: Type 2 tag. Digital 2.3 Req 6.8.2.3. */
static const struct nfcs_listen_a id_t2t = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
};

/* SENS_RES 04h 00h: single size; SEL_RES 20h: Type 4A tag (Digital 2.3 Table 20). */
static const struct nfcs_listen_a id_t4t = {
	.sens_res = {0x04, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 4U,
	.nfcid1 = {0x08, 0x9A, 0xBC, 0xDE},
};

static uint8_t t2t_mem[64];
NFCS_CE_T2T_DEFINE(t2t, &id_t2t, t2t_mem, sizeof(t2t_mem), true);
static uint8_t t2t_rw_mem[64];
NFCS_CE_T2T_DEFINE(t2t_rw, &id_t2t, t2t_rw_mem, sizeof(t2t_rw_mem), false);

/* One Text record "en", "st": a short NDEF record (NDEF 1.0). */
static uint8_t t4t_msg[32] = {0xD1, 0x01, 0x05, 0x54, 0x02, 'e', 'n', 's', 't'};
static size_t t4t_len = 9U;
NFCS_CE_T4T_DEFINE(t4t, &id_t4t, t4t_msg, sizeof(t4t_msg), &t4t_len, true);

static const struct nfcs_discovery_cfg listen_t2t = {.listen = &t2t};
static const struct nfcs_discovery_cfg listen_t2t_rw = {.listen = &t2t_rw};
static const struct nfcs_discovery_cfg listen_t4t = {.listen = &t4t};

/* READ. T2TOP section 5.1, Table 6. */
#define T2T_READ 0x30U
/* RATS: E0h, PARAM FSDI 8h (FSD 256), DID 0. Digital 2.3 Tables 54 to 56. */
static const uint8_t rats[2] = {0xE0, 0x80};
/* I-block PCB with block number 0. Digital 2.3 Table 75. */
#define PCB_I 0x02U
/* SLP_REQ. Digital 2.3 Table 21. */
static const uint8_t slp_req[2] = {0x50, 0x00};

/* Events the stack reported while the reader waited. */
static unsigned int events[8];

static void pump_once(void)
{
	struct nfcs_event evt = {0};
	int ret = nfcs_process(&card, &evt, K_MSEC(10));

	zassert_true((ret == 0) || (ret == -EAGAIN), "nfcs_process: %d", ret);
	if ((ret == 0) && ((unsigned int)evt.type < ARRAY_SIZE(events))) {
		events[evt.type]++;
	}
}

/* Field on and collision resolution; the stack reports the field and the activation. */
static void reader_activates(const struct nfcs_listen_a *id, bool wake)
{
	uint8_t sel_res = 0xFF;
	uint8_t nfcid1[10];
	uint8_t len = 0U;
	unsigned int before = events[NFCS_EVT_CE_ACTIVATED];

	zassert_ok(st25r3916_emul_reader_activate(emul, wake, &sel_res, nfcid1, &len));
	zassert_equal(sel_res, id->sel_res, "SEL_RES %02x", sel_res);
	zassert_equal(len, id->nfcid1_len);
	zassert_mem_equal(nfcid1, id->nfcid1, len);
	for (int i = 0; (i < 20) && (events[NFCS_EVT_CE_ACTIVATED] == before); i++) {
		pump_once();
	}
	zassert_equal(events[NFCS_EVT_CE_ACTIVATED], before + 1U, "no activation");
}

/* One frame with CRC_A to the card and its answer, the pump running meanwhile. */
static void exchange(const uint8_t *cmd, size_t len, struct st25r3916_emul_reader_frame *out)
{
	uint32_t n = st25r3916_emul_reader_frame_count(emul);
	int ret = -EBUSY;

	for (int i = 0; (i < 20) && !st25r3916_emul_reader_rx_ready(emul); i++) {
		pump_once();
	}
	ret = st25r3916_emul_reader_send(emul, cmd, 8U * len, ST25R3916_EMUL_READER_CRC, NULL, 0U,
					 NULL);
	zassert_ok(ret, "reader send: %d", ret);
	for (int i = 0; (i < 20) && (st25r3916_emul_reader_frame_count(emul) == n); i++) {
		pump_once();
	}
	zassert_equal(st25r3916_emul_reader_frame_count(emul), n + 1U, "no answer");
	zassert_ok(st25r3916_emul_reader_frame_get(emul, n, out));
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfcs_stop(&card);
	st25r3916_emul_reader_field(emul, false);
	memset(events, 0, sizeof(events));
}

ZTEST(st25r_ce, test_the_node_has_a_radio_and_no_backend)
{
	zassert_is_null(card.backend);
	zassert_not_null(card.rf);
}

ZTEST(st25r_ce, test_type_2_tag_read_by_a_reader)
{
	static const uint8_t read_0[2] = {T2T_READ, 0x00};
	static const uint8_t read_4[2] = {T2T_READ, 0x04};
	struct st25r3916_emul_reader_frame f;

	for (size_t i = 0; i < sizeof(t2t_mem); i++) {
		t2t_mem[i] = (uint8_t)(0xA0U + i);
	}
	zassert_ok(nfcs_start(&card, &listen_t2t));
	st25r3916_emul_reader_field(emul, true);
	pump_once();
	zassert_equal(events[NFCS_EVT_FIELD], 1U);
	reader_activates(&id_t2t, false);

	exchange(read_0, sizeof(read_0), &f);
	zassert_true(f.crc);
	zassert_equal(f.bits, 16U * 8U, "%zu bits", f.bits);
	zassert_mem_equal(f.data, t2t_mem, 16U);
	exchange(read_4, sizeof(read_4), &f);
	zassert_mem_equal(f.data, &t2t_mem[16], 16U);

	/* SLP_REQ: the card sleeps; ALL_REQ wakes it and it reads again. */
	zassert_ok(st25r3916_emul_reader_send(emul, slp_req, 16U, ST25R3916_EMUL_READER_CRC, NULL,
					      0U, NULL));
	for (int i = 0; (i < 20) && (st25r3916_emul_pta_state(emul) != ST25R3916_EMUL_PTA_HALT);
	     i++) {
		pump_once();
	}
	zassert_equal(st25r3916_emul_pta_state(emul), ST25R3916_EMUL_PTA_HALT);
	reader_activates(&id_t2t, true);
	exchange(read_0, sizeof(read_0), &f);
	zassert_mem_equal(f.data, t2t_mem, 16U);

	zassert_ok(nfcs_stop(&card));
	zassert_equal(st25r3916_emul_violations(emul), 0U, "%s",
		      st25r3916_emul_violation_reason(emul));
}

/*
 * T-42: the ST25R3916 sends no 4-bit frame in passive target mode (DS13541
 * Table 71, Table 28 note 1), so a WRITE gets no ACK: nothing goes out, the
 * block stays as it was, and the card answers the next READ.
 */
ZTEST(st25r_ce, test_type_2_write_gets_no_answer_and_does_not_land)
{
	static const uint8_t write_5[6] = {0xA2, 0x05, 0x11, 0x22, 0x33, 0x44};
	static const uint8_t read_4[2] = {T2T_READ, 0x04};
	struct st25r3916_emul_reader_frame f;
	uint8_t img[sizeof(t2t_rw_mem)];
	uint32_t n;

	for (size_t i = 0; i < sizeof(t2t_rw_mem); i++) {
		t2t_rw_mem[i] = (uint8_t)(0xB0U + i);
	}
	t2t_rw_mem[10] = 0U;
	t2t_rw_mem[11] = 0U;
	memcpy(img, t2t_rw_mem, sizeof(img));
	zassert_ok(nfcs_start(&card, &listen_t2t_rw));
	st25r3916_emul_reader_field(emul, true);
	pump_once();
	reader_activates(&id_t2t, false);

	n = st25r3916_emul_reader_frame_count(emul);
	zassert_ok(st25r3916_emul_reader_send(emul, write_5, 8U * sizeof(write_5),
					      ST25R3916_EMUL_READER_CRC, NULL, 0U, NULL));
	for (int i = 0; i < 20; i++) {
		pump_once();
	}
	zassert_equal(st25r3916_emul_reader_frame_count(emul), n, "the WRITE got an answer");
	zassert_mem_equal(t2t_rw_mem, img, sizeof(img), "the WRITE landed without its ACK");

	exchange(read_4, sizeof(read_4), &f);
	zassert_true(f.crc);
	zassert_mem_equal(f.data, &img[16], 16U);

	zassert_ok(nfcs_stop(&card));
	zassert_equal(st25r3916_emul_violations(emul), 0U, "%s",
		      st25r3916_emul_violation_reason(emul));
}

/* An I-block of @p apdu, block number @p bn, and its answer's INF, which ends in SW 9000h. */
static size_t apdu(uint8_t bn, const uint8_t *cmd, size_t len, uint8_t *rsp)
{
	struct st25r3916_emul_reader_frame f;
	uint8_t block[32];

	block[0] = PCB_I | bn;
	memcpy(&block[1], cmd, len);
	exchange(block, len + 1U, &f);
	zassert_true(f.crc);
	zassert_true(f.bits >= 24U, "%zu bits", f.bits);
	zassert_equal(f.data[0], PCB_I | bn, "PCB %02x", f.data[0]);
	len = f.bits / 8U - 1U;
	zassert_equal(f.data[len - 1U], 0x90);
	zassert_equal(f.data[len], 0x00);
	memcpy(rsp, &f.data[1], len - 2U);
	return len - 2U;
}

/* Commands of the NDEF Tag Application, CLA 00h. T4TOP section 5.4. */
#define INS_SELECT      0xA4U
#define INS_READ_BINARY 0xB0U
/* SELECT by name (P1 04h) and by file identifier (P1 00h, P2 0Ch: no FCI). */
#define SELECT_BY_NAME  0x04U
#define SELECT_BY_ID    0x00U
#define SELECT_NO_FCI   0x0CU
/* The CC file and the NDEF file. T4TOP sections 5.1 and 5.2. */
#define FILE_CC         0xE103U
#define FILE_NDEF       0xE104U

/* The NDEF Tag Application name, D2760000850101h. T4TOP section 6.4. */
static const uint8_t ndef_app[7] = {0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01};

static uint8_t c_apdu[24];

/* SELECT with @p lc bytes of @p data; Le 00h only by name. */
static size_t select_cmd(uint8_t p1, const uint8_t *data, uint8_t lc)
{
	size_t n = 0U;

	c_apdu[n++] = 0x00U;
	c_apdu[n++] = INS_SELECT;
	c_apdu[n++] = p1;
	c_apdu[n++] = (p1 == SELECT_BY_NAME) ? 0x00U : SELECT_NO_FCI;
	c_apdu[n++] = lc;
	memcpy(&c_apdu[n], data, lc);
	n += lc;
	if (p1 == SELECT_BY_NAME) {
		c_apdu[n++] = 0x00U;
	}
	return n;
}

static size_t select_file(uint16_t fid)
{
	uint8_t id[2];

	sys_put_be16(fid, id);
	return select_cmd(SELECT_BY_ID, id, sizeof(id));
}

/* READ BINARY of @p le bytes from offset @p off. */
static size_t read_binary(uint16_t off, uint8_t le)
{
	c_apdu[0] = 0x00U;
	c_apdu[1] = INS_READ_BINARY;
	sys_put_be16(off, &c_apdu[2]);
	c_apdu[4] = le;
	return 5U;
}

ZTEST(st25r_ce, test_type_4_tag_read_by_a_reader)
{
	struct st25r3916_emul_reader_frame f;
	uint8_t rsp[32];
	size_t n;

	zassert_ok(nfcs_start(&card, &listen_t4t));
	st25r3916_emul_reader_field(emul, true);
	reader_activates(&id_t4t, false);

	/* RATS: the ATS, its length byte first (Digital 2.3 section 14.6.2). */
	exchange(rats, sizeof(rats), &f);
	zassert_true(f.crc);
	zassert_true(f.bits >= 8U);
	zassert_equal(f.data[0], f.bits / 8U, "TL %u", f.data[0]);

	n = select_cmd(SELECT_BY_NAME, ndef_app, sizeof(ndef_app));
	zassert_equal(apdu(0U, c_apdu, n, rsp), 0U);
	n = select_file(FILE_CC);
	zassert_equal(apdu(1U, c_apdu, n, rsp), 0U);
	n = read_binary(0U, 15U);
	zassert_equal(apdu(0U, c_apdu, n, rsp), 15U);
	/* CCLEN 000Fh, mapping version 2.0 (T4TOP section 5.1). */
	zassert_equal(sys_get_be16(rsp), 15U);
	zassert_equal(rsp[2], 0x20);
	n = select_file(FILE_NDEF);
	zassert_equal(apdu(1U, c_apdu, n, rsp), 0U);
	n = read_binary(0U, 2U);
	zassert_equal(apdu(0U, c_apdu, n, rsp), 2U);
	zassert_equal(sys_get_be16(rsp), t4t_len);
	n = read_binary(2U, (uint8_t)t4t_len);
	zassert_equal(apdu(1U, c_apdu, n, rsp), t4t_len);
	zassert_mem_equal(rsp, t4t_msg, t4t_len);

	/* The reader goes away: deactivation, the field event. */
	st25r3916_emul_reader_field(emul, false);
	for (int i = 0; (i < 20) && (events[NFCS_EVT_CE_DEACTIVATED] == 0U); i++) {
		pump_once();
	}
	zassert_equal(events[NFCS_EVT_CE_DEACTIVATED], 1U);
	zassert_ok(nfcs_stop(&card));
	zassert_equal(st25r3916_emul_violations(emul), 0U, "%s",
		      st25r3916_emul_violation_reason(emul));
}

/* The APDU handler: echoes the command's INS byte, then 9000h; counts calls. */
static unsigned int apdu_calls;

static enum nfcs_ce_action echo_ins(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				    size_t rsp_cap, size_t *rsp_len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(rsp_cap);
	apdu_calls++;
	rsp[0] = (cmd_len >= 2U) ? cmd[1] : 0x00U;
	rsp[1] = 0x90;
	rsp[2] = 0x00;
	*rsp_len = 3U;
	return NFCS_CE_SEND;
}

/* Historical bytes: any values do (the test's own choice). */
static const uint8_t hist[3] = {0x80, 0x73, 0x00};
NFCS_CE_APDU_A_DEFINE(apdu_card, &id_t4t, hist, sizeof(hist), echo_ins, NULL);

ZTEST(st25r_ce, test_apdu_card_read_by_a_reader)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &apdu_card};
	struct st25r3916_emul_reader_frame f;
	struct nfcs_ce_latency lat = {0};
	uint8_t rsp[32];
	size_t n;

	zassert_ok(nfcs_ce_latency_attach(&card, &lat));
	zassert_ok(nfcs_start(&card, &cfg));
	st25r3916_emul_reader_field(emul, true);
	reader_activates(&id_t4t, false);

	exchange(rats, sizeof(rats), &f);
	zassert_true(f.crc);
	zassert_equal(f.data[0], 5U + sizeof(hist), "TL %u", f.data[0]);
	zassert_mem_equal(&f.data[5], hist, sizeof(hist));

	n = select_cmd(SELECT_BY_NAME, ndef_app, sizeof(ndef_app));
	zassert_equal(apdu(0U, c_apdu, n, rsp), 1U);
	zassert_equal(rsp[0], INS_SELECT);
	n = read_binary(0U, 2U);
	zassert_equal(apdu(1U, c_apdu, n, rsp), 1U);
	zassert_equal(rsp[0], INS_READ_BINARY);
	zassert_equal(apdu_calls, 2U);
	/* ATS and two responses, each answered: one sample per answer. */
	zassert_equal(lat.count, 3U, "%u answers recorded", lat.count);
	zassert_equal(lat.missed, 0U);

	zassert_ok(nfcs_stop(&card));
	zassert_ok(nfcs_ce_latency_attach(&card, NULL));
	zassert_equal(st25r3916_emul_violations(emul), 0U, "%s",
		      st25r3916_emul_violation_reason(emul));
}

/*
 * ce.h, NFCS_CE_APDU_A_ATS_DEFINE(): the reader gets the caller's TA(1), 80h (106 kbit/s only,
 * Digital 2.3 Table 61), and historical bytes in the ATS, and the card exchanges.
 */
static const struct nfcs_ce_ats ats_80 = {.ta1 = 0x80, .hist = hist, .hist_len = sizeof(hist)};
NFCS_CE_APDU_A_ATS_DEFINE(apdu_card_ats, &id_t4t, &ats_80, echo_ins, NULL);

ZTEST(st25r_ce, test_apdu_card_with_its_ats_read_by_a_reader)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &apdu_card_ats};
	struct st25r3916_emul_reader_frame f;
	uint8_t rsp[32];
	size_t n;

	apdu_calls = 0U;
	zassert_ok(nfcs_start(&card, &cfg));
	st25r3916_emul_reader_field(emul, true);
	reader_activates(&id_t4t, false);

	exchange(rats, sizeof(rats), &f);
	zassert_true(f.crc);
	zassert_equal(f.data[0], 5U + sizeof(hist), "TL %u", f.data[0]);
	zassert_equal(f.data[2], 0x80U, "TA(1) %02x", f.data[2]);
	zassert_mem_equal(&f.data[5], hist, sizeof(hist));

	n = select_cmd(SELECT_BY_NAME, ndef_app, sizeof(ndef_app));
	zassert_equal(apdu(0U, c_apdu, n, rsp), 1U);
	zassert_equal(rsp[0], INS_SELECT);
	zassert_equal(apdu_calls, 1U);

	zassert_ok(nfcs_stop(&card));
	zassert_equal(st25r3916_emul_violations(emul), 0U, "%s",
		      st25r3916_emul_violation_reason(emul));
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

static const struct nfcs_listen_b id_b = {.nfcid0 = {0x01, 0x02, 0x03, 0x04}};
static const struct nfcs_listen_f id_f = {.system_code = {0x12, 0xFC}, .nfcid2 = {0x02, 0xFE}};
static const struct nfcs_listen_v id_v = {.uid = {1, 2, 3, 4, 5, 6, 7, 0xE0}};
NFCS_CE_FRAME_B_DEFINE(frame_b, &id_b, frame_fn, NULL);
NFCS_CE_FRAME_F_DEFINE(frame_f, &id_f, frame_fn, NULL);
NFCS_CE_FRAME_V_DEFINE(frame_v, &id_v, frame_fn, NULL);
NFCS_CE_APDU_B_DEFINE(apdu_b, &id_b, echo_ins, NULL);

/*
 * The chip listens on NFC-A, and on NFC-F with CONFIG_NFC_STACK_ST25R3916_LISTEN_F (its
 * capability table): the other technologies are refused, NFC-F without the option.
 */
ZTEST(st25r_ce, test_kinds_on_other_technologies_are_refused)
{
	const struct nfcs_ce_profile *const refused[] = {&frame_b, &frame_v, &apdu_b};
	const struct nfcs_discovery_cfg cfg_f = {.listen = &frame_f};

	for (size_t i = 0; i < ARRAY_SIZE(refused); i++) {
		const struct nfcs_discovery_cfg cfg = {.listen = refused[i]};

		zassert_equal(nfcs_start(&card, &cfg), -ENOTSUP, "profile %zu", i);
	}
	if (IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LISTEN_F)) {
		zassert_ok(nfcs_start(&card, &cfg_f));
		zassert_ok(nfcs_stop(&card));
	} else {
		zassert_equal(nfcs_start(&card, &cfg_f), -ENOTSUP);
	}
}

/* NFC-F identity: System Code 12FCh, NFCID2 and PAD the test's own (rf.h struct nfcs_listen_f). */
static const struct nfcs_listen_f id_f_card = {
	.system_code = {0x12, 0xFC},
	.nfcid2 = {0x02, 0xFE, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
	.pad = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
};

static unsigned int f_calls;

/* The NFC-F handler: the frame back, LEN first, with its command code plus one. */
static enum nfcs_ce_action f_echo(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				  size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	f_calls++;
	if ((cmd_len < 2U) || (cmd_len > rsp_cap)) {
		*rsp_bits = 0U;
		return NFCS_CE_SILENT;
	}
	memcpy(rsp, cmd, cmd_len);
	rsp[1] = cmd[1] + 1U;
	*rsp_bits = 8U * cmd_len;
	return NFCS_CE_SEND;
}

NFCS_CE_FRAME_F_DEFINE(frame_f_card, &id_f_card, f_echo, NULL);

/*
 * ce.h NFCS_CE_FRAME_F_DEFINE(): the chip answers SENSF_REQ with the profile's identity, a frame
 * then reaches the handler, LEN first, and its answer goes back to the reader. SENSF_REQ: LEN 06h,
 * 00h, System Code FFFFh, RC 00h, TSN 00h; SENSF_RES: LEN 12h, 01h, NFCID2, PAD (Digital 2.3
 * sections 8.6.1 and 8.6.2).
 */
ZTEST(st25r_ce, test_nfcf_card_answers_a_reader)
{
	static const uint8_t sensf_req[6] = {0x06, 0x00, 0xFF, 0xFF, 0x00, 0x00};
	static const uint8_t cmd[4] = {0x04, 0x06, 0xAA, 0xBB};
	const struct nfcs_discovery_cfg cfg = {.listen = &frame_f_card};
	struct st25r3916_emul_reader_frame f;
	uint8_t res[24];
	size_t res_len = 0U;
	uint32_t n;

	if (!IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LISTEN_F)) {
		ztest_test_skip();
	}
	f_calls = 0U;
	zassert_ok(nfcs_start(&card, &cfg));
	st25r3916_emul_reader_field(emul, true);
	pump_once();
	zassert_equal(events[NFCS_EVT_FIELD], 1U);

	zassert_ok(st25r3916_emul_reader_send_f(emul, sensf_req, sizeof(sensf_req),
						ST25R3916_EMUL_READER_CRC, res, sizeof(res),
						&res_len));
	zassert_equal(res_len, 18U, "SENSF_RES of %zu bytes", res_len);
	zassert_equal(res[0], 18U, "LEN %u", res[0]);
	zassert_equal(res[1], 0x01U, "response code %02x", res[1]);
	zassert_mem_equal(&res[2], id_f_card.nfcid2, sizeof(id_f_card.nfcid2));
	zassert_mem_equal(&res[10], id_f_card.pad, sizeof(id_f_card.pad));
	for (int i = 0; (i < 20) && (events[NFCS_EVT_CE_ACTIVATED] == 0U); i++) {
		pump_once();
	}
	zassert_equal(events[NFCS_EVT_CE_ACTIVATED], 1U, "no activation");

	n = st25r3916_emul_reader_frame_count(emul);
	for (int i = 0; (i < 20) && !st25r3916_emul_reader_rx_ready(emul); i++) {
		pump_once();
	}
	zassert_ok(st25r3916_emul_reader_send_f(emul, cmd, sizeof(cmd), ST25R3916_EMUL_READER_CRC,
						NULL, 0U, NULL));
	for (int i = 0; (i < 20) && (st25r3916_emul_reader_frame_count(emul) == n); i++) {
		pump_once();
	}
	zassert_equal(f_calls, 1U, "the handler ran %u times", f_calls);
	zassert_equal(st25r3916_emul_reader_frame_count(emul), n + 1U, "no answer");
	zassert_ok(st25r3916_emul_reader_frame_get(emul, n, &f));
	/* CRC_F is added by the host, not the chip (st25r3916_listen.c): the frame ends with it. */
	zassert_equal(f.bits, 8U * (sizeof(cmd) + 2U), "%zu bits", f.bits);
	zassert_equal(f.data[0], sizeof(cmd));
	zassert_equal(f.data[1], 0x07U, "code %02x", f.data[1]);
	zassert_mem_equal(&f.data[2], &cmd[2], 2U);

	zassert_ok(nfcs_stop(&card));
	zassert_equal(st25r3916_emul_violations(emul), 0U, "%s",
		      st25r3916_emul_violation_reason(emul));
}

ZTEST_SUITE(st25r_ce, NULL, NULL, before, NULL, NULL);
