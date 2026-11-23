/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Text RTD 1.0 (NFCForum-TS-RTD_Text_1.0, 2006-07-24) section 3.3, Table 3;
 *          NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0, 2006-07-24) section 3.2.2, Table 3;
 *          NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) section 3.2.9;
 *          include/nfc_stack/ndef_wkt.h (the contract under test)
 */

/** @file Constants typed from the documents and a raw payload writer, for the ndef_wkt suites. */

#ifndef NFC_STACK_TEST_NDEF_WKT_COMMON_H_
#define NFC_STACK_TEST_NDEF_WKT_COMMON_H_

#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/ndef_wkt.h>

/* Status byte of a Text payload: bit 7 the encoding, bit 6 RFU. TEXT Table 3. */
#define DOC_TEXT_UTF16     0x80U
#define DOC_TEXT_RFU       0x40U
/* Bits 5..0 hold the language code length: mask 0x3F. TEXT 3.3, Table 3. */
#define DOC_TEXT_LANG_MASK 0x3FU
#define DOC_TEXT_LANG_MAX  63U

/* Identifier codes 0x00 to 0x23 have a string; 0x24 to 0xFF are RFU. URI 3.2.2, Table 3. */
#define DOC_URI_CODES    36U
#define DOC_URI_RFU_LOW  0x24U
/* URI field octets 0 to 31 make a record one to discard. URI 3.2.3. */
#define DOC_URI_CTRL_MAX 0x1FU

/* Largest PAYLOAD_LENGTH: 32 bits. NDEF 3.2.9. */
#define DOC_PAYLOAD_MAX 0xFFFFFFFFULL

/* A value the tests fill buffers and result structures with before a call. */
#define TEST_SENTINEL 0xA5U

/* Size of the test buffers. */
#define TEST_BUF 160U

/**
 * The strings of URI Table 3, indexed by identifier code, typed from the
 * printed table (URI 3.2.2, printed pages 5 and 6). Index 0 is "": no
 * prepending (URI 3.2.2).
 */
extern const char *const doc_uri_prefix[DOC_URI_CODES];

/** A payload written octet by octet, with no rule applied. */
struct raw_pl {
	/** The octets. */
	uint8_t b[TEST_BUF];
	/** How many are written. */
	size_t n;
};

/** Start an empty payload. */
void raw_init(struct raw_pl *p);

/** Append one octet. */
void raw_byte(struct raw_pl *p, uint8_t v);

/** Append @p n octets from @p d. */
void raw_bytes(struct raw_pl *p, const void *d, size_t n);

/** Append the octets of the C string @p s, without its NUL. */
void raw_str(struct raw_pl *p, const char *s);

/** Append @p n copies of @p v. */
void raw_fill(struct raw_pl *p, uint8_t v, size_t n);

#endif /* NFC_STACK_TEST_NDEF_WKT_COMMON_H_ */
