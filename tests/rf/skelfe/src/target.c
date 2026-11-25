/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * SKELETON: the radio the conformance suite runs against, the skelfe
 * provider on the emulated chip of node "nfc", and its far end
 * (doc/porting.md, "Front-end path", step 7).
 *
 * The far end is the emulator's answer queue and its record of frames sent.
 * Hooks the chip cannot give stay NULL and their cases skip:
 * - step, identity, advance_us, listener: the chip does not listen;
 * - lpcd_change: the chip has no low-power card detection;
 * hold blocks the next SPI transfer of the named operation, as a slow chip
 * would; fail_next fails the next SPI transfer, which the chip layer reports as
 * -EIO, so the target has neither RF_CONF_FAIL_EXACT nor
 * RF_CONF_CLAIM_ENODEV; calls counts SPI transfers.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/init.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/util.h>

#include "pm_fault.h"
#include "rf_conf.h"
#include "rf_provider.h"
#include "skelfe_emul.h"

#define CHIP_NODE DT_NODELABEL(nfc)

static const struct emul *const chip = EMUL_DT_GET(CHIP_NODE);

static struct {
	uint32_t transfers_base;
	uint32_t violations_base;
	struct skelfe_emul_sent last;
} far;

static void peer_reset(void)
{
	skelfe_emul_far_reset(chip);
	far.transfers_base = skelfe_emul_transfers(chip);
	far.violations_base = skelfe_emul_violations(chip);
}

static void peer_answer(const struct rf_conf_answer *in)
{
	static const enum skelfe_emul_kind kinds[] = {
		[RF_CONF_ANS_OK] = SKELFE_EMUL_OK,
		[RF_CONF_ANS_NONE] = SKELFE_EMUL_SILENT,
		[RF_CONF_ANS_LATE] = SKELFE_EMUL_LATE,
		[RF_CONF_ANS_CRC_BAD] = SKELFE_EMUL_CRC_BAD,
		[RF_CONF_ANS_PARITY_BAD] = SKELFE_EMUL_PARITY_BAD,
		[RF_CONF_ANS_COLLISION] = SKELFE_EMUL_COLLISION,
		[RF_CONF_ANS_FRAMING_BAD] = SKELFE_EMUL_FRAMING_BAD,
		[RF_CONF_ANS_HOLD] = SKELFE_EMUL_HOLD,
	};
	struct skelfe_emul_answer a = {
		.kind = kinds[in->kind],
		.bits = in->bits,
		.coll_pos = in->coll_bit,
		.delay_us = in->delay_ms * 1000U,
	};

	if (in->data != NULL) {
		memcpy(a.data, in->data, MIN(DIV_ROUND_UP(in->bits, 8U), sizeof(a.data)));
	}
	zassert_ok(skelfe_emul_answer(chip, &a), "far end: answer queue full");
}

static size_t peer_sent_count(void)
{
	return skelfe_emul_sent_count(chip);
}

static bool peer_sent(size_t i, struct rf_conf_sent *out)
{
	if (!skelfe_emul_sent(chip, i, &far.last)) {
		return false;
	}
	*out = (struct rf_conf_sent){
		.listen = false,
		.flags = (((far.last.opts & SKELFE_FRAME_TX_CRC) != 0U) ? NFCS_RF_TX_CRC : 0U) |
			 (((far.last.opts & SKELFE_FRAME_RX_CRC) != 0U) ? NFCS_RF_RX_CRC : 0U) |
			 (((far.last.opts & SKELFE_FRAME_SHORT) != 0U) ? NFCS_RF_SHORT_FRAME : 0U) |
			 (((far.last.opts & SKELFE_FRAME_SDD) != 0U) ? NFCS_RF_SDD_FRAME : 0U) |
			 (((far.last.opts & SKELFE_FRAME_NO_RX) != 0U) ? NFCS_RF_NO_RX : 0U),
		.tx = far.last.tx,
		.tx_bits = far.last.tx_bits,
		.fwt_fc = far.last.fwt_fc,
	};
	return true;
}

static void peer_external_field(bool present)
{
	skelfe_emul_external_field(chip, present);
}

static void peer_fail_next(enum rf_conf_op op, int err)
{
	/* The next SPI transfer, whichever operation makes it. */
	ARG_UNUSED(op);
	skelfe_emul_fail_next(chip, err);
}

static void peer_hold(enum rf_conf_op op)
{
	/* Each of the five operations a hold names starts with an SPI transfer. */
	ARG_UNUSED(op);
	skelfe_emul_hold(chip);
}

static void peer_unhold(void)
{
	skelfe_emul_unhold(chip);
}

static unsigned int peer_calls(void)
{
	return skelfe_emul_transfers(chip) - far.transfers_base;
}

static unsigned int peer_violations(void)
{
	unsigned int n = skelfe_emul_violations(chip) - far.violations_base;

	if (n != 0U) {
		TC_PRINT("emulator: %s\n", skelfe_emul_violation(chip));
	}
	return n;
}

static bool peer_field_on(void)
{
	return skelfe_emul_field_on(chip);
}

static const struct rf_conf_peer peer = {
	.reset = peer_reset,
	.answer = peer_answer,
	.sent_count = peer_sent_count,
	.sent = peer_sent,
	.external_field = peer_external_field,
	.fail_next = peer_fail_next,
	.hold = peer_hold,
	.unhold = peer_unhold,
	.calls = peer_calls,
	.violations = peer_violations,
	.field_on = peer_field_on,
};

const struct rf_conf_target rf_conf_target = {
	.name = "skelfe",
	.rf = NFCS_RF_DT_GET(CHIP_NODE),
	.session = NULL,
	.peer = &peer,
	/* The chip sends a short frame of any value. */
	.flags = RF_CONF_SHORT_ANY,
};

/*
 * Device PM follows the radio's claim and release (the provider takes and gives back the
 * reference; the chip layer takes none).
 */
ZTEST(rf_skelfe_power, test_claim_resumes_release_suspends)
{
#if defined(CONFIG_PM_DEVICE)
	const struct nfcs_rf *rf = rf_conf_target.rf;
	const struct device *dev = DEVICE_DT_GET(CHIP_NODE);
	enum pm_device_state state;

	zassert_ok(pm_device_state_get(dev, &state));
	zassert_equal(state, IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? PM_DEVICE_STATE_SUSPENDED
								  : PM_DEVICE_STATE_ACTIVE);
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(pm_device_state_get(dev, &state));
	zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
	/* Claimed: the chip is in use, whether by a runtime PM reference or without one. */
	zassert_equal(pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND), -EBUSY);
	zassert_ok(nfcs_rf_release(rf));
	zassert_ok(pm_device_state_get(dev, &state));
	zassert_equal(state, IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? PM_DEVICE_STATE_SUSPENDED
								  : PM_DEVICE_STATE_ACTIVE);
#else
	ztest_test_skip();
#endif
}

/*
 * A release whose put fails returns -EIO and keeps the record of the reference, as Zephyr keeps
 * the count: the next claim takes none, the next release suspends the chip.
 */
ZTEST(rf_skelfe_power, test_failed_put_keeps_the_record)
{
#if defined(CONFIG_PM_DEVICE_RUNTIME)
	const struct nfcs_rf *rf = rf_conf_target.rf;
	const struct device *dev = DEVICE_DT_GET(CHIP_NODE);
	enum pm_device_state state;
	int ret;

	zassert_ok(nfcs_rf_claim(rf));
	pm_fault_arm(dev);
	ret = nfcs_rf_release(rf);
	pm_fault_clear();
	zassert_equal(ret, -EIO);
	zassert_equal(pm_device_runtime_usage(dev), 1);

	zassert_ok(nfcs_rf_claim(rf));
	zassert_equal(pm_device_runtime_usage(dev), 1, "a second reference was taken");
	zassert_ok(nfcs_rf_release(rf));
	zassert_equal(pm_device_runtime_usage(dev), 0);
	zassert_ok(pm_device_state_get(dev, &state));
	zassert_equal(state, PM_DEVICE_STATE_SUSPENDED);
#else
	ztest_test_skip();
#endif
}

/*
 * A delayed suspend never fails: Zephyr's work for it asserts that the action returned 0. The
 * power-down that fails is logged, the device ends SUSPENDED with no reference, and the next claim
 * brings the chip up.
 */
ZTEST(rf_skelfe_power, test_failed_delayed_suspend_still_suspends_the_device)
{
#if defined(CONFIG_PM_DEVICE_RUNTIME_ASYNC)
	const struct nfcs_rf *rf = rf_conf_target.rf;
	const struct device *dev = DEVICE_DT_GET(CHIP_NODE);
	enum pm_device_state state = PM_DEVICE_STATE_SUSPENDING;

	zassert_ok(pm_device_runtime_get(dev));
	skelfe_emul_fail_next(chip, -EIO);
	zassert_ok(pm_device_runtime_put_async(dev, K_NO_WAIT));
	for (int i = 0; (i < 200) && (state == PM_DEVICE_STATE_SUSPENDING); i++) {
		k_msleep(5);
		zassert_ok(pm_device_state_get(dev, &state));
	}
	zassert_equal(state, PM_DEVICE_STATE_SUSPENDED);
	zassert_equal(pm_device_runtime_usage(dev), 0);

	/* The next claim brings the chip up and works. */
	zassert_ok(nfcs_rf_claim(rf));
	zassert_ok(pm_device_state_get(dev, &state));
	zassert_equal(state, PM_DEVICE_STATE_ACTIVE);
	zassert_ok(nfcs_rf_release(rf));
	zassert_ok(pm_device_state_get(dev, &state));
	zassert_equal(state, PM_DEVICE_STATE_SUSPENDED);
#else
	ztest_test_skip();
#endif
}

/* The suite before this one may leave the radio claimed or a stack attached. */
static void power_before(void *fixture)
{
	ARG_UNUSED(fixture);
	(void)nfcs_rf_release(rf_conf_target.rf);
	(void)nfcs_rf_detach(rf_conf_target.rf);
}

ZTEST_SUITE(rf_skelfe_power, NULL, NULL, power_before, NULL, NULL);

static int target_init(void)
{
	peer_reset();
	return 0;
}

SYS_INIT(target_init, APPLICATION, 0);
