/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 4.2, 4.2.1, 4.2.2,
 *          5.1, 5.1.1, 5.1.2, 5.1.2.1, 5.2, 5.4, 5.5.1 to 5.5.7, Tables 4 to 6, 8, 10 to 17,
 *          20 to 25, 28 to 30 and Appendices C and E
 */

/*
 * NDEF detection, read and write on a Type 4 tag of mapping version 2.x, as
 * T4TOP 3.0 specifies it. The contract, the terms (SW, MLe, MLc, NLEN,
 * pieces), the limits and every constant are in t4t.h.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/xfer.h>

#include "t4t.h"

LOG_MODULE_REGISTER(nfcs_l4_t4t, CONFIG_NFC_STACK_TAG_T4T_LOG_LEVEL);

/* Mapping Version: major in bits 7..4, minor in bits 3..0. T4TOP section 5.1.1, Table 4. */
#define CC_VERSION_MAJOR (0xFU << 4)

/*
 * The only file identifiers refused for the NDEF file: 0000h, E102h, E103h,
 * 3F00h and 3FFFh reserved, FFFFh RFU. T4TOP section 5.1.2.1; its list of
 * reserved values is followed, not its printed ranges (t4t.h,
 * nfcs_t4t_cc_parse() step 6).
 */
#define FID_RESERVED_0    0x0000U
#define FID_RESERVED_E102 0xE102U
#define FID_RESERVED_E103 0xE103U
#define FID_RESERVED_3F00 0x3F00U
#define FID_RESERVED_3FFF 0x3FFFU
#define FID_RFU           0xFFFFU

/* Byte offsets inside a command: CLA, INS, P1, P2, then Lc or Le. T4TOP Tables 10, 13, 16, 24. */
#define CMD_CLA  0U
#define CMD_INS  1U
#define CMD_P1   2U
#define CMD_P2   3U
#define CMD_P3   4U
/* Data of a select or of an UpdateBinary, after a short Lc. T4TOP Tables 10, 13, 24. */
#define CMD_DATA 5U

/*
 * The working memory of one call besides struct nfcs_t4t_tag: the exchange
 * function, the one struct nfcs_xfer and the two buffers of t4t.h ("Memory").
 * buf holds the answer of every select and ReadBinary and the command of every
 * UpdateBinary; cmd holds the command of every select and ReadBinary and the
 * answer of every UpdateBinary.
 */
struct t4t_io {
	nfcs_exchange_fn fn;
	void *ctx;
	struct nfcs_xfer xfer;
	uint8_t buf[NFCS_T4T_BUF_LEN];
	uint8_t cmd[NFCS_T4T_SELECT_APP_LEN];
};

BUILD_ASSERT(NFCS_T4T_SELECT_RX_CAP <= NFCS_T4T_BUF_LEN, "a select answer must fit buf");
BUILD_ASSERT(NFCS_T4T_PIECE_MAX + NFCS_T4T_SW_LEN <= NFCS_T4T_BUF_LEN,
	     "a ReadBinary answer must fit buf");
BUILD_ASSERT(NFCS_T4T_SW_LEN <= NFCS_T4T_SELECT_APP_LEN, "an UpdateBinary answer must fit cmd");
BUILD_ASSERT(NFCS_T4T_READ_CMD_LEN <= NFCS_T4T_SELECT_APP_LEN, "a ReadBinary must fit cmd");

/*
 * Names of the commands, for the log. Every caller passes an enum nfcs_t4t_cmd
 * value: nfcs_t4t_resp_check() refuses any other before it names one.
 */
static const char *const cmd_names[(size_t)NFCS_T4T_CMD_UPDATE + 1U] = {
	[NFCS_T4T_CMD_SELECT_APP] = "SELECT APP",
	[NFCS_T4T_CMD_SELECT_FILE] = "SELECT FILE",
	[NFCS_T4T_CMD_READ] = "READ",
	[NFCS_T4T_CMD_UPDATE] = "UPDATE",
};

/* One name per command: NFCS_T4T_CMD_UPDATE is the last of enum nfcs_t4t_cmd. */
BUILD_ASSERT(ARRAY_SIZE(cmd_names) == NFCS_T4T_CMD_UPDATE + 1U,
	     "cmd_names[] needs one entry per enum nfcs_t4t_cmd value");

static const char *cmd_name(enum nfcs_t4t_cmd cmd)
{
	return cmd_names[cmd];
}

/* True for every file identifier but the reserved and RFU ones of T4TOP section 5.1.2.1. */
static bool fid_valid(uint16_t fid)
{
	switch (fid) {
	case FID_RESERVED_0:
	case FID_RESERVED_E102:
	case FID_RESERVED_E103:
	case FID_RESERVED_3F00:
	case FID_RESERVED_3FFF:
	case FID_RFU:
		return false;
	default:
		return true;
	}
}

int nfcs_t4t_cc_parse(const uint8_t cc[NFCS_T4T_CC_READ_LEN], struct nfcs_t4t_cc *out)
{
	if ((cc == NULL) || (out == NULL)) {
		LOG_DBG("CC: bad argument");
		return -EINVAL;
	}

	out->cclen = sys_get_be16(&cc[NFCS_T4T_CC_CCLEN]);
	out->version = cc[NFCS_T4T_CC_VERSION];
	out->mle = sys_get_be16(&cc[NFCS_T4T_CC_MLE]);
	out->mlc = sys_get_be16(&cc[NFCS_T4T_CC_MLC]);
	out->fid = sys_get_be16(&cc[NFCS_T4T_CC_FID_OFF]);
	out->max_size = sys_get_be16(&cc[NFCS_T4T_CC_SIZE_OFF]);
	out->read_access = cc[NFCS_T4T_CC_READ_OFF];
	out->write_access = cc[NFCS_T4T_CC_WRITE_OFF];

	if ((out->cclen < NFCS_T4T_CCLEN_MIN) || (out->cclen > NFCS_T4T_CCLEN_MAX)) {
		LOG_DBG("CC: CCLEN %04x out of range", out->cclen);
		return -EPROTO;
	}
	if (FIELD_GET(CC_VERSION_MAJOR, out->version) != NFCS_T4T_MAJOR) {
		LOG_DBG("CC: mapping version %02x, major not %u", out->version, NFCS_T4T_MAJOR);
		return -ENOTSUP;
	}
	if (out->mle < NFCS_T4T_MLE_MIN) {
		LOG_DBG("CC: MLe %04x below %04x", out->mle, NFCS_T4T_MLE_MIN);
		return -EPROTO;
	}
	if (out->mlc < NFCS_T4T_MLC_MIN) {
		LOG_DBG("CC: MLc %04x below %04x", out->mlc, NFCS_T4T_MLC_MIN);
		return -EPROTO;
	}
	if ((cc[NFCS_T4T_CC_TLV] != NFCS_T4T_TLV_NDEF_CTRL) ||
	    (cc[NFCS_T4T_CC_TLV_LEN] != NFCS_T4T_TLV_NDEF_CTRL_LEN)) {
		LOG_DBG("CC: no NDEF File Control TLV at 0007h (T %02x, L %02x)",
			cc[NFCS_T4T_CC_TLV], cc[NFCS_T4T_CC_TLV_LEN]);
		return -EPROTO;
	}
	if (!fid_valid(out->fid)) {
		LOG_DBG("CC: NDEF file identifier %04x is reserved or RFU", out->fid);
		return -EPROTO;
	}
	if ((out->max_size < NFCS_T4T_FILE_SIZE_MIN) || (out->max_size > NFCS_T4T_FILE_SIZE_MAX)) {
		LOG_DBG("CC: maximum NDEF file size %04x out of range", out->max_size);
		return -EPROTO;
	}

	return 0;
}

int nfcs_t4t_build_select_app(uint8_t cmd[NFCS_T4T_SELECT_APP_LEN])
{
	static const uint8_t name[NFCS_T4T_APP_NAME_LEN] = NFCS_T4T_APP_NAME;

	if (cmd == NULL) {
		LOG_DBG("SELECT APP: bad argument");
		return -EINVAL;
	}

	cmd[CMD_CLA] = NFCS_T4T_CLA;
	cmd[CMD_INS] = NFCS_T4T_INS_SELECT;
	cmd[CMD_P1] = NFCS_T4T_P1_BY_NAME;
	cmd[CMD_P2] = NFCS_T4T_P2_APP;
	cmd[CMD_P3] = NFCS_T4T_APP_NAME_LEN;
	(void)memcpy(&cmd[CMD_DATA], name, sizeof(name));
	cmd[CMD_DATA + NFCS_T4T_APP_NAME_LEN] = NFCS_T4T_LE_APP;

	return NFCS_T4T_SELECT_APP_LEN;
}

int nfcs_t4t_build_select_file(uint8_t cmd[NFCS_T4T_SELECT_FILE_LEN], uint16_t fid)
{
	if (cmd == NULL) {
		LOG_DBG("SELECT FILE: bad argument");
		return -EINVAL;
	}

	cmd[CMD_CLA] = NFCS_T4T_CLA;
	cmd[CMD_INS] = NFCS_T4T_INS_SELECT;
	cmd[CMD_P1] = NFCS_T4T_P1_BY_FID;
	cmd[CMD_P2] = NFCS_T4T_P2_FILE;
	cmd[CMD_P3] = NFCS_T4T_LC_FID;
	sys_put_be16(fid, &cmd[CMD_DATA]);

	return NFCS_T4T_SELECT_FILE_LEN;
}

int nfcs_t4t_build_read(uint8_t cmd[NFCS_T4T_READ_CMD_LEN], uint16_t offset, uint8_t le)
{
	if ((cmd == NULL) || (offset > NFCS_T4T_OFFSET_MAX) || (le == 0U)) {
		LOG_DBG("READ: bad argument, offset %04x, le %u", offset, le);
		return -EINVAL;
	}

	cmd[CMD_CLA] = NFCS_T4T_CLA;
	cmd[CMD_INS] = NFCS_T4T_INS_READ;
	sys_put_be16(offset, &cmd[CMD_P1]);
	cmd[CMD_P3] = le;

	return NFCS_T4T_READ_CMD_LEN;
}

#ifdef CONFIG_NFC_STACK_TAG_T4T_WRITE
int nfcs_t4t_build_update(uint8_t *cmd, size_t cap, uint16_t offset, const uint8_t *data,
			  uint8_t lc)
{
	if ((cmd == NULL) || (data == NULL) || (offset > NFCS_T4T_OFFSET_MAX) || (lc == 0U)) {
		LOG_DBG("UPDATE: bad argument, offset %04x, lc %u", offset, lc);
		return -EINVAL;
	}
	if (cap < NFCS_T4T_UPDATE_HDR_LEN + (size_t)lc) {
		LOG_DBG("UPDATE: %u data bytes do not fit %zu bytes", lc, cap);
		return -ENOBUFS;
	}

	cmd[CMD_CLA] = NFCS_T4T_CLA;
	cmd[CMD_INS] = NFCS_T4T_INS_UPDATE;
	sys_put_be16(offset, &cmd[CMD_P1]);
	cmd[CMD_P3] = lc;
	(void)memcpy(&cmd[CMD_DATA], data, lc);

	return NFCS_T4T_UPDATE_HDR_LEN + lc;
}
#endif

int nfcs_t4t_resp_check(enum nfcs_t4t_cmd cmd, int ret, const struct nfcs_xfer *xfer, uint8_t le)
{
	uint16_t sw;

	if ((cmd != NFCS_T4T_CMD_SELECT_APP) && (cmd != NFCS_T4T_CMD_SELECT_FILE) &&
	    (cmd != NFCS_T4T_CMD_READ) && (cmd != NFCS_T4T_CMD_UPDATE)) {
		LOG_DBG("answer check: unknown command %d", (int)cmd);
		return -EINVAL;
	}

	if (ret != 0) {
		if ((ret == -EMSGSIZE) && (cmd != NFCS_T4T_CMD_UPDATE)) {
			/* The command fits any target the caller allows (t4t.h, "Exchanges"). */
			LOG_DBG("%s: exchange gave -EMSGSIZE, answer longer than its buffer",
				cmd_name(cmd));
			return -EPROTO;
		}
		LOG_DBG("%s: exchange failed, %d", cmd_name(cmd), ret);
		return ret;
	}

	if ((xfer == NULL) || (xfer->rx == NULL)) {
		LOG_DBG("%s: answer check: bad argument", cmd_name(cmd));
		return -EINVAL;
	}

	if ((xfer->rx_last_bits != 0U) || (xfer->rx_len < NFCS_T4T_SW_LEN)) {
		LOG_DBG("%s: answer of %zu bytes, %u last bits, has no SW", cmd_name(cmd),
			xfer->rx_len, xfer->rx_last_bits);
		return -EPROTO;
	}

	sw = sys_get_be16(&xfer->rx[xfer->rx_len - NFCS_T4T_SW_LEN]);
	if (sw != NFCS_T4T_SW_OK) {
		LOG_DBG("%s: refused, SW %04x", cmd_name(cmd), sw);
		switch (cmd) {
		case NFCS_T4T_CMD_SELECT_APP:
			return -ENOENT;
		case NFCS_T4T_CMD_UPDATE:
			return -EACCES;
		default:
			return -EPROTO;
		}
	}

	if ((cmd == NFCS_T4T_CMD_READ) && (xfer->rx_len != (size_t)le + NFCS_T4T_SW_LEN)) {
		LOG_DBG("READ: %zu data bytes, %u asked for", xfer->rx_len - NFCS_T4T_SW_LEN, le);
		return -EPROTO;
	}

	return 0;
}

int nfcs_t4t_range_pieces(size_t offset, size_t n, uint16_t ml, uint8_t *piece, size_t *count)
{
	/* Highest message offset a ReadBinary or UpdateBinary can start at: 7FFFh - 2. */
	const size_t last = NFCS_T4T_OFFSET_MAX - NFCS_T4T_MSG_OFFSET;
	size_t p;
	size_t c;

	if ((piece == NULL) || (count == NULL) || (n == 0U) || (ml == 0U)) {
		LOG_DBG("pieces: bad argument, offset %zu, n %zu, ml %u", offset, n, ml);
		return -EINVAL;
	}

	p = MIN((size_t)ml, NFCS_T4T_PIECE_MAX);
	/* ceil(n / p) without forming n + p - 1, which wraps for n near SIZE_MAX. */
	c = (n / p) + (((n % p) != 0U) ? 1U : 0U);
	*piece = (uint8_t)p;
	*count = c;

	/*
	 * 2 + offset + (c - 1) x p > 7FFFh, written so that it cannot overflow:
	 * offset > 7FFDh, or else (c - 1) x p > 7FFDh - offset, which holds
	 * exactly when c - 1 > (7FFDh - offset) / p.
	 */
	if ((offset > last) || (c - 1U > (last - offset) / p)) {
		LOG_DBG("pieces: %zu bytes from %zu in pieces of %zu need an offset above %04x", n,
			offset, p, NFCS_T4T_OFFSET_MAX);
		return -ENOTSUP;
	}

	return 0;
}

int nfcs_t4t_pieces(size_t n, uint16_t ml, uint8_t *piece, size_t *count)
{
	return nfcs_t4t_range_pieces(0U, n, ml, piece, count);
}

/*
 * One exchange of the command just built, judged by nfcs_t4t_resp_check().
 * @p built is what the command's builder returned, the command's length:
 * every call below passes arguments its builder accepts, so it is never an
 * error, which the assertion checks in builds with asserts. The buffers follow
 * t4t.h ("Memory", "Exchanges"): a select or a ReadBinary is sent from
 * io->cmd and answered into io->buf, an UpdateBinary the other way round.
 * Both the command and the answer are dumped.
 */
static int t4t_exchange(struct t4t_io *io, enum nfcs_t4t_cmd cmd, int built, uint8_t le)
{
	const uint8_t *tx = io->cmd;
	uint8_t *rx = io->buf;
	size_t rx_cap = NFCS_T4T_SELECT_RX_CAP;
	int ret;

	__ASSERT_NO_MSG(built >= 0);

	if (cmd == NFCS_T4T_CMD_READ) {
		rx_cap = (size_t)le + NFCS_T4T_SW_LEN;
	} else if (cmd == NFCS_T4T_CMD_UPDATE) {
		tx = io->buf;
		rx = io->cmd;
		rx_cap = NFCS_T4T_SW_LEN;
	} else {
		/* SELECT: the buffers as set above. */
	}

	io->xfer = (struct nfcs_xfer){
		.tx = tx,
		.tx_len = (size_t)built,
		.rx = rx,
		.rx_cap = rx_cap,
		.flags = 0U,
		.timeout = K_MSEC(NFCS_T4T_XFER_TIMEOUT_MS),
	};

	LOG_HEXDUMP_DBG(tx, (size_t)built, "tx");

	ret = io->fn(io->ctx, &io->xfer);
	if (ret == 0) {
		LOG_HEXDUMP_DBG(rx, MIN(io->xfer.rx_len, rx_cap), "rx");
	}

	return nfcs_t4t_resp_check(cmd, ret, &io->xfer, le);
}

/* Select of the file @p fid; the answer, file control information and SW, lands in io->buf. */
static int select_file(struct t4t_io *io, uint16_t fid)
{
	return t4t_exchange(io, NFCS_T4T_CMD_SELECT_FILE, nfcs_t4t_build_select_file(io->cmd, fid),
			    0U);
}

/* ReadBinary of @p le bytes at @p offset; the data lands at io->buf. */
static int read_binary(struct t4t_io *io, uint16_t offset, uint8_t le)
{
	return t4t_exchange(io, NFCS_T4T_CMD_READ, nfcs_t4t_build_read(io->cmd, offset, le), le);
}

#ifdef CONFIG_NFC_STACK_TAG_T4T_WRITE
/* UpdateBinary of @p lc bytes from @p data at @p offset. */
static int update_binary(struct t4t_io *io, uint16_t offset, const uint8_t *data, uint8_t lc)
{
	return t4t_exchange(io, NFCS_T4T_CMD_UPDATE,
			    nfcs_t4t_build_update(io->buf, sizeof(io->buf), offset, data, lc), 0U);
}
#endif

/* nfcs_t4t_detect() over the call's io. */
static int run_detect(struct t4t_io *io, struct nfcs_t4t_tag *tag)
{
	int ret;

	/* 1. The NDEF Tag Application. T4TOP section 5.5.2. */
	ret = t4t_exchange(io, NFCS_T4T_CMD_SELECT_APP, nfcs_t4t_build_select_app(io->cmd), 0U);
	if (ret != 0) {
		LOG_DBG("detect: NDEF Tag Application select failed, %d", ret);
		return ret;
	}

	/* 2. The CC file. T4TOP section 5.5.3. */
	ret = select_file(io, NFCS_T4T_CC_FID);
	if (ret != 0) {
		LOG_DBG("detect: CC select failed, %d", ret);
		return ret;
	}

	/* 3. Its first 15 bytes. T4TOP section 5.5.4 items 1 and 2, in one ReadBinary. */
	ret = read_binary(io, 0U, NFCS_T4T_CC_READ_LEN);
	if (ret != 0) {
		LOG_DBG("detect: CC read failed, %d", ret);
		return ret;
	}

	/* 4. */
	ret = nfcs_t4t_cc_parse(io->buf, &tag->cc);
	if (ret != 0) {
		return ret;
	}

	LOG_DBG("CC: CCLEN %u, version %02x, MLe %u, MLc %u, FID %04x, size %u, access %02x %02x",
		tag->cc.cclen, tag->cc.version, tag->cc.mle, tag->cc.mlc, tag->cc.fid,
		tag->cc.max_size, tag->cc.read_access, tag->cc.write_access);

	/* 5. T4TOP section 5.5.1 item 6, RQ_T4T_NDA_052 item 2. */
	if (tag->cc.read_access != NFCS_T4T_ACCESS_FREE) {
		LOG_DBG("detect: NDEF file read access %02x, not granted", tag->cc.read_access);
		return -ENOENT;
	}

	/* 6. The NDEF file. T4TOP section 5.5.5. */
	ret = select_file(io, tag->cc.fid);
	if (ret != 0) {
		LOG_DBG("detect: NDEF file select failed, %d", ret);
		return ret;
	}

	/* 7. NLEN. T4TOP section 5.5.6, read procedure item 1. */
	ret = read_binary(io, 0U, NFCS_T4T_NLEN_LEN);
	if (ret != 0) {
		LOG_DBG("detect: NLEN read failed, %d", ret);
		return ret;
	}
	tag->nlen = sys_get_be16(io->buf);

	/* 8. T4TOP section 5.5.1 item 7; also refuses the RFU FFFFh of Table 8. */
	if (tag->nlen > tag->cc.max_size - NFCS_T4T_NLEN_LEN) {
		LOG_DBG("detect: NLEN %04x does not fit a file of %u bytes", tag->nlen,
			tag->cc.max_size);
		return -EPROTO;
	}

	LOG_DBG("detect: NDEF file %04x selected, NLEN %u", tag->cc.fid, tag->nlen);

	return 0;
}

int nfcs_t4t_detect(nfcs_exchange_fn fn, void *ctx, struct nfcs_t4t_tag *tag)
{
	struct t4t_io io = {.fn = fn, .ctx = ctx};

	if ((fn == NULL) || (tag == NULL)) {
		LOG_DBG("detect: bad argument");
		return -EINVAL;
	}

	return run_detect(&io, tag);
}

/*
 * T4TOP section 5.5.6, read procedure item 2, over message bytes @p offset to
 * @p offset + @p m - 1: @p count ReadBinary of @p pr bytes (the last of what
 * is left), ascending from file offset NFCS_T4T_MSG_OFFSET + @p offset, their
 * data copied to @p buf in order. nfcs_t4t_range_pieces() has checked that
 * every offset is at most NFCS_T4T_OFFSET_MAX.
 */
static int read_pieces(struct t4t_io *io, size_t offset, size_t m, uint8_t pr, size_t count,
		       uint8_t *buf)
{
	int ret;

	for (size_t k = 0; k < count; k++) {
		size_t at = k * pr;
		uint8_t size = (uint8_t)MIN((size_t)pr, m - at);

		ret = read_binary(io, (uint16_t)(NFCS_T4T_MSG_OFFSET + offset + at), size);
		if (ret != 0) {
			LOG_DBG("read: piece %zu of %zu failed, %d", k, count, ret);
			return ret;
		}
		(void)memcpy(&buf[at], io->buf, size);
	}

	return 0;
}

int nfcs_t4t_read_ndef(nfcs_exchange_fn fn, void *ctx, uint8_t *msg, size_t cap, size_t *len)
{
	struct t4t_io io = {.fn = fn, .ctx = ctx};
	struct nfcs_t4t_tag tag;
	size_t count;
	size_t n;
	uint8_t pr;
	int ret;

	if ((fn == NULL) || (msg == NULL) || (len == NULL) || (cap == 0U)) {
		LOG_DBG("read: bad argument");
		return -EINVAL;
	}

	ret = run_detect(&io, &tag);
	if (ret != 0) {
		return ret;
	}

	n = tag.nlen;
	if (n == 0U) {
		LOG_DBG("read: NLEN 0, no NDEF message");
		return -ENOENT;
	}

	ret = nfcs_t4t_pieces(n, tag.cc.mle, &pr, &count);
	if (ret != 0) {
		return ret;
	}

	if (n > cap) {
		LOG_DBG("read: message of %zu bytes, buffer of %zu", n, cap);
		*len = n;
		return -EMSGSIZE;
	}

	/* T4TOP section 5.5.6, read procedure item 2: the message, piece by piece, ascending. */
	ret = read_pieces(&io, 0U, n, pr, count, msg);
	if (ret != 0) {
		return ret;
	}

	*len = n;

	LOG_DBG("read: %zu bytes in %zu pieces of %u", n, count, pr);

	return 0;
}

int nfcs_t4t_ndef_len(nfcs_exchange_fn fn, void *ctx, size_t *len)
{
	struct t4t_io io = {.fn = fn, .ctx = ctx};
	struct nfcs_t4t_tag tag;
	int ret;

	if ((fn == NULL) || (len == NULL)) {
		LOG_DBG("length: bad argument");
		return -EINVAL;
	}

	ret = run_detect(&io, &tag);
	if (ret != 0) {
		return ret;
	}

	if (tag.nlen == 0U) {
		LOG_DBG("length: NLEN 0, no NDEF message");
		return -ENOENT;
	}

	*len = tag.nlen;

	return 0;
}

int nfcs_t4t_read_ndef_range(nfcs_exchange_fn fn, void *ctx, size_t offset, uint8_t *buf,
			     size_t cap, size_t *len, size_t *msg_len)
{
	struct t4t_io io = {.fn = fn, .ctx = ctx};
	struct nfcs_t4t_tag tag;
	size_t count;
	size_t n;
	size_t m;
	uint8_t pr;
	int ret;

	if ((fn == NULL) || (buf == NULL) || (len == NULL) || (cap == 0U)) {
		LOG_DBG("range: bad argument");
		return -EINVAL;
	}

	ret = run_detect(&io, &tag);
	if (ret != 0) {
		return ret;
	}

	n = tag.nlen;
	if (n == 0U) {
		LOG_DBG("range: NLEN 0, no NDEF message");
		return -ENOENT;
	}

	if (offset > n) {
		LOG_DBG("range: offset %zu past the end of a message of %zu bytes", offset, n);
		if (msg_len != NULL) {
			*msg_len = n;
		}
		return -EINVAL;
	}

	if (offset == n) {
		/* No byte left: no ReadBinary, so no piece to lay out. */
		*len = 0U;
		if (msg_len != NULL) {
			*msg_len = n;
		}
		LOG_DBG("range: offset %zu at the end of the message", offset);
		return 0;
	}

	m = MIN(cap, n - offset);

	ret = nfcs_t4t_range_pieces(offset, m, tag.cc.mle, &pr, &count);
	if (ret != 0) {
		return ret;
	}

	ret = read_pieces(&io, offset, m, pr, count, buf);
	if (ret != 0) {
		return ret;
	}

	*len = m;
	if (msg_len != NULL) {
		*msg_len = n;
	}

	LOG_DBG("range: %zu bytes from %zu in %zu pieces of %u, message of %zu bytes", m, offset,
		count, pr, n);

	return 0;
}

#ifdef CONFIG_NFC_STACK_TAG_T4T_WRITE
int nfcs_t4t_write_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t *msg, size_t len)
{
	/* The NLEN of an empty file, set first. T4TOP section 5.5.7, update procedure item 2. */
	static const uint8_t nlen_zero[NFCS_T4T_NLEN_LEN] = {0x00U, 0x00U};
	struct t4t_io io = {.fn = fn, .ctx = ctx};
	struct nfcs_t4t_tag tag;
	uint8_t nlen_be[NFCS_T4T_NLEN_LEN];
	size_t count;
	uint8_t pw;
	int ret;

	if ((fn == NULL) || (msg == NULL) || (len == 0U)) {
		LOG_DBG("write: bad argument");
		return -EINVAL;
	}

	ret = run_detect(&io, &tag);
	if (ret != 0) {
		return ret;
	}

	/* T4TOP RQ_T4T_NDA_058 item 2. */
	if (tag.cc.write_access != NFCS_T4T_ACCESS_FREE) {
		LOG_DBG("write: NDEF file write access %02x, not granted", tag.cc.write_access);
		return -EACCES;
	}

	/* T4TOP section 5.5.7, update procedure item 1; max_size is at least 5, so no wrap. */
	if (len > (size_t)tag.cc.max_size - NFCS_T4T_NLEN_LEN) {
		LOG_DBG("write: %zu bytes do not fit a file of %u bytes", len, tag.cc.max_size);
		return -ENOSPC;
	}

	if (tag.cc.mlc < NFCS_T4T_MLC_WRITE_MIN) {
		LOG_DBG("write: MLc %u is below %u", tag.cc.mlc, NFCS_T4T_MLC_WRITE_MIN);
		return -ENOTSUP;
	}

	ret = nfcs_t4t_pieces(len, tag.cc.mlc, &pw, &count);
	if (ret != 0) {
		return ret;
	}

	/* a. NLEN to 0000h. T4TOP section 5.5.7, update procedure item 2. */
	ret = update_binary(&io, 0U, nlen_zero, NFCS_T4T_NLEN_LEN);
	if (ret != 0) {
		LOG_DBG("write: clearing NLEN failed, %d", ret);
		return ret;
	}

	/* b. The message, piece by piece, ascending. T4TOP section 5.5.7, item 3. */
	for (size_t k = 0; k < count; k++) {
		size_t at = k * pw;
		uint8_t size = (uint8_t)MIN((size_t)pw, len - at);

		ret = update_binary(&io, (uint16_t)(NFCS_T4T_MSG_OFFSET + at), &msg[at], size);
		if (ret != 0) {
			LOG_DBG("write: piece %zu of %zu failed, %d", k, count, ret);
			return ret;
		}
	}

	/* c. NLEN to the message length. T4TOP section 5.5.7, item 4. */
	sys_put_be16((uint16_t)len, nlen_be);
	ret = update_binary(&io, 0U, nlen_be, NFCS_T4T_NLEN_LEN);
	if (ret != 0) {
		LOG_DBG("write: setting NLEN failed, %d", ret);
		return ret;
	}

	LOG_DBG("write: %zu bytes in %zu pieces of %u", len, count, pw);

	return 0;
}
#endif /* CONFIG_NFC_STACK_TAG_T4T_WRITE */
