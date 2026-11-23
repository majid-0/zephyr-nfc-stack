/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 4.2.1, 4.2.2, 5.1,
 *          5.1.2.1, 5.5.1 to 5.5.7, Tables 4, 8, 10 to 17, 20 to 25, 28 to 30, Appendices C, E;
 *          subsys/nfc_stack/tag/t4t.h (the contract under test)
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include "common.h"

struct t4t_tag tag;
struct t4t_tag pristine;
struct t4t_tag replay;

uint8_t rbuf[TEST_BUF_MAX];
uint8_t wbuf[TEST_BUF_MAX];

unsigned int spy_calls;
unsigned int spy_misfits;
void *spy_ctx;

/* Exchange errors of xfer.h and what t4t.h "Exchanges" makes of them for a select or ReadBinary. */
const struct xfer_err xfer_errs[] = {
	{-ETIMEDOUT, -ETIMEDOUT}, {-EBADMSG, -EBADMSG},     {-EIO, -EIO},
	{-ENOTCONN, -ENOTCONN},   {-ECANCELED, -ECANCELED}, {-EBUSY, -EBUSY},
	{-EPROTO, -EPROTO},       {-EMSGSIZE, -EPROTO},     {-EINVAL, -EINVAL},
};
const size_t xfer_err_count = ARRAY_SIZE(xfer_errs);

/*
 * Status words other than 9000h: 6A82h (T4TOP Tables 12, 15, 23) and values
 * chosen by the tests around 9000h; T4TOP names only 9000h as success.
 */
const uint16_t bad_sws[] = {0x6A82U, 0x0000U, 0x9001U, 0x9100U, 0x8000U, 0x0090U,
			    0x6F00U, 0x6282U, 0xFFFFU, 0x90FFU, 0x1234U};
const size_t bad_sw_count = ARRAY_SIZE(bad_sws);

/*
 * CC values at the edges of what T4TOP Table 4 (CCLEN) and section 5.1.2.1
 * (file identifier, maximum NDEF file size) allow, each a two-byte field at
 * its Table 4 offset.
 */
const struct cc_case cc_edges[] = {
	/* Table 4: CCLEN 000Fh to FFFEh; FFFFh is RFU. */
	{0, 0xFFFF, false, "CCLEN FFFFh"},
	{0, 0xFFFE, true, "CCLEN FFFEh"},
	/* Section 5.1.2.1: 0000h, E102h, E103h, 3F00h, 3FFFh reserved, FFFFh RFU. */
	{9, 0x0000, false, "fid 0000h"},
	{9, 0xE102, false, "fid E102h"},
	{9, 0xE103, false, "fid E103h"},
	{9, 0x3F00, false, "fid 3F00h"},
	{9, 0x3FFF, false, "fid 3FFFh"},
	{9, 0xFFFF, false, "fid FFFFh"},
	/* Their neighbours are valid identifiers. */
	{9, 0x0001, true, "fid 0001h"},
	{9, 0xE101, true, "fid E101h"},
	{9, 0xE104, true, "fid E104h"},
	{9, 0x3EFF, true, "fid 3EFFh"},
	{9, 0x3F01, true, "fid 3F01h"},
	{9, 0x3FFE, true, "fid 3FFEh"},
	{9, 0x4000, true, "fid 4000h"},
	{9, 0xFFFE, true, "fid FFFEh"},
	/* Section 5.1.2.1: maximum NDEF file size 0005h to FFFEh; 0000h to 0004h, FFFFh RFU. */
	{11, 0xFFFF, false, "size FFFFh"},
	{11, 0x0004, false, "size 0004h"},
	{11, 0x0000, false, "size 0000h"},
	{11, 0xFFFE, true, "size FFFEh"},
	{11, 0x0005, true, "size 0005h"},
};
const size_t cc_edge_count = ARRAY_SIZE(cc_edges);

void load_cc_edge(const struct cc_case *c)
{
	/* Appendix C (Table 29, Table 30: NLEN 0003h, D0 00 00) with one field replaced. */
	t4t_tag_load_b(&tag);
	sys_put_be16(c->v, &tag.cc[c->off]);
	if (c->off == 9U) {
		tag.ndef_fid = c->v;
	}
	pristine = tag;
}

void load_mapping_3(uint8_t version, uint8_t t)
{
	/*
	 * L 08h, file identifier E104h, maximum NDEF file size 00010000h (4
	 * bytes; 0000FFFFh to FFFFFFFEh is valid), read and write access 00h.
	 * T4TOP section 5.1.2.3.
	 */
	static const uint8_t tlv_rest[] = {0x08, 0xE1, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00};

	t4t_tag_load_b(&tag);
	/* CCLEN 0011h, the least for mapping 3.0 (section 5.5.4 item 3). */
	sys_put_be16(0x0011U, &tag.cc[0]);
	tag.cc[2] = version;
	/* The Extended NDEF File Control TLV at 0007h (RQ_T4T_NDA_002_1). */
	tag.cc[7] = t;
	memcpy(&tag.cc[8], tlv_rest, sizeof(tlv_rest));
	tag.cc_size = 17U;
	pristine = tag;
}

uint8_t msg_pattern(size_t i)
{
	return (uint8_t)(0x3CU ^ (i * 0x47U) ^ (i >> 9));
}

struct t4t_cc_spec spec_with(uint16_t mle, uint16_t mlc, uint16_t max_size)
{
	struct t4t_cc_spec s = t4t_spec_b;

	s.mle = mle;
	s.mlc = mlc;
	s.max_size = max_size;

	return s;
}

void load_tag(const struct t4t_cc_spec *spec, size_t n)
{
	t4t_tag_load(&tag, spec, 0U);
	t4t_tag_set_msg(&tag, NULL, n);
	pristine = tag;
}

void restore(void)
{
	tag = pristine;
	t4t_tag_clear_log(&tag);
}

size_t piece_of(uint16_t ml)
{
	return MIN((size_t)ml, (size_t)DOC_PIECE_MAX);
}

/* The rx_cap t4t.h "Exchanges" gives a command, or 0 for a command the layer never sends. */
static size_t want_rx_cap(const uint8_t *tx, size_t tx_len)
{
	if (tx_len < 5U) {
		return 0U;
	}

	switch (tx[1]) {
	case 0xA4:
		return TEST_SELECT_RX_CAP;
	case 0xB0:
		/* rx_cap le + NFCS_T4T_SW_LEN; the SW is 2 bytes (T4TOP section 4.2.2). */
		return (size_t)tx[4] + 2U;
	case 0xD6:
		return 2U;
	default:
		return 0U;
	}
}

void check_xfers(const struct t4t_tag *tg)
{
	zassert_true(tg->exchanges <= T4T_TAG_LOG_MAX, "more exchanges than the log holds");
	zassert_equal(tg->bad_cmds, 0U, "a command T4TOP does not define");
	/* t4t.h "Memory": a command and its answer are in two different buffers. */
	zassert_equal(tg->buf_overlaps, 0U, "an answer buffer over its command");
	zassert_equal(tg->selects_v1, 0U, "t4t.h: the 1.0 select is never sent");
	zassert_equal(tg->reads_le0, 0U, "Le 00h (256 bytes, T4TOP 4.2.1)");
	zassert_equal(tg->reads_over_mle, 0U, "a ReadBinary above MLe (T4TOP Table 17)");
	zassert_equal(tg->updates_over_mlc, 0U, "an UpdateBinary above MLc (T4TOP Table 4)");

	for (unsigned int k = 0U; k < tg->exchanges; k++) {
		const struct t4t_log_entry *e = &tg->log[k];

		zassert_equal(e->flags, 0U, "exchange %u: flags %x", k, e->flags);
		zassert_true(K_TIMEOUT_EQ(e->timeout, K_MSEC(TEST_XFER_TIMEOUT_MS)),
			     "exchange %u: timeout", k);
		zassert_false(e->rx_null, "exchange %u: no answer buffer", k);
		zassert_true(e->tx_len >= 5U, "exchange %u: %zu command bytes", k, e->tx_len);
		zassert_equal(e->rx_cap, want_rx_cap(e->tx, e->tx_len),
			      "exchange %u (INS %02x): rx_cap %zu", k, e->tx[1], e->rx_cap);
		/* CLA 00h. T4TOP RQ_T4T_CSE_004. */
		zassert_equal(e->tx[0], 0x00U, "exchange %u: CLA %02x", k, e->tx[0]);
	}
}

void check_detect_cmds(const struct t4t_tag *tg, unsigned int first, uint16_t fid)
{
	zassert_true(tg->exchanges >= first + DOC_DETECT_XFERS, "%u exchanges", tg->exchanges);
	/*
	 * T4TOP Appendix E.1, Tables 10, 13, 16, 21; section 5.5.1, with items 1
	 * and 2 of section 5.5.4 in one ReadBinary of 15 bytes (t4t.h).
	 */
	zassert_true(t4t_log_is_select_app(&tg->log[first]), "exchange %u: not SELECT APP", first);
	zassert_true(t4t_log_is_select_file(&tg->log[first + 1U], 0xE103U),
		     "exchange %u: not SELECT E103h", first + 1U);
	zassert_true(t4t_log_is_read(&tg->log[first + 2U], 0x0000U, 0x0FU),
		     "exchange %u: not READ 0000h 0Fh", first + 2U);
	zassert_true(t4t_log_is_select_file(&tg->log[first + 3U], fid),
		     "exchange %u: not SELECT %04x", first + 3U, fid);
	/* T4TOP section 5.5.6, read procedure item 1: NLEN, 2 bytes at offset 0. */
	zassert_true(t4t_log_is_read(&tg->log[first + 4U], 0x0000U, 0x02U),
		     "exchange %u: not READ 0000h 02h", first + 4U);
}

void spy_reset(void)
{
	spy_calls = 0U;
	spy_misfits = 0U;
	spy_ctx = NULL;
}

int spy_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	spy_calls++;
	spy_ctx = ctx;

	if ((xfer->flags != 0U) || !K_TIMEOUT_EQ(xfer->timeout, K_MSEC(TEST_XFER_TIMEOUT_MS)) ||
	    (xfer->rx == NULL) || (xfer->tx == NULL) ||
	    (xfer->rx_cap != want_rx_cap(xfer->tx, xfer->tx_len))) {
		spy_misfits++;
	}

	return t4t_tag_exchange(ctx, xfer);
}

size_t exp_update_count(size_t n, size_t p)
{
	return 2U + DIV_ROUND_UP(n, p);
}

struct exp_update exp_update_at(const uint8_t *msg, size_t n, size_t p, size_t idx, uint8_t nlen[2])
{
	struct exp_update u;
	size_t last = exp_update_count(n, p) - 1U;

	if (idx == 0U) {
		/* Section 5.5.7, update procedure item 2; t4t.h step a: 00 D6 00 00 02 00 00. */
		nlen[0] = 0x00U;
		nlen[1] = 0x00U;
		u.offset = 0x0000U;
		u.len = 2U;
		u.data = nlen;
	} else if (idx == last) {
		/* Section 5.5.7 item 4; t4t.h step c: NLEN most significant byte first. */
		sys_put_be16((uint16_t)n, nlen);
		u.offset = 0x0000U;
		u.len = 2U;
		u.data = nlen;
	} else {
		/* Section 5.5.7 item 3; t4t.h "Terms": piece k at offset 2 + k x p. */
		size_t k = idx - 1U;

		u.offset = (uint16_t)(DOC_MSG_OFFSET + k * p);
		u.len = MIN(p, n - k * p);
		u.data = &msg[k * p];
	}

	return u;
}

void check_write_cmds(const struct t4t_tag *tg, const uint8_t *msg, size_t n, size_t p)
{
	size_t count = exp_update_count(n, p);
	size_t w = 0U;
	uint8_t nlen[2];

	zassert_equal(tg->updates, count, "%u UpdateBinary commands, expected %zu", tg->updates,
		      count);
	zassert_equal(tg->exchanges, DOC_DETECT_XFERS + count, "%u exchanges", tg->exchanges);

	for (unsigned int k = DOC_DETECT_XFERS; k < MIN(tg->exchanges, T4T_TAG_LOG_MAX); k++) {
		const struct t4t_log_entry *e = &tg->log[k];
		struct exp_update u = exp_update_at(msg, n, p, w, nlen);

		zassert_true(t4t_log_is_update(e, u.offset, u.data, u.len),
			     "exchange %u: UpdateBinary %zu, expected offset %04x Lc %zu (got %zu "
			     "bytes, %02x %02x %02x %02x %02x)",
			     k, w, u.offset, u.len, e->tx_len, e->tx[0], e->tx[1], e->tx[2],
			     e->tx[3], e->tx[4]);
		w++;
	}
}

void apply_updates(struct t4t_tag *tg, const uint8_t *msg, size_t n, size_t p, size_t k)
{
	uint8_t nlen[2];

	for (size_t j = 0U; j < k; j++) {
		struct exp_update u = exp_update_at(msg, n, p, j, nlen);

		zassert_equal(t4t_tag_apply_update(tg, u.offset, u.data, u.len), T4T_TAG_SW_OK,
			      "update %zu refused", j);
	}
}

void check_prefixes(const struct t4t_tag *before, const uint8_t *msg, size_t n, size_t p)
{
	size_t count = exp_update_count(n, p);
	struct nfcs_t4t_tag info;
	size_t len;
	int ret;

	replay = *before;
	t4t_tag_clear_log(&replay);

	for (size_t k = 1U; k <= count; k++) {
		uint8_t nlen[2];
		struct exp_update u = exp_update_at(msg, n, p, k - 1U, nlen);

		zassert_equal(t4t_tag_apply_update(&replay, u.offset, u.data, u.len),
			      T4T_TAG_SW_OK);
		t4t_tag_clear_log(&replay);

		ret = nfcs_t4t_detect(t4t_tag_exchange, &replay, &info);
		zassert_ok(ret, "prefix %zu: detect %d", k, ret);

		len = 0x5A5AU;
		if (k < count) {
			/* t4t.h: NLEN cleared first and set last; section 5.5.1 item 7. */
			zassert_equal(info.nlen, 0U, "prefix %zu of %zu: NLEN %u", k, count,
				      info.nlen);
			t4t_tag_clear_log(&replay);
			zassert_equal(nfcs_t4t_read_ndef(t4t_tag_exchange, &replay, rbuf,
							 sizeof(rbuf), &len),
				      -ENOENT, "prefix %zu", k);
			zassert_equal(len, 0x5A5AU);
		} else {
			zassert_equal(info.nlen, n, "last prefix: NLEN %u", info.nlen);
			t4t_tag_clear_log(&replay);
			zassert_ok(nfcs_t4t_read_ndef(t4t_tag_exchange, &replay, rbuf, sizeof(rbuf),
						      &len));
			zassert_equal(len, n);
			zassert_mem_equal(rbuf, msg, n);
		}
	}
}

bool same_file(const struct t4t_tag *a, const struct t4t_tag *b)
{
	return (a->ndef_size == b->ndef_size) && (memcmp(a->ndef, b->ndef, a->ndef_size) == 0);
}

static void v_default(struct t4t_tag *tg)
{
	ARG_UNUSED(tg);
}

static void v_keep(struct t4t_tag *tg)
{
	tg->app_select_keeps_file = true;
}

static void v_clear(struct t4t_tag *tg)
{
	tg->failed_select_clears = true;
}

static void v_no_app(struct t4t_tag *tg)
{
	tg->file_select_without_app = true;
}

static void v_p2_0c(struct t4t_tag *tg)
{
	tg->p2_cc = T4T_P2_ONLY_0C;
	tg->p2_ndef = T4T_P2_ONLY_0C;
}

static void v_fci_1(struct t4t_tag *tg)
{
	tg->fci_len = 1U;
}

static void v_fci_256(struct t4t_tag *tg)
{
	/* The most rx_cap 258 holds besides the SW (t4t.h NFCS_T4T_SELECT_RX_CAP). */
	tg->fci_len = 256U;
}

static void v_file_fci(struct t4t_tag *tg)
{
	tg->file_fci_len = 4U;
}

static void v_past_refuse(struct t4t_tag *tg)
{
	tg->read_past_end = T4T_READ_PAST_REFUSE;
}

static void v_past_fill(struct t4t_tag *tg)
{
	tg->read_past_end = T4T_READ_PAST_FILL;
	tg->fill = 0xFEU;
}

static void v_mle_clip(struct t4t_tag *tg)
{
	tg->read_over_mle = T4T_READ_MLE_CLIP;
}

static void v_mle_refuse(struct t4t_tag *tg)
{
	tg->read_over_mle = T4T_READ_MLE_REFUSE;
}

static void v_le0(struct t4t_tag *tg)
{
	tg->read_le0 = T4T_READ_LE0_256;
}

static void v_write_clip(struct t4t_tag *tg)
{
	tg->write_past_end = T4T_WRITE_PAST_CLIP;
}

static void v_mlc_refuse(struct t4t_tag *tg)
{
	tg->write_over_mlc_refused = true;
}

static void v_all(struct t4t_tag *tg)
{
	v_keep(tg);
	v_clear(tg);
	v_no_app(tg);
	v_p2_0c(tg);
	v_fci_256(tg);
	v_file_fci(tg);
	v_past_refuse(tg);
	v_mle_refuse(tg);
	v_mlc_refuse(tg);
}

const struct variant variants[] = {
	{"default", v_default},
	{"app select keeps the file selection", v_keep},
	{"a failed select clears the selection", v_clear},
	{"file selects without an application", v_no_app},
	{"P2 0Ch only", v_p2_0c},
	{"1 byte of FCI", v_fci_1},
	{"256 bytes of FCI", v_fci_256},
	{"file selects with FCI", v_file_fci},
	{"ReadBinary past the end refused", v_past_refuse},
	{"ReadBinary past the end filled", v_past_fill},
	{"Le above MLe clipped", v_mle_clip},
	{"Le above MLe refused", v_mle_refuse},
	{"Le 00h served", v_le0},
	{"UpdateBinary past the end clipped", v_write_clip},
	{"Lc above MLc refused", v_mlc_refuse},
	{"all of the strict ones", v_all},
};
const size_t variant_count = ARRAY_SIZE(variants);
