/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.13 (NFC-A listen at 106 kbit/s),
 *          8.13.5 and 8.13.6 (parity on or off), 8.13.7 and 8.13.14.57 (frame delay), 8.13.8
 *          (collision resolution), 8.13.14.72 and 8.13.14.73 (SENSRES, SELRES);
 *          NFC Forum NCI 2.0, section 6.1.8 (Table 33)
 */

/*
 * The NFCT peripheral behind <nfc_stack/rf.h>: listen, NFC-A, 106 kbit/s
 * both ways, nothing else.
 *
 * What it advertises:
 * - listen tier NFCS_TIER_RF for NFC-A: whole bytes with or without CRC_A,
 *   and short frames of 1 to 7 bits (a 4-bit ACK or NACK), which the frame
 *   assembler sends without a parity bit (section 8.13.5);
 * - NFCS_RF_FEAT_DIRECT_CLAIM;
 * - NFCS_RF_FEAT_LISTEN_AUTO_SDD: collision resolution in the peripheral
 *   (section 8.13.8);
 * - NFCS_RF_FEAT_FIELD_INFO: FIELDDETECTED and FIELDLOST;
 * - NFCS_RF_FEAT_LISTEN_AUTO_SLEEP: SLP_REQ after selection is handled by
 *   the chip layer, which puts the listener to sleep; with caller parity
 *   too, when its parity bits and CRC_A are valid;
 * - NFCS_RF_FEAT_LISTEN_CALLER_PARITY, at the listen RF tier of NFC-A, the
 *   one mode there is (106 kbit/s both ways): from selection on, frames go
 *   both ways with the caller's parity bits and no CRC_A, the chip layer
 *   packing each byte and its parity bit as 9 data bits of the peripheral,
 *   whose parity can only be switched on or off (sections 8.13.5, 8.13.6;
 *   nfct_listen_start_opts()). A 4-bit answer goes as a short frame without
 *   a parity bit. Such a frame is at most NFCT_RAW_MAX_FRAME (228) bytes
 *   either way, NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY, below the
 *   NFCT_MAX_FRAME (255) of NFCS_RF_LIMIT_MAX_FRAME, which holds for the
 *   frames with standard parity: a longer answer is
 *   -EMSGSIZE from listen_send, a longer frame received -EMSGSIZE from
 *   listen_wait. The answer starts on the NFC-A bit grid as every answer
 *   does (WindowGrid, section 8.13.7);
 * - NFCID1 of 4, 7 or 10 bytes;
 * - NFCS_RF_LIMIT_REPLY_US from FRAMEDELAYMAX (NFCT_REPLY_US).
 *
 * Not NFCS_RF_FEAT_LISTEN_EXACT_A: SENSRES and SELRES hold only the fields
 * NCI 2.0 Table 33 lets a host set. Bit b6 of SENS_RES byte 1 (RFU5),
 * b8-b5 of byte 2 (RFU74) and every SEL_RES bit but b7-b6 "shall be 0"
 * (sections 8.13.14.72, 8.13.14.73); the cascade bit is the peripheral's.
 * Such an identity is -ENOTSUP, except SEL_RES bits 0, 3 and 4 with the
 * driver's CONFIG_NFC_STACK_NFCT_SELRES_RFU (a departure). No poll, no LPCD.
 *
 * Abort, a departure from rf_provider.h: after -ECANCELED the listener stays
 * selected with its receiver armed, as before the call, instead of closing
 * it. The peripheral has no task that closes the receiver in ACTIVE_A
 * (section 8.13.14, the task list); GOIDLE, GOSLEEP, SENSE and DISABLE all
 * leave the selection, which the radio's record still holds. A frame that
 * arrives meanwhile is kept and delivered by the next listen_wait once the
 * abort is cleared; listen_send then judges its reply time. The frame of a
 * cancelled listen_send still waits (rf.h), its transmission stopped.
 *
 * Bounds: claim, release, set_mode, reset and chip_reset each disable the
 * peripheral and wait at most 1 ms for NFCTAGSTATE to read Disabled.
 * chip_reset has one step, the same as reset: the peripheral has no reset of
 * its own, and TASKS_DISABLE with every event, status and interrupt cleared
 * is the cleanest state software can put it in.
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/nfct.h>
#include <nfc_stack/rf.h>

#include "power.h"
#include "rf_provider.h"

LOG_MODULE_REGISTER(nfcs_l1_nfct, CONFIG_NFC_STACK_RF_LOG_LEVEL);

struct rf_nfct_config {
	const struct device *dev;
};

struct rf_nfct_data {
	/* A runtime PM reference is held. */
	bool pm_held;
	bool mode_set;
};

static const struct device *dev_of(const struct nfcs_rf *rf)
{
	return ((const struct rf_nfct_config *)rf->config)->dev;
}

static struct rf_nfct_data *data_of(const struct nfcs_rf *rf)
{
	return rf->data;
}

static bool rf_nfct_aborted(const void *ctx)
{
	return nfcs_rf_abort_pending(ctx);
}

/* Take the runtime PM reference, unless the record says one is held. 0 or -EIO. */
static int pm_get(const struct nfcs_rf *rf)
{
	struct rf_nfct_data *data = data_of(rf);
	int ret;

	if (data->pm_held) {
		return 0;
	}
	ret = nfcs_power_get(dev_of(rf));
	if (ret != 0) {
		LOG_DBG("power get: %d", ret);
		return -EIO;
	}
	data->pm_held = true;
	return 0;
}

/*
 * Give the reference back, synchronously: the claim spans the whole listen, so its release is the
 * end of the stack's session, the peripheral disabled when the stop returns. The record after a
 * put that returned: given back on 0; on -EALREADY someone else gave the reference back, so none
 * is counted for the radio now; on another failure the reference stays counted, as Zephyr keeps
 * the count after a failed suspend, and is kept, for the next release. 0 or -EIO.
 */
static int pm_put_now(const struct nfcs_rf *rf)
{
	struct rf_nfct_data *data = data_of(rf);
	int ret;

	if (!data->pm_held) {
		return 0;
	}
	ret = nfcs_power_put_now(dev_of(rf));
	if ((ret == 0) || (ret == -EALREADY)) {
		data->pm_held = false;
	}
	if (ret != 0) {
		LOG_DBG("power put: %d", ret);
		return -EIO;
	}
	return 0;
}

/* The runtime PM reference is taken before the peripheral opens, given back after it closes. */
static int rf_nfct_claim(const struct nfcs_rf *rf)
{
	int ret;

	data_of(rf)->mode_set = false;
	ret = pm_get(rf);
	if (ret != 0) {
		return ret;
	}
	ret = nfct_open(dev_of(rf), rf_nfct_aborted, rf);
	if (ret != 0) {
		LOG_DBG("claim: open %d", ret);
		(void)pm_put_now(rf);
	}
	return ret;
}

static int rf_nfct_release(const struct nfcs_rf *rf)
{
	int ret = nfct_close(dev_of(rf));

	data_of(rf)->mode_set = false;
	/* Not open and no reference held: nothing was claimed. */
	if ((ret == -EALREADY) && !data_of(rf)->pm_held) {
		return 0;
	}
	if (pm_put_now(rf) != 0) {
		return -EIO;
	}
	return (ret == -EALREADY) ? 0 : ret;
}

static int rf_nfct_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
			    enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate)
{
	struct rf_nfct_data *data = data_of(rf);
	int ret;

	/* The table admits listen NFC-A at 106 kbit/s only: the one mode there is. */
	ARG_UNUSED(role);
	ARG_UNUSED(tech);
	ARG_UNUSED(tx_rate);
	ARG_UNUSED(rx_rate);
	if (data->mode_set) {
		return 0;
	}
	ret = nfct_reset(dev_of(rf));
	data->mode_set = (ret == 0);
	return ret;
}

static int rf_nfct_reset(const struct nfcs_rf *rf)
{
	data_of(rf)->mode_set = false;
	return nfct_reset(dev_of(rf));
}

static int rf_nfct_listen_start_a(const struct nfcs_rf *rf, const struct nfcs_listen_a *id,
				  uint32_t flags)
{
	struct nfct_id nid = {
		.sens_res = {id->sens_res[0], id->sens_res[1]},
		.sel_res = id->sel_res,
		.nfcid1_len = id->nfcid1_len,
	};
	int ret;

	(void)memcpy(nid.nfcid1, id->nfcid1, id->nfcid1_len);
	ret = nfct_check_id(&nid);
	if (ret != 0) {
		LOG_DBG("identity not presentable: SENS_RES %02x %02x, SEL_RES %02x",
			id->sens_res[0], id->sens_res[1], id->sel_res);
		return -ENOTSUP;
	}
	/* The dispatch passes NFCS_RF_CALLER_PARITY only with the feature, at 106 kbit/s. */
	return nfct_listen_start_opts(
		dev_of(rf), &nid,
		((flags & NFCS_RF_CALLER_PARITY) != 0U) ? NFCT_LISTEN_CALLER_PARITY : 0U);
}

static int rf_nfct_listen_wait(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			       k_timeout_t timeout)
{
	struct nfct_evt e;
	int ret = nfct_wait_par(dev_of(rf), &e, evt->rx, evt->rx_par, evt->rx_cap, timeout);

	if (ret != 0) {
		return ret;
	}
	switch (e.type) {
	case NFCT_EVT_FIELD_ON:
	case NFCT_EVT_FIELD_OFF:
		evt->type = NFCS_RF_LISTEN_FIELD;
		evt->field_present = (e.type == NFCT_EVT_FIELD_ON);
		break;
	case NFCT_EVT_SELECTED:
		evt->type = NFCS_RF_LISTEN_ACTIVATED;
		break;
	case NFCT_EVT_FRAME:
		evt->type = NFCS_RF_LISTEN_DATA;
		evt->rx_bits = e.rx_bits;
		break;
	default:
		evt->type = NFCS_RF_LISTEN_DEACTIVATED;
		evt->to_sleep = (e.type == NFCT_EVT_SLEEP);
		break;
	}
	return 0;
}

static int rf_nfct_listen_send(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	uint32_t flags = 0U;

	if ((frame->flags & NFCS_RF_TX_CRC) != 0U) {
		flags |= NFCT_SEND_CRC;
	}
	if ((frame->flags & NFCS_RF_THEN_SLEEP) != 0U) {
		flags |= NFCT_SEND_THEN_SLEEP;
	}
	if ((frame->flags & NFCS_RF_THEN_IDLE) != 0U) {
		flags |= NFCT_SEND_THEN_IDLE;
	}
	if ((frame->flags & NFCS_RF_CALLER_PARITY) != 0U) {
		return nfct_send_par(dev_of(rf), frame->tx, frame->tx_par, frame->tx_bits, flags);
	}
	return nfct_send(dev_of(rf), frame->tx, frame->tx_bits, flags);
}

static int rf_nfct_listen_skip(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next)
{
	static const enum nfct_next map[(size_t)NFCS_RF_LISTEN_GO_SLEEP + 1U] = {
		[NFCS_RF_LISTEN_KEEP] = NFCT_NEXT_KEEP,
		[NFCS_RF_LISTEN_GO_IDLE] = NFCT_NEXT_IDLE,
		[NFCS_RF_LISTEN_GO_SLEEP] = NFCT_NEXT_SLEEP,
	};

	return nfct_skip(dev_of(rf), map[next]);
}

static int rf_nfct_listen_stop(const struct nfcs_rf *rf)
{
	int ret = nfct_listen_stop(dev_of(rf));

	return (ret == -EALREADY) ? 0 : ret;
}

static void rf_nfct_abort(const struct nfcs_rf *rf)
{
	nfct_wake(dev_of(rf));
}

static const struct nfcs_rf_api rf_nfct_api = {
	.claim = rf_nfct_claim,
	.release = rf_nfct_release,
	.set_mode = rf_nfct_set_mode,
	.reset = rf_nfct_reset,
	.chip_reset = rf_nfct_reset,
	.listen_start_a = rf_nfct_listen_start_a,
	.listen_wait = rf_nfct_listen_wait,
	.listen_send = rf_nfct_listen_send,
	.listen_skip = rf_nfct_listen_skip,
	.listen_stop = rf_nfct_listen_stop,
	.abort = rf_nfct_abort,
};

static const struct nfcs_rf_caps rf_nfct_caps = {
	.tiers = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD) |
		    BIT(NFCS_RF_FEAT_FIELD_INFO) | BIT(NFCS_RF_FEAT_LISTEN_AUTO_SLEEP) |
		    BIT(NFCS_RF_FEAT_LISTEN_CALLER_PARITY),
	.max_frame = {[NFCS_TECH_A] = NFCT_MAX_FRAME},
	.nfcid1_max = 10U,
	.reply_us = {[NFCS_TECH_A] = NFCT_REPLY_US},
	.transport_ms = NFCT_TRANSPORT_MS,
	.bitrates = {[NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = BIT(NFCS_BITRATE_106)}},
	.max_frame_caller_parity = {[NFCS_TECH_A] = NFCT_RAW_MAX_FRAME},
};

#define RF_NFCT_DEFINE(node_id)                                                                    \
	static const struct rf_nfct_config UTIL_CAT(rf_nfct_config_, DT_DEP_ORD(node_id)) = {      \
		.dev = DEVICE_DT_GET(node_id),                                                     \
	};                                                                                         \
	static struct rf_nfct_data UTIL_CAT(rf_nfct_data_, DT_DEP_ORD(node_id));                   \
	static struct nfcs_rf_state UTIL_CAT(rf_nfct_state_, DT_DEP_ORD(node_id));                 \
	const struct nfcs_rf NFCS_RF_DT_NAME(node_id) = {                                          \
		.api = &rf_nfct_api,                                                               \
		.caps = &rf_nfct_caps,                                                             \
		.config = &UTIL_CAT(rf_nfct_config_, DT_DEP_ORD(node_id)),                         \
		.data = &UTIL_CAT(rf_nfct_data_, DT_DEP_ORD(node_id)),                             \
		.state = &UTIL_CAT(rf_nfct_state_, DT_DEP_ORD(node_id)),                           \
		.session = false,                                                                  \
		.radio = NULL,                                                                     \
	};

DT_FOREACH_STATUS_OKAY(nordic_nrf_nfct, RF_NFCT_DEFINE)
DT_FOREACH_STATUS_OKAY(nordic_nrf_nfct_v2, RF_NFCT_DEFINE)
