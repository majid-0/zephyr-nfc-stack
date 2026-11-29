/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 1.11, 4.1, 5, 6.10,
 *          14.6 to 14.8, 16.1 to 16.3 and B.7, B.9 (Figure 38; Tables 54, 58 to 62, 74 to 80,
 *          114, 116); NFC Forum Activity 2.3 (2023-02-03) sections 9.4.4, 9.5.5 and 9.6.5
 */

/*
 * Type 4A activation and the ISO-DEP block protocol, poll side. The contract
 * of every function, the decision table of the exchange and the reasons for
 * each chosen value are in digital_isodep.h; the row names in the comments
 * and the debug lines below are those of its table.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/xfer.h>

#include "digital_isodep.h"
#include "digital_nfca.h"

LOG_MODULE_DECLARE(nfcs_l2_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

/* The S(DESELECT) wait is FWT_ISODEP,DEACTIVATION itself, with no margin (header). */
BUILD_ASSERT(NFCS_DIG_ISODEP_DESELECT_WAIT_FC == NFCS_DIG_ISODEP_FWT_DEACTIVATION_FC);

/* The longest product of nfcs_dig_isodep_fwt_temp_fc() fits 32 bits. */
BUILD_ASSERT(NFCS_DIG_ISODEP_FWT_MAX_FC <= UINT32_MAX / NFCS_DIG_ISODEP_WTX_WTXM);

/* The longest reader I-block, PCB and INF at the largest FSC, is a whole block. */
BUILD_ASSERT(1U + NFCS_DIG_ISODEP_INF_MAX(NFCS_DIG_ISODEP_FSD) == NFCS_DIG_ISODEP_BLOCK_MAX);

/* Below 1 ms a sleep is a busy wait (file comment of the header). */
#define BUSY_WAIT_MAX_US 1000U

/* FSC for FSCI 0h to 8h. Digital 2.3 Table 60. */
static const uint16_t fsc_table[NFCS_DIG_ISODEP_FSCI_MAX + 1U] = {
	16U, 24U, 32U, 40U, 48U, 64U, 96U, 128U, 256U,
};

uint16_t nfcs_dig_isodep_fsc(uint8_t fsci)
{
	uint8_t i = fsci & NFCS_DIG_ISODEP_T0_FSCI;

	/* Every FSCI above 8h is read as 8h: CHOSEN (header, NFCS_DIG_ISODEP_FSCI_MAX). */
	if (i > NFCS_DIG_ISODEP_FSCI_MAX) {
		i = NFCS_DIG_ISODEP_FSCI_MAX;
	}

	return fsc_table[i];
}

uint32_t nfcs_dig_isodep_fwt_fc(uint8_t fwi)
{
	uint8_t i = MIN(fwi, (uint8_t)NFCS_DIG_ISODEP_XI_RFU);

	/* 15 is read as 4: Digital 2.3 Req 14.6.2.25. */
	if (i == NFCS_DIG_ISODEP_XI_RFU) {
		i = NFCS_DIG_ISODEP_FWI_DEFAULT;
	}

	/* Digital 2.3 section 14.8.1. */
	return NFCS_DIG_ISODEP_FWT_UNIT_FC << i;
}

uint32_t nfcs_dig_isodep_sfgt_fc(uint8_t sfgi)
{
	uint8_t i = MIN(sfgi, (uint8_t)NFCS_DIG_ISODEP_XI_RFU);

	/* 15 is read as 0 (Req 14.6.2.28); 0 is no SFGT (Req 14.8.2.3). */
	if ((i == NFCS_DIG_ISODEP_XI_RFU) || (i == 0U)) {
		return 0U;
	}

	/* SFGT + Delta SFGT_T4AT: Digital 2.3 section 14.8.2, Req 14.8.2.1. */
	return (NFCS_DIG_ISODEP_FWT_UNIT_FC + NFCS_DIG_ISODEP_DSFGT_UNIT_FC) << i;
}

uint32_t nfcs_dig_isodep_fwt_temp_fc(uint32_t fwt_fc, uint8_t wtxm)
{
	uint64_t t = (uint64_t)fwt_fc * wtxm;

	/* Digital 2.3 section 16.2.2; the cut to the bound is chosen (header). */
	return (uint32_t)MIN(t, (uint64_t)NFCS_DIG_ISODEP_FWT_MAX_FC);
}

int nfcs_dig_isodep_ats_parse(const uint8_t *ats, size_t len, struct nfcs_dig_isodep_ats *out)
{
	uint8_t fsci = NFCS_DIG_ISODEP_FSCI_DEFAULT;
	uint8_t fwi = NFCS_DIG_ISODEP_FWI_DEFAULT;
	uint8_t sfgi = NFCS_DIG_ISODEP_SFGI_DEFAULT;
	size_t need;
	size_t i;
	uint8_t t0;

	/* Step 1: TL counts itself. Digital 2.3 Reqs 14.6.2.3, 14.6.2.4, section 1.11. */
	if (len == 0U) {
		LOG_DBG("ATS: no byte (Protocol Error)");
		return -EPROTO;
	}
	if (ats[0] != len) {
		LOG_DBG("ATS: TL %u, %zu bytes received (Protocol Error)", ats[0], len);
		return -EPROTO;
	}

	/* Step 3: T0 and the interface bytes it flags, in the order of Table 58. */
	if (len >= 2U) {
		t0 = ats[1];
		need = 2U + (((t0 & NFCS_DIG_ISODEP_T0_TA) != 0U) ? 1U : 0U) +
		       (((t0 & NFCS_DIG_ISODEP_T0_TB) != 0U) ? 1U : 0U) +
		       (((t0 & NFCS_DIG_ISODEP_T0_TC) != 0U) ? 1U : 0U);
		if (len < need) {
			LOG_DBG("ATS: T0 %02x needs %zu bytes, TL %zu (Protocol Error)", t0, need,
				len);
			return -EPROTO;
		}

		fsci = t0 & NFCS_DIG_ISODEP_T0_FSCI;
		i = 2U;

		/* Step 4: TA(1) is read and not used (header). */
		if ((t0 & NFCS_DIG_ISODEP_T0_TA) != 0U) {
			LOG_DBG("ATS: TA(1) %02x not used, staying at 106 kbit/s", ats[i]);
			i++;
		}

		/* Step 5: Digital 2.3 Table 62, Reqs 14.6.2.25 and 14.6.2.28. */
		if ((t0 & NFCS_DIG_ISODEP_T0_TB) != 0U) {
			fwi = FIELD_GET(NFCS_DIG_ISODEP_TB_FWI, ats[i]);
			sfgi = FIELD_GET(NFCS_DIG_ISODEP_TB_SFGI, ats[i]);
			if (fwi == NFCS_DIG_ISODEP_XI_RFU) {
				fwi = NFCS_DIG_ISODEP_FWI_DEFAULT;
			}
			if (sfgi == NFCS_DIG_ISODEP_XI_RFU) {
				sfgi = NFCS_DIG_ISODEP_SFGI_DEFAULT;
			}
			i++;
		}

		/* Step 6: TC(1) is not used (header). */
		if ((t0 & NFCS_DIG_ISODEP_T0_TC) != 0U) {
			LOG_DBG("ATS: TC(1) %02x not used", ats[i]);
			i++;
		}

		/* Step 7: the historical bytes are not read. */
		LOG_DBG("ATS: %zu historical bytes not read", len - i);
	} else {
		/* Step 2: TL = 1, every default (Req 14.6.2.15). */
		LOG_DBG("ATS: TL 1, defaults for every field");
	}

	/* Step 8. */
	out->fsc = nfcs_dig_isodep_fsc(fsci);
	out->fwi = fwi;
	out->sfgi = sfgi;

	LOG_DBG("ATS: FSCI %u (FSC %u), FWI %u, SFGI %u", fsci, out->fsc, fwi, sfgi);

	return 0;
}

uint8_t nfcs_dig_isodep_pcb_i(bool chaining, uint8_t bn)
{
	/* Digital 2.3 Table 75: b8 b7 00b, b6 0, b2 1, no DID, no NAD. */
	return (uint8_t)(NFCS_DIG_ISODEP_PCB_TYPE_I | NFCS_DIG_ISODEP_PCB_B2 |
			 (chaining ? NFCS_DIG_ISODEP_PCB_CHAIN : 0U) |
			 (bn & NFCS_DIG_ISODEP_PCB_BN));
}

uint8_t nfcs_dig_isodep_pcb_r(bool nak, uint8_t bn)
{
	/* Digital 2.3 Table 76: b8 b7 10b, b6 1, b3 0, b2 1 (Fixed Values, Req 1.9.3.3), no DID. */
	return (uint8_t)(NFCS_DIG_ISODEP_PCB_TYPE_R | NFCS_DIG_ISODEP_PCB_R_B6 |
			 NFCS_DIG_ISODEP_PCB_B2 | (nak ? NFCS_DIG_ISODEP_PCB_NAK : 0U) |
			 (bn & NFCS_DIG_ISODEP_PCB_BN));
}

/*
 * The Fixed Values of a PCB, by kind: Digital 2.3 Tables 75 to 77, checked
 * as Req 1.9.3.4 asks. 0, or -EPROTO for a difference (a Syntax Error).
 */
static int pcb_fixed(uint8_t pcb)
{
	uint8_t mask;
	uint8_t want;

	switch (pcb & NFCS_DIG_ISODEP_PCB_TYPE) {
	case NFCS_DIG_ISODEP_PCB_TYPE_I:
		/* Table 75: b6 0, b2 1. */
		mask = (uint8_t)(NFCS_DIG_ISODEP_PCB_I_B6 | NFCS_DIG_ISODEP_PCB_B2);
		want = (uint8_t)NFCS_DIG_ISODEP_PCB_B2;
		break;
	case NFCS_DIG_ISODEP_PCB_TYPE_R:
		/* Table 76: b6 1, b3 0, b2 1. */
		mask = (uint8_t)(NFCS_DIG_ISODEP_PCB_R_B6 | NFCS_DIG_ISODEP_PCB_NAD |
				 NFCS_DIG_ISODEP_PCB_B2);
		want = (uint8_t)(NFCS_DIG_ISODEP_PCB_R_B6 | NFCS_DIG_ISODEP_PCB_B2);
		break;
	default:
		/* Table 77: b3 0, b2 1, b1 0. */
		mask = (uint8_t)(NFCS_DIG_ISODEP_PCB_NAD | NFCS_DIG_ISODEP_PCB_B2 |
				 NFCS_DIG_ISODEP_PCB_S_B1);
		want = (uint8_t)NFCS_DIG_ISODEP_PCB_B2;
		break;
	}

	if ((pcb & mask) != want) {
		LOG_DBG("block: PCB %02x breaks a Fixed Value (Syntax Error)", pcb);
		return -EPROTO;
	}

	return 0;
}

/*
 * The DID and NAD bytes after the PCB, in the order of Digital 2.3 Figure 38:
 * *@p hdr is set to the bytes before the payload. 0, or -EPROTO.
 */
static int sod_fields(const uint8_t *blk, size_t len, size_t *hdr)
{
	uint8_t pcb = blk[0];
	size_t n = 1U;

	if ((pcb & NFCS_DIG_ISODEP_PCB_DID) != 0U) {
		/* Req 16.1.2.5: a DID byte follows. */
		if (len <= n) {
			LOG_DBG("block: PCB %02x announces a DID byte, none follows (Syntax Error)",
				pcb);
			return -EPROTO;
		}
		/*
		 * Table 78, Req 16.1.2.8: b6 b5 a Fixed Value 00b. DID 0, the one
		 * negotiated: CHOSEN (header, Fixed choices). The power level
		 * indicator is ignored (Req 16.1.2.15).
		 */
		if ((blk[n] & (NFCS_DIG_ISODEP_DID_FIXED | NFCS_DIG_ISODEP_DID_DID)) !=
		    NFCS_DIG_ISODEP_DID) {
			LOG_DBG("block: DID byte %02x is not DID 0 (Protocol Error)", blk[n]);
			return -EPROTO;
		}
		LOG_DBG("block: DID byte %02x taken off", blk[n]);
		n++;
	}

	/*
	 * Only an I-block can have b3 set here: pcb_fixed() has refused R- and
	 * S-blocks with it (Tables 76 and 77).
	 */
	if ((pcb & NFCS_DIG_ISODEP_PCB_NAD) != 0U) {
		/* Req 16.1.2.7: a NAD byte follows; it is not read. */
		if (len <= n) {
			LOG_DBG("block: PCB %02x announces a NAD byte, none follows (Syntax Error)",
				pcb);
			return -EPROTO;
		}
		LOG_DBG("block: NAD byte %02x taken off", blk[n]);
		n++;
	}

	*hdr = n;

	return 0;
}

static void parse_i(const uint8_t *blk, size_t len, size_t hdr, struct nfcs_dig_isodep_block *out)
{
	uint8_t pcb = blk[0];

	out->kind = NFCS_DIG_ISODEP_I;
	out->chaining = (pcb & NFCS_DIG_ISODEP_PCB_CHAIN) != 0U;
	out->bn = pcb & NFCS_DIG_ISODEP_PCB_BN;
	out->inf_len = len - hdr;
	out->inf = (out->inf_len != 0U) ? &blk[hdr] : NULL;
}

static int parse_r(const uint8_t *blk, size_t len, size_t hdr, struct nfcs_dig_isodep_block *out)
{
	uint8_t pcb = blk[0];

	/* An R-block has no payload: Digital 2.3 section 16.1.3. */
	if (len != hdr) {
		LOG_DBG("block: R-block with %zu payload bytes (Syntax Error)", len - hdr);
		return -EPROTO;
	}

	out->kind = ((pcb & NFCS_DIG_ISODEP_PCB_NAK) != 0U) ? NFCS_DIG_ISODEP_R_NAK
							    : NFCS_DIG_ISODEP_R_ACK;
	out->bn = pcb & NFCS_DIG_ISODEP_PCB_BN;

	return 0;
}

static int parse_s(const uint8_t *blk, size_t len, size_t hdr, struct nfcs_dig_isodep_block *out)
{
	uint8_t pcb = blk[0];
	uint8_t wtxm;

	/* Digital 2.3 Table 77. */
	switch (pcb & NFCS_DIG_ISODEP_PCB_S_KIND) {
	case NFCS_DIG_ISODEP_PCB_S_DESELECT:
		if (len != hdr) {
			LOG_DBG("block: S(DESELECT) with %zu payload bytes (Syntax Error)",
				len - hdr);
			return -EPROTO;
		}
		out->kind = NFCS_DIG_ISODEP_S_DESELECT;
		return 0;
	case NFCS_DIG_ISODEP_PCB_S_WTX:
		if (len != hdr + NFCS_DIG_ISODEP_WTX_LEN - 1U) {
			LOG_DBG("block: S(WTX) with %zu payload bytes (Syntax Error)", len - hdr);
			return -EPROTO;
		}
		/* Power level indication ignored (Req 16.2.2.3); WTXM: Req 16.2.2.8. */
		wtxm = FIELD_GET(NFCS_DIG_ISODEP_WTX_WTXM, blk[hdr]);
		if ((wtxm < NFCS_DIG_ISODEP_WTXM_MIN) || (wtxm > NFCS_DIG_ISODEP_WTXM_MAX)) {
			LOG_DBG("block: S(WTX) with WTXM %u (Syntax Error)", wtxm);
			return -EPROTO;
		}
		out->kind = NFCS_DIG_ISODEP_S_WTX;
		out->wtxm = wtxm;
		return 0;
	default:
		LOG_DBG("block: S-block PCB %02x of a Not Allowed kind (Syntax Error)", pcb);
		return -EPROTO;
	}
}

int nfcs_dig_isodep_block_parse(const uint8_t *blk, size_t len, struct nfcs_dig_isodep_block *out)
{
	struct nfcs_dig_isodep_block b = {0};
	size_t hdr = 0U;
	uint8_t pcb;
	int ret;

	if (len == 0U) {
		LOG_DBG("block: no byte (Protocol Error)");
		return -EPROTO;
	}

	pcb = blk[0];

	/* Digital 2.3 Table 74: 01b is Not Allowed. */
	if ((pcb & NFCS_DIG_ISODEP_PCB_TYPE) == NFCS_DIG_ISODEP_PCB_TYPE_NA) {
		LOG_DBG("block: PCB %02x of the Not Allowed type 01b (Syntax Error)", pcb);
		return -EPROTO;
	}

	ret = pcb_fixed(pcb);
	if (ret == 0) {
		ret = sod_fields(blk, len, &hdr);
	}
	if (ret != 0) {
		return ret;
	}

	switch (pcb & NFCS_DIG_ISODEP_PCB_TYPE) {
	case NFCS_DIG_ISODEP_PCB_TYPE_I:
		parse_i(blk, len, hdr, &b);
		break;
	case NFCS_DIG_ISODEP_PCB_TYPE_R:
		ret = parse_r(blk, len, hdr, &b);
		break;
	default:
		ret = parse_s(blk, len, hdr, &b);
		break;
	}

	if (ret == 0) {
		*out = b;
	}

	return ret;
}

/*
 * One block, RATS or S(DESELECT) through the radio (Frames, file comment of
 * the header): @p tx_len bytes at @p buf out, the answer at @p buf +
 * NFCS_DIG_ISODEP_BLOCK_MAX. A wait longer than the radio takes
 * (NFCS_RF_LIMIT_FWT_FC_MAX) is cut to it. 0 with *@p rx_len set to 1 to
 * NFCS_DIG_ISODEP_BLOCK_MAX, or the radio's code; an answer of other than
 * whole bytes, or of none, is -EBADMSG.
 */
static int block_frame(const struct nfcs_rf *rf, const atomic_t *cancel, uint8_t *buf,
		       size_t tx_len, uint32_t no_response_fc, size_t *rx_len)
{
	struct nfcs_rf_frame frame = {
		/* The radio adds and checks CRC_A: Digital 2.3 Req 16.1.4.1. */
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = buf,
		.tx_bits = 8U * tx_len,
		.fwt_fc = MIN(no_response_fc,
			      nfcs_rf_limit(rf, NFCS_RF_LIMIT_FWT_FC_MAX, NFCS_TECH_A)),
		.rx = &buf[NFCS_DIG_ISODEP_BLOCK_MAX],
		.rx_cap = NFCS_DIG_ISODEP_BLOCK_MAX,
	};
	int ret;

	ret = nfcs_dig_nfca_frame(rf, cancel, &frame);
	/* The block is dumped after the transmit, not before it (Architecture section 9). */
	LOG_HEXDUMP_DBG(buf, tx_len, "isodep tx");
	LOG_DBG("isodep: waited %u fc for the answer", frame.fwt_fc);
	if (ret != 0) {
		LOG_DBG("isodep: no usable answer (%d)", ret);
		return ret;
	}

	/*
	 * rf.h passes an answer of fewer than 8 bits back whole, with no CRC_A:
	 * a block is whole bytes and CRC_A (Digital 2.3 Req 16.1.4.1), so it is
	 * damage, as is an answer with no byte besides the CRC_A.
	 */
	if (((frame.rx_bits % 8U) != 0U) || (frame.rx_bits == 0U)) {
		LOG_DBG("isodep: answer of %zu bits (Transmission Error)", frame.rx_bits);
		return -EBADMSG;
	}

	LOG_HEXDUMP_DBG(&buf[NFCS_DIG_ISODEP_BLOCK_MAX], frame.rx_bits / 8U, "isodep rx");
	*rx_len = frame.rx_bits / 8U;

	return 0;
}

/*
 * Sleep @p fc carrier periods (Sleeps, file comment of the header): a busy
 * wait below 1 ms, else takes of @p wake until a timepoint of the wait rounded
 * up to whole ticks plus one tick. @p cancel is read after the sleep and
 * after every take. 0, or -ECANCELED.
 */
static int sleep_fc(const atomic_t *cancel, struct k_sem *wake, uint32_t fc)
{
	uint32_t us = NFCS_DIG_NFCA_FC_TO_US(fc);
	k_timepoint_t until;

	if (us < BUSY_WAIT_MAX_US) {
		k_busy_wait(us);
		if (atomic_get(cancel) != 0) {
			LOG_DBG("isodep: sleep of %u us ended: cancelled", us);
			return -ECANCELED;
		}
		return 0;
	}

	until = sys_timepoint_calc(K_TICKS(k_us_to_ticks_ceil64(us) + 1U));
	while (atomic_get(cancel) == 0) {
		if (sys_timepoint_expired(until)) {
			return 0;
		}
		(void)k_sem_take(wake, sys_timepoint_timeout(until));
	}

	LOG_DBG("isodep: sleep of %u us ended: cancelled", us);

	return -ECANCELED;
}

int nfcs_dig_isodep_activate(const struct nfcs_rf *rf, const atomic_t *cancel, struct k_sem *wake,
			     struct nfcs_dig_isodep *s, uint8_t *buf, size_t buf_size)
{
	struct nfcs_dig_isodep_ats ats;
	uint32_t sfgt;
	size_t rx_len = 0U;
	int ret;

	if (buf_size < NFCS_DIG_ISODEP_BUF_SIZE) {
		LOG_DBG("RATS: buffer of %zu bytes, %u needed", buf_size,
			(unsigned int)NFCS_DIG_ISODEP_BUF_SIZE);
		return -EINVAL;
	}

	/* Step 1: Digital 2.3 Tables 54 and 55. */
	buf[0] = NFCS_DIG_ISODEP_RATS_CMD;
	buf[1] = NFCS_DIG_ISODEP_RATS_PARAM;

	ret = block_frame(rf, cancel, buf, NFCS_DIG_ISODEP_RATS_LEN, NFCS_DIG_ISODEP_RATS_WAIT_FC,
			  &rx_len);

	/* Step 2: a frame longer than FSD is a Syntax Error (Req 14.6.1.4). */
	if (ret == -EMSGSIZE) {
		LOG_DBG("RATS: ATS longer than FSD (Protocol Error)");
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("RATS: no ATS (%d)", ret);
		return ret;
	}

	/* Step 3. */
	ret = nfcs_dig_isodep_ats_parse(&buf[NFCS_DIG_ISODEP_BLOCK_MAX], rx_len, &ats);
	if (ret != 0) {
		LOG_DBG("RATS: ATS refused (%d)", ret);
		return ret;
	}

	/* Step 4: SFGT + Delta SFGT after the ATS (Req 14.8.2.1). */
	sfgt = nfcs_dig_isodep_sfgt_fc(ats.sfgi);
	if (sfgt != 0U) {
		LOG_DBG("RATS: SFGI %u, waiting %u fc before the first block", ats.sfgi, sfgt);
		ret = sleep_fc(cancel, wake, sfgt);
		if (ret != 0) {
			return ret;
		}
	}

	/*
	 * Step 5, written only after the SFGT sleep, so that @p s stays untouched
	 * on an error, a cancel during the sleep included.
	 */
	s->fwt_fc = nfcs_dig_isodep_fwt_fc(ats.fwi);
	s->fsc = ats.fsc;
	s->bn = 0U;
	s->dead = false;
	/* TL is ats[0] and counts itself (Req 14.6.2.4); the rest from T0 on, cut to fit. */
	s->ats_len = (uint8_t)MIN(rx_len - 1U, (size_t)NFCS_ISO_DEP_ATS_MAX);
	(void)memcpy(s->ats, &buf[NFCS_DIG_ISODEP_BLOCK_MAX + 1U], s->ats_len);

	LOG_DBG("RATS: activated, FWT %u fc, FSC %u, block number 0", s->fwt_fc, s->fsc);

	return 0;
}

/* The exchange's phase, what the reader sent last, and the events of the decision table. */
enum xchg_phase {
	PH_SEND,
	PH_RECV,
};

enum xchg_last {
	LAST_I,
	LAST_NAK,
	LAST_ACK,
	LAST_WTX,
};

enum xchg_event {
	EV_IV0,
	EV_IV1,
	EV_IVX,
	EV_AKE,
	EV_AKX,
	EV_NAK,
	EV_WTX,
	EV_DSL,
	EV_PE,
	EV_TE,
	EV_TO,
};

static const char *const phase_name[(size_t)PH_RECV + 1U] = {
	[PH_SEND] = "SEND",
	[PH_RECV] = "RECV",
};

static const char *const last_name[(size_t)LAST_WTX + 1U] = {
	[LAST_I] = "I",
	[LAST_NAK] = "NAK",
	[LAST_ACK] = "ACK",
	[LAST_WTX] = "WTX",
};

static const char *const event_name[(size_t)EV_TO + 1U] = {
	[EV_IV0] = "IV0", [EV_IV1] = "IV1", [EV_IVX] = "IVX", [EV_AKE] = "AK=",
	[EV_AKX] = "AKX", [EV_NAK] = "NAK", [EV_WTX] = "WTX", [EV_DSL] = "DSL",
	[EV_PE] = "PE",   [EV_TE] = "TE",   [EV_TO] = "TO",
};

/* A row of the table asks for one more frame: the block is built in buf. */
#define XCHG_MORE 1

/* What one exchange keeps between its frames. */
struct xchg {
	const struct nfcs_rf *rf;
	const atomic_t *cancel;
	struct nfcs_dig_isodep *s;
	struct nfcs_xfer *xfer;
	uint8_t *buf;
	/** D: the end of the budget, checked before every frame after the first. */
	k_timepoint_t deadline;
	/** A frame of this exchange was handed to the radio. */
	bool sent;
	/**
	 * The block in buf is the S(WTX) response to the first request after an
	 * I-block or R-block of the reader, sent whatever D says (Req 16.2.5.2).
	 */
	bool wtx_owed;
	/** Command bytes before cur, and cur's INF bytes and chaining bit. */
	size_t off;
	size_t cur_len;
	bool cur_ch;
	/** Bytes of the block in buf, and the protocol's wait after it. */
	size_t tx_len;
	uint32_t wait_fc;
	/** Answer bytes copied to xfer->rx; set once one did not fit. */
	size_t copied;
	bool overflow;
	/** Card I-blocks of this answer so far, and whether the cap on them ended the call. */
	size_t ablocks;
	bool capped;
	uint8_t k_i;
	uint8_t k_nak;
	uint8_t k_ack;
	uint8_t k_wtx;
	uint8_t phase;
	uint8_t last;
	/** Phase and LAST when the event came, for the debug line of its row. */
	uint8_t ev_phase;
	uint8_t ev_last;
	/** The card's block of the last frame, when it parsed. */
	struct nfcs_dig_isodep_block blk;
};

static void row(const struct xchg *x, enum xchg_event ev, const char *action)
{
	LOG_DBG("isodep %s, last %s, %s: %s; now %s, last %s (bn %u, kI %u, kNAK %u, kACK %u, "
		"kWTX %u)",
		phase_name[x->ev_phase], last_name[x->ev_last], event_name[ev], action,
		phase_name[x->phase], last_name[x->last], x->s->bn, x->k_i, x->k_nak, x->k_ack,
		x->k_wtx);
}

/* cur, the I-block at x->off with the reader's number, built in buf (Reqs 16.2.3.2, 16.2.3.4). */
static void build_i(struct xchg *x)
{
	size_t inf_max = NFCS_DIG_ISODEP_INF_MAX(x->s->fsc);
	size_t rem = x->xfer->tx_len - x->off;

	x->cur_ch = rem > inf_max;
	x->cur_len = x->cur_ch ? inf_max : rem;
	x->buf[0] = nfcs_dig_isodep_pcb_i(x->cur_ch, x->s->bn);
	(void)memcpy(&x->buf[1], &x->xfer->tx[x->off], x->cur_len);
	x->tx_len = 1U + x->cur_len;
	x->wait_fc = NFCS_DIG_ISODEP_BLOCK_WAIT_FC(x->s->fwt_fc);
	x->last = LAST_I;
	x->wtx_owed = false;
}

/* R(ACK) or R(NAK) with the reader's number. */
static void build_r(struct xchg *x, bool nak)
{
	x->buf[0] = nfcs_dig_isodep_pcb_r(nak, x->s->bn);
	x->tx_len = 1U;
	x->wait_fc = NFCS_DIG_ISODEP_BLOCK_WAIT_FC(x->s->fwt_fc);
	x->last = nak ? LAST_NAK : LAST_ACK;
	x->wtx_owed = false;
}

/*
 * The S(WTX) response to the request just parsed: 00b and its WTXM (Req
 * 16.2.2.12). It is owed, whatever D says, when the reader's last frame was an
 * I-block or R-block: the request is then the first after it (Req 16.2.5.2).
 */
static void build_wtx(struct xchg *x)
{
	uint32_t temp = nfcs_dig_isodep_fwt_temp_fc(x->s->fwt_fc, x->blk.wtxm);

	x->wtx_owed = (x->last != LAST_WTX);

	x->buf[0] = NFCS_DIG_ISODEP_WTX;
	x->buf[1] = FIELD_PREP(NFCS_DIG_ISODEP_WTX_WTXM, x->blk.wtxm);
	x->tx_len = NFCS_DIG_ISODEP_WTX_LEN;
	/* Req 16.3.2.1: FWT_TEMP after the response. */
	x->wait_fc = NFCS_DIG_ISODEP_BLOCK_WAIT_FC(temp);
	x->last = LAST_WTX;
	LOG_DBG("isodep: S(WTX) WTXM %u, FWT_TEMP %u fc", x->blk.wtxm, temp);
}

static void toggle(struct xchg *x)
{
	/* Req 16.2.4.3. */
	x->s->bn ^= 1U;
}

/* INF of the card I-block just parsed, to xfer->rx; nothing more once one does not fit. */
static void copy_inf(struct xchg *x)
{
	struct nfcs_xfer *xfer = x->xfer;

	if (x->overflow) {
		return;
	}

	if (x->blk.inf_len > (xfer->rx_cap - x->copied)) {
		x->overflow = true;
		LOG_DBG("isodep: answer passes rx_cap %zu at %zu + %zu bytes, following the chain "
			"without copying",
			xfer->rx_cap, x->copied, x->blk.inf_len);
		return;
	}

	if (x->blk.inf_len != 0U) {
		(void)memcpy(&xfer->rx[x->copied], x->blk.inf, x->blk.inf_len);
		x->copied += x->blk.inf_len;
	}
}

/* The end of the answer: 0, or -EMSGSIZE if it did not fit. */
static int finish(struct xchg *x)
{
	if (x->overflow) {
		LOG_DBG("isodep: answer does not fit rx_cap %zu", x->xfer->rx_cap);
		return -EMSGSIZE;
	}

	x->xfer->rx_len = x->copied;
	x->xfer->rx_last_bits = 0U;
	LOG_DBG("isodep: answer of %zu bytes", x->copied);

	return 0;
}

/*
 * Send the block in buf with its whole protocol wait and name the event. 0
 * with *@p ev set; -ETIMEDOUT if this is not the first frame and D has
 * passed (nothing sent); -EIO, -ECANCELED or any other code of the radio as
 * it is.
 */
static int step(struct xchg *x, enum xchg_event *ev)
{
	struct nfcs_dig_isodep_block *b = &x->blk;
	size_t rx_len = 0U;
	int ret;

	/*
	 * The budget is checked between blocks, never inside a wait, and not for
	 * the S(WTX) response Req 16.2.5.2 makes the reader send (header).
	 */
	if (x->sent && sys_timepoint_expired(x->deadline)) {
		if (!x->wtx_owed) {
			LOG_DBG("isodep %s, last %s: timeout used up before the next frame",
				phase_name[x->phase], last_name[x->last]);
			return -ETIMEDOUT;
		}
		LOG_DBG("isodep %s: timeout used up, S(WTX) response sent all the same: first "
			"request after the reader's block (Req 16.2.5.2)",
			phase_name[x->phase]);
	}

	ret = block_frame(x->rf, x->cancel, x->buf, x->tx_len, x->wait_fc, &rx_len);
	/* nfcs_dig_nfca_frame() returns -ECANCELED only before it hands the frame on. */
	if (ret != -ECANCELED) {
		x->sent = true;
	}
	switch (ret) {
	case 0:
		break;
	case -EBADMSG:
		*ev = EV_TE;
		return 0;
	case -EMSGSIZE:
		/* A frame longer than FSD: a Syntax Error, Req 14.6.1.4. */
		*ev = EV_PE;
		return 0;
	case -ETIMEDOUT:
		*ev = EV_TO;
		return 0;
	case -ECANCELED:
		LOG_DBG("isodep %s, last %s: cancelled by abort() before the frame",
			phase_name[x->phase], last_name[x->last]);
		return ret;
	default:
		LOG_DBG("isodep: exchange ended by the radio (%d)", ret);
		return ret;
	}

	if (nfcs_dig_isodep_block_parse(&x->buf[NFCS_DIG_ISODEP_BLOCK_MAX], rx_len, b) != 0) {
		*ev = EV_PE;
		return 0;
	}

	switch (b->kind) {
	case NFCS_DIG_ISODEP_I:
		if (b->bn != x->s->bn) {
			*ev = EV_IVX;
		} else {
			*ev = b->chaining ? EV_IV1 : EV_IV0;
		}
		break;
	case NFCS_DIG_ISODEP_R_ACK:
		*ev = (b->bn == x->s->bn) ? EV_AKE : EV_AKX;
		break;
	case NFCS_DIG_ISODEP_R_NAK:
		*ev = EV_NAK;
		break;
	case NFCS_DIG_ISODEP_S_WTX:
		*ev = EV_WTX;
		break;
	default:
		*ev = EV_DSL;
		break;
	}

	return 0;
}

/*
 * Rows IV0 and IV1 of both phases, once SEND has checked cur.ch: the block
 * ends the answer, or R(ACK) asks for the next one (Req 16.2.3.1) in RECV.
 */
static int answer_row(struct xchg *x, enum xchg_event ev)
{
#ifndef CONFIG_NFC_STACK_DIGITAL_ISODEP_CHAINING
	/*
	 * Without chaining an answer of more than one block is not taken: the call
	 * ends dead, as with the cap below, with the card left inside its chain.
	 */
	if (ev == EV_IV1) {
		x->capped = true;
		row(x, ev, "chained answer, chaining not built: -EMSGSIZE, session dead");
		return -EMSGSIZE;
	}

	copy_inf(x);
	toggle(x);
	row(x, ev, "last block of the answer");
	return finish(x);
#else
	x->ablocks++;

	/*
	 * The cap on the blocks of one answer: rx_cap + 1. Every chaining block of
	 * a card carries INF (Req 16.2.3.3), so an answer that fits rx_cap is at
	 * most rx_cap chaining blocks and a last one; a chaining block that is
	 * more than that comes from a card whose answer does not fit either, and
	 * is not acknowledged: KNOWN DEPARTURE from Req 16.2.3.1 for that block
	 * only (header, Session). The card is left inside its chain: the call
	 * ends dead; the S(DESELECT) of the release is accepted at any time
	 * (ISO/IEC 14443-4:2018 7.6.7.1 b), 7.6.7.2).
	 */
	if ((ev == EV_IV1) && (x->ablocks > x->xfer->rx_cap)) {
		x->capped = true;
		row(x, ev,
		    "chaining block past the cap of rx_cap + 1 blocks: -EMSGSIZE, session dead");
		return -EMSGSIZE;
	}

	copy_inf(x);
	toggle(x);
	if (ev == EV_IV0) {
		row(x, ev, "last block of the answer");
		return finish(x);
	}
	build_r(x, false);
	x->phase = PH_RECV;
	x->k_ack = 0U;
	x->k_nak = 0U;
	x->k_wtx = 0U;
	row(x, ev, "block of a chained answer, R(ACK) (Req 16.2.3.1)");
	return XCHG_MORE;
#endif /* CONFIG_NFC_STACK_DIGITAL_ISODEP_CHAINING */
}

/* Phase SEND of the decision table. XCHG_MORE, or the code the call returns. */
static int send_row(struct xchg *x, enum xchg_event ev)
{
	switch (ev) {
	case EV_IV0:
	case EV_IV1:
#ifdef CONFIG_NFC_STACK_DIGITAL_ISODEP_CHAINING
		if (x->cur_ch) {
			row(x, ev, "I-block while the command's chain is open: -EPROTO");
			return -EPROTO;
		}
#endif
		return answer_row(x, ev);
	case EV_IVX:
		row(x, ev, "I-block with the wrong number: -EPROTO");
		return -EPROTO;
	case EV_AKE:
#ifdef CONFIG_NFC_STACK_DIGITAL_ISODEP_CHAINING
		if (!x->cur_ch) {
			row(x, ev, "R(ACK) for a block without chaining: -EPROTO (Req 16.2.5.5)");
			return -EPROTO;
		}
		toggle(x);
		x->off += x->cur_len;
		build_i(x);
		x->k_i = 1U;
		x->k_nak = 0U;
		x->k_wtx = 0U;
		row(x, ev, "next I-block of the command (Req 16.2.5.5)");
		return XCHG_MORE;
#else
		row(x, ev, "R(ACK) for a block without chaining: -EPROTO (Req 16.2.5.5)");
		return -EPROTO;
#endif
	case EV_AKX:
		if (x->k_i >= NFCS_DIG_ISODEP_I_SENDS_MAX) {
			row(x, ev, "I-block sent three times: -EPROTO (Req 16.2.5.4)");
			return -EPROTO;
		}
		build_i(x);
		x->k_i++;
		x->k_nak = 0U;
		x->k_wtx = 0U;
		row(x, ev, "I-block sent again (Req 16.2.5.3)");
		return XCHG_MORE;
	case EV_NAK:
		row(x, ev, "R(NAK) from the card: -EPROTO (Req 16.2.5.6)");
		return -EPROTO;
	case EV_WTX:
		build_wtx(x);
		x->k_nak = 0U;
		row(x, ev, "S(WTX) response (Reqs 16.2.5.2, 16.2.2.12)");
		return XCHG_MORE;
	case EV_DSL:
		row(x, ev, "S(DESELECT) in an exchange: -EPROTO");
		return -EPROTO;
	case EV_PE:
		row(x, ev, "Protocol Error: -EPROTO (Req 16.2.6.4)");
		return -EPROTO;
	default:
		/* EV_TE, EV_TO: Reqs 16.2.6.3 and 16.2.6.5; the code is that of the last error. */
		if (x->k_nak >= NFCS_DIG_ISODEP_N_RETRY_NAK + 1U) {
			row(x, ev, "error after the R(NAK)s: -EBADMSG for TE, -ETIMEDOUT for TO");
			return (ev == EV_TE) ? -EBADMSG : -ETIMEDOUT;
		}
		build_r(x, true);
		x->k_nak++;
		row(x, ev, "R(NAK) (Reqs 16.2.6.3, 16.2.6.5)");
		return XCHG_MORE;
	}
}

/* Phase RECV of the decision table. XCHG_MORE, or the code the call returns. */
static int recv_row(struct xchg *x, enum xchg_event ev)
{
	switch (ev) {
	case EV_IV0:
	case EV_IV1:
		return answer_row(x, ev);
	case EV_IVX:
		row(x, ev, "I-block with the wrong number: -EPROTO");
		return -EPROTO;
	case EV_AKE:
	case EV_AKX:
	case EV_NAK:
	case EV_DSL:
		row(x, ev, "block other than an I-block in the answer's chain: -EPROTO");
		return -EPROTO;
	case EV_WTX:
		build_wtx(x);
		x->k_nak = 0U;
		row(x, ev, "S(WTX) response (Reqs 16.2.5.2, 16.2.2.12)");
		return XCHG_MORE;
	case EV_PE:
		row(x, ev, "Protocol Error: -EPROTO (Reqs 16.2.6.4, 16.2.6.7)");
		return -EPROTO;
	default:
		break;
	}

	/*
	 * EV_TE, EV_TO; the code is that of the last error. After an R(NAK), and
	 * after an S(WTX) response (the last block received, the S(WTX) request,
	 * does not indicate chaining), the R(NAK) rows: Reqs 16.2.6.3 and 16.2.6.5.
	 */
	if ((x->ev_last == (uint8_t)LAST_NAK) || (x->ev_last == (uint8_t)LAST_WTX)) {
		if (x->k_nak >= NFCS_DIG_ISODEP_N_RETRY_NAK + 1U) {
			row(x, ev, "error after the R(NAK)s: -EBADMSG for TE, -ETIMEDOUT for TO");
			return (ev == EV_TE) ? -EBADMSG : -ETIMEDOUT;
		}
		build_r(x, true);
		x->k_nak++;
		row(x, ev, "R(NAK) (Reqs 16.2.6.3, 16.2.6.5)");
		return XCHG_MORE;
	}

	/* The R(ACK) rows, after an R(ACK): Reqs 16.2.6.6 and 16.2.6.8. */
	if (x->k_ack >= NFCS_DIG_ISODEP_N_RETRY_ACK + 1U) {
		row(x, ev, "error after the R(ACK)s: -EBADMSG for TE, -ETIMEDOUT for TO");
		return (ev == EV_TE) ? -EBADMSG : -ETIMEDOUT;
	}
	build_r(x, false);
	x->k_ack++;
	row(x, ev, "R(ACK) again (Reqs 16.2.6.6, 16.2.6.8)");
	return XCHG_MORE;
}

/*
 * The checks of the exchange, before anything is sent: 0 or the code the call
 * returns. Not inlined, so that the stack of their debug lines is not added
 * to that of the exchange's loop.
 */
static __noinline int xchg_check(const atomic_t *cancel, const struct nfcs_dig_isodep *s,
				 const struct nfcs_xfer *xfer, size_t buf_size)
{
	if ((xfer->flags & NFCS_XFER_NO_RX) != 0U) {
		LOG_DBG("isodep: NFCS_XFER_NO_RX, an I-block is always answered (Req 16.2.5.8)");
		return -EINVAL;
	}
	/*
	 * Every exchange has a finite budget (ARCHITECTURE-target, Timing): a card
	 * that never ends its answer must not hold the reader. K_NO_WAIT is no
	 * budget either (xfer.h).
	 */
	if (K_TIMEOUT_EQ(xfer->timeout, K_FOREVER) || K_TIMEOUT_EQ(xfer->timeout, K_NO_WAIT)) {
		LOG_DBG("isodep: timeout K_FOREVER or K_NO_WAIT, a finite budget is needed");
		return -EINVAL;
	}
	if (xfer->tx_len > NFCS_DIG_ISODEP_MAX_XFER) {
		LOG_DBG("isodep: command of %zu bytes, at most %u", xfer->tx_len,
			NFCS_DIG_ISODEP_MAX_XFER);
		return -EMSGSIZE;
	}
#ifndef CONFIG_NFC_STACK_DIGITAL_ISODEP_CHAINING
	/* A command of more than one block needs chaining. */
	if (xfer->tx_len > NFCS_DIG_ISODEP_INF_MAX(s->fsc)) {
		LOG_DBG("isodep: command of %zu bytes, one block holds %u, chaining not built",
			xfer->tx_len, (unsigned int)NFCS_DIG_ISODEP_INF_MAX(s->fsc));
		return -EMSGSIZE;
	}
#endif
	if (buf_size < NFCS_DIG_ISODEP_BUF_SIZE) {
		LOG_DBG("isodep: buffer of %zu bytes, %u needed", buf_size,
			(unsigned int)NFCS_DIG_ISODEP_BUF_SIZE);
		return -EINVAL;
	}
	if (atomic_get(cancel) != 0) {
		LOG_DBG("isodep: cancelled, nothing sent");
		return -ECANCELED;
	}
	if (s->dead) {
		LOG_DBG("isodep: session dead since a failed exchange, nothing sent; release the "
			"target");
		return -EPROTO;
	}

	return 0;
}

/* The frames of one exchange, from the first I-block to the code the call returns. */
static int xchg_run(struct xchg *x)
{
	enum xchg_event ev;
	int ret;

	while (true) {
		ret = step(x, &ev);
		if (ret != 0) {
			return ret;
		}
		x->ev_phase = x->phase;
		x->ev_last = x->last;

		/* TO after an S(WTX) response: Req 16.2.6.5, nISODEP,RETRY,WTX resent responses. */
		if ((ev == EV_TO) && (x->last == LAST_WTX)) {
			x->k_wtx++;
			if (x->k_wtx >= NFCS_DIG_ISODEP_N_RETRY_WTX + 1U) {
				row(x, ev,
				    "third Timeout Error after an S(WTX) response: -ETIMEDOUT");
				return -ETIMEDOUT;
			}
		}

		ret = (x->phase == (uint8_t)PH_SEND) ? send_row(x, ev) : recv_row(x, ev);
		if (ret != XCHG_MORE) {
			return ret;
		}
	}
}

int nfcs_dig_isodep_exchange(const struct nfcs_rf *rf, const atomic_t *cancel,
			     struct nfcs_dig_isodep *s, struct nfcs_xfer *xfer, uint8_t *buf,
			     size_t buf_size)
{
	struct xchg x = {
		.rf = rf,
		.cancel = cancel,
		.s = s,
		.xfer = xfer,
		.buf = buf,
	};
	int ret;

	/* Checks, nothing sent on failure. */
	ret = xchg_check(cancel, s, xfer, buf_size);
	if (ret != 0) {
		return ret;
	}

	/* Budget: D at the start of the call. */
	x.deadline = sys_timepoint_calc(xfer->timeout);

	/* The start: SEND, the first I-block, LAST = I, kI = 1. */
	x.phase = PH_SEND;
	build_i(&x);
	x.k_i = 1U;
	LOG_DBG("isodep: command of %zu bytes, FSC %u, bn %u", xfer->tx_len, s->fsc, s->bn);

	ret = xchg_run(&x);

	/*
	 * A failed exchange that put a frame out ends the session (header,
	 * "Session"), -EMSGSIZE for an answer that did not fit rx_cap excepted,
	 * but not when the cap on the blocks of the answer ended the call.
	 */
	if (x.sent && (ret != 0) && ((ret != -EMSGSIZE) || x.capped)) {
		s->dead = true;
		LOG_DBG("isodep: exchange failed (%d) after a frame went out: session dead until "
			"the target is released",
			ret);
	}

	return ret;
}

int nfcs_dig_isodep_deselect(const struct nfcs_rf *rf, const atomic_t *cancel, uint8_t *buf,
			     size_t buf_size)
{
	struct nfcs_dig_isodep_block b;
	size_t rx_len = 0U;
	int ret;

	if (buf_size < NFCS_DIG_ISODEP_BUF_SIZE) {
		LOG_DBG("DESELECT: buffer of %zu bytes, %u needed", buf_size,
			(unsigned int)NFCS_DIG_ISODEP_BUF_SIZE);
		return -EINVAL;
	}

	/* Digital 2.3 Req 16.2.7.1, Table 77; sent once (header). */
	buf[0] = NFCS_DIG_ISODEP_DESELECT;

	ret = block_frame(rf, cancel, buf, 1U, NFCS_DIG_ISODEP_DESELECT_WAIT_FC, &rx_len);
	if (ret == -EMSGSIZE) {
		LOG_DBG("DESELECT: response longer than FSD (Protocol Error)");
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("DESELECT: no usable response (%d)", ret);
		return ret;
	}

	/* Req 16.2.7.2; any other block is a Protocol Error (header). */
	ret = nfcs_dig_isodep_block_parse(&buf[NFCS_DIG_ISODEP_BLOCK_MAX], rx_len, &b);
	if (ret != 0) {
		LOG_DBG("DESELECT: response refused (%d)", ret);
		return ret;
	}
	if (b.kind != NFCS_DIG_ISODEP_S_DESELECT) {
		LOG_DBG("DESELECT: answered with a block of kind %d (Protocol Error)", b.kind);
		return -EPROTO;
	}

	LOG_DBG("DESELECT: response received, card in SLEEP_A");

	return 0;
}
