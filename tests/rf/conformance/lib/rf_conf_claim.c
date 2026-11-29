/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 7.6.2, Table 28 (the length of
 *          Protocol Info in SENSB_RES)
 */

/* Claim and release, the owner thread, the state rules and the order of the checks. */

#include <errno.h>

#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "rf_conf.h"

/* Results of every owner-only call made from one thread. */
struct all_calls {
	int ret[RF_CONF_OP_COUNT];
};

/* Valid arguments for every call; only who calls and the state decide. */
static int call_op(enum rf_conf_op op)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static uint8_t rx[8];
	static const uint8_t tx[2] = {0x30, 0x00};
	struct nfcs_rf_frame frame;
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};

	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));
	if (frame.fwt_fc == 0U) {
		frame.fwt_fc = 1U;
	}

	switch (op) {
	case RF_CONF_OP_CLAIM:
		return nfcs_rf_claim(rf);
	case RF_CONF_OP_RELEASE:
		return nfcs_rf_release(rf);
	case RF_CONF_OP_SET_MODE:
		return nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
					NFCS_BITRATE_106);
	case RF_CONF_OP_RESET:
		return nfcs_rf_reset(rf);
	case RF_CONF_OP_CHIP_RESET:
		return nfcs_rf_chip_reset(rf);
	case RF_CONF_OP_FIELD:
		return nfcs_rf_field(rf, false);
	case RF_CONF_OP_TRANSCEIVE:
		return nfcs_rf_transceive(rf, &frame);
	case RF_CONF_OP_LPCD_WAIT:
		return nfcs_rf_lpcd_wait(rf, K_NO_WAIT);
	case RF_CONF_OP_LISTEN_START_A:
	case RF_CONF_OP_LISTEN_START_B:
	case RF_CONF_OP_LISTEN_START_F:
	case RF_CONF_OP_LISTEN_START_V:
		return rf_conf_listen_start((enum nfcs_tech)(op - RF_CONF_OP_LISTEN_START_A), NULL,
					    0U);
	case RF_CONF_OP_LISTEN_WAIT:
		return nfcs_rf_listen_wait(rf, &evt, K_NO_WAIT);
	case RF_CONF_OP_LISTEN_SEND:
		return nfcs_rf_listen_send(rf, &frame);
	case RF_CONF_OP_LISTEN_SKIP:
		return nfcs_rf_listen_skip(rf, NFCS_RF_LISTEN_KEEP);
	default:
		return nfcs_rf_listen_stop(rf);
	}
}

/* Release and listen stop from another thread take the claim (rf.h, Run context). */
static bool takes_the_claim(enum rf_conf_op op)
{
	return (op == RF_CONF_OP_RELEASE) || (op == RF_CONF_OP_LISTEN_STOP);
}

/* Every call that another thread cannot make; the two that take the claim are left out. */
static int all_calls_fn(void *arg)
{
	struct all_calls *r = arg;

	for (int op = 0; op < RF_CONF_OP_COUNT; op++) {
		if (!takes_the_claim((enum rf_conf_op)op)) {
			r->ret[op] = call_op((enum rf_conf_op)op);
		}
	}
	return 0;
}

static int listen_stop_fn(void *arg)
{
	ARG_UNUSED(arg);
	return nfcs_rf_listen_stop(rf_conf_rf());
}

/* listen_stop, then reset as the new owner, then release, all from one other thread. */
static int listen_stop_then_own_fn(void *arg)
{
	int *rets = arg;

	rets[0] = nfcs_rf_listen_stop(rf_conf_rf());
	rets[1] = nfcs_rf_reset(rf_conf_rf());
	return 0;
}

/* For rf_conf_later(): release and listen stop while the owner is blocked, then end its call. */
static int stop_while_blocked_fn(void *arg)
{
	int *rets = arg;

	rets[0] = nfcs_rf_release(rf_conf_rf());
	rets[1] = nfcs_rf_listen_stop(rf_conf_rf());
	nfcs_rf_abort(rf_conf_rf());
	return 0;
}

static int claim_fn(void *arg)
{
	ARG_UNUSED(arg);
	return nfcs_rf_claim(rf_conf_rf());
}

static int release_fn(void *arg)
{
	ARG_UNUSED(arg);
	return nfcs_rf_release(rf_conf_rf());
}

static int claim_release_fn(void *arg)
{
	int *second = arg;
	int ret = nfcs_rf_claim(rf_conf_rf());

	*second = nfcs_rf_release(rf_conf_rf());
	return ret;
}

ZTEST(rf_conf, test_null_handle_and_pointers_are_einval)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint8_t rx[4];
	struct nfcs_rf_frame frame = {0};
	struct nfcs_rf_listen_evt evt = {.rx = rx, .rx_cap = sizeof(rx)};

	zassert_equal(nfcs_rf_claim(NULL), -EINVAL);
	zassert_equal(nfcs_rf_release(NULL), -EINVAL);
	zassert_equal(nfcs_rf_set_mode(NULL, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      -EINVAL);
	zassert_equal(nfcs_rf_reset(NULL), -EINVAL);
	zassert_equal(nfcs_rf_chip_reset(NULL), -EINVAL);
	zassert_equal(nfcs_rf_field(NULL, true), -EINVAL);
	zassert_equal(nfcs_rf_transceive(NULL, &frame), -EINVAL);
	zassert_equal(nfcs_rf_lpcd_wait(NULL, K_NO_WAIT), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_a(NULL, rf_conf_default_id(NFCS_TECH_A), 0U), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_b(NULL, rf_conf_default_id(NFCS_TECH_B)), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_f(NULL, rf_conf_default_id(NFCS_TECH_F)), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_v(NULL, rf_conf_default_id(NFCS_TECH_V)), -EINVAL);
	zassert_equal(nfcs_rf_listen_wait(NULL, &evt, K_NO_WAIT), -EINVAL);
	zassert_equal(nfcs_rf_listen_send(NULL, &frame), -EINVAL);
	zassert_equal(nfcs_rf_listen_skip(NULL, NFCS_RF_LISTEN_KEEP), -EINVAL);
	zassert_equal(nfcs_rf_listen_stop(NULL), -EINVAL);
	nfcs_rf_abort(NULL);

	/* A NULL pointer argument comes first, before the operation, owner and state checks. */
	zassert_equal(nfcs_rf_transceive(rf, NULL), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_a(rf, NULL, 0U), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_b(rf, NULL), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_f(rf, NULL), -EINVAL);
	zassert_equal(nfcs_rf_listen_start_v(rf, NULL), -EINVAL);
	zassert_equal(nfcs_rf_listen_wait(rf, NULL, K_NO_WAIT), -EINVAL);
	zassert_equal(nfcs_rf_listen_send(rf, NULL), -EINVAL);
	zassert_equal(rf_conf_calls(), 0U);
}

/* rf.h nfcs_rf_listen_start_b(): a Protocol Info of 1, 2 or 5 bytes (Digital 2.3 Table 28). */
ZTEST(rf_conf, test_listen_start_b_protocol_info_length_is_einval)
{
	const struct nfcs_listen_b *def = rf_conf_default_id(NFCS_TECH_B);
	struct nfcs_listen_b id = *def;
	static const uint8_t bad[] = {1U, 2U, 5U};
	unsigned int calls;

	rf_conf_listen_mode(NFCS_TECH_B);
	calls = rf_conf_calls();
	for (size_t i = 0; i < ARRAY_SIZE(bad); i++) {
		id.protocol_info_len = bad[i];
		zassert_equal(nfcs_rf_listen_start_b(rf_conf_rf(), &id), -EINVAL, "%u bytes",
			      bad[i]);
	}
	zassert_equal(rf_conf_calls(), calls);
}

/*
 * rf.h, Checks: the owner and the state come before the arguments, so a
 * malformed identity on an unclaimed radio is -EBUSY. Findings item 27: the
 * Protocol Info length was judged first.
 */
ZTEST(rf_conf, test_listen_start_b_checks_the_owner_before_protocol_info)
{
	struct nfcs_listen_b id = *(const struct nfcs_listen_b *)rf_conf_default_id(NFCS_TECH_B);

	RF_CONF_NEED(rf_conf_has_op(RF_CONF_OP_LISTEN_START_B));
	id.protocol_info_len = 2U;
	zassert_equal(nfcs_rf_listen_start_b(rf_conf_rf(), &id), -EBUSY);
	zassert_equal(rf_conf_calls(), 0U);
}

ZTEST(rf_conf, test_claim_then_claim_again_is_ebusy)
{
	rf_conf_claim();
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), -EBUSY);
	zassert_equal(rf_conf_other(claim_fn, NULL), -EBUSY);
}

ZTEST(rf_conf, test_claim_without_direct_claim_is_enotsup)
{
	RF_CONF_NEED(!nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM));
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), -ENOTSUP);
	zassert_equal(rf_conf_calls(), 0U);
}

ZTEST(rf_conf, test_claim_leaves_no_mode_and_field_off)
{
	rf_conf_claim();
	zassert_equal(call_op(RF_CONF_OP_TRANSCEIVE),
		      rf_conf_has_op(RF_CONF_OP_TRANSCEIVE) ? -EBUSY : -ENOTSUP);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true),
		      rf_conf_has_op(RF_CONF_OP_FIELD) ? -EBUSY : -ENOTSUP);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}
}

ZTEST(rf_conf, test_claim_failure_leaves_it_unclaimed)
{
	rf_conf_claim();
	zassert_equal(nfcs_rf_release(rf_conf_rf()), 0);
	RF_CONF_NEED_PEER(fail_next);

	rf_conf_peer()->fail_next(RF_CONF_OP_CLAIM, -EIO);
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), -EIO);
	zassert_equal(nfcs_rf_release(rf_conf_rf()), -EALREADY);
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), 0);
}

ZTEST(rf_conf, test_claim_enodev_leaves_it_unclaimed)
{
	rf_conf_claim();
	zassert_equal(nfcs_rf_release(rf_conf_rf()), 0);
	RF_CONF_NEED_PEER(fail_next);
	RF_CONF_NEED((rf_conf_target.flags & RF_CONF_CLAIM_ENODEV) != 0U);

	rf_conf_peer()->fail_next(RF_CONF_OP_CLAIM, -ENODEV);
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), -ENODEV);
	zassert_equal(nfcs_rf_release(rf_conf_rf()), -EALREADY);
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), 0);
}

ZTEST(rf_conf, test_every_call_from_another_thread_is_ebusy)
{
	static struct all_calls r;
	bool poll_a = nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U;
	unsigned int calls;
	unsigned int violations;

	if (poll_a) {
		rf_conf_poll(NFCS_TECH_A);
	} else {
		rf_conf_claim();
	}
	calls = rf_conf_calls();
	violations = (rf_conf_peer()->violations != NULL) ? rf_conf_peer()->violations() : 0U;
	zassert_equal(rf_conf_other(all_calls_fn, &r), 0);
	for (int op = 0; op < RF_CONF_OP_COUNT; op++) {
		int want = rf_conf_has_op((enum rf_conf_op)op) ? -EBUSY : -ENOTSUP;

		if (takes_the_claim((enum rf_conf_op)op)) {
			continue;
		}
		zassert_equal(r.ret[op], want, "op %d returned %d", op, r.ret[op]);
	}
	zassert_equal(rf_conf_calls(), calls, "a call from another thread reached the provider");
	if (rf_conf_peer()->violations != NULL) {
		zassert_equal(rf_conf_peer()->violations(), violations);
	}
	/* The owner still holds a working radio. */
	if (poll_a) {
		if (rf_conf_peer()->field_on != NULL) {
			zassert_true(rf_conf_peer()->field_on());
		}
		zassert_equal(nfcs_rf_field(rf_conf_rf(), false), 0);
	} else {
		zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	}
}

ZTEST(rf_conf, test_every_call_on_an_unclaimed_radio_is_ebusy)
{
	static struct all_calls r;

	for (int op = RF_CONF_OP_SET_MODE; op < RF_CONF_OP_COUNT; op++) {
		int want = rf_conf_has_op((enum rf_conf_op)op) ? -EBUSY : -ENOTSUP;

		r.ret[op] = call_op((enum rf_conf_op)op);
		zassert_equal(r.ret[op], want, "op %d returned %d", op, r.ret[op]);
	}
	zassert_equal(rf_conf_calls(), 0U);
}

ZTEST(rf_conf, test_release_rules)
{
	int second = 0;

	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM));
	/* Unclaimed: -EALREADY, from any thread. */
	zassert_equal(nfcs_rf_release(rf_conf_rf()), -EALREADY);
	zassert_equal(rf_conf_other(release_fn, NULL), -EALREADY);

	rf_conf_claim();
	zassert_equal(nfcs_rf_release(rf_conf_rf()), 0);
	zassert_equal(nfcs_rf_release(rf_conf_rf()), -EALREADY);

	/* Released, another thread can take it. */
	zassert_equal(rf_conf_other(claim_release_fn, &second), 0);
	zassert_equal(second, 0);
}

ZTEST(rf_conf, test_release_from_another_thread_takes_the_claim)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	bool poll_a = nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U;
	unsigned int calls;

	if (poll_a) {
		rf_conf_poll(NFCS_TECH_A);
	} else {
		rf_conf_claim();
	}
	/* The owner is in no call: the other thread releases. */
	zassert_equal(rf_conf_other(release_fn, NULL), 0);
	if (poll_a && (rf_conf_peer()->field_on != NULL)) {
		zassert_false(rf_conf_peer()->field_on());
	}
	/* The former owner owns nothing, and its calls reach nothing; the radio is free. */
	calls = rf_conf_calls();
	zassert_equal(nfcs_rf_reset(rf), -EBUSY);
	zassert_equal(nfcs_rf_release(rf), -EALREADY);
	zassert_equal(rf_conf_calls(), calls);
	rf_conf_no_violations();
	zassert_equal(nfcs_rf_claim(rf), 0);
	zassert_equal(nfcs_rf_reset(rf), 0);
}

ZTEST(rf_conf, test_listen_stop_from_another_thread_takes_the_claim)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	int rets[2] = {-1, -1};

	RF_CONF_NEED(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) != 0U);
	RF_CONF_NEED(nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD));
	rf_conf_listening(NFCS_TECH_A);

	/* The other thread stops the listener and is then the owner. */
	zassert_equal(rf_conf_other(listen_stop_then_own_fn, rets), 0);
	zassert_equal(rets[0], 0);
	zassert_equal(rets[1], 0, "the new owner's reset gave %d", rets[1]);
	if (rf_conf_peer()->listener != NULL) {
		zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_OFF);
	}
	/* The former owner's calls are -EBUSY. */
	zassert_equal(rf_conf_listen_start(NFCS_TECH_A, NULL, 0U), -EBUSY);
	zassert_equal(nfcs_rf_reset(rf), -EBUSY);
	rf_conf_no_violations();

	/* The owner thread has ended; this thread takes the claim back the same way. */
	zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
	zassert_equal(nfcs_rf_reset(rf), 0);
	zassert_equal(nfcs_rf_release(rf), 0);

	/* Not claimed: listen stop from another thread takes nothing. */
	zassert_equal(rf_conf_other(listen_stop_fn, NULL), -EBUSY);
}

ZTEST(rf_conf, test_stop_from_another_thread_during_a_call_is_ebusy)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	struct nfcs_rf_listen_evt evt;
	struct nfcs_rf_frame frame;
	static uint8_t rx[8];
	static const uint8_t tx[2] = {0x30, 0x00};
	int rets[2] = {0, 0};
	int ret;

	if ((nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U) &&
	    (rf_conf_peer()->answer != NULL)) {
		rf_conf_poll(NFCS_TECH_A);
		rf_conf_answer(RF_CONF_ANS_HOLD, NULL, 0U);
		rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));
		rf_conf_later(stop_while_blocked_fn, rets, 20U);
		ret = nfcs_rf_transceive(rf, &frame);
	} else {
		RF_CONF_NEED(nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) != 0U);
		RF_CONF_NEED(nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD));
		rf_conf_listening(NFCS_TECH_A);
		evt = (struct nfcs_rf_listen_evt){.rx = rx, .rx_cap = sizeof(rx)};
		rf_conf_later(stop_while_blocked_fn, rets, 20U);
		ret = nfcs_rf_listen_wait(rf, &evt, K_SECONDS(3));
	}
	zassert_equal(rf_conf_join(), 0);
	zassert_equal(ret, -ECANCELED, "the owner's call ended with %d", ret);
	zassert_equal(rets[0], -EBUSY, "release during a call gave %d", rets[0]);
	zassert_equal(rets[1], rf_conf_has_op(RF_CONF_OP_LISTEN_STOP) ? -EBUSY : -ENOTSUP,
		      "listen stop during a call gave %d", rets[1]);
	/* The owner still owns the radio. */
	zassert_equal(nfcs_rf_reset(rf), 0);
	rf_conf_no_violations();
}

ZTEST(rf_conf, test_release_after_eio_still_releases)
{
	int second = -1;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED_PEER(fail_next);

	rf_conf_peer()->fail_next(RF_CONF_OP_RELEASE, -EIO);
	zassert_equal(nfcs_rf_release(rf_conf_rf()), -EIO);
	zassert_equal(nfcs_rf_release(rf_conf_rf()), -EALREADY);
	/* Released: this thread or another can take it again. */
	zassert_equal(rf_conf_other(claim_release_fn, &second), 0);
	zassert_equal(second, 0);
}

ZTEST(rf_conf, test_release_turns_everything_off)
{
	rf_conf_poll(NFCS_TECH_A);
	zassert_equal(nfcs_rf_release(rf_conf_rf()), 0);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}
	rf_conf_claim();
	zassert_equal(call_op(RF_CONF_OP_TRANSCEIVE), -EBUSY);
}

ZTEST(rf_conf, test_transceive_and_field_need_poll_mode_and_field)
{
	uint8_t rx[4];
	static const uint8_t tx[2] = {0x30, 0x00};
	struct nfcs_rf_frame frame;
	enum nfcs_bitrate rate;

	RF_CONF_NEED(nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U);
	rf_conf_claim();
	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));

	/* No mode set. */
	zassert_equal(nfcs_rf_transceive(rf_conf_rf(), &frame), -EBUSY);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY);

	/* Poll mode, field off. */
	rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);
	zassert_equal(nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate),
		      0);
	zassert_equal(nfcs_rf_transceive(rf_conf_rf(), &frame), -EBUSY);

	/* Listen mode. */
	if (nfcs_rf_tiers(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) != 0U) {
		rate = rf_conf_rate(NFCS_RF_ROLE_LISTEN, NFCS_TECH_A);
		zassert_equal(nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_LISTEN, NFCS_TECH_A, rate,
					       rate),
			      0);
		zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY);
		zassert_equal(nfcs_rf_transceive(rf_conf_rf(), &frame), -EBUSY);
	}
	zassert_equal(rf_conf_peer()->sent_count != NULL ? rf_conf_peer()->sent_count() : 0U, 0U);
}

ZTEST(rf_conf, test_set_mode_arguments)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	rf_conf_claim();
	zassert_equal(nfcs_rf_set_mode(rf, (enum nfcs_rf_role)2, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      -EINVAL);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, (enum nfcs_tech)NFCS_TECH_COUNT,
				       NFCS_BITRATE_106, NFCS_BITRATE_106),
		      -EINVAL);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A,
				       (enum nfcs_bitrate)(NFCS_BITRATE_V_26 + 1),
				       NFCS_BITRATE_106),
		      -EINVAL);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_106,
				       (enum nfcs_bitrate)(NFCS_BITRATE_V_26 + 1)),
		      -EINVAL);

	for (int role = 0; role < 2; role++) {
		for (int t = 0; t < NFCS_TECH_COUNT; t++) {
			uint8_t tiers = nfcs_rf_tiers(rf, role, t);
			uint32_t mask = nfcs_rf_limit(rf,
						      (role == NFCS_RF_ROLE_POLL)
							      ? NFCS_RF_LIMIT_POLL_BITRATES
							      : NFCS_RF_LIMIT_LISTEN_BITRATES,
						      t);

			for (int r = 0; r <= NFCS_BITRATE_V_26; r++) {
				bool ok = (tiers & (NFCS_TIER_RF | NFCS_TIER_FRAME)) != 0U &&
					  (mask & BIT(r)) != 0U;
				int ret = nfcs_rf_set_mode(rf, role, t, r, r);

				zassert_equal(ret, ok ? 0 : -ENOTSUP, "role %d tech %d rate %d: %d",
					      role, t, r, ret);
			}
		}
	}
}

ZTEST(rf_conf, test_set_mode_asymmetric_rates)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	rf_conf_claim();
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		uint32_t mask = nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, t);
		int lo;
		int hi;
		int ret;

		if (POPCOUNT(mask) < 2) {
			continue;
		}
		lo = (find_lsb_set(mask) - 1U);
		hi = (int)find_msb_set(mask) - 1;
		/* Two rates of the mask: a provider may refuse the pair, nothing else. */
		ret = nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, t, lo, hi);
		zassert_true(ret == 0 || ret == -ENOTSUP, "tech %d: %d", t, ret);
	}
}

ZTEST(rf_conf, test_set_mode_pair_refused_by_the_provider_keeps_the_mode)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint32_t mask = nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, NFCS_TECH_A);
	static const uint8_t ans[2] = {0x01, 0x02};
	static const uint8_t tx[2] = {0x30, 0x00};
	uint8_t rx[4];
	struct nfcs_rf_frame frame;
	int lo;
	int hi;

	RF_CONF_NEED(POPCOUNT(mask) >= 2);
	RF_CONF_NEED_PEER(fail_next);
	RF_CONF_NEED((rf_conf_target.flags & RF_CONF_FAIL_EXACT) != 0U);
	rf_conf_poll(NFCS_TECH_A);
	lo = (int)find_lsb_set(mask) - 1;
	hi = (int)find_msb_set(mask) - 1;
	/* The chip cannot pair the two rates: refused before anything changes. */
	rf_conf_peer()->fail_next(RF_CONF_OP_SET_MODE, -ENOTSUP);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, lo, hi), -ENOTSUP);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_true(rf_conf_peer()->field_on());
	}
	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(nfcs_rf_transceive(rf, &frame), 0);
}

ZTEST(rf_conf, test_set_mode_change_of_tech_stops_field_and_listener)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	enum nfcs_bitrate rate;
	uint32_t mask;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED_PEER(field_on);

	/* Same role and technology, same rates: the field stays on. */
	rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate), 0);
	zassert_true(rf_conf_peer()->field_on());

	/* A rate change alone keeps the field. */
	mask = nfcs_rf_limit(rf, NFCS_RF_LIMIT_POLL_BITRATES, NFCS_TECH_A);
	if (POPCOUNT(mask) >= 2) {
		int hi = (int)find_msb_set(mask) - 1;

		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, hi, hi), 0);
		zassert_true(rf_conf_peer()->field_on());
	}

	/* Another technology: field off. */
	for (int t = 1; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, t) != 0U) {
			rate = rf_conf_rate(NFCS_RF_ROLE_POLL, t);
			zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, t, rate, rate), 0);
			zassert_false(rf_conf_peer()->field_on());
			break;
		}
	}

	/* Listen to listen on another technology, or to poll: the listener stops. */
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, t) == 0U ||
		    (t == NFCS_TECH_A && !nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD))) {
			continue;
		}
		rate = rf_conf_rate(NFCS_RF_ROLE_LISTEN, t);
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, t, rate, rate), 0);
		zassert_equal(rf_conf_listen_start(t, NULL, 0U), 0);
		/* Same mode again: still listening. */
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, t, rate, rate), 0);
		zassert_equal(rf_conf_listen_start(t, NULL, 0U), -EALREADY);
		rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);
		zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate), 0);
		zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
		if (rf_conf_peer()->listener != NULL) {
			zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_OFF);
		}
		break;
	}
}

ZTEST(rf_conf, test_set_mode_refused_keeps_the_mode)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	static const uint8_t ans[2] = {0x01, 0x02};
	static const uint8_t tx[2] = {0x30, 0x00};
	uint8_t rx[4];
	struct nfcs_rf_frame frame;

	rf_conf_poll(NFCS_TECH_A);
	/* A rate outside the mask: -ENOTSUP, and poll A with the field on stays. */
	zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A, NFCS_BITRATE_V_26,
				       NFCS_BITRATE_V_26),
		      -ENOTSUP);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_true(rf_conf_peer()->field_on());
	}
	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(nfcs_rf_transceive(rf, &frame), 0);
}

ZTEST(rf_conf, test_set_mode_eio_leaves_no_mode)
{
	enum nfcs_bitrate rate;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED_PEER(fail_next);
	rate = rf_conf_rate(NFCS_RF_ROLE_POLL, NFCS_TECH_A);
	rf_conf_peer()->fail_next(RF_CONF_OP_SET_MODE, -EIO);
	zassert_equal(nfcs_rf_set_mode(rf_conf_rf(), NFCS_RF_ROLE_POLL, NFCS_TECH_A, rate, rate),
		      -EIO);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY);
}

ZTEST(rf_conf, test_reset_back_to_claimed)
{
	rf_conf_poll(NFCS_TECH_A);
	zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
	zassert_equal(call_op(RF_CONF_OP_TRANSCEIVE), -EBUSY);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}

	/* -EIO: the state is as after claim all the same. */
	RF_CONF_NEED_PEER(fail_next);
	rf_conf_poll(NFCS_TECH_A);
	rf_conf_peer()->fail_next(RF_CONF_OP_RESET, -EIO);
	zassert_equal(nfcs_rf_reset(rf_conf_rf()), -EIO);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY);
}

ZTEST(rf_conf, test_reset_stops_the_listener)
{
	const struct nfcs_rf *rf = rf_conf_rf();

	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, t) == 0U ||
		    (t == NFCS_TECH_A && !nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD))) {
			continue;
		}
		rf_conf_listening(t);
		zassert_equal(nfcs_rf_reset(rf), 0);
		zassert_equal(nfcs_rf_listen_stop(rf), -EALREADY);
		if (rf_conf_peer()->listener != NULL) {
			zassert_equal(rf_conf_peer()->listener(), RF_CONF_LISTENER_OFF);
		}
		return;
	}
	ztest_test_skip();
}

ZTEST(rf_conf, test_chip_reset)
{
	rf_conf_poll(NFCS_TECH_A);
	zassert_equal(nfcs_rf_chip_reset(rf_conf_rf()), 0);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY);
	if (rf_conf_peer()->field_on != NULL) {
		zassert_false(rf_conf_peer()->field_on());
	}

	RF_CONF_NEED_PEER(fail_next);
	rf_conf_peer()->fail_next(RF_CONF_OP_CHIP_RESET, -EIO);
	zassert_equal(nfcs_rf_chip_reset(rf_conf_rf()), -EIO);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY);
	/* Still the owner. */
	zassert_equal(nfcs_rf_chip_reset(rf_conf_rf()), 0);
}

ZTEST(rf_conf, test_other_eio_keeps_the_state)
{
	uint8_t rx[4];
	static const uint8_t tx[2] = {0x30, 0x00};
	static const uint8_t ans[2] = {0x01, 0x02};
	struct nfcs_rf_frame frame;

	rf_conf_poll(NFCS_TECH_A);
	RF_CONF_NEED_PEER(fail_next);
	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));

	rf_conf_peer()->fail_next(RF_CONF_OP_TRANSCEIVE, -EIO);
	zassert_equal(nfcs_rf_transceive(rf_conf_rf(), &frame), -EIO);
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(nfcs_rf_transceive(rf_conf_rf(), &frame), 0);

	rf_conf_peer()->fail_next(RF_CONF_OP_FIELD, -EIO);
	zassert_equal(nfcs_rf_field(rf_conf_rf(), false), -EIO);
	/*
	 * The field was on before the failed call, so it is still recorded on:
	 * the next field(false) reaches the provider.
	 */
	RF_CONF_NEED_PEER(calls);
	{
		unsigned int calls = rf_conf_calls();

		zassert_equal(nfcs_rf_field(rf_conf_rf(), false), 0);
		zassert_equal(rf_conf_calls(), calls + 1U, "field(false) was taken as idempotent");
	}
}

ZTEST(rf_conf, test_reset_and_chip_reset_other_errors_end_as_after_claim)
{
	static const int errs[2] = {-ENODEV, -ETIMEDOUT};

	RF_CONF_NEED_PEER(fail_next);
	RF_CONF_NEED((rf_conf_target.flags & RF_CONF_FAIL_EXACT) != 0U);
	for (size_t i = 0; i < ARRAY_SIZE(errs); i++) {
		rf_conf_poll(NFCS_TECH_A);
		rf_conf_peer()->fail_next(RF_CONF_OP_RESET, errs[i]);
		zassert_equal(nfcs_rf_reset(rf_conf_rf()), errs[i]);
		zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY, "reset %d", errs[i]);
		rf_conf_poll(NFCS_TECH_A);
		rf_conf_peer()->fail_next(RF_CONF_OP_CHIP_RESET, errs[i]);
		zassert_equal(nfcs_rf_chip_reset(rf_conf_rf()), errs[i]);
		zassert_equal(nfcs_rf_field(rf_conf_rf(), true), -EBUSY, "chip_reset %d", errs[i]);
	}
}

static int isr_ret[2];

static void calls_from_isr(const void *arg)
{
	ARG_UNUSED(arg);
	isr_ret[0] = nfcs_rf_claim(rf_conf_rf());
	isr_ret[1] = nfcs_rf_reset(rf_conf_rf());
}

ZTEST(rf_conf, test_owner_calls_from_an_interrupt_are_ebusy)
{
	RF_CONF_NEED(nfcs_rf_has(rf_conf_rf(), NFCS_RF_FEAT_DIRECT_CLAIM));
	/* Unclaimed: a claim from an interrupt is refused. */
	irq_offload(calls_from_isr, NULL);
	zassert_equal(isr_ret[0], -EBUSY);
	zassert_equal(isr_ret[1], -EBUSY);
	zassert_equal(nfcs_rf_release(rf_conf_rf()), -EALREADY, "claimed from an interrupt");
	/* Claimed by this thread: the interrupt is not the owner. */
	zassert_equal(nfcs_rf_claim(rf_conf_rf()), 0);
	irq_offload(calls_from_isr, NULL);
	zassert_equal(isr_ret[0], -EBUSY);
	zassert_equal(isr_ret[1], -EBUSY);
	zassert_equal(nfcs_rf_reset(rf_conf_rf()), 0);
}

ZTEST(rf_conf, test_check_order)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint8_t rx[4];
	static const uint8_t tx[2] = {0x30, 0x00};
	struct nfcs_rf_frame frame;
	struct nfcs_listen_a bad_a = *(const struct nfcs_listen_a *)rf_conf_default_id(NFCS_TECH_A);

	RF_CONF_NEED(nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A) != 0U);
	rf_conf_claim();
	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));

	/* State before arguments: a malformed frame with no mode set. */
	frame.flags = NFCS_RF_SHORT_FRAME;
	frame.tx_bits = 8U;
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EBUSY);

	/* Arguments before capabilities: an unknown rate on a role and technology it lacks. */
	for (int t = 0; t < NFCS_TECH_COUNT; t++) {
		if (nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, t) == 0U) {
			zassert_equal(nfcs_rf_set_mode(rf, NFCS_RF_ROLE_LISTEN, t,
						       (enum nfcs_bitrate)99, NFCS_BITRATE_106),
				      -EINVAL);
			break;
		}
	}

	/* Arguments before capabilities: a malformed short frame at the frame tier only. */
	rf_conf_poll(NFCS_TECH_A);
	if ((nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A) & NFCS_TIER_RF) == 0U) {
		zassert_equal(nfcs_rf_transceive(rf, &frame), -EINVAL);
	}
	/* Caller parity without tx_par, on a radio without the feature: -EINVAL. */
	frame = (struct nfcs_rf_frame){.flags = NFCS_RF_CALLER_PARITY,
				       .tx = tx,
				       .tx_bits = 16U,
				       .fwt_fc = rf_conf_fwt(),
				       .rx = rx,
				       .rx_cap = sizeof(rx),
				       .rx_par = rx};
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EINVAL);

	/* Arguments, capabilities and state before a pending abort. */
	nfcs_rf_abort(rf);
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EINVAL);
	frame.tx_par = tx;
	if (!nfcs_rf_has(rf, NFCS_RF_FEAT_POLL_CALLER_PARITY) ||
	    (nfcs_rf_tiers(rf, NFCS_RF_ROLE_POLL, NFCS_TECH_A) & NFCS_TIER_RF) == 0U) {
		zassert_equal(nfcs_rf_transceive(rf, &frame), -ENOTSUP);
	}
	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));
	frame.tx_bits = 8U * (nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_A) + 1U);
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EMSGSIZE);
	zassert_equal(nfcs_rf_field(rf, true), -ECANCELED);
	zassert_equal(nfcs_rf_lpcd_wait(rf, K_NO_WAIT),
		      rf_conf_has_op(RF_CONF_OP_LPCD_WAIT) ? -EBUSY : -ENOTSUP);

	/* State before arguments in listen: listening already, and a bad NFCID1 length. */
	if (nfcs_rf_tiers(rf, NFCS_RF_ROLE_LISTEN, NFCS_TECH_A) != 0U &&
	    nfcs_rf_has(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD)) {
		rf_conf_listening(NFCS_TECH_A);
		bad_a.nfcid1_len = 5U;
		zassert_equal(nfcs_rf_listen_start_a(rf, &bad_a, 0U), -EALREADY);
	}
}

ZTEST(rf_conf, test_failed_checks_change_nothing)
{
	const struct nfcs_rf *rf = rf_conf_rf();
	uint8_t rx[4];
	static const uint8_t tx[2] = {0x30, 0x00};
	static const uint8_t ans[2] = {0xAA, 0x55};
	struct nfcs_rf_frame frame;
	unsigned int calls;

	rf_conf_poll(NFCS_TECH_A);
	calls = rf_conf_calls();
	rf_conf_frame(&frame, tx, sizeof(tx), rx, sizeof(rx));

	frame.flags = RF_CONF_UNKNOWN_FLAG;
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EINVAL);
	frame.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC;
	frame.fwt_fc = 0U;
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EINVAL);
	frame.fwt_fc = rf_conf_fwt();
	frame.tx_bits = 8U * (nfcs_rf_limit(rf, NFCS_RF_LIMIT_MAX_FRAME, NFCS_TECH_A) + 1U);
	zassert_equal(nfcs_rf_transceive(rf, &frame), -EMSGSIZE);
	zassert_equal(nfcs_rf_set_mode(rf, (enum nfcs_rf_role)7, NFCS_TECH_A, NFCS_BITRATE_106,
				       NFCS_BITRATE_106),
		      -EINVAL);
	zassert_equal(nfcs_rf_claim(rf), -EBUSY);
	zassert_equal(rf_conf_calls(), calls, "a failed check reached the provider");
	if (rf_conf_peer()->sent_count != NULL) {
		zassert_equal(rf_conf_peer()->sent_count(), 0U);
	}

	/* The radio is as before: poll mode, field on. */
	if (rf_conf_peer()->field_on != NULL) {
		zassert_true(rf_conf_peer()->field_on());
	}
	frame.tx_bits = 16U;
	rf_conf_answer(RF_CONF_ANS_OK, ans, 16U);
	zassert_equal(nfcs_rf_transceive(rf, &frame), 0);
}
