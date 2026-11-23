/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ISO/IEC 14443-3:2018 Annex B (CRC_A); NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          Tables 6, 10, 12, 13, 16, 18 and 20
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "air.h"

void air_crc(const uint8_t *d, size_t n, uint8_t out[2])
{
	uint16_t crc = 0x6363U;

	for (size_t i = 0U; i < n; i++) {
		uint8_t b = (uint8_t)(d[i] ^ (uint8_t)(crc & 0xFFU));

		b = (uint8_t)(b ^ (uint8_t)(b << 4));
		crc = (uint16_t)((crc >> 8) ^ ((uint16_t)b << 8) ^ ((uint16_t)b << 3) ^
				 ((uint16_t)b >> 4));
	}
	out[0] = (uint8_t)(crc & 0xFFU);
	out[1] = (uint8_t)(crc >> 8);
}

bool air_crc_ok(const uint8_t *d, size_t n)
{
	uint8_t c[2];

	if (n < 3U) {
		return false;
	}
	air_crc(d, n - 2U, c);
	return (c[0] == d[n - 2U]) && (c[1] == d[n - 1U]);
}

void air_send_bits(struct nfcs_card_model *card, const uint8_t *d, size_t bits, struct air_rx *rx)
{
	(void)memset(rx, 0, sizeof(*rx));
	rx->answered = nfcs_card_model_rf_a(card, d, bits, rx->data, sizeof(rx->data), &rx->bits);
}

void air_send_crc(struct nfcs_card_model *card, const uint8_t *d, size_t n, struct air_rx *rx)
{
	uint8_t f[AIR_MAX];

	zassert_true(n + 2U <= sizeof(f));
	(void)memcpy(f, d, n);
	air_crc(d, n, &f[n]);
	air_send_bits(card, f, (n + 2U) * 8U, rx);
}

void air_short(struct nfcs_card_model *card, uint8_t cmd, struct air_rx *rx)
{
	air_send_bits(card, &cmd, 7U, rx);
}

bool air_is_crc_answer(const struct air_rx *rx, size_t n)
{
	return rx->answered && (rx->bits == (n + 2U) * 8U) && air_crc_ok(rx->data, n + 2U);
}

int air_select(struct nfcs_card_model *card, const struct nfcs_card_model_a *a, bool wake)
{
	static const uint8_t sel[3] = {0x93U, 0x95U, 0x97U};
	const uint8_t levels = (a->nfcid1_len == 4U) ? 1U : ((a->nfcid1_len == 7U) ? 2U : 3U);
	struct air_rx rx;
	uint8_t off = 0U;
	int sak = -1;

	air_short(card, wake ? AIR_ALL_REQ : AIR_SENS_REQ, &rx);
	if (!rx.answered || (rx.bits != 16U) || (memcmp(rx.data, a->sens_res, 2) != 0)) {
		return -1;
	}
	for (uint8_t l = 0U; l < levels; l++) {
		const uint8_t sdd[2] = {sel[l], 0x20U};
		uint8_t part[4];
		uint8_t req[7];

		if (l + 1U < levels) {
			part[0] = 0x88U;
			(void)memcpy(&part[1], &a->nfcid1[off], 3);
			off += 3U;
		} else {
			(void)memcpy(part, &a->nfcid1[off], 4);
		}
		air_send_bits(card, sdd, 16U, &rx);
		if (!rx.answered || (rx.bits != 40U) || (memcmp(rx.data, part, 4) != 0) ||
		    (rx.data[4] != (uint8_t)(part[0] ^ part[1] ^ part[2] ^ part[3]))) {
			return -1;
		}
		req[0] = sel[l];
		req[1] = 0x70U;
		(void)memcpy(&req[2], rx.data, 5);
		air_send_crc(card, req, sizeof(req), &rx);
		if (!air_is_crc_answer(&rx, 1U)) {
			return -1;
		}
		/* b3: NFCID1 not complete. Digital 2.3 Table 20. */
		if (((rx.data[0] & 0x04U) != 0U) != (l + 1U < levels)) {
			return -1;
		}
		sak = rx.data[0];
	}
	return sak;
}
