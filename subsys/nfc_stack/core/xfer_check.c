/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <errno.h>

#include <zephyr/kernel.h>

#include "xfer_check.h"

int nfcs_xfer_check(const struct nfcs_xfer *xfer, size_t max_xfer)
{
	if ((xfer == NULL) || (xfer->tx == NULL) || (xfer->tx_len == 0U)) {
		return -EINVAL;
	}

	if ((xfer->flags & ~NFCS_XFER_FLAGS_MASK) != 0U) {
		return -EINVAL;
	}

	if (K_TIMEOUT_EQ(xfer->timeout, K_NO_WAIT) || K_TIMEOUT_EQ(xfer->timeout, K_FOREVER)) {
		return -EINVAL;
	}

	if (((xfer->flags & NFCS_XFER_NO_RX) == 0U) &&
	    ((xfer->rx == NULL) || (xfer->rx_cap == 0U))) {
		return -EINVAL;
	}

	if (xfer->tx_len > max_xfer) {
		return -EMSGSIZE;
	}

	return 0;
}
