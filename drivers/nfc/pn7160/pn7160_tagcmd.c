/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 5.4.1 (Table 15), 5.4.4 (Table 18), 7.1.4, 7.1.5,
 *          7.1.7, 7.1.9, 7.1.10, Tables 47, 49-51, 55-58; NFC Forum NCI 2.0
 *          section 8.2.1.2, Table 129
 */

/*
 * The PN7160's TAG-CMD RF Interface as a vendor RF interface of the NCI
 * backend (nci.h, struct nfcs_nci_vendor_intf): how its requests are built
 * and its responses read. Byte work only; the backend sends and waits.
 * include/nfc_stack/drivers/pn7160.h states the behaviour.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"
#include "pn7160_priv.h"

/* REQ ID, then the parameters or the data. UM11495 section 7.1.4, Figure 43. */
#define REQ_HDR_LEN     1U
/* RSP: ID, data, status last. UM11495 section 7.1.4. */
#define RSP_MIN_LEN     2U
/*
 * STATUS_OK_1_BIT to STATUS_OK_7_BIT: a short answer of 1 to 7 bits. NCI 2.0
 * section 8.2.1.2, Table 129; TAG-CMD has the Frame RF Interface's data
 * mapping, UM11495 section 7.1.4 (its Table 47 marks the values RFU).
 */
#define STATUS_OK_1_BIT 0x11U
#define STATUS_OK_7_BIT 0x17U

BUILD_ASSERT(sizeof(struct pn7160_tagcmd_auth) == PN7160_TAGCMD_AUTH_LEN,
	     "the authenticate parameters are bytes in the order of UM11495 Table 56");

/* A status of Table 47 as the stack's code; @p failed for STATUS_FAILED. */
static int status_code(uint8_t st, int failed)
{
	switch (st) {
	case PN7160_TAGCMD_STATUS_OK:
		return 0;
	case PN7160_TAGCMD_STATUS_FAILED:
		return failed;
	case PN7160_TAGCMD_STATUS_RF_TRANSMISSION:
		return -EBADMSG;
	case PN7160_TAGCMD_STATUS_RF_PROTOCOL:
		return -EPROTO;
	case PN7160_TAGCMD_STATUS_RF_TIMEOUT:
		return -ETIMEDOUT;
	default:
		return -EIO;
	}
}

/* An RSP of @p id: its status as the stack's code, its data at @p data. */
static int rsp_read(uint8_t id, const uint8_t *msg, size_t len, int failed, size_t *data_len)
{
	if ((len < RSP_MIN_LEN) || (msg[0] != id)) {
		return -EIO;
	}
	*data_len = len - RSP_MIN_LEN;

	return status_code(msg[len - 1U], failed);
}

/*
 * An answer of n bits, n = status less 10h: the data field is one byte, the
 * answer in its low n bits. The caller reads it (an ACK or a NACK is not
 * judged here).
 */
static int short_answer(const uint8_t *msg, size_t len, uint8_t *rx, size_t rx_cap, size_t *rx_len)
{
	uint8_t bits = msg[len - 1U] - (STATUS_OK_1_BIT - 1U);

	if ((len - RSP_MIN_LEN) != 1U) {
		return -EIO;
	}
	if (rx_cap < 1U) {
		return -EMSGSIZE;
	}
	rx[0] = msg[1] & (uint8_t)BIT_MASK(bits);
	*rx_len = 1U;

	return 0;
}

static int xchg_wrap(const uint8_t *tx, size_t tx_len, uint8_t *msg, size_t cap, size_t *msg_len)
{
	if ((tx_len + REQ_HDR_LEN) > cap) {
		return -EMSGSIZE;
	}
	msg[0] = PN7160_TAGCMD_REQ_XCHG_DATA;
	(void)memcpy(&msg[REQ_HDR_LEN], tx, tx_len);
	*msg_len = tx_len + REQ_HDR_LEN;

	return 0;
}

static int xchg_unwrap(const uint8_t *msg, size_t len, uint8_t *rx, size_t rx_cap, size_t *rx_len)
{
	size_t n = 0U;
	int ret;

	if ((len >= RSP_MIN_LEN) && (msg[0] == PN7160_TAGCMD_REQ_XCHG_DATA) &&
	    (msg[len - 1U] >= STATUS_OK_1_BIT) && (msg[len - 1U] <= STATUS_OK_7_BIT)) {
		return short_answer(msg, len, rx, rx_cap, rx_len);
	}
	ret = rsp_read(PN7160_TAGCMD_REQ_XCHG_DATA, msg, len, -EPROTO, &n);
	if (ret < 0) {
		return ret;
	}
	if (n > rx_cap) {
		return -EMSGSIZE;
	}
	(void)memcpy(rx, &msg[1], n);
	*rx_len = n;

	return 0;
}

static int op_wrap(uint32_t op, const uint8_t *in, size_t in_len, uint8_t *msg, size_t cap,
		   size_t *msg_len)
{
	size_t want;

	if (op != PN7160_TAGCMD_OP_AUTHENTICATE) {
		return -ENOTSUP;
	}
	/* Address, key selector, and the key when b4 says so. UM11495 Table 56. */
	if (in_len < PN7160_TAGCMD_AUTH_LEN_NO_KEY) {
		return -EINVAL;
	}
	if ((in[1] & PN7160_TAGCMD_KEY_SEL_RFU_MASK) != 0U) {
		return -EINVAL;
	}
	want = ((in[1] & PN7160_TAGCMD_KEY_SEL_EMBEDDED) != 0U) ? PN7160_TAGCMD_AUTH_LEN
								: PN7160_TAGCMD_AUTH_LEN_NO_KEY;
	if (in_len != want) {
		return -EINVAL;
	}
	if ((in_len + REQ_HDR_LEN) > cap) {
		return -EMSGSIZE;
	}
	msg[0] = PN7160_TAGCMD_OP_AUTHENTICATE;
	(void)memcpy(&msg[REQ_HDR_LEN], in, in_len);
	*msg_len = in_len + REQ_HDR_LEN;

	return 0;
}

static int op_unwrap(uint32_t op, const uint8_t *msg, size_t len, uint8_t *out, size_t out_cap,
		     size_t *out_len)
{
	size_t n = 0U;
	int ret;

	ARG_UNUSED(out);
	ARG_UNUSED(out_cap);

	if (op != PN7160_TAGCMD_OP_AUTHENTICATE) {
		return -EIO;
	}
	/* The response has no data: ID and status only. UM11495 Table 57. */
	ret = rsp_read(PN7160_TAGCMD_OP_AUTHENTICATE, msg, len, -EACCES, &n);
	if ((ret == 0) && (n != 0U)) {
		return -EIO;
	}
	if (ret == 0) {
		*out_len = 0U;
	}

	return ret;
}

static const struct nfcs_nci_vendor_ops tagcmd_ops = {
	.xchg_wrap = xchg_wrap,
	.xchg_unwrap = xchg_unwrap,
	.op_wrap = op_wrap,
	.op_unwrap = op_unwrap,
};

const struct nfcs_nci_vendor_intf pn7160_tagcmd_intf = {
	.protocol = PN7160_TAGCMD_RF_PROTOCOL,
	.intf = PN7160_TAGCMD_RF_INTF,
	.xchg_overhead = REQ_HDR_LEN,
	.ops = &tagcmd_ops,
};
