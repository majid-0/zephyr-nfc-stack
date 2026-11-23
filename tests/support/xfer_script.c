/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

#include <errno.h>
#include <string.h>

#include "xfer_check.h"
#include "xfer_script.h"

int nfcs_script_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	struct nfcs_script *script = ctx;
	const struct nfcs_script_step *step;
	int ret;

	if (script == NULL) {
		return -EINVAL;
	}

	ret = nfcs_xfer_check(xfer, script->max_xfer);
	if (ret != 0) {
		return ret;
	}

	if (script->next >= script->count) {
		script->failed = true;
		return -EIO;
	}

	step = &script->steps[script->next];
	if ((xfer->tx_len != step->tx_len) || (memcmp(xfer->tx, step->tx, step->tx_len) != 0)) {
		script->failed = true;
		return -EIO;
	}

	script->next++;

	if (step->ret != 0) {
		return step->ret;
	}

	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		xfer->rx_len = 0U;
		xfer->rx_last_bits = 0U;
		return 0;
	}

	if (step->rx_len > xfer->rx_cap) {
		return -EMSGSIZE;
	}

	if (step->rx_len > 0U) {
		memcpy(xfer->rx, step->rx, step->rx_len);
	}
	xfer->rx_len = step->rx_len;
	xfer->rx_last_bits = step->rx_last_bits;

	return 0;
}

bool nfcs_script_done(const struct nfcs_script *script)
{
	return (script != NULL) && !script->failed && (script->next == script->count);
}
