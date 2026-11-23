/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.3.1, 2.3.3, 3.2 to
 *          3.2.11, Figures 3 and 4, Table 1; include/nfc_stack/ndef.h (the contract under test)
 */

/** @file Helpers and the hand-written vectors shared by the NDEF codec suites. */

#ifndef NFC_STACK_TEST_NDEF_COMMON_H_
#define NFC_STACK_TEST_NDEF_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/ndef.h>

#include "ndef_raw.h"

/* Bits of the flags octet, as the raw writer defines them. NDEF 1.0 section 3.2, Figure 3. */
#define F_MB NDEF_RAW_MB
#define F_ME NDEF_RAW_ME
#define F_CF NDEF_RAW_CF
#define F_SR NDEF_RAW_SR
#define F_IL NDEF_RAW_IL

/* TNF values. NDEF 1.0 section 3.2.6, Table 1. */
#define DOC_TNF_EMPTY     0x00U
#define DOC_TNF_WKT       0x01U
#define DOC_TNF_MEDIA     0x02U
#define DOC_TNF_URI       0x03U
#define DOC_TNF_EXT       0x04U
#define DOC_TNF_UNKNOWN   0x05U
#define DOC_TNF_UNCHANGED 0x06U
#define DOC_TNF_RESERVED  0x07U

/* Largest TYPE, ID and short-layout payload: 255 octets. NDEF 1.0 section 4.3. */
#define DOC_FIELD_MAX 255U

/* Header octets: flags and TYPE_LENGTH, then 1 (SR) or 4 PAYLOAD_LENGTH octets. NDEF Figures 3, 4.
 */
#define DOC_HDR_SHORT  3U
#define DOC_HDR_NORMAL 6U

/* Size of the test buffers. */
#define TEST_BUF 2048U

/* A value no field of a result is set to by the code under test. */
#define TEST_SENTINEL 0xA5U

/*
 * The value of the guard bytes around a message in the tests of a buffer
 * changed after the check: no message byte of those tests has it, so a copy
 * that holds it has read outside the message.
 */
#define TEST_GUARD_BYTE 0xE7U

/**
 * One hand-written vector: a message written out byte by byte from NDEF
 * Figures 3 and 4, with what nfcs_ndef_iter_init() gives for it under the
 * rules of ndef.h. common.c cites the section each one rests on.
 */
struct ndef_vec {
	/** What it is. */
	const char *name;
	/** The bytes, written out by hand. */
	const uint8_t *bytes;
	/** Their number. */
	size_t len;
	/** Writes the same bytes with the raw writer. */
	void (*build)(struct ndef_raw *w);
	/** 0 when the message passes, else -EPROTO. */
	int ret;
	/** On -EPROTO: the fault, its offset and record index. On 0: the record count. */
	enum nfcs_ndef_fault fault;
	size_t offset;
	size_t record;
};

/** The parser vectors: messages that pass and one or more for each fault. */
extern const struct ndef_vec ndef_vecs[];
extern const size_t ndef_vec_count;

/**
 * The builder vectors: what nfcs_ndef_append() writes for one Empty record,
 * for two, and for a media record followed by an external record with an ID.
 */
extern const struct ndef_vec ndef_build_vecs[];
extern const size_t ndef_build_vec_count;

/** The payloads of the media record (16 octets) and the external record (3) of the third. */
extern const uint8_t two_text[16];
extern const uint8_t two_blob[3];

/**
 * Check that @p msg of @p len bytes is refused with -EPROTO and @p fault at
 * @p offset, record @p record, and that the walk it sets up is empty.
 */
void expect_fault(const uint8_t *msg, size_t len, enum nfcs_ndef_fault fault, size_t offset,
		  size_t record, const char *what);

/** Check that @p msg passes and holds @p records records. */
void expect_pass(const uint8_t *msg, size_t len, size_t records, const char *what);

/**
 * Check @p msg (it must pass) and walk it into @p recs, at most @p max.
 *
 * @return The number of records the walk gave.
 */
size_t walk(const uint8_t *msg, size_t len, struct nfcs_ndef_record *recs, size_t max);

/**
 * Write one record with MB, ME and SR set, TNF @p tnf, TYPE the @p type_len
 * octets at @p type, no ID and no payload, into @p buf, and give it as the
 * walk does.
 */
void one_record(uint8_t *buf, size_t cap, uint8_t tnf, const void *type, size_t type_len,
		struct nfcs_ndef_record *rec);

#endif /* NFC_STACK_TEST_NDEF_COMMON_H_ */
