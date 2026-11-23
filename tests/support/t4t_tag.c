/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) sections 2, 4.2, 4.2.1,
 *          4.2.2, 5.1, 5.1.2.1, 5.2, 5.5.2 to 5.5.7, Tables 2 to 4, 8, 10 to 17, 20 to 25, 28 to
 *          30 and Appendices B, C, E and F
 */

/* The Type 4 tag model; the assumptions are listed in t4t_tag.h. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "t4t_tag.h"

/* D2760000850101h, mapping 2.0. T4TOP Table 10. */
const uint8_t t4t_tag_name_v2[T4T_TAG_NAME_LEN] = {0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01};

/* D2760000850100h, mapping 1.0. T4TOP Appendix F. */
const uint8_t t4t_tag_name_v1[T4T_TAG_NAME_LEN] = {0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x00};

/* T4TOP Table 29: CCLEN 000Fh, version 20h, MLe 003Bh, MLc 0034h, TLV 04h 06h E104h 0032h 00h 00h.
 */
const struct t4t_cc_spec t4t_spec_b = {
	.cclen = 0x000FU,
	.version = 0x20U,
	.mle = 0x003BU,
	.mlc = 0x0034U,
	.t = 0x04U,
	.l = 0x06U,
	.fid = 0xE104U,
	.max_size = 0x0032U,
	.read_access = 0x00U,
	.write_access = 0x00U,
};

/* Bytes of CLA INS P1 P2 Lc, the header of every command with data. T4TOP Table 2. */
#define HDR_LEN 5U

/* Bytes of the SW. T4TOP Table 3, section 4.2.2. */
#define SW_LEN 2U

/* CC offsets of MLe, MLc, maximum NDEF file size, read and write access. T4TOP Table 4, s5.1.2.1.
 */
#define CC_MLE   3U
#define CC_MLC   5U
#define CC_SIZE  11U
#define CC_READ  13U
#define CC_WRITE 14U

/* Offsets 0000h to 7FFFh: bit 15 is never set. T4TOP Tables 17, 25. */
#define OFFSET_BIT15 0x8000U

/* A short Le of 00h asks for 256 bytes (section 4.2.1); served so with T4T_READ_LE0_256. */
#define LE0_BYTES 256U

uint8_t t4t_pattern(uint32_t i)
{
	/* Any sequence will do; this one has no run of equal bytes. */
	return (uint8_t)(0xA5U ^ (i * 0x3BU) ^ (i >> 8));
}

void t4t_tag_clear_log(struct t4t_tag *tag)
{
	tag->exchanges = 0U;
	tag->selects = 0U;
	tag->selects_v1 = 0U;
	tag->reads = 0U;
	tag->updates = 0U;
	tag->bad_cmds = 0U;
	tag->buf_overlaps = 0U;
	tag->updates_done = 0U;
	tag->reads_le0 = 0U;
	tag->reads_over_mle = 0U;
	tag->reads_past_end = 0U;
	tag->updates_over_mlc = 0U;
	tag->updates_past_end = 0U;
	tag->ndef_read_end = 0U;
	tag->app_selected = false;
	tag->sel = T4T_SEL_NONE;
	memset(&tag->fault, 0, sizeof(tag->fault));
	memset(tag->log, 0, sizeof(tag->log));
}

void t4t_tag_init(struct t4t_tag *tag)
{
	memset(tag, 0, sizeof(*tag));

	tag->app_present = true;
	tag->cc_present = true;
	tag->ndef_present = true;
	tag->cc_size = 15U;
	tag->ndef_fid = 0xE104U;
	tag->ndef_size = 0U;
	for (uint32_t i = 0U; i < T4T_TAG_FILE_MAX; i++) {
		tag->ndef[i] = t4t_pattern(i);
	}

	tag->p2_cc = T4T_P2_BOTH;
	tag->p2_ndef = T4T_P2_BOTH;
	tag->cc_readable = true;
	tag->read_access_enforced = true;
	tag->write_access_enforced = true;
	tag->read_past_end = T4T_READ_PAST_SHORT;
	tag->read_over_mle = T4T_READ_MLE_SERVE;
	tag->read_le0 = T4T_READ_LE0_REFUSE;
	tag->write_past_end = T4T_WRITE_PAST_REFUSE;

	tag->sw_not_found = T4T_TAG_SW_NOT_FOUND;
	tag->sw_no_file = T4T_TAG_SW_NO_FILE;
	tag->sw_read_past = T4T_TAG_SW_READ_PAST;
	tag->sw_read_mle = T4T_TAG_SW_READ_MLE;
	tag->sw_read_le0 = T4T_TAG_SW_READ_LE0;
	tag->sw_write_denied = T4T_TAG_SW_WRITE_DENIED;
	tag->sw_write_past = T4T_TAG_SW_WRITE_PAST;
	tag->sw_write_mlc = T4T_TAG_SW_WRITE_MLC;
	tag->sw_p2 = T4T_TAG_SW_P2;
	tag->sw_bad_cmd = T4T_TAG_SW_BAD_CMD;
	tag->sw_cc_write = T4T_TAG_SW_CC_WRITE;
	tag->sw_cc_read = T4T_TAG_SW_CC_READ;
	tag->sw_read_denied = T4T_TAG_SW_READ_DENIED;
}

void t4t_cc_bytes(const struct t4t_cc_spec *spec, uint8_t out[15])
{
	/* T4TOP Table 4 and section 5.1.2.1; most significant byte first, section 2. */
	sys_put_be16(spec->cclen, &out[0]);
	out[2] = spec->version;
	sys_put_be16(spec->mle, &out[3]);
	sys_put_be16(spec->mlc, &out[5]);
	out[7] = spec->t;
	out[8] = spec->l;
	sys_put_be16(spec->fid, &out[9]);
	sys_put_be16(spec->max_size, &out[11]);
	out[13] = spec->read_access;
	out[14] = spec->write_access;
}

void t4t_tag_load(struct t4t_tag *tag, const struct t4t_cc_spec *spec, size_t file_size)
{
	t4t_tag_init(tag);
	t4t_cc_bytes(spec, tag->cc);
	tag->cc_size = 15U;
	tag->ndef_fid = spec->fid;
	tag->ndef_size = MIN((file_size != 0U) ? file_size : spec->max_size, T4T_TAG_FILE_MAX);
	t4t_tag_set_nlen(tag, 0U);
}

void t4t_tag_load_b(struct t4t_tag *tag)
{
	/* T4TOP Table 30: NLEN 0003h, the empty NDEF message D00000h (Appendix B). */
	static const uint8_t msg[] = {0xD0, 0x00, 0x00};

	t4t_tag_load(tag, &t4t_spec_b, 0U);
	t4t_tag_set_msg(tag, msg, sizeof(msg));
}

void t4t_tag_cc_append(struct t4t_tag *tag, const uint8_t *b, size_t n)
{
	for (size_t k = 0U; (k < n) && (tag->cc_size < T4T_TAG_CC_MAX); k++) {
		tag->cc[tag->cc_size++] = b[k];
	}
}

void t4t_tag_set_nlen(struct t4t_tag *tag, uint16_t nlen)
{
	/* NLEN at offset 0, most significant byte first. T4TOP Table 8, section 2. */
	sys_put_be16(nlen, tag->ndef);
}

void t4t_tag_set_msg(struct t4t_tag *tag, const uint8_t *msg, size_t n)
{
	t4t_tag_set_nlen(tag, (uint16_t)n);
	for (size_t k = 0U; (k < n) && (2U + k < T4T_TAG_FILE_MAX); k++) {
		tag->ndef[2U + k] = (msg != NULL) ? msg[k] : t4t_pattern(1000U + (uint32_t)k);
	}
}

uint16_t t4t_tag_nlen(const struct t4t_tag *tag)
{
	return sys_get_be16(tag->ndef);
}

uint16_t t4t_tag_mle(const struct t4t_tag *tag)
{
	return sys_get_be16(&tag->cc[CC_MLE]);
}

uint16_t t4t_tag_mlc(const struct t4t_tag *tag)
{
	return sys_get_be16(&tag->cc[CC_MLC]);
}

uint16_t t4t_tag_max_size(const struct t4t_tag *tag)
{
	return sys_get_be16(&tag->cc[CC_SIZE]);
}

/* An answer under construction: data bytes, then the SW. */
struct answer {
	uint8_t b[T4T_TAG_RX_MAX];
	size_t data;
	uint16_t sw;
};

static void answer_sw(struct answer *a, uint16_t sw)
{
	a->data = 0U;
	a->sw = sw;
}

static enum t4t_cmd_kind classify(const struct nfcs_xfer *xfer)
{
	const uint8_t *tx = xfer->tx;
	size_t n = xfer->tx_len;

	if ((n < 4U) || (tx[0] != T4T_TAG_CLA)) {
		return T4T_CMD_BAD;
	}

	switch (tx[1]) {
	case T4T_TAG_INS_SELECT:
		if (n < HDR_LEN + 1U) {
			return T4T_CMD_BAD;
		}
		if ((tx[2] == T4T_TAG_P1_NAME) && (tx[3] == T4T_TAG_P2_APP) && (tx[4] != 0U) &&
		    ((n == HDR_LEN + tx[4]) || (n == HDR_LEN + tx[4] + 1U))) {
			/* Table 10: Lc, the name, and Le; a name select without Le is taken too. */
			if (tx[4] != T4T_TAG_NAME_LEN) {
				return T4T_CMD_SELECT_OTHER_NAME;
			}
			if (memcmp(&tx[HDR_LEN], t4t_tag_name_v2, T4T_TAG_NAME_LEN) == 0) {
				return T4T_CMD_SELECT_APP;
			}
			if (memcmp(&tx[HDR_LEN], t4t_tag_name_v1, T4T_TAG_NAME_LEN) == 0) {
				return T4T_CMD_SELECT_V1;
			}
			return T4T_CMD_SELECT_OTHER_NAME;
		}
		/* Tables 13, 21: Lc 02h, the identifier, no Le (RQ_T4T_NDA_038, _049). */
		if ((tx[2] == T4T_TAG_P1_FID) && (tx[4] == 2U) && (n == HDR_LEN + 2U)) {
			return T4T_CMD_SELECT_FILE;
		}
		return T4T_CMD_BAD;
	case T4T_TAG_INS_READ:
		/* Table 16: CLA INS P1 P2 Le, no Lc and no data (RQ_T4T_NDA_043, _044). */
		if ((n != HDR_LEN) || ((tx[2] & (OFFSET_BIT15 >> 8)) != 0U)) {
			return T4T_CMD_BAD;
		}
		return T4T_CMD_READ;
	case T4T_TAG_INS_UPDATE:
		/* Tables 24, 25: a short Lc 01h to FFh, Lc data bytes, no Le (RQ_T4T_NDA_060). */
		if ((n < HDR_LEN + 1U) || (tx[4] == 0U) || (n != HDR_LEN + tx[4]) ||
		    ((tx[2] & (OFFSET_BIT15 >> 8)) != 0U)) {
			return T4T_CMD_BAD;
		}
		return T4T_CMD_UPDATE;
	default:
		return T4T_CMD_BAD;
	}
}

static void fail_select(struct t4t_tag *tag, bool commit)
{
	/* Assumption 2. */
	if (commit && tag->failed_select_clears) {
		tag->app_selected = false;
		tag->sel = T4T_SEL_NONE;
	}
}

static void fci(struct answer *a, size_t len)
{
	a->data = MIN(len, sizeof(a->b) - SW_LEN);
	for (size_t k = 0U; k < a->data; k++) {
		a->b[k] = t4t_pattern(0x4000U + (uint32_t)k);
	}
}

static void do_select_name(struct t4t_tag *tag, enum t4t_cmd_kind kind, struct answer *a,
			   bool commit)
{
	if (kind == T4T_CMD_SELECT_V1) {
		tag->selects_v1++;
		if (tag->app_v1) {
			/* The 1.0 application is not modelled beyond its select. */
			if (commit) {
				tag->app_selected = false;
				tag->sel = T4T_SEL_NONE;
			}
			answer_sw(a, T4T_TAG_SW_OK);
			return;
		}
	}

	if ((kind != T4T_CMD_SELECT_APP) || !tag->app_present) {
		/* Table 12: 6A82h, no data. */
		fail_select(tag, commit);
		answer_sw(a, tag->sw_not_found);
		return;
	}

	if (commit) {
		tag->app_selected = true;
		if (!tag->app_select_keeps_file) {
			tag->sel = T4T_SEL_NONE;
		}
	}
	/* Table 12: file control information may come before 9000h (assumption 4). */
	fci(a, tag->fci_len);
	a->sw = T4T_TAG_SW_OK;
}

static bool p2_ok(enum t4t_p2 mode, uint8_t p2)
{
	switch (mode) {
	case T4T_P2_ONLY_0C:
		return p2 == T4T_TAG_P2_0C;
	case T4T_P2_ONLY_00:
		return p2 == T4T_TAG_P2_00;
	case T4T_P2_BOTH:
	default:
		return (p2 == T4T_TAG_P2_0C) || (p2 == T4T_TAG_P2_00);
	}
}

static void do_select_file(struct t4t_tag *tag, const uint8_t *tx, struct answer *a, bool commit)
{
	uint16_t fid = sys_get_be16(&tx[HDR_LEN]);
	enum t4t_sel target;
	enum t4t_p2 mode;

	if (!tag->app_selected && !tag->file_select_without_app) {
		fail_select(tag, commit);
		answer_sw(a, tag->sw_not_found);
		return;
	}

	if ((fid == T4T_TAG_CC_FID) && tag->cc_present) {
		target = T4T_SEL_CC;
		mode = tag->p2_cc;
	} else if ((fid == tag->ndef_fid) && tag->ndef_present) {
		target = T4T_SEL_NDEF;
		mode = tag->p2_ndef;
	} else {
		/* Tables 15, 23: 6A82h, no data. */
		fail_select(tag, commit);
		answer_sw(a, tag->sw_not_found);
		return;
	}

	if (!p2_ok(mode, tx[3])) {
		fail_select(tag, commit);
		answer_sw(a, tag->sw_p2);
		return;
	}

	if (commit) {
		tag->sel = target;
	}
	fci(a, tag->file_fci_len);
	a->sw = T4T_TAG_SW_OK;
}

static void do_read(struct t4t_tag *tag, const uint8_t *tx, struct answer *a, bool commit)
{
	uint32_t off = sys_get_be16(&tx[2]);
	uint32_t le = tx[4];
	const uint8_t *file;
	uint32_t size;
	uint32_t want;
	uint32_t mle = t4t_tag_mle(tag);

	if (tag->sel == T4T_SEL_NONE) {
		answer_sw(a, tag->sw_no_file);
		return;
	}

	if (tag->sel == T4T_SEL_CC) {
		if (!tag->cc_readable) {
			answer_sw(a, tag->sw_cc_read);
			return;
		}
		file = tag->cc;
		size = (uint32_t)tag->cc_size;
	} else {
		if (tag->read_access_enforced && (tag->cc[CC_READ] != 0x00U)) {
			answer_sw(a, tag->sw_read_denied);
			return;
		}
		file = tag->ndef;
		size = (uint32_t)tag->ndef_size;
	}

	if (le == 0U) {
		tag->reads_le0++;
		if (tag->read_le0 == T4T_READ_LE0_REFUSE) {
			answer_sw(a, tag->sw_read_le0);
			return;
		}
		want = LE0_BYTES;
	} else {
		want = le;
	}

	if (want > mle) {
		/* Counted for the NDEF file only: the 15-byte CC read comes before MLe is known
		 * (Table 17 NOTE).
		 */
		tag->reads_over_mle += (tag->sel == T4T_SEL_NDEF) ? 1U : 0U;
		if (tag->read_over_mle == T4T_READ_MLE_REFUSE) {
			answer_sw(a, tag->sw_read_mle);
			return;
		}
		if (tag->read_over_mle == T4T_READ_MLE_CLIP) {
			want = mle;
		}
	}

	if (off + want > size) {
		tag->reads_past_end++;
		if (tag->read_past_end == T4T_READ_PAST_REFUSE) {
			answer_sw(a, tag->sw_read_past);
			return;
		}
	}

	if (commit && (tag->sel == T4T_SEL_NDEF)) {
		tag->ndef_read_end = MAX(tag->ndef_read_end, off + want);
	}

	a->data = 0U;
	for (uint32_t k = 0U; k < want; k++) {
		if (off + k < size) {
			a->b[a->data++] = file[off + k];
		} else if (tag->read_past_end == T4T_READ_PAST_FILL) {
			a->b[a->data++] = tag->fill;
		} else {
			break;
		}
	}
	a->sw = T4T_TAG_SW_OK;
}

/* The rules of an UpdateBinary of the NDEF file (assumption 6); counts only when @p count. */
static uint16_t update_ndef(struct t4t_tag *tag, uint32_t off, const uint8_t *data, size_t n,
			    bool commit, bool count)
{
	uint32_t size = (uint32_t)tag->ndef_size;
	size_t todo = n;

	if (tag->write_access_enforced && (tag->cc[CC_WRITE] != 0x00U)) {
		return tag->sw_write_denied;
	}

	if (n > t4t_tag_mlc(tag)) {
		tag->updates_over_mlc += count ? 1U : 0U;
		if (tag->write_over_mlc_refused) {
			return tag->sw_write_mlc;
		}
	}

	if (off + n > size) {
		tag->updates_past_end += count ? 1U : 0U;
		if (tag->write_past_end == T4T_WRITE_PAST_REFUSE) {
			return tag->sw_write_past;
		}
		todo = (off < size) ? (size - off) : 0U;
	}

	if (commit) {
		memcpy(&tag->ndef[off], data, todo);
		tag->updates_done += count ? 1U : 0U;
	}

	return T4T_TAG_SW_OK;
}

static void do_update(struct t4t_tag *tag, const uint8_t *tx, struct answer *a, bool commit)
{
	if (tag->sel == T4T_SEL_NONE) {
		answer_sw(a, tag->sw_no_file);
		return;
	}

	if (tag->sel == T4T_SEL_CC) {
		/* The CC file is read-only. T4TOP RQ_T4T_NDA_001. */
		answer_sw(a, tag->sw_cc_write);
		return;
	}

	/* Table 28: 9000h, no data. */
	answer_sw(a, update_ndef(tag, sys_get_be16(&tx[2]), &tx[HDR_LEN], tx[4], commit, true));
}

uint16_t t4t_tag_apply_update(struct t4t_tag *tag, uint16_t offset, const uint8_t *data, size_t n)
{
	if ((n == 0U) || (n > 255U) || ((offset & OFFSET_BIT15) != 0U)) {
		return tag->sw_bad_cmd;
	}

	return update_ndef(tag, offset, data, n, true, false);
}

static void carry_out(struct t4t_tag *tag, const struct nfcs_xfer *xfer, enum t4t_cmd_kind kind,
		      struct answer *a, bool commit)
{
	switch (kind) {
	case T4T_CMD_SELECT_APP:
	case T4T_CMD_SELECT_V1:
	case T4T_CMD_SELECT_OTHER_NAME:
		do_select_name(tag, kind, a, commit);
		break;
	case T4T_CMD_SELECT_FILE:
		do_select_file(tag, xfer->tx, a, commit);
		break;
	case T4T_CMD_READ:
		do_read(tag, xfer->tx, a, commit);
		break;
	case T4T_CMD_UPDATE:
		do_update(tag, xfer->tx, a, commit);
		break;
	case T4T_CMD_BAD:
	default:
		/* Assumption 9. */
		answer_sw(a, tag->sw_bad_cmd);
		break;
	}
}

static bool is_select(enum t4t_cmd_kind kind)
{
	return (kind == T4T_CMD_SELECT_APP) || (kind == T4T_CMD_SELECT_V1) ||
	       (kind == T4T_CMD_SELECT_OTHER_NAME) || (kind == T4T_CMD_SELECT_FILE);
}

static bool fault_hits(const struct t4t_tag *tag, enum t4t_cmd_kind kind)
{
	const struct t4t_fault *f = &tag->fault;
	unsigned int nth;

	if ((f->kind == T4T_FAULT_NONE) || (f->at == 0U)) {
		return false;
	}

	switch (f->on) {
	case T4T_ON_SELECT:
		if (!is_select(kind)) {
			return false;
		}
		nth = tag->selects;
		break;
	case T4T_ON_READ:
		if (kind != T4T_CMD_READ) {
			return false;
		}
		nth = tag->reads;
		break;
	case T4T_ON_UPDATE:
		if (kind != T4T_CMD_UPDATE) {
			return false;
		}
		nth = tag->updates;
		break;
	case T4T_ON_ANY:
	default:
		nth = tag->exchanges;
		break;
	}

	return nth == f->at;
}

/* Copy @p n bytes with @p bits into rx, or -EMSGSIZE when they do not fit (assumption 8). */
static int deliver(struct nfcs_xfer *xfer, const uint8_t *b, size_t n, uint8_t bits)
{
	if (n > xfer->rx_cap) {
		return -EMSGSIZE;
	}
	memcpy(xfer->rx, b, n);
	xfer->rx_len = n;
	xfer->rx_last_bits = bits;

	return 0;
}

static int deliver_answer(struct nfcs_xfer *xfer, struct answer *a, uint8_t bits)
{
	sys_put_be16(a->sw, &a->b[a->data]);

	return deliver(xfer, a->b, a->data + SW_LEN, bits);
}

static int play_fault(const struct t4t_tag *tag, struct nfcs_xfer *xfer, struct answer *a)
{
	const struct t4t_fault *f = &tag->fault;

	switch (f->kind) {
	case T4T_FAULT_ERRNO:
		return f->ret;
	case T4T_FAULT_SW:
		answer_sw(a, f->sw);
		return deliver_answer(xfer, a, 0U);
	case T4T_FAULT_NO_SW:
		xfer->rx_len = 0U;
		xfer->rx_last_bits = 0U;
		return 0;
	case T4T_FAULT_ONE_BYTE:
		sys_put_be16(a->sw, &a->b[a->data]);
		return deliver(xfer, a->b, 1U, 0U);
	case T4T_FAULT_PARTIAL:
		return deliver_answer(xfer, a, f->bits);
	case T4T_FAULT_TOO_LONG:
		a->b[a->data] = t4t_pattern(0x7000U + (uint32_t)a->data);
		a->data++;
		return deliver_answer(xfer, a, 0U);
	case T4T_FAULT_TOO_SHORT:
		if (a->data == 0U) {
			uint8_t last = (uint8_t)a->sw;

			return deliver(xfer, &last, 1U, 0U);
		}
		a->data--;
		return deliver_answer(xfer, a, 0U);
	case T4T_FAULT_ANSWER:
		return deliver(xfer, f->rx, MIN(f->rx_len, sizeof(f->rx)), f->bits);
	default:
		return -EIO;
	}
}

static void log_xfer(struct t4t_tag *tag, const struct nfcs_xfer *xfer)
{
	struct t4t_log_entry *e;

	if (tag->exchanges > T4T_TAG_LOG_MAX) {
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
	e->kind = T4T_CMD_BAD;
}

static int log_end(struct t4t_tag *tag, const struct nfcs_xfer *xfer, enum t4t_cmd_kind kind,
		   int ret)
{
	if (tag->exchanges <= T4T_TAG_LOG_MAX) {
		struct t4t_log_entry *e = &tag->log[tag->exchanges - 1U];

		e->kind = kind;
		e->ret = ret;
		if (ret == 0) {
			e->rx_len = xfer->rx_len;
			e->sw = (xfer->rx_len >= SW_LEN)
					? sys_get_be16(&xfer->rx[xfer->rx_len - SW_LEN])
					: 0U;
		}
	}

	return ret;
}

/* True when tx[0, tx_len) and rx[0, rx_cap) share a byte (assumption 12). */
static bool overlap(const struct nfcs_xfer *xfer)
{
	uintptr_t tx = (uintptr_t)xfer->tx;
	uintptr_t rx = (uintptr_t)xfer->rx;

	return (tx < rx + xfer->rx_cap) && (rx < tx + xfer->tx_len);
}

int t4t_tag_exchange(void *ctx, struct nfcs_xfer *xfer)
{
	static struct answer a;
	struct t4t_tag *tag = ctx;
	enum t4t_cmd_kind kind;
	bool fault;

	if ((tag == NULL) || (xfer == NULL)) {
		return -EINVAL;
	}

	tag->exchanges++;
	log_xfer(tag, xfer);

	if ((xfer->tx == NULL) || (xfer->tx_len == 0U) || (xfer->rx == NULL) ||
	    (xfer->rx_cap == 0U)) {
		return log_end(tag, xfer, T4T_CMD_BAD, -EINVAL);
	}

	if (overlap(xfer)) {
		/* Assumption 12: refused before anything is carried out or written. */
		tag->buf_overlaps++;
		return log_end(tag, xfer, T4T_CMD_BAD, -EFAULT);
	}

	kind = classify(xfer);
	if (is_select(kind)) {
		tag->selects++;
	} else if (kind == T4T_CMD_READ) {
		tag->reads++;
	} else if (kind == T4T_CMD_UPDATE) {
		tag->updates++;
	} else {
		tag->bad_cmds++;
	}

	fault = fault_hits(tag, kind);
	memset(&a, 0, sizeof(a));
	carry_out(tag, xfer, kind, &a, !fault || tag->fault.performed);

	if (fault) {
		return log_end(tag, xfer, kind, play_fault(tag, xfer, &a));
	}

	return log_end(tag, xfer, kind, deliver_answer(xfer, &a, 0U));
}

bool t4t_log_is_select_app(const struct t4t_log_entry *e)
{
	/* T4TOP Table 10 and Appendix E.1: 00 A4 04 00 07 D2 76 00 00 85 01 01 00. */
	static const uint8_t cmd[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
				      0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

	return (e->tx_len == sizeof(cmd)) && (memcmp(e->tx, cmd, sizeof(cmd)) == 0);
}

bool t4t_log_is_select_file(const struct t4t_log_entry *e, uint16_t fid)
{
	/* T4TOP Tables 13, 21 and Appendix E.1: 00 A4 00 0C 02 fid. */
	const uint8_t cmd[] = {0x00, 0xA4, 0x00, 0x0C, 0x02, (uint8_t)(fid >> 8), (uint8_t)fid};

	return (e->tx_len == sizeof(cmd)) && (memcmp(e->tx, cmd, sizeof(cmd)) == 0);
}

bool t4t_log_is_read(const struct t4t_log_entry *e, uint16_t offset, uint8_t le)
{
	/* T4TOP Table 16: 00 B0 offset Le. */
	const uint8_t cmd[] = {0x00, 0xB0, (uint8_t)(offset >> 8), (uint8_t)offset, le};

	return (e->tx_len == sizeof(cmd)) && (memcmp(e->tx, cmd, sizeof(cmd)) == 0);
}

bool t4t_log_is_update(const struct t4t_log_entry *e, uint16_t offset, const uint8_t *data,
		       size_t n)
{
	/* T4TOP Table 24: 00 D6 offset Lc data. */
	const uint8_t hdr[] = {0x00, 0xD6, (uint8_t)(offset >> 8), (uint8_t)offset, (uint8_t)n};

	return (n >= 1U) && (n <= 255U) && (e->tx_len == sizeof(hdr) + n) &&
	       (memcmp(e->tx, hdr, sizeof(hdr)) == 0) && (memcmp(&e->tx[5], data, n) == 0);
}
