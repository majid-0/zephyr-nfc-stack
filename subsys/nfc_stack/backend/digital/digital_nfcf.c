/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.4, 8.6 (Tables 42 to 46),
 *          8.7.1 and Appendix B.4 (Table 111)
 */

#include <errno.h>
#include <string.h>

#include "digital_nfcf.h"

size_t nfcs_dig_nfcf_req(uint8_t *buf, uint16_t sc, uint8_t rc, uint8_t tsn)
{
	if ((rc > NFCS_DIG_NFCF_RC_ADV) || ((tsn != 0x00U) && (tsn != 0x01U) && (tsn != 0x03U) &&
					    (tsn != 0x07U) && (tsn != 0x0FU))) {
		return 0U;
	}
	buf[0] = NFCS_DIG_NFCF_REQ_LEN;
	buf[1] = NFCS_DIG_NFCF_SENSF_REQ;
	buf[2] = (uint8_t)(sc >> 8);
	buf[3] = (uint8_t)sc;
	buf[4] = rc;
	buf[5] = tsn;
	return NFCS_DIG_NFCF_REQ_LEN;
}

int nfcs_dig_nfcf_sensf_parse(const uint8_t *rx, size_t len, uint8_t rc,
			      struct nfcs_dig_nfcf_sensf *out)
{
	if (((len != NFCS_DIG_NFCF_RES_LEN) && (len != NFCS_DIG_NFCF_RES_LEN_RD)) ||
	    (rx[0] != len) || (rx[1] != NFCS_DIG_NFCF_SENSF_RES)) {
		return -EPROTO;
	}
	if ((len == NFCS_DIG_NFCF_RES_LEN_RD) && (rc == NFCS_DIG_NFCF_RC_NONE)) {
		return -EPROTO;
	}
	(void)memset(out, 0, sizeof(*out));
	(void)memcpy(out->nfcid2, &rx[2], NFCS_DIG_NFCF_NFCID2_LEN);
	(void)memcpy(out->pad, &rx[2U + NFCS_DIG_NFCF_NFCID2_LEN], sizeof(out->pad));
	out->has_rd = len == NFCS_DIG_NFCF_RES_LEN_RD;
	if (out->has_rd) {
		out->rd[0] = rx[NFCS_DIG_NFCF_RES_LEN];
		out->rd[1] = rx[NFCS_DIG_NFCF_RES_LEN + 1U];
	}
	out->nfc_dep = (rx[2] == NFCS_DIG_NFCF_NFCDEP_ID0) && (rx[3] == NFCS_DIG_NFCF_NFCDEP_ID1);
	return 0;
}

uint32_t nfcs_dig_nfcf_sensf_fwt_fc(uint8_t tsn, uint32_t bd_fc)
{
	return NFCS_DIG_NFCF_TDELAY_FC + (uint32_t)tsn * NFCS_DIG_NFCF_TSLOT_FC +
	       NFCS_DIG_NFCF_TR1_BD * bd_fc;
}
