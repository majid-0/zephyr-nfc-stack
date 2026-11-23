/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.3.2, 9.5.2, 9.6 (Listen Mode
 *          requirements, Tables 50 to 52);
 *          ISO/IEC 15693-3:2019 clauses 4.1 and 8 (anticollision, slots)
 */

/* The NFC-V tag of nfcv_tag.h. */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/xfer.h>

#include "nfcv_tag.h"
#include "st25r3916_emul_bfv.h"

/* INV_FLAG b3 (INVENTORY_REQ) and b6 (1 slot). Digital 2.3 Table 51. */
#define TAG_INV_FLAG_INVENTORY 0x04U
#define TAG_INV_FLAG_ONE_SLOT  0x20U
/* INVENTORY_REQ code. Digital 2.3 Table 50. */
#define TAG_CMD_INVENTORY      0x01U
/* Slots of the 16 slot mode. */
#define TAG_SLOTS              16U
#define TAG_NO_SLOT            0xFFU

static bool uid_bit(const struct nfcv_tag *tag, unsigned int i)
{
	return ((tag->uid[i / 8U] >> (i % 8U)) & 1U) != 0U;
}

/* The MASK_LEN least significant UID bits equal the mask (Req 9.6.1.9). */
static bool mask_matches(const struct nfcv_tag *tag, const uint8_t *mask, unsigned int len)
{
	for (unsigned int i = 0; i < len; i++) {
		if (uid_bit(tag, i) != (((mask[i / 8U] >> (i % 8U)) & 1U) != 0U)) {
			return false;
		}
	}
	return true;
}

static bool inventory_res(struct nfcv_tag *tag, struct st25r3916_emul_card_tx *tx)
{
	/* RES_FLAG 00h, DSFID, UID (Table 52, Reqs 9.6.2.2, 9.6.2.4). */
	tx->data[0] = 0x00U;
	tx->data[1] = tag->dsfid;
	memcpy(&tx->data[2], tag->uid, sizeof(tag->uid));
	tx->len = 10U;
	tag->answers++;
	return true;
}

static bool on_inventory(struct nfcv_tag *tag, const uint8_t *d, size_t len,
			 struct st25r3916_emul_card_tx *tx)
{
	unsigned int mask_len;

	tag->inventories++;
	tag->in_round = false;
	if ((len < 3U) || ((d[0] & TAG_INV_FLAG_INVENTORY) == 0U)) {
		return false;
	}
	mask_len = d[2];
	if ((mask_len > 64U) || (len != 3U + DIV_ROUND_UP(mask_len, 8U))) {
		return false;
	}
	if (!mask_matches(tag, &d[3], mask_len)) {
		return false;
	}
	if ((d[0] & TAG_INV_FLAG_ONE_SLOT) != 0U) {
		return inventory_res(tag, tx);
	}
	if (mask_len > 60U) {
		return false;
	}
	tag->in_round = true;
	tag->slot = 0U;
	tag->my_slot = 0U;
	for (unsigned int b = 0; b < 4U; b++) {
		tag->my_slot |= (uint8_t)(uid_bit(tag, mask_len + b) << b);
	}

	return (tag->my_slot == 0U) ? inventory_res(tag, tx) : false;
}

static bool on_frame(void *ctx, const struct st25r3916_emul_card_rx *rx,
		     struct st25r3916_emul_card_tx *tx)
{
	struct nfcv_tag *tag = ctx;

	if (rx->eof_only) {
		tag->eofs++;
		if (!tag->in_round) {
			return false;
		}
		tag->slot++;
		if (tag->slot >= TAG_SLOTS) {
			tag->in_round = false;
			return false;
		}
		return (tag->slot == tag->my_slot) ? inventory_res(tag, tx) : false;
	}
	if (rx->coding_error || !rx->eod_ok || (rx->len < 2U)) {
		return false;
	}
	if (rx->data[1] == TAG_CMD_INVENTORY) {
		return on_inventory(tag, rx->data, rx->len, tx);
	}

	tag->in_round = false;
	tag->requests++;
	if (tag->drop > 0U) {
		tag->drop--;
		return false;
	}
	if (tag->mem != NULL) {
		struct nfcs_xfer x = {
			.tx = rx->data,
			.tx_len = rx->len,
			.rx = tx->data,
			.rx_cap = sizeof(tx->data),
			.timeout = K_MSEC(100),
		};

		if ((t5t_tag_exchange(tag->mem, &x) == 0) && (x.rx_len > 0U)) {
			tx->len = x.rx_len;
			return true;
		}
	}

	return false;
}

void nfcv_tag_init(struct nfcv_tag *tag, const uint8_t uid[8], struct t5t_tag *mem)
{
	memset(tag, 0, sizeof(*tag));
	memcpy(tag->uid, uid, sizeof(tag->uid));
	tag->mem = mem;
	tag->my_slot = TAG_NO_SLOT;
}

int nfcv_tag_add(const struct emul *target, struct nfcv_tag *tag)
{
	const struct st25r3916_emul_card card = {
		.tech = ST25R3916_EMUL_CARD_V,
		.frame = on_frame,
		.ctx = tag,
	};

	return st25r3916_emul_card_add(target, &card);
}
