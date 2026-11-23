/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.5 to 7.9 (Tables 24 to 40),
 *          15.6 (Tables 65 to 73), 15.8 and Appendix B.3 (Table 110), B.8 (Table 115);
 *          ISO/IEC 14443-3:2018 clauses 7.7 to 7.12 (REQB/WUPB, Slot-MARKER, ATQB, ATTRIB,
 *          HLTB)
 */

/**
 * @file
 * @brief NFC-B commands and responses of the poller, as bytes.
 *
 * Builders and parsers for ALLB_REQ and SENSB_REQ, SENSB_RES, SLOT_MARKER,
 * SLPB_REQ and SLPB_RES, ATTRIB and its answer, with the frame waiting
 * times that go with them. Pure functions: no radio, no state. The bytes
 * are the payload of the frame (Digital 2.3 section 7.4): the radio adds
 * and checks CRC_B. ISO/IEC 14443-3 names: REQB, WUPB, ATQB, HLTB (Digital
 * 2.3 Table 24 NOTE).
 *
 * Times are in carrier periods (1/fc), as rf.h takes them.
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_NFCB_H_
#define NFC_STACK_BACKEND_DIGITAL_NFCB_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** First byte of ALLB_REQ and SENSB_REQ. Digital 2.3 Table 25; ISO 14443-3 7.7.2 (APf). */
#define NFCS_DIG_NFCB_REQ_CMD    0x05U
/** Length of ALLB_REQ and SENSB_REQ. Digital 2.3 Table 25. */
#define NFCS_DIG_NFCB_REQ_LEN    3U
/** PARAM b4: ALLB_REQ (1b) or SENSB_REQ (0b). Digital 2.3 Table 26. */
#define NFCS_DIG_NFCB_PARAM_ALLB 0x08U
/** PARAM b5: extended SENSB_RES supported. Digital 2.3 Table 26. */
#define NFCS_DIG_NFCB_PARAM_EXT  0x10U
/** PARAM b3 to b1: NI. Digital 2.3 Table 26. */
#define NFCS_DIG_NFCB_PARAM_NI   0x07U
/** Largest NI defined: 16 slots. Digital 2.3 Table 27. */
#define NFCS_DIG_NFCB_NI_MAX     4U
/** AFI the poller sends: all application families. Digital 2.3 Req 7.6.1.3. */
#define NFCS_DIG_NFCB_AFI_ALL    0x00U

/** First byte of SENSB_RES. Digital 2.3 Table 28; ISO 14443-3 7.9.1. */
#define NFCS_DIG_NFCB_SENSB_RES   0x50U
/** SENSB_RES without and with the extended byte. Digital 2.3 Table 28. */
#define NFCS_DIG_NFCB_SENSB_LEN   12U
#define NFCS_DIG_NFCB_SENSB_LEN_X 13U
/** NFCID0 length. Digital 2.3 Req 7.6.2.4. */
#define NFCS_DIG_NFCB_NFCID0_LEN  4U
/** Application Data length. Digital 2.3 Table 28 (bytes 6 to 9). */
#define NFCS_DIG_NFCB_APP_LEN     4U

/** SLOT_MARKER: low nibble of Apn. Digital 2.3 section 7.7.1 (Apn); ISO 14443-3 7.8.2. */
#define NFCS_DIG_NFCB_APN_LOW 0x05U

/** First byte of SLPB_REQ, and its length. Digital 2.3 Table 39; ISO 14443-3 7.12. */
#define NFCS_DIG_NFCB_SLPB_REQ 0x50U
#define NFCS_DIG_NFCB_SLPB_LEN 5U
/** SLPB_RES. Digital 2.3 Table 40. */
#define NFCS_DIG_NFCB_SLPB_RES 0x00U

/** First byte of ATTRIB, and its length without an INF field. Digital 2.3 Table 65. */
#define NFCS_DIG_NFCB_ATTRIB     0x1DU
#define NFCS_DIG_NFCB_ATTRIB_LEN 9U
/** Largest DID the poller may assign. Digital 2.3 Req 15.6.1.26. */
#define NFCS_DIG_NFCB_DID_MAX    14U
/** FSDI of FSD 256 = FSDT4BT,MIN, the poller's smallest allowed. Tables 68, 115. */
#define NFCS_DIG_NFCB_FSDI_MIN   8U
/** Largest FSCI defined; above it is RFU, read as Ch. Digital 2.3 Table 32, Req 7.6.2.20. */
#define NFCS_DIG_NFCB_FSCI_MAX   0x0CU
/** Largest FWI defined; 15 is RFU, read as 4. Digital 2.3 section 7.6.2 FWI, Req 7.6.2.28. */
#define NFCS_DIG_NFCB_FWI_MAX    14U
#define NFCS_DIG_NFCB_FWI_RFU_AS 4U

/** FWTB,SENSB, poll value: the wait for SENSB_RES. Digital 2.3 Req 7.9.1.5, Table 110. */
#define NFCS_DIG_NFCB_FWT_SENSB_FC   7680U
/** delta FWTB, poll value, added to FWT. Digital 2.3 Req 7.9.1.3, Table 110. */
#define NFCS_DIG_NFCB_DFWT_FC        49152U
/** FWTT4BT,ACTIVATION, poll value. Digital 2.3 Req 15.8.2.1, Table 115. */
#define NFCS_DIG_NFCB_FWT_ACT_FC     71680U
/** FWT unit: FWT = (256 x 16 / fc) x 2^FWI. Digital 2.3 section 7.9.1. */
#define NFCS_DIG_NFCB_FWT_UNIT_FC    (256U * 16U)
/** delta SFGT unit: 384 x 2^SFGI. Digital 2.3 section 15.8.3. */
#define NFCS_DIG_NFCB_DSFGT_UNIT_FC  384U
/** TR2B,MIN,DEFAULT, poll value. Digital 2.3 Req 7.6.2.23, Table 110. */
#define NFCS_DIG_NFCB_TR2_DEFAULT_FC 6780U
/** GTB: unmodulated carrier before the first ALLB_REQ or SENSB_REQ. Table 110. */
#define NFCS_DIG_NFCB_GT_US          5000U
/** FDTB,PP,MIN, poll value: after SENSB_REQ, ALLB_REQ or the last SLOT_MARKER. Table 110. */
#define NFCS_DIG_NFCB_FDT_PP_US      5100U

/** A SENSB_RES, decoded. RFU values already replaced as Digital 2.3 7.6.2 asks. */
struct nfcs_dig_nfcb_sensb {
	uint8_t nfcid0[NFCS_DIG_NFCB_NFCID0_LEN];
	uint8_t app_data[NFCS_DIG_NFCB_APP_LEN];
	/** Bit_Rate_Capability; 00h when b4 was set (Req 7.6.2.14). */
	uint8_t bit_rates;
	/** FSCI, RFU read as Ch (Req 7.6.2.20), and the FSC it codes (Table 32). */
	uint8_t fsci;
	uint16_t fsc;
	/** Protocol_Type b3 to b1 (Table 33). */
	uint8_t protocol_type;
	/** Configured for the Type 4B Tag Platform: Protocol_Type b1 (Table 33). */
	bool t4b;
	/** Minimum TR2B coded in Protocol_Type (Table 34), in 1/fc. */
	uint32_t tr2_fc;
	/** FWI, RFU read as 4 (Req 7.6.2.28). */
	uint8_t fwi;
	/** ADC (Table 35) and FO (Table 36), two bits each. */
	uint8_t adc;
	uint8_t fo;
	/** The extended byte was present (Table 28), and its SFGI, RFU read as 0 (Req 7.6.2.35). */
	bool ext;
	uint8_t sfgi;
};

/** FO b1: DID supported. Digital 2.3 Table 36. */
#define NFCS_DIG_NFCB_FO_DID 0x01U
/** FO b2: NAD supported. Digital 2.3 Table 36. */
#define NFCS_DIG_NFCB_FO_NAD 0x02U

/**
 * @brief Build ALLB_REQ or SENSB_REQ.
 *
 * @param buf  At least NFCS_DIG_NFCB_REQ_LEN bytes.
 * @param allb true for ALLB_REQ (WUPB), false for SENSB_REQ (REQB).
 * @param ni   Number of slots identifier, 0 to NFCS_DIG_NFCB_NI_MAX (Table 27).
 * @param ext  Announce the extended SENSB_RES (PARAM b5).
 *
 * @return NFCS_DIG_NFCB_REQ_LEN, or 0 for an NI above the maximum.
 */
size_t nfcs_dig_nfcb_req(uint8_t *buf, bool allb, uint8_t ni, bool ext);

/** Number of slots NI codes: 1, 2, 4, 8 or 16 (Digital 2.3 Table 27). */
static inline uint8_t nfcs_dig_nfcb_slots(uint8_t ni)
{
	return (uint8_t)(1U << ni);
}

/**
 * @brief SLOT_MARKER for slot @p slot (2 to 16). Digital 2.3 Table 38.
 *
 * @return The Apn byte, or 0 for a slot outside 2 to 16.
 */
uint8_t nfcs_dig_nfcb_slot_marker(uint8_t slot);

/**
 * @brief Decode a SENSB_RES.
 *
 * Valid: 12 or 13 bytes (13 is taken whatever PARAM b5 said, Digital 2.3
 * NOTE under Req 7.6.2.1) and byte 1 50h (Table 28). Protocol_Type b4 set
 * is refused: the poller does not go on with such a listener (Req
 * 7.6.2.25). Any NFCID0, Application Data, ADC b3 and FO are taken
 * (Reqs 7.6.2.3, 7.6.2.6, 7.6.2.29, 7.6.2.31).
 *
 * @retval 0        Decoded into @p out.
 * @retval -EPROTO  Not a valid SENSB_RES, or Protocol_Type b4 set.
 */
int nfcs_dig_nfcb_sensb_parse(const uint8_t *rx, size_t len, struct nfcs_dig_nfcb_sensb *out);

/** FWT for @p fwi plus delta FWTB, the wait after any frame but REQ and SLOT_MARKER (7.9.1.3). */
uint32_t nfcs_dig_nfcb_fwt_fc(uint8_t fwi);

/**
 * @brief Build SLPB_REQ for @p nfcid0. Digital 2.3 Table 39.
 *
 * @return NFCS_DIG_NFCB_SLPB_LEN.
 */
size_t nfcs_dig_nfcb_slpb_req(uint8_t *buf, const uint8_t nfcid0[NFCS_DIG_NFCB_NFCID0_LEN]);

/** @retval 0 a SLPB_RES (one byte 00h, Table 40); @retval -EPROTO otherwise. */
int nfcs_dig_nfcb_slpb_check(const uint8_t *rx, size_t len);

/**
 * @brief Build ATTRIB without a Higher layer INF field.
 *
 * Param 1 00h: default minimum TR0B and TR1B, no SoS or EoS suppression
 * (Table 66; chosen: the poller asks for nothing it would have to handle).
 * Param 2: D = 1 both ways (Tables 69, 70; Digital 2.3 defines no higher
 * NFC-B rate, NOTE under Req 7.6.2.14) and @p fsdi. Param 3: Protocol_Type
 * b3 to b1 of @p res (Req 15.6.1.23). Param 4: @p did, or 0 when @p res
 * does not announce DID (Req 15.6.1.26).
 *
 * @param fsdi NFCS_DIG_NFCB_FSDI_MIN to Ch (Req 15.6.1.19, Table 68).
 * @param did  0 to NFCS_DIG_NFCB_DID_MAX.
 *
 * @return NFCS_DIG_NFCB_ATTRIB_LEN, or 0 for an @p fsdi or @p did out of range.
 */
size_t nfcs_dig_nfcb_attrib(uint8_t *buf, const struct nfcs_dig_nfcb_sensb *res, uint8_t fsdi,
			    uint8_t did);

/** The DID ATTRIB carries for @p did and @p res (Param 4, Req 15.6.1.26). */
uint8_t nfcs_dig_nfcb_attrib_did(const struct nfcs_dig_nfcb_sensb *res, uint8_t did);

/** The wait for the ATTRIB Response (Digital 2.3 Reqs 7.9.1.3 and 15.8.2.1). */
uint32_t nfcs_dig_nfcb_attrib_fwt_fc(const struct nfcs_dig_nfcb_sensb *res);

/**
 * @brief The least time from the end of the ATTRIB Response to the next frame,
 *        in 1/fc: SFGT + delta SFGT when an extended SENSB_RES gave an SFGI other
 *        than 0, else FDTB,POLL,MIN = TR2B,MIN (Digital 2.3 Reqs 15.8.3.1,
 *        15.8.3.3, 7.6.2.23, section 7.9.3).
 */
uint32_t nfcs_dig_nfcb_after_attrib_fc(const struct nfcs_dig_nfcb_sensb *res);

/**
 * @brief Check the ATTRIB Response.
 *
 * At least one byte; its low nibble must be the DID sent (Req 15.6.2.5). A
 * Higher layer Response after it is allowed and ignored (Req 15.6.2.8).
 *
 * @param mbli Out: MBLI, the high nibble (Req 15.6.2.6: any value).
 *
 * @retval 0       Valid.
 * @retval -EPROTO Empty, or another DID.
 */
int nfcs_dig_nfcb_attrib_check(const uint8_t *rx, size_t len, uint8_t did, uint8_t *mbli);

#endif /* NFC_STACK_BACKEND_DIGITAL_NFCB_H_ */
