/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 6.3, 6.4, 6.10.1, 12.3,
 *          12.4, 12.6 and B.6 (Table 113); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31)
 *          sections 5.1 to 5.3 (Tables 3 to 5); NFC Forum Digital Protocol 1.0 (2010-11-17)
 *          sections 9.6 to 9.9 and A.5 (Tables 53, 55, 118: waits, ACK and NACK; see
 *          digital_t2t.h)
 */

/*
 * One exchange with an active Type 2 Tag platform device; the contract is in
 * digital_t2t.h.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/xfer.h>

#include "digital_nfca.h"
#include "digital_t2t.h"

LOG_MODULE_DECLARE(nfcs_l2_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

/*
 * Time left of @p timeout, in carrier periods rounded up, at most @p max,
 * the radio's longest wait (NFCS_RF_LIMIT_FWT_FC_MAX). 0 once it has run out. sys_timepoint_calc()
 * and sys_timepoint_timeout() each read the tick counter (kernel/timeout.c), so a tick boundary
 * between them loses one tick; the ticks counted around the two calls put it back. The result is
 * never below the timeout and at most one tick above it. Zephyr has no
 * public call that turns a k_timeout_t into a number, so the ticks of the
 * remaining time the kernel returns are read here.
 */
static uint32_t timeout_left_fc(k_timeout_t timeout, uint32_t max)
{
	int64_t before = k_uptime_ticks();
	k_timeout_t left = sys_timepoint_timeout(sys_timepoint_calc(timeout));
	int64_t after = k_uptime_ticks();
	int64_t spent = after - before;
	uint64_t ticks = (uint64_t)left.ticks + (uint64_t)spent;
	uint64_t fc;

	if (ticks > (UINT64_MAX / NFCS_DIG_NFCA_FC_HZ)) {
		return max;
	}

	fc = DIV_ROUND_UP(ticks * NFCS_DIG_NFCA_FC_HZ, (uint64_t)CONFIG_SYS_CLOCK_TICKS_PER_SEC);

	return (uint32_t)MIN(fc, (uint64_t)max);
}

enum nfcs_dig_t2t_cmd nfcs_dig_t2t_command(const struct nfcs_xfer *xfer)
{
	/* Type 2 Tag Operation 1.1 Tables 3, 4 and 5. */
	if ((xfer->tx[0] == NFCS_DIG_T2T_READ) && (xfer->tx_len == NFCS_DIG_T2T_READ_LEN)) {
		return NFCS_DIG_T2T_CMD_READ;
	}
	if ((xfer->tx[0] == NFCS_DIG_T2T_WRITE) && (xfer->tx_len == NFCS_DIG_T2T_WRITE_LEN)) {
		return NFCS_DIG_T2T_CMD_WRITE;
	}
	if ((xfer->tx_len == NFCS_DIG_T2T_SECTOR_SELECT_LEN) &&
	    (xfer->tx[0] == NFCS_DIG_T2T_SECTOR_SELECT) &&
	    (xfer->tx[1] == NFCS_DIG_T2T_SECTOR_SELECT_2)) {
		return NFCS_DIG_T2T_CMD_SECTOR_SELECT_1;
	}

	return NFCS_DIG_T2T_CMD_OTHER;
}

static const char *const cmd_name[(size_t)NFCS_DIG_T2T_CMD_SECTOR_SELECT_1 + 1U] = {
	[NFCS_DIG_T2T_CMD_OTHER] = "command",
	[NFCS_DIG_T2T_CMD_READ] = "READ",
	[NFCS_DIG_T2T_CMD_WRITE] = "WRITE",
	[NFCS_DIG_T2T_CMD_SECTOR_SELECT_1] = "SECTOR SELECT 1",
};

/* The document's wait for a recognised command (step 1 of the header); 0 for any other. */
static uint32_t cmd_wait_fc(enum nfcs_dig_t2t_cmd cmd)
{
	switch (cmd) {
	case NFCS_DIG_T2T_CMD_READ:
		return NFCS_DIG_T2T_WAIT_FC(NFCS_DIG_T2T_FDT_READ_FC);
	case NFCS_DIG_T2T_CMD_WRITE:
		return NFCS_DIG_T2T_WAIT_FC(NFCS_DIG_T2T_FDT_WRITE_FC);
	case NFCS_DIG_T2T_CMD_SECTOR_SELECT_1:
		return NFCS_DIG_T2T_WAIT_FC(NFCS_DIG_T2T_FDT_SL_FC);
	default:
		return 0U;
	}
}

/*
 * Step 1 of the header: the no-response time for @p xfer, which carries
 * @p cmd. *@p cut is true when the caller's timeout cut a recognised
 * command's wait, false otherwise.
 */
static uint32_t no_response_fc(const struct nfcs_rf *rf, const struct nfcs_xfer *xfer,
			       enum nfcs_dig_t2t_cmd cmd, bool *cut)
{
	uint32_t wait = cmd_wait_fc(cmd);
	uint32_t t;

	*cut = false;

	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		return 0U;
	}

	/* 0: the timeout has run out, and the frame goes out with no wait (step 1). */
	t = timeout_left_fc(xfer->timeout,
			    nfcs_rf_limit(rf, NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_A));

	if (wait == 0U) {
		LOG_DBG("t2t: command %02x not recognised, waiting %u fc", xfer->tx[0], t);
		return t;
	}

	if ((t < wait) || (t == 0U)) {
		LOG_DBG("t2t: %s, waiting %u fc, cut by the caller's timeout from %u fc",
			cmd_name[cmd], t, wait);
		*cut = true;
		return t;
	}

	LOG_DBG("t2t: %s, waiting %u fc", cmd_name[cmd], wait);

	return wait;
}

/*
 * A 4-bit answer @p v to @p cmd: ACK is passed up, except to a READ;
 * anything else is a Protocol Error.
 */
static int ack_nack(struct nfcs_xfer *xfer, enum nfcs_dig_t2t_cmd cmd, uint8_t v)
{
	if ((v == NFCS_DIG_T2T_ACK) && (cmd == NFCS_DIG_T2T_CMD_READ)) {
		/* Type 2 Tag Operation 1.1 Table 3: a READ Response or a NACK. */
		LOG_DBG("t2t: ACK to a READ (Protocol Error)");
		return -EPROTO;
	}

	if (v == NFCS_DIG_T2T_ACK) {
		xfer->rx[0] = v;
		xfer->rx_len = 1U;
		xfer->rx_last_bits = NFCS_DIG_T2T_ACK_NACK_BITS;
		LOG_DBG("t2t: ACK");
		return 0;
	}

	if ((v & NFCS_DIG_T2T_NACK_ZERO_BITS) == 0U) {
		/* Digital 1.0 Reqs 9.6.2.3, 9.7.2.1, 9.8.3.1 (digital_t2t.h). */
		LOG_DBG("t2t: NACK %xh (Protocol Error)", v);
	} else {
		/* Not in Digital 1.0 Tables 53 and 55: a Syntax Error, Digital 2.3 section 1.11. */
		LOG_DBG("t2t: 4-bit answer %xh is neither ACK nor NACK (Protocol Error)", v);
	}

	return -EPROTO;
}

/*
 * Steps 2 and 3 of the header: one frame with frame waiting time @p nrt (0:
 * none, the frame goes out without an answer looked for), and its answer.
 */
static int exchange_once(const struct nfcs_rf *rf, const atomic_t *cancel, struct nfcs_xfer *xfer,
			 enum nfcs_dig_t2t_cmd cmd, uint8_t *buf, size_t buf_size, uint32_t nrt)
{
	bool no_rx = (xfer->flags & NFCS_XFER_NO_RX) != 0U;
	struct nfcs_rf_frame frame = {
		/* The radio adds CRC_A; the answer's is checked here, as ACK has none. */
		.flags = NFCS_RF_TX_CRC, .tx = xfer->tx, .tx_bits = 8U * xfer->tx_len,
		.fwt_fc = nrt,           .rx = buf,      .rx_cap = buf_size,
	};
	size_t payload;
	size_t len;
	uint16_t crc;
	int ret;

	if (no_rx || (nrt == 0U)) {
		frame.flags = NFCS_RF_TX_CRC | NFCS_RF_NO_RX;
		frame.fwt_fc = 0U;
		frame.rx = NULL;
		frame.rx_cap = 0U;
	}

	ret = nfcs_dig_nfca_frame(rf, cancel, &frame);
	/* The frame is dumped after the transmit, not before it
	 * (doc/architecture/run-context.md, timing rules).
	 */
	LOG_HEXDUMP_DBG(xfer->tx, xfer->tx_len, "t2t tx");

	if (no_rx || (nrt == 0U)) {
		if ((ret == -EIO) || (ret == -ECANCELED)) {
			LOG_DBG("t2t: command without answer not sent (%d)", ret);
			return ret;
		}
		if (!no_rx) {
			/* The timeout had run out: no answer can come in no time. */
			LOG_DBG("t2t: timeout run out, no answer looked for");
			return -ETIMEDOUT;
		}
		xfer->rx_len = 0U;
		xfer->rx_last_bits = 0U;
		return 0;
	}

	if (ret != 0) {
		LOG_DBG("t2t: no usable answer (%d)", ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(buf, DIV_ROUND_UP(frame.rx_bits, 8U), "t2t rx");

	if ((frame.rx_bits % 8U) != 0U) {
		/* ACK and NACK: 4 bits, no CRC_A. Digital 2.3 Reqs 12.3.1.1, 12.4.1.3. */
		if (frame.rx_bits == NFCS_DIG_T2T_ACK_NACK_BITS) {
			return ack_nack(xfer, cmd,
					buf[0] & (uint8_t)BIT_MASK(NFCS_DIG_T2T_ACK_NACK_BITS));
		}
		/* A standard frame ends on a whole byte: Digital 2.3 section 6.3.3. */
		LOG_DBG("t2t: answer of %zu bits ends in a partial byte (Transmission Error)",
			frame.rx_bits);
		return -EBADMSG;
	}

	len = frame.rx_bits / 8U;
	if (len < (NFCS_DIG_NFCA_CRC_A_LEN + 1U)) {
		LOG_DBG("t2t: answer of %zu bytes has no payload (Transmission Error)", len);
		return -EBADMSG;
	}

	/* Digital 2.3 Reqs 6.4.1.3, 6.4.1.4 and 12.4.1.4: CRC_A1, the low byte, first. */
	payload = len - NFCS_DIG_NFCA_CRC_A_LEN;
	crc = nfcs_dig_nfca_crc_a(buf, payload);
	if (crc != sys_get_le16(&buf[payload])) {
		LOG_DBG("t2t: CRC_A %04x, %04x expected (Transmission Error)",
			sys_get_le16(&buf[payload]), crc);
		return -EBADMSG;
	}

	/*
	 * A READ Response is 16 bytes (Type 2 Tag Operation 1.1 Table 3); any other
	 * length is a Syntax Error, so a Protocol Error (Digital 2.3 section 1.11).
	 * Checked before the caller's room, so that only a READ Response of the
	 * right length into too small a buffer is -EMSGSIZE.
	 */
	if ((cmd == NFCS_DIG_T2T_CMD_READ) && (payload != NFCS_DIG_T2T_READ_RESP_LEN)) {
		LOG_DBG("t2t: READ answer of %zu bytes, %u expected (Protocol Error)", payload,
			NFCS_DIG_T2T_READ_RESP_LEN);
		return -EPROTO;
	}

	if (payload > xfer->rx_cap) {
		LOG_DBG("t2t: answer of %zu bytes does not fit %zu", payload, xfer->rx_cap);
		return -EMSGSIZE;
	}

	(void)memcpy(xfer->rx, buf, payload);
	xfer->rx_len = payload;
	xfer->rx_last_bits = 0U;

	return 0;
}

int nfcs_dig_t2t_exchange(const struct nfcs_rf *rf, const atomic_t *cancel, struct nfcs_xfer *xfer,
			  uint8_t *buf, size_t buf_size, bool *cut)
{
	enum nfcs_dig_t2t_cmd cmd = nfcs_dig_t2t_command(xfer);
	uint32_t nrt = no_response_fc(rf, xfer, cmd, cut);
	bool retry = (cmd == NFCS_DIG_T2T_CMD_READ) || (cmd == NFCS_DIG_T2T_CMD_WRITE);
	int ret;

	ret = exchange_once(rf, cancel, xfer, cmd, buf, buf_size, nrt);

	/* Step 4: READ or WRITE sent again after a Transmission Error. Digital 2.3 Req 12.6.1.1. */
	for (uint8_t i = 0U; retry && (ret == -EBADMSG) && (i < NFCS_DIG_T2T_RETRY_ERROR); i++) {
		LOG_DBG("t2t: %s answer damaged, sent again (%u of %u)", cmd_name[cmd], i + 1U,
			NFCS_DIG_T2T_RETRY_ERROR);
		ret = exchange_once(rf, cancel, xfer, cmd, buf, buf_size, nrt);
	}

	if ((ret == -EBADMSG) && retry) {
		LOG_DBG("t2t: %s answer still damaged after %u retries", cmd_name[cmd],
			NFCS_DIG_T2T_RETRY_ERROR);
	}

	return ret;
}
