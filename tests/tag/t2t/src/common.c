/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5, 6.1, 6.4;
 *          subsys/nfc_stack/tag/t2t.h (the contract under test)
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

struct t2t_tag tag;
struct t2t_tag pristine;
struct t2t_tag replay;

/* The four behaviours of READ past the last block (t2t_tag.h assumption 1). */
const struct past_mode past_modes[4] = {
	{T2T_PAST_ROLL, 0x00U, "roll-over"},
	{T2T_PAST_FILL, 0x00U, "zeros"},
	{T2T_PAST_FILL, 0xFEU, "FEh bytes"},
	{T2T_PAST_NACK, 0x00U, "NACK"},
};

/* Type of each area's control TLV, to mark lock bytes as OR in the model. */
static uint8_t area_type[T2T_TAG_AREAS_MAX];

uint8_t msg_pattern(size_t i)
{
	return (uint8_t)(0xC3U ^ (i * 0x35U) ^ (i >> 7));
}

void img_start(struct img *im, uint8_t cc2)
{
	memset(im, 0, sizeof(*im));
	im->cc2 = cc2;
	/* D = CC2 x 8. T2TOP section 6.1 item 3. */
	im->d = (uint16_t)(cc2 * 8U);
}

void img_ctrl(struct img *im, uint8_t type, uint8_t v0, uint8_t v1, uint8_t v2, uint32_t start,
	      uint16_t len)
{
	if (im->areas.count < T2T_TAG_AREAS_MAX) {
		im->ctl_index[im->areas.count] = (uint32_t)im->s.len;
		area_type[im->areas.count] = type;
	}
	t2t_layout_add(&im->areas, start, len);
	t2t_tlvs_ctrl(&im->s, type, v0, v1, v2);
}

void img_ndef(struct img *im, uint8_t lf, uint16_t n, const uint8_t *msg)
{
	if (!im->has_ndef) {
		im->has_ndef = true;
		im->t = (uint16_t)im->s.len;
		im->lf = lf;
		im->n = n;
	}

	if (msg != NULL) {
		t2t_tlvs_tlv(&im->s, 0x03U, n, lf, msg, n);
	} else {
		t2t_tlvs_tlv(&im->s, 0x03U, n, lf, NULL, 0U);
		for (size_t k = 0U; k < n; k++) {
			t2t_tlvs_byte(&im->s, msg_pattern(k));
		}
	}
}

uint32_t img_phys(const struct img *im, size_t known, uint32_t index)
{
	struct t2t_layout l = im->areas;

	l.count = MIN(known, im->areas.count);

	return t2t_layout_phys(&l, index);
}

uint32_t img_b(const struct img *im, size_t known)
{
	/* t2t.h "Terms": B = phys(D - 1) / 4. */
	return img_phys(im, known, im->d - 1U) / T2T_TAG_BLOCK;
}

void img_commit(struct img *im)
{
	size_t blocks = im->blocks;

	if (blocks == 0U) {
		uint32_t last = (im->d > 0U) ? img_phys(im, im->areas.count, im->d - 1U) : 63U;

		for (size_t k = 0U; k < im->areas.count; k++) {
			const struct t2t_area *a = &im->areas.area[k];
			uint32_t end = a->start + a->len - 1U;

			if ((end < T2T_TAG_MEM_MAX) && (end > last)) {
				last = end;
			}
		}
		blocks = MIN(T2T_TAG_BLOCKS_MAX, last / T2T_TAG_BLOCK + 1U);
	}

	t2t_tag_init(&tag, blocks);
	t2t_tag_set_cc(&tag, 0xE1U, 0x10U, im->cc2, 0x00U);
	t2t_tag_put_tlvs(&tag, &im->areas, 0U, &im->s);

	for (size_t k = 0U; k < MIN(im->areas.count, T2T_TAG_AREAS_MAX); k++) {
		if (area_type[k] == 0x01U) {
			t2t_tag_mark_or(&tag, im->areas.area[k].start, im->areas.area[k].len);
		}
	}

	pristine = tag;
}

void restore(enum t2t_past_end mode, uint8_t fill)
{
	tag = pristine;
	tag.past_end = mode;
	tag.fill = fill;
	t2t_tag_clear_log(&tag);
}

unsigned int log_reads(const struct t2t_tag *tg)
{
	unsigned int n = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		n += t2t_log_is_read(&tg->log[k]) ? 1U : 0U;
	}

	return n;
}

unsigned int log_writes(const struct t2t_tag *tg)
{
	unsigned int n = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		n += t2t_log_is_write(&tg->log[k]) ? 1U : 0U;
	}

	return n;
}

unsigned int log_sel1s(const struct t2t_tag *tg)
{
	unsigned int n = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		n += t2t_log_is_sel1(&tg->log[k]) ? 1U : 0U;
	}

	return n;
}

unsigned int log_sel2s(const struct t2t_tag *tg)
{
	unsigned int n = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		n += (tg->log[k].kind == T2T_LOG_SEL2) ? 1U : 0U;
	}

	return n;
}

void check_xfers(const struct t2t_tag *tg)
{
	zassert_true(tg->exchanges <= T2T_TAG_LOG_MAX, "more exchanges than the log holds");
	zassert_equal(tg->bad_cmds, 0U, "a command that is none of READ, WRITE, SECTOR SELECT");

	for (unsigned int k = 0U; k < tg->exchanges; k++) {
		const struct t2t_log_entry *e = &tg->log[k];
		bool p2 = e->kind == T2T_LOG_SEL2;

		/*
		 * t2t.h "Exchanges": flags 0, timeout NFCS_T2T_XFER_TIMEOUT_MS,
		 * packet 2 NFCS_T2T_SEL2_TIMEOUT_MS.
		 */
		zassert_equal(e->flags, 0U, "exchange %u: flags %x", k, e->flags);
		zassert_true(K_TIMEOUT_EQ(e->timeout,
					  K_MSEC(p2 ? TEST_SEL2_TIMEOUT_MS : TEST_XFER_TIMEOUT_MS)),
			     "exchange %u: timeout", k);
		zassert_false(e->rx_null, "exchange %u: no answer buffer", k);

		/*
		 * t2t.h "Selecting sector s", step 1: after an accepted ACK to
		 * packet 1 the next exchange is packet 2 (T2TOP RQ_T2T_CSE_015).
		 */
		if ((k > 0U) && t2t_log_is_sel1(&tg->log[k - 1U]) &&
		    t2t_log_acked(&tg->log[k - 1U])) {
			zassert_true(p2, "exchange %u: not packet 2 after an ACK to packet 1", k);
		}
		/* A tag waiting for packet 2 gets only packet 1 again (its ACK was not seen). */
		if (e->pending && !p2) {
			zassert_true(t2t_log_is_sel1(e),
				     "exchange %u: not packet 2 while it is due", k);
		}

		if (p2) {
			/* SecNo, 3 bytes 00h (T2TOP Table 5); SecNo 0 to 3 (t2t.h); rx_cap 1. */
			zassert_true((k > 0U) && t2t_log_acked(&tg->log[k - 1U]),
				     "exchange %u: packet 2 without an accepted ACK", k);
			zassert_true(e->tx[0] < TEST_SECTORS, "exchange %u: SecNo %u", k, e->tx[0]);
			zassert_mem_equal(&e->tx[1], ((uint8_t[]){0, 0, 0}), 3,
					  "exchange %u: RFU bytes", k);
			zassert_equal(e->rx_cap, 1U, "exchange %u: packet 2 rx_cap %zu", k,
				      e->rx_cap);
		} else if (t2t_log_is_sel1(e)) {
			/* C2h FFh, 2 bytes (T2TOP Table 5); rx_cap 1 (t2t.h). */
			zassert_equal(e->rx_cap, 1U, "exchange %u: packet 1 rx_cap %zu", k,
				      e->rx_cap);
		} else if (t2t_log_is_read(e)) {
			/* READ 30h BNo, 2 bytes (T2TOP Table 3); rx_cap 16 (t2t.h). */
			zassert_equal(e->rx_cap, 16U, "exchange %u: READ rx_cap %zu", k, e->rx_cap);
		} else {
			/* WRITE A2h BNo D0..D3, 6 bytes (T2TOP Table 4); rx_cap 1 (t2t.h). */
			zassert_true(t2t_log_is_write(e), "exchange %u: not a Type 2 command", k);
			zassert_equal(e->rx_cap, 1U, "exchange %u: WRITE rx_cap %zu", k, e->rx_cap);
			/* t2t.h "Scope": blocks 0 to 3 are never written. */
			zassert_true(t2t_log_block(e) >= 4U, "exchange %u: WRITE to block %u", k,
				     t2t_log_block(e));
		}
	}
}

uint32_t read_start(uint32_t blk, uint32_t b)
{
	uint32_t base = (blk / T2T_TAG_SECTOR_BLOCKS) * T2T_TAG_SECTOR_BLOCKS;
	uint32_t lo = MIN(blk, MIN((b >= 3U) ? b - 3U : 0U, base + TEST_LAST_BLOCK - 3U));

	/* t2t.h "READs": MAX(256 sec, MIN(blk, B - 3, 256 sec + 252)). */
	return MAX(base, lo);
}

/*
 * S as the layer must take it after each logged exchange (t2t.h "Selecting
 * sector s"): set by a passive ACK to packet 2, unknown after any other
 * outcome of a SECTOR SELECT packet but an accepted ACK to packet 1.
 */
static uint8_t next_s(uint8_t s, const struct t2t_log_entry *e)
{
	if (e->kind == T2T_LOG_SEL2) {
		return (e->ret == -ETIMEDOUT) ? e->tx[0] : TEST_S_UNKNOWN;
	}
	if (t2t_log_is_sel1(e)) {
		return t2t_log_acked(e) ? s : TEST_S_UNKNOWN;
	}

	return s;
}

void check_sectors(const struct t2t_tag *tg, const struct img *im, int ret, bool write)
{
	uint32_t b_final = (im->d > 0U) ? img_b(im, MIN(im->areas.count, TEST_AREAS_MAX)) : 4U;
	unsigned int n = MIN(tg->exchanges, T2T_TAG_LOG_MAX);
	unsigned int selections = 0U;
	unsigned int sel1s = log_sel1s(tg);
	bool in_sel = false;
	unsigned int bound;
	uint8_t s = 0U;
	uint8_t s_before = 0U;

	/* t2t.h "Sectors": on a tag with B <= 255 no SECTOR SELECT is ever sent. */
	if (b_final <= TEST_LAST_BLOCK) {
		zassert_equal(sel1s + log_sel2s(tg), 0U, "B %u: a SECTOR SELECT was sent", b_final);
	}

	for (unsigned int k = 0U; k < n; k++) {
		const struct t2t_log_entry *e = &tg->log[k];

		if (t2t_log_is_sel1(e)) {
			/* S as the layer takes it when this try starts. */
			s_before = s;
			if (!in_sel) {
				in_sel = true;
				selections++;
			}
		}
		if ((e->kind == T2T_LOG_SEL2) && (e->ret == -ETIMEDOUT)) {
			/* Selected: never the sector S already was (t2t.h "Sectors"). */
			zassert_true(s_before != e->tx[0], "exchange %u: sector %u selected again",
				     k, e->tx[0]);
			/* Followed by a READ or WRITE, or it is the return to sector 0. */
			if (k + 1U < n) {
				zassert_true(t2t_log_is_read(&tg->log[k + 1U]) ||
						     t2t_log_is_write(&tg->log[k + 1U]),
					     "exchange %u: a selection not followed by its block",
					     k);
			} else {
				zassert_equal(e->tx[0], 0U, "the last selection is of sector %u",
					      e->tx[0]);
			}
			in_sel = false;
		}
		if (t2t_log_is_read(e) || t2t_log_is_write(e)) {
			in_sel = false;
		}
		s = next_s(s, e);
	}

	/* t2t.h "Run context": the bound's selections, each of at most three tries. */
	bound = write ? NFCS_T2T_WRITE_MAX_SELECTS(b_final) : NFCS_T2T_READ_MAX_SELECTS(b_final);
	zassert_true(selections <= bound, "%u selections, B %u, %s", selections, b_final,
		     write ? "write" : "read");
	zassert_true(sel1s <= TEST_SELECT_TRIES * bound, "%u packets 1, B %u", sel1s, b_final);

	if ((ret == -EIO) || (ret == -ECANCELED) || (ret == -ENOTCONN)) {
		/* t2t.h: the call ends with it at once, no return to sector 0. */
		zassert_true((n > 0U) && (tg->log[n - 1U].ret == ret), "no end at once on %d", ret);
		return;
	}
	/* t2t.h "Return to sector 0": S = 0 at the end, or the return failed. */
	if (s != 0U) {
		zassert_not_equal(ret, 0, "0 returned with S %u", s);
		zassert_true((n > 0U) && (t2t_log_is_sel1(&tg->log[n - 1U]) ||
					  (tg->log[n - 1U].kind == T2T_LOG_SEL2)),
			     "S %u at the end, the last exchange no selection", s);
	}
	if (ret == 0) {
		zassert_equal(tg->sector, 0U, "the tag is in sector %u after 0", tg->sector);
	}
}

/* True when every byte of the control TLV of area @p k lies in a block of @p covered. */
static bool ctl_covered(const struct img *im, size_t k, const bool *covered)
{
	for (uint32_t j = 0U; j < 5U; j++) {
		uint32_t a = img_phys(im, k, im->ctl_index[k] + j);

		if ((a / T2T_TAG_BLOCK >= T2T_TAG_BLOCKS_MAX) || !covered[a / T2T_TAG_BLOCK]) {
			return false;
		}
	}

	return true;
}

void check_read_rules(const struct t2t_tag *tg, const struct img *im, bool write)
{
	static bool covered[T2T_TAG_BLOCKS_MAX];
	size_t known = 0U;
	unsigned int reads = 0U;
	uint32_t b_final;
	unsigned int bound;

	uint8_t s = 0U;

	zassert_true(tg->exchanges >= 1U, "no exchange");
	/* t2t.h "READs": the first exchange of every call is READ of block 3, in sector 0. */
	zassert_true(t2t_log_is_read(&tg->log[0]), "first exchange is not READ");
	zassert_equal(t2t_log_block(&tg->log[0]), 3U, "first READ of block %u",
		      t2t_log_block(&tg->log[0]));

	/* t2t.h "Sectors": every READ and WRITE goes out with S known, the sector it ran in. */
	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tg->log[k];

		if (t2t_log_is_read(e) || t2t_log_is_write(e)) {
			zassert_equal(s, e->sector, "exchange %u: S %u, the tag in sector %u", k, s,
				      e->sector);
		}
		s = next_s(s, e);
	}

	if (im->d == 0U) {
		/* B is not defined; nothing past the CC may be read. */
		zassert_equal(log_reads(tg), 1U);
		return;
	}
	if (img_b(im, MIN(im->areas.count, TEST_AREAS_MAX)) <= TEST_LAST_BLOCK) {
		/* t2t.h "Sectors": no SECTOR SELECT on a tag with B <= 255. */
		zassert_equal(log_sel1s(tg) + log_sel2s(tg), 0U, "a SECTOR SELECT, B <= 255");
	}

	memset(covered, 0, sizeof(covered));

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tg->log[k];
		uint32_t b_now;
		uint32_t bno;

		if (!t2t_log_is_read(e)) {
			continue;
		}

		reads++;
		bno = t2t_log_block(e);
		b_now = img_b(im, known);

		/* t2t.h "READs": its four blocks in its sector, BNo' + 3 <= 255. */
		zassert_true(t2t_log_bno(e) + 3U <= TEST_LAST_BLOCK, "READ %u of BNo' %u", k,
			     t2t_log_bno(e));
		/*
		 * t2t.h "READs": every later READ has BNo + 3 <= B, or B lies in
		 * blocks 0 to 2 of its sector and the READ is of that sector's block 0.
		 */
		if (k > 0U) {
			bool first_of_b = ((b_now % T2T_TAG_SECTOR_BLOCKS) < 3U) &&
					  (bno == b_now - (b_now % T2T_TAG_SECTOR_BLOCKS));

			zassert_true((bno + 3U <= b_now) || first_of_b,
				     "READ %u of block %u past B = %u", k, bno, b_now);
		}

		if (e->ret != 0) {
			continue;
		}

		/* Only blocks at or below B, as known when the answer arrives. */
		for (uint32_t b = bno; (b <= bno + 3U) && (b <= b_now); b++) {
			covered[b] = true;
		}

		while ((known < im->areas.count) && (known < TEST_AREAS_MAX) &&
		       ctl_covered(im, known, covered)) {
			known++;
		}
	}

	b_final = img_b(im, MIN(im->areas.count, TEST_AREAS_MAX));
	bound = write ? NFCS_T2T_WRITE_MAX_READS(b_final, MIN(im->areas.count, TEST_AREAS_MAX))
		      : NFCS_T2T_READ_MAX_READS(b_final, MIN(im->areas.count, TEST_AREAS_MAX));
	zassert_true(reads <= bound, "%u READs, bound %u (B %u)", reads, bound, b_final);
}

void need_blocks(const struct img *im, uint32_t first, uint32_t last, uint8_t *need)
{
	for (uint32_t i = first; (i <= last) && (i < im->d); i++) {
		uint32_t blk = img_phys(im, im->areas.count, i) / T2T_TAG_BLOCK;

		if (blk < T2T_TAG_BLOCKS_MAX) {
			need[blk / 8U] |= (uint8_t)BIT(blk % 8U);
		}
	}
}

void check_tail_reads(const struct t2t_tag *tg, const struct img *im, const uint8_t *need)
{
	static bool covered[T2T_TAG_BLOCKS_MAX];
	size_t known = 0U;

	if (im->d == 0U) {
		return;
	}
	memset(covered, 0, sizeof(covered));

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tg->log[k];
		uint32_t b_now = img_b(im, known);
		uint32_t bno;

		if (!t2t_log_is_read(e) || (e->ret != 0)) {
			continue;
		}
		bno = t2t_log_block(e);

		/*
		 * t2t.h "READs": a needed block within 3 blocks of B, or of the
		 * end of its sector, is fetched by the READ read_start() gives. A
		 * READ that starts elsewhere is allowed only for a needed block of
		 * its own that is not yet known, at its own BNo.
		 */
		if (k > 0U) {
			bool own = (need[bno / 8U] & BIT(bno % 8U)) && !covered[bno];

			for (uint32_t b = bno; (b <= bno + 3U) && (b <= b_now); b++) {
				bool needed = (need[b / 8U] & BIT(b % 8U)) != 0U;
				bool edge = (b + 3U > b_now) ||
					    ((b % T2T_TAG_SECTOR_BLOCKS) + 3U > TEST_LAST_BLOCK);

				if (needed && !covered[b] && edge && !own) {
					zassert_equal(bno, read_start(b, b_now),
						      "READ %u of block %u fetches block %u, B %u: "
						      "expected READ of block %u",
						      k, bno, b, b_now, read_start(b, b_now));
				}
			}
		}

		for (uint32_t b = bno; (b <= bno + 3U) && (b <= b_now); b++) {
			covered[b] = true;
		}
		while ((known < im->areas.count) && (known < TEST_AREAS_MAX) &&
		       ctl_covered(im, known, covered)) {
			known++;
		}
	}
}

/* Set data index @p i to @p v in @p mem and mark its ByteAddr in @p setmap. */
static void set_index(const struct img *im, uint8_t *mem, uint8_t *setmap, uint32_t i, uint8_t v)
{
	uint32_t a = img_phys(im, im->areas.count, i);

	if (a < T2T_TAG_MEM_MAX) {
		mem[a] = v;
		setmap[a / 8U] |= (uint8_t)BIT(a % 8U);
	}
}

static bool map_has(const uint8_t *map, uint32_t bit)
{
	return (map[bit / 8U] & BIT(bit % 8U)) != 0U;
}

static void add_block(uint16_t *list, size_t *count, uint8_t *seen, uint32_t addr)
{
	uint32_t b = addr / T2T_TAG_BLOCK;

	if ((b < T2T_TAG_BLOCKS_MAX) && !map_has(seen, b)) {
		seen[b / 8U] |= (uint8_t)BIT(b % 8U);
		list[(*count)++] = (uint16_t)b;
	}
}

static int cmp_up(const uint16_t *a, const uint16_t *b)
{
	return (int)*a - (int)*b;
}

static void sort_blocks(uint16_t *list, size_t count, bool up)
{
	/* Insertion sort; the lists are short. */
	for (size_t i = 1U; i < count; i++) {
		for (size_t j = i; j > 0U; j--) {
			int c = cmp_up(&list[j - 1U], &list[j]);

			if (up ? (c <= 0) : (c >= 0)) {
				break;
			}
			uint16_t tmp = list[j];

			list[j] = list[j - 1U];
			list[j - 1U] = tmp;
		}
	}
}

void oracle_write(const struct t2t_tag *before, const struct img *im, const uint8_t *msg, size_t n,
		  struct exp_writes *x)
{
	static uint8_t mid[T2T_TAG_MEM_MAX];
	static uint8_t set_a[T2T_TAG_MEM_MAX / 8U];
	static uint8_t set_b[T2T_TAG_MEM_MAX / 8U];
	static uint16_t list_a[T2T_TAG_BLOCKS_MAX];
	uint16_t list_b[4];
	uint8_t seen_a[T2T_TAG_BLOCKS_MAX / 8U] = {0};
	uint8_t seen_b[T2T_TAG_BLOCKS_MAX / 8U] = {0};
	size_t na = 0U;
	size_t nb = 0U;
	/* t2t.h step 3 (T2TOP RQ_T2T_NDA_022 2b): Lf = 1 up to 254 bytes, else 3. */
	uint32_t lf = (n <= 254U) ? 1U : 3U;
	uint32_t t = im->t;
	uint32_t e = t + lf + (uint32_t)n;
	/* Terminator at e + 1 only when e + 1 < D (t2t.h; T2TOP RQ_T2T_NDA_022 step 3). */
	bool term = (e + 1U < im->d);

	memset(x, 0, sizeof(*x));
	memset(set_a, 0, sizeof(set_a));
	memset(set_b, 0, sizeof(set_b));
	memcpy(mid, before->mem, sizeof(mid));

	/* Pass a: t + 1 = 00h, the message, the Terminator. */
	set_index(im, mid, set_a, t + 1U, 0x00U);
	add_block(list_a, &na, seen_a, img_phys(im, im->areas.count, t + 1U));
	for (uint32_t k = 0U; k < n; k++) {
		set_index(im, mid, set_a, t + lf + 1U + k, msg[k]);
		add_block(list_a, &na, seen_a, img_phys(im, im->areas.count, t + lf + 1U + k));
	}
	if (term) {
		set_index(im, mid, set_a, e + 1U, 0xFEU);
		add_block(list_a, &na, seen_a, img_phys(im, im->areas.count, e + 1U));
	}
	sort_blocks(list_a, na, true);

	/* Pass b: the length bytes, final. */
	memcpy(x->final, mid, sizeof(x->final));
	if (lf == 1U) {
		set_index(im, x->final, set_b, t + 1U, (uint8_t)n);
	} else {
		set_index(im, x->final, set_b, t + 1U, 0xFFU);
		set_index(im, x->final, set_b, t + 2U, (uint8_t)(n >> 8));
		set_index(im, x->final, set_b, t + 3U, (uint8_t)n);
	}
	for (uint32_t k = 1U; k <= lf; k++) {
		add_block(list_b, &nb, seen_b, img_phys(im, im->areas.count, t + k));
	}
	sort_blocks(list_b, nb, false);

	for (size_t k = 0U; (k < na) && (x->count < TEST_WRITES_MAX); k++) {
		uint32_t b = list_a[k];

		x->bno[x->count] = (uint16_t)b;
		memcpy(x->data[x->count], &mid[b * T2T_TAG_BLOCK], 4U);
		x->count++;
		for (uint32_t j = 0U; j < 4U; j++) {
			if (!map_has(set_a, b * T2T_TAG_BLOCK + j)) {
				x->partial[b / 8U] |= (uint8_t)BIT(b % 8U);
			}
		}
	}
	x->pass_a = x->count;

	for (size_t k = 0U; (k < nb) && (x->count < TEST_WRITES_MAX); k++) {
		uint32_t b = list_b[k];

		x->bno[x->count] = (uint16_t)b;
		memcpy(x->data[x->count], &x->final[b * T2T_TAG_BLOCK], 4U);
		x->count++;
		for (uint32_t j = 0U; j < 4U; j++) {
			uint32_t a = b * T2T_TAG_BLOCK + j;

			if (!map_has(set_a, a) && !map_has(set_b, a)) {
				x->partial[b / 8U] |= (uint8_t)BIT(b % 8U);
			}
		}
	}
}

void check_write_log(const struct t2t_tag *tg, const struct exp_writes *x)
{
	size_t w = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tg->log[k];

		if (!t2t_log_is_write(e)) {
			continue;
		}
		zassert_true(w < x->count, "more WRITEs than %zu", x->count);
		zassert_equal(t2t_log_block(e), x->bno[w], "WRITE %zu to block %u, expected %u", w,
			      t2t_log_block(e), x->bno[w]);
		zassert_mem_equal(&e->tx[2], x->data[w], 4U,
				  "WRITE %zu (block %u): %02x %02x %02x %02x, expected %02x %02x "
				  "%02x %02x",
				  w, x->bno[w], e->tx[2], e->tx[3], e->tx[4], e->tx[5],
				  x->data[w][0], x->data[w][1], x->data[w][2], x->data[w][3]);
		w++;
	}

	zassert_equal(w, x->count, "%zu WRITEs, expected %zu", w, x->count);
	zassert_mem_equal(tg->mem, x->final, tg->blocks * T2T_TAG_BLOCK, "image after the write");
}

void check_prefixes(const struct t2t_tag *before, const struct img *im, const struct exp_writes *x,
		    const uint8_t *msg, size_t n)
{
	static uint8_t buf[T2T_TAG_MEM_MAX];
	struct nfcs_t2t_tag info;
	size_t len = 0U;
	int ret;

	for (size_t k = 1U; k <= x->count; k++) {
		uint8_t l;

		replay = *before;
		t2t_tag_clear_log(&replay);
		for (size_t j = 0U; j < k; j++) {
			zassert_ok(t2t_tag_apply_write(&replay, x->bno[j], x->data[j]));
		}

		/* The model's own view of data index t + 1. */
		t2t_tag_get(&replay, &im->areas, im->t + 1U, &l, 1U);
		ret = nfcs_t2t_detect(t2t_tag_exchange, &replay, &info);
		zassert_ok(ret, "prefix %zu: detect %d", k, ret);
		zassert_equal(info.tlv, im->t, "prefix %zu: t %u", k, info.tlv);

		if (k < x->count) {
			/* t2t.h: until the last WRITE, the tag reads as holding no message. */
			zassert_equal(l, 0x00U, "prefix %zu: L byte %02x", k, l);
			zassert_equal(info.msg_len, 0U, "prefix %zu: length %u", k, info.msg_len);
			zassert_equal(nfcs_t2t_read_ndef(t2t_tag_exchange, &replay, buf,
							 sizeof(buf), &len),
				      -ENOENT, "prefix %zu", k);
		} else {
			zassert_equal(info.msg_len, n, "last prefix: length %u", info.msg_len);
			zassert_equal(info.len_size, (n <= 254U) ? 1U : 3U);
			t2t_tag_clear_log(&replay);
			zassert_ok(nfcs_t2t_read_ndef(t2t_tag_exchange, &replay, buf, sizeof(buf),
						      &len));
			zassert_equal(len, n);
			zassert_mem_equal(buf, msg, n);
		}
	}
}

void check_no_useless_read(const struct t2t_tag *tg, const struct img *im,
			   const struct exp_writes *x)
{
	uint8_t need[T2T_TAG_BLOCKS_MAX / 8U] = {0};
	uint32_t b_final = img_b(im, im->areas.count);

	/* The walk needs the blocks of data indexes 0 to t + Lf. */
	for (uint32_t i = 0U; i <= img_l_end(im); i++) {
		uint32_t b = img_phys(im, im->areas.count, i) / T2T_TAG_BLOCK;

		need[b / 8U] |= (uint8_t)BIT(b % 8U);
	}
	for (size_t b = 0U; b < T2T_TAG_BLOCKS_MAX; b++) {
		if (map_has(x->partial, b)) {
			need[b / 8U] |= (uint8_t)BIT(b % 8U);
		}
	}

	for (unsigned int k = 1U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tg->log[k];
		bool useful = false;

		if (!t2t_log_is_read(e)) {
			continue;
		}
		for (uint32_t b = t2t_log_block(e); (b <= t2t_log_block(e) + 3U) && (b <= b_final);
		     b++) {
			useful = useful || map_has(need, b);
		}
		zassert_true(useful, "READ %u of block %u learns only blocks written in full", k,
			     t2t_log_block(e));
	}
}
