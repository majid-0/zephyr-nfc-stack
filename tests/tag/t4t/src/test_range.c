/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 4.2.1, 4.2.2 NOTE,
 *          5.1.1, 5.1.2.1, 5.1.2.3, 5.2, 5.5.1 items 6 and 7, 5.5.6, Tables 5, 8, 16, 17, 18, 20,
 *          29, 30, Appendices C, E; subsys/nfc_stack/tag/t4t.h (the contract under test);
 *          include/nfc_stack/rw.h "The length of the message, and a part of it"
 */

/* nfcs_t4t_ndef_len(), nfcs_t4t_range_pieces() and nfcs_t4t_read_ndef_range(). */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "common.h"

#define UNTOUCHED 0xA5U
#define LEN_UNSET ((size_t)0x5A5AU)

/*
 * NLEN up to FFFEh - 2: the maximum NDEF file size (T4TOP section 5.1.2.1) less the 2 bytes of
 * NLEN (Table 8), as detection checks NLEN <= maximum NDEF file size - 2 (section 5.5.1 item 7).
 */
#define DOC_NLEN_MAX (0xFFFEU - 2U)

/*
 * Message bytes some range can reach with pieces of p bytes: 2 + i <= 7FFFh + p - 1, the first
 * 32765 + p (T4TOP Table 17; t4t.h nfcs_t4t_range_pieces()).
 */
#define DOC_REACH(p) (DOC_OFFSET_MAX - DOC_MSG_OFFSET + (p))

/* Every ReadBinary seen by rec_exchange(): offset (P1 P2) and Le. */
struct rec {
	uint16_t off;
	uint8_t le;
};
static struct rec recs[2400];
static size_t rec_count;
static struct rec ref_recs[2400];
static size_t ref_count;

static size_t len;
static size_t msg_len;

/* Records each ReadBinary (00 B0 P1 P2 Le, T4TOP Table 16), then serves it as spy_exchange(). */
static int rec_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	if ((xfer->tx != NULL) && (xfer->tx_len == 5U) && (xfer->tx[1] == 0xB0U) &&
	    (rec_count < ARRAY_SIZE(recs))) {
		recs[rec_count].off = sys_get_be16(&xfer->tx[2]);
		recs[rec_count].le = xfer->tx[4];
		rec_count++;
	}

	return spy_exchange(ctx, xfer);
}

static void rec_reset(void)
{
	rec_count = 0U;
	spy_reset();
}

static int len_call(void)
{
	len = LEN_UNSET;
	rec_reset();

	return nfcs_t4t_ndef_len(rec_exchange, &tag, &len);
}

static int range_call(size_t offset, size_t cap)
{
	memset(rbuf, UNTOUCHED, sizeof(rbuf));
	len = LEN_UNSET;
	msg_len = LEN_UNSET;
	rec_reset();

	return nfcs_t4t_read_ndef_range(rec_exchange, &tag, offset, rbuf, cap, &len, &msg_len);
}

static void check_untouched(size_t from, size_t to)
{
	for (size_t k = from; k < MIN(to, sizeof(rbuf)); k++) {
		zassert_equal(rbuf[k], UNTOUCHED, "byte %zu written", k);
	}
}

/* A tag with MLe @p mle and an @p n-byte message, the file NLEN + n bytes (at least 5). */
static void load_msg(uint16_t mle, size_t n)
{
	struct t4t_cc_spec s = spec_with(mle, 52, (uint16_t)MAX(n + 2U, 5U));

	load_tag(&s, n);
}

/*
 * The ReadBinary commands after detection's two: piece k at file offset
 * 2 + offset + k x p, Le MIN(p, m - k x p) (t4t.h range step 6; the
 * exchanges of detection, T4TOP section 5.5.1 and Appendix E.1, before).
 */
static void check_range_cmds(size_t offset, size_t m, size_t p)
{
	size_t count = DIV_ROUND_UP(m, p);

	zassert_equal(spy_misfits, 0U, "t4t.h \"Exchanges\" broken");
	zassert_equal(spy_calls, DOC_DETECT_XFERS + count, "%u exchanges for m %zu p %zu",
		      spy_calls, m, p);
	zassert_equal(rec_count, 2U + count, "%zu ReadBinary commands", rec_count);
	zassert_true((recs[0].off == 0U) && (recs[0].le == 0x0FU), "not the CC read");
	zassert_true((recs[1].off == 0U) && (recs[1].le == 0x02U), "not the NLEN read");
	for (size_t k = 0U; k < count; k++) {
		size_t off = DOC_MSG_OFFSET + offset + k * p;
		size_t le = MIN(p, m - k * p);

		zassert_true(off <= DOC_OFFSET_MAX, "piece %zu at %zx", k, off);
		zassert_equal(recs[2U + k].off, off, "piece %zu: offset %04x, expected %04zx", k,
			      recs[2U + k].off, off);
		zassert_equal(recs[2U + k].le, le, "piece %zu: Le %u, expected %zu", k,
			      recs[2U + k].le, le);
	}
	zassert_equal(tag.bad_cmds, 0U);
	zassert_equal(tag.reads_over_mle, 0U, "a ReadBinary above MLe (T4TOP Table 17)");
	zassert_equal(tag.reads_le0, 0U);
	zassert_equal(tag.reads_past_end, 0U);
	zassert_equal(tag.buf_overlaps, 0U);
	zassert_true(spy_calls <= NFCS_T4T_READ_XFERS(m, t4t_tag_mle(&tag)));
}

/* A range that must succeed: its bytes, its codes, its commands. */
static void range_ok(size_t offset, size_t cap)
{
	size_t n = t4t_tag_nlen(&tag);
	size_t m = MIN(cap, n - offset);
	size_t p = piece_of(t4t_tag_mle(&tag));
	int ret;

	t4t_tag_clear_log(&tag);
	ret = range_call(offset, cap);
	zassert_ok(ret, "n %zu offset %zu cap %zu: %d", n, offset, cap, ret);
	zassert_equal(len, m, "offset %zu cap %zu: *len %zu", offset, cap, len);
	zassert_equal(msg_len, n);
	zassert_mem_equal(rbuf, &tag.ndef[DOC_MSG_OFFSET + offset], m, "offset %zu", offset);
	check_untouched(m, m + 64U);
	check_range_cmds(offset, m, p);
	/* t4t.h range: no byte of the file past NLEN + 2 is asked for. */
	zassert_equal(tag.ndef_read_end, DOC_MSG_OFFSET + offset + m);
	zassert_true(tag.ndef_read_end <= n + DOC_MSG_OFFSET);
}

ZTEST(t4t_range, test_len_appendix_c)
{
	/* t4t.h ndef_len example: the five commands of detection, *len 3, 0. */
	t4t_tag_load_b(&tag);
	zassert_ok(nfcs_t4t_ndef_len(t4t_tag_exchange, &tag, &len));
	zassert_equal(len, 3U);
	zassert_equal(tag.exchanges, DOC_DETECT_XFERS);
	check_detect_cmds(&tag, 0U, 0xE104U);
	check_xfers(&tag);
	zassert_equal(tag.updates, 0U);

	/* Every tag variant (t4t_tag.h assumptions 2 to 6): the length, five exchanges. */
	for (size_t v = 0U; v < variant_count; v++) {
		load_msg(15, 100U);
		variants[v].apply(&tag);
		zassert_ok(len_call(), "variant %s", variants[v].name);
		zassert_equal(len, 100U);
		zassert_equal(spy_calls, DOC_DETECT_XFERS);
		zassert_equal(spy_misfits, 0U);
	}
}

ZTEST(t4t_range, test_len_of_nlen_0_is_enoent)
{
	/* T4TOP 5.5.1 item 7; t4t.h ndef_len step 3. */
	load_msg(59, 0U);
	zassert_equal(len_call(), -ENOENT);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(spy_calls, DOC_DETECT_XFERS);
}

ZTEST(t4t_range, test_nlen_above_the_file_size_is_eproto)
{
	/* T4TOP 5.5.1 item 7, Table 8: NLEN > size - 2 (Table 29: 50). */
	t4t_tag_load_b(&tag);
	t4t_tag_set_nlen(&tag, 49U);
	zassert_equal(len_call(), -EPROTO);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(range_call(0U, 10U), -EPROTO);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(msg_len, LEN_UNSET);
	check_untouched(0U, 64U);

	t4t_tag_set_nlen(&tag, 48U);
	zassert_ok(len_call());
	zassert_equal(len, 48U);
}

ZTEST(t4t_range, test_len_beyond_what_a_full_read_reaches)
{
	static const size_t ns[] = {32895U, 32896U, 33000U, 33020U, 33021U, DOC_NLEN_MAX};
	struct t4t_cc_spec s = spec_with(255, 52, 0xFFFEU);

	/*
	 * rw.h and t4t.h ndef_len "CHOSEN": NLEN is given whatever
	 * it is, up to FFFEh - 2 (Table 8, section 5.1.2.1), also when
	 * nfcs_t4t_read_ndef() is -ENOTSUP for it.
	 */
	for (size_t k = 0U; k < ARRAY_SIZE(ns); k++) {
		load_tag(&s, 0U);
		t4t_tag_set_nlen(&tag, (uint16_t)ns[k]);
		zassert_ok(len_call(), "NLEN %zu", ns[k]);
		zassert_equal(len, ns[k]);
		zassert_equal(spy_calls, DOC_DETECT_XFERS);
		zassert_equal(rec_count, 2U);

		t4t_tag_clear_log(&tag);
		len = LEN_UNSET;
		zassert_equal(nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, sizeof(rbuf), &len),
			      (ns[k] <= 32895U) ? 0 : -ENOTSUP, "NLEN %zu", ns[k]);
	}
}

ZTEST(t4t_range, test_mapping_3_is_enotsup)
{
	static const uint8_t ts[] = {0x04, 0x06};

	/* T4TOP Table 5 case 3, 5.1.2.3; t4t.h "Scope". */
	for (size_t k = 0U; k < ARRAY_SIZE(ts); k++) {
		load_mapping_3(0x30, ts[k]);
		zassert_equal(len_call(), -ENOTSUP, "T %02x", ts[k]);
		zassert_equal(len, LEN_UNSET);
		zassert_equal(spy_calls, 3U);
		restore();
		zassert_equal(range_call(0U, 8U), -ENOTSUP, "T %02x", ts[k]);
		zassert_equal(spy_calls, 3U);
		zassert_equal(msg_len, LEN_UNSET);
		check_untouched(0U, 64U);
	}
}

ZTEST(t4t_range, test_read_access_not_00h_is_enoent)
{
	/* T4TOP 5.5.1 item 6; t4t.h: three exchanges, the NDEF file not selected. */
	for (uint32_t r = 1U; r <= 0xFFU; r++) {
		t4t_tag_load_b(&tag);
		tag.cc[13] = (uint8_t)r;
		tag.read_access_enforced = false;
		pristine = tag;
		zassert_equal(len_call(), -ENOENT, "read access %02x", r);
		zassert_equal(spy_calls, 3U);
		zassert_equal(len, LEN_UNSET);
		restore();
		zassert_equal(range_call(1U, 2U), -ENOENT, "read access %02x", r);
		zassert_equal(spy_calls, 3U);
		check_untouched(0U, 16U);
	}

	t4t_tag_load_b(&tag);
	tag.app_present = false;
	zassert_equal(len_call(), -ENOENT);
	zassert_equal(range_call(0U, 8U), -ENOENT);
}

ZTEST(t4t_range, test_range_pieces_from_0_are_the_pieces)
{
	static const uint16_t mls[] = {1U, 2U, 15U, 16U, 52U, 59U, 254U, 255U, 256U, 0xFFFFU};
	static const size_t big[] = {32766U, 32767U, 32775U, 32776U, 32894U,
				     32895U, 32896U, 33020U, 65532U, SIZE_MAX};

	/* t4t.h: range_pieces(0, n, ml) gives what pieces(n, ml) gives. */
	for (size_t a = 0U; a < ARRAY_SIZE(mls); a++) {
		for (size_t n = 1U; n <= 600U + ARRAY_SIZE(big); n++) {
			size_t nn = (n <= 600U) ? n : big[n - 601U];
			uint8_t p1 = 0xEEU;
			uint8_t p2 = 0xEEU;
			size_t c1 = LEN_UNSET;
			size_t c2 = LEN_UNSET;
			int r1 = nfcs_t4t_pieces(nn, mls[a], &p1, &c1);
			int r2 = nfcs_t4t_range_pieces(0U, nn, mls[a], &p2, &c2);

			zassert_equal(r2, r1, "n %zu ml %u: %d, pieces %d", nn, mls[a], r2, r1);
			zassert_equal(p2, p1, "n %zu ml %u", nn, mls[a]);
			zassert_equal(c2, c1, "n %zu ml %u", nn, mls[a]);
		}
	}
}

ZTEST(t4t_range, test_range_pieces_at_offset_7fffh)
{
	uint8_t piece = 0U;
	size_t count = 0U;

	/* t4t.h examples; T4TOP Table 17. */
	zassert_ok(nfcs_t4t_range_pieces(32765U, 255U, 255U, &piece, &count));
	zassert_equal(piece, 255U);
	zassert_equal(count, 1U);

	piece = 0U;
	count = 0U;
	zassert_equal(nfcs_t4t_range_pieces(32766U, 1U, 255U, &piece, &count), -ENOTSUP);
	/* t4t.h: piece and count written on -ENOTSUP too. */
	zassert_equal(piece, 255U);
	zassert_equal(count, 1U);

	/* offset 100, n 100, ml 52: 52, 2 (file offsets 0066h and 009Ah). */
	zassert_ok(nfcs_t4t_range_pieces(100U, 100U, 52U, &piece, &count));
	zassert_equal(piece, 52U);
	zassert_equal(count, 2U);
	zassert_equal(DOC_MSG_OFFSET + 100U, 0x0066U);
	zassert_equal(DOC_MSG_OFFSET + 100U + 52U, 0x009AU);
}

ZTEST(t4t_range, test_range_pieces_every_edge)
{
	static const uint16_t mls[] = {1U, 2U, 15U, 21U, 59U, 63U, 255U, 256U, 0xFFFFU};

	/*
	 * t4t.h range_pieces: p = MIN(ml, 255), count = ceil(n / p), -ENOTSUP
	 * exactly when 2 + offset + (count - 1) x p > 7FFFh. Offsets and lengths
	 * around that edge, for every piece size.
	 */
	for (size_t a = 0U; a < ARRAY_SIZE(mls); a++) {
		size_t p = piece_of(mls[a]);

		for (size_t offset = 32700U; offset <= 32800U; offset++) {
			for (size_t n = 1U; n <= 3U * p + 1U; n += (p > 8U) ? (p / 4U) : 1U) {
				size_t c = DIV_ROUND_UP(n, p);
				int want =
					(DOC_MSG_OFFSET + offset + (c - 1U) * p <= DOC_OFFSET_MAX)
						? 0
						: -ENOTSUP;
				uint8_t piece = 0U;
				size_t count = 0U;

				zassert_equal(
					nfcs_t4t_range_pieces(offset, n, mls[a], &piece, &count),
					want, "offset %zu n %zu ml %u", offset, n, mls[a]);
				zassert_equal(piece, p);
				zassert_equal(count, c);
			}
		}
	}
}

ZTEST(t4t_range, test_range_pieces_without_overflow)
{
	uint8_t piece = 0U;
	size_t count = 0U;

	/* t4t.h: computed without overflow for offset and n up to SIZE_MAX. */
	zassert_equal(nfcs_t4t_range_pieces(SIZE_MAX, 1U, 255U, &piece, &count), -ENOTSUP);
	zassert_equal(count, 1U);
	zassert_equal(nfcs_t4t_range_pieces(SIZE_MAX - 1U, 2U, 255U, &piece, &count), -ENOTSUP);
	zassert_equal(nfcs_t4t_range_pieces(SIZE_MAX - 32764U, 255U, 255U, &piece, &count),
		      -ENOTSUP);
	zassert_equal(nfcs_t4t_range_pieces(SIZE_MAX, SIZE_MAX, 255U, &piece, &count), -ENOTSUP);
	zassert_equal(count, SIZE_MAX / 255U + ((SIZE_MAX % 255U) != 0U ? 1U : 0U));
	zassert_equal(nfcs_t4t_range_pieces(0U, SIZE_MAX, 1U, &piece, &count), -ENOTSUP);
	zassert_equal(piece, 1U);
	zassert_equal(count, SIZE_MAX);
	zassert_equal(nfcs_t4t_range_pieces(1U, SIZE_MAX, 255U, &piece, &count), -ENOTSUP);

	/* t4t.h: -EINVAL for a NULL pointer, n 0 or ml 0. */
	zassert_equal(nfcs_t4t_range_pieces(0U, 1U, 255U, NULL, &count), -EINVAL);
	zassert_equal(nfcs_t4t_range_pieces(0U, 1U, 255U, &piece, NULL), -EINVAL);
	zassert_equal(nfcs_t4t_range_pieces(0U, 0U, 255U, &piece, &count), -EINVAL);
	zassert_equal(nfcs_t4t_range_pieces(0U, 1U, 0U, &piece, &count), -EINVAL);
	zassert_equal(nfcs_t4t_range_pieces(SIZE_MAX, 0U, 255U, &piece, &count), -EINVAL);
}

ZTEST(t4t_range, test_range_appendix_c)
{
	/* t4t.h range example: offset 1, cap 8: 00 B0 00 03 02, 00 00, 2, 3. */
	t4t_tag_load_b(&tag);
	memset(rbuf, UNTOUCHED, sizeof(rbuf));
	len = LEN_UNSET;
	msg_len = LEN_UNSET;
	zassert_ok(nfcs_t4t_read_ndef_range(t4t_tag_exchange, &tag, 1U, rbuf, 8U, &len, &msg_len));
	zassert_equal(tag.exchanges, 6U);
	check_detect_cmds(&tag, 0U, 0xE104U);
	zassert_true(t4t_log_is_read(&tag.log[5], 0x0003, 0x02));
	zassert_equal(tag.log[5].rx_len, 4U);
	zassert_equal(tag.log[5].sw, 0x9000U);
	zassert_mem_equal(rbuf, ((uint8_t[]){0x00, 0x00}), 2);
	check_untouched(2U, 64U);
	zassert_equal(len, 2U);
	zassert_equal(msg_len, 3U);
	check_xfers(&tag);
}

ZTEST(t4t_range, test_offset_0_and_room_for_all_is_the_full_read)
{
	static const struct {
		uint16_t mle;
		size_t n;
	} cases[] = {
		{59, 3U},        {15, 1U},     {15, 100U},    {255, 255U},  {255, 256U},
		{0xFFFF, 1000U}, {15, 32775U}, {255, 32895U}, {16, 32769U},
	};

	/* t4t.h range "CHOSEN": offset 0, cap >= NLEN: nfcs_t4t_read_ndef()'s. */
	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		const size_t caps[] = {cases[k].n, cases[k].n + 1U, SIZE_MAX};
		int want;

		load_msg(cases[k].mle, cases[k].n);
		rec_reset();
		len = LEN_UNSET;
		memset(rbuf, UNTOUCHED, sizeof(rbuf));
		want = nfcs_t4t_read_ndef(rec_exchange, &tag, rbuf, sizeof(rbuf), &len);
		memcpy(ref_recs, recs, sizeof(recs));
		ref_count = rec_count;

		for (size_t c = 0U; c < ARRAY_SIZE(caps); c++) {
			restore();
			rec_reset();
			memset(rbuf, UNTOUCHED, sizeof(rbuf));
			zassert_equal(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 0U, rbuf,
							       caps[c], &len, &msg_len),
				      want, "MLe %u n %zu cap %zu", cases[k].mle, cases[k].n,
				      caps[c]);
			zassert_equal(rec_count, ref_count, "MLe %u n %zu cap %zu", cases[k].mle,
				      cases[k].n, caps[c]);
			zassert_mem_equal(recs, ref_recs, rec_count * sizeof(recs[0]),
					  "MLe %u n %zu cap %zu", cases[k].mle, cases[k].n,
					  caps[c]);
			if (want == 0) {
				zassert_equal(len, cases[k].n);
				zassert_mem_equal(rbuf, &tag.ndef[2], cases[k].n);
				check_untouched(cases[k].n, cases[k].n + 16U);
			}
		}
	}
}

ZTEST(t4t_range, test_ranges_around_mle)
{
	static const uint16_t mles[] = {15, 16, 21, 59, 63, 254, 255, 256, 0xFFFF};

	/* Table 17, 4.2.1: every piece at most MIN(MLe, 255), at 2 + offset + k p. */
	for (size_t a = 0U; a < ARRAY_SIZE(mles); a++) {
		size_t p = piece_of(mles[a]);
		const size_t n = 4U * p + 3U;
		const size_t offsets[] = {0U, 1U, p - 1U, p, p + 1U, 2U * p + 5U, n - 1U};
		const size_t caps[] = {1U, p - 1U, p, p + 1U, 2U * p, 3U * p + 1U, SIZE_MAX};

		load_msg(mles[a], n);
		for (size_t o = 0U; o < ARRAY_SIZE(offsets); o++) {
			for (size_t c = 0U; c < ARRAY_SIZE(caps); c++) {
				range_ok(offsets[o], caps[c]);
			}
		}
	}
}

ZTEST(t4t_range, test_a_range_past_offset_7fffh)
{
	static const struct {
		uint16_t mle;
		size_t offset;
		size_t cap;
	} cases[] = {
		/* the last piece would start above 7FFFh. */
		{255, 32766U, 1U}, {255, 32700U, 300U}, {255, 0U, 33000U},
		{15, 32765U, 16U}, {15, 32766U, 1U},    {0xFFFF, 32766U, 255U},
	};

	/* Tables 17, 18; t4t.h range step 5: -ENOTSUP, no message ReadBinary, buf untouched. */
	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		struct t4t_cc_spec s = spec_with(cases[k].mle, 52, 0xFFFEU);

		load_tag(&s, 33000U);
		zassert_equal(range_call(cases[k].offset, cases[k].cap), -ENOTSUP, "case %zu", k);
		zassert_equal(spy_calls, DOC_DETECT_XFERS, "case %zu", k);
		zassert_equal(len, LEN_UNSET, "t4t.h: *len written in step 7 only");
		zassert_equal(msg_len, LEN_UNSET, "t4t.h: *msg_len written in step 7 only");
		check_untouched(0U, 512U);
	}
}

ZTEST(t4t_range, test_the_furthest_byte)
{
	struct t4t_cc_spec s = spec_with(255, 52, 0xFFFEU);

	/*
	 * rw.h, t4t.h: the first 32765 + p message bytes can be
	 * reached; 33020 with p = 255, byte 33019 by a range from 32765, its
	 * one piece at 7FFFh.
	 */
	load_tag(&s, DOC_REACH(255U));
	zassert_equal(DOC_REACH(255U), 33020U);
	range_ok(32765U, 255U);
	zassert_equal(recs[2].off, 0x7FFFU);
	range_ok(32765U, SIZE_MAX);
	range_ok(32765U, 1U);
	/* rw.h: a range that starts above message byte 32765 never can be read. */
	zassert_equal(range_call(32766U, 1U), -ENOTSUP);
	zassert_equal(range_call(33019U, 1U), -ENOTSUP);

	/* With p = 15: 32780 bytes; from 32765, 15 bytes and no more. */
	s = spec_with(15, 52, 0xFFFEU);
	load_tag(&s, DOC_REACH(15U));
	range_ok(32765U, 15U);
	range_ok(32765U, SIZE_MAX);
	zassert_equal(range_call(32764U, 16U), -ENOTSUP);
	zassert_equal(range_call(32766U, 1U), -ENOTSUP);
}

ZTEST(t4t_range, test_an_error_at_every_message_read)
{
	struct t4t_fault faults[48];
	size_t nf = 0U;
	const size_t n = 200U;
	const size_t offset = 17U;
	const size_t cap = 100U;
	const size_t p = 15U;
	const size_t pieces = DIV_ROUND_UP(cap, p);

	/* as test_read.c's faults, on the pieces of a range. */
	for (size_t k = 0U; k < xfer_err_count; k++) {
		faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_ERRNO, .ret = xfer_errs[k].ret};
	}
	for (size_t k = 0U; k < bad_sw_count; k++) {
		faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_SW, .sw = bad_sws[k]};
	}
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_NO_SW};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_ONE_BYTE};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_PARTIAL, .bits = 1};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_TOO_LONG};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_TOO_SHORT};

	load_msg(15, n);
	for (size_t j = 1U; j <= pieces; j++) {
		for (size_t k = 0U; k < nf; k++) {
			/* t4t.h: -EMSGSIZE from a ReadBinary is -EPROTO; refusals and lengths too.
			 */
			int want =
				(faults[k].kind == T4T_FAULT_ERRNO)
					? ((faults[k].ret == -EMSGSIZE) ? -EPROTO : faults[k].ret)
					: -EPROTO;

			restore();
			tag.fault = faults[k];
			tag.fault.at = 2U + j;
			tag.fault.on = T4T_ON_READ;
			zassert_equal(range_call(offset, cap), want, "piece %zu fault %zu", j, k);
			zassert_equal(spy_calls, DOC_DETECT_XFERS + j, "piece %zu fault %zu", j, k);
			zassert_equal(len, LEN_UNSET, "piece %zu fault %zu", j, k);
			zassert_equal(msg_len, LEN_UNSET, "piece %zu fault %zu", j, k);
			/* t4t.h @param buf: the pieces read so far; nothing past the range. */
			zassert_mem_equal(rbuf, &tag.ndef[2U + offset], (j - 1U) * p, "piece %zu",
					  j);
			check_untouched(cap, cap + 64U);
		}
	}

	/* An error during detection: its code, buf untouched; and the same for the length. */
	for (unsigned int at = 1U; at <= DOC_DETECT_XFERS; at++) {
		for (size_t k = 0U; k < xfer_err_count; k++) {
			restore();
			tag.fault = (struct t4t_fault){.at = at,
						       .on = T4T_ON_ANY,
						       .kind = T4T_FAULT_ERRNO,
						       .ret = xfer_errs[k].ret};
			zassert_equal(range_call(offset, cap), xfer_errs[k].want,
				      "exchange %u, code %d", at, xfer_errs[k].ret);
			zassert_equal(spy_calls, at);
			check_untouched(0U, cap + 64U);
			zassert_equal(msg_len, LEN_UNSET);

			restore();
			tag.fault = (struct t4t_fault){.at = at,
						       .on = T4T_ON_ANY,
						       .kind = T4T_FAULT_ERRNO,
						       .ret = xfer_errs[k].ret};
			zassert_equal(len_call(), xfer_errs[k].want, "len: exchange %u, code %d",
				      at, xfer_errs[k].ret);
			zassert_equal(len, LEN_UNSET);
			zassert_equal(spy_calls, at);
		}
	}
}

ZTEST(t4t_range, test_an_offset_at_nlen_reads_0_bytes)
{
	struct t4t_cc_spec s = spec_with(255, 52, 0xFFFEU);
	static const size_t caps[] = {1U, 8U, SIZE_MAX};

	/*
	 * t4t.h range step 4 and include/nfc_stack/rw.h "Edges" (those of
	 * nfcs_ndef_payload_copy()): an offset equal to NLEN gives 0 with *len
	 * 0 and *msg_len NLEN, only detection sent, buf untouched.
	 */
	t4t_tag_load_b(&tag);
	for (size_t c = 0U; c < ARRAY_SIZE(caps); c++) {
		t4t_tag_clear_log(&tag);
		zassert_ok(range_call(3U, caps[c]), "cap %zu", caps[c]);
		zassert_equal(len, 0U);
		zassert_equal(msg_len, 3U, "rw.h: *msg_len written at the end");
		zassert_equal(spy_calls, DOC_DETECT_XFERS);
		zassert_equal(rec_count, 2U);
		check_untouched(0U, 64U);
	}

	/*
	 * t4t.h range step 4, before step 5: NLEN 33000, offset 33000 is 0 with
	 * *len 0, not the -ENOTSUP a range there would have; 32999 is -ENOTSUP.
	 */
	load_tag(&s, 33000U);
	zassert_ok(range_call(33000U, 1U));
	zassert_equal(len, 0U);
	zassert_equal(msg_len, 33000U);
	zassert_equal(spy_calls, DOC_DETECT_XFERS);
	zassert_equal(range_call(32999U, 1U), -ENOTSUP);
}

ZTEST(t4t_range, test_an_offset_past_nlen_is_einval)
{
	struct t4t_cc_spec s = spec_with(255, 52, 0xFFFEU);
	static const size_t offsets[] = {4U, 50U, 40000U, SIZE_MAX};

	/*
	 * t4t.h range step 4, before step 5's -ENOTSUP, and include/nfc_stack/
	 * rw.h "Edges": an offset past NLEN is -EINVAL with *msg_len = NLEN,
	 * *len unchanged (t4t.h @param len), only detection sent, buf untouched.
	 */
	t4t_tag_load_b(&tag);
	for (size_t k = 0U; k < ARRAY_SIZE(offsets); k++) {
		t4t_tag_clear_log(&tag);
		zassert_equal(range_call(offsets[k], 8U), -EINVAL, "offset %zu", offsets[k]);
		zassert_equal(msg_len, 3U, "rw.h: *msg_len written past the end");
		zassert_equal(len, LEN_UNSET, "*len %zu", len);
		zassert_equal(spy_calls, DOC_DETECT_XFERS);
		zassert_equal(rec_count, 2U);
		check_untouched(0U, 64U);
	}

	/* NLEN 33000: 33001 and 40000 are -EINVAL, not -ENOTSUP; 32766 is -ENOTSUP. */
	load_tag(&s, 33000U);
	zassert_equal(range_call(33001U, 1U), -EINVAL);
	zassert_equal(msg_len, 33000U);
	zassert_equal(range_call(40000U, 1U), -EINVAL);
	zassert_equal(msg_len, 33000U);
	zassert_equal(spy_calls, DOC_DETECT_XFERS);
	zassert_equal(range_call(32766U, 1U), -ENOTSUP);
}

ZTEST(t4t_range, test_a_walk_until_a_read_of_0_bytes)
{
	size_t offset = 0U;
	size_t calls = 0U;

	/*
	 * include/nfc_stack/rw.h "Edges": a caller that adds *len to its offset
	 * may go on until a read gives *len 0. 100 bytes in chunks of 25, MLe
	 * 15: the fifth call, at offset 100, is that read, with no ReadBinary.
	 */
	load_msg(15, 100U);
	for (;;) {
		zassert_ok(range_call(offset, 25U), "offset %zu", offset);
		zassert_equal(msg_len, 100U);
		calls++;
		if (len == 0U) {
			zassert_equal(rec_count, 2U);
			break;
		}
		zassert_mem_equal(rbuf, &tag.ndef[2U + offset], len);
		offset += len;
		zassert_true(calls <= 5U, "no read of 0 bytes");
	}
	zassert_equal(offset, 100U);
	zassert_equal(calls, 5U);
}

ZTEST(t4t_range, test_nlen_0_is_enoent_whatever_the_offset)
{
	static const size_t offsets[] = {0U, 1U, 40000U, SIZE_MAX};

	/* T4TOP 5.5.1 item 7; t4t.h range step 3, before step 4. */
	load_msg(59, 0U);
	for (size_t k = 0U; k < ARRAY_SIZE(offsets); k++) {
		restore();
		zassert_equal(range_call(offsets[k], 8U), -ENOENT, "offset %zu", offsets[k]);
		zassert_equal(msg_len, LEN_UNSET);
		zassert_equal(len, LEN_UNSET);
		zassert_equal(spy_calls, DOC_DETECT_XFERS);
		check_untouched(0U, 64U);
	}
}

ZTEST(t4t_range, test_64_byte_chunks_of_a_long_message)
{
	static const struct {
		uint16_t mle;
		size_t reach;
	} cases[] = {
		/*
		 * include/nfc_stack/rw.h: chunks of c bytes from offset 0 are read
		 * while o + (ceil(c / pr) - 1) x pr <= 32765. c = 64: pr 255, one
		 * piece, the chunk at 32704 is read and 32768 refused; pr 63 and
		 * 21, the chunk at 32704 needs 32704 + 63 = 32767, refused.
		 */
		{255, 32768U},
		{63, 32704U},
		{21, 32704U},
	};

	for (size_t a = 0U; a < ARRAY_SIZE(cases); a++) {
		struct t4t_cc_spec s = spec_with(cases[a].mle, 52, 0xFFFEU);
		size_t p = piece_of(cases[a].mle);
		size_t offset = 0U;
		int ret = 0;

		load_tag(&s, 33000U);
		while (offset < 33000U) {
			t4t_tag_clear_log(&tag);
			ret = range_call(offset, 64U);
			if (ret != 0) {
				break;
			}
			zassert_equal(len, 64U, "MLe %u offset %zu", cases[a].mle, offset);
			zassert_equal(msg_len, 33000U);
			zassert_mem_equal(rbuf, &tag.ndef[2U + offset], 64U, "offset %zu", offset);
			zassert_equal(spy_calls, DOC_DETECT_XFERS + DIV_ROUND_UP(64U, p));
			offset += len;
		}
		zassert_equal(ret, -ENOTSUP, "MLe %u: %d at offset %zu", cases[a].mle, ret, offset);
		zassert_equal(offset, cases[a].reach, "MLe %u", cases[a].mle);
		zassert_equal(len, LEN_UNSET);
	}
}

ZTEST(t4t_range, test_every_tag_variant)
{
	/* t4t_tag.h assumptions 2 to 6: a range is read on every variant. */
	for (size_t v = 0U; v < variant_count; v++) {
		load_msg(15, 100U);
		variants[v].apply(&tag);
		zassert_ok(range_call(33U, 40U), "variant %s", variants[v].name);
		zassert_equal(len, 40U);
		zassert_mem_equal(rbuf, &tag.ndef[2U + 33U], 40U, "variant %s", variants[v].name);
		zassert_equal(spy_calls, DOC_DETECT_XFERS + 3U);
	}
}

ZTEST(t4t_range, test_a_file_larger_than_the_message)
{
	struct t4t_cc_spec s = spec_with(59, 52, 0x1000);

	/* t4t.h: bytes past NLEN + 2 are never asked for. */
	load_tag(&s, 70U);
	range_ok(60U, 100U);
	zassert_equal(tag.ndef_read_end, 72U);
	range_ok(69U, SIZE_MAX);
	zassert_equal(tag.ndef_read_end, 72U);
}

ZTEST(t4t_range, test_bad_arguments_send_nothing)
{
	/* t4t.h steps 1: -EINVAL, nothing sent, nothing written. */
	t4t_tag_load_b(&tag);
	rec_reset();
	len = LEN_UNSET;
	msg_len = LEN_UNSET;
	memset(rbuf, UNTOUCHED, 64U);
	zassert_equal(nfcs_t4t_ndef_len(NULL, &tag, &len), -EINVAL);
	zassert_equal(nfcs_t4t_ndef_len(rec_exchange, &tag, NULL), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef_range(NULL, &tag, 0U, rbuf, 8U, &len, &msg_len), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 0U, NULL, 8U, &len, &msg_len),
		      -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 0U, rbuf, 8U, NULL, &msg_len),
		      -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 0U, rbuf, 0U, &len, &msg_len),
		      -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 9U, rbuf, 0U, &len, &msg_len),
		      -EINVAL);
	zassert_equal(spy_calls, 0U);
	zassert_equal(len, LEN_UNSET);
	zassert_equal(msg_len, LEN_UNSET);
	check_untouched(0U, 64U);
}

ZTEST(t4t_range, test_a_null_msg_len_is_accepted)
{
	/*
	 * t4t.h @param msg_len "or NULL": the same commands and bytes as with
	 * it, on 0 (at the end too) and on the -EINVAL past the end.
	 */
	load_msg(15, 100U);
	rec_reset();
	zassert_ok(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 10U, rbuf, 30U, &len, NULL));
	zassert_equal(len, 30U);
	zassert_mem_equal(rbuf, &tag.ndef[12], 30U);
	check_range_cmds(10U, 30U, 15U);
	restore();
	rec_reset();
	zassert_equal(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 101U, rbuf, 30U, &len, NULL),
		      -EINVAL);
	zassert_equal(spy_calls, DOC_DETECT_XFERS);
	restore();
	rec_reset();
	len = LEN_UNSET;
	zassert_ok(nfcs_t4t_read_ndef_range(rec_exchange, &tag, 100U, rbuf, 30U, &len, NULL));
	zassert_equal(len, 0U);
	zassert_equal(spy_calls, DOC_DETECT_XFERS);
}

ZTEST(t4t_range, test_nothing_is_kept_between_calls)
{
	/* t4t.h: detection at the start of every call; NLEN changed between two calls. */
	load_msg(59, 100U);
	zassert_ok(range_call(10U, 10U));
	zassert_equal(msg_len, 100U);
	t4t_tag_set_nlen(&tag, 50U);
	t4t_tag_clear_log(&tag);
	zassert_ok(range_call(10U, 100U));
	zassert_equal(msg_len, 50U);
	zassert_equal(len, 40U);
	zassert_equal(spy_calls, DOC_DETECT_XFERS + 1U);
	zassert_ok(len_call());
	zassert_equal(len, 50U);
	zassert_equal(range_call(60U, 10U), -EINVAL);
	zassert_equal(msg_len, 50U);
	t4t_tag_set_nlen(&tag, 0U);
	zassert_equal(range_call(10U, 10U), -ENOENT);
	zassert_equal(len_call(), -ENOENT);
}

ZTEST_SUITE(t4t_range, NULL, NULL, NULL, NULL, NULL);
