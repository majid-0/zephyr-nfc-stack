/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 6.6.1 (Req 6.6.1.5, OTHER), 9.4
 *          (Device Activation) and 7.1
 *          (Req 7.1.1.1, tFIELD_OFF), Appendix C Table 26; NFC Forum Digital Protocol 2.3
 *          (2021-08-03) sections 6.6.1, 6.6.2 (SENS_REQ, ALL_REQ), 14.6 (RATS) and 16.2.7
 *          (S(DESELECT)); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5
 */

/*
 * nfcs_rw_reactivate() and NFCS_RELEASE_FIELD_RESET on the digital backend:
 * a card that went silent is woken in place, with no field cycle and no new
 * discovery; a field reset keeps the field off for tFIELD_OFF and no more
 * than it needs before the next poll.
 */

#include <errno.h>
#include <string.h>

#include "fixture.h"
#include "isodep_card_emul.h"
#include "st25r3916_reg.h"

ZTEST_SUITE(direct_reactivate, NULL, NULL, dd_before, dd_after, NULL);

/* tFIELD_OFF, Poll Mode, 5.1 ms. Activity 2.3 Appendix C, Table 26. */
#define DOC_FIELD_OFF_US 5100
/* A command no Type 2 tag knows (T2TOP 1.1 section 5 lists 30h, A2h, C2h): the card falls to IDLE.
 */
#define NOT_T2T_CMD      0x60U
/* SEL_RES of a Type 4A card: b6 set. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T4A  0x20U
/* RATS, E0h. Digital 2.3 Table 54. */
#define DOC_RATS         0xE0U
/* S(DESELECT) PCB, C2h. Digital 2.3 section 16.2.7, Table 77. */
#define DOC_DESELECT     0xC2U

/* An exchange of one byte the card does not know; it does not answer. */
static int unknown_command(void)
{
	const uint8_t cmd[] = {NOT_T2T_CMD};
	uint8_t rx[16];
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(20),
	};

	return nfcs_rw_exchange(&dd_stack, &xfer);
}

static uint32_t air_events(uint32_t from, uint8_t kind)
{
	uint32_t n = 0U;

	for (uint32_t i = from; i < dd_air_count(); i++) {
		n += (dd_air(i).kind == kind) ? 1U : 0U;
	}
	return n;
}

static uint32_t air_cmds(uint32_t from, uint8_t cmd)
{
	uint32_t n = 0U;

	for (uint32_t i = from; i < dd_air_count(); i++) {
		struct st25r3916_emul_air_event ev = dd_air(i);

		n += ((ev.kind == ST25R3916_EMUL_AIR_FRAME) && (ev.cmd == cmd)) ? 1U : 0U;
	}
	return n;
}

/* The first FIFO frame from @p from on whose first byte is @p b; UINT32_MAX for none. */
static uint32_t air_first_byte(uint32_t from, uint8_t b)
{
	for (uint32_t i = from; i < dd_air_count(); i++) {
		struct st25r3916_emul_air_event ev = dd_air(i);

		if ((ev.kind == ST25R3916_EMUL_AIR_FRAME) && (ev.len > 0U) && (ev.bytes[0] == b) &&
		    (ev.cmd != ST25R3916_CMD_TRANSMIT_REQA) &&
		    (ev.cmd != ST25R3916_CMD_TRANSMIT_WUPA)) {
			return i;
		}
	}
	return UINT32_MAX;
}

/* A Type 2 card that fell silent comes back with ALL_REQ, in the same field. */
ZTEST(direct_reactivate, test_silent_card_woken_in_place)
{
	const struct nfcs_target *t;
	uint8_t rx[16];
	uint32_t from;

	dd_card_add(0, 0x71, NFCA_CARD_SEL_RES_T2T);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	t = dd_find();
	zassert_ok(dd_read(4, rx));
	zassert_equal(unknown_command(), -ETIMEDOUT);
	/* Activated from SLEEP_A by the poll, it was in ACTIVE_A*: OTHER sends it back to SLEEP_A.
	 */
	zassert_true((dd_cards[0].state == NFCA_CARD_IDLE) ||
			     (dd_cards[0].state == NFCA_CARD_SLEEP),
		     "the card is in state %d", dd_cards[0].state);

	from = dd_air_count();
	zassert_ok(nfcs_rw_reactivate(&dd_stack));
	zassert_equal(dd_cards[0].state, NFCA_CARD_ACTIVE);
	zassert_equal(air_events(from, ST25R3916_EMUL_AIR_FIELD_OFF), 0U, "the field went off");
	zassert_equal(air_cmds(from, ST25R3916_CMD_TRANSMIT_REQA), 0U,
		      "a SENS_REQ: a new discovery");
	zassert_true(air_cmds(from, ST25R3916_CMD_TRANSMIT_WUPA) >= 1U, "no ALL_REQ");

	/* The same target, the same identifier; the next READ goes straight through. */
	zassert_equal(t->id_len, 7U);
	zassert_equal(t->id[6], 0x71U);
	zassert_not_null(nfcs_target_nfca(t));
	from = dd_air_count();
	zassert_ok(dd_read(4, rx));
	zassert_mem_equal(rx, &dd_memory[0][16], 16);
	zassert_equal(air_cmds(from, ST25R3916_CMD_TRANSMIT_WUPA), 0U,
		      "the READ needed a recovery");
}

/* A card still active (no error before): the first ALL_REQ sends it to IDLE, the next wakes it. */
ZTEST(direct_reactivate, test_active_card_reactivated)
{
	uint8_t rx[16];

	dd_card_add(0, 0x70, NFCA_CARD_SEL_RES_T2T);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dd_find();
	zassert_equal(dd_cards[0].state, NFCA_CARD_ACTIVE);
	zassert_ok(nfcs_rw_reactivate(&dd_stack));
	zassert_equal(dd_cards[0].state, NFCA_CARD_ACTIVE);
	zassert_ok(dd_read(4, rx));
	zassert_mem_equal(rx, &dd_memory[0][16], 16);
}

/* Two cards: the one that is woken is the active one, by its NFCID1, not the other. */
ZTEST(direct_reactivate, test_reactivate_selects_the_same_card)
{
	const struct nfcs_target *t;
	uint8_t rx[16];
	size_t mine;

	dd_card_add(0, 0x72, NFCA_CARD_SEL_RES_T2T);
	dd_card_add(1, 0x73, NFCA_CARD_SEL_RES_T2T);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	t = dd_find();
	mine = (t->id[6] == 0x72U) ? 0U : 1U;
	zassert_equal(unknown_command(), -ETIMEDOUT);
	zassert_ok(nfcs_rw_reactivate(&dd_stack));
	zassert_equal(dd_cards[mine].state, NFCA_CARD_ACTIVE);
	zassert_not_equal(dd_cards[1U - mine].state, NFCA_CARD_ACTIVE);
	zassert_ok(dd_read(4, rx));
	zassert_mem_equal(rx, &dd_memory[mine][16], 16);
}

/* A card that left: -ENOTCONN, released; discovery goes on and finds it once it is back. */
ZTEST(direct_reactivate, test_gone_card_released)
{
	uint8_t rx[16];
	struct nfcs_event evt;

	dd_card_add(0, 0x74, NFCA_CARD_SEL_RES_T2T);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dd_find();
	nfca_card_emul_set_present(dd_emul, &dd_cards[0], false);
	zassert_equal(nfcs_rw_reactivate(&dd_stack), -ENOTCONN);
	zassert_equal(dd_read(4, rx), -ENOTCONN, "the target is still active");
	zassert_equal(nfcs_rw_reactivate(&dd_stack), -ENOTCONN);
	zassert_equal(nfcs_process(&dd_stack, &evt, K_MSEC(50)), -EAGAIN);
	nfca_card_emul_set_present(dd_emul, &dd_cards[0], true);
	(void)dd_find();
	zassert_ok(dd_read(4, rx));
}

ZTEST(direct_reactivate, test_reactivate_arguments)
{
	zassert_equal(nfcs_rw_reactivate(NULL), -EINVAL);
	zassert_equal(nfcs_rw_reactivate(&dd_stack), -ENOTCONN);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	zassert_equal(nfcs_rw_reactivate(&dd_stack), -ENOTCONN);
}

static struct isodep_emul_card iso;
static struct nfca_card_config iso_ncfg;
static struct isodep_card_config iso_cfg;

static size_t echo(void *ctx, const uint8_t *cmd, size_t len, uint8_t *ans, size_t cap)
{
	ARG_UNUSED(ctx);
	memcpy(ans, cmd, MIN(len, cap));
	return MIN(len, cap);
}

static int apdu(uint8_t *rx, size_t *rx_len)
{
	static const uint8_t cmd[] = {0x00, 0xB0, 0x00, 0x00, 0x04};
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = 16U,
		.timeout = K_MSEC(200),
	};
	int ret = nfcs_rw_exchange(&dd_stack, &xfer);

	*rx_len = xfer.rx_len;
	return ret;
}

/* An ISO-DEP session that failed: S(DESELECT), ALL_REQ, selection and RATS; exchanges work again.
 */
ZTEST(direct_reactivate, test_isodep_session_restarted)
{
	const struct isodep_card_fault silent = {
		.flags = ISODEP_CARD_F_SILENT,
		.on = ISODEP_CARD_ON_BLOCK,
		.count = 50U,
	};
	const struct isodep_card_fault none = {0};
	const struct nfcs_target *t;
	uint8_t rx[16];
	size_t n = 0U;
	uint32_t from;
	uint32_t des;
	uint32_t rats;

	memset(&iso_ncfg, 0, sizeof(iso_ncfg));
	memset(&iso_cfg, 0, sizeof(iso_cfg));
	iso_ncfg.nfcid1[0] = 0x08;
	iso_ncfg.nfcid1[1] = 0x75;
	iso_ncfg.nfcid1[2] = 0x76;
	iso_ncfg.nfcid1[3] = 0x77;
	iso_ncfg.nfcid1_len = 4U;
	iso_ncfg.sens_res[0] = 0x01U;
	iso_ncfg.sel_res = DOC_SEL_RES_T4A;
	isodep_card_ats_default(&iso_cfg.ats);
	iso_cfg.app = echo;
	zassert_ok(isodep_card_emul_attach(dd_emul, &iso, &iso_ncfg, &iso_cfg));

	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	t = dd_find();
	zassert_equal(t->protocol, NFCS_PROTO_ISO_DEP);
	zassert_ok(apdu(rx, &n));
	isodep_card_emul_set_fault(dd_emul, &iso, &silent);
	zassert_equal(apdu(rx, &n), -ETIMEDOUT);
	zassert_equal(apdu(rx, &n), -EPROTO, "the failed session is not locked");
	isodep_card_emul_set_fault(dd_emul, &iso, &none);

	from = dd_air_count();
	zassert_ok(nfcs_rw_reactivate(&dd_stack));
	zassert_equal(air_events(from, ST25R3916_EMUL_AIR_FIELD_OFF), 0U);
	des = air_first_byte(from, DOC_DESELECT);
	rats = air_first_byte(from, DOC_RATS);
	zassert_not_equal(des, UINT32_MAX, "no S(DESELECT)");
	zassert_not_equal(rats, UINT32_MAX, "no RATS");
	zassert_true(des < rats);
	zassert_true(air_cmds(from, ST25R3916_CMD_TRANSMIT_WUPA) >= 1U);
	zassert_not_null(nfcs_target_iso_dep(t));

	zassert_ok(apdu(rx, &n));
	zassert_equal(n, 5U);
}

/* NFCS_RELEASE_FIELD_RESET: no SLP_REQ, field off at least tFIELD_OFF, the next poll soon after. */
ZTEST(direct_reactivate, test_field_reset_timing)
{
	int64_t off_us = -1;
	int64_t on_us = -1;
	uint32_t from;

	dd_card_add(0, 0x78, NFCA_CARD_SEL_RES_T2T);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	(void)dd_find();
	from = dd_air_count();
	zassert_ok(nfcs_rw_release(&dd_stack, NFCS_RELEASE_FIELD_RESET));
	zassert_equal(dd_cards[0].state, NFCA_CARD_OFF, "the card still has power");
	(void)dd_find();

	for (uint32_t i = from; i < dd_air_count(); i++) {
		struct st25r3916_emul_air_event ev = dd_air(i);

		if ((ev.kind == ST25R3916_EMUL_AIR_FRAME) && (off_us < 0)) {
			zassert_unreachable("a frame before the field went off");
		}
		if ((ev.kind == ST25R3916_EMUL_AIR_FIELD_OFF) && (off_us < 0)) {
			off_us = ev.start_us;
		}
		if ((ev.kind == ST25R3916_EMUL_AIR_FIELD_ON) && (off_us >= 0) && (on_us < 0)) {
			on_us = ev.start_us;
		}
	}
	zassert_true(off_us >= 0, "the field did not go off");
	zassert_true(on_us >= 0, "the field did not come back");
	zassert_true(on_us - off_us >= DOC_FIELD_OFF_US, "field off %lld us",
		     (long long)(on_us - off_us));
	/* Not the poll period, which a DROP waits (Kconfig NFC_STACK_DIGITAL_POLL_PERIOD_MS). */
	zassert_true(on_us - off_us < (int64_t)CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS * 1000 / 2,
		     "field off %lld us: the poll period", (long long)(on_us - off_us));
}

/* A card released with SLEEP before stays remembered over a field reset of another. */
ZTEST(direct_reactivate, test_field_reset_keeps_the_sleep_list)
{
	const struct nfcs_target *t;
	struct nfcs_event evt;
	uint8_t first;

	dd_card_add(0, 0x79, NFCA_CARD_SEL_RES_T2T);
	dd_card_add(1, 0x7A, NFCA_CARD_SEL_RES_T2T);
	dd_start(NFCS_TECH_BIT(NFCS_TECH_A));
	t = dd_find();
	first = t->id[6];
	zassert_ok(nfcs_rw_release(&dd_stack, NFCS_RELEASE_SLEEP));
	t = dd_find();
	zassert_not_equal(t->id[6], first);
	zassert_ok(nfcs_rw_release(&dd_stack, NFCS_RELEASE_FIELD_RESET));
	t = dd_find();
	zassert_not_equal(t->id[6], first, "the card released with SLEEP came back");
	zassert_ok(nfcs_rw_release(&dd_stack, NFCS_RELEASE_SLEEP));
	zassert_equal(nfcs_process(&dd_stack, &evt, K_MSEC(20)), -EAGAIN);
}
