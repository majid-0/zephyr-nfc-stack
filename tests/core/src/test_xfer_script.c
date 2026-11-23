/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "xfer_script.h"

static const uint8_t cmd_a[] = {0xA0, 0x01};
static const uint8_t cmd_b[] = {0xB0};
static const uint8_t ans_a[] = {0x11, 0x22, 0x33};
static const uint8_t ans_short[] = {0x0A};

static const struct nfcs_script_step steps[] = {
	{.tx = cmd_a, .tx_len = sizeof(cmd_a), .rx = ans_a, .rx_len = sizeof(ans_a)},
	{.tx = cmd_b, .tx_len = sizeof(cmd_b), .rx = ans_short, .rx_len = 1U, .rx_last_bits = 4U},
	{.tx = cmd_a, .tx_len = sizeof(cmd_a), .ret = -ETIMEDOUT},
};

static struct nfcs_xfer make_xfer(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_cap)
{
	struct nfcs_xfer xfer = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = rx_cap,
		.timeout = K_MSEC(10),
	};

	return xfer;
}

ZTEST(xfer_script, test_plays_answers_bit_counts_and_errors_in_order)
{
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 16U);
	nfcs_exchange_fn exchange = nfcs_script_exchange;
	uint8_t rx[8];
	struct nfcs_xfer xfer;

	xfer = make_xfer(cmd_a, sizeof(cmd_a), rx, sizeof(rx));
	zassert_equal(exchange(&script, &xfer), 0);
	zassert_equal(xfer.rx_len, sizeof(ans_a));
	zassert_equal(xfer.rx_last_bits, 0U);
	zassert_mem_equal(rx, ans_a, sizeof(ans_a));
	zassert_false(nfcs_script_done(&script));

	xfer = make_xfer(cmd_b, sizeof(cmd_b), rx, sizeof(rx));
	zassert_equal(exchange(&script, &xfer), 0);
	zassert_equal(xfer.rx_len, 1U);
	zassert_equal(xfer.rx_last_bits, 4U);

	xfer = make_xfer(cmd_a, sizeof(cmd_a), rx, sizeof(rx));
	zassert_equal(exchange(&script, &xfer), -ETIMEDOUT);
	zassert_true(nfcs_script_done(&script));
}

ZTEST(xfer_script, test_a_wrong_command_fails_the_script)
{
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 16U);
	uint8_t rx[8];
	struct nfcs_xfer xfer = make_xfer(cmd_b, sizeof(cmd_b), rx, sizeof(rx));

	zassert_equal(nfcs_script_exchange(&script, &xfer), -EIO);
	zassert_true(script.failed);
	zassert_false(nfcs_script_done(&script));
}

ZTEST(xfer_script, test_a_command_after_the_last_step_fails_the_script)
{
	static const struct nfcs_script_step one[] = {
		{.tx = cmd_b, .tx_len = sizeof(cmd_b), .rx = ans_short, .rx_len = 1U},
	};
	struct nfcs_script script = NFCS_SCRIPT_INIT(one, 16U);
	uint8_t rx[8];
	struct nfcs_xfer xfer = make_xfer(cmd_b, sizeof(cmd_b), rx, sizeof(rx));

	zassert_equal(nfcs_script_exchange(&script, &xfer), 0);
	zassert_true(nfcs_script_done(&script));
	zassert_equal(nfcs_script_exchange(&script, &xfer), -EIO);
	zassert_false(nfcs_script_done(&script));
}

ZTEST(xfer_script, test_an_answer_that_does_not_fit_is_reported)
{
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 16U);
	uint8_t rx[2];
	struct nfcs_xfer xfer = make_xfer(cmd_a, sizeof(cmd_a), rx, sizeof(rx));

	zassert_equal(nfcs_script_exchange(&script, &xfer), -EMSGSIZE);
}

ZTEST(xfer_script, test_bad_arguments_do_not_consume_a_step)
{
	struct nfcs_script script = NFCS_SCRIPT_INIT(steps, 1U);
	uint8_t rx[8];
	struct nfcs_xfer xfer = make_xfer(cmd_a, sizeof(cmd_a), rx, sizeof(rx));

	zassert_equal(nfcs_script_exchange(&script, &xfer), -EMSGSIZE);
	zassert_equal(script.next, 0U);
	zassert_false(script.failed);
}

ZTEST_SUITE(xfer_script, NULL, NULL, NULL, NULL, NULL);
