/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5.1 to 5.4,
 *          6.1, 6.3, 6.4.1 to 6.4.3 and Appendices B, C and D; NFC Forum Digital Protocol 2.3
 *          (2021-08-03) Reqs 12.3.1.1, 12.4.1.1 and 12.6.1.2; NFC Forum Digital Protocol 1.0
 *          (2010-11-17) Table 55, Reqs 9.8.3.3 and 9.9.1.3 and Appendix A.5 Table 118
 */

/*
 * NDEF detection, read and write on a Type 2 tag. The contract, the terms
 * (ByteAddr, sector, BNo', area, D, data index, B, t, Lf, S) and every
 * constant are in t2t.h.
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

#include "t2t.h"

LOG_MODULE_REGISTER(nfcs_l4_t2t, CONFIG_NFC_STACK_TAG_T2T_LOG_LEVEL);

/* CC1: major version, bits 7..4; minor version, bits 3..0. T2TOP section 6.1 item 2. */
#define CC1_MAJOR GENMASK(7, 4)

/* CC3: read access, bits 7..4; write access, bits 3..0. T2TOP section 6.1 item 4. */
#define CC3_READ GENMASK(7, 4)

/*
 * Lock and Memory Control TLV value: V0 bits 7..4 PageAddr and bits 3..0
 * ByteOffset; V2 bits 3..0 BytesPerPage, as an exponent of 2. T2TOP
 * RQ_T2T_MEM_022, RQ_T2T_MEM_023, RQ_T2T_MEM_027, RQ_T2T_MEM_028.
 */
#define CTL_V0_PAGE   GENMASK(7, 4)
#define CTL_V0_OFFSET GENMASK(3, 0)
#define CTL_V2_PAGE   GENMASK(3, 0)

/*
 * The 4 bits of an ACK or NACK; the WRITE answer byte holds them in bits
 * 3..0. Digital 2.3 Reqs 12.3.1.1 and 12.4.1.1; the ACK value, Digital 1.0
 * Table 55. Later versions of Digital Protocol moved the Type 2 Tag platform
 * to the Type 2 Tag specification, whose version after 1.1 is not on hand,
 * so the ACK and NACK values and the Type 2 waits keep their citation of
 * Digital Protocol 1.0 section 9 and Table 118.
 */
#define ACK_MASK GENMASK(3, 0)

#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
/*
 * S unknown (t2t.h, "Sectors"). Not a SecNo the layer ever selects: those are
 * 0 to NFCS_T2T_SECTORS - 1.
 */
#define SECTOR_UNKNOWN UINT8_MAX
BUILD_ASSERT(NFCS_T2T_SECTORS < SECTOR_UNKNOWN, "S unknown must differ from every sector");
#endif

/*
 * The working memory of one call besides struct nfcs_t2t_tag: the exchange
 * function, the one struct nfcs_xfer, the 6-byte command (a READ and packet
 * 1 use its first two bytes, packet 2 its first four), the 1-byte answer to
 * a WRITE or a SECTOR SELECT packet, and S. A call starts with S = 0
 * (t2t.h, "Sectors"), which the zero initialiser gives. Without
 * CONFIG_NFC_STACK_TAG_T2T_DYNAMIC every block lies in sector 0 and there is
 * no S.
 */
struct t2t_io {
	nfcs_exchange_fn fn;
	void *ctx;
	struct nfcs_xfer xfer;
	uint8_t cmd[NFCS_T2T_WRITE_CMD_LEN];
	uint8_t ack;
#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
	uint8_t sector;
#endif
};

#ifdef CONFIG_NFC_STACK_TAG_T2T_WRITE
/* The write being carried out, by data index; see nfcs_t2t_write_ndef() in t2t.h. */
struct t2t_plan {
	const uint8_t *msg;
	uint32_t len;
	/* t, Lf, e = t + Lf + len, and whether e + 1 gets the Terminator. */
	uint32_t t;
	uint32_t lf;
	uint32_t e;
	bool term;
};

/* The two passes of the write procedure. */
enum t2t_pass {
	PASS_A,
	PASS_B,
};
#endif

#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
/* How many bytes in [NFCS_T2T_DATA_START, end) lie in at least one recorded area. */
static uint32_t area_bytes_below(const struct nfcs_t2t_tag *tag, uint32_t end)
{
	uint32_t lo[NFCS_T2T_AREAS_MAX];
	uint32_t hi[NFCS_T2T_AREAS_MAX];
	size_t count = MIN(tag->area_count, NFCS_T2T_AREAS_MAX);
	size_t n = 0;
	uint32_t total = 0;
	uint32_t cur_lo;
	uint32_t cur_hi;

	/* Clip each area to [NFCS_T2T_DATA_START, end), sorted by start. */
	for (size_t k = 0; k < count; k++) {
		uint32_t s = MAX(tag->area[k].start, NFCS_T2T_DATA_START);
		uint32_t f = MIN(tag->area[k].start + tag->area[k].len, end);
		size_t j = n;

		if (s >= f) {
			continue;
		}
		while ((j > 0U) && (lo[j - 1U] > s)) {
			lo[j] = lo[j - 1U];
			hi[j] = hi[j - 1U];
			j--;
		}
		lo[j] = s;
		hi[j] = f;
		n++;
	}

	if (n == 0U) {
		return 0;
	}

	/* Merge, so that overlapping areas count once. */
	cur_lo = lo[0];
	cur_hi = hi[0];
	for (size_t k = 1; k < n; k++) {
		if (lo[k] > cur_hi) {
			total += cur_hi - cur_lo;
			cur_lo = lo[k];
			cur_hi = hi[k];
		} else {
			cur_hi = MAX(cur_hi, hi[k]);
		}
	}

	return total + (cur_hi - cur_lo);
}

#ifdef CONFIG_NFC_STACK_TAG_T2T_WRITE
static bool in_area(const struct nfcs_t2t_tag *tag, uint32_t addr)
{
	size_t count = MIN(tag->area_count, NFCS_T2T_AREAS_MAX);

	for (size_t k = 0; k < count; k++) {
		if ((addr >= tag->area[k].start) &&
		    (addr - tag->area[k].start < tag->area[k].len)) {
			return true;
		}
	}

	return false;
}
#endif

uint32_t nfcs_t2t_phys_addr(const struct nfcs_t2t_tag *tag, uint16_t index)
{
	uint32_t addr = NFCS_T2T_DATA_START + index;
	uint32_t next;

	/*
	 * phys(i) is the least a with a = 16 + i + (area bytes in [16, a]).
	 * Starting below it and applying the right-hand side only grows a and
	 * never passes it, so the loop ends on it; that a is no area byte.
	 */
	for (;;) {
		next = NFCS_T2T_DATA_START + index + area_bytes_below(tag, addr + 1U);
		if (next == addr) {
			return addr;
		}
		addr = next;
	}
}

#ifdef CONFIG_NFC_STACK_TAG_T2T_WRITE
/* The data index stored at @p addr, or false when @p addr holds no data byte. */
static bool data_index(const struct nfcs_t2t_tag *tag, uint32_t addr, uint32_t *index)
{
	if ((addr < NFCS_T2T_DATA_START) || in_area(tag, addr)) {
		return false;
	}

	*index = addr - NFCS_T2T_DATA_START - area_bytes_below(tag, addr);

	return true;
}
#endif

int nfcs_t2t_ctl_area(uint8_t type, const uint8_t v[3], struct nfcs_t2t_area *area)
{
	uint32_t page;
	uint32_t offset;
	uint32_t exp;
	uint32_t size;

	if (((type != NFCS_T2T_TLV_LOCK_CTRL) && (type != NFCS_T2T_TLV_MEM_CTRL)) || (v == NULL) ||
	    (area == NULL)) {
		LOG_DBG("control TLV: bad argument, type %02x", type);
		return -EINVAL;
	}

	page = FIELD_GET(CTL_V0_PAGE, v[0]);
	offset = FIELD_GET(CTL_V0_OFFSET, v[0]);
	exp = FIELD_GET(CTL_V2_PAGE, v[2]);
	size = (v[1] == 0U) ? NFCS_T2T_CTRL_SIZE_ZERO : v[1];

	if (exp == 0U) {
		LOG_DBG("control TLV %02x: BytesPerPage exponent 0h is RFU", type);
		return -EPROTO;
	}

	/* PageAddr x 2^BytesPerPage + ByteOffset. T2TOP RQ_T2T_MEM_023, RQ_T2T_MEM_028. */
	area->start = (page << exp) + offset;
	area->len = (type == NFCS_T2T_TLV_LOCK_CTRL)
			    ? DIV_ROUND_UP(size, NFCS_T2T_LOCK_BITS_PER_BYTE)
			    : size;

	return 0;
}

#else /* !CONFIG_NFC_STACK_TAG_T2T_DYNAMIC */

/* Without areas the data area is the bytes from NFCS_T2T_DATA_START on, in order. */
uint32_t nfcs_t2t_phys_addr(const struct nfcs_t2t_tag *tag, uint16_t index)
{
	ARG_UNUSED(tag);

	return NFCS_T2T_DATA_START + index;
}

#ifdef CONFIG_NFC_STACK_TAG_T2T_WRITE
static bool data_index(const struct nfcs_t2t_tag *tag, uint32_t addr, uint32_t *index)
{
	ARG_UNUSED(tag);

	if (addr < NFCS_T2T_DATA_START) {
		return false;
	}

	*index = addr - NFCS_T2T_DATA_START;

	return true;
}
#endif

#endif /* CONFIG_NFC_STACK_TAG_T2T_DYNAMIC */

/* B, the last known block. The tag must have D >= 1. */
static uint32_t last_block(const struct nfcs_t2t_tag *tag)
{
	return nfcs_t2t_phys_addr(tag, tag->data_size - 1U) / NFCS_T2T_BLOCK_SIZE;
}

/* True when block @p blk is one of the four blocks of the tag's window. */
static bool in_window(const struct nfcs_t2t_tag *tag, uint32_t blk)
{
	return (tag->win_block >= 0) && (blk >= (uint32_t)tag->win_block) &&
	       (blk - (uint32_t)tag->win_block < NFCS_T2T_READ_RESP_LEN / NFCS_T2T_BLOCK_SIZE);
}

/*
 * One exchange of io->cmd, @p tx_len bytes, into @p rx, with a timeout of
 * @p timeout_ms; the exchange's own code.
 */
static int t2t_exchange(struct t2t_io *io, size_t tx_len, uint8_t *rx, size_t rx_cap,
			uint32_t timeout_ms)
{
	io->xfer = (struct nfcs_xfer){
		.tx = io->cmd,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = rx_cap,
		.flags = 0U,
		.timeout = K_MSEC(timeout_ms),
	};

	LOG_HEXDUMP_DBG(io->cmd, tx_len, "tx");

	return io->fn(io->ctx, &io->xfer);
}

#if defined(CONFIG_NFC_STACK_TAG_T2T_DYNAMIC) || defined(CONFIG_NFC_STACK_TAG_T2T_WRITE)
/* The 1-byte answer in io->ack is an ACK, as the answer to a WRITE is accepted. */
static bool acked(const struct t2t_io *io)
{
	return (io->xfer.rx_len == 1U) && (io->xfer.rx_last_bits == NFCS_T2T_ACK_BITS) &&
	       (FIELD_GET(ACK_MASK, io->ack) == NFCS_T2T_ACK);
}
#endif

#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
/*
 * One try of a selection of sector @p s (t2t.h, "Selecting sector s"). 0 when
 * the selection is done; otherwise the try's code in *@p fail, and the return
 * value says whether the call ends at once (non-zero: that code) or another
 * try may follow (-EAGAIN).
 */
static int select_try(struct t2t_io *io, uint8_t s, int *fail)
{
	int ret;

	/* Packet 1. T2TOP section 5.3 Table 5, RQ_T2T_CSE_015. */
	io->cmd[0] = NFCS_T2T_SECTOR_SELECT;
	io->cmd[1] = NFCS_T2T_SECTOR_SELECT_2;
	io->ack = 0U;
	ret = t2t_exchange(io, NFCS_T2T_SEL1_CMD_LEN, &io->ack, sizeof(io->ack),
			   NFCS_T2T_XFER_TIMEOUT_MS);
	switch (ret) {
	case 0:
		LOG_DBG("SECTOR SELECT %u packet 1: answer %02x, %zu bytes, %u last bits", s,
			io->ack, io->xfer.rx_len, io->xfer.rx_last_bits);
		if (!acked(io)) {
			LOG_DBG("SECTOR SELECT %u packet 1: answer is not ACK", s);
			*fail = -EPROTO;
			return -EAGAIN;
		}
		break;
	case -EPROTO:
		/* A NACK: the tag holds no more than 1 KB. T2TOP RQ_T2T_CSE_015. */
		LOG_DBG("SECTOR SELECT %u packet 1: refused by the tag, no further try", s);
		return -EPROTO;
	case -EMSGSIZE:
		LOG_DBG("SECTOR SELECT %u packet 1: answer longer than 1 byte", s);
		*fail = -EPROTO;
		return -EAGAIN;
	case -ETIMEDOUT:
	case -EBADMSG:
		LOG_DBG("SECTOR SELECT %u packet 1: exchange failed, %d", s, ret);
		*fail = ret;
		return -EAGAIN;
	default:
		LOG_DBG("SECTOR SELECT %u packet 1: exchange failed, %d, call ends", s, ret);
		return ret;
	}

	/* Packet 2: SecNo and three RFU bytes 00h. T2TOP section 5.3 Table 5, RQ_T2T_CSE_017. */
	io->cmd[0] = s;
	(void)memset(&io->cmd[1], 0x00, NFCS_T2T_SEL2_CMD_LEN - 1U);
	io->ack = 0U;
	ret = t2t_exchange(io, NFCS_T2T_SEL2_CMD_LEN, &io->ack, sizeof(io->ack),
			   NFCS_T2T_SEL2_TIMEOUT_MS);
	switch (ret) {
	case -ETIMEDOUT:
		/* The passive ACK. T2TOP RQ_T2T_CSE_017; Digital 1.0 Req 9.8.3.3 (t2t.h). */
		io->sector = s;
		LOG_DBG("SECTOR SELECT %u packet 2: no answer, S = %u", s, s);
		return 0;
	case 0:
		LOG_DBG("SECTOR SELECT %u packet 2: answered %02x, %zu bytes, %u last bits", s,
			io->ack, io->xfer.rx_len, io->xfer.rx_last_bits);
		*fail = -EPROTO;
		return -EAGAIN;
	case -EPROTO:
	case -EMSGSIZE:
		LOG_DBG("SECTOR SELECT %u packet 2: answered (%d), refused", s, ret);
		*fail = -EPROTO;
		return -EAGAIN;
	case -EBADMSG:
		LOG_DBG("SECTOR SELECT %u packet 2: damaged answer", s);
		*fail = -EBADMSG;
		return -EAGAIN;
	default:
		LOG_DBG("SECTOR SELECT %u packet 2: exchange failed, %d, call ends", s, ret);
		return ret;
	}
}

/*
 * Select sector @p s (t2t.h, "Selecting sector s"): at most
 * NFCS_T2T_SELECT_TRIES tries. S is unknown from the first packet until a
 * passive ACK makes it @p s.
 */
static int select_sector(struct t2t_io *io, uint8_t s)
{
	int fail = -EPROTO;
	int ret;

	if (io->sector != SECTOR_UNKNOWN) {
		LOG_DBG("S %u -> unknown: selecting sector %u", io->sector, s);
	}
	io->sector = SECTOR_UNKNOWN;

	for (uint32_t k = 0U; k < NFCS_T2T_SELECT_TRIES; k++) {
		ret = select_try(io, s, &fail);
		if (ret != -EAGAIN) {
			return ret;
		}
		LOG_DBG("SECTOR SELECT %u: try %u of %u failed (%d)", s, k + 1U,
			NFCS_T2T_SELECT_TRIES, fail);
	}

	LOG_DBG("SECTOR SELECT %u: no try succeeded, %d", s, fail);

	return fail;
}

/* S made the sector of block @p blk, selecting it when it is not S. */
static int to_sector_of(struct t2t_io *io, uint32_t blk)
{
	uint8_t s = (uint8_t)(blk / NFCS_T2T_SECTOR_BLOCKS);

	return (io->sector == s) ? 0 : select_sector(io, s);
}

#else  /* !CONFIG_NFC_STACK_TAG_T2T_DYNAMIC */

/* Every block of a tag without the dynamic structure lies in sector 0, the one the tag is in. */
static int to_sector_of(struct t2t_io *io, uint32_t blk)
{
	ARG_UNUSED(io);
	ARG_UNUSED(blk);

	return 0;
}
#endif /* CONFIG_NFC_STACK_TAG_T2T_DYNAMIC */

/* READ of block @p blk, in its sector, into the tag's window. */
static int read_block(struct t2t_io *io, struct nfcs_t2t_tag *tag, uint32_t blk)
{
	uint8_t bno = (uint8_t)(blk % NFCS_T2T_SECTOR_BLOCKS);
	int ret;

	tag->win_block = -1;

	ret = to_sector_of(io, blk);
	if (ret != 0) {
		return ret;
	}

	io->cmd[0] = NFCS_T2T_READ;
	io->cmd[1] = bno;

	ret = t2t_exchange(io, NFCS_T2T_READ_CMD_LEN, tag->win, sizeof(tag->win),
			   NFCS_T2T_XFER_TIMEOUT_MS);
	if (ret == -EMSGSIZE) {
		LOG_DBG("READ %u: answer longer than %u bytes", blk, NFCS_T2T_READ_RESP_LEN);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("READ %u: exchange failed, %d", blk, ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(tag->win, MIN(io->xfer.rx_len, sizeof(tag->win)), "rx");

	if ((io->xfer.rx_len != NFCS_T2T_READ_RESP_LEN) || (io->xfer.rx_last_bits != 0U)) {
		LOG_DBG("READ %u: answer of %zu bytes, %u last bits", blk, io->xfer.rx_len,
			io->xfer.rx_last_bits);
		return -EPROTO;
	}

	tag->win_block = (int16_t)blk;

	return 0;
}

#ifdef CONFIG_NFC_STACK_TAG_T2T_WRITE
/* WRITE of io->cmd[2..5] to block @p blk; S is already the block's sector. */
static int write_block(struct t2t_io *io, uint32_t blk)
{
	int ret;

#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
	__ASSERT(io->sector == blk / NFCS_T2T_SECTOR_BLOCKS, "WRITE %u outside S", blk);
#endif

	io->cmd[0] = NFCS_T2T_WRITE;
	io->cmd[1] = (uint8_t)(blk % NFCS_T2T_SECTOR_BLOCKS);
	io->ack = 0U;

	LOG_DBG("WRITE %u: %02x %02x %02x %02x", blk, io->cmd[2], io->cmd[3], io->cmd[4],
		io->cmd[5]);

	ret = t2t_exchange(io, NFCS_T2T_WRITE_CMD_LEN, &io->ack, sizeof(io->ack),
			   NFCS_T2T_XFER_TIMEOUT_MS);
	if (ret == -EPROTO) {
		LOG_DBG("WRITE %u: refused by the tag", blk);
		return -EACCES;
	}
	if (ret != 0) {
		LOG_DBG("WRITE %u: exchange failed, %d", blk, ret);
		return ret;
	}

	LOG_DBG("WRITE %u: answer %02x, %zu bytes, %u last bits", blk, io->ack, io->xfer.rx_len,
		io->xfer.rx_last_bits);

	if (!acked(io)) {
		LOG_DBG("WRITE %u: answer is not ACK", blk);
		return -EPROTO;
	}

	return 0;
}
#endif /* CONFIG_NFC_STACK_TAG_T2T_WRITE */

#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
/*
 * The return to sector 0 (t2t.h) before a call returns @p ret: unless @p ret
 * is -EIO, -ECANCELED or -ENOTCONN, sector 0 is selected when S is not 0, and
 * a failure of that selection replaces @p ret.
 */
static int back_to_sector_0(struct t2t_io *io, int ret)
{
	int sel;

	if ((ret == -EIO) || (ret == -ECANCELED) || (ret == -ENOTCONN) || (io->sector == 0U)) {
		return ret;
	}

	sel = select_sector(io, 0U);
	if (sel != 0) {
		LOG_DBG("return to sector 0 failed (%d), replaces the result %d", sel, ret);
		return sel;
	}

	return ret;
}
#else
/* The tag never leaves sector 0. */
static int back_to_sector_0(struct t2t_io *io, int ret)
{
	ARG_UNUSED(io);

	return ret;
}
#endif

/*
 * The byte the tag holds at @p addr, from the window or from a READ.
 *
 * A window is used only for blocks at or below B. Every READ but the first
 * starts at or below B - 3, so all its blocks were at or below B when it
 * arrived. The first, of the CC, covers blocks 3 to 6, which may pass B when
 * D is small; an area recorded below phys(D - 1) can then make B grow, and
 * control_tlv() drops a window that passes B as it was before, so "at or
 * below B now" is "at or below B when the answer arrived" for every window
 * still held.
 */
static int tag_byte(struct t2t_io *io, struct nfcs_t2t_tag *tag, uint32_t addr, uint8_t *val)
{
	uint32_t blk = addr / NFCS_T2T_BLOCK_SIZE;
	uint32_t first;
	uint32_t start;
	int ret;

	__ASSERT(blk <= last_block(tag), "block %u past B", blk);

	if (!in_window(tag, blk)) {
		/*
		 * MAX(256 sec, MIN(blk, B - 3, 256 sec + 252)) (t2t.h, "READs"): the
		 * four blocks stay in the sector and, but for B in blocks 0 to 2 of
		 * its sector, at or below B. B is at least 4, so B - 3 does not wrap.
		 */
		first = blk - (blk % NFCS_T2T_SECTOR_BLOCKS);
		start = MIN(blk, last_block(tag) - 3U);
		start = MIN(start, first + NFCS_T2T_LAST_BLOCK - 3U);
		start = MAX(start, first);
		ret = read_block(io, tag, start);
		if (ret != 0) {
			return ret;
		}
	}

	*val = tag->win[addr - (uint32_t)tag->win_block * NFCS_T2T_BLOCK_SIZE];

	return 0;
}

/* The byte at data index @p i. */
static int data_byte(struct t2t_io *io, struct nfcs_t2t_tag *tag, uint32_t i, uint8_t *val)
{
	return tag_byte(io, tag, nfcs_t2t_phys_addr(tag, (uint16_t)i), val);
}

/*
 * The L field of the TLV whose T byte is at data index @p i: its size in
 * @p lf and the length it holds in @p length, with the checks of
 * nfcs_t2t_detect() step 3 for an NDEF Message TLV.
 */
static int read_len(struct t2t_io *io, struct nfcs_t2t_tag *tag, uint32_t i, uint32_t *lf,
		    uint32_t *length)
{
	uint32_t d = tag->data_size;
	uint8_t be[2];
	uint8_t l0;
	int ret;

	if (i + 1U >= d) {
		LOG_DBG("TLV at %u: L field past the data area", i);
		return -EPROTO;
	}

	ret = data_byte(io, tag, i + 1U, &l0);
	if (ret != 0) {
		return ret;
	}

	if (l0 != NFCS_T2T_LEN_3BYTE) {
		*lf = 1U;
		*length = l0;
	} else {
		if (i + 3U >= d) {
			LOG_DBG("TLV at %u: 3-byte L field past the data area", i);
			return -EPROTO;
		}
		ret = data_byte(io, tag, i + 2U, &be[0]);
		if (ret == 0) {
			ret = data_byte(io, tag, i + 3U, &be[1]);
		}
		if (ret != 0) {
			return ret;
		}
		*lf = 3U;
		*length = sys_get_be16(be);
	}

	/* Also refuses the RFU length FFFFh: D is at most 255 x 8 bytes. */
	if (i + 1U + *lf + *length > d) {
		LOG_DBG("TLV at %u: length %u runs past the data area of %u bytes", i, *length, d);
		return -EPROTO;
	}

	return 0;
}

#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
/* Steps 3 and 4 of nfcs_t2t_detect() for a Lock or Memory Control TLV at @p i. */
static int control_tlv(struct t2t_io *io, struct nfcs_t2t_tag *tag, uint32_t i, uint8_t type)
{
	struct nfcs_t2t_area area;
	uint32_t old_b;
	uint8_t v[NFCS_T2T_CTRL_LEN];
	uint8_t l;
	int ret;

	if (i + 2U + NFCS_T2T_CTRL_LEN > tag->data_size) {
		LOG_DBG("control TLV at %u: runs past the data area", i);
		return -EPROTO;
	}

	ret = data_byte(io, tag, i + 1U, &l);
	if (ret != 0) {
		return ret;
	}
	if (l != NFCS_T2T_CTRL_LEN) {
		LOG_DBG("control TLV at %u: L %02x, not %02x", i, l, NFCS_T2T_CTRL_LEN);
		return -EPROTO;
	}

	for (uint32_t k = 0; k < NFCS_T2T_CTRL_LEN; k++) {
		ret = data_byte(io, tag, i + 2U + k, &v[k]);
		if (ret != 0) {
			return ret;
		}
	}

	LOG_HEXDUMP_DBG(v, sizeof(v), "control TLV value");

	ret = nfcs_t2t_ctl_area(type, v, &area);
	if (ret != 0) {
		return ret;
	}

	LOG_DBG("control TLV %02x at %u: area %u, %u bytes", type, i, area.start, area.len);

	/* Also refuses every area below NFCS_T2T_DATA_START: the TLV lies at or above it. */
	if (area.start <= nfcs_t2t_phys_addr(tag, (uint16_t)(i + 4U))) {
		LOG_DBG("control TLV at %u: area at %u is not past its TLV", i, area.start);
		return -EPROTO;
	}

	if (tag->area_count >= NFCS_T2T_AREAS_MAX) {
		LOG_DBG("control TLV at %u: more than %u areas", i, NFCS_T2T_AREAS_MAX);
		return -ENOTSUP;
	}

	old_b = last_block(tag);
	tag->area[tag->area_count] = area;
	tag->area_count++;

	/* A window keeps only the blocks at or below B as it was when it arrived. */
	if ((last_block(tag) != old_b) && (tag->win_block >= 0) &&
	    ((uint32_t)tag->win_block + 3U > old_b)) {
		LOG_DBG("B grew from %u: window of block %d dropped", old_b, tag->win_block);
		tag->win_block = -1;
	}

	return 0;
}
#endif /* CONFIG_NFC_STACK_TAG_T2T_DYNAMIC */

/* nfcs_t2t_detect() over the call's io. */
static int detect(struct t2t_io *io, struct nfcs_t2t_tag *tag)
{
	uint32_t i = 0;
	uint32_t lf;
	uint32_t length;
	uint8_t type;
	int ret;

#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
	tag->area_count = 0U;
#endif
	tag->win_block = -1;

	ret = read_block(io, tag, NFCS_T2T_CC_BLOCK);
	if (ret != 0) {
		return ret;
	}

	(void)memcpy(tag->cc, tag->win, sizeof(tag->cc));
	LOG_HEXDUMP_DBG(tag->cc, sizeof(tag->cc), "CC");

	if (tag->cc[0] != NFCS_T2T_CC_MAGIC) {
		LOG_DBG("CC0 %02x is not the magic number", tag->cc[0]);
		return -ENOENT;
	}
	if (FIELD_GET(CC1_MAJOR, tag->cc[1]) != NFCS_T2T_CC_MAJOR) {
		LOG_DBG("CC1 %02x: major version not supported", tag->cc[1]);
		return -ENOTSUP;
	}
	if (FIELD_GET(CC3_READ, tag->cc[3]) != NFCS_T2T_CC3_READ_FREE) {
		LOG_DBG("CC3 %02x: read access not granted", tag->cc[3]);
		return -ENOENT;
	}

	tag->data_size = tag->cc[2] * NFCS_T2T_CC_SIZE_UNIT;

#ifndef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
	if (tag->data_size > NFCS_T2T_STATIC_DATA_SIZE) {
		LOG_DBG("CC2 %02x: dynamic memory structure not supported", tag->cc[2]);
		return -ENOTSUP;
	}
#endif

	while (i < tag->data_size) {
		ret = data_byte(io, tag, i, &type);
		if (ret != 0) {
			return ret;
		}

		switch (type) {
		case NFCS_T2T_TLV_NULL:
			i++;
			break;
		case NFCS_T2T_TLV_TERMINATOR:
			LOG_DBG("Terminator TLV at %u before any NDEF Message TLV", i);
			return -EPROTO;
		case NFCS_T2T_TLV_LOCK_CTRL:
		case NFCS_T2T_TLV_MEM_CTRL:
#ifdef CONFIG_NFC_STACK_TAG_T2T_DYNAMIC
			ret = control_tlv(io, tag, i, type);
			if (ret != 0) {
				return ret;
			}
			i += 2U + NFCS_T2T_CTRL_LEN;
			break;
#else
			LOG_DBG("control TLV %02x at %u: dynamic memory structure not supported",
				type, i);
			return -ENOTSUP;
#endif
		default:
			ret = read_len(io, tag, i, &lf, &length);
			if (ret != 0) {
				return ret;
			}
			LOG_DBG("TLV %02x at %u: L field %u bytes, length %u", type, i, lf, length);
			if (type == NFCS_T2T_TLV_NDEF) {
				tag->tlv = (uint16_t)i;
				tag->len_size = (uint8_t)lf;
				tag->msg_len = (uint16_t)length;
				return 0;
			}
			i += 1U + lf + length;
			break;
		}
	}

	LOG_DBG("no NDEF Message TLV in the data area of %u bytes", tag->data_size);

	return -EPROTO;
}

int nfcs_t2t_detect(nfcs_exchange_fn fn, void *ctx, struct nfcs_t2t_tag *tag)
{
	struct t2t_io io = {.fn = fn, .ctx = ctx};

	if ((fn == NULL) || (tag == NULL)) {
		LOG_DBG("detect: bad argument");
		return -EINVAL;
	}

	return back_to_sector_0(&io, detect(&io, tag));
}

/*
 * Message bytes @p offset to @p offset + @p m - 1 of the tag detection found,
 * copied to @p buf in order: T2TOP RQ_T2T_NDA_016 to RQ_T2T_NDA_018, the
 * areas jumped over by data_byte() and each READ made in its block's sector.
 */
static int copy_msg(struct t2t_io *io, struct nfcs_t2t_tag *tag, uint32_t offset, uint32_t m,
		    uint8_t *buf)
{
	uint32_t first = tag->tlv + 1U + tag->len_size + offset;
	int ret;

	for (uint32_t k = 0; k < m; k++) {
		ret = data_byte(io, tag, first + k, &buf[k]);
		if (ret != 0) {
			return ret;
		}
	}

	return 0;
}

/* Steps 1 to 4 of nfcs_t2t_read_ndef(). */
static int read_ndef(struct t2t_io *io, uint8_t *msg, size_t cap, size_t *len)
{
	struct nfcs_t2t_tag tag;
	uint32_t n;
	int ret;

	ret = detect(io, &tag);
	if (ret != 0) {
		return ret;
	}

	n = tag.msg_len;
	if (n == 0U) {
		LOG_DBG("read: the NDEF Message TLV is empty");
		return -ENOENT;
	}

	if (n > cap) {
		LOG_DBG("read: message of %u bytes, buffer of %zu", n, cap);
		*len = n;
		return -EMSGSIZE;
	}

	ret = copy_msg(io, &tag, 0U, n, msg);
	if (ret != 0) {
		return ret;
	}

	*len = n;

	return 0;
}

int nfcs_t2t_read_ndef(nfcs_exchange_fn fn, void *ctx, uint8_t *msg, size_t cap, size_t *len)
{
	struct t2t_io io = {.fn = fn, .ctx = ctx};

	if ((fn == NULL) || (msg == NULL) || (len == NULL) || (cap == 0U)) {
		LOG_DBG("read: bad argument");
		return -EINVAL;
	}

	return back_to_sector_0(&io, read_ndef(&io, msg, cap, len));
}

/* Steps 1 to 3 of nfcs_t2t_ndef_len(). */
static int ndef_len(struct t2t_io *io, size_t *len)
{
	struct nfcs_t2t_tag tag;
	int ret;

	ret = detect(io, &tag);
	if (ret != 0) {
		return ret;
	}

	if (tag.msg_len == 0U) {
		LOG_DBG("length: the NDEF Message TLV is empty");
		return -ENOENT;
	}

	*len = tag.msg_len;

	LOG_DBG("length: %u bytes", tag.msg_len);

	return 0;
}

int nfcs_t2t_ndef_len(nfcs_exchange_fn fn, void *ctx, size_t *len)
{
	struct t2t_io io = {.fn = fn, .ctx = ctx};

	if ((fn == NULL) || (len == NULL)) {
		LOG_DBG("length: bad argument");
		return -EINVAL;
	}

	return back_to_sector_0(&io, ndef_len(&io, len));
}

/* Steps 1 to 5 of nfcs_t2t_read_ndef_range(). */
static int read_range(struct t2t_io *io, size_t offset, uint8_t *buf, size_t cap, size_t *len,
		      size_t *msg_len)
{
	struct nfcs_t2t_tag tag;
	uint32_t n;
	uint32_t m;
	int ret;

	ret = detect(io, &tag);
	if (ret != 0) {
		return ret;
	}

	n = tag.msg_len;
	if (n == 0U) {
		LOG_DBG("range: the NDEF Message TLV is empty");
		return -ENOENT;
	}

	if (offset > n) {
		LOG_DBG("range: offset %zu past the end of a message of %u bytes", offset, n);
		if (msg_len != NULL) {
			*msg_len = n;
		}
		return -EINVAL;
	}

	/* offset <= n, so n - offset does not wrap; m is at most n, 0 at offset n. */
	m = (uint32_t)MIN(cap, (size_t)(n - offset));

	ret = copy_msg(io, &tag, (uint32_t)offset, m, buf);
	if (ret != 0) {
		return ret;
	}

	*len = m;
	if (msg_len != NULL) {
		*msg_len = n;
	}

	LOG_DBG("range: %u bytes from %zu of a message of %u bytes", m, offset, n);

	return 0;
}

int nfcs_t2t_read_ndef_range(nfcs_exchange_fn fn, void *ctx, size_t offset, uint8_t *buf,
			     size_t cap, size_t *len, size_t *msg_len)
{
	struct t2t_io io = {.fn = fn, .ctx = ctx};

	if ((fn == NULL) || (buf == NULL) || (len == NULL) || (cap == 0U)) {
		LOG_DBG("range: bad argument");
		return -EINVAL;
	}

	return back_to_sector_0(&io, read_range(&io, offset, buf, cap, len, msg_len));
}

#ifdef CONFIG_NFC_STACK_TAG_T2T_WRITE
/*
 * The value data index @p i has after @p pass, when the call sets it; false
 * for a byte the call sends back as the tag returned it.
 */
static bool planned_value(const struct t2t_plan *plan, enum t2t_pass pass, uint32_t i, uint8_t *val)
{
	uint8_t be[2];

	if ((pass == PASS_B) && (i >= plan->t + 1U) && (i <= plan->t + plan->lf)) {
		if (plan->lf == 1U) {
			*val = (uint8_t)plan->len;
		} else if (i == plan->t + 1U) {
			*val = NFCS_T2T_LEN_3BYTE;
		} else {
			sys_put_be16((uint16_t)plan->len, be);
			*val = be[i - plan->t - 2U];
		}
		return true;
	}

	/* Pass a: a 1-byte length of 00h. T2TOP RQ_T2T_NDA_022 step 2a. */
	if (i == plan->t + 1U) {
		*val = 0x00U;
		return true;
	}
	if ((i > plan->t + plan->lf) && (i <= plan->e)) {
		*val = plan->msg[i - plan->t - plan->lf - 1U];
		return true;
	}
	if (plan->term && (i == plan->e + 1U)) {
		*val = NFCS_T2T_TLV_TERMINATOR;
		return true;
	}

	return false;
}

/*
 * Build block @p blk as @p pass leaves it in io->cmd[2..5] and WRITE it, when
 * it holds a byte the pass sets; otherwise nothing is sent. Pass b runs over
 * the blocks from that of t + 1 to that of t + Lf only, and each of those that
 * holds a data byte at all holds a byte of the L field, so this one rule picks
 * exactly the blocks of both passes.
 *
 * The window is not updated by a WRITE, and need not be. Only a byte the pass
 * does not set is taken from it. Pass a writes each block once, in ascending
 * order, so it never takes a byte from a block it has already written. Pass b
 * takes every byte that pass a set from the plan; any other byte pass a sent
 * back with the value the tag returned, so a window read before that WRITE
 * still holds the tag's value.
 */
static int write_pass_block(struct t2t_io *io, struct nfcs_t2t_tag *tag,
			    const struct t2t_plan *plan, enum t2t_pass pass, uint32_t blk)
{
	uint32_t addr = blk * NFCS_T2T_BLOCK_SIZE;
	uint8_t set = 0U;
	uint8_t val;
	uint32_t i;
	int ret;

	for (uint32_t k = 0; k < NFCS_T2T_BLOCK_SIZE; k++) {
		if (data_index(tag, addr + k, &i) && planned_value(plan, pass, i, &val)) {
			set |= (uint8_t)BIT(k);
		}
	}

	if (set == 0U) {
		return 0;
	}

	/*
	 * The block's sector first: a SECTOR SELECT uses io->cmd, and a READ for
	 * a byte below then needs none, since its four blocks lie in that sector.
	 */
	ret = to_sector_of(io, blk);
	if (ret != 0) {
		return ret;
	}

	for (uint32_t k = 0; k < NFCS_T2T_BLOCK_SIZE; k++) {
		if ((set & BIT(k)) != 0U) {
			(void)data_index(tag, addr + k, &i);
			(void)planned_value(plan, pass, i, &io->cmd[2U + k]);
			continue;
		}
		ret = tag_byte(io, tag, addr + k, &io->cmd[2U + k]);
		if (ret != 0) {
			return ret;
		}
	}

	return write_block(io, blk);
}

/* nfcs_t2t_write_ndef() but for its argument checks and the return to sector 0. */
static int write_ndef(struct t2t_io *io, const uint8_t *msg, size_t len)
{
	struct nfcs_t2t_tag tag;
	struct t2t_plan plan;
	uint32_t room;
	uint32_t last;
	uint32_t lo;
	uint32_t hi;
	int ret;

	ret = detect(io, &tag);
	if (ret != 0) {
		return ret;
	}

	if (tag.cc[3] != NFCS_T2T_CC3_RW) {
		LOG_DBG("write: CC3 %02x does not grant write access", tag.cc[3]);
		return -EACCES;
	}

	plan.msg = msg;
	plan.t = tag.tlv;
	plan.lf = (len <= NFCS_T2T_LEN_1BYTE_MAX) ? 1U : 3U;

	/* To the end of the data area, over any TLV after this one: T2TOP 6.4.3 NOTE (t2t.h). */
	room = tag.data_size - plan.t;
	if ((room < 1U + plan.lf) || (len > room - 1U - plan.lf)) {
		LOG_DBG("write: %zu bytes do not fit the %u bytes from the TLV on", len, room);
		return -ENOSPC;
	}

	plan.len = (uint32_t)len;
	plan.e = plan.t + plan.lf + plan.len;
	plan.term = (plan.e + 1U < tag.data_size);
	last = nfcs_t2t_phys_addr(&tag, (uint16_t)(plan.term ? (plan.e + 1U) : plan.e));

	lo = nfcs_t2t_phys_addr(&tag, (uint16_t)(plan.t + 1U)) / NFCS_T2T_BLOCK_SIZE;

	/* Pass a: the length to 00h, the message and the Terminator, ascending. */
	hi = last / NFCS_T2T_BLOCK_SIZE;
	for (uint32_t blk = lo; blk <= hi; blk++) {
		ret = write_pass_block(io, &tag, &plan, PASS_A, blk);
		if (ret != 0) {
			return ret;
		}
	}

	/* Pass b: the final length, descending, so the block of t + 1 is last. */
	hi = nfcs_t2t_phys_addr(&tag, (uint16_t)(plan.t + plan.lf)) / NFCS_T2T_BLOCK_SIZE;
	for (uint32_t blk = hi + 1U; blk-- > lo;) {
		ret = write_pass_block(io, &tag, &plan, PASS_B, blk);
		if (ret != 0) {
			return ret;
		}
	}

	LOG_DBG("write: %u bytes at TLV %u, L field %u bytes", plan.len, plan.t, plan.lf);

	return 0;
}

int nfcs_t2t_write_ndef(nfcs_exchange_fn fn, void *ctx, const uint8_t *msg, size_t len)
{
	struct t2t_io io = {.fn = fn, .ctx = ctx};

	if ((fn == NULL) || (msg == NULL) || (len == 0U)) {
		LOG_DBG("write: bad argument");
		return -EINVAL;
	}

	return back_to_sector_0(&io, write_ndef(&io, msg, len));
}
#endif /* CONFIG_NFC_STACK_TAG_T2T_WRITE */
