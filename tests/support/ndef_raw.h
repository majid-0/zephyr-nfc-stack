/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 3.1, 3.2 to 3.2.9,
 *          Figures 3 and 4
 */

/**
 * @file
 * @brief A raw NDEF record writer for tests.
 *
 * It writes the fields of NDEF Figure 3 and Figure 4 exactly as it is told,
 * with no rule of NDEF applied: any flags, any TNF, length fields that do not
 * match the bytes that follow, bytes after the last record. Tests use it to
 * make every input of the NDEF codec's parser, the forbidden ones included,
 * without using the codec itself.
 */

#ifndef NFC_STACK_TEST_NDEF_RAW_H_
#define NFC_STACK_TEST_NDEF_RAW_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bits of the flags octet. NDEF 1.0 section 3.2, Figure 3. */
#define NDEF_RAW_MB       0x80U
#define NDEF_RAW_ME       0x40U
#define NDEF_RAW_CF       0x20U
#define NDEF_RAW_SR       0x10U
#define NDEF_RAW_IL       0x08U
#define NDEF_RAW_TNF_MASK 0x07U

/** A writer over a buffer of the test. */
struct ndef_raw {
	/** The buffer. */
	uint8_t *buf;
	/** Its size. */
	size_t cap;
	/** Bytes written so far. */
	size_t len;
	/** Set when a write did not fit; nothing is written after that. */
	bool overflow;
};

/**
 * @brief Start writing at the beginning of @p buf.
 *
 * @param w   The writer.
 * @param buf The buffer.
 * @param cap Its size in bytes.
 */
void ndef_raw_init(struct ndef_raw *w, uint8_t *buf, size_t cap);

/**
 * @brief Write the header of one record, and nothing else.
 *
 * Writes the flags octet, TYPE_LENGTH, PAYLOAD_LENGTH and, when @p flags has
 * IL set, ID_LENGTH (NDEF Figure 3). PAYLOAD_LENGTH is one octet, the low
 * octet of @p payload_len, when @p flags has SR set (Figure 4), else four
 * octets, most significant first (NDEF 3.1). The values are written as given,
 * whatever follows.
 *
 * @param w           The writer.
 * @param flags       The flags octet: MB, ME, CF, SR, IL and the TNF bits.
 * @param type_len    TYPE_LENGTH.
 * @param payload_len PAYLOAD_LENGTH.
 * @param id_len      ID_LENGTH; written only when @p flags has IL set.
 *
 * @return The offset of the flags octet.
 */
size_t ndef_raw_header(struct ndef_raw *w, uint8_t flags, uint8_t type_len, uint32_t payload_len,
		       uint8_t id_len);

/**
 * @brief Write @p n bytes as they are (a TYPE, an ID, a PAYLOAD or anything else).
 *
 * @param w    The writer.
 * @param data The bytes; NULL only when @p n is 0 (else the writer overflows).
 * @param n    How many.
 */
void ndef_raw_bytes(struct ndef_raw *w, const void *data, size_t n);

/**
 * @brief Write @p n copies of @p value.
 *
 * @param w     The writer.
 * @param value The byte.
 * @param n     How many.
 */
void ndef_raw_fill(struct ndef_raw *w, uint8_t value, size_t n);

/**
 * @brief Write one record whose length fields match its fields.
 *
 * TYPE_LENGTH is the length of @p type and ID_LENGTH that of @p id; the ID
 * and ID_LENGTH are written only when @p flags has IL set. The flags are
 * written as given, so SR set with more than 255 payload octets writes the
 * low octet of the length and all the payload.
 *
 * @param w           The writer.
 * @param flags       The flags octet.
 * @param type        TYPE as a string, or NULL for none.
 * @param id          ID as a string, or NULL for none.
 * @param payload     The payload, or NULL to write no payload bytes whatever
 *                    @p payload_len says.
 * @param payload_len Its length.
 *
 * @return The offset of the flags octet.
 */
size_t ndef_raw_record(struct ndef_raw *w, uint8_t flags, const char *type, const char *id,
		       const uint8_t *payload, uint32_t payload_len);

#endif /* NFC_STACK_TEST_NDEF_RAW_H_ */
