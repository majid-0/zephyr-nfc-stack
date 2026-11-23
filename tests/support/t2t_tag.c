/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5.1 to 5.3, 6.1
 *          and Appendices B and D, Tables 3 to 5; NFC Forum Digital Protocol 1.0 (2010-11-17)
 *          section 9 (Tables 53 and 55, Reqs 9.6.2.2, 9.7.2.2, 9.8.3.3: ACK, NACK, passive ACK);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Req 12.6.1.2 and its NOTE
 */

/* The Type 2 tag model; the assumptions are listed in t2t_tag.h. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include "t2t_tag.h"

/* Block 2 bytes 2 and 3: Lock0, Lock1. T2TOP section 2.1.2, Figure 1. */
#define STATIC_LOCK_ADDR 10U
#define STATIC_LOCK_LEN  2U

/* Block 3: CC0 to CC3. T2TOP section 2.1.3, section 6.1. */
#define CC_ADDR 12U
#define CC_LEN  4U

/* CC block and the data area of the static structure, blocks 3 to 15. T2TOP s2.1, s2.1.2. */
#define STATIC_RO_FIRST 3U
#define STATIC_RO_LAST  15U

/* A NACK, as t2t.h says an exchange presents it. */
#define NACK_RET (-EPROTO)

uint8_t t2t_pattern(uint32_t addr)
{
	/* Any sequence will do; this one has no run of equal bytes. */
	return (uint8_t)(0x5AU ^ (addr * 0x1DU) ^ (addr >> 8));
}

static bool map_test(const uint8_t *map, uint32_t bit)
{
	return (map[bit / 8U] & BIT(bit % 8U)) != 0U;
}

static void map_set(uint8_t *map, uint32_t bit)
{
	map[bit / 8U] |= (uint8_t)BIT(bit % 8U);
}

void t2t_tag_clear_log(struct t2t_tag *tag)
{
	tag->exchanges = 0U;
	tag->reads = 0U;
	tag->writes = 0U;
	tag->sel1s = 0U;
	tag->sel2s = 0U;
	tag->bad_cmds = 0U;
	tag->writes_done = 0U;
	memset(&tag->fault, 0, sizeof(tag->fault));
	memset(tag->log, 0, sizeof(tag->log));
}

void t2t_tag_init(struct t2t_tag *tag, size_t blocks)
{
	memset(tag, 0, sizeof(*tag));
	tag->blocks = CLAMP(blocks, 1U, T2T_TAG_BLOCKS_MAX);

	for (uint32_t a = 0U; a < T2T_TAG_MEM_MAX; a++) {
		tag->mem[a] = t2t_pattern(a);
	}

	memset(&tag->mem[STATIC_LOCK_ADDR], 0, STATIC_LOCK_LEN);
	memset(&tag->mem[CC_ADDR], 0, CC_LEN);
	t2t_tag_mark_or(tag, STATIC_LOCK_ADDR, STATIC_LOCK_LEN);
	t2t_tag_mark_or(tag, CC_ADDR, CC_LEN);

	tag->past_end = T2T_PAST_FILL;
	tag->sector_end = T2T_SECEND_NEXT;
	tag->fill = 0x00U;
	tag->after = T2T_AFTER_FALLS_BACK;
}

void t2t_tag_set_cc(struct t2t_tag *tag, uint8_t cc0, uint8_t cc1, uint8_t cc2, uint8_t cc3)
{
	tag->mem[CC_ADDR] = cc0;
	tag->mem[CC_ADDR + 1U] = cc1;
	tag->mem[CC_ADDR + 2U] = cc2;
	tag->mem[CC_ADDR + 3U] = cc3;
}

void t2t_tag_mark_or(struct t2t_tag *tag, uint32_t start, uint32_t len)
{
	for (uint32_t a = start; (a < start + len) && (a < T2T_TAG_MEM_MAX); a++) {
		map_set(tag->or_map, a);
	}
}

void t2t_tag_refuse(struct t2t_tag *tag, uint32_t block)
{
	if (block < T2T_TAG_BLOCKS_MAX) {
		map_set(tag->refuse_map, block);
	}
}

void t2t_tag_fall_back(struct t2t_tag *tag)
{
	tag->pending = false;
	if (tag->after == T2T_AFTER_FALLS_BACK) {
		/* T2TOP RQ_T2T_CSE_017: sector 0 after a protocol infringement (assumption 13). */
		tag->sector = 0U;
	}
}

void t2t_tag_power_up(struct t2t_tag *tag)
{
	/* T2TOP RQ_T2T_CSE_017: sector 0 after power-up. */
	tag->pending = false;
	tag->sector = 0U;
}

/*
 * After a Protocol or Timeout Error of a SECTOR SELECT packet, or a command
 * while packet 2 was due: at exchange level, the backend's recovery
 * (assumption 13); under a card, nothing but the end of the wait for packet 2.
 */
static void recover(struct t2t_tag *tag)
{
	if (tag->air) {
		tag->pending = false;
		return;
	}
	t2t_tag_fall_back(tag);
}

/* Bytes of the memory: blocks x 4. */
static size_t mem_size(const struct t2t_tag *tag)
{
	return tag->blocks * T2T_TAG_BLOCK;
}

/* One block of a READ at memory block @p b, past the memory by assumption 1. */
static int read_block_at(const struct t2t_tag *tag, uint32_t b, uint8_t *out)
{
	if (b < tag->blocks) {
		memcpy(out, &tag->mem[b * T2T_TAG_BLOCK], T2T_TAG_BLOCK);
		return 0;
	}

	switch (tag->past_end) {
	case T2T_PAST_ROLL:
		b %= tag->blocks;
		memcpy(out, &tag->mem[b * T2T_TAG_BLOCK], T2T_TAG_BLOCK);
		return 0;
	case T2T_PAST_FILL:
		memset(out, tag->fill, T2T_TAG_BLOCK);
		return 0;
	case T2T_PAST_NACK:
	default:
		return NACK_RET;
	}
}

/* The 16 bytes of a READ from BNo' @p bno in the selected sector (assumptions 1, 2, 12). */
static int read_window(const struct t2t_tag *tag, uint8_t bno, uint8_t *out)
{
	uint32_t base = (uint32_t)tag->sector * T2T_TAG_SECTOR_BLOCKS;

	for (uint32_t j = 0U; j < 4U; j++) {
		uint32_t off = (uint32_t)bno + j;
		uint8_t *o = &out[j * T2T_TAG_BLOCK];
		int ret;

		if (off >= T2T_TAG_SECTOR_BLOCKS) {
			switch (tag->sector_end) {
			case T2T_SECEND_NEXT:
				break;
			case T2T_SECEND_WRAP:
				off -= T2T_TAG_SECTOR_BLOCKS;
				break;
			case T2T_SECEND_FILL:
				memset(o, tag->fill, T2T_TAG_BLOCK);
				continue;
			case T2T_SECEND_NACK:
			default:
				return NACK_RET;
			}
		}
		ret = read_block_at(tag, base + off, o);
		if (ret != 0) {
			return ret;
		}
	}

	return 0;
}

int t2t_tag_apply_write(struct t2t_tag *tag, uint32_t block, const uint8_t data[4])
{
	/* Assumptions 3 and 4. */
	if ((block >= tag->blocks) || map_test(tag->refuse_map, block)) {
		return NACK_RET;
	}

	/* Assumption 4: all static lock bits set, CC and data area read-only (s2.1.2). */
	if (tag->static_lock_enforced && (block >= STATIC_RO_FIRST) && (block <= STATIC_RO_LAST) &&
	    (tag->mem[STATIC_LOCK_ADDR] == 0xFFU) && (tag->mem[STATIC_LOCK_ADDR + 1U] == 0xFFU)) {
		return NACK_RET;
	}

	for (uint32_t j = 0U; j < T2T_TAG_BLOCK; j++) {
		uint32_t a = block * T2T_TAG_BLOCK + j;

		/* Assumption 5: T2TOP section 6.1 for the CC; 2.1.2, 2.2.2 for lock bytes. */
		if (map_test(tag->or_map, a)) {
			tag->mem[a] |= data[j];
		} else {
			tag->mem[a] = data[j];
		}
	}

	return 0;
}

static void log_xfer(struct t2t_tag *tag, const struct nfcs_xfer *xfer)
{
	struct t2t_log_entry *e;

	if (tag->exchanges > T2T_TAG_LOG_MAX) {
		return;
	}

	e = &tag->log[tag->exchanges - 1U];
	memset(e, 0, sizeof(*e));
	e->tx_len = xfer->tx_len;
	if (xfer->tx != NULL) {
		memcpy(e->tx, xfer->tx, MIN(xfer->tx_len, sizeof(e->tx)));
	}
	e->flags = xfer->flags;
	e->timeout = xfer->timeout;
	e->rx_cap = xfer->rx_cap;
	e->rx_null = (xfer->rx == NULL);
	e->sector = tag->sector;
	e->pending = tag->pending;
	e->kind = T2T_LOG_OTHER;
}

static int log_ret(struct t2t_tag *tag, enum t2t_log_kind kind, const struct nfcs_xfer *xfer,
		   int ret)
{
	if (tag->exchanges <= T2T_TAG_LOG_MAX) {
		struct t2t_log_entry *e = &tag->log[tag->exchanges - 1U];

		e->ret = ret;
		e->kind = kind;
		if ((ret == 0) && (xfer->rx != NULL)) {
			e->rx_len = xfer->rx_len;
			e->rx_last_bits = xfer->rx_last_bits;
			e->rx0 = (xfer->rx_cap > 0U) ? xfer->rx[0] : 0U;
		}
	}

	return ret;
}

/* True when the fault hits this exchange of kind @p kind; counted over the fault's kind. */
static bool fault_hits(const struct t2t_tag *tag, enum t2t_log_kind kind)
{
	const struct t2t_fault *f = &tag->fault;
	unsigned int count = MAX(f->count, 1U);
	unsigned int nth;

	if ((f->kind == T2T_FAULT_NONE) || (f->at == 0U)) {
		return false;
	}

	switch (f->on) {
	case T2T_ON_READ:
		if (kind != T2T_LOG_READ) {
			return false;
		}
		nth = tag->reads;
		break;
	case T2T_ON_WRITE:
		if (kind != T2T_LOG_WRITE) {
			return false;
		}
		nth = tag->writes;
		break;
	case T2T_ON_SEL1:
		if (kind != T2T_LOG_SEL1) {
			return false;
		}
		nth = tag->sel1s;
		break;
	case T2T_ON_SEL2:
		if (kind != T2T_LOG_SEL2) {
			return false;
		}
		nth = tag->sel2s;
		break;
	case T2T_ON_ANY:
	default:
		nth = tag->exchanges;
		break;
	}

	return (nth >= f->at) && (nth < f->at + count);
}

static int answer_fault(struct t2t_tag *tag, struct nfcs_xfer *xfer, bool is_read)
{
	const struct t2t_fault *f = &tag->fault;

	switch (f->kind) {
	case T2T_FAULT_ERRNO:
		return f->ret;
	case T2T_FAULT_FULL_BYTE:
		xfer->rx[0] = T2T_TAG_ACK;
		xfer->rx_len = 1U;
		xfer->rx_last_bits = 0U;
		return 0;
	case T2T_FAULT_SHORT:
		/* For a READ the 15 bytes stay as read_window() left them. */
		xfer->rx_len = is_read ? (T2T_TAG_READ_ANSWER - 1U) : 0U;
		xfer->rx_last_bits = 0U;
		return 0;
	case T2T_FAULT_PARTIAL:
		if (is_read) {
			xfer->rx_len = T2T_TAG_READ_ANSWER;
			xfer->rx_last_bits = 4U;
		} else {
			xfer->rx[0] = 0x01U;
			xfer->rx_len = 1U;
			xfer->rx_last_bits = T2T_TAG_ACK_BITS;
		}
		return 0;
	case T2T_FAULT_ACK_HIGH:
		xfer->rx[0] = 0xF0U | T2T_TAG_ACK;
		xfer->rx_len = 1U;
		xfer->rx_last_bits = T2T_TAG_ACK_BITS;
		return 0;
	case T2T_FAULT_FOUR_BITS:
		xfer->rx[0] = T2T_TAG_ACK;
		xfer->rx_len = 1U;
		xfer->rx_last_bits = T2T_TAG_ACK_BITS;
		return 0;
	case T2T_FAULT_ANSWER:
		/* Only rx[0] is set; rx_len may claim more than rx_cap holds. */
		xfer->rx[0] = f->rx0;
		xfer->rx_len = f->rx_len;
		xfer->rx_last_bits = f->rx_last_bits;
		return 0;
	case T2T_FAULT_TAIL:
		if (!is_read || (f->rx_len > T2T_TAG_READ_ANSWER)) {
			return -EIO;
		}
		memset(&xfer->rx[f->rx_len], f->rx0, T2T_TAG_READ_ANSWER - f->rx_len);
		xfer->rx_len = T2T_TAG_READ_ANSWER;
		xfer->rx_last_bits = 0U;
		return 0;
	default:
		return -EIO;
	}
}

static int do_read(struct t2t_tag *tag, struct nfcs_xfer *xfer)
{
	uint8_t win[T2T_TAG_READ_ANSWER];
	bool fault;
	int ret;

	tag->reads++;
	fault = fault_hits(tag, T2T_LOG_READ);

	if ((xfer->rx == NULL) || (xfer->rx_cap < T2T_TAG_READ_ANSWER)) {
		return -EMSGSIZE;
	}

	ret = read_window(tag, xfer->tx[1], win);
	if (fault) {
		if (ret == 0) {
			memcpy(xfer->rx, win, sizeof(win));
		}
		return answer_fault(tag, xfer, true);
	}

	if (ret != 0) {
		return ret;
	}

	memcpy(xfer->rx, win, sizeof(win));
	xfer->rx_len = T2T_TAG_READ_ANSWER;
	xfer->rx_last_bits = 0U;

	return 0;
}

static int do_write(struct t2t_tag *tag, struct nfcs_xfer *xfer)
{
	uint32_t block = (uint32_t)tag->sector * T2T_TAG_SECTOR_BLOCKS + xfer->tx[1];
	bool fault;
	int ret;

	tag->writes++;
	fault = fault_hits(tag, T2T_LOG_WRITE);

	if ((xfer->rx == NULL) || (xfer->rx_cap < 1U)) {
		return -EMSGSIZE;
	}

	if (fault && !tag->fault.performed) {
		return answer_fault(tag, xfer, false);
	}

	ret = t2t_tag_apply_write(tag, block, &xfer->tx[2]);
	if (ret == 0) {
		tag->writes_done++;
	}

	if (fault) {
		return answer_fault(tag, xfer, false);
	}

	if (ret != 0) {
		return ret;
	}

	/* ACK: Ah in 4 bits. Digital 1.0 Table 55; t2t.h "Exchanges". */
	xfer->rx[0] = T2T_TAG_ACK;
	xfer->rx_len = 1U;
	xfer->rx_last_bits = T2T_TAG_ACK_BITS;

	return 0;
}

/* Packet 1 is answered with ACK on a memory above 1 KB. T2TOP RQ_T2T_CSE_015, assumption 11. */
static bool sel1_acks(const struct t2t_tag *tag)
{
	return (mem_size(tag) > T2T_TAG_SECTOR_BYTES) ||
	       (tag->ack_at_1k && (mem_size(tag) == T2T_TAG_SECTOR_BYTES));
}

/* Packet 2 for @p secno selects it: inside the memory, not RFU. RQ_T2T_CSE_017, _018. */
static bool sel2_selects(const struct t2t_tag *tag, uint8_t secno)
{
	return (secno != T2T_TAG_SECNO_RFU) &&
	       ((size_t)secno * T2T_TAG_SECTOR_BYTES < mem_size(tag));
}

/* Packet 2's three RFU bytes are 00h. RQ_T2T_CSE_017, assumption 11. */
static bool sel2_rfu_zero(const struct nfcs_xfer *xfer)
{
	for (size_t k = 1U; k < T2T_TAG_CMD_SS2_LEN; k++) {
		if (xfer->tx[k] != T2T_TAG_SS2_RFU) {
			return false;
		}
	}

	return true;
}

/* A Protocol or Timeout Error, which the backend recovers (Digital 2.3 Req 12.6.1.2). */
static bool recovered(int ret)
{
	return (ret == -EPROTO) || (ret == -ETIMEDOUT);
}

static int do_sel1(struct t2t_tag *tag, struct nfcs_xfer *xfer)
{
	const struct t2t_fault *f = &tag->fault;
	bool fault;
	int ret;

	tag->sel1s++;
	fault = fault_hits(tag, T2T_LOG_SEL1);

	if ((xfer->rx == NULL) || (xfer->rx_cap < 1U)) {
		return -EMSGSIZE;
	}

	if (fault) {
		/* T2T_FAULT_ERRNO with performed: the tag sent its ACK and waits. */
		tag->pending = (f->kind == T2T_FAULT_ERRNO) && f->performed && sel1_acks(tag);
		ret = answer_fault(tag, xfer, false);
		if ((ret == 0) && (xfer->rx_len == 1U) &&
		    (xfer->rx_last_bits == T2T_TAG_ACK_BITS) &&
		    ((xfer->rx[0] & 0x0FU) == T2T_TAG_ACK) && sel1_acks(tag)) {
			tag->pending = true;
		}
		if (recovered(ret)) {
			recover(tag);
		}
		return ret;
	}

	if (!sel1_acks(tag)) {
		/* NACK: memory below 1 KB (RQ_T2T_CSE_015). */
		recover(tag);
		return NACK_RET;
	}

	/* ACK; the tag waits for packet 2 (RQ_T2T_CSE_015; Appendix D, Requirements 1, 2). */
	tag->pending = true;
	xfer->rx[0] = T2T_TAG_ACK;
	xfer->rx_len = 1U;
	xfer->rx_last_bits = T2T_TAG_ACK_BITS;

	return 0;
}

static int do_sel2(struct t2t_tag *tag, struct nfcs_xfer *xfer)
{
	const struct t2t_fault *f = &tag->fault;
	uint8_t secno = xfer->tx[0];
	bool fault;
	int ret;

	/* Appendix D, Requirements 3: after packet 2, CARD_EMULATION_2 whatever it did. */
	tag->pending = false;
	tag->sel2s++;
	fault = fault_hits(tag, T2T_LOG_SEL2);

	if (fault) {
		if (f->performed && sel2_selects(tag, secno)) {
			tag->sector = secno;
		}
		if ((xfer->rx == NULL) || (xfer->rx_cap < 1U)) {
			return -EMSGSIZE;
		}
		/* -ETIMEDOUT is the passive ACK; any answer is a Protocol Error. */
		ret = answer_fault(tag, xfer, false);
		if (ret == -EPROTO) {
			recover(tag);
		}
		return ret;
	}

	if (!sel2_selects(tag, secno)) {
		/* NACK: beyond the memory, or RFU (RQ_T2T_CSE_017, assumption 11). */
		recover(tag);
		return NACK_RET;
	}

	/* Passive ACK: no answer, the sector selected (RQ_T2T_CSE_017). */
	tag->sector = secno;

	return -ETIMEDOUT;
}

static enum t2t_log_kind classify(const struct t2t_tag *tag, const struct nfcs_xfer *xfer)
{
	const uint8_t *tx = xfer->tx;

	if (tag->pending && (xfer->tx_len == T2T_TAG_CMD_SS2_LEN)) {
		return T2T_LOG_SEL2;
	}
	if ((xfer->tx_len == T2T_TAG_CMD_READ_LEN) && (tx[0] == T2T_TAG_CMD_READ)) {
		return T2T_LOG_READ;
	}
	if ((xfer->tx_len == T2T_TAG_CMD_WRITE_LEN) && (tx[0] == T2T_TAG_CMD_WRITE)) {
		return T2T_LOG_WRITE;
	}
	if ((xfer->tx_len == T2T_TAG_CMD_SS1_LEN) && (tx[0] == T2T_TAG_CMD_SS) &&
	    (tx[1] == T2T_TAG_CMD_SS_2)) {
		return T2T_LOG_SEL1;
	}

	return T2T_LOG_OTHER;
}

int t2t_tag_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	struct t2t_tag *tag = ctx;
	enum t2t_log_kind kind;

	if ((tag == NULL) || (xfer == NULL)) {
		return -EINVAL;
	}

	tag->exchanges++;
	log_xfer(tag, xfer);

	if (xfer->tx == NULL) {
		return log_ret(tag, T2T_LOG_OTHER, xfer, -EINVAL);
	}

	kind = classify(tag, xfer);

	if (tag->pending && ((kind != T2T_LOG_SEL2) || !sel2_rfu_zero(xfer))) {
		/*
		 * T2TOP Appendix D, Requirements 3: anything but a Valid packet 2
		 * in SECTOR_SELECT is OTHER: no answer, back to IDLE (SLEEP_A).
		 * A packet 2 with RFU bytes not 00h is no Valid one (INFERRED,
		 * assumption 11).
		 */
		if ((kind == T2T_LOG_OTHER) || (kind == T2T_LOG_SEL2)) {
			tag->bad_cmds++;
		}
		recover(tag);
		return log_ret(tag, T2T_LOG_OTHER, xfer, -ETIMEDOUT);
	}

	switch (kind) {
	case T2T_LOG_READ:
		return log_ret(tag, kind, xfer, do_read(tag, xfer));
	case T2T_LOG_WRITE:
		return log_ret(tag, kind, xfer, do_write(tag, xfer));
	case T2T_LOG_SEL1:
		return log_ret(tag, kind, xfer, do_sel1(tag, xfer));
	case T2T_LOG_SEL2:
		return log_ret(tag, kind, xfer, do_sel2(tag, xfer));
	default:
		break;
	}

	/* Assumption 7. */
	tag->bad_cmds++;

	return log_ret(tag, T2T_LOG_OTHER, xfer, -ETIMEDOUT);
}

static bool in_layout(const struct t2t_layout *layout, uint32_t addr)
{
	if (layout == NULL) {
		return false;
	}

	for (size_t k = 0U; k < layout->count; k++) {
		const struct t2t_area *a = &layout->area[k];

		if ((addr >= a->start) && (addr < a->start + a->len)) {
			return true;
		}
	}

	return false;
}

uint32_t t2t_layout_phys(const struct t2t_layout *layout, uint32_t index)
{
	uint32_t addr = T2T_TAG_DATA_START;
	uint32_t count = 0U;

	for (;;) {
		if (!in_layout(layout, addr)) {
			if (count == index) {
				return addr;
			}
			count++;
		}
		addr++;
	}
}

void t2t_layout_add(struct t2t_layout *layout, uint32_t start, uint16_t len)
{
	if (layout->count < T2T_TAG_AREAS_MAX) {
		layout->area[layout->count].start = start;
		layout->area[layout->count].len = len;
		layout->count++;
	}
}

void t2t_tag_put(struct t2t_tag *tag, const struct t2t_layout *layout, uint32_t index,
		 const uint8_t *data, size_t n)
{
	for (size_t k = 0U; k < n; k++) {
		uint32_t a = t2t_layout_phys(layout, index + k);

		if (a < T2T_TAG_MEM_MAX) {
			tag->mem[a] = data[k];
		}
	}
}

void t2t_tag_get(const struct t2t_tag *tag, const struct t2t_layout *layout, uint32_t index,
		 uint8_t *out, size_t n)
{
	for (size_t k = 0U; k < n; k++) {
		uint32_t a = t2t_layout_phys(layout, index + k);

		out[k] = (a < T2T_TAG_MEM_MAX) ? tag->mem[a] : 0U;
	}
}

void t2t_tag_put_tlvs(struct t2t_tag *tag, const struct t2t_layout *layout, uint32_t index,
		      const struct t2t_tlvs *tlvs)
{
	t2t_tag_put(tag, layout, index, tlvs->b, tlvs->len);
}

void t2t_tag_load_b1(struct t2t_tag *tag)
{
	/* NDEF Message TLV 03h 00h, Terminator FEh. T2TOP Appendix B.1, Figure 5. */
	static const uint8_t data[] = {0x03, 0x00, 0xFE};

	t2t_tag_init(tag, 16U);
	t2t_tag_set_cc(tag, 0xE1, 0x10, 0x06, 0x00);
	t2t_tag_put(tag, NULL, 0U, data, sizeof(data));
}

void t2t_tag_load_b2(struct t2t_tag *tag, struct t2t_layout *layout)
{
	/* T2TOP Appendix B.2, Figure 6, blocks 4 to 7. */
	static const uint8_t data[] = {
		0x01, 0x03, 0xE0, 0x06, 0x33, /* Lock Control TLV */
		0x02, 0x03, 0xE1, 0x0F, 0x03, /* Memory Control TLV */
		0x03, 0x00,                   /* NDEF Message TLV, empty */
		0xFE,                         /* Terminator TLV */
	};
	/* Lock2 at ByteAddr 112, Reserved0 to 14 at 113 to 127. Appendix B.2. */
	struct t2t_layout l = {
		.area = {{.start = 112U, .len = 1U}, {.start = 113U, .len = 15U}},
		.count = 2U,
	};

	t2t_tag_init(tag, 32U);
	t2t_tag_set_cc(tag, 0xE1, 0x10, 0x0C, 0x00);
	t2t_tag_put(tag, &l, 0U, data, sizeof(data));
	tag->mem[112] = 0x00U;
	t2t_tag_mark_or(tag, 112U, 1U);

	if (layout != NULL) {
		*layout = l;
	}
}

void t2t_tlvs_reset(struct t2t_tlvs *s)
{
	s->len = 0U;
}

void t2t_tlvs_byte(struct t2t_tlvs *s, uint8_t b)
{
	if (s->len < sizeof(s->b)) {
		s->b[s->len++] = b;
	}
}

void t2t_tlvs_raw(struct t2t_tlvs *s, const uint8_t *b, size_t n)
{
	for (size_t k = 0U; k < n; k++) {
		t2t_tlvs_byte(s, b[k]);
	}
}

void t2t_tlvs_ctrl(struct t2t_tlvs *s, uint8_t type, uint8_t v0, uint8_t v1, uint8_t v2)
{
	/* L = 03h. T2TOP RQ_T2T_MEM_022, RQ_T2T_MEM_027. */
	t2t_tlvs_byte(s, type);
	t2t_tlvs_byte(s, 0x03U);
	t2t_tlvs_byte(s, v0);
	t2t_tlvs_byte(s, v1);
	t2t_tlvs_byte(s, v2);
}

void t2t_tlvs_tlv(struct t2t_tlvs *s, uint8_t type, uint16_t len, uint8_t lf, const uint8_t *value,
		  size_t vlen)
{
	t2t_tlvs_byte(s, type);
	if (lf == 3U) {
		/* FFh, then the word, most significant byte first. T2TOP s2.3 Figure 3, s2. */
		t2t_tlvs_byte(s, 0xFFU);
		t2t_tlvs_byte(s, (uint8_t)(len >> 8));
		t2t_tlvs_byte(s, (uint8_t)len);
	} else {
		t2t_tlvs_byte(s, (uint8_t)len);
	}

	if (value != NULL) {
		t2t_tlvs_raw(s, value, vlen);
	}
}
