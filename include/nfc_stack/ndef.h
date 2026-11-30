/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.2, 2.3.1, 2.3.3,
 *          3.2 to 3.2.11, 4.3, Table 1, Test Requirements 1 and 2; NFC Forum RTD 1.0
 *          (NFCForum-TS-RTD_1.0, 2006-07-24) sections 2.1, 2.2, 3, 3.1, 3.2, 3.3, 4.1, 4.2
 */

/**
 * @file
 * @brief NDEF record codec: walk the records of an NDEF message, and build one.
 *
 * "NDEF" below is NFC Forum NDEF 1.0, "RTD" is NFC Forum RTD 1.0.
 *
 * The codec works on a run of bytes in a buffer of the caller, such as the
 * message nfcs_rw_read_ndef() stored. It needs no tag, no backend and no
 * chip, keeps no state of its own and allocates nothing. Built with
 * CONFIG_NFC_STACK_NDEF.
 *
 * Run context. Every function may be called from any thread, not from an
 * interrupt, and none blocks. Calls on different iterators, records and
 * buffers may run at the same time; calls on the same ones may not.
 *
 * Buffers. The codec keeps no pointer once a call returns. An iterator
 * (struct nfcs_ndef_iter) and a record (struct nfcs_ndef_record) are objects
 * of the caller that point into the caller's message buffer: they are valid
 * only while that buffer is unchanged and in scope. If it is changed all the
 * same, the records and bytes the codec gives are unspecified, as they are
 * read from the buffer as it now is; but nothing is read outside the message
 * and nothing is written outside the caller's buffer, since a message is
 * bytes anyone can write to a tag.
 *
 * Reading a message. nfcs_ndef_iter_init() checks the whole message first,
 * and on a malformed one says what is wrong and at which record
 * (struct nfcs_ndef_error). Only a message that passed can be walked, so
 * nfcs_ndef_next() meets no fault while the buffer is unchanged. What the
 * check covers is the layout of NDEF section 3.2 and the message and chunk
 * rules of sections 2.3.1 and 2.3.3, listed under enum nfcs_ndef_fault. A
 * TNF of 0x07 passes (CHOSEN, NDEF 3.2.6 over NDEF Test Requirements 2; see
 * struct nfcs_ndef_record). The check does not look at the bytes of a TYPE,
 * an ID or a PAYLOAD (NDEF 2.2: a parser need not); see nfcs_ndef_is_wkt()
 * and nfcs_ndef_is_ext() for record type names.
 *
 * Chunked payloads (NDEF 2.3.3). The walk gives one record per payload: an
 * initial chunk and the chunks that continue it come out as one record, with
 * the TNF, TYPE and ID of the initial chunk and the length of the whole
 * payload. Its bytes are not in one piece, so nfcs_ndef_payload_copy()
 * gathers them. Records that are not chunked give their payload as a pointer
 * as well.
 *
 * Writing a message. nfcs_ndef_append() adds one record to the end of a
 * message in a buffer of the caller, starting from an empty buffer. After
 * each call that returns 0 the buffer holds a complete message. The codec
 * writes no chunked payloads.
 *
 * Error codes, with the meaning of the table in errors.h:
 * - @c -EINVAL: an argument is wrong, which includes a record to add that
 *   NDEF or RTD does not allow.
 * - @c -EPROTO: a message given to the codec breaks NDEF.
 * - @c -EMSGSIZE: the record does not fit the buffer.
 *
 * @code{.c}
 * struct nfcs_ndef_iter it;
 * struct nfcs_ndef_record rec;
 * struct nfcs_ndef_error err;
 *
 * if (nfcs_ndef_iter_init(&it, msg, len, &err) == 0) {
 *	while (nfcs_ndef_next(&it, &rec)) {
 *		if (nfcs_ndef_is_ext(&rec, "example.com:f")) {
 *			...
 *		}
 *	}
 * }
 * @endcode
 */

#ifndef NFC_STACK_NDEF_H_
#define NFC_STACK_NDEF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_ndef NDEF record codec
 * @ingroup nfc_stack
 * @brief Walk the records of an NDEF message and build one.
 * @{
 */

/** Type name format, the 3-bit TNF field of a record (NDEF 3.2.6, Table 1). */
enum nfcs_ndef_tnf {
	/** No type, no ID, no payload (NDEF Table 1: 0x00). */
	NFCS_NDEF_TNF_EMPTY = 0x00,
	/** NFC Forum well-known type; the TYPE is an RTD name (NDEF Table 1: 0x01). */
	NFCS_NDEF_TNF_WELL_KNOWN = 0x01,
	/** Media type of RFC 2046 (NDEF Table 1: 0x02). */
	NFCS_NDEF_TNF_MEDIA = 0x02,
	/** Absolute URI of RFC 3986 (NDEF Table 1: 0x03). */
	NFCS_NDEF_TNF_ABSOLUTE_URI = 0x03,
	/** NFC Forum external type; the TYPE is an RTD external name (NDEF Table 1: 0x04). */
	NFCS_NDEF_TNF_EXTERNAL = 0x04,
	/** Payload of unknown type; no TYPE (NDEF Table 1: 0x05). */
	NFCS_NDEF_TNF_UNKNOWN = 0x05,
	/** Continuation of a chunked payload; no TYPE (NDEF Table 1: 0x06). */
	NFCS_NDEF_TNF_UNCHANGED = 0x06,
	/** Reserved (NDEF Table 1: 0x07). */
	NFCS_NDEF_TNF_RESERVED = 0x07,
};

/**
 * @brief What is wrong with a malformed message.
 *
 * nfcs_ndef_iter_init() reads the records from the first byte on. Each record
 * is first read whole, from its flags octet to the end of its payload; then
 * its fields are checked in the order of this list, from
 * @ref NFCS_NDEF_FAULT_NO_MB on, and the first fault found is the one
 * reported. "In a chunk" means that the record before it had CF set.
 */
enum nfcs_ndef_fault {
	/**
	 * The message ends inside a record: its header (flags octet,
	 * TYPE_LENGTH, PAYLOAD_LENGTH of 1 octet when SR is set or 4 when not,
	 * ID_LENGTH when IL is set), TYPE, ID or PAYLOAD would run past the
	 * end (NDEF 3.2, Figures 3 and 4). Or it ends after a record with ME
	 * clear, which a message of 0 bytes also is (NDEF 2.3.1: the last
	 * record has ME set).
	 */
	NFCS_NDEF_FAULT_TRUNCATED,
	/** The first record has MB clear (NDEF 2.3.1, 3.2.1). */
	NFCS_NDEF_FAULT_NO_MB,
	/** A record after the first has MB set (NDEF 2.3.1: messages do not nest or overlap). */
	NFCS_NDEF_FAULT_MB_INSIDE,
	/**
	 * In a chunk, the record's TNF is not 0x06 Unchanged (NDEF 2.3.3,
	 * 3.2.6). A record that is not a chunk, between two chunks of a
	 * chunked payload, is reported so.
	 */
	NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED,
	/** In a chunk, the record has IL set (NDEF 2.3.3, 3.2.11). */
	NFCS_NDEF_FAULT_CHUNK_ID,
	/** Not in a chunk, the record's TNF is 0x06 Unchanged (NDEF 3.2.6). */
	NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK,
	/**
	 * TNF 0x00 Empty with TYPE_LENGTH, ID_LENGTH or PAYLOAD_LENGTH not 0
	 * (NDEF 3.2.6). Also, CHOSEN, TNF Empty with CF set: an empty record
	 * has no payload to continue. IL set with an ID_LENGTH of 0 is
	 * accepted.
	 */
	NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY,
	/** TNF 0x05 Unknown or 0x06 Unchanged with TYPE_LENGTH not 0 (NDEF 3.2.6). */
	NFCS_NDEF_FAULT_TYPE_NOT_ALLOWED,
	/** CF and ME both set: a chunked payload would end the message unfinished (NDEF 2.3.3). */
	NFCS_NDEF_FAULT_CHUNK_ME,
	/**
	 * CHOSEN: bytes follow the record with ME set (NDEF 2.3.1: ME marks the
	 * last record). The offset given is then the length of the well-formed
	 * message before those bytes, so a caller that accepts a padded buffer
	 * can check it again with that length.
	 */
	NFCS_NDEF_FAULT_TRAILING,
};

/**
 * @brief Where a message is malformed, and how.
 *
 * Both positions count raw records, so each chunk is one record here.
 */
struct nfcs_ndef_error {
	/** What is wrong. */
	enum nfcs_ndef_fault fault;
	/**
	 * Offset in the message of the first byte of the record at fault. For
	 * @ref NFCS_NDEF_FAULT_TRUNCATED with no byte of the record left, and
	 * for @ref NFCS_NDEF_FAULT_TRAILING, the offset where a next record
	 * would start: the message length, or the first byte after the record
	 * with ME.
	 */
	size_t offset;
	/** Index of that record, 0 for the first; counted as for @c offset. */
	size_t record;
};

/**
 * @brief A walk over the records of a message. Set up with nfcs_ndef_iter_init().
 *
 * Owned by the caller. The fields are private to the codec.
 */
struct nfcs_ndef_iter {
	/** @cond INTERNAL_HIDDEN */
	const uint8_t *msg;
	size_t len;
	size_t pos;
	/** @endcond */
};

/**
 * @brief One record of a message, as nfcs_ndef_next() gives it.
 *
 * A chunked payload is one record: @c tnf, @c type and @c id come from its
 * initial chunk, @c payload_len is the sum of the chunks' payload lengths,
 * and @c chunks counts the chunks. Every pointer points into the message
 * buffer, and is NULL when its length is 0.
 *
 * The codec does not check or interpret @c tnf, @c type or @c id beyond the
 * rules under enum nfcs_ndef_fault. What an application does with a record
 * it does not know is the application's to decide: NDEF 3.2.6 and 3.2.10
 * would have it handled as of type Unknown, RTD 4.2 would have a well-known
 * or external type it does not recognise ignored. A TNF of 0x07 is given as
 * it is, with its TYPE as it is (CHOSEN; NDEF 3.2.6 would have it handled as
 * Unknown).
 */
struct nfcs_ndef_record {
	/** Type name format. */
	enum nfcs_ndef_tnf tnf;
	/** TYPE field. */
	const uint8_t *type;
	/** TYPE_LENGTH. */
	uint8_t type_len;
	/** ID field. Also NULL when IL is set with an ID_LENGTH of 0. */
	const uint8_t *id;
	/** ID_LENGTH, 0 when IL is clear. */
	uint8_t id_len;
	/**
	 * PAYLOAD field, in one piece; NULL also when @c chunks is above 1.
	 * nfcs_ndef_payload_copy() reads the payload in either case.
	 */
	const uint8_t *payload;
	/** Payload length; for a chunked payload, of all chunks together. */
	size_t payload_len;
	/** Number of raw records the payload is in: 1 when not chunked, at least 2 when chunked. */
	size_t chunks;
	/** Offset in the message of the record's flags octet (of its initial chunk). */
	size_t offset;
	/** @cond INTERNAL_HIDDEN */
	const uint8_t *msg;
	size_t msg_len;
	/** @endcond */
};

/**
 * @brief Check a message and set up a walk over its records.
 *
 * Reads the whole message once and checks it as enum nfcs_ndef_fault lists.
 * The smallest message that passes is one record with MB and ME set; a
 * single TNF Empty record (bytes D0 00 00) is one. Records may mix the short
 * and the normal layout (NDEF 3.2.4); every size up to the format's limits
 * is accepted (NDEF 4.3), and SR is never a reason to refuse. Duplicate IDs
 * are not looked for (CHOSEN; NDEF 3.2.11 leaves their uniqueness to the
 * generator). A TNF of 0x07 passes (CHOSEN, NDEF 3.2.6 over NDEF Test
 * Requirements 2; see struct nfcs_ndef_record). An initial chunk of TNF
 * 0x05 Unknown passes too (CHOSEN: NDEF 2.3.3 has the initial chunk carry
 * the type of the whole payload, and a TNF Unknown record has no TYPE, NDEF
 * 3.2.6; the payload is then of unknown type).
 *
 * Thread only; does not block.
 *
 * @param it  The iterator to set up.
 * @param msg The message. Read during the call; the walk then reads it in
 *            place, so it must stay unchanged while @p it and the records it
 *            gives are in use.
 * @param len Length of the message in bytes.
 * @param err Where to store what is wrong; written on @c -EPROTO only. May be
 *            NULL.
 *
 * @retval 0       The message passed; nfcs_ndef_next() gives its first record.
 * @retval -EINVAL @p it or @p msg is NULL. When @p it is not NULL it is set up
 *                 as an empty walk: nfcs_ndef_next() returns false.
 * @retval -EPROTO The message breaks NDEF; *err says how and where. @p it is
 *                 set up as an empty walk.
 */
int nfcs_ndef_iter_init(struct nfcs_ndef_iter *it, const uint8_t *msg, size_t len,
			struct nfcs_ndef_error *err);

/**
 * @brief Give the next record of the walk.
 *
 * The message buffer must be unchanged since nfcs_ndef_iter_init(). If it
 * was changed, the records given are unspecified (they are read from the
 * buffer as it now is), but the walk reads only inside the message; a record
 * or chunk that no longer lies inside it ends the walk with false.
 *
 * Thread only; does not block.
 *
 * @param it  An iterator set up by nfcs_ndef_iter_init().
 * @param rec Where to store the record; unchanged when false is returned.
 *
 * @retval true  @p rec holds the next record.
 * @retval false @p it or @p rec is NULL, the walk is empty, or no record is
 *               left; or the buffer was changed after the check and the next
 *               record, or a chunk of it, runs past the end of the message.
 */
bool nfcs_ndef_next(struct nfcs_ndef_iter *it, struct nfcs_ndef_record *rec);

/**
 * @brief Copy part of a record's payload, chunked or not.
 *
 * Copies the payload bytes from @p offset on, as many as are left and fit
 * @p cap, in order. For a chunked payload these are the chunks' payloads one
 * after another (NDEF 2.3.3).
 *
 * The message buffer must be unchanged since nfcs_ndef_next() gave @p rec.
 * If it was changed, the bytes copied are unspecified (they are read from the
 * buffer as it now is) and the result is 0 or -EINVAL, but nothing is read
 * outside the message and nothing is written outside @p buf.
 *
 * Thread only; does not block.
 *
 * @param rec    A record given by nfcs_ndef_next(), whose message buffer is
 *               unchanged since.
 * @param offset First payload byte to copy, 0 for the first.
 * @param buf    Where to copy to. Borrowed for the call.
 * @param cap    Bytes available at @p buf; may be 0.
 * @param len    Where to store the number of bytes copied:
 *               MIN(@p cap, payload_len - @p offset). Written on 0 only.
 *
 * @retval 0       *len bytes are at @p buf.
 * @retval -EINVAL @p rec, @p buf or @p len is NULL; or @p offset is above the
 *                 payload length (equal to it copies 0 bytes); or the buffer
 *                 was changed after the walk.
 */
int nfcs_ndef_payload_copy(const struct nfcs_ndef_record *rec, size_t offset, uint8_t *buf,
			   size_t cap, size_t *len);

/**
 * @brief Tell whether a record is of a given NFC Forum well-known type.
 *
 * True when the record's TNF is 0x01 and its TYPE is @p name, octet for
 * octet: RTD 3.3 compares well-known names with case.
 *
 * @p name is the name as it is written in a record (RTD 2.1, 3.1), "Sms" for
 * urn:nfc:wkt:Sms: given without the "urn:nfc:wkt:" prefix, which is never
 * in a record. It must follow the
 * grammar of RTD 3: 1 to 255 characters, the first a letter or a digit (an
 * upper-case first letter makes a global name, anything else a local one,
 * RTD 2.1.1 and 2.1.2), each other one a letter, a digit or one of
 * ( ) + , - : = \@ ; $ _ ! * ' . (RTD 3, "other"). A name that does not
 * follow it matches no record, so a record whose TYPE has a character outside
 * the grammar never matches either (RTD 4.1 has such records ignored).
 *
 * Thread only; does not block.
 *
 * @param rec  The record, or NULL.
 * @param name The name, a NUL-terminated string, or NULL.
 *
 * @retval true  The record is of that well-known type.
 * @retval false It is not, @p name does not follow RTD 3, or @p rec or
 *               @p name is NULL.
 */
bool nfcs_ndef_is_wkt(const struct nfcs_ndef_record *rec, const char *name);

/**
 * @brief Tell whether a record is of a given NFC Forum external type.
 *
 * True when the record's TNF is 0x04 and its TYPE is @p name with case
 * ignored, character by character (RTD 3.3), over the whole name. Only the
 * letters A to Z and a to z have a case; every other octet must be equal
 * (CHOSEN: RTD 3 permits no other letters).
 *
 * @p name is the name as it is written in a record (RTD 2.2, 3.1),
 * "example.com:f" for urn:nfc:ext:example.com:f: given without the
 * "urn:nfc:ext:" prefix, which is never in a record. It must follow the grammar
 * of RTD 3: at most 255 characters; a domain part of one or more letters,
 * digits, "." or "-"; a colon; and a type part of one or more characters
 * allowed in a well-known name (nfcs_ndef_is_wkt()), colons included. The
 * first colon ends the domain part. A name that does not follow it matches no
 * record. So a name with "%" matches none: RTD 3.2 allows percent encoding in
 * an external name with SHOULD NOT, but the grammar of RTD 3 has no "%" in
 * any of its productions and RTD 4.1 makes a character outside it illegal,
 * and those two govern here.
 *
 * Thread only; does not block.
 *
 * @param rec  The record, or NULL.
 * @param name The name, a NUL-terminated string, or NULL.
 *
 * @retval true  The record is of that external type.
 * @retval false It is not, @p name does not follow RTD 3, or @p rec or
 *               @p name is NULL.
 */
bool nfcs_ndef_is_ext(const struct nfcs_ndef_record *rec, const char *name);

/**
 * @brief A record to add to a message with nfcs_ndef_append().
 *
 * TYPE and ID are NUL-terminated strings, so neither can hold a 00h octet
 * (CHOSEN). NULL and "" both mean "none". All pointers are borrowed for the
 * call.
 */
struct nfcs_ndef_new_record {
	/** Type name format: 0x00 to 0x05. */
	enum nfcs_ndef_tnf tnf;
	/**
	 * TYPE, at most 255 octets (NDEF 4.3). With @ref NFCS_NDEF_TNF_WELL_KNOWN
	 * a well-known name and with @ref NFCS_NDEF_TNF_EXTERNAL an external
	 * name, as the record holds it and as nfcs_ndef_is_wkt() and
	 * nfcs_ndef_is_ext() describe them, without the "urn:nfc:" prefix (RTD
	 * 2.1, 2.2, 3.1); with @ref NFCS_NDEF_TNF_EMPTY and
	 * @ref NFCS_NDEF_TNF_UNKNOWN none. With @ref NFCS_NDEF_TNF_MEDIA and
	 * @ref NFCS_NDEF_TNF_ABSOLUTE_URI one is required (NDEF 3.2.6, 3.2.10),
	 * but its contents are not checked (RFC 2046 and RFC 3986 are not among
	 * this codec's sources).
	 */
	const char *type;
	/**
	 * ID, at most 255 octets (NDEF 4.3); none with @ref NFCS_NDEF_TNF_EMPTY.
	 * Not checked as a URI reference (NDEF 3.2.11; RFC 3986 is not among this
	 * codec's sources).
	 */
	const char *id;
	/** Payload. May be NULL when @c payload_len is 0. */
	const uint8_t *payload;
	/**
	 * Payload length; 32 bits, the range of PAYLOAD_LENGTH (NDEF 3.2.9). 0
	 * with @ref NFCS_NDEF_TNF_EMPTY.
	 */
	uint32_t payload_len;
};

/**
 * @brief Add one record to the end of a message.
 *
 * The record is written after the message in buf[0 .. *len - 1], or as the
 * first record of a new message when *len is 0, and *len grows by its size.
 * Its flags octet (NDEF 3.2, Figure 3): MB set when it is the first record,
 * ME set, and ME cleared in the record that had it before; CF clear; SR set
 * when the payload has at most 255 octets, so the short layout is used, else
 * clear (CHOSEN; NDEF 3.2.4 lets the generator choose); IL set only when the
 * ID has at least one octet (CHOSEN). The fields follow in the order of NDEF
 * Figure 3, PAYLOAD_LENGTH most significant octet first (NDEF 3.1). An
 * existing message may come from anywhere, chunked payloads included; it
 * must pass the checks of nfcs_ndef_iter_init(). Records already in the
 * message are kept as they are: a TNF 0x07 record, a duplicate ID or a TYPE
 * that is not a name of RTD 3 already there stays.
 *
 * Thread only; does not block.
 *
 * The checks, in this order; on any error neither @p buf nor *len is
 * changed:
 * 1. @c -EINVAL: @p buf, @p len or @p rec is NULL; *len is above @p cap;
 *    @p rec has a NULL payload with a payload length above 0, or a TYPE or
 *    an ID longer than 255 octets.
 * 2. @c -EINVAL: the record breaks a rule for its TNF: TNF 0x06, 0x07 or
 *    above (NDEF 3.2.6: Unchanged only in chunks, which the codec does not
 *    write; Reserved never); TNF Empty with a TYPE, an ID or a payload (NDEF
 *    3.2.6); TNF media or absolute URI with no TYPE (NDEF 3.2.6, 3.2.10);
 *    TNF Unknown with a TYPE (NDEF 3.2.6); TNF well-known or external whose
 *    TYPE begins with "urn:nfc:" in any letter case (RTD 2.1, 2.2, 3.1) or is
 *    not a name of RTD 3 of that kind.
 * 3. @c -EPROTO: *len is above 0 and buf[0 .. *len - 1] is not a message that
 *    passes nfcs_ndef_iter_init().
 * 4. @c -EINVAL: the record has an ID equal, octet for octet, to the ID of a
 *    record already in the message (NDEF 3.2.11: IDs are unique in a
 *    message).
 * 5. @c -EMSGSIZE: the record does not fit in @p cap - *len bytes.
 *
 * @param buf The message buffer. Borrowed for the call.
 * @param cap Bytes available at @p buf.
 * @param len Length of the message in @p buf: 0 to start a new message. On 0
 *            it holds the new length.
 * @param rec The record to add.
 *
 * @retval 0         The record is added; buf[0 .. *len - 1] is a message.
 * @retval -EINVAL   An argument is wrong, which includes a record that NDEF
 *                   does not allow (checks 1, 2, 4).
 * @retval -EPROTO   The message already in @p buf breaks NDEF (check 3).
 * @retval -EMSGSIZE The record does not fit (check 5).
 */
int nfcs_ndef_append(uint8_t *buf, size_t cap, size_t *len, const struct nfcs_ndef_new_record *rec);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_NDEF_H_ */
