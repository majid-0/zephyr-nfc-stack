/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 5 Tag Technical Specification 1.0 (T5T, 2018-04-27) sections 4.1,
 *          4.3, 4.4, 7.5.1 to 7.5.3, Tables 3 to 6, 10, 11, 15; subsys/nfc_stack/tag/t5t.h
 *          (the contract under test)
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

struct t5t_tag tag;
struct t5t_tag pristine;
struct t5t_tag replay;
struct t5t_tlvs tlvs;

/* Byte 8 is E0h (Digital 2.3 section 9.5.2, Figure 34); the other bytes are arbitrary. */
const uint8_t test_uid[T5T_TAG_UID_LEN] = {0x5A, 0x3C, 0x91, 0x7E, 0x18, 0x26, 0x04, 0xE0};

/* Version 1.0, read and write access always: 40h. T5T Tables 7 to 9. */
#define ACCESS_RW 0x40U

const struct fx fx_t64 = {64U, 4U, false, 0xE1U, ACCESS_RW, 0x00U, 0x1FU};
const struct fx fx_t64_mb = {64U, 4U, false, 0xE1U, ACCESS_RW, 0x01U, 0x1FU};
const struct fx fx_t512 = {512U, 4U, true, 0xE2U, ACCESS_RW, 0x00U, 0x00FFU};
const struct fx fx_t512_mb = {512U, 4U, true, 0xE2U, ACCESS_RW, 0x01U, 0x00FFU};
const struct fx fx_t256x8 = {256U, 8U, true, 0xE1U, ACCESS_RW, 0x01U, 0x00FFU};
const struct fx fx_over = {300U, 4U, false, 0xE1U, ACCESS_RW, 0x00U, 0xFFU};
const struct fx fx_t32 = {64U, 32U, false, 0xE1U, ACCESS_RW, 0x01U, 0xFFU};

uint8_t msg_pattern(size_t i)
{
	return (uint8_t)(0xC3U ^ (i * 0x35U) ^ (i >> 7));
}

void msg_fill(uint8_t *buf, size_t n, size_t seed)
{
	for (size_t k = 0U; k < n; k++) {
		buf[k] = msg_pattern(k + seed);
	}
}

void fx_load(const struct fx *f, const struct t5t_tlvs *s)
{
	t5t_tag_init(&tag, f->blocks, f->blen, test_uid);
	if (f->cc8) {
		t5t_tag_cc8(&tag, f->magic, f->access, f->features, f->mlen);
	} else {
		t5t_tag_cc4(&tag, f->magic, f->access, (uint8_t)f->mlen, f->features);
	}
	/* T5T Req 9.8: a tag with magic E1h is only reached by 1-byte commands. */
	tag.ext = (f->magic == 0xE2U);
	/* T5T Req 12.21: no READ_MULTIPLE_BLOCK without MBREAD. */
	tag.multi = (f->features & 0x01U) != 0U;
	if (s != NULL) {
		t5t_tag_put(&tag, fx_cc_len(f), s->b, s->len);
	}
	pristine = tag;
}

void restore(void)
{
	tag = pristine;
	t5t_tag_clear_log(&tag);
}

void tlvs_ndef_term(uint16_t n, uint8_t lf)
{
	t5t_tlvs_reset(&tlvs);
	t5t_tlvs_tlv(&tlvs, 0x03U, n, lf, NULL, 0U);
	for (size_t k = 0U; k < n; k++) {
		t5t_tlvs_byte(&tlvs, msg_pattern(k));
	}
	t5t_tlvs_byte(&tlvs, 0xFEU);
}

uint8_t read_code(uint32_t block, uint32_t count)
{
	if (block < T5T_TAG_BLOCKS_1B) {
		return (count == 1U) ? T5T_TAG_READ_SINGLE : T5T_TAG_READ_MULTI;
	}

	return (count == 1U) ? T5T_TAG_EXT_READ_SINGLE : T5T_TAG_EXT_READ_MULTI;
}

static void push_read(struct oracle *o, uint32_t block, uint32_t count)
{
	if (o->nreads < ARRAY_SIZE(o->reads)) {
		o->reads[o->nreads].block = block;
		o->reads[o->nreads].count = count;
	}
	o->nreads++;
	o->win_block = (int32_t)block;
	o->win_count = count;
}

void oracle_need(struct oracle *o, uint32_t addr)
{
	uint32_t blk = addr / o->blen;
	uint32_t k = 1U;

	if ((o->win_block >= 0) && (blk >= (uint32_t)o->win_block) &&
	    (blk < (uint32_t)o->win_block + o->win_count)) {
		return;
	}

	/*
	 * t5t.h "READs": with MBREAD, k = MIN(NFCS_T5T_WIN_MAX / BLEN, blocks
	 * up to the block of E - 1, blocks up to block 255 when starting
	 * below 256); otherwise one block.
	 */
	if (o->mbread) {
		uint32_t last = (o->e - 1U) / o->blen;

		k = MIN(TEST_WIN_MAX / o->blen, last - blk + 1U);
		if (blk < T5T_TAG_BLOCKS_1B) {
			k = MIN(k, T5T_TAG_BLOCKS_1B - blk);
		}
	}
	push_read(o, blk, k);
}

void oracle_detect(const struct t5t_tag *m, struct oracle *o)
{
	const uint8_t *mem = m->mem;
	uint32_t nb_max;
	uint32_t i;

	memset(o, 0, sizeof(*o));
	o->win_block = -1;
	o->blen = m->blen;

	/* T5T Req 40 symbol 1: READ_SINGLE_BLOCK of block 0; BLEN from its answer (Req 6.3). */
	push_read(o, 0U, 1U);
	if ((m->blen != 4U) && (m->blen != 8U) && (m->blen != 16U) && (m->blen != 32U)) {
		o->ret = -EPROTO;
		return;
	}
	/* T5T NOTE under Req 40: BLEN 4 and an 8-byte CC need block 1. */
	if ((m->blen == 4U) && (mem[2] == 0x00U)) {
		push_read(o, 1U, 1U);
	}

	/* nfcs_t5t_cc_parse(), in its order. */
	o->magic = mem[0];
	o->access = mem[1];
	o->features = mem[3];
	if ((mem[0] != 0xE1U) && (mem[0] != 0xE2U)) {
		o->ret = -ENOENT;
		return;
	}
	if ((mem[1] >> 6) != 1U) {
		o->ret = -ENOTSUP;
		return;
	}
	if (((mem[1] >> 2) & 0x03U) != 0U) {
		o->ret = -ENOENT;
		return;
	}
	if (mem[2] != 0x00U) {
		o->cc_len = 4U;
		o->area_size = (uint32_t)mem[2] * 8U;
	} else {
		o->cc_len = 8U;
		o->area_size = (((uint32_t)mem[6] << 8) | mem[7]) * 8U;
	}
	nb_max = (mem[0] == 0xE1U) ? 256U : 65536U;
	o->e = MIN(o->cc_len + o->area_size, nb_max * m->blen);
	o->mbread = (mem[3] & 0x01U) != 0U;

	/* The TLV walk, nfcs_t5t_detect() step 3. */
	i = o->cc_len;
	while (i < o->e) {
		uint32_t len;
		uint8_t lf = 1U;
		uint8_t type;

		oracle_need(o, i);
		type = mem[i];
		if (type == 0xFEU) {
			o->ret = -EPROTO;
			return;
		}
		if (i + 1U >= o->e) {
			o->ret = -EPROTO;
			return;
		}
		oracle_need(o, i + 1U);
		len = mem[i + 1U];
		if (len == 0xFFU) {
			lf = 3U;
			if (i + 3U >= o->e) {
				o->ret = -EPROTO;
				return;
			}
			oracle_need(o, i + 2U);
			oracle_need(o, i + 3U);
			len = ((uint32_t)mem[i + 2U] << 8) | mem[i + 3U];
			if (len == 0xFFFFU) {
				o->ret = -EPROTO;
				return;
			}
		}
		if (i + 1U + lf + len > o->e) {
			o->ret = -EPROTO;
			return;
		}
		if (type == 0x03U) {
			o->t = i;
			o->lf = lf;
			o->n = (uint16_t)len;
			o->ret = 0;
			return;
		}
		i += 1U + lf + len;
	}
	o->ret = -EPROTO;
}

int oracle_read(const struct t5t_tag *m, size_t cap, struct oracle *o)
{
	oracle_detect(m, o);
	if (o->ret != 0) {
		return o->ret;
	}
	/* T5T Req 41 symbols 3 and 4: a length below 04h is an empty NDEF message. */
	if (o->n < 4U) {
		return -ENOENT;
	}
	if (o->n > cap) {
		return -EMSGSIZE;
	}
	for (uint32_t a = o->t + 1U + o->lf; a <= o->t + o->lf + o->n; a++) {
		oracle_need(o, a);
	}

	return 0;
}

void oracle_write(const struct t5t_tag *before, const uint8_t *msg, size_t len, struct exp_wr *x)
{
	struct oracle *o = &x->o;
	const uint8_t *mem = before->mem;
	uint32_t o_byte;
	uint32_t first;
	uint32_t last;
	uint8_t lf;

	memset(x->w, 0, sizeof(x->w));
	x->count = 0U;
	x->term = false;
	memcpy(x->final, mem, sizeof(x->final));

	oracle_detect(before, o);
	x->ret = o->ret;
	if (x->ret != 0) {
		return;
	}
	/* nfcs_t5t_write_ndef() steps 2 to 6, in order. */
	if ((o->access & 0x03U) != 0U) {
		x->ret = -EACCES;
		return;
	}
	if ((o->features & 0x10U) != 0U) {
		x->ret = -ENOTSUP;
		return;
	}
	if (len > 0xFFFEU) {
		x->ret = -ENOSPC;
		return;
	}
	o_byte = o->t + 1U + o->lf + o->n;
	if (o_byte < o->e) {
		oracle_need(o, o_byte);
	}
	x->r = ((o_byte >= o->e) || (mem[o_byte] == 0xFEU)) ? o->e : o_byte;
	lf = (len <= 254U) ? 1U : 3U;
	x->e = o->t + lf + (uint32_t)len;
	if (x->e >= x->r) {
		x->ret = -ENOSPC;
		return;
	}

	/* What the tag holds afterwards. */
	if (lf == 1U) {
		x->final[o->t + 1U] = (uint8_t)len;
	} else {
		x->final[o->t + 1U] = 0xFFU;
		x->final[o->t + 2U] = (uint8_t)(len >> 8);
		x->final[o->t + 3U] = (uint8_t)len;
	}
	memcpy(&x->final[o->t + lf + 1U], msg, len);
	x->term = (x->e + 1U < x->r);
	if (x->term) {
		x->final[x->e + 1U] = 0xFEU;
	}

	/* Pass a: every block of t + 1 to e (e + 1), t + 1 = 00h; pass b: the block of t + 1. */
	first = (o->t + 1U) / o->blen;
	last = (x->term ? (x->e + 1U) : x->e) / o->blen;
	for (uint32_t b = first; b <= last; b++) {
		struct exp_write *w = &x->w[x->count++];

		w->block = b;
		memcpy(w->data, &x->final[b * o->blen], o->blen);
		if (b == first) {
			w->data[(o->t + 1U) - b * o->blen] = 0x00U;
		}
	}
	x->w[x->count].block = first;
	memcpy(x->w[x->count].data, &x->final[first * o->blen], o->blen);
	x->count++;
	x->ret = 0;
}

unsigned int log_reads(const struct t5t_tag *m)
{
	unsigned int n = 0U;

	for (unsigned int k = 0U; k < MIN(m->exchanges, T5T_TAG_LOG_MAX); k++) {
		n += t5t_log_is_read(&m->log[k]) ? 1U : 0U;
	}

	return n;
}

unsigned int log_writes(const struct t5t_tag *m)
{
	unsigned int n = 0U;

	for (unsigned int k = 0U; k < MIN(m->exchanges, T5T_TAG_LOG_MAX); k++) {
		n += t5t_log_is_write(&m->log[k]) ? 1U : 0U;
	}

	return n;
}

void check_xfers(const struct t5t_tag *m)
{
	zassert_false(m->log_overflow, "more exchanges than the log holds");
	zassert_equal(m->bad_cmds, 0U, "%u commands the tag took as malformed", m->bad_cmds);
	zassert_equal(m->uid_mismatch, 0U, "%u commands with another UID", m->uid_mismatch);
	zassert_equal(m->not_addressed, 0U, "%u commands not in Addressed mode", m->not_addressed);

	for (unsigned int k = 0U; k < MIN(m->exchanges, T5T_TAG_LOG_MAX); k++) {
		const struct t5t_log_entry *e = &m->log[k];

		/* t5t.h: REQ_FLAG 22h (T5T Table 15, Req 17.5), then the code and the UID. */
		zassert_true(e->tx_len >= 2U + T5T_TAG_UID_LEN, "exchange %u: too short", k);
		zassert_equal(e->tx[0], NFCS_T5T_REQ_FLAG, "exchange %u: REQ_FLAG %02x", k,
			      e->tx[0]);
		zassert_mem_equal(&e->tx[2], test_uid, T5T_TAG_UID_LEN, "exchange %u: UID", k);
		/* t5t.h: flags 0, timeout NFCS_T5T_XFER_TIMEOUT_MS. */
		zassert_equal(e->flags, 0U, "exchange %u: flags", k);
		zassert_true(K_TIMEOUT_EQ(e->timeout, K_MSEC(TEST_TIMEOUT_MS)),
			     "exchange %u: timeout", k);
		zassert_false(e->rx_null, "exchange %u: no rx", k);
		zassert_not_equal(e->kind, T5T_LOG_OTHER, "exchange %u: code %02x", k, e->tx[1]);

		if (t5t_log_is_write(e)) {
			zassert_equal(e->rx_cap, TEST_RX_CAP_WRITE, "exchange %u: WRITE rx_cap %zu",
				      k, e->rx_cap);
			/* The 1-byte form below block 256, the EXTENDED_ form at or above. */
			zassert_equal(e->code,
				      (e->block < 256U) ? T5T_TAG_WRITE_SINGLE : T5T_TAG_EXT_WRITE,
				      "exchange %u: WRITE code", k);
		} else if (k == 0U) {
			/* The first exchange of every call: READ_SINGLE_BLOCK of block 0. */
			zassert_equal(e->code, T5T_TAG_READ_SINGLE, "first exchange: code");
			zassert_equal(e->block, 0U, "first exchange: block");
			zassert_equal(e->rx_cap, TEST_RX_CAP_CC, "first exchange: rx_cap %zu",
				      e->rx_cap);
		} else {
			size_t cap = 1U + (size_t)e->count * m->blen;

			zassert_equal(e->code, read_code(e->block, e->count),
				      "exchange %u: READ code %02x", k, e->code);
			/* A later READ of block 0 may again be sent with the BLEN-free rx_cap. */
			zassert_true((e->rx_cap == cap) ||
					     ((e->block == 0U) && (e->rx_cap == TEST_RX_CAP_CC)),
				     "exchange %u: READ rx_cap %zu, expected %zu", k, e->rx_cap,
				     cap);
		}
	}
}

static void check_reads(const struct t5t_tag *m, const struct oracle *o, bool exact)
{
	size_t j = 0U;

	for (unsigned int k = 0U; k < MIN(m->exchanges, T5T_TAG_LOG_MAX); k++) {
		const struct t5t_log_entry *e = &m->log[k];

		if (!t5t_log_is_read(e)) {
			continue;
		}
		if (j >= o->nreads) {
			zassert_false(exact, "READ %zu (block %u, %u blocks) not expected", j,
				      e->block, e->count);
			return;
		}
		zassert_equal(e->block, o->reads[j].block, "READ %zu: block %u, expected %u", j,
			      e->block, o->reads[j].block);
		zassert_equal(e->count, o->reads[j].count,
			      "READ %zu (block %u): %u blocks, "
			      "expected %u",
			      j, e->block, e->count, o->reads[j].count);
		zassert_equal(e->code, read_code(o->reads[j].block, o->reads[j].count),
			      "READ %zu: code %02x", j, e->code);
		j++;
	}
	zassert_equal(j, o->nreads, "%zu READs, expected %zu", j, o->nreads);
}

void check_reads_exact(const struct t5t_tag *m, const struct oracle *o)
{
	check_reads(m, o, true);
}

void check_reads_prefix(const struct t5t_tag *m, const struct oracle *o)
{
	check_reads(m, o, false);
}

void check_reads_in_area(const struct t5t_tag *m, uint32_t e, uint8_t blen)
{
	uint32_t last = (e - 1U) / blen;

	for (unsigned int k = 0U; k < MIN(m->exchanges, T5T_TAG_LOG_MAX); k++) {
		const struct t5t_log_entry *l = &m->log[k];

		if (t5t_log_is_read(l)) {
			zassert_true(l->block + l->count - 1U <= last,
				     "READ of blocks %u to %u past block %u of byte E - 1",
				     l->block, l->block + l->count - 1U, last);
		}
	}
}

/* True when block @p b holds a byte a write needs to learn (old L field, byte o). */
static bool holds_needed(const struct exp_wr *x, uint32_t b)
{
	const struct oracle *o = &x->o;
	uint8_t blen = o->blen;
	uint32_t lo = b * blen;
	uint32_t hi = lo + blen - 1U;
	uint32_t ob = o->t + 1U + o->lf + o->n;

	if ((o->t + o->lf >= lo) && (o->t <= hi)) {
		return true;
	}

	return (ob < o->e) && (ob >= lo) && (ob <= hi);
}

/* True when the write sets every byte of block @p b. */
static bool set_in_full(const struct exp_wr *x, uint32_t b)
{
	uint32_t lo = b * x->o.blen;
	uint32_t hi = lo + x->o.blen - 1U;
	uint32_t last = x->term ? (x->e + 1U) : x->e;

	return (lo >= x->o.t + 1U) && (hi <= last);
}

void check_exp_wr(const struct t5t_tag *m, const struct t5t_tag *before, const struct exp_wr *x)
{
	const struct oracle *o = &x->o;
	uint32_t b = blocks_b(o->e, o->blen);
	size_t j = 0U;

	check_xfers(m);
	check_reads_prefix(m, o);
	check_reads_in_area(m, o->e, o->blen);

	/* t5t.h, run context: the bounds. */
	zassert_true(log_reads(m) <= NFCS_T5T_WRITE_MAX_READS(b), "%u READs, bound %u",
		     log_reads(m), NFCS_T5T_WRITE_MAX_READS(b));
	zassert_true(log_writes(m) <= NFCS_T5T_WRITE_MAX_WRITES(b), "%u WRITEs, bound %u",
		     log_writes(m), NFCS_T5T_WRITE_MAX_WRITES(b));

	/*
	 * t5t.h "READs": after detection and the byte after the old TLV, a
	 * write reads again at most the two blocks it writes only in part.
	 */
	{
		uint32_t first = (o->t + 1U) / o->blen;
		uint32_t last = (x->term ? (x->e + 1U) : x->e) / o->blen;
		size_t seen = 0U;
		unsigned int again = 0U;

		for (unsigned int k = 0U; k < MIN(m->exchanges, T5T_TAG_LOG_MAX); k++) {
			const struct t5t_log_entry *e = &m->log[k];

			if (!t5t_log_is_read(e)) {
				continue;
			}
			if (seen++ < o->nreads) {
				continue;
			}
			again++;
			zassert_true(
				((first >= e->block) && (first < e->block + e->count)) ||
					((last >= e->block) && (last < e->block + e->count)),
				"READ of blocks %u to %u after detection: not a block written in "
				"part (%u, %u)",
				e->block, e->block + e->count - 1U, first, last);
		}
		zassert_true(again <= 2U, "%u READs after detection", again);
	}

	/* The WRITEs, exactly, in order (t5t.h: passes a and b). */
	for (unsigned int k = 0U; k < MIN(m->exchanges, T5T_TAG_LOG_MAX); k++) {
		const struct t5t_log_entry *e = &m->log[k];
		size_t hdr = (e->code == T5T_TAG_EXT_WRITE) ? 12U : 11U;

		if (t5t_log_is_read(e)) {
			/* No READ only to learn blocks the write sets in full. */
			bool useful = false;

			for (uint32_t bb = e->block; bb < e->block + e->count; bb++) {
				if (!set_in_full(x, bb) || holds_needed(x, bb)) {
					useful = true;
				}
			}
			zassert_true(useful,
				     "READ of blocks %u to %u: all set in full by the write",
				     e->block, e->block + e->count - 1U);
			continue;
		}
		zassert_true(j < x->count, "WRITE %zu (block %u) not expected", j, e->block);
		zassert_equal(e->block, x->w[j].block, "WRITE %zu: block %u, expected %u", j,
			      e->block, x->w[j].block);
		zassert_equal(e->tx_len, hdr + o->blen, "WRITE %zu: length %zu", j, e->tx_len);
		zassert_mem_equal(&e->tx[hdr], x->w[j].data, o->blen, "WRITE %zu (block %u): data",
				  j, e->block);
		j++;
	}
	zassert_equal(j, x->count, "%zu WRITEs, expected %zu", j, x->count);
	zassert_mem_equal(m->mem, x->final, sizeof(m->mem), "the image after the write");

	/* Replay: after every WRITE but the last, the TLV reads as empty (T5T Req 42 symbol 4). */
	replay = *before;
	for (size_t k = 0U; k < x->count; k++) {
		zassert_equal(t5t_tag_apply_write(&replay, x->w[k].block, x->w[k].data), 0);
		if (k + 1U < x->count) {
			zassert_equal(replay.mem[o->t], 0x03U, "after WRITE %zu: T", k);
			zassert_equal(replay.mem[o->t + 1U], 0x00U, "after WRITE %zu: L not 00h",
				      k);
		}
	}
	zassert_mem_equal(replay.mem, x->final, sizeof(replay.mem));
}
