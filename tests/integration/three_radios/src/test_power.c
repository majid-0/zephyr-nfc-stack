/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 3 section 4.2 (Power-down mode: en of the Operation control
 *          register cleared); NXP PN7160/PN7161 data sheet Rev 4.2 section 11.1.2.1 (Hard Power
 *          Down, VEN low); NXP UM11495 Rev 1.8 section 10.6.1, Table 93 (Standby mode);
 *          Nordic nRF54LM20 datasheet v1.0, NFCT (TASKS_DISABLE, HFXO); Zephyr device runtime
 *          power management
 */

/*
 * The power rule of rf.h for all three radios, with runtime PM on their
 * nodes: a radio is resumed only while a session (nfcs_start() to
 * nfcs_stop()) runs on it and is suspended otherwise, in its lowest-power
 * state: the ST25R3916B in Power-down mode, the PN7160 with VEN low, the
 * NFCT disabled with the crystal oscillator released. During a session the
 * PN7160 keeps Standby mode off. Without runtime PM (the default scenario)
 * the PN7160 stays powered and gets Standby mode back at the stop.
 */

#include <errno.h>

#include <zephyr/devicetree.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/ztest.h>
/* The PM states, also without CONFIG_PM_DEVICE. */
#include <zephyr/pm/device.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/stack.h>

#include "nci.h"
#include "nci_rf_tags.h"
#include "nfct_model.h"
#include "pn7160_emul.h"
#include "st25r3916_emul.h"
#include "st25r3916_reg.h"
#include "t2t_card.h"
#include "t2t_tag.h"

#define FIND_TIMEOUT K_SECONDS(10)
#define WAIT         K_MSEC(200)

extern struct nfcs_stack st_stack;
extern struct nfcs_stack nci_stack;
extern struct nfcs_stack nfct_stack;

static const struct device *const st_dev = DEVICE_DT_GET(DT_NODELABEL(nfc_st));
static const struct device *const nci_dev = DEVICE_DT_GET(DT_NODELABEL(nfc_nci));
static const struct device *const nfct_dev = DEVICE_DT_GET(DT_NODELABEL(nfct));
static const struct emul *const st_emul = EMUL_DT_GET(DT_NODELABEL(nfc_st));
static const struct emul *const nci_emul = EMUL_DT_GET(DT_NODELABEL(nfc_nci));

static const uint8_t st_id[4] = {0x21, 0x32, 0x43, 0x54};
static const uint8_t nci_id[7] = {0x04, 0x61, 0x72, 0x83, 0x94, 0xA5, 0xB6};

static struct t2t_tag st_tag;
static struct t2t_card st_card;
static struct t2t_tag nci_tag;
static struct nci_rf_t2t nci_join;

static const struct nfcs_listen_a card_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x11, 0x21, 0x31, 0x41, 0x51, 0x61},
};

static uint8_t card_mem[64];

NFCS_CE_T2T_DEFINE(power_card, &card_id, card_mem, sizeof(card_mem), false);

static const struct nfcs_discovery_cfg poll_a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
static const struct nfcs_discovery_cfg listen_card = {.listen = &power_card};

static bool runtime_pm(void)
{
	return pm_device_runtime_is_enabled(st_dev) && pm_device_runtime_is_enabled(nci_dev) &&
	       pm_device_runtime_is_enabled(nfct_dev);
}

static void state_is(const struct device *dev, enum pm_device_state want)
{
#if defined(CONFIG_PM_DEVICE)
	enum pm_device_state s;

	zassert_ok(pm_device_state_get(dev, &s));
	zassert_equal(s, want, "%s: %s, wanted %s", dev->name, pm_device_state_str(s),
		      pm_device_state_str(want));
#else
	ARG_UNUSED(dev);
	ARG_UNUSED(want);
#endif
}

/* ST25R3916B: Power-down mode, en (and everything else) of Operation control off. */
static void st_in_power_down(void)
{
	uint8_t op = 0xFFU;

	zassert_ok(st25r3916_emul_reg_get(st_emul, ST25R3916_REG_OPERATION_CONTROL, &op));
	zassert_equal(op, 0x00U, "ST25R3916B: Operation control 0x%02x", op);
}

/* PN7160: Hard Power Down. */
static void nci_in_hard_power_down(void)
{
	zassert_false(pn7160_emul_ven(nci_emul), "PN7160: VEN high");
}

/* NFCT: disabled, the oscillator released. */
static void nfct_released(void)
{
	zassert_equal(nfct_model_state(), NFCT_MODEL_DISABLED, "NFCT: state %d",
		      nfct_model_state());
	zassert_false(nfct_model_clock_on(), "NFCT: crystal oscillator still requested");
}

/* Each radio in its lowest-power state, as rf.h's rule has it outside a session. */
static void all_suspended(void)
{
	state_is(st_dev, PM_DEVICE_STATE_SUSPENDED);
	state_is(nci_dev, PM_DEVICE_STATE_SUSPENDED);
	state_is(nfct_dev, PM_DEVICE_STATE_SUSPENDED);
	st_in_power_down();
	nci_in_hard_power_down();
	nfct_released();
}

#if defined(CONFIG_PM_DEVICE)
/*
 * Without runtime PM nothing suspends a radio by itself: once its session is over, a SUSPEND
 * request goes through and puts it in its lowest-power state, and a RESUME brings it back.
 */
static void suspend_and_resume_by_hand(const struct device *dev, void (*lowest_power)(void))
{
	zassert_ok(pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND), "%s: SUSPEND", dev->name);
	state_is(dev, PM_DEVICE_STATE_SUSPENDED);
	lowest_power();
	zassert_ok(pm_device_action_run(dev, PM_DEVICE_ACTION_RESUME), "%s: RESUME", dev->name);
	state_is(dev, PM_DEVICE_STATE_ACTIVE);
}

/*
 * A radio that a session holds refuses SUSPEND with -EBUSY and stays active. With runtime PM,
 * the stack's reference is the hold; without it, the radio's own in-use flag.
 */
static void suspend_is_refused(const struct device *dev)
{
	int ret = pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND);

	zassert_equal(ret, -EBUSY, "%s: SUSPEND while held: %d", dev->name, ret);
	state_is(dev, PM_DEVICE_STATE_ACTIVE);
}

/*
 * TURN_ON is handled. The PM core runs it only from the off state (anything else is -ENOTSUP
 * from pm_device_action_run() itself), so the radio is first suspended, if it is active, and
 * then turned off: a driver that does not handle TURN_OFF answers -ENOTSUP, and the core still
 * moves the state to off. TURN_ON then puts the radio in its suspended state.
 */
static void turn_on_is_handled(const struct device *dev, void (*lowest_power)(void))
{
	enum pm_device_state s;
	int off;
	int on;

	zassert_ok(pm_device_state_get(dev, &s));
	if (s == PM_DEVICE_STATE_ACTIVE) {
		zassert_ok(pm_device_action_run(dev, PM_DEVICE_ACTION_SUSPEND), "%s: SUSPEND",
			   dev->name);
	}
	off = pm_device_action_run(dev, PM_DEVICE_ACTION_TURN_OFF);
	state_is(dev, PM_DEVICE_STATE_OFF);
	on = pm_device_action_run(dev, PM_DEVICE_ACTION_TURN_ON);
	if (on == 0) {
		state_is(dev, PM_DEVICE_STATE_SUSPENDED);
		lowest_power();
	}
	if (!runtime_pm()) {
		/* Back in the state the other cases start from, whatever TURN_ON answered. */
		(void)pm_device_action_run(dev, PM_DEVICE_ACTION_RESUME);
	}
	zassert_true((off == 0) || (off == -ENOTSUP), "%s: TURN_OFF: %d", dev->name, off);
	zassert_ok(on, "%s: TURN_ON: %d", dev->name, on);
}
#endif

static void expect_found(struct nfcs_stack *stack)
{
	struct nfcs_event evt = {0};

	zassert_ok(nfcs_process(stack, &evt, FIND_TIMEOUT));
	zassert_equal(evt.type, NFCS_EVT_TARGET_FOUND, "event %d", evt.type);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&nfct_stack);
	(void)nfcs_stop(&nci_stack);
	(void)nfcs_stop(&st_stack);
	pn7160_emul_restart(nci_emul);
	/* An emulator restart is a power loss for the host. */
	nfcs_nci_power_lost(nci_dev);
	nfct_model_reset();
	st25r3916_emul_listeners_clear(st_emul);
	t2t_tag_init(&st_tag, 16U);
	t2t_tag_set_cc(&st_tag, 0xE1U, 0x10U, 0x06U, 0x00U);
	zassert_ok(t2t_card_attach(st_emul, &st_card, st_id, sizeof(st_id), &st_tag));
	t2t_tag_init(&nci_tag, 16U);
	t2t_tag_set_cc(&nci_tag, 0xE1U, 0x10U, 0x06U, 0x00U);
	zassert_ok(nci_rf_t2t_add(pn7160_emul_nci(nci_emul), 0, &nci_join, &nci_tag, nci_id,
				  sizeof(nci_id)));
}

/* Before, during and after one session on each radio, the three at once. */
ZTEST(three_radios_power, test_active_only_while_a_session_runs)
{
	uint8_t op = 0x00U;

	if (!runtime_pm()) {
		ztest_test_skip();
	}
	all_suspended();

	zassert_ok(nfcs_start(&st_stack, &poll_a));
	zassert_ok(nfcs_start(&nci_stack, &poll_a));
	zassert_ok(nfcs_start(&nfct_stack, &listen_card));

	/* The PN7160 is up from the start on, out of Standby; the NFCT is open. */
	state_is(nci_dev, PM_DEVICE_STATE_ACTIVE);
	zassert_true(pn7160_emul_ven(nci_emul));
	zassert_false(pn7160_emul_standby(nci_emul), "PN7160: Standby mode on in a session");
	state_is(nfct_dev, PM_DEVICE_STATE_ACTIVE);
	zassert_true(nfct_model_clock_on(), "NFCT: no crystal oscillator request while listening");

	/* The ST25R3916B is up while it holds an activated target. */
	expect_found(&st_stack);
	state_is(st_dev, PM_DEVICE_STATE_ACTIVE);
	zassert_ok(st25r3916_emul_reg_get(st_emul, ST25R3916_REG_OPERATION_CONTROL, &op));
	zassert_true((op & ST25R3916_BIT_EN) != 0U, "ST25R3916B: not in Ready mode, 0x%02x", op);
	expect_found(&nci_stack);
	zassert_false(pn7160_emul_standby(nci_emul));

	zassert_ok(nfcs_stop(&nfct_stack));
	zassert_ok(nfcs_stop(&nci_stack));
	zassert_ok(nfcs_stop(&st_stack));
	all_suspended();
}

/* Sessions one after the other: each radio is back in its lowest-power state after each. */
ZTEST(three_radios_power, test_suspended_after_each_session)
{
	if (!runtime_pm()) {
		ztest_test_skip();
	}
	for (int round = 0; round < 2; round++) {
		zassert_ok(nfcs_start(&nci_stack, &poll_a));
		expect_found(&nci_stack);
		zassert_ok(nfcs_stop(&nci_stack));
		all_suspended();

		zassert_ok(nfcs_start(&st_stack, &poll_a));
		expect_found(&st_stack);
		zassert_ok(nfcs_stop(&st_stack));
		all_suspended();

		zassert_ok(nfcs_start(&nfct_stack, &listen_card));
		zassert_ok(nfcs_stop(&nfct_stack));
		all_suspended();
	}
}

/* Without runtime PM the PN7160 stays powered between sessions, in Standby mode. */
ZTEST(three_radios_power, test_pn7160_standby_between_sessions_without_runtime_pm)
{
	if (pm_device_runtime_is_enabled(nci_dev)) {
		ztest_test_skip();
	}
	zassert_ok(nfcs_start(&nci_stack, &poll_a));
	zassert_false(pn7160_emul_standby(nci_emul));
	expect_found(&nci_stack);
	zassert_ok(nfcs_stop(&nci_stack));
	zassert_true(pn7160_emul_ven(nci_emul));
	zassert_true(pn7160_emul_standby(nci_emul), "PN7160: Standby mode off after the stop");
}

/* While the stack holds the ST25R3916B (a target is active), a SUSPEND request is refused. */
ZTEST(three_radios_power, test_st25r3916_refuses_suspend_while_a_target_is_active)
{
#if defined(CONFIG_PM_DEVICE)
	zassert_ok(nfcs_start(&st_stack, &poll_a));
	expect_found(&st_stack);
	suspend_is_refused(st_dev);

	zassert_ok(nfcs_stop(&st_stack));
	if (runtime_pm()) {
		state_is(st_dev, PM_DEVICE_STATE_SUSPENDED);
		st_in_power_down();
	} else {
		suspend_and_resume_by_hand(st_dev, st_in_power_down);
	}
#else
	ztest_test_skip();
#endif
}

/* The PN7160 is held from nfcs_start() to nfcs_stop(). */
ZTEST(three_radios_power, test_pn7160_refuses_suspend_while_the_stack_is_started)
{
#if defined(CONFIG_PM_DEVICE)
	zassert_ok(nfcs_start(&nci_stack, &poll_a));
	suspend_is_refused(nci_dev);
	expect_found(&nci_stack);
	suspend_is_refused(nci_dev);

	zassert_ok(nfcs_stop(&nci_stack));
	if (runtime_pm()) {
		state_is(nci_dev, PM_DEVICE_STATE_SUSPENDED);
		nci_in_hard_power_down();
	} else {
		suspend_and_resume_by_hand(nci_dev, nci_in_hard_power_down);
	}
#else
	ztest_test_skip();
#endif
}

/* The NFCT is held while it listens. */
ZTEST(three_radios_power, test_nfct_refuses_suspend_while_it_listens)
{
#if defined(CONFIG_PM_DEVICE)
	zassert_ok(nfcs_start(&nfct_stack, &listen_card));
	suspend_is_refused(nfct_dev);

	zassert_ok(nfcs_stop(&nfct_stack));
	if (runtime_pm()) {
		state_is(nfct_dev, PM_DEVICE_STATE_SUSPENDED);
		nfct_released();
	} else {
		suspend_and_resume_by_hand(nfct_dev, nfct_released);
	}
#else
	ztest_test_skip();
#endif
}

/* TURN_ON is handled, and the radio is in its lowest-power state after it. */
ZTEST(three_radios_power, test_st25r3916_handles_turn_on)
{
#if defined(CONFIG_PM_DEVICE)
	turn_on_is_handled(st_dev, st_in_power_down);
#else
	ztest_test_skip();
#endif
}

ZTEST(three_radios_power, test_pn7160_handles_turn_on)
{
#if defined(CONFIG_PM_DEVICE)
	turn_on_is_handled(nci_dev, nci_in_hard_power_down);
#else
	ztest_test_skip();
#endif
}

ZTEST(three_radios_power, test_nfct_handles_turn_on)
{
#if defined(CONFIG_PM_DEVICE)
	turn_on_is_handled(nfct_dev, nfct_released);
#else
	ztest_test_skip();
#endif
}

/* Leave no card of this suite in the ST25R3916B's field for the other suite. */
static void after(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&nfct_stack);
	(void)nfcs_stop(&nci_stack);
	(void)nfcs_stop(&st_stack);
	st25r3916_emul_listeners_clear(st_emul);
}

ZTEST_SUITE(three_radios_power, NULL, NULL, before, after, NULL);
