/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.4.1, 5.1.1, 5.1.2, 5.2, 5.3, 5.5 to 5.7, 5.9, Tables 14 to 22, 25 to 30, 33, 34,
 *          Reqs 17 and 18; ISO/IEC 15693-3:2019 clauses 6, 7.1, 7.2, 7.3.2, 7.4.3, 9.6, 10.4.1,
 *          10.4.2, 10.4.4, 10.4.15, 10.4.16, 10.4.18
 */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "t5t_tag.h"

/* Bytes before the parameters of an addressed request: flags, code, UID. T5T Table 14. */
#define HDR_ADDRESSED (2U + T5T_TAG_UID_LEN)

/* Bytes before the parameters of a request without UID. T5T Table 14. */
#define HDR_PLAIN 2U

/* An error answer: flags and one error code. T5T Table 16, section 5.1.2. */
#define ERR_ANSWER_LEN 2U

uint8_t t5t_pattern(uint32_t addr)
{
	/* 40h to BFh: never FEh (Terminator) nor 03h (NDEF Message), assumption 9. */
	return (uint8_t)(0x40U + ((addr * 37U + (addr >> 7)) & 0x7FU));
}

static bool map_test(const uint8_t *map, uint32_t bit)
{
	return (map[bit / 8U] & BIT(bit % 8U)) != 0U;
}

void t5t_tag_clear_log(struct t5t_tag *tag)
{
	tag->exchanges = 0U;
	tag->reads = 0U;
	tag->writes = 0U;
	tag->writes_done = 0U;
	tag->bad_cmds = 0U;
	tag->uid_mismatch = 0U;
	tag->not_addressed = 0U;
	tag->log_overflow = false;
	memset(&tag->fault, 0, sizeof(tag->fault));
	memset(tag->log, 0, sizeof(tag->log));
}

void t5t_tag_init(struct t5t_tag *tag, uint32_t blocks, uint8_t blen,
		  const uint8_t uid[T5T_TAG_UID_LEN])
{
	memset(tag, 0, sizeof(*tag));
	if ((blen == 0U) || (blen > T5T_TAG_BLEN_MAX)) {
		blen = 4U;
	}
	tag->blen = blen;
	tag->blocks = MIN(blocks, T5T_TAG_MEM_MAX / blen);
	memcpy(tag->uid, uid, T5T_TAG_UID_LEN);
	tag->multi = true;
	tag->ext = true;
	tag->option_err = T5T_TAG_ERR_OPTION;
	for (uint32_t a = 0U; a < T5T_TAG_MEM_MAX; a++) {
		tag->mem[a] = t5t_pattern(a);
	}
}

void t5t_tag_put(struct t5t_tag *tag, uint32_t addr, const uint8_t *data, size_t n)
{
	for (size_t k = 0U; (k < n) && (addr + k < T5T_TAG_MEM_MAX); k++) {
		tag->mem[addr + k] = data[k];
	}
}

void t5t_tag_lock(struct t5t_tag *tag, uint32_t block)
{
	if (block < T5T_TAG_BLOCKS_MAX) {
		tag->lock_map[block / 8U] |= (uint8_t)BIT(block % 8U);
	}
}

bool t5t_tag_locked(const struct t5t_tag *tag, uint32_t block)
{
	return (block < T5T_TAG_BLOCKS_MAX) && map_test(tag->lock_map, block);
}

void t5t_tag_cc4(struct t5t_tag *tag, uint8_t magic, uint8_t access, uint8_t mlen, uint8_t features)
{
	const uint8_t cc[4] = {magic, access, mlen, features};

	t5t_tag_put(tag, 0U, cc, sizeof(cc));
}

void t5t_tag_cc8(struct t5t_tag *tag, uint8_t magic, uint8_t access, uint8_t features,
		 uint16_t mlen)
{
	/* T5T Table 4; MLEN most significant byte in byte 6, Req 11.16. */
	const uint8_t cc[8] = {
		magic, access, 0x00U, features, 0x00U, 0x00U, (uint8_t)(mlen >> 8), (uint8_t)mlen};

	t5t_tag_put(tag, 0U, cc, sizeof(cc));
}

int t5t_tag_apply_write(struct t5t_tag *tag, uint32_t block, const uint8_t *data)
{
	/* Assumption 7. */
	if (block >= tag->blocks) {
		return T5T_TAG_ERR_NO_BLOCK;
	}
	if (t5t_tag_locked(tag, block)) {
		return T5T_TAG_ERR_LOCKED;
	}
	memcpy(&tag->mem[block * tag->blen], data, tag->blen);

	return 0;
}

static struct t5t_log_entry *cur(struct t5t_tag *tag)
{
	if ((tag->exchanges == 0U) || (tag->exchanges > T5T_TAG_LOG_MAX)) {
		return NULL;
	}

	return &tag->log[tag->exchanges - 1U];
}

static void log_xfer(struct t5t_tag *tag, const struct nfcs_xfer *xfer)
{
	struct t5t_log_entry *e = cur(tag);

	if (e == NULL) {
		tag->log_overflow = true;
		return;
	}
	memset(e, 0, sizeof(*e));
	e->tx_len = xfer->tx_len;
	if (xfer->tx != NULL) {
		memcpy(e->tx, xfer->tx, MIN(xfer->tx_len, sizeof(e->tx)));
	}
	e->flags = xfer->flags;
	e->timeout = xfer->timeout;
	e->rx_cap = xfer->rx_cap;
	e->rx_null = (xfer->rx == NULL);
	e->kind = T5T_LOG_OTHER;
}

static int log_ret(struct t5t_tag *tag, const struct nfcs_xfer *xfer, int ret)
{
	struct t5t_log_entry *e = cur(tag);

	if (e != NULL) {
		e->ret = ret;
		if ((ret == 0) && (xfer->rx != NULL)) {
			e->rx_len = xfer->rx_len;
			e->rx_last_bits = xfer->rx_last_bits;
			e->rx0 = ((xfer->rx_cap > 0U) && (xfer->rx_len > 0U)) ? xfer->rx[0] : 0U;
		}
	}

	return ret;
}

static void log_fill_cmd(struct t5t_tag *tag, enum t5t_log_kind kind, uint8_t code, uint32_t block,
			 uint32_t count)
{
	struct t5t_log_entry *e = cur(tag);

	if (e != NULL) {
		e->kind = kind;
		e->code = code;
		e->block = block;
		e->count = count;
	}
}

static bool fault_hits(struct t5t_tag *tag, enum t5t_log_kind kind)
{
	const struct t5t_fault *f = &tag->fault;
	unsigned int count = MAX(f->count, 1U);
	unsigned int nth;
	bool hit;

	if ((f->kind == T5T_FAULT_NONE) || (f->at == 0U)) {
		return false;
	}

	switch (f->on) {
	case T5T_ON_READ:
		if (kind != T5T_LOG_READ) {
			return false;
		}
		nth = tag->reads;
		break;
	case T5T_ON_WRITE:
		if (kind != T5T_LOG_WRITE) {
			return false;
		}
		nth = tag->writes;
		break;
	case T5T_ON_ANY:
	default:
		nth = tag->exchanges;
		break;
	}

	hit = (nth >= f->at) && (nth < f->at + count);
	if (hit && (cur(tag) != NULL)) {
		cur(tag)->faulted = true;
	}

	return hit;
}

/* An error answer, or -EMSGSIZE when it does not fit (assumption 8). */
static int answer_error(struct nfcs_xfer *xfer, uint8_t code)
{
	if ((xfer->rx == NULL) || (xfer->rx_cap < ERR_ANSWER_LEN)) {
		return -EMSGSIZE;
	}
	xfer->rx[0] = T5T_TAG_RS_ERROR;
	xfer->rx[1] = code;
	xfer->rx_len = ERR_ANSWER_LEN;
	xfer->rx_last_bits = 0U;

	return 0;
}

/* A malformed or unsupported command (assumption 3). */
static int answer_bad(struct t5t_tag *tag, struct nfcs_xfer *xfer, uint8_t code)
{
	tag->bad_cmds++;
	if (tag->silent_bad) {
		return -ETIMEDOUT;
	}

	return answer_error(xfer, code);
}

/* Change a normal answer already in rx (length @p len) as the fault says. */
static int answer_fault(const struct t5t_tag *tag, struct nfcs_xfer *xfer, size_t len)
{
	const struct t5t_fault *f = &tag->fault;

	switch (f->kind) {
	case T5T_FAULT_ERRNO:
		return f->ret;
	case T5T_FAULT_ERROR:
		return answer_error(xfer, f->code);
	case T5T_FAULT_FLAGS:
		xfer->rx[0] = f->rx0;
		xfer->rx_len = len;
		xfer->rx_last_bits = 0U;
		return 0;
	case T5T_FAULT_SHORT:
		xfer->rx_len = len - 1U;
		xfer->rx_last_bits = 0U;
		return 0;
	case T5T_FAULT_LONG:
		if (len + 1U > xfer->rx_cap) {
			return -EMSGSIZE;
		}
		xfer->rx[len] = f->rx0;
		xfer->rx_len = len + 1U;
		xfer->rx_last_bits = 0U;
		return 0;
	case T5T_FAULT_LAST_BITS:
		xfer->rx_len = len;
		xfer->rx_last_bits = f->last_bits;
		return 0;
	case T5T_FAULT_RAW:
		if (f->raw_len > MIN(xfer->rx_cap, sizeof(f->raw))) {
			return -EMSGSIZE;
		}
		memcpy(xfer->rx, f->raw, f->raw_len);
		xfer->rx_len = f->raw_len;
		xfer->rx_last_bits = 0U;
		return 0;
	default:
		return -EIO;
	}
}

static int do_read(struct t5t_tag *tag, struct nfcs_xfer *xfer, uint8_t code, uint32_t block,
		   uint32_t count, bool option)
{
	size_t per = (size_t)tag->blen + (option ? 1U : 0U);
	size_t len = 1U + (size_t)count * per;
	bool fault;
	uint8_t *o;

	tag->reads++;
	log_fill_cmd(tag, T5T_LOG_READ, code, block, count);
	fault = fault_hits(tag, T5T_LOG_READ);

	if (fault && ((tag->fault.kind == T5T_FAULT_ERRNO) ||
		      (tag->fault.kind == T5T_FAULT_ERROR) || (tag->fault.kind == T5T_FAULT_RAW))) {
		return answer_fault(tag, xfer, 0U);
	}

	/* Assumption 4. */
	if ((block >= tag->blocks) || (count > tag->blocks - block)) {
		return answer_error(xfer, T5T_TAG_ERR_NO_BLOCK);
	}

	/* Assumption 8. */
	if ((xfer->rx == NULL) || (xfer->rx_cap < len)) {
		return -EMSGSIZE;
	}

	/* T5T Tables 20, 26, 28, 34; ISO/IEC 15693-3 clauses 10.4.1, 10.4.4 (assumption 5). */
	xfer->rx[0] = T5T_TAG_RS_OK;
	o = &xfer->rx[1];
	for (uint32_t b = block; b < block + count; b++) {
		if (option) {
			*o++ = t5t_tag_locked(tag, b) ? 0x01U : 0x00U;
		}
		memcpy(o, &tag->mem[b * tag->blen], tag->blen);
		o += tag->blen;
	}
	xfer->rx_len = len;
	xfer->rx_last_bits = 0U;

	return fault ? answer_fault(tag, xfer, len) : 0;
}

static int do_write(struct t5t_tag *tag, struct nfcs_xfer *xfer, uint8_t code, uint32_t block,
		    const uint8_t *data, bool option)
{
	bool fault;
	int err;

	tag->writes++;
	log_fill_cmd(tag, T5T_LOG_WRITE, code, block, 1U);
	fault = fault_hits(tag, T5T_LOG_WRITE);

	/* Assumption 8: the error answer, the longest, must fit. */
	if ((xfer->rx == NULL) || (xfer->rx_cap < ERR_ANSWER_LEN)) {
		return -EMSGSIZE;
	}

	if (fault && !tag->fault.performed) {
		xfer->rx[0] = T5T_TAG_RS_OK;
		return answer_fault(tag, xfer, 1U);
	}

	/* Assumption 6. */
	if (tag->write_needs_option && !option) {
		err = tag->option_err;
	} else {
		err = t5t_tag_apply_write(tag, block, data);
	}
	if (err == 0) {
		tag->writes_done++;
	}

	if (fault) {
		xfer->rx[0] = T5T_TAG_RS_OK;
		return answer_fault(tag, xfer, 1U);
	}

	if (err != 0) {
		return answer_error(xfer, (uint8_t)err);
	}

	/* T5T Tables 22, 30. */
	xfer->rx[0] = T5T_TAG_RS_OK;
	xfer->rx_len = 1U;
	xfer->rx_last_bits = 0U;

	return 0;
}

/* Bytes of the parameters and data that follow the header, by command (T5T Tables 19 to 33). */
static int param_len(const struct t5t_tag *tag, uint8_t code)
{
	switch (code) {
	case T5T_TAG_READ_SINGLE:
		return 1;
	case T5T_TAG_READ_MULTI:
		return tag->multi ? 2 : -1;
	case T5T_TAG_WRITE_SINGLE:
		return 1 + tag->blen;
	case T5T_TAG_EXT_READ_SINGLE:
		return tag->ext ? 2 : -1;
	case T5T_TAG_EXT_READ_MULTI:
		return (tag->ext && tag->multi) ? 4 : -1;
	case T5T_TAG_EXT_WRITE:
		return tag->ext ? 2 + tag->blen : -1;
	default:
		return -1;
	}
}

int t5t_tag_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	struct t5t_tag *tag = ctx;
	const uint8_t *tx;
	uint8_t flags;
	uint8_t code;
	size_t hdr;
	int plen;
	bool option;

	if ((tag == NULL) || (xfer == NULL)) {
		return -EINVAL;
	}

	tag->exchanges++;
	log_xfer(tag, xfer);

	if ((xfer->tx == NULL) || (xfer->tx_len < HDR_PLAIN)) {
		return log_ret(tag, xfer, -EINVAL);
	}
	tx = xfer->tx;
	flags = tx[0];
	code = tx[1];
	option = (flags & T5T_TAG_RQ_OPTION) != 0U;

	/* Assumption 2: requests this model takes for none of its own. */
	if (((flags & (T5T_TAG_RQ_INVENTORY | T5T_TAG_RQ_PROT_EXT | T5T_TAG_RQ_RFU)) != 0U) ||
	    (((flags & T5T_TAG_RQ_ADDRESS) != 0U) && ((flags & T5T_TAG_RQ_SELECT) != 0U))) {
		tag->bad_cmds++;
		return log_ret(tag, xfer, -ETIMEDOUT);
	}

	/* Assumption 1: Select mode is not for a tag in the Ready state. */
	if ((flags & T5T_TAG_RQ_SELECT) != 0U) {
		tag->not_addressed++;
		return log_ret(tag, xfer, -ETIMEDOUT);
	}

	if ((flags & T5T_TAG_RQ_ADDRESS) != 0U) {
		if (xfer->tx_len < HDR_ADDRESSED) {
			return log_ret(tag, xfer,
				       answer_bad(tag, xfer, T5T_TAG_ERR_NOT_RECOGNIZED));
		}
		/* T5T Req 17.6; ISO/IEC 15693-3 clause 7.2.2: another UID, silence. */
		if (memcmp(&tx[2], tag->uid, T5T_TAG_UID_LEN) != 0) {
			tag->uid_mismatch++;
			return log_ret(tag, xfer, -ETIMEDOUT);
		}
		hdr = HDR_ADDRESSED;
	} else {
		/* Assumption 1: Non-addressed mode is carried out. */
		tag->not_addressed++;
		hdr = HDR_PLAIN;
	}

	plen = param_len(tag, code);
	if (plen < 0) {
		return log_ret(tag, xfer, answer_bad(tag, xfer, T5T_TAG_ERR_NOT_SUPPORTED));
	}
	if (xfer->tx_len != hdr + (size_t)plen) {
		return log_ret(tag, xfer, answer_bad(tag, xfer, T5T_TAG_ERR_NOT_RECOGNIZED));
	}

	/* 2-byte fields least significant byte first (T5T Req 17.14; ISO clause 7.1 g). */
	switch (code) {
	case T5T_TAG_READ_SINGLE:
		return log_ret(tag, xfer, do_read(tag, xfer, code, tx[hdr], 1U, option));
	case T5T_TAG_READ_MULTI:
		/* NB + 1 blocks. T5T section 5.5; ISO/IEC 15693-3 clause 10.4.4. */
		return log_ret(
			tag, xfer,
			do_read(tag, xfer, code, tx[hdr], (uint32_t)tx[hdr + 1U] + 1U, option));
	case T5T_TAG_EXT_READ_SINGLE:
		return log_ret(tag, xfer,
			       do_read(tag, xfer, code, sys_get_le16(&tx[hdr]), 1U, option));
	case T5T_TAG_EXT_READ_MULTI:
		/* NB on 2 bytes. T5T Table 33; ISO/IEC 15693-3 clause 10.4.18, Table 76. */
		return log_ret(tag, xfer,
			       do_read(tag, xfer, code, sys_get_le16(&tx[hdr]),
				       (uint32_t)sys_get_le16(&tx[hdr + 2U]) + 1U, option));
	case T5T_TAG_WRITE_SINGLE:
		return log_ret(tag, xfer,
			       do_write(tag, xfer, code, tx[hdr], &tx[hdr + 1U], option));
	case T5T_TAG_EXT_WRITE:
		return log_ret(
			tag, xfer,
			do_write(tag, xfer, code, sys_get_le16(&tx[hdr]), &tx[hdr + 2U], option));
	default:
		return log_ret(tag, xfer, answer_bad(tag, xfer, T5T_TAG_ERR_NOT_SUPPORTED));
	}
}

void t5t_tlvs_reset(struct t5t_tlvs *s)
{
	s->len = 0U;
}

void t5t_tlvs_byte(struct t5t_tlvs *s, uint8_t b)
{
	if (s->len < sizeof(s->b)) {
		s->b[s->len++] = b;
	}
}

void t5t_tlvs_raw(struct t5t_tlvs *s, const uint8_t *b, size_t n)
{
	for (size_t k = 0U; k < n; k++) {
		t5t_tlvs_byte(s, b[k]);
	}
}

void t5t_tlvs_tlv(struct t5t_tlvs *s, uint8_t type, uint16_t len, uint8_t lf, const uint8_t *value,
		  size_t vlen)
{
	t5t_tlvs_byte(s, type);
	if (lf == 3U) {
		/* T5T section 4.4.1, Figure 2: FFh, then the length most significant byte first. */
		t5t_tlvs_byte(s, 0xFFU);
		t5t_tlvs_byte(s, (uint8_t)(len >> 8));
		t5t_tlvs_byte(s, (uint8_t)len);
	} else {
		t5t_tlvs_byte(s, (uint8_t)len);
	}
	if (value != NULL) {
		t5t_tlvs_raw(s, value, vlen);
	}
}
