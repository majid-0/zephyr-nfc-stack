/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.3, 4.4.1 to 4.4.4, 5.1.1, 5.1.2, 5.2, 5.3, 5.5 to 5.7, 5.9, 7.2, 7.5.1 to 7.5.3,
 *          Tables 3 to 6, 10, 11, 14 to 22, 25 to 30, 33, 34 and Appendix C.3; NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) sections 9.3.1, 9.4 and 9.5.2;
 *          ISO/IEC 15693-3:2019 clauses 4.1, 7.1 and 10.4.18
 */

/*
 * NDEF detection, read and write on a Type 5 tag. The contract, the terms
 * (byte address, BLEN, L_CC, E, b, t, Lf, n, UID) and every constant are in
 * t5t.h.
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

#include "t5t.h"

LOG_MODULE_REGISTER(nfcs_l4_t5t, CONFIG_NFC_STACK_TAG_T5T_LOG_LEVEL);

/* CC byte 2 value that marks the 8-byte CC. T5T Table 4, Req 11.16. */
#define CC2_LONG 0x00U

/* Index of the 2-byte MLEN in an 8-byte CC, most significant byte first. T5T Table 4. */
#define CC_MLEN_LONG 6U

/* Parameter offset in a command: after REQ_FLAG, CMD_CODE and the UID. T5T Table 14. */
#define CMD_PARAM NFCS_T5T_CMD_HDR_LEN

BUILD_ASSERT(NFCS_T5T_WIN_MAX >= NFCS_T5T_BLEN_MAX, "the window holds the answer of block 0");
BUILD_ASSERT(NFCS_T5T_RX_MAX >= 1U + NFCS_T5T_BLEN_MAX, "the answer of block 0 fits");
BUILD_ASSERT(NFCS_T5T_RX_MAX >= NFCS_T5T_ERR_RESP_LEN, "an error answer fits");

/*
 * The working memory of one call besides struct nfcs_t5t_tag: the exchange
 * function and its context, the UID, the one struct nfcs_xfer, and the
 * command and answer buffers.
 */
struct t5t_io {
	nfcs_exchange_fn fn;
	void *ctx;
	const uint8_t *uid;
	struct nfcs_xfer xfer;
	uint8_t cmd[NFCS_T5T_CMD_MAX];
	uint8_t rx[NFCS_T5T_RX_MAX];
};

#ifdef CONFIG_NFC_STACK_TAG_T5T_WRITE
/* The write being carried out; see nfcs_t5t_write_ndef() in t5t.h. */
struct t5t_plan {
	const uint8_t *msg;
	uint32_t len;
	/* t, Lf, e = t + Lf + len, and whether e + 1 gets the Terminator. */
	uint32_t t;
	uint32_t lf;
	uint32_t e;
	bool term;
};
#endif

/* The last block number a command of this build can address. T5T section 4.1. */
#ifdef CONFIG_NFC_STACK_TAG_T5T_EXTENDED
#define BLOCK_LAST (NFCS_T5T_BLOCKS_2B - 1U)
#else
#define BLOCK_LAST (NFCS_T5T_BLOCKS_1B - 1U)
#endif

/* BLEN is one of the four block lengths. T5T section 4.1, Req 6.1. */
static bool blen_ok(size_t blen)
{
	return (blen == 4U) || (blen == 8U) || (blen == 16U) || (blen == 32U);
}

int nfcs_t5t_cc_parse(const uint8_t *cc, size_t len, struct nfcs_t5t_cc *out)
{
	uint8_t major;
	uint8_t read;

	if ((cc == NULL) || (out == NULL) || (len < NFCS_T5T_CC_LEN_SHORT)) {
		LOG_DBG("CC: bad argument, %zu bytes", len);
		return -EINVAL;
	}

	if ((cc[0] != NFCS_T5T_CC_MAGIC_1B) && (cc[0] != NFCS_T5T_CC_MAGIC_2B)) {
		LOG_DBG("CC byte 0 %02x is not a magic number", cc[0]);
		return -ENOENT;
	}

#ifndef CONFIG_NFC_STACK_TAG_T5T_EXTENDED
	if (cc[0] == NFCS_T5T_CC_MAGIC_2B) {
		LOG_DBG("CC byte 0 %02x: 2-byte block addresses not supported", cc[0]);
		return -ENOTSUP;
	}
#endif

	major = (cc[1] >> NFCS_T5T_CC1_MAJOR_SHIFT) & NFCS_T5T_CC1_MAJOR_MASK;
	if (major != NFCS_T5T_CC_MAJOR) {
		LOG_DBG("CC byte 1 %02x: major version %u not supported", cc[1], major);
		return -ENOTSUP;
	}

	read = (cc[1] >> NFCS_T5T_CC1_READ_SHIFT) & NFCS_T5T_CC1_READ_MASK;
	if (read != NFCS_T5T_ACCESS_ALWAYS) {
		LOG_DBG("CC byte 1 %02x: read access not granted", cc[1]);
		return -ENOENT;
	}

	if ((cc[2] == CC2_LONG) && (len < NFCS_T5T_CC_LEN_LONG)) {
		LOG_DBG("CC: 8-byte CC given in %zu bytes", len);
		return -EINVAL;
	}

	out->magic = cc[0];
	out->access = cc[1];
	out->features = cc[3];
	if (cc[2] != CC2_LONG) {
		out->len = NFCS_T5T_CC_LEN_SHORT;
		out->area_size = (uint32_t)cc[2] * NFCS_T5T_MLEN_UNIT;
	} else {
		out->len = NFCS_T5T_CC_LEN_LONG;
		out->area_size = (uint32_t)sys_get_be16(&cc[CC_MLEN_LONG]) * NFCS_T5T_MLEN_UNIT;
	}

	return 0;
}

uint32_t nfcs_t5t_area_end(const struct nfcs_t5t_cc *cc, uint8_t blen)
{
	uint32_t nb_max =
		(cc->magic == NFCS_T5T_CC_MAGIC_1B) ? NFCS_T5T_BLOCKS_1B : NFCS_T5T_BLOCKS_2B;

	return MIN((uint32_t)cc->len + cc->area_size, nb_max * blen);
}

/* REQ_FLAG, the command code and the UID: the first NFCS_T5T_CMD_HDR_LEN bytes. */
static void put_header(uint8_t *cmd, uint8_t code, const uint8_t *uid)
{
	cmd[0] = NFCS_T5T_REQ_FLAG;
	cmd[1] = code;
	(void)memcpy(&cmd[2], uid, NFCS_T5T_UID_LEN);
}

int nfcs_t5t_build_read(uint8_t cmd[NFCS_T5T_CMD_MAX], const uint8_t uid[NFCS_T5T_UID_LEN],
			uint32_t block, uint32_t count)
{
	uint8_t *p;

	if ((cmd == NULL) || (uid == NULL) || (count == 0U) || (block > BLOCK_LAST) ||
	    (count - 1U > BLOCK_LAST - block)) {
		LOG_DBG("build READ: bad argument, block %u count %u", block, count);
		return -EINVAL;
	}

	p = &cmd[CMD_PARAM];

#ifdef CONFIG_NFC_STACK_TAG_T5T_EXTENDED
	if (block >= NFCS_T5T_BLOCKS_1B) {
		if (count == 1U) {
			/* T5T Table 27; BNo low byte first, Digital 2.3 section 9.3.1. */
			put_header(cmd, NFCS_T5T_CMD_EXT_READ_SINGLE, uid);
			sys_put_le16((uint16_t)block, p);
			size_t n = CMD_PARAM + 2U;

			return (int)n;
		}

		/* T5T Table 33; ISO/IEC 15693-3:2019 clause 10.4.18: NB has 2 bytes. */
		put_header(cmd, NFCS_T5T_CMD_EXT_READ_MULTI, uid);
		sys_put_le16((uint16_t)block, p);
		sys_put_le16((uint16_t)(count - 1U), &p[2]);
		size_t n = CMD_PARAM + 4U;

		return (int)n;
	}
#endif

	/* The 1-byte forms only: no READ spans blocks 255 and 256. */
	if (count - 1U > NFCS_T5T_BLOCKS_1B - 1U - block) {
		LOG_DBG("build READ: blocks %u to %u cross block 255", block, block + count - 1U);
		return -EINVAL;
	}
	if (count == 1U) {
		/* T5T Table 19. */
		put_header(cmd, NFCS_T5T_CMD_READ_SINGLE, uid);
		p[0] = (uint8_t)block;
		size_t n = CMD_PARAM + 1U;

		return (int)n;
	}
	/* T5T Table 25: NB is the number of blocks less one. */
	put_header(cmd, NFCS_T5T_CMD_READ_MULTI, uid);
	p[0] = (uint8_t)block;
	p[1] = (uint8_t)(count - 1U);
	size_t n = CMD_PARAM + 2U;

	return (int)n;
}

#ifdef CONFIG_NFC_STACK_TAG_T5T_WRITE
int nfcs_t5t_build_write(uint8_t cmd[NFCS_T5T_CMD_MAX], const uint8_t uid[NFCS_T5T_UID_LEN],
			 uint32_t block, const uint8_t *data, uint8_t blen)
{
	uint8_t *p;

	if ((cmd == NULL) || (uid == NULL) || (data == NULL) || (block > BLOCK_LAST) ||
	    !blen_ok(blen)) {
		LOG_DBG("build WRITE: bad argument, block %u BLEN %u", block, blen);
		return -EINVAL;
	}

	p = &cmd[CMD_PARAM];

#ifdef CONFIG_NFC_STACK_TAG_T5T_EXTENDED
	if (block >= NFCS_T5T_BLOCKS_1B) {
		/* T5T Table 29. */
		put_header(cmd, NFCS_T5T_CMD_EXT_WRITE_SINGLE, uid);
		sys_put_le16((uint16_t)block, p);
		(void)memcpy(&p[2], data, blen);
		size_t n = CMD_PARAM + 2U + (size_t)blen;

		return (int)n;
	}
#endif

	/* T5T Table 21. */
	put_header(cmd, NFCS_T5T_CMD_WRITE_SINGLE, uid);
	p[0] = (uint8_t)block;
	(void)memcpy(&p[1], data, blen);
	size_t n = CMD_PARAM + 1U + (size_t)blen;

	return (int)n;
}
#endif /* CONFIG_NFC_STACK_TAG_T5T_WRITE */

int nfcs_t5t_resp_check(enum nfcs_t5t_cmd cmd, int ret, const struct nfcs_xfer *xfer,
			size_t data_len)
{
	const char *what = (cmd == NFCS_T5T_READ) ? "READ" : "WRITE";
	size_t rx_len;
	uint8_t flag;

	if (ret == -EMSGSIZE) {
		LOG_DBG("%s: answer longer than its buffer", what);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("%s: exchange failed, %d", what, ret);
		return ret;
	}

	rx_len = xfer->rx_len;
	if ((rx_len == 0U) || (xfer->rx_last_bits != 0U)) {
		LOG_DBG("%s: answer of %zu bytes, %u last bits", what, rx_len, xfer->rx_last_bits);
		return -EPROTO;
	}

	flag = xfer->rx[0];
	if ((flag & NFCS_T5T_RES_ERROR) != 0U) {
		if (rx_len != NFCS_T5T_ERR_RESP_LEN) {
			LOG_DBG("%s: error answer of %zu bytes", what, rx_len);
			return -EPROTO;
		}
		LOG_DBG("%s: refused by the tag, flags %02x, error code %02x", what, flag,
			xfer->rx[1]);
		return (cmd == NFCS_T5T_READ) ? -EPROTO : -EACCES;
	}
	if (flag != 0x00U) {
		LOG_DBG("%s: RES_FLAG %02x has an RFU bit set", what, flag);
		return -EPROTO;
	}

	if (cmd == NFCS_T5T_READ) {
		if (((data_len == 0U) && !blen_ok(rx_len - 1U)) ||
		    ((data_len != 0U) && (rx_len != (1U + data_len)))) {
			LOG_DBG("READ: answer of %zu bytes, %zu data bytes expected (0: BLEN)",
				rx_len, data_len);
			return -EPROTO;
		}
	} else if (rx_len != 1U) {
		LOG_DBG("WRITE: answer of %zu bytes", rx_len);
		return -EPROTO;
	} else {
		/* WRITE with its one-byte answer. */
	}

	return 0;
}

/* One exchange of io->cmd, @p tx_len bytes, into io->rx; the exchange's own code. */
static int io_round_trip(struct t5t_io *io, size_t tx_len, size_t rx_cap)
{
	int ret;

	io->xfer = (struct nfcs_xfer){
		.tx = io->cmd,
		.tx_len = tx_len,
		.rx = io->rx,
		.rx_cap = rx_cap,
		.flags = 0U,
		.timeout = K_MSEC(NFCS_T5T_XFER_TIMEOUT_MS),
	};

	LOG_HEXDUMP_DBG(io->cmd, tx_len, "tx");

	ret = io->fn(io->ctx, &io->xfer);
	if (ret == 0) {
		LOG_HEXDUMP_DBG(io->rx, MIN(io->xfer.rx_len, rx_cap), "rx");
	}

	return ret;
}

/*
 * READ of @p count blocks from @p block into the tag's window. @p blen is 0
 * for the READ of block 0, before BLEN is known; the window then holds the
 * one block of the answer's length.
 */
static int read_blocks(struct t5t_io *io, struct nfcs_t5t_tag *tag, uint32_t block, uint32_t count,
		       uint8_t blen)
{
	size_t data_len = (size_t)count * blen;
	size_t rx_cap = (blen == 0U) ? (1U + NFCS_T5T_BLEN_MAX) : (1U + data_len);
	int len;
	int ret;

	__ASSERT_NO_MSG(rx_cap <= sizeof(io->rx));

	tag->win_block = -1;

	len = nfcs_t5t_build_read(io->cmd, io->uid, block, count);
	if (len < 0) {
		return len;
	}

	ret = io_round_trip(io, (size_t)len, rx_cap);
	ret = nfcs_t5t_resp_check(NFCS_T5T_READ, ret, &io->xfer, data_len);
	if (ret != 0) {
		LOG_DBG("READ of %u blocks from %u: %d", count, block, ret);
		return ret;
	}

	(void)memcpy(tag->win, &io->rx[1], io->xfer.rx_len - 1U);
	tag->win_block = (int32_t)block;
	tag->win_blocks = (uint8_t)count;

	return 0;
}

/* True when block @p blk is in the tag's window. */
static bool in_window(const struct nfcs_t5t_tag *tag, uint32_t blk)
{
	return (tag->win_block >= 0) && (blk >= (uint32_t)tag->win_block) &&
	       (blk - (uint32_t)tag->win_block < tag->win_blocks);
}

/*
 * Make the window hold byte address @p addr, with a READ from its block
 * when it does not (t5t.h, "READs"). The block is at most that of E - 1:
 * when E lies inside a block, the bytes of that block from E on are read
 * too, as the bytes around the CC are. The READ covers k blocks with MBREAD
 * set, one without; it never asks for a block past that of E - 1, nor
 * crosses from block 255 to 256.
 */
static int fetch(struct t5t_io *io, struct nfcs_t5t_tag *tag, uint32_t addr)
{
	uint32_t blk = addr / tag->blen;
	uint32_t last = (tag->area_end - 1U) / tag->blen;
	uint32_t k = 1U;

	__ASSERT(blk <= last, "block %u past the block of E - 1, %u", blk, last);

	if (in_window(tag, blk)) {
		return 0;
	}

	if ((tag->cc.features & NFCS_T5T_CC3_MBREAD) != 0U) {
		k = NFCS_T5T_WIN_MAX / tag->blen;
		k = MIN(k, last - blk + 1U);
		if (blk < NFCS_T5T_BLOCKS_1B) {
			k = MIN(k, NFCS_T5T_BLOCKS_1B - blk);
		}
	}

	return read_blocks(io, tag, blk, k, tag->blen);
}

/* The tag's byte at byte address @p addr, in a block up to that of E - 1. */
static int tag_byte(struct t5t_io *io, struct nfcs_t5t_tag *tag, uint32_t addr, uint8_t *val)
{
	int ret = fetch(io, tag, addr);

	if (ret != 0) {
		return ret;
	}

	*val = tag->win[addr - (uint32_t)tag->win_block * tag->blen];

	return 0;
}

/* Steps 1 and 2 of nfcs_t5t_detect(): the CC, BLEN and E. */
static int cc_fetch(struct t5t_io *io, struct nfcs_t5t_tag *tag)
{
	uint8_t cc[NFCS_T5T_CC_LEN_LONG];
	size_t cc_len;
	uint8_t blen;
	int ret;

	ret = read_blocks(io, tag, 0U, 1U, 0U);
	if (ret != 0) {
		return ret;
	}

	blen = (uint8_t)(io->xfer.rx_len - 1U);
	cc_len = MIN((size_t)blen, sizeof(cc));
	(void)memcpy(cc, tag->win, cc_len);

	/* BLEN 4 and an 8-byte CC: its bytes 4 to 7 are in block 1. T5T NOTE under Req 40. */
	if ((blen == NFCS_T5T_CC_LEN_SHORT) && (cc[2] == CC2_LONG)) {
		ret = read_blocks(io, tag, 1U, 1U, blen);
		if (ret != 0) {
			return ret;
		}
		(void)memcpy(&cc[NFCS_T5T_CC_LEN_SHORT], tag->win, NFCS_T5T_CC_LEN_SHORT);
		cc_len = NFCS_T5T_CC_LEN_LONG;
	}

	LOG_HEXDUMP_DBG(cc, cc_len, "CC");

	ret = nfcs_t5t_cc_parse(cc, cc_len, &tag->cc);
	if (ret != 0) {
		return ret;
	}

	tag->blen = blen;
	tag->area_end = nfcs_t5t_area_end(&tag->cc, blen);

	LOG_DBG("BLEN %u, CC of %u bytes, area of %u bytes, E %u, CC byte 3 %02x", blen,
		tag->cc.len, tag->cc.area_size, tag->area_end, tag->cc.features);

	return 0;
}

/*
 * The L field of the TLV whose T byte is at @p i: its size in @p lf and the
 * length it holds in @p length, with the checks of nfcs_t5t_detect() step 3.
 */
static int read_len(struct t5t_io *io, struct nfcs_t5t_tag *tag, uint32_t i, uint32_t *lf,
		    uint32_t *length)
{
	uint32_t e = tag->area_end;
	uint8_t be[2];
	uint8_t l0;
	int ret;

	if (i + 1U >= e) {
		LOG_DBG("TLV at %u: L field at or past E %u", i, e);
		return -EPROTO;
	}

	ret = tag_byte(io, tag, i + 1U, &l0);
	if (ret != 0) {
		return ret;
	}

	if (l0 != NFCS_T5T_LEN_3BYTE) {
		*lf = 1U;
		*length = l0;
	} else {
		if (i + 3U >= e) {
			LOG_DBG("TLV at %u: 3-byte L field past E %u", i, e);
			return -EPROTO;
		}
		ret = tag_byte(io, tag, i + 2U, &be[0]);
		if (ret == 0) {
			ret = tag_byte(io, tag, i + 3U, &be[1]);
		}
		if (ret != 0) {
			return ret;
		}
		*lf = 3U;
		*length = sys_get_be16(be);
		/* FFFFh is RFU. T5T section 4.4.1. */
		if (*length > NFCS_T5T_LEN_MAX) {
			LOG_DBG("TLV at %u: length FFFFh is RFU", i);
			return -EPROTO;
		}
	}

	if (i + 1U + *lf + *length > e) {
		LOG_DBG("TLV at %u: length %u runs past E %u", i, *length, e);
		return -EPROTO;
	}

	return 0;
}

/* nfcs_t5t_detect() over the call's io. */
static int detect(struct t5t_io *io, struct nfcs_t5t_tag *tag)
{
	uint32_t i;
	uint32_t lf = 0U;
	uint32_t length = 0U;
	uint8_t type;
	int ret;

	tag->win_block = -1;
	tag->win_blocks = 0U;

	ret = cc_fetch(io, tag);
	if (ret != 0) {
		return ret;
	}

	/* The walk starts right after the CC. T5T Req 13.1, Req 40 symbol 3. */
	for (i = tag->cc.len; i < tag->area_end; i += 1U + lf + length) {
		ret = tag_byte(io, tag, i, &type);
		if (ret != 0) {
			return ret;
		}

		if (type == NFCS_T5T_TLV_TERMINATOR) {
			LOG_DBG("Terminator TLV at %u before any NDEF Message TLV", i);
			return -EPROTO;
		}

		ret = read_len(io, tag, i, &lf, &length);
		if (ret != 0) {
			return ret;
		}

		LOG_DBG("TLV %02x at %u: L field %u bytes, length %u", type, i, lf, length);

		if (type == NFCS_T5T_TLV_NDEF) {
			tag->tlv = i;
			tag->len_size = (uint8_t)lf;
			tag->msg_len = (uint16_t)length;
			return 0;
		}
	}

	LOG_DBG("no NDEF Message TLV below E %u", tag->area_end);

	return -EPROTO;
}

/* The argument checks every procedure shares: the function and the UID. */
static int uid_check(nfcs_exchange_fn fn, const uint8_t *uid)
{
	if ((fn == NULL) || (uid == NULL)) {
		LOG_DBG("bad argument");
		return -EINVAL;
	}
	if (uid[NFCS_T5T_UID_LEN - 1U] != NFCS_T5T_UID_MSB) {
		LOG_DBG("UID byte 8 is %02x, not %02x: wrong order?", uid[NFCS_T5T_UID_LEN - 1U],
			NFCS_T5T_UID_MSB);
		return -EINVAL;
	}

	return 0;
}

int nfcs_t5t_detect(nfcs_exchange_fn fn, void *ctx, const uint8_t uid[NFCS_T5T_UID_LEN],
		    struct nfcs_t5t_tag *tag)
{
	struct t5t_io io = {.fn = fn, .ctx = ctx, .uid = uid};

	if (tag == NULL) {
		LOG_DBG("detect: bad argument");
		return -EINVAL;
	}
	if (uid_check(fn, uid) != 0) {
		return -EINVAL;
	}

	return detect(&io, tag);
}

int nfcs_t5t_read_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t uid[NFCS_T5T_UID_LEN],
		       uint8_t *msg, size_t cap, size_t *len)
{
	struct t5t_io io = {.fn = fn, .ctx = ctx, .uid = uid};
	struct nfcs_t5t_tag tag;
	uint32_t addr;
	uint32_t end;
	uint32_t win_end;
	uint32_t chunk;
	uint32_t n;
	size_t k = 0U;
	int ret;

	if ((msg == NULL) || (len == NULL) || (cap == 0U)) {
		LOG_DBG("read: bad argument");
		return -EINVAL;
	}
	if (uid_check(fn, uid) != 0) {
		return -EINVAL;
	}

	ret = detect(&io, &tag);
	if (ret != 0) {
		return ret;
	}

	/* A length below 04h is an empty NDEF message, not read. T5T Req 41 symbols 3 to 5. */
	n = tag.msg_len;
	if (n < NFCS_T5T_MSG_LEN_MIN) {
		LOG_DBG("read: length %u, an empty NDEF message", n);
		return -ENOENT;
	}

	if (n > cap) {
		LOG_DBG("read: message of %u bytes, buffer of %zu", n, cap);
		*len = n;
		return -EMSGSIZE;
	}

	/* The message, t + 1 + Lf to t + Lf + n, window by window. T5T Req 41 symbol 5. */
	addr = tag.tlv + 1U + tag.len_size;
	end = addr + n;
	while (addr < end) {
		ret = fetch(&io, &tag, addr);
		if (ret != 0) {
			return ret;
		}
		win_end = ((uint32_t)tag.win_block + tag.win_blocks) * tag.blen;
		chunk = MIN(end, win_end) - addr;
		(void)memcpy(&msg[k], &tag.win[addr - (uint32_t)tag.win_block * tag.blen], chunk);
		k += chunk;
		addr += chunk;
	}

	*len = k;

	return 0;
}

#ifdef CONFIG_NFC_STACK_TAG_T5T_WRITE
/*
 * The value byte address @p addr has after the first pass, when the call
 * sets it; false for a byte the call sends back as the tag returned it.
 * T5T Req 42 symbols 4, 5 and 7.
 */
static bool planned_value(const struct t5t_plan *plan, uint32_t addr, uint8_t *val)
{
	uint8_t be[2];

	if (addr == plan->t + 1U) {
		/* A 1-byte length of 00h first. T5T Req 42 symbol 4. */
		*val = 0x00U;
		return true;
	}
	if ((plan->lf == 3U) && (addr > plan->t + 1U) && (addr <= plan->t + 3U)) {
		sys_put_be16((uint16_t)plan->len, be);
		*val = be[addr - plan->t - 2U];
		return true;
	}
	if ((addr > plan->t + plan->lf) && (addr <= plan->e)) {
		*val = plan->msg[addr - plan->t - plan->lf - 1U];
		return true;
	}
	if (plan->term && (addr == plan->e + 1U)) {
		*val = NFCS_T5T_TLV_TERMINATOR;
		return true;
	}

	return false;
}

/* WRITE of @p data to block @p blk. */
static int write_block(struct t5t_io *io, const struct nfcs_t5t_tag *tag, uint32_t blk,
		       const uint8_t *data)
{
	int len;
	int ret;

	len = nfcs_t5t_build_write(io->cmd, io->uid, blk, data, tag->blen);
	if (len < 0) {
		return len;
	}

	ret = io_round_trip(io, (size_t)len, NFCS_T5T_ERR_RESP_LEN);
	ret = nfcs_t5t_resp_check(NFCS_T5T_WRITE, ret, &io->xfer, 0U);
	if (ret != 0) {
		LOG_DBG("WRITE of block %u: %d", blk, ret);
	}

	return ret;
}

/*
 * Block @p blk as the first pass leaves it, built and written. A byte the
 * pass does not set is taken from the window, which a READ fills only when
 * the block has such a byte. The pass writes each block once in ascending
 * order, so no byte is taken from a block already written. The content of
 * the block of t + 1 is kept in @p first for the final pass.
 */
static int write_first_pass_block(struct t5t_io *io, struct nfcs_t5t_tag *tag,
				  const struct t5t_plan *plan, uint32_t blk, uint8_t *first)
{
	uint8_t data[NFCS_T5T_BLEN_MAX];
	uint32_t base = blk * tag->blen;
	int ret;

	for (uint32_t k = 0U; k < tag->blen; k++) {
		if (planned_value(plan, base + k, &data[k])) {
			continue;
		}
		ret = tag_byte(io, tag, base + k, &data[k]);
		if (ret != 0) {
			return ret;
		}
	}

	if (blk == (plan->t + 1U) / tag->blen) {
		(void)memcpy(first, data, tag->blen);
	}

	return write_block(io, tag, blk, data);
}

int nfcs_t5t_write_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t uid[NFCS_T5T_UID_LEN],
			const uint8_t *msg, size_t len)
{
	struct t5t_io io = {.fn = fn, .ctx = ctx, .uid = uid};
	struct nfcs_t5t_tag tag;
	struct t5t_plan plan;
	uint8_t first[NFCS_T5T_BLEN_MAX];
	uint32_t room;
	uint32_t o;
	uint32_t lo;
	uint32_t hi;
	uint8_t next;
	int ret;

	if ((msg == NULL) || (len == 0U)) {
		LOG_DBG("write: bad argument");
		return -EINVAL;
	}
	if (uid_check(fn, uid) != 0) {
		return -EINVAL;
	}

	ret = detect(&io, &tag);
	if (ret != 0) {
		return ret;
	}

	if ((tag.cc.access & NFCS_T5T_CC1_WRITE_MASK) != NFCS_T5T_ACCESS_ALWAYS) {
		LOG_DBG("write: CC byte 1 %02x does not grant write access", tag.cc.access);
		return -EACCES;
	}

	if ((tag.cc.features & NFCS_T5T_CC3_SPECIAL_FRAME) != 0U) {
		LOG_DBG("write: the tag needs the Special Frame, CC byte 3 %02x", tag.cc.features);
		return -ENOTSUP;
	}

	if (len > NFCS_T5T_LEN_MAX) {
		LOG_DBG("write: %zu bytes, no L field codes it", len);
		return -ENOSPC;
	}

	/* The room R: up to a TLV that follows, which is never changed. T5T Req 14.4. */
	o = tag.tlv + 1U + tag.len_size + tag.msg_len;
	room = tag.area_end;
	if (o < tag.area_end) {
		ret = tag_byte(&io, &tag, o, &next);
		if (ret != 0) {
			return ret;
		}
		if (next != NFCS_T5T_TLV_TERMINATOR) {
			LOG_DBG("write: TLV %02x at %u follows, room ends there", next, o);
			room = o;
		}
	}

	plan.msg = msg;
	plan.len = (uint32_t)len;
	plan.t = tag.tlv;
	plan.lf = (len <= NFCS_T5T_LEN_1BYTE_MAX) ? 1U : 3U;
	plan.e = plan.t + plan.lf + plan.len;
	if (plan.e >= room) {
		LOG_DBG("write: %zu bytes from TLV %u end at %u, room ends at %u", len, plan.t,
			plan.e, room);
		return -ENOSPC;
	}
	plan.term = (plan.e + 1U < room);

	LOG_DBG("write: %u bytes at TLV %u, L field %u bytes, Terminator %s", plan.len, plan.t,
		plan.lf, plan.term ? "yes" : "no");

	/* First pass: length 00h, the message and the Terminator, ascending. T5T C.3. */
	lo = (plan.t + 1U) / tag.blen;
	hi = (plan.term ? (plan.e + 1U) : plan.e) / tag.blen;
	for (uint32_t blk = lo; blk <= hi; blk++) {
		ret = write_first_pass_block(&io, &tag, &plan, blk, first);
		if (ret != 0) {
			return ret;
		}
	}

	/* Final pass: the length, one WRITE of the block of t + 1. T5T Req 42 symbol 6. */
	first[(plan.t + 1U) - lo * tag.blen] =
		(plan.lf == 1U) ? (uint8_t)plan.len : NFCS_T5T_LEN_3BYTE;

	return write_block(&io, &tag, lo, first);
}
#endif /* CONFIG_NFC_STACK_TAG_T5T_WRITE */
