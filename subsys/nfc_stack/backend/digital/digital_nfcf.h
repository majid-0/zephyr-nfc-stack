/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 8.4 (Figure 23, SoD and LEN),
 *          8.6 (Tables 42 to 48), 8.7.1 and Appendix B.4 (Table 111)
 */

/**
 * @file
 * @brief NFC-F commands and responses of the poller, as bytes.
 *
 * SENSF_REQ and SENSF_RES, with the LEN byte first as rf.h carries NFC-F
 * data (Digital 2.3 section 8.4: the SoD is LEN, which counts itself and the
 * payload; the radio adds and checks CRC_F). Pure functions.
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_NFCF_H_
#define NFC_STACK_BACKEND_DIGITAL_NFCF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** SENSF_REQ command code and its frame with LEN: 6 bytes. Digital 2.3 Table 42, section 8.4. */
#define NFCS_DIG_NFCF_SENSF_REQ  0x00U
#define NFCS_DIG_NFCF_REQ_LEN    6U
/** SENSF_RES response code. Digital 2.3 Table 45. */
#define NFCS_DIG_NFCF_SENSF_RES  0x01U
/** SENSF_RES with LEN, without and with RD: LEN 18 and 20. Digital 2.3 Table 45, section 8.4. */
#define NFCS_DIG_NFCF_RES_LEN    18U
#define NFCS_DIG_NFCF_RES_LEN_RD 20U
/** NFCID2 length. Digital 2.3 Table 45 (bytes 2 to 9). */
#define NFCS_DIG_NFCF_NFCID2_LEN 8U
/** SC for all devices. Digital 2.3 Req 8.6.1.5. */
#define NFCS_DIG_NFCF_SC_ALL     0xFFFFU
/** RC values. Digital 2.3 Table 43. */
#define NFCS_DIG_NFCF_RC_NONE    0x00U
#define NFCS_DIG_NFCF_RC_SC      0x01U
#define NFCS_DIG_NFCF_RC_ADV     0x02U
/** TSN for 1, 4 and 16 slots. Digital 2.3 Table 44. */
#define NFCS_DIG_NFCF_TSN_1      0x00U
#define NFCS_DIG_NFCF_TSN_4      0x03U
#define NFCS_DIG_NFCF_TSN_16     0x0FU
/** NFCID2 bytes 1 and 2 of an NFC-DEP device. Digital 2.3 Table 46. */
#define NFCS_DIG_NFCF_NFCDEP_ID0 0x01U
#define NFCS_DIG_NFCF_NFCDEP_ID1 0xFEU

/** TDELAY, TTIMESLOT, poll values. Digital 2.3 section 8.7.1, Table 111. */
#define NFCS_DIG_NFCF_TDELAY_FC (512U * 64U)
#define NFCS_DIG_NFCF_TSLOT_FC  (256U * 64U)
/** TR1F, the SoS, in bit durations. Digital 2.3 Table 111. */
#define NFCS_DIG_NFCF_TR1_BD    48U
/** GTF: unmodulated carrier before the first SENSF_REQ, in microseconds. Table 111. */
#define NFCS_DIG_NFCF_GT_US     20000U

/** A SENSF_RES, decoded. */
struct nfcs_dig_nfcf_sensf {
	uint8_t nfcid2[NFCS_DIG_NFCF_NFCID2_LEN];
	/** PAD0, PAD1, MRTICHECK, MRTIUPDATE, PAD2: bytes 10 to 17 (Table 45). */
	uint8_t pad[8];
	/** RD was present, and its two bytes (Table 45; Reqs 8.6.2.16, 8.6.2.18). */
	bool has_rd;
	uint8_t rd[2];
	/** NFCID2 starts 01FEh: NFC-DEP; any other value: Type 3 Tag Platform (Table 46). */
	bool nfc_dep;
};

/**
 * @brief Build SENSF_REQ with its LEN byte.
 *
 * @param sc  System Code, sent most significant byte first (chosen: as RD
 *            carries it, Req 8.6.2.17).
 * @param rc  00h to 02h (Table 43).
 * @param tsn One of the values of Table 44.
 *
 * @return NFCS_DIG_NFCF_REQ_LEN, or 0 for an RC or TSN Table 43 or 44 does not define.
 */
size_t nfcs_dig_nfcf_req(uint8_t *buf, uint16_t sc, uint8_t rc, uint8_t tsn);

/**
 * @brief Decode a SENSF_RES with its LEN byte.
 *
 * Valid: LEN equal to the bytes received, 18 or 20, response code 01h
 * (Table 45, section 8.4). RD after an RC of 00h is a Syntax Error (Req
 * 8.6.2.14); a SENSF_RES without RD after RC 01h or 02h is valid (Reqs
 * 8.6.2.16, 8.6.2.18). Any NFCID2 and PAD values are taken (Reqs 8.6.2.3,
 * 8.6.2.8).
 *
 * @param rc The RC of the SENSF_REQ answered.
 *
 * @retval 0       Decoded.
 * @retval -EPROTO Not a valid SENSF_RES.
 */
int nfcs_dig_nfcf_sensf_parse(const uint8_t *rx, size_t len, uint8_t rc,
			      struct nfcs_dig_nfcf_sensf *out);

/**
 * @brief The wait for the start of a SENSF_RES after a SENSF_REQ with @p tsn,
 *        at @p bd_fc carrier periods per bit: TDELAY + TSN x TTIMESLOT + TR1F,
 *        the latest a Listener in the last slot starts its SoS plus the SoS
 *        itself (Digital 2.3 Req 8.7.1.3 with 8.7.1.4; chosen: rf.h waits for
 *        the start of an answer, the SoF follows the SoS).
 */
uint32_t nfcs_dig_nfcf_sensf_fwt_fc(uint8_t tsn, uint32_t bd_fc);

#endif /* NFC_STACK_BACKEND_DIGITAL_NFCF_H_ */
