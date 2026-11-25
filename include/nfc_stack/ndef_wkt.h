/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Text RTD 1.0 (NFCForum-TS-RTD_Text_1.0, 2006-07-24) sections 3.2.1, 3.3,
 *          3.4, Tables 2 and 3; NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0, 2006-07-24)
 *          sections 3.2.1, 3.2.2, 3.2.3, Tables 2 and 3; NFC Forum NDEF 1.0
 *          (NFCForum-TS-NDEF_1.0, 2006-07-24) section 3.2.9; RFC 3629 (UTF-8, November 2003)
 *          section 4
 */

/**
 * @file
 * @brief Payloads of the NFC Forum well-known Text ("T") and URI ("U") records.
 *
 * "TEXT" below is NFC Forum Text RTD 1.0, "URI" is NFC Forum URI RTD 1.0,
 * "NDEF" is NFC Forum NDEF 1.0, "RFC 3629" is IETF RFC 3629, UTF-8.
 *
 * Valid UTF-8 (CHOSEN). URI 3.2.3 has the URI field in UTF-8 and has a
 * record with an invalid UTF-8 sequence discarded, but names no document
 * that defines UTF-8; URI's list of references does not hold RFC 3629. This
 * stack takes the syntax of RFC 3629 section 4 as its definition of valid
 * UTF-8, wherever "valid UTF-8" is said below.
 *
 * These helpers read the fields of a Text or URI record's payload, and build
 * such a payload, in buffers of the caller. They work on payload bytes, not on
 * records: a record of the walk of ndef.h whose payload is chunked is first
 * gathered with nfcs_ndef_payload_copy(), and whether a record is a Text or a
 * URI record is told with nfcs_ndef_is_wkt() and the names below. A payload
 * built here becomes a record with nfcs_ndef_append(), TNF
 * @ref NFCS_NDEF_TNF_WELL_KNOWN and that name as TYPE. Built with
 * CONFIG_NFC_STACK_NDEF, as part of the NDEF codec.
 *
 * Nothing is transcoded or normalised. Text in UTF-16 is given and taken as
 * bytes, with its encoding named; a URI is given and taken as the octets of
 * the record, with no IRI to URI conversion (URI 3.2.3 leaves that to the
 * application that acts on the URI).
 *
 * Run context. Every function may be called from any thread, not from an
 * interrupt, and none blocks. Calls on different buffers may run at the same
 * time; calls on the same ones may not.
 *
 * Buffers. The helpers keep no pointer once a call returns. What a parse
 * gives (struct nfcs_ndef_text, struct nfcs_ndef_uri) points into the
 * caller's payload buffer, and is valid only while that buffer is unchanged
 * and in scope; the one exception is the URI prefix, a constant string.
 *
 * Error codes, with the meaning of the table in stack.h:
 * - @c -EINVAL: an argument is wrong, which includes a payload to build that
 *   TEXT or URI does not allow, or one longer than one record's
 *   PAYLOAD_LENGTH holds (NDEF 3.2.9).
 * - @c -EPROTO: a payload given to a parse breaks TEXT or URI; the error
 *   out-parameter says how and where (struct nfcs_ndef_wkt_error).
 * - @c -EMSGSIZE: the payload to build does not fit the buffer; the length
 *   it needs is given.
 */

#ifndef NFC_STACK_NDEF_WKT_H_
#define NFC_STACK_NDEF_WKT_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_ndef_wkt NDEF Text and URI payloads
 * @ingroup nfc_stack
 * @brief Read and build the payloads of the well-known Text and URI records.
 * @{
 */

/** Well-known name of the Text record: for nfcs_ndef_is_wkt(), and a record's TYPE (TEXT 3.2.1). */
#define NFCS_NDEF_WKT_TEXT "T"

/** Well-known name of the URI record: for nfcs_ndef_is_wkt(), and a record's TYPE (URI 3.2.1). */
#define NFCS_NDEF_WKT_URI "U"

/**
 * @brief What is wrong with a malformed Text or URI payload.
 *
 * A parse checks the payload in the order of this list and reports the first
 * fault found.
 */
enum nfcs_ndef_wkt_fault {
	/**
	 * The payload has no octet: a Text payload has no status byte (TEXT
	 * Table 2), a URI payload no identifier code (URI Table 2). Offset 0.
	 */
	NFCS_NDEF_WKT_FAULT_EMPTY,
	/**
	 * Text: the language code length in bits 5..0 of the status byte (TEXT
	 * Table 3, 3.3) is above the number of payload octets after the status
	 * byte (TEXT Table 2). Offset 0, the status byte.
	 */
	NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED,
	/**
	 * URI: an octet of the URI field is 0x00 to 0x1F, which makes the record
	 * one to discard (URI 3.2.3). Offset of the first such octet in the
	 * payload, so at least 1.
	 */
	NFCS_NDEF_WKT_FAULT_URI_CONTROL,
	/**
	 * URI: the URI field is not UTF-8 as the syntax of RFC 3629 section 4
	 * defines it, which makes the record one to discard (URI 3.2.3). URI
	 * 3.2.3 does not say what valid UTF-8 is; RFC 3629 section 4 is the
	 * definition this stack takes (CHOSEN, see the top of this file). This
	 * covers an over-long form, a surrogate (U+D800 to U+DFFF), a value
	 * above U+10FFFF, an octet that cannot start a sequence (0x80 to 0xBF,
	 * 0xC0, 0xC1, 0xF5 to 0xFF), a following octet outside the range the
	 * syntax allows, and a sequence cut by the end of the field. The field
	 * is read as UTF8-char after UTF8-char from its first octet; the offset
	 * is that, in the payload, of the first octet of the first UTF8-char
	 * that does not match (its lead octet). Reported only for a field with
	 * no octet 0x00 to 0x1F.
	 */
	NFCS_NDEF_WKT_FAULT_URI_UTF8,
};

/** @brief Where a Text or URI payload is malformed, and how. */
struct nfcs_ndef_wkt_error {
	/** What is wrong. */
	enum nfcs_ndef_wkt_fault fault;
	/** Offset in the payload of the octet at fault, as each fault states. */
	size_t offset;
};

/** Encoding of the text of a Text record: bit 7 of its status byte (TEXT Table 3). */
enum nfcs_ndef_text_enc {
	/** UTF-8 (TEXT Table 3: bit 7 is 0). */
	NFCS_NDEF_TEXT_UTF8 = 0,
	/**
	 * UTF-16 (TEXT Table 3: bit 7 is 1). Big-endian unless the text starts
	 * with a byte order mark that says otherwise (TEXT 3.4).
	 */
	NFCS_NDEF_TEXT_UTF16 = 1,
};

/**
 * @brief The fields of a Text payload, as nfcs_ndef_text_parse() gives them.
 *
 * Pointers point into the payload buffer and are NULL when their length is 0.
 */
struct nfcs_ndef_text {
	/** Encoding of @c text, from bit 7 of the status byte. */
	enum nfcs_ndef_text_enc enc;
	/**
	 * Language code, as the record holds it: not NUL-terminated, not checked
	 * (TEXT Table 2 names US-ASCII and TEXT 3.3 RFC 3066; neither is
	 * checked when reading).
	 */
	const uint8_t *lang;
	/** Length of @c lang in octets: bits 5..0 of the status byte, 0 to 63 (TEXT 3.3). */
	uint8_t lang_len;
	/**
	 * The text, as the record holds it: no terminator, a byte order mark
	 * kept if there is one (TEXT 3.4), control characters kept (TEXT 3.2.1
	 * leaves their removal to the display).
	 */
	const uint8_t *text;
	/** Length of @c text in octets: payload length - @c lang_len - 1 (TEXT 3.2.1). */
	size_t text_len;
};

/**
 * @brief Read the fields of a Text record's payload.
 *
 * The status byte gives the encoding (bit 7) and the length of the language
 * code (bits 5..0, TEXT 3.3); the language code follows it, and the text
 * takes the rest of the payload (TEXT Table 2, 3.2.1). Bit 6 is RFU and is
 * ignored, set or not (TEXT 3.2.1). A language code of length 0 is given as
 * it is, with @c lang NULL (CHOSEN: TEXT 3.3 has the code present, but names
 * no reader action, and the text is still found). A text of 0 octets passes.
 * Neither the language code nor the text is checked further: no RFC 3066
 * grammar, no UTF-8 or UTF-16 validity, no control characters, no markup, no
 * line-break form.
 *
 * Thread only; does not block.
 *
 * @param payload The payload, or NULL when @p len is 0 (as the record of a
 *                walk gives an empty payload). Read during the call; what
 *                @p text points to stays in it.
 * @param len     Payload length in octets.
 * @param text    Where to store the fields; written on 0 only.
 * @param err     Where to store what is wrong; written on @c -EPROTO only.
 *                May be NULL.
 *
 * The checks, in this order:
 * 1. @c -EINVAL: @p text is NULL, or @p payload is NULL with @p len above 0.
 * 2. @c -EPROTO, @ref NFCS_NDEF_WKT_FAULT_EMPTY: @p len is 0.
 * 3. @c -EPROTO, @ref NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED: the language
 *    code length is above @p len - 1.
 *
 * @retval 0       *text holds the fields.
 * @retval -EINVAL An argument is wrong (check 1).
 * @retval -EPROTO The payload breaks TEXT (checks 2, 3); *err says how.
 */
int nfcs_ndef_text_parse(const uint8_t *payload, size_t len, struct nfcs_ndef_text *text,
			 struct nfcs_ndef_wkt_error *err);

/**
 * @brief A Text payload to build with nfcs_ndef_text_build().
 *
 * All pointers are borrowed for the call.
 */
struct nfcs_ndef_new_text {
	/** Encoding of @c text; written to bit 7 of the status byte (TEXT Table 3). */
	enum nfcs_ndef_text_enc enc;
	/**
	 * Language code, a NUL-terminated string of 1 to 63 octets (TEXT 3.3:
	 * the code is present, and its length has 6 bits), each US-ASCII, 0x01
	 * to 0x7F (TEXT Table 2). Its RFC 3066 form (TEXT 3.3) is the caller's:
	 * it is not checked.
	 */
	const char *lang;
	/**
	 * The text, in the encoding @c enc names, as bytes. May be NULL when
	 * @c text_len is 0. Written as it is: the caller writes line breaks as
	 * CR LF, embeds no markup (TEXT 3.2.1), and writes UTF-16 big-endian or
	 * with a byte order mark (TEXT 3.4); none of this is checked.
	 */
	const uint8_t *text;
	/** Length of @c text in octets; may be 0. */
	size_t text_len;
};

/**
 * @brief Build the payload of a Text record.
 *
 * Writes the status byte (bit 7 from @c enc, bit 6 zero as TEXT 3.2.1 has a
 * writer set RFU bits, bits 5..0 the language code length), the language code
 * and the text, in the order of TEXT Table 2. The payload length is
 * 1 + language code length + @c text_len.
 *
 * Thread only; does not block.
 *
 * @param buf  Where to write the payload. Borrowed for the call. It must not
 *             overlap the language code or the text given in @p text.
 * @param cap  Octets available at @p buf.
 * @param len  Where to store the payload length, on 0; on @c -EMSGSIZE, the
 *             length the payload needs. Not written on @c -EINVAL.
 * @param text The payload to build.
 *
 * The checks, in this order; on any error @p buf is not changed:
 * 1. @c -EINVAL: @p buf, @p len or @p text is NULL; @c text->lang is NULL;
 *    @c text->text is NULL with @c text->text_len above 0; @c text->enc is
 *    neither @ref NFCS_NDEF_TEXT_UTF8 nor @ref NFCS_NDEF_TEXT_UTF16.
 * 2. @c -EINVAL: the language code has 0 octets or more than 63 (TEXT 3.3), or
 *    an octet above 0x7F (TEXT Table 2).
 * 3. @c -EINVAL: the payload length would be above 0xFFFFFFFF, the most that
 *    one record's PAYLOAD_LENGTH holds (NDEF 3.2.9). NDEF carries a longer
 *    payload in chunks; this function builds the payload of one record only.
 * 4. @c -EMSGSIZE: the payload length is above @p cap; *len holds it.
 *
 * @retval 0         buf[0 .. *len - 1] holds the payload.
 * @retval -EINVAL   An argument is wrong, which includes a payload that TEXT does
 *                   not allow, or one longer than a record's PAYLOAD_LENGTH holds
 *                   (NDEF 3.2.9) (checks 1 to 3).
 * @retval -EMSGSIZE The payload does not fit (check 4); *len is the length it needs.
 */
int nfcs_ndef_text_build(uint8_t *buf, size_t cap, size_t *len,
			 const struct nfcs_ndef_new_text *text);

/**
 * @brief The fields of a URI payload, as nfcs_ndef_uri_parse() gives them.
 *
 * The URI is @c prefix followed by the @c field_len octets of @c field
 * (URI 3.2.2), printed for instance with "%s%.*s".
 */
struct nfcs_ndef_uri {
	/** Identifier code, the payload's first octet, as the record holds it (URI Table 2). */
	uint8_t code;
	/**
	 * What @c code stands for in URI Table 3, a constant NUL-terminated
	 * string that is never NULL: "" for 0x00 (URI 3.2.2: nothing is put in
	 * front) and for 0x24 to 0xFF, which are RFU and read as 0x00 (URI
	 * 3.2.2).
	 */
	const char *prefix;
	/**
	 * URI field: the rest of the URI, or the whole of it when @c prefix is
	 * "" (URI Table 2). Points into the payload, not NUL-terminated; NULL
	 * when @c field_len is 0. No octet is 0x00 to 0x1F, and the octets are
	 * valid UTF-8 as RFC 3629 section 4 defines it (URI 3.2.3).
	 */
	const uint8_t *field;
	/** Length of @c field in octets: payload length - 1 (URI 3.2.3). */
	size_t field_len;
};

/**
 * @brief Read the fields of a URI record's payload.
 *
 * The first octet is the identifier code and the rest the URI field (URI
 * Table 2). An RFU code, 0x24 to 0xFF, is given as it is with the prefix ""
 * (URI 3.2.2). The URI field is refused when an octet of it is 0x00 to 0x1F,
 * or when it is not valid UTF-8 as RFC 3629 section 4 defines it: the last
 * paragraph of URI 3.2.3 has such a record discarded, and makes no exception.
 * Its first paragraph lets a URI scheme specify an encoding other than UTF-8.
 * Applying the discard rule to every URI, whatever its scheme, is CHOSEN; for
 * a scheme that specifies another encoding it departs from that first
 * paragraph, and a record a writer made under it is refused here. A byte
 * order mark (EF BB BF) is valid UTF-8 and passes. The field is not checked
 * further: an empty field passes, as does a field that starts with a scheme
 * of its own after a code that is not 0x00, and 0x7F.
 *
 * Thread only; does not block.
 *
 * @param payload The payload, or NULL when @p len is 0 (as the record of a
 *                walk gives an empty payload). Read during the call; what
 *                @p uri points to stays in it, but for the prefix.
 * @param len     Payload length in octets.
 * @param uri     Where to store the fields; written on 0 only.
 * @param err     Where to store what is wrong; written on @c -EPROTO only.
 *                May be NULL.
 *
 * The checks, in this order:
 * 1. @c -EINVAL: @p uri is NULL, or @p payload is NULL with @p len above 0.
 * 2. @c -EPROTO, @ref NFCS_NDEF_WKT_FAULT_EMPTY: @p len is 0.
 * 3. @c -EPROTO, @ref NFCS_NDEF_WKT_FAULT_URI_CONTROL: an octet of the URI
 *    field is 0x00 to 0x1F; the offset of the first one is given. The whole
 *    field is checked for this before check 4 (CHOSEN), so a field with both
 *    faults reports this one.
 * 4. @c -EPROTO, @ref NFCS_NDEF_WKT_FAULT_URI_UTF8: the URI field is not valid
 *    UTF-8 (RFC 3629 section 4); the offset is as the fault states.
 *
 * @retval 0       *uri holds the fields.
 * @retval -EINVAL An argument is wrong (check 1).
 * @retval -EPROTO The payload breaks URI (checks 2 to 4); *err says how.
 */
int nfcs_ndef_uri_parse(const uint8_t *payload, size_t len, struct nfcs_ndef_uri *uri,
			struct nfcs_ndef_wkt_error *err);

/**
 * @brief Build the payload of a URI record from a whole URI.
 *
 * Picks the identifier code whose string in URI Table 3, 0x01 to 0x23, is the
 * longest that @p uri starts with, octet for octet with case, and writes that
 * code and the rest of @p uri; with no such string, code 0x00 and the whole of
 * @p uri (CHOSEN: URI 3.2.2 has Table 3 used to encode but does not say which
 * of two strings that both match to take; two strings that both start the
 * same URI are one the start of the other, so the longest is one string, and
 * it gives the shortest payload). An RFU code is never written (URI 3.2.2). A
 * URI that is only a Table 3 string gives a payload of the code alone.
 *
 * Thread only; does not block.
 *
 * @param buf Where to write the payload. Borrowed for the call. It must not
 *            overlap @p uri.
 * @param cap Octets available at @p buf.
 * @param len Where to store the payload length, on 0; on @c -EMSGSIZE, the
 *            length the payload needs. Not written on @c -EINVAL.
 * @param uri The URI, a NUL-terminated string, in UTF-8 as URI 3.2.3 asks.
 *            Borrowed for the call.
 *
 * The checks, in this order; on any error @p buf is not changed:
 * 1. @c -EINVAL: @p buf, @p len or @p uri is NULL; @p uri is "".
 * 2. @c -EINVAL: an octet of @p uri is 0x01 to 0x1F (URI 3.2.3: a reader
 *    discards such a record).
 * 3. @c -EINVAL: @p uri is not valid UTF-8 as RFC 3629 section 4 defines it
 *    (URI 3.2.3: a reader discards such a record too), with the same cases
 *    as @ref NFCS_NDEF_WKT_FAULT_URI_UTF8.
 * 4. @c -EMSGSIZE: the payload length is above @p cap; *len holds it.
 *
 * The payload is at most strlen(@p uri) + 1 octets (code 0x00 and the whole
 * URI), and is not checked against the range of one record's PAYLOAD_LENGTH
 * (NDEF 3.2.9), 0xFFFFFFFF: on a 32-bit build strlen(@p uri) is at most
 * 0xFFFFFFFE, so the payload is at most 0xFFFFFFFF. On a 64-bit build the
 * caller checks *len before it gives it to nfcs_ndef_append() as a 32-bit
 * payload length.
 *
 * @retval 0         buf[0 .. *len - 1] holds the payload.
 * @retval -EINVAL   An argument is wrong, which includes a URI that URI does
 *                   not allow (checks 1 to 3).
 * @retval -EMSGSIZE The payload does not fit (check 4); *len is the length it needs.
 */
int nfcs_ndef_uri_build(uint8_t *buf, size_t cap, size_t *len, const char *uri);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_NDEF_WKT_H_ */
