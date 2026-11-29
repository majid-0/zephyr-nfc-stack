/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.5.2, 9.6, 9.7, 18.6 and
 *          Appendix B.5 (Table 112), B.11 (Table 118);
 *          NFC Forum Activity 2.3 (2023-02-03) sections 9.2 and 9.3.7 (Requirements 32);
 *          NFC Forum Type 5 Tag 1.0 (2018) section 5, Tables 13 to 15;
 *          ISO/IEC 15693-3:2019 clauses 4.1 (UID) and 8 (anticollision)
 */

/* NFC-V poll on the host over rf.h. The contract is activity_nfcv.h. */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/xfer.h>

#include "activity_nfcv.h"

LOG_MODULE_REGISTER(nfcs_l2_poll_v, CONFIG_NFC_STACK_POLL_V_LOG_LEVEL);

/* REQ_FLAG b7, Option_flag. Type 5 Tag 1.0 Table 15. */
#define NFCV_REQ_OPTION BIT(6)

/*
 * Write-Alike command codes (Type 5 Tag 1.0 Table 13, the commands with
 * Special Frame support; codes as in its section 5 command tables).
 */
#define NFCV_CMD_WRITE_SINGLE     0x21U
#define NFCV_CMD_LOCK_SINGLE      0x22U
#define NFCV_CMD_EXT_WRITE_SINGLE 0x31U
#define NFCV_CMD_EXT_LOCK_SINGLE  0x32U

/* Carrier periods per millisecond, fc = 13.56 MHz (Digital 2.3 section 3.1). */
#define NFCV_FC_PER_MS 13560U

/*
 * The 2048/fc by which FDTV,INVENT_NORES exceeds FDTV,LISTEN,MAX1 (Digital
 * 2.3 Table 112), in microseconds rounded up: what is left to wait after an
 * unanswered INVENTORY_REQ or Isolated EoF whose answer wait has run out.
 */
#define NFCV_NORES_REST_US 152U

/* Collision information pending (Activity 2.3 Symbol 5): one entry per collided slot. */
#define NFCV_PENDING_MAX 16U

struct nfcv_mask {
	uint64_t val;
	uint8_t len;
};

int nfcs_dig_nfcv_inventory_req(uint8_t *buf, bool one_slot, uint8_t mask_len, uint64_t mask)
{
	uint8_t max = one_slot ? NFCS_DIG_NFCV_MASK_LEN_MAX_1 : NFCS_DIG_NFCV_MASK_LEN_MAX_16;
	size_t n = DIV_ROUND_UP((size_t)mask_len, 8U);
	uint64_t bits = mask;

	if ((buf == NULL) || (mask_len > max)) {
		return -EINVAL;
	}

	buf[0] = one_slot ? NFCS_DIG_NFCV_INV_FLAG_1 : NFCS_DIG_NFCV_INV_FLAG_16;
	buf[1] = NFCS_DIG_NFCV_CMD_INVENTORY;
	buf[2] = mask_len;
	if (mask_len < 64U) {
		bits &= (BIT64(mask_len) - 1U);
	}
	for (size_t i = 0; i < n; i++) {
		buf[3U + i] = (uint8_t)(bits >> ((uint64_t)8U * i));
	}

	return 3 + (int)n;
}

int nfcs_dig_nfcv_inventory_res(const uint8_t *res, size_t len, struct nfcs_act_nfcv_device *dev)
{
	if ((res == NULL) || (dev == NULL)) {
		return -EINVAL;
	}
	if ((len != NFCS_DIG_NFCV_INV_RES_LEN) || (res[0] != 0x00U) ||
	    (res[NFCS_DIG_NFCV_INV_RES_LEN - 1U] != NFCS_DIG_NFCV_UID_MSB)) {
		LOG_DBG("INVENTORY_RES: syntax error (%u bytes, RES_FLAG %02x)", (unsigned int)len,
			(len > 0U) ? res[0] : 0U);
		return -EPROTO;
	}
	dev->dsfid = res[1];
	(void)memcpy(dev->uid, &res[2], NFCS_DIG_NFCV_UID_LEN);

	return 0;
}

bool nfcs_dig_nfcv_write_alike(const uint8_t *cmd, size_t len)
{
	if ((cmd == NULL) || (len < 2U)) {
		return false;
	}

	switch (cmd[1]) {
	case NFCV_CMD_WRITE_SINGLE:
	case NFCV_CMD_LOCK_SINGLE:
	case NFCV_CMD_EXT_WRITE_SINGLE:
	case NFCV_CMD_EXT_LOCK_SINGLE:
		return true;
	default:
		return false;
	}
}

int nfcs_act_nfcv_mode(const struct nfcs_rf *rf)
{
	return nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_V, NFCS_BITRATE_V_26,
				NFCS_BITRATE_V_26);
}

/* One frame with CRC_V; Isolated EoF when @p tx is NULL. */
static int frame_send(const struct nfcs_rf *rf, const uint8_t *tx, size_t tx_len, uint8_t *rx,
		      size_t rx_cap, size_t *rx_len)
{
	struct nfcs_rf_frame f = {
		.flags = NFCS_RF_RX_CRC,
		.tx = tx,
		.tx_bits = tx_len * 8U,
		.fwt_fc = NFCS_DIG_NFCV_FWT_READ_FC,
		.rx = rx,
		.rx_cap = rx_cap,
	};
	int ret;

	f.flags |= (tx == NULL) ? NFCS_RF_ISOLATED_EOF : NFCS_RF_TX_CRC;
	ret = nfcs_rf_transceive(rf, &f);
	if (ret == 0) {
		*rx_len = f.rx_bits / 8U;
		k_busy_wait(NFCS_DIG_NFCV_FDT_POLL_US);
	} else if ((ret == -ETIMEDOUT) || (ret == -EBADMSG)) {
		/*
		 * After INVENTORY_REQ or an Isolated EoF: FDTV,INVENT_NORES from
		 * the poll frame (Digital 2.3 section 9.7.2), most of which the
		 * wait has used; after a damaged answer FDTV,POLL (Req 9.7.3.1).
		 */
		k_busy_wait((ret == -ETIMEDOUT) ? NFCV_NORES_REST_US : NFCS_DIG_NFCV_FDT_POLL_US);
	} else {
		/* Any other error: no wait. */
	}

	return ret;
}

int nfcs_act_nfcv_detect(const struct nfcs_rf *rf)
{
	uint8_t req[NFCS_DIG_NFCV_INV_REQ_MAX];
	uint8_t rx[NFCS_DIG_NFCV_INV_RES_LEN];
	size_t rx_len = 0U;
	int len;
	int ret;

	len = nfcs_dig_nfcv_inventory_req(req, true, 0U, 0U);
	ret = frame_send(rf, req, (size_t)len, rx, sizeof(rx), &rx_len);
	if ((ret == -EBADMSG) || (ret == -EMSGSIZE)) {
		/* A damaged answer is an answer (Activity 2.3 section 9.2). */
		return 0;
	}

	return ret;
}

/* Symbols 11 and 18: a Valid Response is stored, once per UID. */
static void store(struct nfcs_act_nfcv_result *out, const uint8_t *rx, size_t rx_len)
{
	struct nfcs_act_nfcv_device dev;

	if (nfcs_dig_nfcv_inventory_res(rx, rx_len, &dev) != 0) {
		return;
	}
	for (size_t i = 0; i < out->count; i++) {
		if (memcmp(out->dev[i].uid, dev.uid, NFCS_DIG_NFCV_UID_LEN) == 0) {
			LOG_DBG("UID found again, stored once");
			return;
		}
	}
	if (out->count < ARRAY_SIZE(out->dev)) {
		out->dev[out->count++] = dev;
	}
}

int nfcs_act_nfcv_resolve(const struct nfcs_rf *rf, size_t limit, struct nfcs_act_nfcv_result *out)
{
	struct nfcv_mask pending[NFCV_PENDING_MAX];
	size_t npending = 0U;
	uint8_t req[NFCS_DIG_NFCV_INV_REQ_MAX];
	uint8_t rx[NFCS_DIG_NFCV_INV_RES_LEN];
	size_t rx_len = 0U;
	int len;
	int ret;

	if ((rf == NULL) || (out == NULL) || (limit > NFCS_ACT_NFCV_DEVICES_MAX)) {
		return -EINVAL;
	}
	(void)memset(out, 0, sizeof(*out));

	/* Symbol 0: 1 slot mode, MASK_LEN 0. */
	len = nfcs_dig_nfcv_inventory_req(req, true, 0U, 0U);
	ret = frame_send(rf, req, (size_t)len, rx, sizeof(rx), &rx_len);
	if (ret == -ETIMEDOUT) {
		/* Symbol 1. */
		return 0;
	}
	if (ret == 0) {
		/* Symbols 2 and 18. */
		store(out, rx, rx_len);
		return 0;
	}
	if ((ret != -EBADMSG) && (ret != -EMSGSIZE)) {
		return ret;
	}
	/* Symbols 3 and 4. */
	out->coll_pend = true;
	if (limit == 0U) {
		return 0;
	}

	/* Symbol 5: the list starts empty; Symbol 6 then takes an empty mask. */
	for (unsigned int round = 0U; round < NFCS_ACT_NFCV_ROUNDS_MAX; round++) {
		struct nfcv_mask cur = {0};

		/* Symbol 6: the last collision stored (chosen: newest first). */
		if (npending > 0U) {
			cur = pending[--npending];
		}
		/* Symbol 7. */
		if (npending == 0U) {
			out->coll_pend = false;
		}

		/* Symbol 8, then Symbols 9 to 16 for each slot, Symbol 15's Isolated EoF between.
		 */
		len = nfcs_dig_nfcv_inventory_req(req, false, cur.len, cur.val);
		for (uint8_t sn = 0U; sn < NFCS_DIG_NFCV_SLOTS; sn++) {
			ret = (sn == 0U) ? frame_send(rf, req, (size_t)len, rx, sizeof(rx), &rx_len)
					 : frame_send(rf, NULL, 0U, rx, sizeof(rx), &rx_len);
			if (ret == 0) {
				/* Symbols 10, 11, 12. */
				store(out, rx, rx_len);
				if (out->count >= limit) {
					return 0;
				}
			} else if ((ret == -EBADMSG) || (ret == -EMSGSIZE)) {
				/* Symbol 16. */
				out->coll_pend = true;
				if ((cur.len + NFCS_DIG_NFCV_SLOT_BITS <=
				     NFCS_DIG_NFCV_MASK_LEN_MAX_16) &&
				    (npending < ARRAY_SIZE(pending))) {
					pending[npending].val = cur.val | ((uint64_t)sn << cur.len);
					pending[npending].len =
						(uint8_t)(cur.len + NFCS_DIG_NFCV_SLOT_BITS);
					npending++;
				} else {
					LOG_DBG("collision at mask length %u not resolved",
						cur.len);
				}
			} else if (ret != -ETIMEDOUT) {
				return ret;
			} else {
				/* No answer in this slot. */
			}
		}

		/* Symbol 17. */
		if (!out->coll_pend || (npending == 0U)) {
			return 0;
		}
	}
	LOG_DBG("collision resolution ended after %u rounds", NFCS_ACT_NFCV_ROUNDS_MAX);

	return 0;
}

int nfcs_dig_nfcv_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	return nfcs_dig_nfcv_exchange_rf(ctx, xfer);
}

int nfcs_dig_nfcv_exchange_rf(const struct nfcs_rf *rf, struct nfcs_xfer *xfer)
{
	bool write_alike;
	uint32_t fwt;
	int64_t ms;
	int ret = -ETIMEDOUT;

	if ((rf == NULL) || (xfer == NULL) || (xfer->tx == NULL) || (xfer->tx_len == 0U)) {
		return -EINVAL;
	}
	/* A finite budget is needed (ARCHITECTURE-target, Timing); K_NO_WAIT is none (xfer.h). */
	if (K_TIMEOUT_EQ(xfer->timeout, K_FOREVER) || K_TIMEOUT_EQ(xfer->timeout, K_NO_WAIT)) {
		LOG_DBG("exchange: timeout K_FOREVER or K_NO_WAIT, a finite budget is needed");
		return -EINVAL;
	}
	write_alike = nfcs_dig_nfcv_write_alike(xfer->tx, xfer->tx_len);
	fwt = write_alike ? NFCS_DIG_NFCV_FWT_WRITE_FC : NFCS_DIG_NFCV_FWT_READ_FC;
	/*
	 * A shorter timeout of the caller cuts the wait short (xfer.h); relative
	 * or absolute, taken as the time left from now, not from its raw ticks.
	 */
	ms = k_ticks_to_ms_floor64(sys_timepoint_timeout(sys_timepoint_calc(xfer->timeout)).ticks);
	if ((ms >= 0) && ((uint64_t)ms * NFCV_FC_PER_MS < fwt)) {
		fwt = MAX((uint32_t)ms * NFCV_FC_PER_MS, 1U);
	}

	for (unsigned int i = 0U; i <= NFCS_DIG_NFCV_RETRY; i++) {
		struct nfcs_rf_frame f = {
			.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
			.tx = xfer->tx,
			.tx_bits = xfer->tx_len * 8U,
			.fwt_fc = fwt,
			.rx = xfer->rx,
			.rx_cap = xfer->rx_cap,
		};

		/* The Option_flag of a Write-Alike Command asks for a Special Frame (Table 15). */
		if (write_alike && ((xfer->tx[0] & NFCV_REQ_OPTION) != 0U)) {
			f.flags |= NFCS_RF_SPECIAL_FRAME;
		}
		if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
			f.flags = (f.flags & ~(uint32_t)NFCS_RF_RX_CRC) | NFCS_RF_NO_RX;
			f.rx = NULL;
			f.rx_cap = 0U;
		}

		k_busy_wait(NFCS_DIG_NFCV_FDT_POLL_US);
		ret = nfcs_rf_transceive(rf, &f);
		if (ret == 0) {
			xfer->rx_len = f.rx_bits / 8U;
			xfer->rx_last_bits = 0U;
			return 0;
		}
		if ((ret != -ETIMEDOUT) && (ret != -EBADMSG)) {
			return ret;
		}
		LOG_DBG("exchange: %d, try %u of %u", ret, i + 1U, NFCS_DIG_NFCV_RETRY + 1U);
	}

	return ret;
}
