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

#include <nfc_stack/drivers/st25r3916.h>
#include <nfc_stack/xfer.h>

#include "digital_nfca.h"
#include "digital_t2t.h"

LOG_MODULE_DECLARE(nfc_stack_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

/*
 * A recognised command's wait, rounded up to the chip's fine timer step (all
 * of them are far below 65535 steps), stays within FDT + Delta T_POLL.
 */
#define T2T_WAIT_FITS(fdt)                                                                         \
	(ROUND_UP(NFCS_DIG_T2T_WAIT_FC(fdt), ST25R3916_NFCA_NO_RESPONSE_STEP_FC) <=                \
	 ((fdt) + NFCS_DIG_T2T_DELTA_POLL_FC))
BUILD_ASSERT(T2T_WAIT_FITS(NFCS_DIG_T2T_FDT_READ_FC));
BUILD_ASSERT(T2T_WAIT_FITS(NFCS_DIG_T2T_FDT_WRITE_FC));
BUILD_ASSERT(T2T_WAIT_FITS(NFCS_DIG_T2T_FDT_SL_FC));

/*
 * Time left of @p timeout, in carrier periods rounded up, at most the chip's
 * limit. sys_timepoint_calc() and sys_timepoint_timeout() each read the tick
 * counter (kernel/timeout.c), so a tick boundary between them loses one
 * tick; the ticks counted around the two calls put it back. The result is
 * never below the timeout and at most one tick above it. Zephyr has no
 * public call that turns a k_timeout_t into a number, so the ticks of the
 * remaining time the kernel returns are read here.
 */
static uint32_t timeout_left_fc(k_timeout_t timeout)
{
	int64_t before = k_uptime_ticks();
	k_timeout_t left = sys_timepoint_timeout(sys_timepoint_calc(timeout));
	int64_t after = k_uptime_ticks();
	uint64_t ticks = (uint64_t)left.ticks + (uint64_t)(after - before);
	uint64_t fc;

	if (ticks > (UINT64_MAX / NFCS_DIG_NFCA_FC_HZ)) {
		return ST25R3916_NFCA_NO_RESPONSE_FC_MAX;
	}

	fc = DIV_ROUND_UP(ticks * NFCS_DIG_NFCA_FC_HZ, (uint64_t)CONFIG_SYS_CLOCK_TICKS_PER_SEC);

	return (uint32_t)MIN(fc, (uint64_t)ST25R3916_NFCA_NO_RESPONSE_FC_MAX);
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

static const char *const cmd_name[] = {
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
static uint32_t no_response_fc(const struct nfcs_xfer *xfer, enum nfcs_dig_t2t_cmd cmd, bool *cut)
{
	uint32_t wait = cmd_wait_fc(cmd);
	uint32_t t;

	*cut = false;

	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		return NFCS_DIG_T2T_NO_RX_FC;
	}

	/* At least NFCS_DIG_T2T_NO_RX_FC: the chip refuses 0. */
	t = MAX(timeout_left_fc(xfer->timeout), NFCS_DIG_T2T_NO_RX_FC);

	if (wait == 0U) {
		LOG_DBG("t2t: command %02x not recognised, waiting %u fc", xfer->tx[0], t);
		return t;
	}

	if (t < wait) {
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

/* Steps 2 and 3 of the header: one frame with no-response time @p nrt, and its answer. */
static int exchange_once(const struct device *chip, const atomic_t *cancel, struct nfcs_xfer *xfer,
			 enum nfcs_dig_t2t_cmd cmd, uint8_t *buf, size_t buf_size, uint32_t nrt)
{
	bool no_rx = (xfer->flags & NFCS_XFER_NO_RX) != 0U;
	struct st25r3916_nfca_frame frame = {
		.kind = ST25R3916_NFCA_TX_DATA,
		/* The chip adds CRC_A; the answer's is checked here, as ACK has none. */
		.flags = ST25R3916_NFCA_TX_CRC,
		.tx = xfer->tx,
		.tx_len = xfer->tx_len,
		.no_response_fc = nrt,
		.rx = buf,
		.rx_cap = buf_size,
	};
	size_t payload;
	uint16_t crc;
	int ret;

	/* The mask of digital_nfca.h, by Digital 2.3 Table 23 (a departure from Req 6.10.1.5). */
	frame.mask_rx_fc = NFCS_DIG_NFCA_MASK_RX_FC;

	LOG_HEXDUMP_DBG(xfer->tx, xfer->tx_len, "t2t tx");

	ret = nfcs_dig_nfca_frame(chip, cancel, &frame);

	if (no_rx) {
		if ((ret == -EIO) || (ret == -ECANCELED)) {
			LOG_DBG("t2t: command without answer not sent (%d)", ret);
			return ret;
		}
		xfer->rx_len = 0U;
		xfer->rx_last_bits = 0U;
		return 0;
	}

	if (ret != 0) {
		LOG_DBG("t2t: no usable answer (%d)", ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(buf, frame.rx_len, "t2t rx");

	if (frame.rx_last_bits != 0U) {
		/* ACK and NACK: 4 bits, no CRC_A. Digital 2.3 Reqs 12.3.1.1, 12.4.1.3. */
		if ((frame.rx_len == 1U) && (frame.rx_last_bits == NFCS_DIG_T2T_ACK_NACK_BITS)) {
			return ack_nack(xfer, cmd,
					buf[0] & (uint8_t)BIT_MASK(NFCS_DIG_T2T_ACK_NACK_BITS));
		}
		/* A standard frame ends on a whole byte: Digital 2.3 section 6.3.3. */
		LOG_DBG("t2t: answer of %zu bytes ends in %u bits (Transmission Error)",
			frame.rx_len, frame.rx_last_bits);
		return -EBADMSG;
	}

	if (frame.rx_len < (NFCS_DIG_NFCA_CRC_A_LEN + 1U)) {
		LOG_DBG("t2t: answer of %zu bytes has no payload (Transmission Error)",
			frame.rx_len);
		return -EBADMSG;
	}

	/* Digital 2.3 Reqs 6.4.1.3, 6.4.1.4 and 12.4.1.4: CRC_A1, the low byte, first. */
	payload = frame.rx_len - NFCS_DIG_NFCA_CRC_A_LEN;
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

	memcpy(xfer->rx, buf, payload);
	xfer->rx_len = payload;
	xfer->rx_last_bits = 0U;

	return 0;
}

int nfcs_dig_t2t_exchange(const struct device *chip, const atomic_t *cancel, struct nfcs_xfer *xfer,
			  uint8_t *buf, size_t buf_size, bool *cut)
{
	enum nfcs_dig_t2t_cmd cmd = nfcs_dig_t2t_command(xfer);
	uint32_t nrt = no_response_fc(xfer, cmd, cut);
	bool retry = (cmd == NFCS_DIG_T2T_CMD_READ) || (cmd == NFCS_DIG_T2T_CMD_WRITE);
	int ret;

	ret = exchange_once(chip, cancel, xfer, cmd, buf, buf_size, nrt);

	/* Step 4: READ or WRITE sent again after a Transmission Error. Digital 2.3 Req 12.6.1.1. */
	for (uint8_t i = 0U; retry && (ret == -EBADMSG) && (i < NFCS_DIG_T2T_RETRY_ERROR); i++) {
		LOG_DBG("t2t: %s answer damaged, sent again (%u of %u)", cmd_name[cmd], i + 1U,
			NFCS_DIG_T2T_RETRY_ERROR);
		ret = exchange_once(chip, cancel, xfer, cmd, buf, buf_size, nrt);
	}

	if ((ret == -EBADMSG) && retry) {
		LOG_DBG("t2t: %s answer still damaged after %u retries", cmd_name[cmd],
			NFCS_DIG_T2T_RETRY_ERROR);
	}

	return ret;
}
