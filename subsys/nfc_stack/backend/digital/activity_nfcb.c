/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2.3, 9.3.5 (Figure 9,
 *          Requirements 30); NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.6 (fC,
 *          the 13.56 MHz carrier of section 4 Technology), 7.4, 7.9, 15.6, Appendix B.3;
 *          ISO/IEC 14443-3:2018 clause 7.6
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>

#include "activity_nfcb.h"
#include "activity_wait.h"
#include "digital_nfcb.h"

LOG_MODULE_REGISTER(nfcs_l2_poll_b, CONFIG_NFC_STACK_POLL_B_LOG_LEVEL);

/* The carrier, 13.56 MHz (Digital 2.3, definition of Technology and of fC). */
#define FC_HZ 13560000U

/* Largest answer read: an extended SENSB_RES; ATTRIB answers are read into the same room. */
#define RX_MAX 16U

static uint32_t fc_to_us(uint32_t fc)
{
	return (uint32_t)DIV_ROUND_UP((uint64_t)fc * USEC_PER_SEC, FC_HZ);
}

void nfcs_act_nfcb_pace_init(struct nfcs_act_nfcb_pace *pace)
{
	pace->next = sys_timepoint_calc(K_NO_WAIT);
}

/* The pacing wait; an abort of the radio ends it with -ECANCELED. */
static int pace_wait(const struct nfcs_rf *rf, const struct nfcs_act_nfcb_pace *pace)
{
	return nfcs_act_wait_until(rf, pace->next);
}

static void pace_after(struct nfcs_act_nfcb_pace *pace, uint32_t us)
{
	pace->next = sys_timepoint_calc(K_USEC(us));
}

int nfcs_act_nfcb_mode(const struct nfcs_rf *rf)
{
	return nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_B, NFCS_BITRATE_106,
				NFCS_BITRATE_106);
}

/*
 * One frame with CRC_B both ways, after the pacing. A partial last byte is a
 * damaged answer: NFC-B frames are whole characters (Digital 2.3 Req
 * 7.3.1.2).
 */
static int frame(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, const uint8_t *tx,
		 size_t tx_len, uint8_t *rx, uint32_t fwt_fc, size_t *rx_len)
{
	struct nfcs_rf_frame f = {
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = tx,
		.tx_bits = tx_len * 8U,
		.fwt_fc = fwt_fc,
		.rx = rx,
		.rx_cap = RX_MAX,
	};
	int ret;

	*rx_len = 0U;
	ret = pace_wait(rf, pace);
	if (ret != 0) {
		return ret;
	}
	ret = nfcs_rf_transceive(rf, &f);
	if ((ret == 0) && ((f.rx_bits % 8U) != 0U)) {
		ret = -EBADMSG;
	}
	*rx_len = f.rx_bits / 8U;
	return ret;
}

/*
 * ALLB_REQ, SENSB_REQ or SLOT_MARKER and its SENSB_RES, into @p dev (decoded
 * and as received). Returns 0 with *valid set when something answered,
 * -ETIMEDOUT for nothing, or the radio's error. FDTB,PP,MIN runs from here
 * (Reqs 7.9.2.1, 7.9.2.3).
 */
static int probe(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, const uint8_t *tx,
		 size_t tx_len, bool ext, struct nfcs_act_nfcb_dev *dev, bool *valid)
{
	struct nfcs_dig_nfcb_sensb *res = &dev->res;
	uint8_t rx[RX_MAX];
	size_t len = 0U;
	int ret;

	ret = frame(rf, pace, tx, tx_len, rx, NFCS_DIG_NFCB_FWT_SENSB_FC, &len);
	pace_after(pace, NFCS_DIG_NFCB_FDT_PP_US);
	*valid = false;
	if ((ret == -EBADMSG) || (ret == -EMSGSIZE)) {
		LOG_DBG("SENSB_RES damaged (%d): taken as a collision", ret);
		return 0;
	}
	if (ret != 0) {
		return ret;
	}
	if (nfcs_dig_nfcb_sensb_parse(rx, len, res) != 0) {
		LOG_DBG("SENSB_RES of %zu bytes not valid: taken as a collision", len);
		return 0;
	}
	/* SFGT applies only when the poller set b5 (Digital 2.3 Req 15.8.3.3). */
	if (!ext) {
		res->ext = false;
		res->sfgi = 0U;
	}
	/* Byte 2 on: a Valid SENSB_RES is 12 or 13 bytes (nfcs_dig_nfcb_sensb_parse()). */
	dev->sensb_res_len = (uint8_t)MIN(len - 1U, sizeof(dev->sensb_res));
	(void)memcpy(dev->sensb_res, &rx[1], dev->sensb_res_len);
	dev->asleep = false;
	*valid = true;
	return 0;
}

static int request(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, bool allb, uint8_t ni,
		   bool ext, struct nfcs_act_nfcb_dev *dev, bool *valid)
{
	uint8_t tx[NFCS_DIG_NFCB_REQ_LEN];

	(void)nfcs_dig_nfcb_req(tx, allb, ni, ext);
	return probe(rf, pace, tx, sizeof(tx), ext, dev, valid);
}

int nfcs_act_nfcb_detect(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, bool ext,
			 bool *found)
{
	struct nfcs_act_nfcb_dev dev;
	bool valid;
	int ret;

	ret = request(rf, pace, false, 0U, ext, &dev, &valid);
	*found = ret == 0;
	return (ret == -ETIMEDOUT) ? 0 : ret;
}

int nfcs_act_nfcb_sleep(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace,
			struct nfcs_act_nfcb_dev *dev)
{
	uint8_t tx[NFCS_DIG_NFCB_SLPB_LEN];
	uint8_t rx[RX_MAX];
	size_t len = 0U;
	int ret;

	(void)nfcs_dig_nfcb_slpb_req(tx, dev->res.nfcid0);
	ret = frame(rf, pace, tx, sizeof(tx), rx, nfcs_dig_nfcb_fwt_fc(dev->res.fwi), &len);
	if (ret == 0) {
		pace_after(pace, fc_to_us(dev->res.tr2_fc));
		ret = nfcs_dig_nfcb_slpb_check(rx, len);
	}
	dev->asleep = ret == 0;
	return ret;
}

static bool known(const struct nfcs_act_nfcb_dev *devs, size_t count,
		  const struct nfcs_dig_nfcb_sensb *res)
{
	for (size_t i = 0U; i < count; i++) {
		if (memcmp(devs[i].res.nfcid0, res->nfcid0, NFCS_DIG_NFCB_NFCID0_LEN) == 0) {
			return true;
		}
	}
	return false;
}

/*
 * The SLPB_REQ of Symbols 10 and 22. A device that does not answer it is
 * left as it is (INT_NFCIDX_SLEEP stays 0b); only the radio's own errors
 * end the activity.
 */
static int put_to_sleep(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace,
			struct nfcs_act_nfcb_dev *dev)
{
	int ret = nfcs_act_nfcb_sleep(rf, pace, dev);

	if ((ret == -ETIMEDOUT) || (ret == -EBADMSG) || (ret == -EMSGSIZE) || (ret == -EPROTO)) {
		LOG_DBG("SLPB_REQ not answered (%d)", ret);
		return 0;
	}
	return ret;
}

int nfcs_act_nfcb_resolve(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, bool ext,
			  uint8_t limit, struct nfcs_act_nfcb_dev *devs, size_t max, size_t *count,
			  bool *coll_pend)
{
	struct nfcs_act_nfcb_dev cur;
	size_t lim = MIN((size_t)limit, max);
	uint8_t ni = 0U;
	bool answered;
	bool valid;
	int ret;

	*count = 0U;
	*coll_pend = false;

	/* Symbols 0 to 4. */
	ret = request(rf, pace, true, 0U, ext, &cur, &valid);
	if (ret == -ETIMEDOUT) {
		return 0;
	}
	if (ret != 0) {
		return ret;
	}
	if (!valid && (lim == 0U)) {
		*coll_pend = true;
		return 0;
	}
	answered = true;

	/* One round per pass: the answer of slot 1 is in hand (answered, valid, cur). */
	for (;;) {
		uint8_t slots = nfcs_dig_nfcb_slots(ni);
		size_t current = 0U;

		/* Symbol 5. */
		*coll_pend = false;
		for (uint8_t slot = 1U; slot <= slots; slot++) {
			if (slot > 1U) {
				/* Symbol 25. */
				uint8_t apn = nfcs_dig_nfcb_slot_marker(slot);

				ret = probe(rf, pace, &apn, 1U, ext, &cur, &valid);
				if ((ret != 0) && (ret != -ETIMEDOUT)) {
					return ret;
				}
				answered = ret == 0;
			}
			/* Symbols 6 to 8. */
			if (!answered) {
				continue;
			}
			if (!valid) {
				*coll_pend = true;
				continue;
			}
			if (known(devs, *count, &cur.res)) {
				LOG_DBG("NFCID0 resolved twice: not stored again");
				continue;
			}
			/* Symbols 9 and 10. */
			if (current > 0U) {
				ret = put_to_sleep(rf, pace, &devs[*count - 1U]);
				if (ret != 0) {
					return ret;
				}
			}
			/* Symbols 11 and 12; a full array ends the activity as the limit does. */
			if (*count >= max) {
				return 0;
			}
			devs[*count] = cur;
			(*count)++;
			current++;
			/* Symbol 13. */
			if ((*count >= lim) || (slots == 1U)) {
				return 0;
			}
		}

		/* Symbols 16 to 20. */
		if (!*coll_pend) {
			return 0;
		}
		if (current == 0U) {
			if (ni == NFCS_DIG_NFCB_NI_MAX) {
				return 0;
			}
			ni++;
		} else if (*count >= lim) {
			return 0;
		} else {
			/* A slot that answered, below the limit: go on. */
		}

		/* Symbols 21 to 23. */
		if (current > 0U) {
			ret = put_to_sleep(rf, pace, &devs[*count - 1U]);
			if (ret != 0) {
				return ret;
			}
		}
		ret = request(rf, pace, false, ni, ext, &cur, &valid);
		if ((ret != 0) && (ret != -ETIMEDOUT)) {
			return ret;
		}
		answered = ret == 0;
	}
}

int nfcs_act_nfcb_wake(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, bool ext)
{
	struct nfcs_act_nfcb_dev unused;
	bool valid;
	int ret;

	/* Activity 2.3 section 9.4.5, Symbols 1 and 2: the Response, if any, is not used. */
	ret = request(rf, pace, true, 0U, ext, &unused, &valid);

	return (ret == -ETIMEDOUT) ? 0 : ret;
}

int nfcs_act_nfcb_activate(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace,
			   const struct nfcs_act_nfcb_dev *dev, uint8_t fsdi, uint8_t did,
			   struct nfcs_act_nfcb_active *out)
{
	uint8_t tx[NFCS_DIG_NFCB_ATTRIB_LEN];
	uint8_t rx[RX_MAX];
	size_t len = 0U;
	uint8_t sent_did;
	int ret;

	if (!dev->res.t4b) {
		return -ENOTSUP;
	}
	if (nfcs_dig_nfcb_attrib(tx, &dev->res, fsdi, did) == 0U) {
		return -EINVAL;
	}
	sent_did = tx[NFCS_DIG_NFCB_ATTRIB_LEN - 1U];

	if (dev->asleep) {
		ret = nfcs_act_nfcb_wake(rf, pace, dev->res.ext);
		if (ret != 0) {
			return ret;
		}
	}

	ret = frame(rf, pace, tx, sizeof(tx), rx, nfcs_dig_nfcb_attrib_fwt_fc(&dev->res), &len);
	if (ret != 0) {
		return ret;
	}
	ret = nfcs_dig_nfcb_attrib_check(rx, len, sent_did, &out->mbli);
	if (ret != 0) {
		return ret;
	}
	out->res_len = (uint8_t)MIN(len, sizeof(out->res));
	(void)memcpy(out->res, rx, out->res_len);
	out->did = sent_did;
	out->fsc = dev->res.fsc;
	out->fwt_fc = nfcs_dig_nfcb_fwt_fc(dev->res.fwi);
	out->guard_fc = nfcs_dig_nfcb_after_attrib_fc(&dev->res);
	pace_after(pace, fc_to_us(out->guard_fc));
	return 0;
}
