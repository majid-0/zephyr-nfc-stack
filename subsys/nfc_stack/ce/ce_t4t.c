/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2, 5.1, 5.1.2.1, 5.2 and
 *          5.5 (Tables 2 to 4, 8, 10 to 25, 28); ISO/IEC 7816-4:2020 sections 5.6, 11.3.2 and
 *          11.3.3 (Tables 6, 7)
 */

/* The NDEF Tag Application of an emulated Type 4 tag; see ce_t4t.h and ce.h. */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "ce_t4t.h"

LOG_MODULE_DECLARE(nfcs_l4_ce, CONFIG_NFC_STACK_CE_LOG_LEVEL);

/* C-APDU header CLA INS P1 P2, then Lc or Le. T4TOP Table 2. */
#define HDR_LEN   4U
#define LC_OFF    4U
#define DATA_OFF  5U
/* CLA 00h: no secure messaging. T4TOP RQ_T4T_CSE_004. */
#define CLA_T4T   0x00U
/* INS of Select, ReadBinary, UpdateBinary. T4TOP Tables 10, 16, 24. */
#define INS_SEL   0xA4U
#define INS_READ  0xB0U
#define INS_UPD   0xD6U
/* Select by name: P1 04h, P2 00h (T4TOP Table 11); 0Ch also taken (chosen). */
#define P1_NAME   0x04U
/* Select by file identifier: P1 00h, P2 0Ch (Table 14) or 00h (Table 22). */
#define P1_FID    0x00U
#define P2_FIRST  0x00U
#define P2_NO_FCI 0x0CU
/* The NDEF Tag Application name, mapping 2.0. T4TOP Table 10. */
static const uint8_t app_name[] = {0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01};
/* File identifiers: the CC (T4TOP RQ_T4T_NDA_001) and the NDEF file (section 5.1.2.1; chosen). */
#define FID_CC     0xE103U
#define FID_NDEF   0xE104U
#define FID_LEN    2U
/* P1 b8 set: a short EF identifier, not an offset (ISO/IEC 7816-4 section 11.3.2). */
#define P1_SFI     BIT(7)
/* Le 00h in a short field asks for 256 bytes. T4TOP section 4.2.1. */
#define LE_ZERO_NE 256U
/* Short Lc and Le: one byte. Lc 00h begins an extended field. T4TOP section 4.2.1. */
#define SHORT_MAX  255U
/* NLEN: the first two bytes of the NDEF file. T4TOP Table 8. */
#define NLEN_LEN   2U

/* CC fields. T4TOP Table 4 and section 5.1.2.1. */
#define CC_VERSION_2_0  0x20U
#define CC_TLV_NDEF     0x04U
#define CC_TLV_NDEF_LEN 0x06U
#define CC_ACCESS_FREE  0x00U
#define CC_ACCESS_NONE  0xFFU
/* Command with the response's header room: SW1 SW2. T4TOP Table 3. */
#define SW_LEN          2U
#define MLE             MIN((uint32_t)CONFIG_NFC_STACK_CE_T4T_APDU_MAX - SW_LEN, SHORT_MAX)
#define MLC             MIN((uint32_t)CONFIG_NFC_STACK_CE_T4T_APDU_MAX - DATA_OFF, SHORT_MAX)

BUILD_ASSERT(MLE >= 0x0FU, "MLe is at least 000Fh (T4TOP Table 4)");
BUILD_ASSERT(CONFIG_NFC_STACK_CE_T4T_APDU_MAX >= DATA_OFF + sizeof(app_name) + 1U,
	     "the buffer holds a select by name with Le");

/* Status words. */
/* Command completed; not found. T4TOP Tables 12, 15, 20, 23, 28. */
#define SW_OK           0x9000U
#define SW_NOT_FOUND    0x6A82U
/* ISO/IEC 7816-4 section 5.6, Tables 6 and 7 (chosen where T4TOP names none). */
#define SW_WRONG_LENGTH 0x6700U
#define SW_SECURITY     0x6982U
#define SW_NO_CUREF     0x6986U
#define SW_BAD_DATA     0x6A80U
#define SW_NO_SPACE     0x6A84U
#define SW_BAD_P1P2     0x6A86U
#define SW_OFFSET       0x6B00U
#define SW_INS          0x6D00U
#define SW_CLA          0x6E00U

enum file {
	FILE_NONE,
	FILE_CC,
	FILE_NDEF,
};

int nfcs_ce_t4t_start(const struct nfcs_ce_profile *p)
{
	struct nfcs_ce_t4t_data *d = p->t4t;
	uint8_t *cc = d->cc;

	if (*p->msg_len > p->mem_len) {
		LOG_DBG("t4t: message length %zu above the buffer of %zu", *p->msg_len, p->mem_len);
		return -EINVAL;
	}
	/* T4TOP Table 4: CCLEN, mapping version, MLe, MLc, NDEF File Control TLV. */
	sys_put_be16(NFCS_CE_T4T_CC_LEN, &cc[0]);
	cc[2] = CC_VERSION_2_0;
	sys_put_be16(MLE, &cc[3]);
	sys_put_be16(MLC, &cc[5]);
	cc[7] = CC_TLV_NDEF;
	cc[8] = CC_TLV_NDEF_LEN;
	sys_put_be16(FID_NDEF, &cc[9]);
	sys_put_be16((uint16_t)(p->mem_len + NLEN_LEN), &cc[11]);
	cc[13] = CC_ACCESS_FREE;
	cc[14] = p->read_only ? CC_ACCESS_NONE : CC_ACCESS_FREE;
	nfcs_ce_t4t_reset(p);
	return 0;
}

void nfcs_ce_t4t_reset(const struct nfcs_ce_profile *p)
{
	p->t4t->app_selected = false;
	p->t4t->file = FILE_NONE;
}

static size_t sw_only(uint8_t *apdu, uint16_t sw)
{
	sys_put_be16(sw, apdu);
	if (sw != SW_OK) {
		LOG_DBG("t4t: refused, %04x", sw);
	}
	return SW_LEN;
}

static size_t file_size(const struct nfcs_ce_profile *p, uint8_t file)
{
	return (file == (uint8_t)FILE_CC) ? NFCS_CE_T4T_CC_LEN : (p->mem_len + NLEN_LEN);
}

/* Bytes @p off to @p off + @p n of the NDEF file: NLEN, then the message. */
static void read_ndef(const struct nfcs_ce_profile *p, size_t off, size_t n, uint8_t *out)
{
	uint8_t nlen[NLEN_LEN];
	size_t i = 0U;

	/* NLEN, most significant byte first (T4TOP section 2, Table 8). */
	sys_put_be16((uint16_t)*p->msg_len, nlen);
	for (; (i < n) && (off + i < NLEN_LEN); i++) {
		out[i] = nlen[off + i];
	}
	if (i < n) {
		(void)memcpy(&out[i], &p->mem[off + i - NLEN_LEN], n - i);
	}
}

static size_t do_select(const struct nfcs_ce_profile *p, uint8_t *apdu, size_t len)
{
	struct nfcs_ce_t4t_data *d = p->t4t;
	const uint8_t p1 = apdu[2];
	const uint8_t p2 = apdu[3];
	size_t lc;
	uint16_t fid;

	if (len <= LC_OFF) {
		return sw_only(apdu, SW_WRONG_LENGTH);
	}
	lc = apdu[LC_OFF];
	/* Lc 01h to FFh, data, and an optional Le (chosen: Le taken for both kinds). */
	if ((lc == 0U) || ((len != DATA_OFF + lc) && (len != DATA_OFF + lc + 1U))) {
		return sw_only(apdu, SW_WRONG_LENGTH);
	}
	if ((p1 == P1_NAME) && ((p2 == P2_FIRST) || (p2 == P2_NO_FCI))) {
		if ((lc != sizeof(app_name)) ||
		    (memcmp(&apdu[DATA_OFF], app_name, sizeof(app_name)) != 0)) {
			return sw_only(apdu, SW_NOT_FOUND);
		}
		d->app_selected = true;
		d->file = FILE_NONE;
		LOG_DBG("t4t: NDEF Tag Application selected");
		return sw_only(apdu, SW_OK);
	}
	if ((p1 == P1_FID) && ((p2 == P2_FIRST) || (p2 == P2_NO_FCI))) {
		if (lc != FID_LEN) {
			return sw_only(apdu, SW_WRONG_LENGTH);
		}
		fid = sys_get_be16(&apdu[DATA_OFF]);
		if (!d->app_selected || ((fid != FID_CC) && (fid != FID_NDEF))) {
			return sw_only(apdu, SW_NOT_FOUND);
		}
		d->file = (fid == FID_CC) ? FILE_CC : FILE_NDEF;
		LOG_DBG("t4t: file %04x selected", fid);
		return sw_only(apdu, SW_OK);
	}
	return sw_only(apdu, SW_BAD_P1P2);
}

/* Check the offset of ReadBinary or UpdateBinary; 0 when it is in the selected file. */
static uint16_t check_offset(const struct nfcs_ce_profile *p, const uint8_t *apdu, size_t *off)
{
	if (p->t4t->file == (uint8_t)FILE_NONE) {
		return SW_NO_CUREF;
	}
	if ((apdu[2] & P1_SFI) != 0U) {
		return SW_OFFSET;
	}
	*off = sys_get_be16(&apdu[2]);
	if (*off >= file_size(p, p->t4t->file)) {
		return SW_OFFSET;
	}
	return 0U;
}

static size_t do_read(const struct nfcs_ce_profile *p, uint8_t *apdu, size_t len)
{
	size_t off = 0U;
	size_t n;
	uint16_t sw;

	/* Le only: no Lc and no data (T4TOP RQ_T4T_NDA_043, RQ_T4T_NDA_044). */
	if (len != DATA_OFF) {
		return sw_only(apdu, SW_WRONG_LENGTH);
	}
	sw = check_offset(p, apdu, &off);
	if (sw != 0U) {
		return sw_only(apdu, sw);
	}
	n = (apdu[LC_OFF] == 0U) ? LE_ZERO_NE : apdu[LC_OFF];
	/* At most what the file holds and MLe (T4TOP section 4.2.2 NOTE; chosen for MLe). */
	n = MIN(MIN(n, (size_t)MLE), file_size(p, p->t4t->file) - off);
	if (p->t4t->file == (uint8_t)FILE_CC) {
		(void)memcpy(apdu, &p->t4t->cc[off], n);
	} else {
		read_ndef(p, off, n, apdu);
	}
	sys_put_be16(SW_OK, &apdu[n]);
	return n + SW_LEN;
}

static size_t do_update(const struct nfcs_ce_profile *p, uint8_t *apdu, size_t len, bool *written)
{
	const uint8_t *data = &apdu[DATA_OFF];
	size_t off = 0U;
	size_t lc;
	size_t nlen = *p->msg_len;
	uint8_t nb[NLEN_LEN];
	uint16_t sw;

	/* Lc 01h to FFh and its data, no Le (T4TOP Table 25, RQ_T4T_NDA_060). */
	if (len <= DATA_OFF) {
		return sw_only(apdu, SW_WRONG_LENGTH);
	}
	lc = apdu[LC_OFF];
	if ((lc == 0U) || (len != DATA_OFF + lc)) {
		return sw_only(apdu, SW_WRONG_LENGTH);
	}
	sw = check_offset(p, apdu, &off);
	if (sw != 0U) {
		return sw_only(apdu, sw);
	}
	if ((p->t4t->file == (uint8_t)FILE_CC) || p->read_only) {
		/* The CC is a read-only file (T4TOP section 5.1); write access FFh. */
		return sw_only(apdu, SW_SECURITY);
	}
	if (off + lc > file_size(p, FILE_NDEF)) {
		return sw_only(apdu, SW_NO_SPACE);
	}
	if (off < NLEN_LEN) {
		sys_put_be16((uint16_t)nlen, nb);
		for (size_t i = off; (i < NLEN_LEN) && (i < off + lc); i++) {
			nb[i] = data[i - off];
		}
		nlen = sys_get_be16(nb);
		if (nlen > p->mem_len) {
			/* NLEN above the maximum NDEF file size - 2 (T4TOP section 5.5.1 item 7).
			 */
			return sw_only(apdu, SW_BAD_DATA);
		}
	}
	for (size_t i = MAX(off, NLEN_LEN); i < off + lc; i++) {
		p->mem[i - NLEN_LEN] = data[i - off];
	}
	if (off < NLEN_LEN) {
		*p->msg_len = nlen;
		*written = (nlen != 0U);
		LOG_DBG("t4t: NLEN %zu", nlen);
	}
	return sw_only(apdu, SW_OK);
}

size_t nfcs_ce_t4t_apdu(const struct nfcs_ce_profile *p, size_t len, bool overflow, bool *written)
{
	uint8_t *apdu = p->t4t->apdu;

	/* Not dumped here, before its answer (doc/architecture/run-context.md, timing rules). */
	*written = false;
	if (overflow || (len < HDR_LEN)) {
		return sw_only(apdu, SW_WRONG_LENGTH);
	}
	if (apdu[0] != CLA_T4T) {
		return sw_only(apdu, SW_CLA);
	}
	switch (apdu[1]) {
	case INS_SEL:
		return do_select(p, apdu, len);
	case INS_READ:
		return do_read(p, apdu, len);
	case INS_UPD:
		return do_update(p, apdu, len, written);
	default:
		return sw_only(apdu, SW_INS);
	}
}
