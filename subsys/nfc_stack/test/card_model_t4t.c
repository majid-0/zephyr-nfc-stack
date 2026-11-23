/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2 (Capability Container,
 *          Tables 4 and 5, NDEF File Control TLV Table 6 and 7), 4.3 (NDEF file, NLEN), 5.4 and
 *          5.5 (Tables 10 to 25: NDEF Tag Application Select, Capability Container Select,
 *          ReadBinary, NDEF Select, UpdateBinary); ISO/IEC 7816-4:2020 sections 5.1 (command
 *          APDU cases) and 5.6 (Tables 6 and 7, status bytes)
 */

/* The ready-made APDU function of <nfc_stack/test/card_model.h>: a Type 4 tag, one NDEF file. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <nfc_stack/test/card_model.h>

/* Status words. ISO/IEC 7816-4 Tables 6 and 7. */
#define SW_OK            0x9000U
#define SW_WRONG_LENGTH  0x6700U
#define SW_SECURITY      0x6982U
#define SW_NO_EF         0x6986U
#define SW_WRONG_DATA    0x6A80U
#define SW_NOT_FOUND     0x6A82U
#define SW_NOT_ENOUGH    0x6A84U
#define SW_WRONG_P1P2    0x6A86U
#define SW_WRONG_OFFSET  0x6B00U
#define SW_INS_UNKNOWN   0x6D00U
#define SW_CLA_UNKNOWN   0x6E00U

#define INS_SELECT 0xA4U
#define INS_READ   0xB0U
#define INS_UPDATE 0xD6U
#define SEL_NAME   0x04U
#define SEL_FID    0x00U

/* File identifiers: the CC (T4TOP section 4.2) and the NDEF file (chosen, as in Table 6). */
#define FID_CC   0xE103U
#define FID_NDEF 0xE104U
#define CC_LEN   15U
#define NLEN_LEN 2U
/* MLe and MLc: short fields only (T4TOP Tables 17 and 25). */
#define ML_MAX 0xFFU

enum {
	SEL_NONE,
	SEL_CC,
	SEL_NDEF,
};

/* NDEF Tag Application name, version 2.0. T4TOP section 5.4.2, Table 11. */
static const uint8_t app_name[7] = {0xD2U, 0x76U, 0x00U, 0x00U, 0x85U, 0x01U, 0x01U};

int nfcs_card_model_t4t_init(struct nfcs_card_model_t4t *t4t, uint8_t *file, size_t file_len,
			     bool read_only)
{
	if ((t4t == NULL) || (file == NULL) || (file_len < 3U) || (file_len > 0x7FFFU)) {
		return -EINVAL;
	}
	(void)memset(t4t, 0, sizeof(*t4t));
	t4t->file = file;
	t4t->file_len = file_len;
	t4t->read_only = read_only;
	return 0;
}

uint32_t nfcs_card_model_t4t_updates(const struct nfcs_card_model_t4t *t4t)
{
	return t4t->updates;
}

/* The CC file. T4TOP Table 4, with the NDEF File Control TLV of Table 6. */
static void cc_build(const struct nfcs_card_model_t4t *t4t, uint8_t cc[CC_LEN])
{
	cc[0] = 0x00U;
	cc[1] = CC_LEN;
	cc[2] = 0x20U; /* mapping version 2.0 */
	cc[3] = 0x00U;
	cc[4] = ML_MAX; /* MLe */
	cc[5] = 0x00U;
	cc[6] = ML_MAX; /* MLc */
	cc[7] = 0x04U;  /* NDEF File Control TLV */
	cc[8] = 0x06U;
	cc[9] = (uint8_t)(FID_NDEF >> 8);
	cc[10] = (uint8_t)(FID_NDEF & 0xFFU);
	cc[11] = (uint8_t)(t4t->file_len >> 8);
	cc[12] = (uint8_t)(t4t->file_len & 0xFFU);
	cc[13] = 0x00U; /* read access granted */
	cc[14] = t4t->read_only ? 0xFFU : 0x00U;
}

static uint16_t do_select(struct nfcs_card_model_t4t *t4t, const uint8_t *c, size_t n)
{
	const uint8_t lc = (n > 4U) ? c[4] : 0U;

	if ((n < 6U) || ((n != (5U + lc)) && (n != (6U + lc)))) {
		return SW_WRONG_LENGTH;
	}
	if ((c[2] == SEL_NAME) && ((c[3] == 0x00U) || (c[3] == 0x0CU))) {
		if ((lc == sizeof(app_name)) && (memcmp(&c[5], app_name, sizeof(app_name)) == 0)) {
			t4t->app = true;
			t4t->selected = SEL_NONE;
			return SW_OK;
		}
		return SW_NOT_FOUND;
	}
	if ((c[2] == SEL_FID) && ((c[3] == 0x0CU) || (c[3] == 0x00U))) {
		const uint16_t fid = (lc == 2U) ? (uint16_t)((c[5] << 8) | c[6]) : 0U;

		if (t4t->app && (fid == FID_CC)) {
			t4t->selected = SEL_CC;
			return SW_OK;
		}
		if (t4t->app && (fid == FID_NDEF)) {
			t4t->selected = SEL_NDEF;
			return SW_OK;
		}
		return SW_NOT_FOUND;
	}
	return SW_WRONG_P1P2;
}

static uint16_t do_read(struct nfcs_card_model_t4t *t4t, const uint8_t *c, size_t n, uint8_t *rsp,
			size_t rsp_cap, size_t *len)
{
	uint8_t cc[CC_LEN];
	const uint8_t *src;
	size_t size;
	size_t off;
	size_t le;

	if (n != 5U) {
		return SW_WRONG_LENGTH;
	}
	if (t4t->selected == SEL_NONE) {
		return SW_NO_EF;
	}
	cc_build(t4t, cc);
	src = (t4t->selected == SEL_CC) ? cc : t4t->file;
	size = (t4t->selected == SEL_CC) ? CC_LEN : t4t->file_len;
	off = ((size_t)c[2] << 8) | c[3];
	if (((c[2] & 0x80U) != 0U) || (off >= size)) {
		return SW_WRONG_OFFSET;
	}
	le = (c[4] == 0U) ? 256U : c[4];
	le = MIN(MIN(le, size - off), rsp_cap - 2U);
	(void)memcpy(rsp, &src[off], le);
	*len = le;
	return SW_OK;
}

static uint16_t do_update(struct nfcs_card_model_t4t *t4t, const uint8_t *c, size_t n)
{
	const size_t lc = (n > 4U) ? c[4] : 0U;
	size_t off;

	if ((lc == 0U) || (n != (5U + lc))) {
		return SW_WRONG_LENGTH;
	}
	if (t4t->selected == SEL_NONE) {
		return SW_NO_EF;
	}
	if ((t4t->selected == SEL_CC) || t4t->read_only) {
		return SW_SECURITY;
	}
	off = ((size_t)c[2] << 8) | c[3];
	if (((c[2] & 0x80U) != 0U) || (off >= t4t->file_len)) {
		return SW_WRONG_OFFSET;
	}
	if ((off + lc) > t4t->file_len) {
		return SW_NOT_ENOUGH;
	}
	if (off < NLEN_LEN) {
		uint8_t nlen[NLEN_LEN] = {t4t->file[0], t4t->file[1]};
		size_t v;

		for (size_t i = off; (i < NLEN_LEN) && ((i - off) < lc); i++) {
			nlen[i] = c[5U + (i - off)];
		}
		v = ((size_t)nlen[0] << 8) | nlen[1];
		if (v > (t4t->file_len - NLEN_LEN)) {
			return SW_WRONG_DATA; /* T4TOP section 5.5.1: NLEN past the file */
		}
	}
	(void)memcpy(&t4t->file[off], &c[5], lc);
	t4t->updates++;
	return SW_OK;
}

enum nfcs_card_model_action nfcs_card_model_t4t_apdu(void *user, const uint8_t *cmd,
						     size_t cmd_len, uint8_t *rsp, size_t rsp_cap,
						     size_t *rsp_len)
{
	struct nfcs_card_model_t4t *t4t = user;
	size_t len = 0U;
	uint16_t sw;

	if ((t4t == NULL) || (rsp_cap < 2U)) {
		return NFCS_CARD_MODEL_SILENT;
	}
	if (cmd_len < 4U) {
		sw = SW_WRONG_LENGTH;
	} else if (cmd[0] != 0x00U) {
		sw = SW_CLA_UNKNOWN;
	} else if (cmd[1] == INS_SELECT) {
		sw = do_select(t4t, cmd, cmd_len);
	} else if (cmd[1] == INS_READ) {
		sw = do_read(t4t, cmd, cmd_len, rsp, rsp_cap, &len);
	} else if (cmd[1] == INS_UPDATE) {
		sw = do_update(t4t, cmd, cmd_len);
	} else {
		sw = SW_INS_UNKNOWN;
	}
	if (sw != SW_OK) {
		len = 0U;
	}
	rsp[len] = (uint8_t)(sw >> 8);
	rsp[len + 1U] = (uint8_t)(sw & 0xFFU);
	*rsp_len = len + 2U;
	return NFCS_CARD_MODEL_SEND;
}
