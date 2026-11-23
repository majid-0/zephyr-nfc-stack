/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 3.1, 7.1 to 7.3, 8.1 to 8.4,
 *          Appendix B.4 (TR1F); NFC Forum Activity 2.3 (2023-02-03) section 3
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "bf_field.h"

/* NFC-B on air: SoS 10 etu low and 2 etu high, 10-etu characters, EoS 10 etu (7.1, 7.3). */
#define B_ETU_FC    128U
#define B_SOS_ETU   12U
#define B_CHAR_ETU  10U
#define B_EOS_ETU   10U
/* NFC-F on air: preamble of TR1F = 48 bd, SoF B24Dh of 16 bits, then the bytes (8.3, B.4). */
#define F_PRE_BITS  48U
#define F_SYNC_BITS 16U
/* The EoD, two bytes, in both technologies (7.4, 8.4). */
#define EOD_LEN     2U

static struct {
	struct bf_card *cards[BF_CARDS_MAX];
	size_t n_cards;
	bool field;
	enum nfcs_tech tech;
	enum nfcs_bitrate rate;
	enum bf_fault fault;
	unsigned int fault_count;
	uint8_t raw[BF_FRAME_MAX];
	size_t raw_len;
	struct bf_sent log[BF_LOG_LEN];
	size_t sent;
	unsigned int misuse;
} bf;

static const struct nfcs_rf_caps bf_caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_B] = NFCS_TIER_RF,
					 [NFCS_TECH_F] = NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM),
	.max_frame = {[NFCS_TECH_B] = BF_FRAME_MAX, [NFCS_TECH_F] = BF_FRAME_MAX},
	.transport_ms = 5U,
	.fwt_fc_max = 65535U * 4096U,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_B] = BIT(NFCS_BITRATE_106),
					    [NFCS_TECH_F] =
						    BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424)}},
};

static void cards_field(bool on)
{
	for (size_t i = 0U; i < bf.n_cards; i++) {
		if (bf.cards[i]->field != NULL) {
			bf.cards[i]->field(bf.cards[i], on);
		}
	}
}

static int bf_claim(const struct nfcs_rf *rf)
{
	ARG_UNUSED(rf);
	return 0;
}

static int bf_quiet(const struct nfcs_rf *rf)
{
	ARG_UNUSED(rf);
	if (bf.field) {
		bf.field = false;
		cards_field(false);
	}
	return 0;
}

static int bf_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
		       enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate)
{
	ARG_UNUSED(role);
	ARG_UNUSED(rx_rate);
	if (tech != bf.tech) {
		(void)bf_quiet(rf);
	}
	bf.tech = tech;
	bf.rate = tx_rate;
	return 0;
}

static int bf_field_op(const struct nfcs_rf *rf, bool on)
{
	ARG_UNUSED(rf);
	if (on != bf.field) {
		bf.field = on;
		cards_field(on);
	}
	return 0;
}

static uint32_t bd_fc(void)
{
	return 128U >> (unsigned int)bf.rate;
}

static uint32_t air_fc(size_t len)
{
	if (bf.tech == NFCS_TECH_B) {
		return (B_SOS_ETU + B_CHAR_ETU * (uint32_t)(len + EOD_LEN) + B_EOS_ETU) * B_ETU_FC;
	}
	return (F_PRE_BITS + F_SYNC_BITS + 8U * (uint32_t)(len + EOD_LEN)) * bd_fc();
}

static void record(const struct nfcs_rf_frame *frame)
{
	struct bf_sent *s = &bf.log[bf.sent % BF_LOG_LEN];
	size_t len = MIN(frame->tx_bits / 8U, (size_t)BF_FRAME_MAX);

	s->tech = bf.tech;
	s->rate = bf.rate;
	s->flags = frame->flags;
	s->fwt_fc = frame->fwt_fc;
	s->len = len;
	memcpy(s->tx, frame->tx, len);
	bf.sent++;
}

static int deliver(struct nfcs_rf_frame *frame, const uint8_t *data, size_t len)
{
	if (len > frame->rx_cap) {
		return -EMSGSIZE;
	}
	memcpy(frame->rx, data, len);
	frame->rx_bits = len * 8U;
	return 0;
}

static int bf_transceive(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame)
{
	uint8_t ans[BF_CARDS_MAX][BF_FRAME_MAX];
	size_t len[BF_CARDS_MAX];
	uint32_t start[BF_CARDS_MAX];
	enum bf_fault fault = bf.fault;
	size_t first = SIZE_MAX;
	bool clash = false;

	ARG_UNUSED(rf);
	record(frame);
	if (bf.fault_count > 0U) {
		bf.fault_count--;
		if (bf.fault_count == 0U) {
			bf.fault = BF_FAULT_NONE;
		}
	}
	if ((frame->flags & (NFCS_RF_TX_CRC | NFCS_RF_RX_CRC)) !=
	    (NFCS_RF_TX_CRC | NFCS_RF_RX_CRC)) {
		bf.misuse++;
	}

	/* Every card hears the frame, whatever the fault. */
	for (size_t i = 0U; i < bf.n_cards; i++) {
		start[i] = 0U;
		len[i] = bf.cards[i]->frame(bf.cards[i], bf.tech, bf.rate, frame->tx,
					    frame->tx_bits / 8U, ans[i], &start[i]);
		if ((len[i] > 0U) && (start[i] <= frame->fwt_fc) &&
		    ((first == SIZE_MAX) || (start[i] < start[first]))) {
			first = i;
		}
	}

	switch (fault) {
	case BF_FAULT_SILENT:
		return -ETIMEDOUT;
	case BF_FAULT_EIO:
		return -EIO;
	case BF_FAULT_RAW:
		return deliver(frame, bf.raw, bf.raw_len);
	default:
		break;
	}
	if ((frame->flags & NFCS_RF_NO_RX) != 0U) {
		return 0;
	}
	if (first == SIZE_MAX) {
		return -ETIMEDOUT;
	}
	for (size_t i = 0U; i < bf.n_cards; i++) {
		if ((i != first) && (len[i] > 0U) &&
		    (start[i] < start[first] + air_fc(len[first]))) {
			clash = true;
		}
	}
	if (clash) {
		(void)deliver(frame, ans[first], len[first]);
		frame->rx_status = NFCS_RF_RX_CRC_ERR;
		return -EBADMSG;
	}
	if (fault == BF_FAULT_CRC) {
		(void)deliver(frame, ans[first], len[first]);
		frame->rx_status = NFCS_RF_RX_CRC_ERR;
		return -EBADMSG;
	}
	if (fault == BF_FAULT_ODD_BITS) {
		int ret = deliver(frame, ans[first], len[first]);

		frame->rx_bits -= 3U;
		return ret;
	}
	return deliver(frame, ans[first], len[first]);
}

static void bf_abort(const struct nfcs_rf *rf)
{
	ARG_UNUSED(rf);
}

static const struct nfcs_rf_api bf_api = {
	.claim = bf_claim,
	.release = bf_quiet,
	.set_mode = bf_set_mode,
	.reset = bf_quiet,
	.chip_reset = bf_quiet,
	.field = bf_field_op,
	.transceive = bf_transceive,
	.abort = bf_abort,
};

static struct nfcs_rf_state bf_state;

const struct nfcs_rf bf_radio = {
	.api = &bf_api,
	.caps = &bf_caps,
	.state = &bf_state,
};

void bf_field_reset(void)
{
	memset(&bf, 0, sizeof(bf));
	memset(&bf_state, 0, sizeof(bf_state));
}

void bf_field_add(struct bf_card *card)
{
	if (bf.n_cards < BF_CARDS_MAX) {
		bf.cards[bf.n_cards++] = card;
		if (card->field != NULL) {
			card->field(card, bf.field);
		}
	}
}

void bf_field_fault(enum bf_fault fault, unsigned int count)
{
	bf.fault = fault;
	bf.fault_count = MAX(count, 1U);
}

void bf_field_fault_raw(const uint8_t *data, size_t len)
{
	bf.raw_len = MIN(len, sizeof(bf.raw));
	memcpy(bf.raw, data, bf.raw_len);
	bf_field_fault(BF_FAULT_RAW, 1U);
}

size_t bf_field_sent_count(void)
{
	return bf.sent;
}

const struct bf_sent *bf_field_sent(size_t i)
{
	if ((i >= bf.sent) || (bf.sent - i > BF_LOG_LEN)) {
		return NULL;
	}
	return &bf.log[i % BF_LOG_LEN];
}

unsigned int bf_field_misuse(void)
{
	return bf.misuse;
}
