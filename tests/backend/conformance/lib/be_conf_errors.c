/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) Tables 3 and 4 (READ,
 *          WRITE); NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) Table 10;
 *          include/nfc_stack/errors.h (the error table and the fault record),
 *          subsys/nfc_stack/backend/backend.h (fault(), stop(), abort()) and
 *          include/nfc_stack/xfer.h (the contract under test)
 */

/*
 * Each condition of the error table of errors.h that a backend can meet, as
 * the backend shows it through its ops:
 * - no answer, -ETIMEDOUT; a damaged answer, -EBADMSG; the protocol broken
 *   or the command refused, -EPROTO (be_conf_ops.c has the NACK of a WRITE);
 * - the target gone, -ENOTCONN or the -ETIMEDOUT of its silence;
 * - a chip that misbehaves, -EIO with the fault record that fault() gives;
 * - the stop (-ECANCELED), in be_conf_ops.c;
 * and what follows a chip fault: the stop resets the chip, and a stop and a
 * start end in a backend that works again.
 */

#include <errno.h>
#include <string.h>

#include "be_conf.h"

static const struct nfcs_backend_api *api(void)
{
	return BE_CONF_API;
}

/* Whether the case put its card in the field. */
static bool card_added;

/* The record fail_with() took after the -EIO, as the core takes it (backend.h, fault()). */
static struct nfcs_fault taken;

/* The record has the layer and the cause the fixture names, and its detail. */
static void expect_fault_record(enum be_conf_chip kind)
{
	zassert_equal(taken.layer, be_conf_target.fault_layer, "layer %d", taken.layer);
	zassert_equal(taken.cause, -EIO, "cause %d", taken.cause);
	if (be_conf_target.fault_detail[kind] != BE_CONF_DETAIL_ANY) {
		zassert_equal(taken.detail, be_conf_target.fault_detail[kind], "detail 0x%x",
			      taken.detail);
	}
}

/*
 * The chip misbehaves as @p kind says. Returns the code of the op that shows
 * it. Skips the case where the fixture cannot inject that fault.
 */
static int fail_with(enum be_conf_chip kind)
{
	struct nfcs_backend_event evt = {0};
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	int ret = 0;

	card_added = false;
	switch (kind) {
	case BE_CONF_CHIP_DISCOVERY:
		be_conf_add_card(0, be_conf_id4, sizeof(be_conf_id4));
		card_added = true;
		BE_CONF_NEED(be_conf_target.chip_fault != NULL && be_conf_target.chip_fault(kind));
		ret = api()->discovery_start(BE_CONF_BE, &cfg);
		if (ret == 0) {
			ret = api()->wait_event(BE_CONF_BE, &evt, be_conf_target.find_timeout);
		}
		break;
	case BE_CONF_CHIP_EXCHANGE:
		be_conf_add_card(0, be_conf_id4, sizeof(be_conf_id4));
		card_added = true;
		be_conf_start();
		(void)be_conf_find();
		BE_CONF_NEED(be_conf_target.chip_fault != NULL && be_conf_target.chip_fault(kind));
		ret = be_conf_exchange_once();
		break;
	case BE_CONF_CHIP_SELF_RESET:
		be_conf_start();
		BE_CONF_NEED(be_conf_target.chip_fault != NULL && be_conf_target.chip_fault(kind));
		ret = api()->wait_event(BE_CONF_BE, &evt, be_conf_target.find_timeout);
		break;
	default:
		zassert_unreachable("kind %d", (int)kind);
		break;
	}
	/* After an -EIO the record is taken before any other op (backend.h, fault()). */
	taken = (struct nfcs_fault){.layer = NFCS_FAULT_NONE};
	if (ret == -EIO) {
		zassert_not_null(api()->fault, "the backend has no fault op");
		zassert_ok(api()->fault(BE_CONF_BE, &taken));
	}

	return ret;
}

/* errors.h, -EIO: the chip misbehaved; backend.h, fault(): the layer and the cause. */
ZTEST(be_conf_errors, test_chip_fault_in_discovery_is_eio_with_a_record)
{
	zassert_equal(fail_with(BE_CONF_CHIP_DISCOVERY), -EIO);
	expect_fault_record(BE_CONF_CHIP_DISCOVERY);
}

ZTEST(be_conf_errors, test_chip_fault_in_exchange_is_eio_with_a_record)
{
	zassert_equal(fail_with(BE_CONF_CHIP_EXCHANGE), -EIO);
	expect_fault_record(BE_CONF_CHIP_EXCHANGE);
}

ZTEST(be_conf_errors, test_chip_that_resets_itself_is_eio_with_a_record)
{
	zassert_equal(fail_with(BE_CONF_CHIP_SELF_RESET), -EIO);
	expect_fault_record(BE_CONF_CHIP_SELF_RESET);
}

/* backend.h, stop(): after a fault the chip is reset, once. */
static void stop_after_fault(enum be_conf_chip kind)
{
	zassert_equal(fail_with(kind), -EIO);
	if (be_conf_target.resets_mark != NULL) {
		be_conf_target.resets_mark();
	}
	zassert_ok(api()->stop(BE_CONF_BE));
	if (be_conf_target.resets_seen != NULL) {
		zassert_equal(be_conf_target.resets_seen(), 1U,
			      "the stop after a fault did not reset the chip exactly once");
	} else {
		TC_PRINT("%s: the resets of the chip cannot be counted here\n",
			 be_conf_target.name);
	}
}

ZTEST(be_conf_errors, test_stop_after_a_discovery_fault_resets_the_chip)
{
	stop_after_fault(BE_CONF_CHIP_DISCOVERY);
}

ZTEST(be_conf_errors, test_stop_after_an_exchange_fault_resets_the_chip)
{
	stop_after_fault(BE_CONF_CHIP_EXCHANGE);
}

/* backend.h, stop(): with no fault, nothing is reset. */
ZTEST(be_conf_errors, test_stop_without_a_fault_resets_nothing)
{
	be_conf_add_card(0, be_conf_id4, sizeof(be_conf_id4));
	be_conf_start();
	(void)be_conf_find();
	be_conf_expect_exchange();
	if (be_conf_target.resets_mark != NULL) {
		be_conf_target.resets_mark();
	}
	zassert_ok(api()->stop(BE_CONF_BE));
	if (be_conf_target.resets_seen != NULL) {
		zassert_equal(be_conf_target.resets_seen(), 0U,
			      "a stop with no fault reset the chip");
	}
	/* An empty discovery stopped: no reset either. */
	be_conf_start();
	if (be_conf_target.resets_mark != NULL) {
		be_conf_target.resets_mark();
	}
	zassert_ok(api()->stop(BE_CONF_BE));
	if (be_conf_target.resets_seen != NULL) {
		zassert_equal(be_conf_target.resets_seen(), 0U,
			      "a stop with no fault reset the chip");
	}
}

/*
 * backend.h, fault(): a start that fails with -EIO leaves the stack stopped, so
 * no stop() follows it. The next session is a new one: its ordinary stop resets
 * nothing. Runs where the fixture's discovery fault fails discovery_start() itself.
 */
ZTEST(be_conf_errors, test_a_failed_start_owes_no_reset_to_the_next_session)
{
	const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	struct nfcs_fault f = {0};
	int ret;

	be_conf_add_card(0, be_conf_id4, sizeof(be_conf_id4));
	BE_CONF_NEED(be_conf_target.chip_fault != NULL &&
		     be_conf_target.chip_fault(BE_CONF_CHIP_DISCOVERY));
	ret = api()->discovery_start(BE_CONF_BE, &cfg);
	BE_CONF_NEED(ret == -EIO);
	/* As the core does after the -EIO; the stack stays stopped. */
	zassert_ok(api()->fault(BE_CONF_BE, &f));

	be_conf_start();
	(void)be_conf_find();
	be_conf_expect_exchange();
	if (be_conf_target.resets_mark != NULL) {
		be_conf_target.resets_mark();
	}
	zassert_ok(api()->stop(BE_CONF_BE));
	if (be_conf_target.resets_seen != NULL) {
		zassert_equal(be_conf_target.resets_seen(), 0U,
			      "the stop of a new session reset the chip for a failed start");
	}
}

/* A stop and a start end in a working backend: a target is found, an exchange succeeds, in time. */
static void work_again(int64_t since_ms)
{
	if (!card_added) {
		be_conf_add_card(0, be_conf_id4, sizeof(be_conf_id4));
		card_added = true;
	}
	be_conf_start();
	(void)be_conf_find();
	be_conf_expect_exchange();
	zassert_true(k_uptime_get() - since_ms <= (int64_t)be_conf_target.recover_ms,
		     "the backend worked again after %lld ms, the bound is %u",
		     k_uptime_get() - since_ms, be_conf_target.recover_ms);
}

static void recovers_after(enum be_conf_chip kind)
{
	int64_t since;

	zassert_equal(fail_with(kind), -EIO);
	since = k_uptime_get();
	zassert_ok(api()->stop(BE_CONF_BE));
	work_again(since);
}

/* errors.h, -EIO: nfcs_stop(), then nfcs_start(). A bus error in the discovery. */
ZTEST(be_conf_errors, test_recovery_after_a_discovery_fault)
{
	recovers_after(BE_CONF_CHIP_DISCOVERY);
}

/* The same, a bus error in an exchange. */
ZTEST(be_conf_errors, test_recovery_after_an_exchange_fault)
{
	recovers_after(BE_CONF_CHIP_EXCHANGE);
}

/* The same, a controller that resets itself. */
ZTEST(be_conf_errors, test_recovery_after_the_chip_resets_itself)
{
	recovers_after(BE_CONF_CHIP_SELF_RESET);
}

/* errors.h, -ETIMEDOUT: no chip fault, and a stop and a start end in a working backend. */
ZTEST(be_conf_errors, test_recovery_after_no_answer)
{
	int64_t since;

	be_conf_add_card(0, be_conf_id4, sizeof(be_conf_id4));
	be_conf_start();
	(void)be_conf_find();
	be_conf_target.fault(0, BE_CONF_FAULT_SILENT);
	zassert_equal(be_conf_exchange_once(), -ETIMEDOUT);
	be_conf_target.fault(0, BE_CONF_FAULT_NONE);
	since = k_uptime_get();
	zassert_ok(api()->stop(BE_CONF_BE));
	card_added = true;
	work_again(since);
}

/* errors.h and xfer.h: silence is -ETIMEDOUT, a damaged answer -EBADMSG; neither is a chip fault.
 */
ZTEST(be_conf_errors, test_t2t_silent_and_damaged)
{
	uint8_t rx[BE_CONF_READ_LEN];

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	(void)be_conf_find();
	be_conf_target.fault(0, BE_CONF_FAULT_SILENT);
	zassert_equal(be_conf_t2t_read(0U, rx), -ETIMEDOUT);
	be_conf_target.fault(0, BE_CONF_FAULT_NONE);
	be_conf_target.fault(0, BE_CONF_FAULT_CORRUPT);
	zassert_equal(be_conf_t2t_read(0U, rx), -EBADMSG);
	be_conf_target.fault(0, BE_CONF_FAULT_NONE);
	zassert_ok(be_conf_t2t_read(0U, rx));
}

/*
 * xfer.h: after -ETIMEDOUT, -EBADMSG or -EPROTO on an ISO-DEP target every
 * exchange is -EPROTO and sends nothing until it is released and found again.
 */
ZTEST(be_conf_errors, test_isodep_failure_ends_session)
{
	static const enum be_conf_fault faults[] = {BE_CONF_FAULT_SILENT, BE_CONF_FAULT_CORRUPT};
	static const int codes[] = {-ETIMEDOUT, -EBADMSG};

	BE_CONF_NEED(be_conf_isodep());
	zassert_ok(be_conf_target.add_t4t(0, &be_conf_target.t4t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	be_conf_start();
	for (size_t i = 0; i < ARRAY_SIZE(faults); i++) {
		uint8_t rx[64];
		size_t n;
		uint8_t bits;
		uint32_t apdus;

		(void)be_conf_find();
		be_conf_target.fault(0, faults[i]);
		/* A backend that sends again on its own needs time for its tries at a slow tick. */
		zassert_equal(be_conf_xchg_within(be_conf_select_app, sizeof(be_conf_select_app),
						  rx, sizeof(rx), &n, &bits, K_SECONDS(1)),
			      codes[i], "case %zu", i);
		be_conf_target.fault(0, BE_CONF_FAULT_NONE);
		apdus = be_conf_target.t4t[0].exchanges;
		zassert_equal(be_conf_xchg(be_conf_select_app, sizeof(be_conf_select_app), rx,
					   sizeof(rx), &n, &bits),
			      -EPROTO, "case %zu", i);
		zassert_equal(be_conf_target.t4t[0].exchanges, apdus, "an APDU was sent");
		zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_DROP));
	}
	(void)be_conf_find();
	be_conf_expect_select_app();
}

/*
 * errors.h, -ENOTCONN, and rw.h: a target that has left shows as -ETIMEDOUT or
 * -ENOTCONN; backend.h deactivate(): one that has left is not an error. It is
 * not found again until it comes back.
 */
ZTEST(be_conf_errors, test_target_leaves)
{
	uint8_t rx[64];
	size_t n;
	uint8_t bits;
	int ret;

	zassert_ok(be_conf_target.add_t2t(0, &be_conf_target.t2t[0], be_conf_id4,
					  sizeof(be_conf_id4)));
	if (be_conf_isodep()) {
		zassert_ok(be_conf_target.add_t4t(1, &be_conf_target.t4t[1], be_conf_id7,
						  sizeof(be_conf_id7)));
		be_conf_target.remove(1);
	}
	be_conf_start();
	(void)be_conf_find();
	be_conf_target.remove(0);
	ret = be_conf_t2t_read(0U, rx);
	zassert_true(ret == -ETIMEDOUT || ret == -ENOTCONN, "%d", ret);
	zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_SLEEP));
	be_conf_expect_quiet();

	if (!be_conf_isodep()) {
		/* The ISO-DEP half of the case has nothing to run on. */
		return;
	}
	be_conf_target.give_back(1);
	(void)be_conf_find();
	be_conf_target.remove(1);
	ret = be_conf_xchg(be_conf_select_app, sizeof(be_conf_select_app), rx, sizeof(rx), &n,
			   &bits);
	zassert_true(ret == -ETIMEDOUT || ret == -ENOTCONN, "%d", ret);
	ret = api()->presence(BE_CONF_BE);
	if (be_conf_target.presence_asks) {
		zassert_equal(ret, -ENOTCONN);
	} else {
		zassert_true(ret == -ENOTCONN || ret == -EAGAIN, "%d", ret);
	}
	zassert_ok(api()->deactivate(BE_CONF_BE, NFCS_RELEASE_SLEEP));
	be_conf_expect_quiet();
}
