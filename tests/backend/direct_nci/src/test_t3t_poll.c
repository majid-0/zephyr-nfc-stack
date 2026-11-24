/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 8.2.1.1, 8.2.1.2 (NFC-F data with LEN), 8.2.2.2
 *          (RF_T3T_POLLING, Table 93), Table 72 (NFC-F parameters); NFC Forum Digital
 *          Protocol 2.3 (2021-08-03) sections 8.4 (LEN), 8.6.1 and 8.6.2 (Tables 42 to 45)
 */

/*
 * NFC-F on the NCI backend: a modelled NFC-F card holding two systems,
 * found by the emulated PN7160 as a Type 3 target, polled for each System
 * Code with RF_T3T_POLLING_CMD; a second card answers in the same poll.
 */

#include <errno.h>
#include <string.h>

#include "fixture.h"
#include "nfcf_card.h"

/* RC and TSN values. Digital 2.3 Tables 43, 44. */
#define DOC_RC_NONE 0x00U
#define DOC_RC_SC   0x01U
#define DOC_TSN_1   0x00U
#define DOC_TSN_16  0x0FU
/* SENSF_REQ with LEN, 6 bytes; SENSF_RES code 01h. Digital 2.3 Tables 42, 45. */
#define DOC_REQ_LEN 6U
#define DOC_RES     0x01U
#define SC1         0x12FCU
#define SC2         0x88B4U

ZTEST_SUITE(direct_nci_t3t, NULL, NULL, dn_before, dn_after, NULL);

static struct nfcf_card fcards[2];
static uint32_t frames_seen[2];

static const uint8_t id1[8] = {0x02, 0xFE, 0x00, 0x51, 0x62, 0x73, 0x84, 0x01};
static const uint8_t id2[8] = {0x12, 0xFE, 0x00, 0x51, 0x62, 0x73, 0x84, 0x02};
static const uint8_t id3[8] = {0x02, 0xFE, 0x00, 0x51, 0x62, 0x73, 0x84, 0x03};

/* The card's answer to the SENSF_REQ the controller sends for the host. */
static size_t join_sensf(void *ctx, const uint8_t req[4], uint8_t *res, size_t cap)
{
	uint8_t tx[DOC_REQ_LEN] = {DOC_REQ_LEN, 0x00, req[0], req[1], req[2], req[3]};
	uint8_t ans[BF_FRAME_MAX];
	size_t n = nfcf_card_sensf(ctx, tx, sizeof(tx), ans);

	if ((n < 2U) || (n - 2U > cap)) {
		return 0U;
	}
	memcpy(res, &ans[2], n - 2U);
	return n - 2U;
}

/* Any other frame, LEN first: answered with LEN, the command code plus 1, and the rest back. */
static enum nfcs_nci_emul_rf_result join_frame(void *ctx, const uint8_t *cmd, size_t len,
					       uint8_t *ans, size_t cap, size_t *ans_len,
					       uint8_t *last_bits)
{
	size_t i = ((struct nfcf_card *)ctx == &fcards[0]) ? 0U : 1U;

	frames_seen[i]++;
	if ((len < 2U) || (cmd[0] != len) || (len > cap)) {
		return NFCS_NCI_EMUL_RF_SILENT;
	}
	memcpy(ans, cmd, len);
	ans[1] = (uint8_t)(cmd[1] + 1U);
	*ans_len = len;
	*last_bits = 0U;
	return NFCS_NCI_EMUL_RF_ANSWER;
}

static void card_add(uint8_t slot, const uint8_t *id, bool two_systems)
{
	struct nfcf_card *c = &fcards[slot];
	struct nfcs_nci_emul_rf_target t = {
		.kind = NFCS_NCI_EMUL_RF_T3T,
		.frame = join_frame,
		.sensf = join_sensf,
		.ctx = c,
	};

	memset(c, 0, sizeof(*c));
	memcpy(c->nfcid2, id, 8U);
	c->sc[0] = (uint8_t)(SC1 >> 8);
	c->sc[1] = (uint8_t)SC1;
	if (two_systems) {
		c->has_sys2 = true;
		memcpy(c->nfcid2_2, id2, 8U);
		c->sc2[0] = (uint8_t)(SC2 >> 8);
		c->sc2[1] = (uint8_t)SC2;
	}
	for (size_t i = 0U; i < sizeof(c->pad); i++) {
		c->pad[i] = (uint8_t)(0xB0U + i);
	}
	nfcf_card_init(c);
	memcpy(t.sensf_res, c->nfcid2, 8U);
	memcpy(&t.sensf_res[8], c->pad, 8U);
	frames_seen[slot] = 0U;
	zassert_ok(nfcs_nci_emul_rf_add(dn_nci(), slot, &t));
}

static const struct nfcs_target *found_f(void)
{
	const struct nfcs_target *t;

	dn_start(NFCS_TECH_BIT(NFCS_TECH_F));
	t = dn_find();
	zassert_equal(t->tech, NFCS_TECH_F);
	zassert_equal(t->protocol, NFCS_PROTO_T3T);
	zassert_equal(t->id_len, 8U);
	zassert_is_null(nfcs_target_nfca(t));
	return t;
}

static void expect_res(const uint8_t *r, const uint8_t *id, uint16_t rd)
{
	zassert_mem_equal(r, id, 8, "NFCID2");
	for (size_t i = 0U; i < 8U; i++) {
		zassert_equal(r[8U + i], 0xB0U + i, "PAD byte %zu", i);
	}
	zassert_equal(r[NFCS_T3T_POLL_RD], (uint8_t)(rd >> 8));
	zassert_equal(r[NFCS_T3T_POLL_RD + 1U], (uint8_t)rd);
}

ZTEST(direct_nci_t3t, test_two_systems)
{
	uint8_t res[2][NFCS_T3T_POLL_RES_LEN];
	struct nfcs_nci_emul_rf_stats st;
	size_t n = 99U;

	card_add(0, id1, true);
	zassert_mem_equal(found_f()->id, id1, 8);

	zassert_ok(nfcs_rw_t3t_poll(&dn_stack, 0xFFFFU, DOC_RC_SC, DOC_TSN_1, &res[0][0], 2U, &n));
	zassert_equal(n, 1U);
	expect_res(res[0], id1, SC1);
	zassert_ok(nfcs_rw_t3t_poll(&dn_stack, SC2, DOC_RC_SC, DOC_TSN_16, &res[0][0], 2U, &n));
	zassert_equal(n, 1U);
	expect_res(res[0], id2, SC2);
	zassert_ok(nfcs_rw_t3t_poll(&dn_stack, SC2, DOC_RC_NONE, DOC_TSN_1, &res[0][0], 2U, &n));
	zassert_equal(n, 1U);
	expect_res(res[0], id2, 0xFFFFU);
	zassert_ok(nfcs_rw_t3t_poll(&dn_stack, 0x4321U, DOC_RC_SC, DOC_TSN_1, &res[0][0], 2U, &n));
	zassert_equal(n, 0U);

	nfcs_nci_emul_rf_stats_get(dn_nci(), &st);
	zassert_equal(st.t3t_poll_ok, 4U);
	zassert_ok(nfcs_rw_release(&dn_stack, NFCS_RELEASE_DROP));
}

/* Two cards: the controller reports both answers; res_cap bounds what is kept. */
ZTEST(direct_nci_t3t, test_two_cards)
{
	uint8_t res[2][NFCS_T3T_POLL_RES_LEN];
	size_t n = 0U;

	card_add(0, id1, false);
	card_add(1, id3, false);
	(void)found_f();
	zassert_ok(
		nfcs_rw_t3t_poll(&dn_stack, 0xFFFFU, DOC_RC_NONE, DOC_TSN_16, &res[0][0], 2U, &n));
	zassert_equal(n, 2U);
	expect_res(res[0], id1, 0xFFFFU);
	expect_res(res[1], id3, 0xFFFFU);
	zassert_ok(
		nfcs_rw_t3t_poll(&dn_stack, 0xFFFFU, DOC_RC_NONE, DOC_TSN_16, &res[0][0], 1U, &n));
	zassert_equal(n, 1U);
}

/* An exchange: LEN added on the way out and taken off the answer. */
ZTEST(direct_nci_t3t, test_exchange_without_len)
{
	const uint8_t cmd[] = {0x06, 0x11, 0x22, 0x33};
	uint8_t rx[16];
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};

	card_add(0, id1, false);
	(void)found_f();
	zassert_ok(nfcs_rw_exchange(&dn_stack, &xfer));
	zassert_equal(frames_seen[0], 1U);
	zassert_equal(xfer.rx_len, sizeof(cmd));
	zassert_equal(rx[0], 0x07U);
	zassert_mem_equal(&rx[1], &cmd[1], sizeof(cmd) - 1U);
}

/* The tap: the exchange with LEN first; the SENSF_REQ and SENSF_RES as on air. */
ZTEST(direct_nci_t3t, test_tap)
{
	const uint8_t cmd[] = {0x06, 0x01};
	uint8_t rx[16];
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = sizeof(rx),
		.timeout = K_MSEC(100),
	};
	uint8_t res[NFCS_T3T_POLL_RES_LEN];
	size_t n = 0U;

	card_add(0, id1, true);
	zassert_ok(nfcs_set_frame_tap(&dn_stack, dn_tap, NULL));
	(void)found_f();
	zassert_ok(nfcs_rw_exchange(&dn_stack, &xfer));
	zassert_ok(nfcs_rw_t3t_poll(&dn_stack, SC2, DOC_RC_SC, DOC_TSN_1, res, 1U, &n));
	zassert_equal(n, 1U);

	zassert_equal(dn_tap_count, 4U, "%zu frames", dn_tap_count);
	zassert_true(dn_tap_log[0].tx);
	zassert_equal(dn_tap_log[0].bits, 3U * 8U);
	zassert_equal(dn_tap_log[0].data[0], 3U, "LEN first");
	zassert_false(dn_tap_log[1].tx);
	zassert_equal(dn_tap_log[1].data[0], 3U);
	zassert_true(dn_tap_log[2].tx);
	zassert_equal(dn_tap_log[2].bits, DOC_REQ_LEN * 8U);
	zassert_equal(dn_tap_log[2].data[0], DOC_REQ_LEN);
	zassert_equal(dn_tap_log[2].data[2], (uint8_t)(SC2 >> 8));
	zassert_equal(dn_tap_log[2].data[3], (uint8_t)SC2);
	zassert_false(dn_tap_log[3].tx);
	zassert_equal(dn_tap_log[3].bits, 20U * 8U);
	zassert_equal(dn_tap_log[3].data[0], 20U);
	zassert_equal(dn_tap_log[3].data[1], DOC_RES);
	zassert_mem_equal(&dn_tap_log[3].data[2], id2, 8);
}

/* NFC-F has no sleep state: SLEEP releases as DROP, and the card is found again. */
ZTEST(direct_nci_t3t, test_release_and_reactivate)
{
	card_add(0, id1, false);
	(void)found_f();
	zassert_equal(nfcs_rw_reactivate(&dn_stack), -ENOTSUP);
	zassert_ok(nfcs_rw_release(&dn_stack, NFCS_RELEASE_SLEEP));
	zassert_mem_equal(dn_find()->id, id1, 8);
}

/* An NFC-A target: no Type 3 polling; NFC-A and NFC-F polled together find the tag. */
ZTEST(direct_nci_t3t, test_nfca_target)
{
	uint8_t res[NFCS_T3T_POLL_RES_LEN];
	size_t n = 0U;

	dn_t2t_add();
	dn_start(NFCS_TECH_BIT(NFCS_TECH_A) | NFCS_TECH_BIT(NFCS_TECH_F));
	zassert_equal(dn_find()->tech, NFCS_TECH_A);
	zassert_equal(nfcs_rw_t3t_poll(&dn_stack, SC1, 0U, 0U, res, 1U, &n), -ENOTSUP);
}
