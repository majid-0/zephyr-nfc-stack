/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 6.3, 6.6, 9.2.3, 9.3.4, 9.4.4, 9.6.6;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.9
 */

/*
 * The NFC-A poll activities for the Type 2 Tag platform and ISO-DEP devices; the contract of
 * every function is in activity_nfca.h. Symbol numbers in the comments are
 * those of the Activity 2.3 flow charts named there.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include "activity_nfca.h"
#include "digital_isodep.h"
#include "digital_nfca.h"

LOG_MODULE_DECLARE(nfcs_l2_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

/* NFCID1 bytes a cascade level adds when its CLn starts with CT. Digital 2.3 Table 16. */
#define CT_LEVEL_BYTES (NFCS_DIG_NFCA_CLN_LEN - 1U)

/* True for the codes that end an activity at once: the radio, or a cancel. */
static bool is_fatal(int ret)
{
	return (ret == -EIO) || (ret == -ECANCELED);
}

/*
 * Whether a SENS_RES shows bit frame SDD: b5 to b1 of byte 1 are 00000b or
 * have exactly one bit set. Digital 2.3 Table 10; the other codes are RFU.
 */
static bool bit_frame_sdd(const uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN])
{
	uint8_t sdd = sens_res[0] & NFCS_DIG_NFCA_SENS_RES_SDD;

	return (sdd & (sdd - 1U)) == 0U;
}

int nfcs_act_nfca_detect(const struct nfcs_rf *rf, const atomic_t *cancel)
{
	uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN];
	int ret;

	/* Symbol 17: SENS_REQ. Activity 2.3 Req 9.2.3.18. */
	ret = nfcs_dig_nfca_sens_req(rf, cancel, false, sens_res);
	switch (ret) {
	case 0:
		LOG_DBG("detect: SENS_RES %02x %02x", sens_res[0], sens_res[1]);
		break;
	case -EBADMSG:
	case -EPROTO:
		/* Symbol 18: a damaged or not valid answer is a Response all the same (header). */
		LOG_DBG("detect: an answer that is not a valid SENS_RES (%d), found", ret);
		break;
	case -ETIMEDOUT:
		LOG_DBG("detect: nothing answered");
		return -ETIMEDOUT;
	default:
		LOG_DBG("detect: SENS_REQ failed (%d)", ret);
		return ret;
	}

	/* Symbol 19: SLP_REQ, then FOUND_A. Activity 2.3 Req 9.2.3.20. */
	ret = nfcs_dig_nfca_slp_req(rf, cancel);
	if (ret != 0) {
		LOG_DBG("detect: SLP_REQ failed (%d)", ret);
		return ret;
	}

	LOG_DBG("detect: found NFC-A");

	return 0;
}

/*
 * One device, cascade level by cascade level (Symbols 3 to 16). Returns 0 with
 * @p dev filled in, an air error that ends the activity, -EIO or -ECANCELED.
 */
static int resolve_one(const struct nfcs_rf *rf, const atomic_t *cancel,
		       struct nfcs_act_nfca_device *dev)
{
	uint8_t len = 0U;
	uint8_t sel_res = 0U;
	int ret;

	(void)memset(dev, 0, sizeof(*dev));

	for (uint8_t level = 1U; level <= NFCS_DIG_NFCA_LEVELS_MAX; level++) {
		uint8_t cln[NFCS_DIG_NFCA_CLN_LEN] = {0};
		uint8_t bits = 0U;

		/*
		 * Symbols 5 to 13: SEL_PAR 20h, then one more fixed bit per collision
		 * in the CLn, so at most 32 data bits (Digital 2.3 section 6.7.1).
		 * All 32 known also covers a collision first reported in the BCC
		 * (header, step 1).
		 */
		while (true) {
			ret = nfcs_dig_nfca_sdd_req(rf, cancel, level, cln, &bits);
			if (ret != 0) {
				LOG_DBG("resolve: SDD_REQ CL%u failed (%d)", level, ret);
				return ret;
			}
			if (bits == NFCS_DIG_NFCA_CLN_BITS) {
				break;
			}
			/* Symbol 11: the collided bit set to 1 (Req 9.3.4.12). */
			LOG_DBG("resolve: CL%u collision at CLn bit %u, sent as 1 next", level,
				bits);
			cln[bits / 8U] |= (uint8_t)BIT((uint32_t)bits % 8U);
			bits++;
		}

		/* Symbol 14; the SEL_RES is also the check of a CLn whose BCC was not. */
		ret = nfcs_dig_nfca_sel_req(rf, cancel, level, cln, &sel_res);
		if (ret != 0) {
			LOG_DBG("resolve: SEL_REQ CL%u failed (%d)", level, ret);
			return ret;
		}

		/*
		 * Symbol 15. A CT that disagrees with the cascade bit is a CT
		 * inconsistent with the NFCID1 length: a Syntax Error, as Digital
		 * 2.3 Req 6.7.2.8 allows.
		 */
		if (nfcs_dig_nfca_sel_res_complete(sel_res)) {
			if (cln[0] == NFCS_DIG_NFCA_CT) {
				LOG_DBG("resolve: SEL_RES %02x complete but CL%u starts with CT "
					"(Protocol Error)",
					sel_res, level);
				return -EPROTO;
			}
			/* A complete CLn is the NFCID1's last four bytes. */
			(void)memcpy(&dev->nfcid1[len], cln, NFCS_DIG_NFCA_CLN_LEN);
			len += NFCS_DIG_NFCA_CLN_LEN;
			dev->nfcid1_len = len;
			dev->sel_res = sel_res;
			return 0;
		}

		/* Not complete: CLn must start with CT (88h, Digital 2.3 Req 6.7.2.9). */
		if (cln[0] != NFCS_DIG_NFCA_CT) {
			LOG_DBG("resolve: SEL_RES %02x not complete but CL%u starts with %02x "
				"(Protocol Error)",
				sel_res, level, cln[0]);
			return -EPROTO;
		}

		(void)memcpy(&dev->nfcid1[len], &cln[1], CT_LEVEL_BYTES);
		len += CT_LEVEL_BYTES;
	}

	LOG_DBG("resolve: SEL_RES %02x still not complete after CL3 (Protocol Error)", sel_res);

	return -EPROTO;
}

/*
 * The index in @p devs[0..n-1] of a device with the NFCID1 of @p dev (length
 * and bytes), or -1 if none has it (header, step 2).
 */
static int stored_index(const struct nfcs_act_nfca_device *devs, uint8_t n,
			const struct nfcs_act_nfca_device *dev)
{
	for (uint8_t i = 0U; i < n; i++) {
		if ((devs[i].nfcid1_len == dev->nfcid1_len) &&
		    (memcmp(devs[i].nfcid1, dev->nfcid1, dev->nfcid1_len) == 0)) {
			return i;
		}
	}

	return -1;
}

int nfcs_act_nfca_resolve(const struct nfcs_rf *rf, const atomic_t *cancel,
			  struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT],
			  uint8_t *count, bool *complete)
{
	uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN];
	uint8_t n = 0U;
	uint8_t rounds = 0U;
	bool repeat = false;
	bool sens_ok;
	int ret;

	*complete = false;

	/* Symbol 0: ALL_REQ. Activity 2.3 Req 9.3.4.1. */
	ret = nfcs_dig_nfca_sens_req(rf, cancel, true, sens_res);
	sens_ok = ret == 0;
	if (is_fatal(ret)) {
		return ret;
	}
	if (ret == -ETIMEDOUT) {
		/* Symbol 1: no Response, INT_COLL_PEND 0. Req 9.3.4.2. */
		LOG_DBG("resolve: nothing answered ALL_REQ, complete");
		*count = 0U;
		*complete = true;
		return 0;
	}

	/* Symbol 2: CON_ANTICOLL is 1, on to Symbol 4 (Req 9.3.4.3), whatever the answer. */
	LOG_DBG("resolve: ALL_REQ answered (%d)", ret);

	while (true) {
		/* Slot n is free: a resolution that is not stored leaves it so. */
		struct nfcs_act_nfca_device *dev = &devs[n];
		int same;

		ret = resolve_one(rf, cancel, dev);
		if (is_fatal(ret)) {
			return ret;
		}
		if (ret != 0) {
			/* Chosen in the header: an air error ends it, devices so far kept. */
			LOG_DBG("resolve: ended by an air error (%d), %u device(s), device in "
				"progress dropped",
				ret, n);
			break;
		}

		/* The SENS_RES the device answered with, when one was received valid. */
		if (sens_ok) {
			(void)memcpy(dev->sens_res, sens_res, sizeof(dev->sens_res));
		}

		/* Every resolution counts against the limit, stored or not (header, step 2). */
		rounds++;
		LOG_HEXDUMP_DBG(dev->nfcid1, dev->nfcid1_len, "resolve: device NFCID1");

		same = stored_index(devs, n, dev);
		if (same >= 0) {
			/*
			 * Its SLP_REQ, taken as acknowledged (Digital 2.3 Req 6.9.2.1),
			 * did not keep it asleep: not stored again, put to sleep again.
			 */
			repeat = true;
			dev = &devs[same];
			LOG_DBG("resolve: resolution %u is device %d again, not stored, not "
				"complete",
				rounds, same);
		} else {
			/* Symbols 17 and 18. */
			n++;
			LOG_DBG("resolve: device %u, SEL_RES %02x", n - 1U, dev->sel_res);

			/*
			 * Symbol 19 (Req 9.3.4.20): below the limit the poller always
			 * checks for further devices, collision seen or not (header,
			 * step 3).
			 */
			if (rounds >= NFCS_ACT_NFCA_DEVICES_LIMIT) {
				LOG_DBG("resolve: limit of %u resolutions reached, not complete, "
					"last device left selected",
					NFCS_ACT_NFCA_DEVICES_LIMIT);
				break;
			}
		}

		/* Symbol 20, also for a device seen again. */
		ret = nfcs_act_nfca_sleep(rf, cancel, dev);
		if (ret != 0) {
			return ret;
		}

		if (rounds >= NFCS_ACT_NFCA_DEVICES_LIMIT) {
			LOG_DBG("resolve: limit of %u resolutions reached, not complete, every "
				"device asleep",
				NFCS_ACT_NFCA_DEVICES_LIMIT);
			break;
		}

		/* Symbol 21. */
		ret = nfcs_dig_nfca_sens_req(rf, cancel, false, sens_res);
		sens_ok = ret == 0;
		if (is_fatal(ret)) {
			return ret;
		}

		/*
		 * Symbol 22: no Response, INT_COLL_PEND 0 (Req 9.3.4.23); complete
		 * unless a device was seen again (header, step 2).
		 */
		if (ret == -ETIMEDOUT) {
			*complete = !repeat;
			LOG_DBG("resolve: nothing answered SENS_REQ, %u device(s), %s", n,
				repeat ? "not complete (a device seen again)" : "complete");
			break;
		}

		/* Symbols 3 and 23: a Valid SENS_RES without bit frame SDD (Reqs 9.3.4.4, .24). */
		if ((ret == 0) && !bit_frame_sdd(sens_res)) {
			LOG_DBG("resolve: SENS_RES %02x %02x shows no bit frame SDD, %u device(s)",
				sens_res[0], sens_res[1], n);
			break;
		}

		/* Symbol 3 to Symbol 4: something answered, the next device. */
		LOG_DBG("resolve: SENS_REQ answered (%d), next device", ret);
	}

	*count = n;

	return 0;
}

int nfcs_act_nfca_activate(const struct nfcs_rf *rf, const atomic_t *cancel,
			   struct nfcs_act_nfca_device *dev)
{
	uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN];
	uint8_t levels;
	uint8_t sel_res = 0U;
	int ret;

	/* Symbol 0: a device not asleep was activated by Collision Resolution. */
	if (!dev->asleep) {
		LOG_DBG("activate: device active already, no frame");
		return 0;
	}

	/* Symbol 4: sizes 4, 7 and 10 bytes take 1, 2 and 3 levels. Digital 2.3 Table 10. */
	switch (dev->nfcid1_len) {
	case 4U:
		levels = 1U;
		break;
	case 7U:
		levels = 2U;
		break;
	case 10U:
		levels = 3U;
		break;
	default:
		LOG_DBG("activate: NFCID1 of %u bytes, not 4, 7 or 10", dev->nfcid1_len);
		return -EINVAL;
	}

	/* Symbol 3: ALL_REQ; a damaged or odd SENS_RES still means it answered. */
	ret = nfcs_dig_nfca_sens_req(rf, cancel, true, sens_res);
	if ((ret != 0) && (ret != -EBADMSG) && (ret != -EPROTO)) {
		LOG_DBG("activate: ALL_REQ failed (%d)", ret);
		return ret;
	}

	/* Symbols 5 to 10: one SEL_REQ per level, from the stored NFCID1. */
	for (uint8_t level = 1U; level <= levels; level++) {
		const uint8_t *id = &dev->nfcid1[CT_LEVEL_BYTES * (level - 1U)];
		uint8_t cln[NFCS_DIG_NFCA_CLN_LEN];

		if (level < levels) {
			cln[0] = NFCS_DIG_NFCA_CT;
			(void)memcpy(&cln[1], id, CT_LEVEL_BYTES);
		} else {
			(void)memcpy(cln, id, NFCS_DIG_NFCA_CLN_LEN);
		}

		ret = nfcs_dig_nfca_sel_req(rf, cancel, level, cln, &sel_res);
		if (ret != 0) {
			LOG_DBG("activate: SEL_REQ CL%u failed (%d)", level, ret);
			return ret;
		}

		if ((level < levels) && nfcs_dig_nfca_sel_res_complete(sel_res)) {
			LOG_DBG("activate: SEL_RES %02x complete at CL%u of %u (Protocol Error)",
				sel_res, level, levels);
			return -EPROTO;
		}
	}

	/* The platform the device was kept for: Type 2, else ISO-DEP. */
	if (nfcs_dig_nfca_sel_res_t2t(dev->sel_res)) {
		if (!nfcs_dig_nfca_sel_res_t2t(sel_res)) {
			LOG_DBG("activate: SEL_RES %02x is not Type 2 (Protocol Error)", sel_res);
			return -EPROTO;
		}
	} else if (!nfcs_dig_isodep_sel_res(sel_res)) {
		LOG_DBG("activate: SEL_RES %02x is not ISO-DEP (Protocol Error)", sel_res);
		return -EPROTO;
	} else {
		/* ISO-DEP as kept. */
	}

	dev->sel_res = sel_res;
	dev->asleep = false;
	LOG_DBG("activate: device woken and selected");

	return 0;
}

int nfcs_act_nfca_sleep(const struct nfcs_rf *rf, const atomic_t *cancel,
			struct nfcs_act_nfca_device *dev)
{
	int ret;

	/* Activity 2.3 Req 9.6.6.1, and Symbol 20 of Collision Resolution (Req 9.3.4.21). */
	ret = nfcs_dig_nfca_slp_req(rf, cancel);
	if (ret != 0) {
		LOG_DBG("sleep: SLP_REQ failed (%d)", ret);
		return ret;
	}

	/* Activity 2.3 Reqs 9.6.6.2 and 9.3.4.21: INT_NFCIDX_SLEEP. */
	dev->asleep = true;
	LOG_DBG("sleep: device put to sleep");

	return 0;
}
