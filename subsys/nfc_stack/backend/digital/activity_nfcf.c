/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2.3, 9.3.6; NFC Forum Digital
 *          Protocol 2.3 (2021-08-03) sections 3.1 (bit duration), 8.6, 8.7.1, 8.7.2 and
 *          Appendix B.4
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>

#include "activity_nfcf.h"
#include "activity_wait.h"
#include "digital_nfcf.h"

LOG_MODULE_REGISTER(nfc_stack_poll_f, CONFIG_NFC_STACK_POLL_F_LOG_LEVEL);

/* The carrier, 13.56 MHz (Digital 2.3, definition of Technology and of fC). */
#define FC_HZ 13560000U

/* 1 bd = 128 / (fc x D): 64/fc at D = 2, 32/fc at D = 4 (Digital 2.3 section 3.1). */
#define BD_FC_212 64U
#define BD_FC_424 32U

/* Room for the longest SENSF_RES, LEN and RD included (Table 45). */
#define RX_MAX NFCS_DIG_NFCF_RES_LEN_RD

static uint32_t bd_fc(enum nfcs_bitrate rate)
{
	return (rate == NFCS_BITRATE_424) ? BD_FC_424 : BD_FC_212;
}

int nfcs_act_nfcf_mode(const struct nfcs_rf *rf, enum nfcs_bitrate rate)
{
	if ((rate != NFCS_BITRATE_212) && (rate != NFCS_BITRATE_424)) {
		return -EINVAL;
	}
	return nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_F, rate, rate);
}

/*
 * One SENSF_REQ. Returns 0 with *valid for an answer (decoded into *res when
 * valid), -ETIMEDOUT for none, or the radio's error. Returns only once the
 * last slot and FDTF,PP,MIN have passed (Digital 2.3 Req 8.7.2.1).
 */
static int sensf_sc(const struct nfcs_rf *rf, enum nfcs_bitrate rate, uint16_t sc, uint8_t rc,
		    uint8_t tsn, struct nfcs_dig_nfcf_sensf *res, bool *valid)
{
	uint8_t tx[NFCS_DIG_NFCF_REQ_LEN];
	uint8_t rx[RX_MAX];
	uint32_t bd = bd_fc(rate);
	/* Slot 0 starts TDELAY after the request; TSN + 1 slots, then FDTF,PP,MIN. */
	uint32_t window_fc = NFCS_DIG_NFCF_TDELAY_FC +
			     ((uint32_t)tsn + 1U) * NFCS_DIG_NFCF_TSLOT_FC +
			     NFCS_ACT_NFCF_TR0_PP_FC + NFCS_DIG_NFCF_TR1_BD * bd;
	struct nfcs_rf_frame f = {
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = tx,
		.tx_bits = NFCS_DIG_NFCF_REQ_LEN * 8U,
		.fwt_fc = nfcs_dig_nfcf_sensf_fwt_fc(tsn, bd),
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	k_timepoint_t end;
	int ret;

	if (nfcs_dig_nfcf_req(tx, sc, rc, tsn) == 0U) {
		return -EINVAL;
	}
	end = sys_timepoint_calc(K_USEC(DIV_ROUND_UP((uint64_t)window_fc * USEC_PER_SEC, FC_HZ)));
	ret = nfcs_rf_transceive(rf, &f);
	if ((ret == 0) || (ret == -ETIMEDOUT) || (ret == -EBADMSG) || (ret == -EMSGSIZE)) {
		/* The rest of the slots; an abort of the radio ends it with -ECANCELED. */
		int w = nfcs_act_wait_until(rf, end);

		if (w != 0) {
			return w;
		}
	}

	*valid = false;
	if ((ret == -EBADMSG) || (ret == -EMSGSIZE)) {
		LOG_DBG("SENSF_RES damaged (%d)", ret);
		return 0;
	}
	if (ret != 0) {
		return ret;
	}
	if (((f.rx_bits % 8U) != 0U) ||
	    (nfcs_dig_nfcf_sensf_parse(rx, f.rx_bits / 8U, rc, res) != 0)) {
		LOG_DBG("SENSF_RES of %zu bits not valid", f.rx_bits);
		return 0;
	}
	*valid = true;
	return 0;
}

static int sensf(const struct nfcs_rf *rf, enum nfcs_bitrate rate, uint8_t rc, uint8_t tsn,
		 struct nfcs_dig_nfcf_sensf *res, bool *valid)
{
	return sensf_sc(rf, rate, NFCS_DIG_NFCF_SC_ALL, rc, tsn, res, valid);
}

int nfcs_act_nfcf_poll(const struct nfcs_rf *rf, enum nfcs_bitrate rate, uint16_t sc, uint8_t rc,
		       uint8_t tsn, struct nfcs_dig_nfcf_sensf *res, bool *valid)
{
	int ret;

	*valid = false;
	ret = sensf_sc(rf, rate, sc, rc, tsn, res, valid);

	return (ret == -ETIMEDOUT) ? 0 : ret;
}

int nfcs_act_nfcf_detect(const struct nfcs_rf *rf, enum nfcs_bitrate rate,
			 struct nfcs_dig_nfcf_sensf *gre, size_t *n_gre, bool *found)
{
	bool valid;
	int ret;

	*n_gre = 0U;
	*found = false;
	ret = sensf(rf, rate, NFCS_DIG_NFCF_RC_NONE, NFCS_DIG_NFCF_TSN_4, &gre[0], &valid);
	if (ret == -ETIMEDOUT) {
		return 0;
	}
	if (ret != 0) {
		return ret;
	}
	*found = true;
	*n_gre = valid ? 1U : 0U;
	return 0;
}

static bool stored(const struct nfcs_dig_nfcf_sensf *devs, size_t count,
		   const struct nfcs_dig_nfcf_sensf *res)
{
	for (size_t i = 0U; i < count; i++) {
		if (memcmp(devs[i].nfcid2, res->nfcid2, NFCS_DIG_NFCF_NFCID2_LEN) == 0) {
			return true;
		}
	}
	return false;
}

static void store(struct nfcs_dig_nfcf_sensf *devs, size_t max, size_t *count,
		  const struct nfcs_dig_nfcf_sensf *res)
{
	if ((*count < max) && !stored(devs, *count, res)) {
		devs[*count] = *res;
		(*count)++;
	}
}

int nfcs_act_nfcf_resolve(const struct nfcs_rf *rf, enum nfcs_bitrate rate, uint8_t limit,
			  const struct nfcs_dig_nfcf_sensf *gre, size_t n_gre,
			  struct nfcs_dig_nfcf_sensf *devs, size_t max, size_t *count,
			  bool *coll_pend)
{
	struct nfcs_dig_nfcf_sensf res;
	bool valid;
	int ret;

	/* Symbols 0 and 1. */
	*count = 0U;
	*coll_pend = false;
	for (size_t i = 0U; i < n_gre; i++) {
		store(devs, max, count, &gre[i]);
	}

	/* Symbol 2. */
	if (*count >= limit) {
		return 0;
	}

	/* Symbols 3 and 4. */
	ret = sensf(rf, rate, NFCS_DIG_NFCF_RC_NONE, NFCS_DIG_NFCF_TSN_16, &res, &valid);
	if (ret == -ETIMEDOUT) {
		return 0;
	}
	if (ret != 0) {
		return ret;
	}
	if (!valid) {
		*coll_pend = true;
		return 0;
	}
	store(devs, max, count, &res);

	/* Symbols 5 to 7. */
	if (!res.nfc_dep) {
		return 0;
	}
	ret = sensf(rf, rate, NFCS_DIG_NFCF_RC_SC, NFCS_DIG_NFCF_TSN_16, &res, &valid);
	if (ret == -ETIMEDOUT) {
		return 0;
	}
	if (ret != 0) {
		return ret;
	}
	if (!valid) {
		*coll_pend = true;
		return 0;
	}
	store(devs, max, count, &res);
	return 0;
}
