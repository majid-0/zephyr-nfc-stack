/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1, 2.1.2, 2.2.2, 5.1 to
 *          5.4, 6.1 and Appendix D; NFC Forum Digital Protocol 2.3 (2021-08-03) Reqs 12.3.1.1,
 *          12.4.1.1 and 12.6.1.2; NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 51, 53, 54,
 *          55 and 56
 */

/* The Type 2 tag of card emulation; see ce_t2t.h and ce.h. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "ce_t2t.h"

LOG_MODULE_DECLARE(nfcs_l4_ce, CONFIG_NFC_STACK_CE_LOG_LEVEL);

/* Block size. T2TOP section 2. */
#define BLOCK             4U
/* READ: 30h BNo; answer 16 bytes. T2TOP Table 3; Digital 1.0 Table 51. */
#define CMD_READ          0x30U
#define READ_CMD_BITS     16U
#define READ_RSP_LEN      16U
/* WRITE: A2h BNo and 4 data bytes. T2TOP Table 4; Digital 1.0 Table 54. */
#define CMD_WRITE         0xA2U
#define WRITE_CMD_BITS    48U
/* SECTOR SELECT Command Packet 1: C2h FFh. T2TOP Table 5; Digital 1.0 Table 56. */
#define CMD_SECTOR_SELECT 0xC2U
#define SEL1_PARAM        0xFFU
#define SEL1_CMD_BITS     16U

/* Blocks 0 and 1: serial number and internal bytes. T2TOP section 2.1, RQ_T2T_MEM_001. */
#define FIRST_WRITABLE_BLOCK 2U
/* Block 2 bytes 2 and 3: the static lock bytes. T2TOP section 2.1.2. */
#define LOCK_BLOCK           2U
#define STATIC_LOCK          10U
/* Block 3: the CC. T2TOP sections 2.1.3, 6.1. */
#define CC_BLOCK             3U
#define CC0                  12U
#define CC2                  14U
/* CC0 E1h: NFC Forum data in the data area. T2TOP section 6.1 item 1. */
#define CC_MAGIC             0xE1U
/* CC2 x 8 is the data area size. T2TOP section 6.1 item 3. */
#define CC2_UNIT             8U
/* The static lock bits cover the CC and the data area of blocks 4 to 15. T2TOP section 2.1.2. */
#define LAST_STATIC_BLOCK    15U
/*
 * Dynamic memory structure, default lock bits (T2TOP section 2.2.2): the data
 * area starts at byte 16 (block 4); its first 48 bytes are covered by the
 * static lock bits; each dynamic lock bit covers the next 8 bytes, the bits
 * filled from the lsb of each lock byte (RQ_T2T_MEM_006).
 */
#define DATA_START           16U
#define STATIC_DATA_SIZE     48U
#define STATIC_MEM_SIZE      64U
#define BYTES_PER_DLBIT      8U
#define T2T_BITS_PER_BYTE    8U

/*
 * Read the dynamic lock layout from the image; count 0 when it has none. A real tag's lock bytes
 * are fixed when it is made, so this runs once per start: a WRITE of the CC, which is OR-ed
 * (T2TOP section 6.1), cannot move them.
 */
static struct nfcs_ce_t2t_data dyn_lock_of(const struct nfcs_ce_profile *p)
{
	struct nfcs_ce_t2t_data dl = {0};
	size_t data_size;

	if ((p->mem_len <= STATIC_MEM_SIZE) || (p->mem[CC0] != CC_MAGIC)) {
		return dl;
	}
	data_size = (size_t)p->mem[CC2] * CC2_UNIT;
	if (data_size <= STATIC_DATA_SIZE) {
		return dl;
	}
	dl.first = DATA_START + data_size;
	dl.bits = DIV_ROUND_UP(data_size - STATIC_DATA_SIZE, BYTES_PER_DLBIT);
	dl.count = DIV_ROUND_UP(dl.bits, T2T_BITS_PER_BYTE);
	if (dl.first >= p->mem_len) {
		dl.count = 0U;
	} else {
		dl.count = MIN(dl.count, p->mem_len - dl.first);
	}
	return dl;
}

void nfcs_ce_t2t_start(const struct nfcs_ce_profile *p)
{
	*p->t2t = dyn_lock_of(p);
}

void nfcs_ce_t2t_stop(const struct nfcs_ce_profile *p)
{
	*p->t2t = (struct nfcs_ce_t2t_data){0};
}

static bool in_lock_bytes(const struct nfcs_ce_t2t_data *dl, size_t addr)
{
	return (dl->count > 0U) && (addr >= dl->first) && (addr < (dl->first + dl->count));
}

static bool dyn_locked(const struct nfcs_ce_profile *p, const struct nfcs_ce_t2t_data *dl,
		       size_t addr)
{
	size_t bit;

	if ((dl->count == 0U) || (addr < STATIC_MEM_SIZE)) {
		return false;
	}
	bit = (addr - STATIC_MEM_SIZE) / BYTES_PER_DLBIT;
	if ((bit >= dl->bits) || ((bit / T2T_BITS_PER_BYTE) >= dl->count)) {
		return false;
	}
	return (p->mem[dl->first + (bit / T2T_BITS_PER_BYTE)] & BIT(bit % T2T_BITS_PER_BYTE)) != 0U;
}

static bool static_locked(const struct nfcs_ce_profile *p)
{
	return (p->mem[STATIC_LOCK] | p->mem[STATIC_LOCK + 1U]) != 0U;
}

/*
 * A WRITE of block @p bno: false when it must be refused with NACK. With
 * @p apply false only the checks run and the image is not touched; with true
 * the block is written (after its ACK is sent, nfcs_ce_t2t_write()).
 */
static bool write_block(const struct nfcs_ce_profile *p, size_t bno, const uint8_t *d, bool apply)
{
	const size_t base = bno * BLOCK;
	const struct nfcs_ce_t2t_data *dl = p->t2t;

	if (p->read_only || (bno < FIRST_WRITABLE_BLOCK)) {
		LOG_DBG("t2t: WRITE %zu refused (read only or internal)", bno);
		return false;
	}
	if (bno == LOCK_BLOCK) {
		/* Lock bits once set stay set (T2TOP 2.1.2); bytes 0 and 1 kept (chosen). */
		if (apply) {
			p->mem[STATIC_LOCK] |= d[2];
			p->mem[STATIC_LOCK + 1U] |= d[3];
		}
		return true;
	}
	if ((bno <= LAST_STATIC_BLOCK) && static_locked(p)) {
		LOG_DBG("t2t: WRITE %zu refused (static lock)", bno);
		return false;
	}
	if (bno == CC_BLOCK) {
		/* The CC is OR-ed with the data. T2TOP section 6.1. */
		for (size_t i = 0U; apply && (i < BLOCK); i++) {
			p->mem[base + i] |= d[i];
		}
		return true;
	}
	for (size_t i = 0U; i < BLOCK; i++) {
		if (!in_lock_bytes(dl, base + i) && dyn_locked(p, dl, base + i)) {
			LOG_DBG("t2t: WRITE %zu refused (dynamic lock, byte %zu)", bno, base + i);
			return false;
		}
	}
	if (!apply) {
		return true;
	}
	for (size_t i = 0U; i < BLOCK; i++) {
		if (in_lock_bytes(dl, base + i)) {
			/* Dynamic lock bits once set stay set. T2TOP section 2.2.2. */
			p->mem[base + i] |= d[i];
		} else {
			p->mem[base + i] = d[i];
		}
	}
	return true;
}

static enum nfcs_ce_t2t_result nack(uint8_t *rsp, size_t *rsp_bits)
{
	rsp[0] = NFCS_CE_T2T_NACK;
	*rsp_bits = NFCS_CE_T2T_ACK_BITS;
	return NFCS_CE_T2T_ANSWER_LEAVE;
}

enum nfcs_ce_t2t_result nfcs_ce_t2t_command(const struct nfcs_ce_profile *p, const uint8_t *cmd,
					    size_t cmd_bits, uint8_t *rsp, size_t *rsp_bits)
{
	const size_t blocks = p->mem_len / BLOCK;
	size_t bno;

	if ((cmd_bits == READ_CMD_BITS) && (cmd[0] == CMD_READ)) {
		bno = cmd[1];
		if (bno >= blocks) {
			LOG_DBG("t2t: READ %zu past block %zu: NACK", bno, blocks - 1U);
			return nack(rsp, rsp_bits);
		}
		/* Bytes past the end of the image come from its start (chosen). */
		for (size_t i = 0U; i < READ_RSP_LEN; i++) {
			rsp[i] = p->mem[(bno * BLOCK + i) % p->mem_len];
		}
		*rsp_bits = READ_RSP_LEN * T2T_BITS_PER_BYTE;
		return NFCS_CE_T2T_ANSWER;
	}
	if ((cmd_bits == WRITE_CMD_BITS) && (cmd[0] == CMD_WRITE)) {
		bno = cmd[1];
		if ((bno >= blocks) || !write_block(p, bno, &cmd[2], false)) {
			return nack(rsp, rsp_bits);
		}
		rsp[0] = NFCS_CE_T2T_ACK;
		*rsp_bits = NFCS_CE_T2T_ACK_BITS;
		return NFCS_CE_T2T_ANSWER_WRITE;
	}
	if ((cmd_bits == SEL1_CMD_BITS) && (cmd[0] == CMD_SECTOR_SELECT) &&
	    (cmd[1] == SEL1_PARAM)) {
		/* At most 1 KB: NACK. T2TOP RQ_T2T_CSE_015. */
		LOG_DBG("t2t: SECTOR SELECT on a one-sector tag: NACK");
		return nack(rsp, rsp_bits);
	}
	LOG_DBG("t2t: OTHER, %zu bits, first byte %02x", cmd_bits, (cmd_bits >= 8U) ? cmd[0] : 0U);
	return NFCS_CE_T2T_OTHER;
}

void nfcs_ce_t2t_write(const struct nfcs_ce_profile *p, const uint8_t *cmd)
{
	/* The checks of nfcs_ce_t2t_command() passed and nothing ran in between. */
	(void)write_block(p, cmd[1], &cmd[2], true);
}
