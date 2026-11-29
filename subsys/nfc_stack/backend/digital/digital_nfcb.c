/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.6 to 7.9 (Tables 25 to 40),
 *          15.6 (Tables 65 to 73), 15.8; ISO/IEC 14443-3:2018 clauses 7.7 to 7.12
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "digital_nfcb.h"

/* FSC in bytes for FSCI 0h to Ch. Digital 2.3 Table 32; the same values as FSD, Table 68. */
static const uint16_t fsc_of_fsci[NFCS_DIG_NFCB_FSCI_MAX + 1U] = {
	16U, 24U, 32U, 40U, 48U, 64U, 96U, 128U, 256U, 512U, 1024U, 2048U, 4096U,
};

/* Minimum TR2B for Protocol_Type b3 b2 = 00b to 11b, in 1/fc. Digital 2.3 Table 34. */
static const uint16_t tr2_of_code[4] = {1792U, 3328U, 5376U, 9472U};

/* Bit_Rate_Capability b4 is RFU. Digital 2.3 Table 31, Req 7.6.2.14. */
#define BIT_RATES_RFU  0x08U
/* Protocol_Type b4 must be 0. Digital 2.3 Table 33, Req 7.6.2.25. */
#define PROTO_TYPE_B4  0x08U
/* Protocol_Type b1: Type 4B Tag Platform. Digital 2.3 Table 33. */
#define PROTO_TYPE_T4B 0x01U
/* SFGI 15 is RFU, read as 0. Digital 2.3 Req 7.6.2.35. */
#define SFGI_RFU       0x0FU
/* Slot numbers SLOT_MARKER can name. Digital 2.3 Table 38. */
#define SLOT_MIN       2U
#define SLOT_MAX       16U

size_t nfcs_dig_nfcb_req(uint8_t *buf, bool allb, uint8_t ni, bool ext)
{
	if (ni > NFCS_DIG_NFCB_NI_MAX) {
		return 0U;
	}
	buf[0] = NFCS_DIG_NFCB_REQ_CMD;
	buf[1] = NFCS_DIG_NFCB_AFI_ALL;
	buf[2] = ni | (allb ? NFCS_DIG_NFCB_PARAM_ALLB : 0U) | (ext ? NFCS_DIG_NFCB_PARAM_EXT : 0U);
	return NFCS_DIG_NFCB_REQ_LEN;
}

uint8_t nfcs_dig_nfcb_slot_marker(uint8_t slot)
{
	if ((slot < SLOT_MIN) || (slot > SLOT_MAX)) {
		return 0U;
	}
	/* b8 to b5 = slot - 1: 0001b is slot 2, 1111b slot 16 (Table 38). */
	return (uint8_t)(((slot - 1U) << 4) | NFCS_DIG_NFCB_APN_LOW);
}

int nfcs_dig_nfcb_sensb_parse(const uint8_t *rx, size_t len, struct nfcs_dig_nfcb_sensb *out)
{
	const uint8_t *pi;
	uint8_t proto;

	if (((len != NFCS_DIG_NFCB_SENSB_LEN) && (len != NFCS_DIG_NFCB_SENSB_LEN_X)) ||
	    (rx[0] != NFCS_DIG_NFCB_SENSB_RES)) {
		return -EPROTO;
	}
	/* Protocol Info, bytes 10 to 12 or 13 (Tables 28 and 30). */
	pi = &rx[1U + NFCS_DIG_NFCB_NFCID0_LEN + NFCS_DIG_NFCB_APP_LEN];
	proto = pi[1] & 0x0FU;
	if ((proto & PROTO_TYPE_B4) != 0U) {
		return -EPROTO;
	}

	(void)memset(out, 0, sizeof(*out));
	(void)memcpy(out->nfcid0, &rx[1], NFCS_DIG_NFCB_NFCID0_LEN);
	(void)memcpy(out->app_data, &rx[1U + NFCS_DIG_NFCB_NFCID0_LEN], NFCS_DIG_NFCB_APP_LEN);
	out->bit_rates = ((pi[0] & BIT_RATES_RFU) != 0U) ? 0U : pi[0];
	out->fsci = MIN((uint8_t)(pi[1] >> 4), NFCS_DIG_NFCB_FSCI_MAX);
	out->fsc = fsc_of_fsci[out->fsci];
	out->protocol_type = proto & 0x07U;
	out->t4b = (proto & PROTO_TYPE_T4B) != 0U;
	out->tr2_fc = MAX((uint32_t)tr2_of_code[(proto >> 1) & 0x03U],
			  (uint32_t)NFCS_DIG_NFCB_TR2_DEFAULT_FC);
	out->fwi = (uint8_t)(pi[2] >> 4);
	if (out->fwi > NFCS_DIG_NFCB_FWI_MAX) {
		out->fwi = NFCS_DIG_NFCB_FWI_RFU_AS;
	}
	out->adc = (pi[2] >> 2) & 0x03U;
	out->fo = pi[2] & 0x03U;
	out->ext = len == NFCS_DIG_NFCB_SENSB_LEN_X;
	if (out->ext) {
		out->sfgi = (uint8_t)(pi[3] >> 4);
		if (out->sfgi == SFGI_RFU) {
			out->sfgi = 0U;
		}
	}
	return 0;
}

uint32_t nfcs_dig_nfcb_fwt_fc(uint8_t fwi)
{
	return (NFCS_DIG_NFCB_FWT_UNIT_FC << MIN(fwi, NFCS_DIG_NFCB_FWI_MAX)) +
	       NFCS_DIG_NFCB_DFWT_FC;
}

size_t nfcs_dig_nfcb_slpb_req(uint8_t *buf, const uint8_t nfcid0[NFCS_DIG_NFCB_NFCID0_LEN])
{
	buf[0] = NFCS_DIG_NFCB_SLPB_REQ;
	(void)memcpy(&buf[1], nfcid0, NFCS_DIG_NFCB_NFCID0_LEN);
	return NFCS_DIG_NFCB_SLPB_LEN;
}

int nfcs_dig_nfcb_slpb_check(const uint8_t *rx, size_t len)
{
	return ((len == 1U) && (rx[0] == NFCS_DIG_NFCB_SLPB_RES)) ? 0 : -EPROTO;
}

uint8_t nfcs_dig_nfcb_attrib_did(const struct nfcs_dig_nfcb_sensb *res, uint8_t did)
{
	return ((res->fo & NFCS_DIG_NFCB_FO_DID) != 0U) ? did : 0U;
}

size_t nfcs_dig_nfcb_attrib(uint8_t *buf, const struct nfcs_dig_nfcb_sensb *res, uint8_t fsdi,
			    uint8_t did)
{
	if ((fsdi < NFCS_DIG_NFCB_FSDI_MIN) || (fsdi > NFCS_DIG_NFCB_FSCI_MAX) ||
	    (did > NFCS_DIG_NFCB_DID_MAX)) {
		return 0U;
	}
	buf[0] = NFCS_DIG_NFCB_ATTRIB;
	(void)memcpy(&buf[1], res->nfcid0, NFCS_DIG_NFCB_NFCID0_LEN);
	buf[5] = 0x00U;
	buf[6] = fsdi;
	buf[7] = res->protocol_type;
	buf[8] = nfcs_dig_nfcb_attrib_did(res, did);
	return NFCS_DIG_NFCB_ATTRIB_LEN;
}

uint32_t nfcs_dig_nfcb_attrib_fwt_fc(const struct nfcs_dig_nfcb_sensb *res)
{
	if (res->ext) {
		return NFCS_DIG_NFCB_FWT_ACT_FC + NFCS_DIG_NFCB_DFWT_FC;
	}
	return nfcs_dig_nfcb_fwt_fc(res->fwi);
}

uint32_t nfcs_dig_nfcb_after_attrib_fc(const struct nfcs_dig_nfcb_sensb *res)
{
	if (res->ext && (res->sfgi != 0U)) {
		return (NFCS_DIG_NFCB_FWT_UNIT_FC << res->sfgi) +
		       (NFCS_DIG_NFCB_DSFGT_UNIT_FC << res->sfgi);
	}
	return res->tr2_fc;
}

int nfcs_dig_nfcb_attrib_check(const uint8_t *rx, size_t len, uint8_t did, uint8_t *mbli)
{
	if ((len < 1U) || ((rx[0] & 0x0FU) != did)) {
		return -EPROTO;
	}
	*mbli = (uint8_t)(rx[0] >> 4);
	return 0;
}
