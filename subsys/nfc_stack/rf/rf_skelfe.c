/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is drivers/nfc/skelfe/skelfe_reg.h)
 */

/*
 * SKELETON: the radio provider of a register-level front end
 * (doc/porting.md, "Front-end path", steps 4 and 5). It puts the chip layer of
 * <nfc_stack/drivers/skelfe.h> behind <nfc_stack/rf.h>: two constant tables
 * and one struct nfcs_rf per devicetree node. The dispatch layer (rf.c) has
 * checked every argument, the state and the capabilities before an
 * operation here runs (rf_provider.h); an operation only does what needs
 * the chip.
 *
 * To start a port: copy this file to rf_<chip>.c (a name without an
 * underscore: the layering gate matches rf_<chip>.c to
 * <nfc_stack/drivers/<chip>.h>), rename skelfe, and change the capability
 * table to what the chip carries. A NULL operation must match a zero
 * capability (rf_provider.h); the conformance suite checks it.
 *
 * What it advertises: poll NFC-A at 106 kbit/s at NFCS_TIER_RF (short
 * frames of any value, bit oriented SDD frames, CRC_A per frame),
 * NFCS_RF_FEAT_DIRECT_CLAIM and NFCS_RF_FEAT_COLLISION_POS. No caller parity,
 * no LPCD, no listen, no session handle.
 *
 * Bounds (rf_provider.h asks the provider to state them): claim runs at most
 * SKELFE_OSC_START_US plus six SPI transfers; release, set_mode, reset and
 * chip_reset at most five SPI transfers each. None of them waits for an
 * interrupt, so none is cut short by an abort. field(true) waits at most
 * SKELFE_FIELD_ON_MS plus a tick; transceive the frame waiting time plus
 * SKELFE_TRANSPORT_MS.
 *
 * Abort: abort() gives the chip layer's semaphore and touches nothing else.
 * Every wait in the chip layer asks nfcs_rf_abort_pending() for this handle
 * after every wake, so a wake left from an abort already cleared is
 * spurious and the wait goes on; no abort mark is kept here.
 */

#include <errno.h>
#include <stdbool.h>

#include <zephyr/device.h>
#include <zephyr/logging/log.h>

#include <nfc_stack/drivers/skelfe.h>
#include <nfc_stack/rf.h>

#include "power.h"
#include "rf_provider.h"

LOG_MODULE_REGISTER(nfcs_l1_skelfe, CONFIG_NFC_STACK_RF_LOG_LEVEL);

struct rf_skelfe_config {
	const struct device *dev;
};

/*
 * PORT: what the provider remembers between calls (rf->data). Here: whether the provider holds
 * the chip's runtime PM reference, so that a put that failed is retried and a get is never taken
 * twice.
 */
struct rf_skelfe_data {
	bool pm_held;
};

static struct rf_skelfe_data *data_of(const struct nfcs_rf *rf)
{
	return rf->data;
}

static const struct device *dev_of(const struct nfcs_rf *rf)
{
	return ((const struct rf_skelfe_config *)rf->config)->dev;
}

static bool rf_skelfe_aborted(const void *ctx)
{
	return nfcs_rf_abort_pending(ctx);
}

/*
 * PORT: the provider owns the chip's runtime PM reference, through the core's power helper: taken
 * before the chip layer opens the chip, given back after it closes it. The chip layer refuses a
 * suspend while it is open (or while a reference is counted), so the order matters. Without runtime
 * PM the helper does nothing.
 * PORT: the record (pm_held) follows the count. Zephyr keeps the count after a failed suspend, so a
 * put that failed keeps the record and the next release retries it; a get is taken only when none
 * is held, or the next put would leave a count behind and the chip would never suspend again.
 */
static int pm_get(const struct nfcs_rf *rf)
{
	struct rf_skelfe_data *data = data_of(rf);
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
 * The record after a put that returned @p ret: given back on 0; on -EALREADY someone else gave the
 * reference back, so none is counted for the radio now; on another failure the reference stays
 * counted and is kept, for the next release. 0 or -EIO.
 */
static int pm_put_result(struct rf_skelfe_data *data, int ret)
{
	if ((ret == 0) || (ret == -EALREADY)) {
		data->pm_held = false;
	}
	if (ret != 0) {
		LOG_DBG("power put: %d", ret);
		return -EIO;
	}
	return 0;
}

/* Give the reference back; the suspend may be delayed (power.h). */
static int pm_put(const struct nfcs_rf *rf)
{
	struct rf_skelfe_data *data = data_of(rf);

	if (!data->pm_held) {
		return 0;
	}
	return pm_put_result(data, nfcs_power_put(dev_of(rf)));
}

/* The same, with the suspend done before the call returns. */
static int pm_put_now(const struct nfcs_rf *rf)
{
	struct rf_skelfe_data *data = data_of(rf);

	if (!data->pm_held) {
		return 0;
	}
	return pm_put_result(data, nfcs_power_put_now(dev_of(rf)));
}

static int rf_skelfe_claim(const struct nfcs_rf *rf)
{
	int ret = pm_get(rf);

	if (ret != 0) {
		return ret;
	}
	ret = skelfe_open(dev_of(rf), rf_skelfe_aborted, rf);
	if (ret != 0) {
		LOG_DBG("claim: open %d", ret);
		(void)pm_put_now(rf);
	}
	return ret;
}

static int rf_skelfe_release(const struct nfcs_rf *rf)
{
	int ret = skelfe_close(dev_of(rf));

	if (pm_put(rf) != 0) {
		return -EIO;
	}
	return ret;
}

static int rf_skelfe_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
			      enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate)
{
	/*
	 * The table admits poll NFC-A at 106 kbit/s only, so the mode written
	 * is always the same and the field stays as it is. PORT: with more
	 * than one mode, a change of role or technology switches the field off
	 * first (rf_provider.h); a change of bit rates alone keeps it. The mode
	 * is written every time, so that a chip that lost it gets it back.
	 */
	ARG_UNUSED(role);
	ARG_UNUSED(tech);
	ARG_UNUSED(tx_rate);
	ARG_UNUSED(rx_rate);
	return skelfe_mode_poll_a(dev_of(rf));
}

static int rf_skelfe_reset(const struct nfcs_rf *rf)
{
	return skelfe_reset(dev_of(rf));
}

static int rf_skelfe_field(const struct nfcs_rf *rf, bool on)
{
	return skelfe_field(dev_of(rf), on);
}

static int rf_skelfe_transceive(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame)
{
	struct skelfe_frame f = {
		.tx = frame->tx,
		.tx_bits = frame->tx_bits,
		.fwt_fc = frame->fwt_fc,
		.rx = frame->rx,
		.rx_cap = frame->rx_cap,
	};
	int ret;

	/* The dispatch layer has refused every option the table does not carry. */
	if ((frame->flags & NFCS_RF_TX_CRC) != 0U) {
		f.flags |= SKELFE_TX_CRC;
	}
	if ((frame->flags & NFCS_RF_RX_CRC) != 0U) {
		f.flags |= SKELFE_RX_CRC;
	}
	if ((frame->flags & NFCS_RF_SHORT_FRAME) != 0U) {
		f.flags |= SKELFE_SHORT;
	}
	if ((frame->flags & NFCS_RF_SDD_FRAME) != 0U) {
		f.flags |= SKELFE_SDD;
	}
	if ((frame->flags & NFCS_RF_NO_RX) != 0U) {
		f.flags = (uint8_t)(f.flags & ~SKELFE_RX_CRC) | SKELFE_NO_RX;
	}

	ret = skelfe_transceive(dev_of(rf), &f);
	if ((ret == 0) || (ret == -EBADMSG)) {
		frame->rx_bits = f.rx_bits;
	}
	if (ret == -EBADMSG) {
		/* PORT: map the chip's damage bits to NFCS_RF_RX_*. */
		frame->rx_status =
			(((f.rx_status & SKELFE_RX_PARITY) != 0U) ? NFCS_RF_RX_PARITY_ERR : 0U) |
			(((f.rx_status & SKELFE_RX_CRC_ERR) != 0U) ? NFCS_RF_RX_CRC_ERR : 0U) |
			(((f.rx_status & SKELFE_RX_FRAMING) != 0U) ? NFCS_RF_RX_FRAMING_ERR : 0U) |
			(((f.rx_status & SKELFE_RX_COLL) != 0U) ? NFCS_RF_RX_COLLISION : 0U);
		if ((f.rx_status & SKELFE_RX_COLL) != 0U) {
			frame->coll_bit = f.coll_pos;
		}
		if (frame->rx_status == 0U) {
			/* Damaged, but the chip did not say how. */
			frame->rx_status = NFCS_RF_RX_FRAMING_ERR;
		}
	}
	if (ret != 0) {
		LOG_DBG("transceive: %d", ret);
	}
	return ret;
}

static void rf_skelfe_abort(const struct nfcs_rf *rf)
{
	skelfe_wake(dev_of(rf));
}

/*
 * PORT: a stop between two claims of the digital backend: a suspend that a delayed release left
 * pending finishes now, so the chip is suspended when the stop returns.
 */
static int rf_skelfe_detach(const struct nfcs_rf *rf)
{
	if (nfcs_power_settle(dev_of(rf)) != 0) {
		LOG_DBG("detach: settle failed");
		return -EIO;
	}
	return 0;
}

static const struct nfcs_rf_api rf_skelfe_api = {
	.detach = rf_skelfe_detach,
	.claim = rf_skelfe_claim,
	.release = rf_skelfe_release,
	.set_mode = rf_skelfe_set_mode,
	.reset = rf_skelfe_reset,
	/* One reset step: the chip has no deeper reset than SKELFE_CMD_RESET. PORT: the chip's. */
	.chip_reset = rf_skelfe_reset,
	.field = rf_skelfe_field,
	.transceive = rf_skelfe_transceive,
	.abort = rf_skelfe_abort,
};

static const struct nfcs_rf_caps rf_skelfe_caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_A] = NFCS_TIER_RF}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_COLLISION_POS),
	.max_frame = {[NFCS_TECH_A] = SKELFE_MAX_FRAME},
	.transport_ms = SKELFE_TRANSPORT_MS,
	.fwt_fc_max = SKELFE_FWT_FC_MAX,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_A] = BIT(NFCS_BITRATE_106)}},
};

/* One radio per node, named NFCS_RF_DT_NAME(node) as rf.h declares it. */
#define RF_SKELFE_DEFINE(node_id)                                                                  \
	static const struct rf_skelfe_config UTIL_CAT(rf_skelfe_config_, DT_DEP_ORD(node_id)) = {  \
		.dev = DEVICE_DT_GET(node_id),                                                     \
	};                                                                                         \
	static struct rf_skelfe_data UTIL_CAT(rf_skelfe_data_, DT_DEP_ORD(node_id));               \
	static struct nfcs_rf_state UTIL_CAT(rf_skelfe_state_, DT_DEP_ORD(node_id));               \
	const struct nfcs_rf NFCS_RF_DT_NAME(node_id) = {                                          \
		.api = &rf_skelfe_api,                                                             \
		.caps = &rf_skelfe_caps,                                                           \
		.config = &UTIL_CAT(rf_skelfe_config_, DT_DEP_ORD(node_id)),                       \
		.data = &UTIL_CAT(rf_skelfe_data_, DT_DEP_ORD(node_id)),                           \
		.state = &UTIL_CAT(rf_skelfe_state_, DT_DEP_ORD(node_id)),                         \
		.session = false,                                                                  \
		.radio = NULL,                                                                     \
	};

DT_FOREACH_STATUS_OKAY(vnd_skelfe, RF_SKELFE_DEFINE)
