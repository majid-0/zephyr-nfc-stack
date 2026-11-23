/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "xfer_check.h"

static const uint8_t cmd[] = {0x01, 0x02, 0x03};

static struct nfcs_xfer good_xfer(uint8_t *rx, size_t rx_cap)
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

ZTEST(xfer_check, test_accepts_a_complete_exchange)
{
	uint8_t rx[4];
	struct nfcs_xfer xfer = good_xfer(rx, sizeof(rx));

	zassert_equal(nfcs_xfer_check(&xfer, 16U), 0);
}

ZTEST(xfer_check, test_rejects_missing_command)
{
	uint8_t rx[4];
	struct nfcs_xfer xfer = good_xfer(rx, sizeof(rx));

	zassert_equal(nfcs_xfer_check(NULL, 16U), -EINVAL);

	xfer.tx = NULL;
	zassert_equal(nfcs_xfer_check(&xfer, 16U), -EINVAL);

	xfer = good_xfer(rx, sizeof(rx));
	xfer.tx_len = 0U;
	zassert_equal(nfcs_xfer_check(&xfer, 16U), -EINVAL);
}

ZTEST(xfer_check, test_rejects_unbounded_and_zero_timeouts)
{
	uint8_t rx[4];
	struct nfcs_xfer xfer = good_xfer(rx, sizeof(rx));

	xfer.timeout = K_NO_WAIT;
	zassert_equal(nfcs_xfer_check(&xfer, 16U), -EINVAL);

	xfer.timeout = K_FOREVER;
	zassert_equal(nfcs_xfer_check(&xfer, 16U), -EINVAL);
}

ZTEST(xfer_check, test_rejects_unknown_flags)
{
	uint8_t rx[4];
	struct nfcs_xfer xfer = good_xfer(rx, sizeof(rx));

	xfer.flags = BIT(31);
	zassert_equal(nfcs_xfer_check(&xfer, 16U), -EINVAL);
}

ZTEST(xfer_check, test_answer_buffer_is_optional_only_without_answer)
{
	struct nfcs_xfer xfer = good_xfer(NULL, 0U);

	zassert_equal(nfcs_xfer_check(&xfer, 16U), -EINVAL);

	xfer.flags = NFCS_XFER_NO_RX;
	zassert_equal(nfcs_xfer_check(&xfer, 16U), 0);
}

ZTEST(xfer_check, test_rejects_a_command_longer_than_the_target_accepts)
{
	uint8_t rx[4];
	struct nfcs_xfer xfer = good_xfer(rx, sizeof(rx));

	zassert_equal(nfcs_xfer_check(&xfer, sizeof(cmd)), 0);
	zassert_equal(nfcs_xfer_check(&xfer, sizeof(cmd) - 1U), -EMSGSIZE);
}

ZTEST_SUITE(xfer_check, NULL, NULL, NULL, NULL, NULL);
