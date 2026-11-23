/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.1.2.1, 5.1.2.3,
 *          5.2, 5.4, 5.5.1, 5.5.7, 5.5.8, Tables 4, 5, 8, 24, 25, 28 to 30, Appendices C, E.3;
 *          subsys/nfc_stack/tag/t4t.h
 */

/* nfcs_t4t_write_ndef(). */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "common.h"

/* An old message the tag holds before most writes. */
#define OLD_LEN 7U

static struct t4t_tag expect;

/* A message as long as the largest maximum file size allows, FFFEh (T4TOP section 5.1.2.1). */
static uint8_t big[0xFFFE];

static void fill_msg(size_t n)
{
	for (size_t k = 0U; k < n; k++) {
		wbuf[k] = msg_pattern(k);
	}
}

/* A tag with MLc @p mlc and maximum file size @p size holding a 7-byte message. */
static void load_w(uint16_t mlc, uint16_t size)
{
	struct t4t_cc_spec s = spec_with(59, mlc, size);

	load_tag(&s, OLD_LEN);
}

static int write_n(size_t n)
{
	return nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, wbuf, n);
}

static void check_holds(const struct t4t_tag *tg, const uint8_t *msg, size_t n)
{
	zassert_equal(t4t_tag_nlen(tg), n, "NLEN %u, expected %zu", t4t_tag_nlen(tg), n);
	zassert_mem_equal(&tg->ndef[2], msg, n);
}

static void write_and_check(uint16_t mlc, size_t n, bool prefixes)
{
	size_t p = piece_of(mlc);

	load_w(mlc, (uint16_t)(n + 2U + 10U));
	fill_msg(n);
	zassert_ok(write_n(n), "MLc %u n %zu", mlc, n);
	check_detect_cmds(&tag, 0U, 0xE104);
	check_write_cmds(&tag, wbuf, n, p);
	check_xfers(&tag);
	check_holds(&tag, wbuf, n);
	zassert_equal(tag.updates_past_end, 0U);
	/* t4t.h: at most NFCS_T4T_WRITE_XFERS(n, MLc) exchanges. */
	zassert_true(tag.exchanges <= NFCS_T4T_WRITE_XFERS(n, mlc));
	if (prefixes) {
		check_prefixes(&pristine, wbuf, n, p);
	}
}

ZTEST(t4t_write, test_appendix_c)
{
	static const uint8_t msg[] = {0xD0, 0x00, 0x00};

	/* Appendix C tag in INITIALIZED state (NLEN 0000h), written with Table 30's message. */
	t4t_tag_load_b(&tag);
	t4t_tag_set_nlen(&tag, 0U);
	pristine = tag;

	zassert_ok(nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, msg, sizeof(msg)));
	zassert_equal(tag.exchanges, 8U);
	check_detect_cmds(&tag, 0U, 0xE104);
	/*
	 * t4t.h example: 00 D6 00 00 02 00 00, 00 D6 00 02 03 D0 00 00,
	 * 00 D6 00 00 02 00 03, each answered 90 00 (section 5.5.7, update items 2 to 4).
	 */
	zassert_mem_equal(tag.log[5].tx, ((uint8_t[]){0x00, 0xD6, 0x00, 0x00, 0x02, 0x00, 0x00}),
			  7);
	zassert_equal(tag.log[5].tx_len, 7U);
	zassert_mem_equal(tag.log[6].tx,
			  ((uint8_t[]){0x00, 0xD6, 0x00, 0x02, 0x03, 0xD0, 0x00, 0x00}), 8);
	zassert_equal(tag.log[6].tx_len, 8U);
	zassert_mem_equal(tag.log[7].tx, ((uint8_t[]){0x00, 0xD6, 0x00, 0x00, 0x02, 0x00, 0x03}),
			  7);
	zassert_equal(tag.log[7].tx_len, 7U);
	for (unsigned int k = 5U; k < 8U; k++) {
		zassert_equal(tag.log[k].sw, 0x9000);
	}
	check_xfers(&tag);
	/* Table 30. */
	zassert_mem_equal(tag.ndef, ((uint8_t[]){0x00, 0x03, 0xD0, 0x00, 0x00}), 5);
	check_write_cmds(&tag, msg, sizeof(msg), 52U);
	check_prefixes(&pristine, msg, sizeof(msg), 52U);
}

ZTEST(t4t_write, test_command_lists_around_mlc)
{
	static const uint16_t mlcs[] = {2, 3, 15, 52, 254, 255, 256, 0xFFFF};

	for (size_t a = 0U; a < ARRAY_SIZE(mlcs); a++) {
		size_t p = piece_of(mlcs[a]);
		const size_t ns[] = {1U, p - 1U, p, p + 1U, 2U * p + 1U};

		for (size_t b = 0U; b < ARRAY_SIZE(ns); b++) {
			if (ns[b] == 0U) {
				continue;
			}
			write_and_check(mlcs[a], ns[b], true);
		}
	}
}

ZTEST(t4t_write, test_the_largest_messages)
{
	static const struct {
		uint16_t mlc;
		size_t n;
	} cases[] = {
		/* t4t.h nfcs_t4t_pieces(): 32895 for p 255, 32766 for p 2. */
		{255, 32895},
		{0xFFFF, 32895},
		{2, 32766},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		size_t p = piece_of(cases[k].mlc);

		load_w(cases[k].mlc, (uint16_t)(cases[k].n + 2U));
		fill_msg(cases[k].n);
		spy_reset();
		zassert_ok(nfcs_t4t_write_ndef(spy_exchange, &tag, wbuf, cases[k].n));
		zassert_equal(spy_misfits, 0U);
		zassert_equal(spy_calls, DOC_DETECT_XFERS + 2U + DIV_ROUND_UP(cases[k].n, p));
		zassert_true(spy_calls <= NFCS_T4T_WRITE_XFERS(cases[k].n, cases[k].mlc));
		check_write_cmds(&tag, wbuf, cases[k].n, p);
		check_holds(&tag, wbuf, cases[k].n);
		zassert_equal(tag.updates_past_end, 0U);
		zassert_equal(tag.updates_over_mlc, 0U);
	}

	/* The header's worst case, MLc 2 and n 32766: 16390 exchanges. */
	zassert_equal(spy_calls, 16390U);
}

ZTEST(t4t_write, test_a_message_past_offset_7fffh)
{
	static const struct {
		uint16_t mlc;
		size_t n;
	} cases[] = {
		{255, 32896},
		{0xFFFF, 32896},
		{2, 32767},
		{16, 32769},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		/* Table 25: offsets up to 7FFFh. t4t.h step 5: -ENOTSUP, nothing written. */
		load_w(cases[k].mlc, (uint16_t)(cases[k].n + 2U));
		fill_msg(cases[k].n);
		zassert_equal(write_n(cases[k].n), -ENOTSUP, "MLc %u n %zu", cases[k].mlc,
			      cases[k].n);
		zassert_equal(tag.exchanges, 5U);
		zassert_equal(tag.updates, 0U);
		zassert_true(same_file(&tag, &pristine));
	}
}

/* Offset and Lc of the last UpdateBinary of the message, seen by last_piece_exchange(). */
static uint32_t last_piece_off;
static size_t last_piece_lc;

static int last_piece_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	/* Table 24: 00 D6 off_hi off_lo Lc; the NLEN updates are at offset 0. */
	if ((xfer->tx_len >= 5U) && (xfer->tx[1] == 0xD6U) && (sys_get_be16(&xfer->tx[2]) != 0U)) {
		last_piece_off = sys_get_be16(&xfer->tx[2]);
		last_piece_lc = xfer->tx[4];
	}

	return t4t_tag_exchange(ctx, xfer);
}

ZTEST(t4t_write, test_the_last_piece_at_offset_7fffh)
{
	/*
	 * Table 25: UpdateBinary offsets 0000h to 7FFFh. With MLc 5 the pieces
	 * start at 2 + 5k (t4t.h "Terms"), and piece 6553 starts at 7FFFh
	 * exactly: a message of 32766 to 32770 bytes ends in that piece and is
	 * written, its last UpdateBinary at 7FFFh; 32771 bytes would need a
	 * piece at 8004h: -ENOTSUP before any UpdateBinary (t4t.h step 5).
	 */
	static const size_t ok[] = {32766U, 32770U};

	for (size_t k = 0U; k < ARRAY_SIZE(ok); k++) {
		size_t n = ok[k];

		load_w(5, (uint16_t)(n + 2U));
		fill_msg(n);
		last_piece_off = 0U;
		last_piece_lc = 0U;
		zassert_ok(nfcs_t4t_write_ndef(last_piece_exchange, &tag, wbuf, n), "n %zu", n);
		zassert_equal(last_piece_off, 0x7FFFU, "n %zu: last piece at %04x", n,
			      last_piece_off);
		zassert_equal(last_piece_lc, n - 32765U, "n %zu", n);
		zassert_equal(tag.updates, exp_update_count(n, 5U));
		check_holds(&tag, wbuf, n);
		zassert_equal(tag.updates_past_end, 0U);
	}

	load_w(5, (uint16_t)(32771U + 2U));
	fill_msg(32771U);
	zassert_equal(write_n(32771U), -ENOTSUP);
	zassert_equal(tag.exchanges, 5U);
	zassert_equal(tag.updates, 0U);
	zassert_true(same_file(&tag, &pristine));
}

ZTEST(t4t_write, test_cc_values_the_document_reserves)
{
	/*
	 * nfcs_t4t_cc_parse()'s every-value tests of CCLEN (Table 4), the file
	 * identifier and the maximum NDEF file size (section 5.1.2.1), through
	 * nfcs_t4t_write_ndef(): t4t.h step 2 returns detection's -EPROTO after
	 * the CC read, nothing written. A valid value is written.
	 */
	static const uint8_t msg[] = {0xD0, 0x00, 0x00};

	for (size_t k = 0U; k < cc_edge_count; k++) {
		load_cc_edge(&cc_edges[k]);
		if (cc_edges[k].valid) {
			zassert_ok(nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, msg, 1U), "%s",
				   cc_edges[k].what);
			check_write_cmds(&tag, msg, 1U, 52U);
			check_holds(&tag, msg, 1U);
		} else {
			zassert_equal(nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, msg, 1U), -EPROTO,
				      "%s", cc_edges[k].what);
			zassert_equal(tag.exchanges, 3U, "%s", cc_edges[k].what);
			zassert_equal(tag.updates, 0U);
			zassert_true(same_file(&tag, &pristine), "%s", cc_edges[k].what);
		}
		check_xfers(&tag);
	}
}

ZTEST(t4t_write, test_mlc_1)
{
	/* Table 4 allows MLc 0001h; t4t.h (CHOSEN) refuses it: -ENOTSUP, nothing sent. */
	load_w(1, 50);
	fill_msg(3);
	zassert_equal(write_n(3), -ENOTSUP);
	zassert_equal(tag.exchanges, 5U);
	zassert_true(same_file(&tag, &pristine));

	/* A read works with MLc 1. */
	restore();
	zassert_ok(nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, sizeof(rbuf), &(size_t){0}));
}

ZTEST(t4t_write, test_write_access_every_value)
{
	/*
	 * RQ_T4T_NDA_058 item 2, section 5.1.2.1: write access not 00h (FFh,
	 * RFU, proprietary: READ-ONLY, RQ_T4T_NDA_013): t4t.h step 3: -EACCES,
	 * nothing written. The model would accept the write, so the refusal is
	 * the layer's own.
	 */
	for (uint32_t w = 1U; w <= 0xFFU; w++) {
		load_w(52, 50);
		tag.cc[14] = (uint8_t)w;
		tag.write_access_enforced = false;
		pristine = tag;
		fill_msg(3);
		zassert_equal(write_n(3), -EACCES, "write access %02x", w);
		zassert_equal(tag.exchanges, 5U);
		zassert_true(same_file(&tag, &pristine));
	}
}

ZTEST(t4t_write, test_read_access_not_free)
{
	/*
	 * T4TOP 3.0 RQ_T4T_NDA_058 item 1 (detection first) and section 5.5.1
	 * item 6 (read access 00h). The second NOTE of section 5.1.2.1 would
	 * have the write go ahead with write access 00h; t4t.h follows the
	 * normative text: -ENOENT for every read access but 00h, write access
	 * 00h, three exchanges, nothing written. The model would take the write.
	 */
	for (uint32_t r = 1U; r <= 0xFFU; r++) {
		load_w(52, 50);
		tag.cc[13] = (uint8_t)r;
		tag.read_access_enforced = false;
		pristine = tag;
		fill_msg(3);
		zassert_equal(write_n(3), -ENOENT, "read access %02x", r);
		zassert_equal(tag.exchanges, 3U, "read access %02x", r);
		zassert_equal(tag.updates, 0U);
		zassert_true(same_file(&tag, &pristine));
	}
}

ZTEST(t4t_write, test_a_tag_of_mapping_3_is_not_written)
{
	/*
	 * T4TOP 3.0 Table 5 case 3 for a writer of mapping 2.x (t4t.h "Scope"):
	 * -ENOTSUP after the CC read, no UpdateBinary.
	 */
	static const uint8_t ts[] = {0x04, 0x06};

	for (size_t k = 0U; k < ARRAY_SIZE(ts); k++) {
		load_mapping_3(0x30, ts[k]);
		fill_msg(3);
		zassert_equal(write_n(3), -ENOTSUP, "T %02x", ts[k]);
		zassert_equal(tag.exchanges, 3U);
		zassert_equal(tag.updates, 0U);
		zassert_true(same_file(&tag, &pristine));
	}
}

ZTEST(t4t_write, test_room_exactly_enough_and_one_byte_short)
{
	static const uint16_t sizes[] = {5, 6, 50, 300, 1000};

	for (size_t k = 0U; k < ARRAY_SIZE(sizes); k++) {
		size_t room = sizes[k] - 2U;

		/* Section 5.5.7, update procedure item 1: up to maximum size - 2. */
		load_w(52, sizes[k]);
		t4t_tag_set_msg(&tag, NULL, 1U);
		pristine = tag;
		fill_msg(room + 1U);
		zassert_ok(write_n(room), "size %u", sizes[k]);
		check_holds(&tag, wbuf, room);

		/* One byte more: -ENOSPC, nothing sent after detection. */
		restore();
		zassert_equal(write_n(room + 1U), -ENOSPC, "size %u", sizes[k]);
		zassert_equal(tag.exchanges, 5U);
		zassert_true(same_file(&tag, &pristine));
	}
}

ZTEST(t4t_write, test_order_of_the_checks)
{
	/* Step 3 before step 4: write access FFh and too long: -EACCES. */
	load_w(52, 50);
	tag.cc[14] = 0xFF;
	fill_msg(60);
	zassert_equal(write_n(60), -EACCES);
	zassert_equal(tag.exchanges, 5U);

	/* Step 4 before step 5: too long and MLc 1: -ENOSPC. */
	load_w(1, 50);
	zassert_equal(write_n(49), -ENOSPC);

	/* Too long and unaddressable: -ENOSPC. */
	load_w(2, 0x8000);
	fill_msg(0x8000);
	zassert_equal(write_n(0x7FFF), -ENOSPC);

	/* Room, but MLc 1 or unaddressable: -ENOTSUP. */
	load_w(1, 0xFFFE);
	zassert_equal(write_n(32767), -ENOTSUP);
	load_w(255, 0xFFFE);
	zassert_equal(nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, big, 0xFFFCU), -ENOTSUP);
	/* And FFFDh bytes do not fit: -ENOSPC. */
	zassert_equal(nfcs_t4t_write_ndef(t4t_tag_exchange, &tag, big, 0xFFFDU), -ENOSPC);

	/* Detection first: read access and write access both bad: -ENOENT; version: -ENOTSUP. */
	load_w(52, 50);
	tag.cc[13] = 0xFF;
	tag.cc[14] = 0xFF;
	zassert_equal(write_n(3), -ENOENT);
	load_w(52, 50);
	tag.cc[2] = 0x30;
	tag.cc[14] = 0xFF;
	zassert_equal(write_n(60), -ENOTSUP);
	zassert_equal(tag.updates, 0U);
}

ZTEST(t4t_write, test_initialized_and_broken_nlen)
{
	/* RQ_T4T_NDA_063: INITIALIZED (NLEN 0000h) to READ/WRITE. t4t.h step 2: NLEN not judged. */
	load_w(52, 50);
	t4t_tag_set_nlen(&tag, 0U);
	fill_msg(10);
	zassert_ok(write_n(10));
	check_holds(&tag, wbuf, 10);

	/* NLEN above size - 2 fails detection: -EPROTO, unchanged. */
	load_w(52, 50);
	t4t_tag_set_nlen(&tag, 0xFFFF);
	pristine = tag;
	zassert_equal(write_n(10), -EPROTO);
	zassert_equal(tag.exchanges, 5U);
	zassert_true(same_file(&tag, &pristine));
}

/* The state the header allows after a failure: old, NLEN 0000h, or new. */
static void check_allowed(size_t carried, size_t count, size_t n)
{
	expect = pristine;
	apply_updates(&expect, wbuf, n, 15U, carried);
	zassert_true(same_file(&tag, &expect), "%zu of %zu updates carried out", carried, count);

	if (carried == 0U) {
		zassert_true(same_file(&tag, &pristine), "old message");
	} else if (carried < count) {
		zassert_equal(t4t_tag_nlen(&tag), 0U, "NLEN 0000h");
	} else {
		check_holds(&tag, wbuf, n);
	}
}

ZTEST(t4t_write, test_a_refusal_at_every_update)
{
	const size_t n = 50U;
	const size_t count = exp_update_count(n, 15U);

	fill_msg(n);
	load_w(15, 100);

	for (size_t k = 1U; k <= count; k++) {
		for (size_t s = 0U; s < bad_sw_count; s++) {
			restore();
			tag.fault = (struct t4t_fault){.at = k,
						       .on = T4T_ON_UPDATE,
						       .kind = T4T_FAULT_SW,
						       .sw = bad_sws[s]};
			/* t4t.h: -EACCES; after step a unchanged, after a later one NLEN 0000h. */
			zassert_equal(write_n(n), -EACCES, "update %zu SW %04x", k, bad_sws[s]);
			zassert_equal(tag.exchanges, DOC_DETECT_XFERS + k);
			check_allowed(k - 1U, count, n);
		}
	}
}

ZTEST(t4t_write, test_an_exchange_error_at_every_update)
{
	static const int errs[] = {-ETIMEDOUT, -EBADMSG, -EIO,      -ENOTCONN, -ECANCELED,
				   -EBUSY,     -EPROTO,  -EMSGSIZE, -EINVAL};
	const size_t n = 50U;
	const size_t count = exp_update_count(n, 15U);

	fill_msg(n);
	load_w(15, 100);

	for (size_t k = 1U; k <= count; k++) {
		for (size_t e = 0U; e < ARRAY_SIZE(errs); e++) {
			for (int perf = 0; perf <= 1; perf++) {
				restore();
				tag.fault = (struct t4t_fault){.at = k,
							       .on = T4T_ON_UPDATE,
							       .kind = T4T_FAULT_ERRNO,
							       .ret = errs[e],
							       .performed = (perf != 0)};
				/* t4t.h: unchanged, -EMSGSIZE and -EPROTO included. */
				zassert_equal(write_n(n), errs[e], "update %zu err %d perf %d", k,
					      errs[e], perf);
				zassert_equal(tag.exchanges, DOC_DETECT_XFERS + k);
				check_allowed(k - 1U + (size_t)perf, count, n);
			}
		}
	}
}

ZTEST(t4t_write, test_a_malformed_answer_at_every_update)
{
	static const struct {
		struct t4t_fault f;
		int want;
	} cases[] = {
		/* t4t.h: shorter than the SW or a partial byte: -EPROTO. */
		{{.kind = T4T_FAULT_NO_SW}, -EPROTO},
		{{.kind = T4T_FAULT_ONE_BYTE}, -EPROTO},
		{{.kind = T4T_FAULT_TOO_SHORT}, -EPROTO},
		{{.kind = T4T_FAULT_PARTIAL, .bits = 1}, -EPROTO},
		{{.kind = T4T_FAULT_PARTIAL, .bits = 4}, -EPROTO},
		{{.kind = T4T_FAULT_PARTIAL, .bits = 7}, -EPROTO},
		/* Longer than 2 bytes: past rx_cap 2, the exchange gives -EMSGSIZE, unchanged. */
		{{.kind = T4T_FAULT_TOO_LONG}, -EMSGSIZE},
	};
	const size_t n = 50U;
	const size_t count = exp_update_count(n, 15U);

	fill_msg(n);
	load_w(15, 100);

	for (size_t k = 1U; k <= count; k++) {
		for (size_t c = 0U; c < ARRAY_SIZE(cases); c++) {
			for (int perf = 0; perf <= 1; perf++) {
				restore();
				tag.fault = cases[c].f;
				tag.fault.at = k;
				tag.fault.on = T4T_ON_UPDATE;
				tag.fault.performed = (perf != 0);
				zassert_equal(write_n(n), cases[c].want, "update %zu case %zu", k,
					      c);
				zassert_equal(tag.exchanges, DOC_DETECT_XFERS + k);
				check_allowed(k - 1U + (size_t)perf, count, n);
			}
		}
	}
}

ZTEST(t4t_write, test_an_error_during_detection)
{
	fill_msg(10);
	load_w(15, 100);

	for (unsigned int step = 1U; step <= 5U; step++) {
		for (size_t e = 0U; e < xfer_err_count; e++) {
			restore();
			tag.fault = (struct t4t_fault){.at = step,
						       .on = T4T_ON_ANY,
						       .kind = T4T_FAULT_ERRNO,
						       .ret = xfer_errs[e].ret};
			/* t4t.h step 2: detection's errors are returned; the tag is unchanged. */
			zassert_equal(write_n(10), xfer_errs[e].want, "step %u err %d", step,
				      xfer_errs[e].ret);
			zassert_equal(tag.exchanges, step);
			zassert_equal(tag.updates, 0U);
			zassert_true(same_file(&tag, &pristine));
		}

		restore();
		tag.fault = (struct t4t_fault){
			.at = step, .on = T4T_ON_ANY, .kind = T4T_FAULT_SW, .sw = 0x6A82};
		zassert_equal(write_n(10), (step == 1U) ? -ENOENT : -EPROTO, "step %u", step);
		zassert_true(same_file(&tag, &pristine));
	}
}

ZTEST(t4t_write, test_every_tag_variant)
{
	for (size_t v = 0U; v < variant_count; v++) {
		load_w(15, 100);
		variants[v].apply(&tag);
		pristine = tag;
		fill_msg(50);
		zassert_ok(write_n(50), "variant %s", variants[v].name);
		check_write_cmds(&tag, wbuf, 50U, 15U);
		check_xfers(&tag);
		check_holds(&tag, wbuf, 50U);
		check_prefixes(&pristine, wbuf, 50U, 15U);
	}
}

ZTEST(t4t_write, test_rejects_bad_arguments)
{
	load_w(52, 50);
	spy_reset();
	fill_msg(3);

	/* t4t.h: -EINVAL, nothing sent. */
	zassert_equal(nfcs_t4t_write_ndef(NULL, &tag, wbuf, 3U), -EINVAL);
	zassert_equal(nfcs_t4t_write_ndef(spy_exchange, &tag, NULL, 3U), -EINVAL);
	zassert_equal(nfcs_t4t_write_ndef(spy_exchange, &tag, wbuf, 0U), -EINVAL);
	zassert_equal(spy_calls, 0U);
	zassert_true(same_file(&tag, &pristine));
}

ZTEST_SUITE(t4t_write, NULL, NULL, NULL, NULL, NULL);
