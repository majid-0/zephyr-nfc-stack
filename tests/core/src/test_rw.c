/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Reader/writer calls on the active target. */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "test_common.h"

static const uint8_t cmd[] = {0x30, 0x04};
static const uint8_t answer[] = {0xDE, 0xAD, 0xBE, 0xEF};

static struct nfcs_xfer make_xfer(uint8_t *rx, size_t rx_cap)
{
	struct nfcs_xfer xfer = {
		.tx = cmd,
		.tx_len = sizeof(cmd),
		.rx = rx,
		.rx_cap = rx_cap,
		.timeout = K_MSEC(10),
	};

	return xfer;
}

ZTEST(rw, test_calls_need_an_active_target)
{
	uint8_t rx[8];
	struct nfcs_xfer xfer = make_xfer(rx, sizeof(rx));

	/* Not started: the state does not allow the call (errors.h). */
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -EBUSY);
	zassert_equal(nfcs_rw_presence(&test_stack), -EBUSY);
	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP), -EBUSY);

	/* Started, nothing found yet: no session. */
	zassert_equal(nfcs_start(&test_stack, &test_poll_a), 0);
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -ENOTCONN);
	zassert_equal(nfcs_rw_presence(&test_stack), -ENOTCONN);
	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP), -ENOTCONN);
}

ZTEST(rw, test_calls_reject_bad_arguments)
{
	uint8_t rx[8];
	size_t len;

	zassert_equal(nfcs_rw_exchange(NULL, NULL), -EINVAL);
	zassert_equal(nfcs_rw_exchange(&test_stack, NULL), -EINVAL);
	zassert_equal(nfcs_rw_presence(NULL), -EINVAL);
	zassert_equal(nfcs_rw_release(NULL, NFCS_RELEASE_DROP), -EINVAL);
	zassert_equal(nfcs_rw_release(&test_stack, (enum nfcs_release)99), -EINVAL);
	zassert_equal(nfcs_rw_read_ndef(&test_stack, NULL, sizeof(rx), &len), -EINVAL);
	zassert_equal(nfcs_rw_write_ndef(&test_stack, rx, 0U), -EINVAL);
}

ZTEST(rw, test_exchange_reaches_the_target_and_returns_its_answer)
{
	static const struct nfcs_script_step steps[] = {
		{.tx = cmd, .tx_len = sizeof(cmd), .rx = answer, .rx_len = sizeof(answer)},
	};
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 64U);
	uint8_t rx[8];
	struct nfcs_xfer xfer = make_xfer(rx, sizeof(rx));

	test_start_with_target();
	test_fake->script = &script;

	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), 0);
	zassert_equal(test_fake->exchanges, 1U);
	zassert_equal(xfer.rx_len, sizeof(answer));
	zassert_mem_equal(rx, answer, sizeof(answer));
	zassert_true(nfcs_script_done(&script));
}

ZTEST(rw, test_exchange_checks_the_command_before_it_reaches_the_chip)
{
	static const uint8_t long_cmd[65];
	struct nfcs_script script = {0};
	uint8_t rx[8];
	struct nfcs_xfer xfer = make_xfer(rx, sizeof(rx));

	test_start_with_target();
	test_fake->script = &script;

	/* The target accepts 64 bytes. */
	xfer.tx = long_cmd;
	xfer.tx_len = sizeof(long_cmd);
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -EMSGSIZE);

	xfer = make_xfer(rx, sizeof(rx));
	xfer.timeout = K_FOREVER;
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -EINVAL);

	zassert_equal(test_fake->exchanges, 0U);
}

ZTEST(rw, test_exchange_passes_a_target_error_through_and_keeps_the_target)
{
	static const struct nfcs_script_step steps[] = {
		{.tx = cmd, .tx_len = sizeof(cmd), .ret = -ETIMEDOUT},
		{.tx = cmd, .tx_len = sizeof(cmd), .ret = -EBADMSG},
		{.tx = cmd, .tx_len = sizeof(cmd), .rx = answer, .rx_len = sizeof(answer)},
	};
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 64U);
	uint8_t rx[8];
	struct nfcs_xfer xfer = make_xfer(rx, sizeof(rx));

	test_start_with_target();
	test_fake->script = &script;

	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -ETIMEDOUT);
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), -EBADMSG);
	zassert_equal(nfcs_rw_exchange(&test_stack, &xfer), 0);
	zassert_true(nfcs_script_done(&script));
}

ZTEST(rw, test_presence_reports_the_three_outcomes)
{
	test_start_with_target();

	zassert_equal(nfcs_rw_presence(&test_stack), 0);

	test_fake->presence_ret = -ENOTCONN;
	zassert_equal(nfcs_rw_presence(&test_stack), -ENOTCONN);

	test_fake->presence_ret = -EAGAIN;
	zassert_equal(nfcs_rw_presence(&test_stack), -EAGAIN);
}

ZTEST(rw, test_release_resumes_discovery)
{
	struct nfcs_event event;

	test_start_with_target();

	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_SLEEP), 0);
	zassert_equal(test_fake->deactivates, 1U);
	zassert_equal(test_fake->last_release, NFCS_RELEASE_SLEEP);

	/* The target is gone and the pump waits for the next one. */
	zassert_equal(nfcs_rw_presence(&test_stack), -ENOTCONN);
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EAGAIN);
}

/* stack.h, "After -EIO": only nfcs_stop() is legal, then nfcs_start(). */
ZTEST(rw, test_a_release_that_fails_with_eio_leaves_only_stop)
{
	struct nfcs_event event;

	test_start_with_target();

	test_fake->deactivate_ret = -EIO;
	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP), -EIO);
	zassert_equal(test_fake->deactivates, 1U);
	zassert_equal(nfcs_rw_presence(&test_stack), -EBUSY);
	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP), -EBUSY);
	zassert_equal(test_fake->deactivates, 1U, "refused before the backend");
	zassert_equal(nfcs_process(&test_stack, &event, K_NO_WAIT), -EBUSY);

	zassert_equal(nfcs_stop(&test_stack), 0);
	fake_backend_reset(test_fake);
	test_start_with_target();
	zassert_equal(nfcs_rw_release(&test_stack, NFCS_RELEASE_DROP), 0);
	zassert_equal(test_fake->last_release, NFCS_RELEASE_DROP);
}

ZTEST_SUITE(rw, NULL, NULL, test_before, NULL, NULL);
