/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 5.1.1, 5.1.2.1,
 *          5.1.2.3, 5.2, 5.4, 5.4.1, 5.5.1, 5.5.6, Tables 4, 5, 8, 16, 17, 20, 29, 30,
 *          Appendices C, E.2;
 *          subsys/nfc_stack/tag/t4t.h
 */

/* nfcs_t4t_read_ndef(). */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "common.h"

#define UNTOUCHED 0xA5U
#define LEN_UNSET 0x5A5AU

static size_t len;

static int read_cap(size_t cap)
{
	memset(rbuf, UNTOUCHED, sizeof(rbuf));
	len = LEN_UNSET;

	return nfcs_t4t_read_ndef(t4t_tag_exchange, &tag, rbuf, cap, &len);
}

static void check_untouched(size_t from, size_t to)
{
	for (size_t k = from; k < to; k++) {
		zassert_equal(rbuf[k], UNTOUCHED, "byte %zu written", k);
	}
}

/* The message pieces after detection: READ 2 + k x p, Le MIN(p, n - k x p). t4t.h step 6. */
static void check_read_cmds(const struct t4t_tag *tg, size_t n, size_t p)
{
	size_t count = DIV_ROUND_UP(n, p);

	zassert_equal(tg->exchanges, DOC_DETECT_XFERS + count, "%u exchanges, n %zu p %zu",
		      tg->exchanges, n, p);
	check_detect_cmds(tg, 0U, tg->ndef_fid);

	for (size_t k = 0U; (k < count) && (DOC_DETECT_XFERS + k < T4T_TAG_LOG_MAX); k++) {
		const struct t4t_log_entry *e = &tg->log[DOC_DETECT_XFERS + k];
		uint16_t off = (uint16_t)(DOC_MSG_OFFSET + k * p);
		uint8_t le = (uint8_t)MIN(p, n - k * p);

		zassert_true(t4t_log_is_read(e, off, le),
			     "piece %zu: expected READ %04x %02x, got %02x %02x %02x %02x %02x", k,
			     off, le, e->tx[0], e->tx[1], e->tx[2], e->tx[3], e->tx[4]);
	}
}

/* Load a tag with MLe @p mle and an n-byte message, file exactly NLEN + n bytes. */
static void load_msg(uint16_t mle, size_t n)
{
	struct t4t_cc_spec s = spec_with(mle, 52, (uint16_t)MAX(n + 2U, 5U));

	load_tag(&s, n);
}

static void read_and_check(uint16_t mle, size_t n)
{
	size_t p = piece_of(mle);

	load_msg(mle, n);
	zassert_ok(read_cap(sizeof(rbuf)), "MLe %u n %zu", mle, n);
	zassert_equal(len, n);
	zassert_mem_equal(rbuf, &tag.ndef[2], n, "MLe %u n %zu", mle, n);
	check_untouched(n, n + 16U);
	check_read_cmds(&tag, n, p);
	check_xfers(&tag);
	/* t4t.h: bytes of the file past NLEN + 2 are never asked for. */
	zassert_equal(tag.ndef_read_end, n + 2U);
	zassert_equal(tag.reads_past_end, 0U);
	/* t4t.h: at most NFCS_T4T_READ_XFERS(n, MLe) exchanges. */
	zassert_true(tag.exchanges <= NFCS_T4T_READ_XFERS(n, mle));
}

ZTEST(t4t_read, test_appendix_c)
{
	t4t_tag_load_b(&tag);
	zassert_ok(read_cap(sizeof(rbuf)));

	/* t4t.h example: after detection 00 B0 00 02 03, answered D0 00 00 90 00. */
	zassert_equal(tag.exchanges, 6U);
	check_detect_cmds(&tag, 0U, 0xE104);
	zassert_true(t4t_log_is_read(&tag.log[5], 0x0002, 0x03));
	zassert_equal(tag.log[5].rx_len, 5U);
	zassert_equal(tag.log[5].sw, 0x9000);
	/* Table 30: D00000h. */
	zassert_equal(len, 3U);
	zassert_mem_equal(rbuf, ((uint8_t[]){0xD0, 0x00, 0x00}), 3);
	check_untouched(3U, 64U);
	check_xfers(&tag);
}

ZTEST(t4t_read, test_lengths_around_mle)
{
	static const uint16_t mles[] = {15, 16, 59, 254, 255, 256, 0xFFFF};

	for (size_t a = 0U; a < ARRAY_SIZE(mles); a++) {
		size_t p = piece_of(mles[a]);
		const size_t ns[] = {1U, p - 1U, p, p + 1U, 3U * p, 3U * p + 2U};

		for (size_t b = 0U; b < ARRAY_SIZE(ns); b++) {
			read_and_check(mles[a], ns[b]);
		}
	}
}

ZTEST(t4t_read, test_the_largest_messages)
{
	static const struct {
		uint16_t mle;
		size_t n;
	} cases[] = {
		/* t4t.h nfcs_t4t_pieces(): 32895 for p 255, 32775 for p 15. */
		{255, 32895},
		{256, 32895},
		{0xFFFF, 32895},
		{15, 32775},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		size_t p = piece_of(cases[k].mle);

		load_msg(cases[k].mle, cases[k].n);
		spy_reset();
		memset(rbuf, UNTOUCHED, sizeof(rbuf));
		len = LEN_UNSET;
		zassert_ok(nfcs_t4t_read_ndef(spy_exchange, &tag, rbuf, cases[k].n, &len));
		zassert_equal(len, cases[k].n);
		zassert_mem_equal(rbuf, &tag.ndef[2], cases[k].n);
		zassert_equal(spy_misfits, 0U, "t4t.h \"Exchanges\" broken");
		zassert_equal(spy_calls, DOC_DETECT_XFERS + DIV_ROUND_UP(cases[k].n, p));
		zassert_true(spy_calls <= NFCS_T4T_READ_XFERS(cases[k].n, cases[k].mle));
		/* More exchanges than the log holds: the spy checked each one. */
		check_read_cmds(&tag, cases[k].n, p);
		zassert_equal(tag.bad_cmds, 0U);
		zassert_equal(tag.reads_over_mle, 0U);
		zassert_equal(tag.ndef_read_end, cases[k].n + 2U);
	}

	/* The header's worst case, MLe 15 and n 32775: 2190 exchanges. */
	zassert_equal(spy_calls, 2190U);
}

ZTEST(t4t_read, test_a_message_past_offset_7fffh)
{
	static const struct {
		uint16_t mle;
		size_t n;
	} cases[] = {
		{255, 32896},
		{0xFFFF, 32896},
		{15, 32776},
		{16, 32769},
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		/* Table 17: offset up to 7FFFh. t4t.h step 4: -ENOTSUP, no message READ. */
		load_msg(cases[k].mle, cases[k].n);
		zassert_equal(read_cap(sizeof(rbuf)), -ENOTSUP, "MLe %u n %zu", cases[k].mle,
			      cases[k].n);
		zassert_equal(tag.exchanges, 5U);
		zassert_equal(len, LEN_UNSET, "t4t.h: *len only on 0 and -EMSGSIZE");
		check_untouched(0U, 64U);

		/* t4t.h: step 4 before step 5; a short buffer still gives -ENOTSUP. */
		restore();
		zassert_equal(read_cap(1U), -ENOTSUP);
		zassert_equal(len, LEN_UNSET);
	}
}

ZTEST(t4t_read, test_buffer_exactly_large_enough_and_one_byte_short)
{
	static const size_t ns[] = {1, 2, 58, 59, 60, 118, 200, 1000};

	for (size_t k = 0U; k < ARRAY_SIZE(ns); k++) {
		size_t n = ns[k];

		load_msg(59, n);
		zassert_ok(read_cap(n), "n %zu", n);
		zassert_equal(len, n);
		zassert_mem_equal(rbuf, &tag.ndef[2], n);
		check_untouched(n, n + 16U);

		if (n == 1U) {
			continue;
		}
		/* t4t.h step 5: -EMSGSIZE, *len = NLEN, no READ of the message, msg not written. */
		restore();
		zassert_equal(read_cap(n - 1U), -EMSGSIZE, "n %zu", n);
		zassert_equal(len, n);
		zassert_equal(tag.exchanges, 5U);
		check_untouched(0U, n + 16U);
		check_xfers(&tag);
	}
}

ZTEST(t4t_read, test_nlen_zero)
{
	/* Section 5.5.1 item 7, RQ_T4T_NDA_011; t4t.h step 3: -ENOENT after detection. */
	load_msg(59, 0U);
	zassert_equal(read_cap(sizeof(rbuf)), -ENOENT);
	zassert_equal(tag.exchanges, 5U);
	zassert_equal(len, LEN_UNSET);
	check_untouched(0U, 64U);
}

ZTEST(t4t_read, test_nlen_above_the_file_size)
{
	/* Section 5.5.1 item 7: NLEN > size - 2 is not a valid state; t4t.h: -EPROTO. */
	t4t_tag_load_b(&tag);
	t4t_tag_set_nlen(&tag, 49U);
	zassert_equal(read_cap(sizeof(rbuf)), -EPROTO);
	zassert_equal(tag.exchanges, 5U);
	zassert_equal(len, LEN_UNSET);
	check_untouched(0U, 64U);

	t4t_tag_set_nlen(&tag, 48U);
	t4t_tag_clear_log(&tag);
	zassert_ok(read_cap(sizeof(rbuf)));
	zassert_equal(len, 48U);
}

ZTEST(t4t_read, test_detection_codes_come_through)
{
	static const struct {
		size_t off;
		uint8_t v;
		int want;
	} cases[] = {
		{2, 0x10, -ENOTSUP}, /* Table 5 case 4 */
		{2, 0x30, -ENOTSUP}, /* Table 5 case 3 */
		{13, 0x80, -ENOENT}, /* RQ_T4T_NDA_052 item 2 */
		{13, 0xFF, -ENOENT}, /* section 5.1.2.1, RFU */
		{4, 0x00, -EPROTO},  /* MLe 0000h, Table 4 */
		{7, 0x05, -EPROTO},  /* section 5.1.2.1, T 04h */
	};

	for (size_t k = 0U; k < ARRAY_SIZE(cases); k++) {
		t4t_tag_load_b(&tag);
		tag.cc[cases[k].off] = cases[k].v;
		zassert_equal(read_cap(sizeof(rbuf)), cases[k].want, "case %zu", k);
		zassert_equal(len, LEN_UNSET);
		check_untouched(0U, 64U);
	}

	t4t_tag_load_b(&tag);
	tag.app_present = false;
	zassert_equal(read_cap(sizeof(rbuf)), -ENOENT);
	zassert_equal(len, LEN_UNSET);
}

ZTEST(t4t_read, test_cc_values_the_document_reserves)
{
	/*
	 * The same fields as nfcs_t4t_cc_parse()'s every-value tests, through
	 * nfcs_t4t_read_ndef(): t4t.h detection step 4 returns the parse's
	 * -EPROTO after the CC read, three exchanges, nothing written. A valid
	 * value reads the message of Table 30.
	 */
	for (size_t k = 0U; k < cc_edge_count; k++) {
		load_cc_edge(&cc_edges[k]);
		if (cc_edges[k].valid) {
			zassert_ok(read_cap(sizeof(rbuf)), "%s", cc_edges[k].what);
			zassert_equal(len, 3U, "%s", cc_edges[k].what);
			zassert_mem_equal(rbuf, ((uint8_t[]){0xD0, 0x00, 0x00}), 3);
			check_read_cmds(&tag, 3U, 59U);
		} else {
			zassert_equal(read_cap(sizeof(rbuf)), -EPROTO, "%s", cc_edges[k].what);
			zassert_equal(tag.exchanges, 3U, "%s", cc_edges[k].what);
			zassert_equal(len, LEN_UNSET, "%s", cc_edges[k].what);
			check_untouched(0U, 64U);
		}
		check_xfers(&tag);
	}
}

ZTEST(t4t_read, test_read_access_not_00h_every_value)
{
	/*
	 * T4TOP 3.0 section 5.5.1 item 6 and RQ_T4T_NDA_052 item 2: read access
	 * 00h before a read. t4t.h follows them, not the second NOTE of section
	 * 5.1.2.1: every other value is no NDEF data for this reader, -ENOENT,
	 * three exchanges, the NDEF file never selected. The model would serve
	 * the file.
	 */
	for (uint32_t r = 1U; r <= 0xFFU; r++) {
		t4t_tag_load_b(&tag);
		tag.cc[13] = (uint8_t)r;
		tag.read_access_enforced = false;
		zassert_equal(read_cap(sizeof(rbuf)), -ENOENT, "read access %02x", r);
		zassert_equal(tag.exchanges, 3U, "read access %02x", r);
		zassert_equal(len, LEN_UNSET);
		check_untouched(0U, 64U);
	}
}

ZTEST(t4t_read, test_a_tag_of_mapping_3_is_not_read)
{
	/*
	 * T4TOP 3.0 Table 5 case 3 for a reader of mapping 2.x (t4t.h "Scope"):
	 * -ENOTSUP after the CC read, nothing written to the buffer.
	 */
	static const uint8_t ts[] = {0x04, 0x06};

	for (size_t k = 0U; k < ARRAY_SIZE(ts); k++) {
		load_mapping_3(0x30, ts[k]);
		zassert_equal(read_cap(sizeof(rbuf)), -ENOTSUP, "T %02x", ts[k]);
		zassert_equal(tag.exchanges, 3U);
		zassert_equal(len, LEN_UNSET);
		check_untouched(0U, 64U);
	}
}

ZTEST(t4t_read, test_an_error_at_every_message_read)
{
	struct t4t_fault faults[48];
	size_t nf = 0U;
	const size_t n = 100U;
	const size_t p = 15U;
	const size_t pieces = DIV_ROUND_UP(n, p);

	for (size_t k = 0U; k < xfer_err_count; k++) {
		faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_ERRNO, .ret = xfer_errs[k].ret};
	}
	for (size_t k = 0U; k < bad_sw_count; k++) {
		faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_SW, .sw = bad_sws[k]};
	}
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_NO_SW};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_ONE_BYTE};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_PARTIAL, .bits = 1};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_PARTIAL, .bits = 7};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_TOO_LONG};
	faults[nf++] = (struct t4t_fault){.kind = T4T_FAULT_TOO_SHORT};

	load_msg(15, n);

	for (size_t j = 1U; j <= pieces; j++) {
		for (size_t k = 0U; k < nf; k++) {
			int want;

			switch (faults[k].kind) {
			case T4T_FAULT_ERRNO:
				/* t4t.h: -EMSGSIZE from a READ is -EPROTO; other errors unchanged.
				 */
				want = (faults[k].ret == -EMSGSIZE) ? -EPROTO : faults[k].ret;
				break;
			default:
				/* t4t.h: refused, no SW, partial byte, not Le bytes: -EPROTO. */
				want = -EPROTO;
				break;
			}

			restore();
			tag.fault = faults[k];
			/* Detection makes two ReadBinary commands; the message's start at 3. */
			tag.fault.at = 2U + j;
			tag.fault.on = T4T_ON_READ;
			zassert_equal(read_cap(sizeof(rbuf)), want, "piece %zu fault %zu", j, k);
			zassert_equal(tag.exchanges, DOC_DETECT_XFERS + j, "piece %zu fault %zu", j,
				      k);
			zassert_equal(len, LEN_UNSET, "t4t.h: *len written on 0, -EMSGSIZE only");
			/* t4t.h: an error in step 6 leaves the pieces read so far in msg. */
			zassert_mem_equal(rbuf, &tag.ndef[2], (j - 1U) * p, "piece %zu", j);
			/* Nothing beyond the message. */
			check_untouched(n, n + 32U);
		}
	}
}

ZTEST(t4t_read, test_every_tag_variant)
{
	for (size_t v = 0U; v < variant_count; v++) {
		load_msg(15, 100U);
		variants[v].apply(&tag);
		zassert_ok(read_cap(sizeof(rbuf)), "variant %s", variants[v].name);
		zassert_equal(len, 100U);
		zassert_mem_equal(rbuf, &tag.ndef[2], 100U, "variant %s", variants[v].name);
		check_read_cmds(&tag, 100U, 15U);
		check_xfers(&tag);
	}
}

ZTEST(t4t_read, test_a_file_larger_than_the_message)
{
	/* t4t.h: bytes past NLEN + 2 are never asked for, whatever the file holds. */
	struct t4t_cc_spec s = spec_with(59, 52, 0x1000);

	load_tag(&s, 70U);
	zassert_ok(read_cap(sizeof(rbuf)));
	zassert_equal(len, 70U);
	zassert_equal(tag.ndef_read_end, 72U);
	check_read_cmds(&tag, 70U, 59U);
	check_untouched(70U, 200U);
}

ZTEST(t4t_read, test_rejects_bad_arguments)
{
	t4t_tag_load_b(&tag);
	spy_reset();
	len = LEN_UNSET;

	/* t4t.h: -EINVAL, nothing sent, *len not written. */
	zassert_equal(nfcs_t4t_read_ndef(NULL, &tag, rbuf, sizeof(rbuf), &len), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef(spy_exchange, &tag, NULL, sizeof(rbuf), &len), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef(spy_exchange, &tag, rbuf, sizeof(rbuf), NULL), -EINVAL);
	zassert_equal(nfcs_t4t_read_ndef(spy_exchange, &tag, rbuf, 0U, &len), -EINVAL);
	zassert_equal(spy_calls, 0U);
	zassert_equal(len, LEN_UNSET);
}

ZTEST_SUITE(t4t_read, NULL, NULL, NULL, NULL, NULL);
