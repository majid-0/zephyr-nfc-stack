/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 2.3.1, 2.3.3, 3.1,
 *          3.2 to 3.2.11, 4.3, Figures 3 and 4, Table 1; NFC Forum RTD 1.0
 *          (NFCForum-TS-RTD_1.0, 2006-07-24) sections 2.1, 2.2, 3, 3.1, 3.3
 */

/*
 * The NDEF record codec. The contract, the list of faults and the order in
 * which they are checked, and every CHOSEN behaviour are in
 * include/nfc_stack/ndef.h. "NDEF" below is NFC Forum NDEF 1.0, "RTD" is NFC
 * Forum RTD 1.0.
 *
 * Every length is checked against the bytes left in the buffer before it is
 * used, so no sum of a position and a length read from the message can wrap.
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/ndef.h>

LOG_MODULE_REGISTER(nfcs_l4_ndef, CONFIG_NFC_STACK_NDEF_LOG_LEVEL);

/* The flags octet of a record: NDEF 3.2, Figure 3. */
#define FLAG_MB  BIT(7) /* NDEF 3.2.1 */
#define FLAG_ME  BIT(6) /* NDEF 3.2.2 */
#define FLAG_CF  BIT(5) /* NDEF 3.2.3 */
#define FLAG_SR  BIT(4) /* NDEF 3.2.4 */
#define FLAG_IL  BIT(3) /* NDEF 3.2.5 */
#define FLAG_TNF 0x7U   /* NDEF 3.2.6 */

/* Octets of a record header: NDEF 3.2, Figures 3 and 4. */
#define HDR_FIXED   2U /* flags octet and TYPE_LENGTH */
#define PLEN_SHORT  1U /* PAYLOAD_LENGTH with SR set, NDEF 3.2.4, Figure 4 */
#define PLEN_NORMAL 4U /* PAYLOAD_LENGTH with SR clear, NDEF 3.2.9, Figure 3 */
#define IDLEN_SIZE  1U /* ID_LENGTH, present with IL set, NDEF 3.2.5, 3.2.8 */

/* Largest PAYLOAD_LENGTH in one octet, the short layout: NDEF 3.2.4, 4.3. */
#define SHORT_PAYLOAD_MAX 255U
/* Largest TYPE and ID: one octet of length each, NDEF 3.2.7, 3.2.8, 4.3. */
#define FIELD_MAX         255U

/*
 * CHOSEN: a debug dump of a record shows at most its first DUMP_MAX octets,
 * and the line before it gives the whole length. Zephyr's hexdump length is
 * a 12-bit field, so a longer dump would be cut short without a word.
 */
#define DUMP_MAX 64U

/* The prefix of an NFC Forum type URN, never in a record: RTD 2.1, 2.2, 3.1. */
#ifdef CONFIG_NFC_STACK_NDEF_BUILD
static const char urn_prefix[] = "urn:nfc:";
#endif

/* The "other" characters of a well-known name: RTD 3. */
static const char rtd_other[] = "()+,-:=@;$_!*'.";

/* One raw record (one chunk) as it lies in a buffer; positions are offsets in the buffer. */
struct raw {
	uint8_t flags;
	uint8_t type_len;
	uint8_t id_len;
	uint32_t payload_len;
	size_t type_at;
	size_t id_at;
	size_t payload_at;
	size_t end;
};

/*
 * Reads the record that starts at @p pos (@p pos at most @p len) whole, from its
 * flags octet to the end of its payload (NDEF 3.2, Figures 3 and 4).
 * Returns 0, or -EPROTO when the buffer ends inside it.
 */
static int raw_read(const uint8_t *msg, size_t len, size_t pos, struct raw *r)
{
	size_t left = len - pos;
	size_t hdr;

	if (left < HDR_FIXED) {
		return -EPROTO;
	}

	r->flags = msg[pos];
	r->type_len = msg[pos + 1U];
	hdr = (size_t)HDR_FIXED + (((r->flags & FLAG_SR) != 0U) ? PLEN_SHORT : PLEN_NORMAL) +
	      (((r->flags & FLAG_IL) != 0U) ? IDLEN_SIZE : 0U);
	if (left < hdr) {
		return -EPROTO;
	}

	/* PAYLOAD_LENGTH, most significant octet first: NDEF 3.1, 3.2.9. */
	r->payload_len = ((r->flags & FLAG_SR) != 0U) ? msg[pos + HDR_FIXED]
						      : sys_get_be32(&msg[pos + HDR_FIXED]);
	r->id_len = ((r->flags & FLAG_IL) != 0U) ? msg[pos + hdr - 1U] : 0U;

	left -= hdr;
	if (r->type_len > left) {
		return -EPROTO;
	}
	left -= r->type_len;
	if (r->id_len > left) {
		return -EPROTO;
	}
	left -= r->id_len;
	if (r->payload_len > left) {
		return -EPROTO;
	}

	r->type_at = pos + hdr;
	r->id_at = r->type_at + r->type_len;
	r->payload_at = r->id_at + r->id_len;
	r->end = r->payload_at + r->payload_len;

	return 0;
}

/* Dumps the raw record msg[pos .. end - 1] at debug level, its first DUMP_MAX octets at most. */
static void dump_raw(const uint8_t *msg, size_t pos, size_t end, const char *what)
{
	size_t n = MIN(end - pos, DUMP_MAX);

	LOG_DBG("%s at offset %zu: %zu octets, the first %zu dumped", what, pos, end - pos, n);
	LOG_HEXDUMP_DBG(&msg[pos], n, what);
}

/*
 * Checks the fields of a record read whole, in the order of enum
 * nfcs_ndef_fault from NFCS_NDEF_FAULT_NO_MB to NFCS_NDEF_FAULT_CHUNK_ME.
 * @p first: it is the first record; @p in_chunk: the record before it had
 * CF set. Returns true and sets *fault on the first fault found.
 */
static bool raw_fault(const struct raw *r, bool first, bool in_chunk, enum nfcs_ndef_fault *fault)
{
	uint8_t tnf = FIELD_GET(FLAG_TNF, r->flags);
	bool cf = (r->flags & FLAG_CF) != 0U;

	if (first && ((r->flags & FLAG_MB) == 0U)) {
		/* NDEF 2.3.1, 3.2.1 */
		*fault = NFCS_NDEF_FAULT_NO_MB;
	} else if (!first && ((r->flags & FLAG_MB) != 0U)) {
		/* NDEF 2.3.1 */
		*fault = NFCS_NDEF_FAULT_MB_INSIDE;
	} else if (in_chunk && (tnf != (uint8_t)NFCS_NDEF_TNF_UNCHANGED)) {
		/* NDEF 2.3.3, 3.2.6 */
		*fault = NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED;
	} else if (in_chunk && ((r->flags & FLAG_IL) != 0U)) {
		/* NDEF 2.3.3, 3.2.11 */
		*fault = NFCS_NDEF_FAULT_CHUNK_ID;
	} else if (!in_chunk && (tnf == (uint8_t)NFCS_NDEF_TNF_UNCHANGED)) {
		/* NDEF 3.2.6 */
		*fault = NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK;
	} else if ((tnf == (uint8_t)NFCS_NDEF_TNF_EMPTY) &&
		   ((r->type_len != 0U) || (r->id_len != 0U) || (r->payload_len != 0U) || cf)) {
		/* NDEF 3.2.6; with CF set, CHOSEN (ndef.h) */
		*fault = NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY;
	} else if (((tnf == (uint8_t)NFCS_NDEF_TNF_UNKNOWN) ||
		    (tnf == (uint8_t)NFCS_NDEF_TNF_UNCHANGED)) &&
		   (r->type_len != 0U)) {
		/* NDEF 3.2.6 */
		*fault = NFCS_NDEF_FAULT_TYPE_NOT_ALLOWED;
	} else if (cf && ((r->flags & FLAG_ME) != 0U)) {
		/* NDEF 2.3.3 */
		*fault = NFCS_NDEF_FAULT_CHUNK_ME;
	} else {
		return false;
	}

	return true;
}

/*
 * Checks the message in msg[0 .. len - 1] as enum nfcs_ndef_fault lists.
 * Returns 0 and sets *last to the offset of the raw record with ME, or
 * returns -EPROTO and fills *err.
 */
static int check_msg(const uint8_t *msg, size_t len, struct nfcs_ndef_error *err, size_t *last)
{
	enum nfcs_ndef_fault fault;
	bool in_chunk = false;
	size_t index = 0;
	size_t pos = 0;
	struct raw r;

	while (true) {
		if (raw_read(msg, len, pos, &r) != 0) {
			/* The buffer ends inside a record, or after one with ME clear. */
			fault = NFCS_NDEF_FAULT_TRUNCATED;
			break;
		}
		if (raw_fault(&r, index == 0U, in_chunk, &fault)) {
			break;
		}
		if ((r.flags & FLAG_ME) != 0U) {
			if (r.end != len) {
				/* CHOSEN (ndef.h): bytes after the record with ME. */
				fault = NFCS_NDEF_FAULT_TRAILING;
				pos = r.end;
				index++;
				break;
			}
			*last = pos;
			return 0;
		}
		in_chunk = (r.flags & FLAG_CF) != 0U;
		pos = r.end;
		index++;
	}

	LOG_DBG("message of %zu bytes is malformed: fault %d, record %zu at offset %zu", len,
		(int)fault, index, pos);
	err->fault = fault;
	err->offset = pos;
	err->record = index;

	return -EPROTO;
}

int nfcs_ndef_iter_init(struct nfcs_ndef_iter *it, const uint8_t *msg, size_t len,
			struct nfcs_ndef_error *err)
{
	struct nfcs_ndef_error e;
	size_t last;

	if (it != NULL) {
		it->msg = NULL;
		it->len = 0U;
		it->pos = 0U;
	}
	if ((it == NULL) || (msg == NULL)) {
		LOG_DBG("iter_init: iterator or message is NULL");
		return -EINVAL;
	}

	if (check_msg(msg, len, &e, &last) != 0) {
		if (err != NULL) {
			*err = e;
		}
		return -EPROTO;
	}

	it->msg = msg;
	it->len = len;
	LOG_DBG("message of %zu bytes passed the check", len);

	return 0;
}

bool nfcs_ndef_next(struct nfcs_ndef_iter *it, struct nfcs_ndef_record *rec)
{
	struct nfcs_ndef_record out;
	size_t pos;
	struct raw r;

	if ((it == NULL) || (rec == NULL) || (it->msg == NULL) || (it->pos >= it->len)) {
		return false;
	}

	/*
	 * The message passed nfcs_ndef_iter_init(), so every read below succeeds
	 * while the buffer is unchanged. A buffer changed since is read inside
	 * its bounds all the same, and gives false (ndef.h).
	 */
	pos = it->pos;
	if (raw_read(it->msg, it->len, pos, &r) != 0) {
		LOG_DBG("next: record at offset %zu runs past the message, changed after the check",
			pos);
		return false;
	}
	dump_raw(it->msg, pos, r.end, "ndef record");

	out = (struct nfcs_ndef_record){
		.tnf = (enum nfcs_ndef_tnf)FIELD_GET(FLAG_TNF, r.flags),
		.type = (r.type_len != 0U) ? &it->msg[r.type_at] : NULL,
		.type_len = r.type_len,
		.id = (r.id_len != 0U) ? &it->msg[r.id_at] : NULL,
		.id_len = r.id_len,
		.payload = (r.payload_len != 0U) ? &it->msg[r.payload_at] : NULL,
		.payload_len = r.payload_len,
		.chunks = 1U,
		.offset = pos,
		.msg = it->msg,
		.msg_len = it->len,
	};

	/* A chunked payload: the chunks that continue it, up to the one with CF clear (NDEF 2.3.3).
	 */
	while ((r.flags & FLAG_CF) != 0U) {
		pos = r.end;
		if (raw_read(it->msg, it->len, pos, &r) != 0) {
			LOG_DBG("next: chunk at %zu runs past the message, changed after the check",
				pos);
			return false;
		}
		dump_raw(it->msg, pos, r.end, "ndef chunk");
		/* No sum can wrap: every chunk lies inside the message. */
		out.payload_len += r.payload_len;
		out.chunks++;
		out.payload = NULL;
	}

	it->pos = r.end;
	*rec = out;

	return true;
}

int nfcs_ndef_payload_copy(const struct nfcs_ndef_record *rec, size_t offset, uint8_t *buf,
			   size_t cap, size_t *len)
{
	size_t skip = offset;
	size_t done = 0U;
	size_t pos;
	size_t n;
	struct raw r;

	if ((rec == NULL) || (buf == NULL) || (len == NULL)) {
		LOG_DBG("payload_copy: record, buffer or length is NULL");
		return -EINVAL;
	}
	if (offset > rec->payload_len) {
		LOG_DBG("payload_copy: offset %zu is above the payload length %zu", offset,
			rec->payload_len);
		return -EINVAL;
	}

	n = MIN(cap, rec->payload_len - offset);

	if (rec->chunks <= 1U) {
		if (n != 0U) {
			(void)memcpy(buf, &rec->payload[offset], n);
		}
		*len = n;
		return 0;
	}

	/*
	 * The chunks' payloads one after another (NDEF 2.3.3), from the initial
	 * chunk on. A buffer changed since nfcs_ndef_next() is read inside its
	 * bounds all the same (ndef.h says what a caller may then expect).
	 */
	pos = rec->offset;
	while (done < n) {
		if (raw_read(rec->msg, rec->msg_len, pos, &r) != 0) {
			LOG_DBG("payload_copy: chunk at offset %zu runs past the message, changed "
				"after the walk",
				pos);
			return -EINVAL;
		}
		if (skip >= r.payload_len) {
			skip -= r.payload_len;
		} else {
			size_t k = MIN(r.payload_len - skip, n - done);

			(void)memcpy(&buf[done], &rec->msg[r.payload_at + skip], k);
			done += k;
			skip = 0U;
		}
		pos = r.end;
	}

	*len = n;

	return 0;
}

/* Length of @p s, NULL being "", counted up to FIELD_MAX + 1 at most. */
static size_t bounded_len(const char *s)
{
	size_t n = 0U;

	if (s != NULL) {
		while ((n <= FIELD_MAX) && (s[n] != '\0')) {
			n++;
		}
	}

	return n;
}

/* upper, lower and number of RTD 3, in US-ASCII (RTD 3.1). */
static bool is_alnum(char c)
{
	return ((c >= 'A') && (c <= 'Z')) || ((c >= 'a') && (c <= 'z')) ||
	       ((c >= '0') && (c <= '9'));
}

/* WKT-char of RTD 3. */
static bool is_wkt_char(char c)
{
	return is_alnum(c) || ((c != '\0') && (strchr(rtd_other, c) != NULL));
}

/* DNS-char of RTD 3. */
static bool is_dns_char(char c)
{
	return is_alnum(c) || (c == '.') || (c == '-');
}

/* A well-known name of RTD 3 (local or global) of @p n octets, at most FIELD_MAX. */
static bool wkt_name_ok(const char *name, size_t n)
{
	if ((n == 0U) || (n > FIELD_MAX) || !is_alnum(name[0])) {
		return false;
	}
	for (size_t i = 1U; i < n; i++) {
		if (!is_wkt_char(name[i])) {
			return false;
		}
	}

	return true;
}

/*
 * An external name of RTD 3 of @p n octets, at most FIELD_MAX: dns-part ":"
 * name-part, the first colon ending the dns-part.
 */
static bool ext_name_ok(const char *name, size_t n)
{
	size_t colon = 0U;

	if (n > FIELD_MAX) {
		return false;
	}
	while ((colon < n) && (name[colon] != ':')) {
		if (!is_dns_char(name[colon])) {
			return false;
		}
		colon++;
	}
	if ((colon == 0U) || (colon == n) || (colon + 1U == n)) {
		return false;
	}
	for (size_t i = colon + 1U; i < n; i++) {
		if (!is_wkt_char(name[i])) {
			return false;
		}
	}

	return true;
}

/* A to Z as a to z, every other octet as it is: CHOSEN (ndef.h, nfcs_ndef_is_ext()). */
static uint8_t fold(uint8_t c)
{
	return ((c >= (uint8_t)'A') && (c <= (uint8_t)'Z'))
		       ? (uint8_t)(c + ((uint8_t)'a' - (uint8_t)'A'))
		       : c;
}

bool nfcs_ndef_is_wkt(const struct nfcs_ndef_record *rec, const char *name)
{
	size_t n = bounded_len(name);

	if ((rec == NULL) || !wkt_name_ok(name, n) || (rec->tnf != NFCS_NDEF_TNF_WELL_KNOWN) ||
	    (rec->type_len != n)) {
		return false;
	}

	/* With case: RTD 3.3. */
	return memcmp(rec->type, (const uint8_t *)name, n) == 0;
}

bool nfcs_ndef_is_ext(const struct nfcs_ndef_record *rec, const char *name)
{
	size_t n = bounded_len(name);

	if ((rec == NULL) || !ext_name_ok(name, n) || (rec->tnf != NFCS_NDEF_TNF_EXTERNAL) ||
	    (rec->type_len != n)) {
		return false;
	}

	/* Case ignored, character by character: RTD 3.3. */
	for (size_t i = 0U; i < n; i++) {
		if (fold(rec->type[i]) != fold((uint8_t)name[i])) {
			return false;
		}
	}

	return true;
}

/*
 * True when the @p n octets of @p type begin with "urn:nfc:", A to Z taken as
 * a to z: RTD 2.1, 2.2 and 3.1 keep that prefix out of a record.
 */
#ifdef CONFIG_NFC_STACK_NDEF_BUILD
static bool urn_prefixed(const char *type, size_t n)
{
	if (n < sizeof(urn_prefix) - 1U) {
		return false;
	}
	for (size_t i = 0U; i < sizeof(urn_prefix) - 1U; i++) {
		if (fold((uint8_t)type[i]) != (uint8_t)urn_prefix[i]) {
			return false;
		}
	}

	return true;
}

/* Check 2 of nfcs_ndef_append(): the rules for the record's TNF (NDEF 3.2.6, RTD 3). */
static bool tnf_rules_ok(const struct nfcs_ndef_new_record *rec, size_t type_len, size_t id_len)
{
	switch (rec->tnf) {
	case NFCS_NDEF_TNF_EMPTY:
		return (type_len == 0U) && (id_len == 0U) && (rec->payload_len == 0U);
	case NFCS_NDEF_TNF_WELL_KNOWN:
		/* RTD 2.1, 3, 3.1 */
		return wkt_name_ok(rec->type, type_len) && !urn_prefixed(rec->type, type_len);
	case NFCS_NDEF_TNF_MEDIA:
	case NFCS_NDEF_TNF_ABSOLUTE_URI:
		/*
		 * A TYPE is required (NDEF 3.2.6, 3.2.10). Its contents are not checked:
		 * RFC 2046 and RFC 3986 are not among the sources (ndef.h).
		 */
		return type_len != 0U;
	case NFCS_NDEF_TNF_EXTERNAL:
		/* RTD 2.2, 3, 3.1 */
		return ext_name_ok(rec->type, type_len) && !urn_prefixed(rec->type, type_len);
	case NFCS_NDEF_TNF_UNKNOWN:
		return type_len == 0U;
	default:
		/* 0x06 Unchanged, 0x07 Reserved, or not a TNF at all. */
		return false;
	}
}

/* Check 4 of nfcs_ndef_append(): an ID already in the checked message buf[0 .. len - 1]. */
static bool id_taken(const uint8_t *buf, size_t len, const char *id, size_t id_len)
{
	struct raw r;

	for (size_t pos = 0U; pos < len; pos = r.end) {
		/* Cannot fail: the message passed check_msg() in the same call. */
		(void)raw_read(buf, len, pos, &r);
		if ((r.id_len == id_len) &&
		    (memcmp(&buf[r.id_at], (const uint8_t *)id, id_len) == 0)) {
			return true;
		}
	}

	return false;
}

int nfcs_ndef_append(uint8_t *buf, size_t cap, size_t *len, const struct nfcs_ndef_new_record *rec)
{
	struct nfcs_ndef_error err;
	size_t type_len;
	size_t id_len;
	size_t last = 0U;
	size_t fixed;
	size_t pos;
	bool sr;

	/* Check 1: the arguments. */
	if ((buf == NULL) || (len == NULL) || (rec == NULL)) {
		LOG_DBG("append: buffer, length or record is NULL");
		return -EINVAL;
	}
	if (*len > cap) {
		LOG_DBG("append: message length %zu is above the buffer's %zu", *len, cap);
		return -EINVAL;
	}
	if ((rec->payload == NULL) && (rec->payload_len != 0U)) {
		LOG_DBG("append: NULL payload of %" PRIu32 " bytes", rec->payload_len);
		return -EINVAL;
	}
	type_len = bounded_len(rec->type);
	id_len = bounded_len(rec->id);
	if ((type_len > FIELD_MAX) || (id_len > FIELD_MAX)) {
		LOG_DBG("append: TYPE or ID longer than %u octets", FIELD_MAX);
		return -EINVAL;
	}

	/* Check 2: the rules of the record's TNF. */
	if (!tnf_rules_ok(rec, type_len, id_len)) {
		LOG_DBG("append: the record breaks a rule for TNF %d (TYPE %zu, ID %zu, payload "
			"%" PRIu32 " octets)",
			(int)rec->tnf, type_len, id_len, rec->payload_len);
		return -EINVAL;
	}

	/* Check 3: the message already in the buffer. check_msg() logs the fault. */
	if ((*len != 0U) && (check_msg(buf, *len, &err, &last) != 0)) {
		LOG_DBG("append: the message in the buffer is malformed");
		return -EPROTO;
	}

	/* Check 4: IDs are unique in a message, NDEF 3.2.11. */
	if ((id_len != 0U) && id_taken(buf, *len, rec->id, id_len)) {
		LOG_DBG("append: a record in the message already has this ID of %zu octets",
			id_len);
		return -EINVAL;
	}

	/* Check 5: the record's size against what is left, never as a sum that can wrap. */
	sr = rec->payload_len <= SHORT_PAYLOAD_MAX;
	fixed = (size_t)HDR_FIXED + (sr ? PLEN_SHORT : PLEN_NORMAL) +
		((id_len != 0U) ? IDLEN_SIZE : 0U) + type_len + id_len;
	if ((fixed > cap - *len) || (rec->payload_len > cap - *len - fixed)) {
		LOG_DBG("append: record of %zu + %" PRIu32 " octets does not fit the %zu left",
			fixed, rec->payload_len, cap - *len);
		return -EMSGSIZE;
	}

	/* The record, in the order of NDEF Figure 3 (Figure 4 with SR set). */
	pos = *len;
	buf[pos++] = ((*len == 0U) ? FLAG_MB : 0U) | FLAG_ME | (sr ? FLAG_SR : 0U) |
		     ((id_len != 0U) ? FLAG_IL : 0U) | FIELD_PREP(FLAG_TNF, rec->tnf);
	buf[pos++] = (uint8_t)type_len;
	if (sr) {
		buf[pos++] = (uint8_t)rec->payload_len;
	} else {
		sys_put_be32(rec->payload_len, &buf[pos]);
		pos += PLEN_NORMAL;
	}
	if (id_len != 0U) {
		buf[pos++] = (uint8_t)id_len;
	}
	if (type_len != 0U) {
		(void)memcpy(&buf[pos], rec->type, type_len);
		pos += type_len;
	}
	if (id_len != 0U) {
		(void)memcpy(&buf[pos], rec->id, id_len);
		pos += id_len;
	}
	if (rec->payload_len != 0U) {
		(void)memcpy(&buf[pos], rec->payload, rec->payload_len);
		pos += rec->payload_len;
	}

	/* The record that ended the message no longer does: NDEF 2.3.1, 3.2.2. */
	if (*len != 0U) {
		buf[last] &= (uint8_t)~FLAG_ME;
	}

	dump_raw(buf, *len, pos, "ndef record built");
	*len = pos;

	return 0;
}
#endif /* CONFIG_NFC_STACK_NDEF_BUILD */
