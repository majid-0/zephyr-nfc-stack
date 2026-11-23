/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 14.6, 16.1 and 16.2 (Tables 54
 *          to 63, 74 to 78, poll side); NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) Tables
 *          10, 13 and 21
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "t4t_poller.h"

/* Table 56 and Table 60: the frame size of each code 0h to Ch. */
static const uint16_t fs_table[] = {16, 24, 32, 40, 48, 64, 96, 128, 256, 512, 1024, 2048, 4096};

/* SENS_RES 44h 00h: double-size NFCID1. Digital 2.3 Table 10. */
const struct nfcs_listen_a t4p_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = T4P_SEL_RES,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76},
};

uint16_t t4p_fs(uint8_t code)
{
	return fs_table[MIN(code, 0xCU)];
}

uint8_t t4p_expected_fsci(size_t frame_max)
{
	uint8_t fsci = 0U;

	/* Largest of 16 to 256 bytes (FSCI 0h to 8h) whose bytes without CRC_A fit. */
	for (uint8_t i = 0U; i <= 8U; i++) {
		if ((size_t)fs_table[i] - 2U <= frame_max) {
			fsci = i;
		}
	}
	return fsci;
}

void t4p_start(struct t4p *r, struct nfcs_stack *stack, const struct nfcs_ce_profile *profile)
{
	const struct nfcs_discovery_cfg cfg = {.listen = profile};
	int ret;

	memset(r, 0, sizeof(*r));
	r->stack = stack;
	ret = nfcs_start(stack, &cfg);
	zassert_equal(ret, 0, "start: %d", ret);
	ce_step(FAKE_RF_STEP_FIELD_ON, NULL, 0U);
	ce_expect_event(stack, NFCS_EVT_FIELD);
	ce_activate(stack);
}

const struct fake_rf_sent *t4p_frame(struct t4p *r, const uint8_t *data, size_t len)
{
	struct nfcs_event evt;
	size_t before = ce_fake.sent_total;
	int ret;

	ce_step(FAKE_RF_STEP_FRAME, data, len * 8U);
	ret = nfcs_process(r->stack, &evt, K_NO_WAIT);
	if (ret == 0) {
		if (evt.type == NFCS_EVT_CE_NDEF_WRITTEN) {
			r->written++;
		} else {
			zassert_equal(evt.type, NFCS_EVT_CE_DEACTIVATED, "event %d", evt.type);
			r->left++;
		}
	} else {
		zassert_equal(ret, -EAGAIN, "process: %d", ret);
	}
	if (ce_fake.sent_total == before) {
		return NULL;
	}
	zassert_equal(ce_fake.sent_total, before + 1U, "more than one answer");
	return fake_rf_sent_frame(&ce_fake, before);
}

const struct fake_rf_sent *t4p_rats(struct t4p *r, uint8_t param)
{
	const uint8_t rats[2] = {0xE0, param};
	const struct fake_rf_sent *s = t4p_frame(r, rats, sizeof(rats));

	zassert_not_null(s, "no ATS");
	zassert_equal(s->tx_bits, 5U * 8U, "ATS of %zu bits", s->tx_bits);
	zassert_equal(s->tx[0], 5U, "TL");
	/* TA(1), TB(1) and TC(1) present (Req 14.6.2.16). */
	zassert_equal(s->tx[1] & 0xF0U, 0x70U, "T0 %02x", s->tx[1]);
	r->fsc = t4p_fs(s->tx[1] & 0x0FU);
	r->fsd = t4p_fs(param >> 4);
	r->did = param & 0x0FU;
	r->bn = 0U;
	return s;
}

size_t t4p_prologue(const struct t4p *r, uint8_t pcb, uint8_t *blk)
{
	if (r->use_did) {
		blk[0] = pcb | T4P_DIDF;
		blk[1] = r->did;
		return 2U;
	}
	blk[0] = pcb;
	return 1U;
}

/* Check a block of the card: its PCB kind, number and DID field, its size. */
static void check_block(const struct t4p *r, const struct fake_rf_sent *s, uint8_t pcb)
{
	size_t len = s->tx_bits / 8U;

	zassert_equal(s->tx_bits % 8U, 0U);
	zassert_true(len + 2U <= r->fsd, "block of %zu bytes over FSD %u", len, r->fsd);
	zassert_equal(s->tx[0] & ~T4P_CHAIN, pcb | r->bn | (r->use_did ? T4P_DIDF : 0U), "PCB %02x",
		      s->tx[0]);
	if (r->use_did) {
		zassert_equal(s->tx[1], r->did, "DID byte %02x", s->tx[1]);
	}
}

int t4p_apdu(struct t4p *r, const uint8_t *cmd, size_t len, uint8_t *rsp, size_t cap,
	     size_t *rsp_len)
{
	uint8_t blk[FAKE_RF_FRAME_MAX];
	const struct fake_rf_sent *s;
	size_t off = 0U;
	size_t pro;
	size_t inf_max;
	size_t n;
	bool more;

	*rsp_len = 0U;
	pro = t4p_prologue(r, 0U, blk);
	inf_max = MIN((size_t)r->fsc - 2U, sizeof(blk)) - pro;
	/* The reader's chain: each chained block of length FSC (Req 16.2.3.2). */
	do {
		n = MIN(len - off, inf_max);
		more = (off + n) < len;
		(void)t4p_prologue(r, T4P_I | r->bn | (more ? T4P_CHAIN : 0U), blk);
		memcpy(&blk[pro], &cmd[off], n);
		off += n;
		s = t4p_frame(r, blk, pro + n);
		if (s == NULL) {
			return -ETIMEDOUT;
		}
		if (more) {
			r->reader_chained++;
			check_block(r, s, T4P_R_ACK & ~1U);
			zassert_equal(s->tx_bits / 8U, pro, "R(ACK) with INF");
			zassert_equal(s->tx[0] & T4P_CHAIN, 0U, "R(NAK) from the card");
			r->bn ^= 1U;
		}
	} while (more);

	/* The card's answer, chained or not (Reqs 16.2.4.3, 16.2.5.11). */
	while (true) {
		check_block(r, s, T4P_I);
		n = s->tx_bits / 8U - pro;
		more = (s->tx[0] & T4P_CHAIN) != 0U;
		r->bn ^= 1U;
		if (*rsp_len + n > cap) {
			return -EMSGSIZE;
		}
		memcpy(&rsp[*rsp_len], &s->tx[pro], n);
		*rsp_len += n;
		if (!more) {
			return 0;
		}
		r->card_chained++;
		zassert_true(n > 0U, "an empty chained block (Req 16.2.3.3)");
		(void)t4p_prologue(r, T4P_R_ACK | r->bn, blk);
		s = t4p_frame(r, blk, pro);
		if (s == NULL) {
			return -ETIMEDOUT;
		}
	}
}

uint16_t t4p_sw(struct t4p *r, const uint8_t *cmd, size_t len, uint8_t *rsp, size_t cap,
		size_t *rsp_len)
{
	int ret = t4p_apdu(r, cmd, len, rsp, cap, rsp_len);

	zassert_equal(ret, 0, "apdu: %d", ret);
	zassert_true(*rsp_len >= 2U, "response of %zu bytes", *rsp_len);
	return sys_get_be16(&rsp[*rsp_len - 2U]);
}

int t4p_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	return t4p_apdu(ctx, xfer->tx, xfer->tx_len, xfer->rx, xfer->rx_cap, &xfer->rx_len);
}

void t4p_select(struct t4p *r, uint16_t fid)
{
	/* T4TOP Tables 10 and 13 (21). */
	const uint8_t app[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
			       0x00, 0x00, 0x85, 0x01, 0x01, 0x00};
	uint8_t file[] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0x00, 0x00};
	uint8_t rsp[8];
	size_t len;

	sys_put_be16(fid, &file[5]);
	zassert_equal(t4p_sw(r, app, sizeof(app), rsp, sizeof(rsp), &len), 0x9000U);
	zassert_equal(t4p_sw(r, file, sizeof(file), rsp, sizeof(rsp), &len), 0x9000U);
}
