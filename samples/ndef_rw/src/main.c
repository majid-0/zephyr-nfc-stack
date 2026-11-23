/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) section 2.3.3 and Table 1;
 *          NFC Forum RTD 1.0 (NFCForum-TS-RTD_1.0, 2006-07-24) sections 2.2 and 3;
 *          NFC Forum Text RTD 1.0 (NFCForum-TS-RTD_Text_1.0, 2006-07-24) sections 3.2.1 and 3.4
 *          and NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0, 2006-07-24) sections 3.2.1,
 *          3.2.2 and 3.2.3, only as include/nfc_stack/ndef_wkt.h states them;
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23), only as include/nfc_stack/rw.h states
 *          it (the sections are named there), for the meaning of each code on a Type 4 tag
 */

/*
 * ndef_rw: read the NDEF message of each Type 2 tag and each Type 4 tag
 * (an ISO-DEP target) found, print it as bytes and, with the NDEF codec
 * (CONFIG_NFC_STACK_NDEF), record by record, with the fields of each Text and
 * URI record. With CONFIG_NDEF_RW_WRITE, write the app's own message, built
 * with the codec, to it, read it back and compare. Each tag is then released with
 * NFCS_RELEASE_SLEEP, so that the next tag in the field is found next.
 *
 * Everything runs in the main thread, which is the stack's pump. Every line
 * the app prints starts with "ndef_rw:" and the uptime in milliseconds.
 * printk() is routed through the deferred log (CONFIG_LOG_PRINTK), so these
 * lines and the stack's own log lines come out in the order they were made.
 *
 * "NDEF" below is NFC Forum NDEF 1.0, "RTD" is NFC Forum RTD 1.0, "TEXT" is
 * NFC Forum Text RTD 1.0 and "URI" is NFC Forum URI RTD 1.0.
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/ndef.h>
#include <nfc_stack/ndef_wkt.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#if DT_HAS_COMPAT_STATUS_OKAY(st_st25r3916b)
#define CHIP_NODE   DT_INST(0, st_st25r3916b)
#define CHIP_COMPAT "st,st25r3916b"
#elif DT_HAS_COMPAT_STATUS_OKAY(st_st25r3916)
#define CHIP_NODE   DT_INST(0, st_st25r3916)
#define CHIP_COMPAT "st,st25r3916"
#else
#error "ndef_rw needs a devicetree node with status \"okay\" and compatible \"st,st25r3916\" or \"st,st25r3916b\" on an SPI bus; see README.md"
#endif

/*
 * How long one nfcs_process() call waits: the backend's poll period, so
 * that each -EAGAIN stands for about one poll that found nothing.
 */
#define PROCESS_WAIT_MS CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS

/* Time between two summary lines. */
#define SUMMARY_MS 10000

/* CHOSEN: wait before the next nfcs_start() after one failed. */
#define START_RETRY_MS 1000

/* Bytes per line of a message dump. */
#define DUMP_LINE 16U

/*
 * CHOSEN: records of a message printed one by one; the rest get one line
 * with their number, so that a message of many small records does not
 * overflow the log buffer (prj.conf) and lose the dump before it.
 */
#define RECORDS_MAX 16U

/* One line of the app's output: "ndef_rw: [uptime ms] ...". */
#define OUT(fmt, ...)                                                                              \
	printk("ndef_rw: [%8" PRIu32 " ms] " fmt "\n", k_uptime_get_32(), ##__VA_ARGS__)

NFCS_STACK_DT_DEFINE(stack, CHIP_NODE);

static const struct nfcs_discovery_cfg discovery = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
};

#if defined(CONFIG_NDEF_RW_WRITE)
/*
 * The message the app writes, built at start-up: a Text record (TEXT 3.2.1)
 * in English with the text below, a URI record (URI 3.2.1) of the URI below,
 * then an NFC Forum external type record "example.com:f" (RTD 2.2;
 * example.com is a domain kept for examples) with ID "b" and three bytes. 61
 * bytes; README.md, "The message it writes", lists them.
 */
static const uint8_t write_text[] = "zephyr-nfc-stack";
static const char write_uri[] = "https://www.example.com/";
static const uint8_t write_blob[] = {0x01, 0x02, 0x03};

static const struct nfcs_ndef_new_text write_text_rec = {
	.enc = NFCS_NDEF_TEXT_UTF8,
	.lang = "en",
	.text = write_text,
	.text_len = sizeof(write_text) - 1U,
};

/* The payloads of the Text and the URI record, built from the above. */
static uint8_t write_text_payload[32];
static uint8_t write_uri_payload[32];

/* The message built by build_write_msg(), and its length. */
static uint8_t write_msg[64];
static size_t write_len;
#endif

/* The codes of the table in stack.h, in the order the summary prints them. */
static const int codes[] = {
	0,          -ENOENT,  -EMSGSIZE, -ENOTSUP,   -ENOSPC, -EACCES, -EPROTO,
	-ETIMEDOUT, -EBADMSG, -ENOTCONN, -ECANCELED, -EBUSY,  -EINVAL, -EIO,
};

#define CODES ARRAY_SIZE(codes)

/* What the summary line reports, counted since reset; [CODES] is "other". */
static struct {
	uint32_t no_tag;
	uint32_t found;
	uint32_t found_t2t;
	uint32_t found_isodep;
	uint32_t found_other;
	uint32_t read[CODES + 1U];
	uint32_t write[CODES + 1U];
	uint32_t verify_match;
	uint32_t verify_differ;
	uint32_t release_ok;
	uint32_t release_err;
	uint32_t stack_err;
	uint32_t restarts;
} counts;

/* The message read from a tag. */
static uint8_t msg[CONFIG_NDEF_RW_MSG_SIZE];

/* One dump line as text, "xx " per byte. */
static char hex[DUMP_LINE * 3U + 1U];

#if defined(CONFIG_NFC_STACK_NDEF)
/* A record's TYPE and ID as text, at most 255 octets each (NDEF 4.3, as ndef.h gives it). */
static char type_text[UINT8_MAX + 1U];
static char id_text[UINT8_MAX + 1U];

/*
 * The payload of a Text or URI record, gathered whole for ndef_wkt.h. A
 * record lies inside msg[], so its payload fits.
 */
static uint8_t wkt_payload[CONFIG_NDEF_RW_MSG_SIZE];

/* CHOSEN: octets of a text or a URI field printed, so that a line stays short. */
#define WKT_SHOW 48U

/* A language code as text: at most 63 octets (lang_len in ndef_wkt.h). */
static char lang_text[64];
/* The first WKT_SHOW octets of a text or a URI field as text. */
static char wkt_text[WKT_SHOW + 1U];
#endif

static const char *err_name(int err)
{
	switch (err) {
	case 0:
		return "OK";
	case -EINVAL:
		return "EINVAL";
	case -ENOTSUP:
		return "ENOTSUP";
	case -EALREADY:
		return "EALREADY";
	case -EBUSY:
		return "EBUSY";
	case -ENOTCONN:
		return "ENOTCONN";
	case -EAGAIN:
		return "EAGAIN";
	case -ETIMEDOUT:
		return "ETIMEDOUT";
	case -EBADMSG:
		return "EBADMSG";
	case -EPROTO:
		return "EPROTO";
	case -EMSGSIZE:
		return "EMSGSIZE";
	case -ECANCELED:
		return "ECANCELED";
	case -EIO:
		return "EIO";
	case -ENODEV:
		return "ENODEV";
	case -ENOENT:
		return "ENOENT";
	case -ENOSPC:
		return "ENOSPC";
	case -EACCES:
		return "EACCES";
	default:
		return "not in stack.h";
	}
}

static const char *proto_name(enum nfcs_protocol proto)
{
	switch (proto) {
	case NFCS_PROTO_T2T:
		return "T2T";
	case NFCS_PROTO_T3T:
		return "T3T";
	case NFCS_PROTO_ISO_DEP:
		return "ISO-DEP";
	case NFCS_PROTO_T5T:
		return "T5T";
	default:
		return "?";
	}
}

/*
 * True when rw.h says that after @p err from an NDEF call on an ISO-DEP
 * target the session may be over: then every later exchange returns -EPROTO
 * and sends nothing until the target has been released and found again. An
 * -EPROTO the tag layer raised itself leaves the session usable, and the
 * caller cannot tell which it was, so the target is released either way.
 */
static bool isodep_session_may_be_over(enum nfcs_protocol proto, int err)
{
	return (proto == NFCS_PROTO_ISO_DEP) &&
	       ((err == -ETIMEDOUT) || (err == -EBADMSG) || (err == -EPROTO));
}

/* What rw.h says the codes of nfcs_rw_read_ndef() that depend on the tag mean, Type 2. */
static const char *read_meaning_t2t(int err)
{
	switch (err) {
	case -ENOTSUP:
		return "no Type 2 tag layer in this build, mapping major version not 1, more "
		       "than 4 lock or reserved areas, or the message lies beyond the first 1024 "
		       "bytes";
	case -ENOENT:
		return "no NDEF message: no magic number, read access not granted, or length 0";
	case -EPROTO:
		return "the tag refused a READ or did not answer it with 16 bytes, or its memory "
		       "structure breaks Type 2 Tag Operation 1.1";
	default:
		return NULL;
	}
}

/* The same for a Type 4 tag, an ISO-DEP target. */
static const char *read_meaning_t4t(int err)
{
	switch (err) {
	case -ENOTSUP:
		return "no Type 4 tag layer in this build, max_xfer below 260 bytes (nothing "
		       "sent), mapping major version not 2 (mapping 3.x included), or the message "
		       "would need a ReadBinary offset above 7FFFh in pieces of at most 255 bytes";
	case -ENOENT:
		return "no NDEF message: no NDEF Tag Application of mapping 2.x, NDEF file read "
		       "access not 00h, or NLEN 0";
	case -EPROTO:
		return "the tag refused a file select or a ReadBinary, an answer had the wrong "
		       "length or was too long, the capability container or NLEN breaks Type 4 "
		       "Tag Operation 3.0, or the ISO-DEP session had ended";
	default:
		return NULL;
	}
}

/* What rw.h says a code of nfcs_rw_read_ndef() means, for a target of @p proto. */
static const char *read_meaning(enum nfcs_protocol proto, int err)
{
	const char *tag = NULL;

	switch (err) {
	case -EINVAL:
		return "an argument is wrong";
	case -ENOTCONN:
		return "no active target when the call was made, or the backend lost it";
	case -EMSGSIZE:
		return "the message is longer than the buffer";
	case -ETIMEDOUT:
		return "the target did not answer in time";
	case -EBADMSG:
		return "an answer was damaged on air";
	case -EBUSY:
		return "another thread is inside the stack";
	case -ECANCELED:
		return "nfcs_stop() was called";
	case -EIO:
		return "the chip did not behave";
	default:
		break;
	}

	if (proto == NFCS_PROTO_T2T) {
		tag = read_meaning_t2t(err);
	} else if (proto == NFCS_PROTO_ISO_DEP) {
		tag = read_meaning_t4t(err);
	} else if (err == -ENOTSUP) {
		tag = "no tag layer for this protocol";
	}

	return (tag != NULL) ? tag : "not a code rw.h gives for this call";
}

#if defined(CONFIG_NDEF_RW_WRITE)
/*
 * What rw.h says the codes of nfcs_rw_write_ndef() that depend on the tag
 * mean, and what they leave on it, Type 2.
 */
static const char *write_meaning_t2t(int err)
{
	switch (err) {
	case -ENOTSUP:
		return "no Type 2 tag layer in this build, mapping major version not 1, more "
		       "than 4 lock or reserved areas, or the message would lie beyond the first "
		       "1024 bytes; the tag is unchanged";
	case -ENOENT:
		return "not an NDEF tag: no magic number, or read access not granted; the tag is "
		       "unchanged";
	case -EACCES:
		return "CC3 is not 00h (tag unchanged), or the tag refused a WRITE (unchanged if "
		       "it was the first WRITE, otherwise the old message is gone and the tag "
		       "shows an empty NDEF Message TLV)";
	case -EPROTO:
		return "the tag refused a READ or answered one wrongly, answered a WRITE with one "
		       "whole byte, or its memory structure is wrong; the tag may have been "
		       "changed";
	case -EMSGSIZE:
		return "a WRITE is longer than the target's max_xfer, or its answer was longer "
		       "than 1 byte; the tag may have been changed";
	default:
		return NULL;
	}
}

/* The same for a Type 4 tag, an ISO-DEP target. */
static const char *write_meaning_t4t(int err)
{
	switch (err) {
	case -ENOTSUP:
		return "no Type 4 tag layer in this build, max_xfer below 260 bytes, mapping major "
		       "version not 2 (mapping 3.x included), MLc of 1, or the message would need "
		       "an "
		       "UpdateBinary offset above 7FFFh in pieces of at most 255 bytes; the tag is "
		       "unchanged";
	case -ENOENT:
		return "not an NDEF tag: no NDEF Tag Application of mapping 2.x, or NDEF file read "
		       "access not 00h; the tag is unchanged";
	case -EACCES:
		return "NDEF file write access not 00h (tag unchanged), or the tag answered an "
		       "UpdateBinary with a status other than 9000h (assumed unchanged if it was "
		       "the first UpdateBinary, otherwise the old message is gone and the tag is "
		       "assumed to show NLEN 0000h)";
	case -EPROTO:
		return "during detection (tag unchanged), or an UpdateBinary answer was shorter "
		       "than its status or ended in a partial byte, or the backend gave -EPROTO "
		       "for an UpdateBinary (tag may have been changed), or the ISO-DEP session "
		       "had ended before the call (nothing sent)";
	case -EMSGSIZE:
		return "the answer to an UpdateBinary was longer than 2 bytes; the tag may have "
		       "been changed";
	default:
		return NULL;
	}
}

/*
 * What rw.h says a code of nfcs_rw_write_ndef() means for a target of
 * @p proto, and what it leaves on the tag.
 */
static const char *write_meaning(enum nfcs_protocol proto, int err)
{
	const char *tag = NULL;

	switch (err) {
	case -EINVAL:
		return "an argument is wrong; the tag is unchanged";
	case -ENOTCONN:
		return "no active target when the call was made (tag unchanged), or the backend "
		       "lost it during the call (tag may have been changed)";
	case -ENOSPC:
		return "the message does not fit the tag; the tag is unchanged";
	case -ETIMEDOUT:
		return "the target did not answer in time; the tag may have been changed";
	case -EBADMSG:
		return "an answer was damaged on air; the tag may have been changed";
	case -EBUSY:
		return "another thread is inside the stack; the tag may have been changed";
	case -ECANCELED:
		return "nfcs_stop() was called; the tag may have been changed";
	case -EIO:
		return "the chip did not behave; the tag may have been changed";
	default:
		break;
	}

	if (proto == NFCS_PROTO_T2T) {
		tag = write_meaning_t2t(err);
	} else if (proto == NFCS_PROTO_ISO_DEP) {
		tag = write_meaning_t4t(err);
	} else if (err == -ENOTSUP) {
		tag = "no tag layer for this protocol; the tag is unchanged";
	}

	return (tag != NULL) ? tag : "not a code rw.h gives for this call";
}
#endif

static size_t code_index(int err)
{
	for (size_t i = 0; i < CODES; i++) {
		if (codes[i] == err) {
			return i;
		}
	}

	return CODES;
}

/* Writes @p len bytes, at most DUMP_LINE, to hex[] as "xx xx ...". */
static const char *to_hex(const uint8_t *buf, size_t len)
{
	static const char digits[] = "0123456789abcdef";
	char *p = hex;

	for (size_t i = 0; i < MIN(len, DUMP_LINE); i++) {
		if (i != 0U) {
			*p++ = ' ';
		}
		*p++ = digits[buf[i] >> 4];
		*p++ = digits[buf[i] & 0x0FU];
	}
	*p = '\0';

	return hex;
}

/*
 * Prints @p len bytes of @p buf, DUMP_LINE per line, each line with its
 * offset: "tag N what offset: bytes", or "what offset: bytes" when @p seq is 0.
 */
static void dump(const char *what, uint32_t seq, const uint8_t *buf, size_t len)
{
	for (size_t off = 0; off < len; off += DUMP_LINE) {
		if (seq == 0U) {
			OUT("%s %04x: %s", what, (unsigned int)off, to_hex(&buf[off], len - off));
		} else {
			OUT("tag %" PRIu32 " %s %04x: %s", seq, what, (unsigned int)off,
			    to_hex(&buf[off], len - off));
		}
	}
}

#if defined(CONFIG_NFC_STACK_NDEF)
/* The name of each fault of ndef.h. */
static const char *fault_name(enum nfcs_ndef_fault fault)
{
	switch (fault) {
	case NFCS_NDEF_FAULT_TRUNCATED:
		return "TRUNCATED";
	case NFCS_NDEF_FAULT_NO_MB:
		return "NO_MB";
	case NFCS_NDEF_FAULT_MB_INSIDE:
		return "MB_INSIDE";
	case NFCS_NDEF_FAULT_CHUNK_NOT_UNCHANGED:
		return "CHUNK_NOT_UNCHANGED";
	case NFCS_NDEF_FAULT_CHUNK_ID:
		return "CHUNK_ID";
	case NFCS_NDEF_FAULT_UNCHANGED_OUTSIDE_CHUNK:
		return "UNCHANGED_OUTSIDE_CHUNK";
	case NFCS_NDEF_FAULT_EMPTY_NOT_EMPTY:
		return "EMPTY_NOT_EMPTY";
	case NFCS_NDEF_FAULT_TYPE_NOT_ALLOWED:
		return "TYPE_NOT_ALLOWED";
	case NFCS_NDEF_FAULT_CHUNK_ME:
		return "CHUNK_ME";
	case NFCS_NDEF_FAULT_TRAILING:
		return "TRAILING";
	default:
		return "?";
	}
}

/* The name of each fault of ndef_wkt.h. */
static const char *wkt_fault_name(enum nfcs_ndef_wkt_fault fault)
{
	switch (fault) {
	case NFCS_NDEF_WKT_FAULT_EMPTY:
		return "EMPTY";
	case NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED:
		return "TEXT_LANG_TRUNCATED";
	case NFCS_NDEF_WKT_FAULT_URI_CONTROL:
		return "URI_CONTROL";
	case NFCS_NDEF_WKT_FAULT_URI_UTF8:
		return "URI_UTF8";
	default:
		return "?";
	}
}

/* The name of a TNF, NDEF Table 1. */
static const char *tnf_name(enum nfcs_ndef_tnf tnf)
{
	switch (tnf) {
	case NFCS_NDEF_TNF_EMPTY:
		return "empty";
	case NFCS_NDEF_TNF_WELL_KNOWN:
		return "well-known";
	case NFCS_NDEF_TNF_MEDIA:
		return "media type";
	case NFCS_NDEF_TNF_ABSOLUTE_URI:
		return "absolute URI";
	case NFCS_NDEF_TNF_EXTERNAL:
		return "external";
	case NFCS_NDEF_TNF_UNKNOWN:
		return "unknown";
	case NFCS_NDEF_TNF_UNCHANGED:
		return "unchanged";
	default:
		return "reserved";
	}
}

/*
 * Writes @p len octets of @p src to @p dst as text: printable US-ASCII as it
 * is, others as '.'. The quote and the backslash are written as '.' too, so
 * that a TYPE or an ID cannot make the record line read as another one.
 */
static const char *to_text(char *dst, const uint8_t *src, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		bool plain = (src[i] >= 0x20U) && (src[i] <= 0x7EU) && (src[i] != (uint8_t)'\'') &&
			     (src[i] != (uint8_t)'\\');

		dst[i] = plain ? (char)src[i] : '.';
	}
	dst[len] = '\0';

	return dst;
}

/*
 * For a Text or URI record, prints its fields as ndef_wkt.h reads them, on
 * one line: the language, the encoding and the first WKT_SHOW octets of the
 * text (as text for UTF-8, as hex for UTF-16), or the identifier code and
 * the URI, prefix and field; or the fault of a malformed payload. Any other
 * record gets no line. Kept out of line for the reason print_records() is.
 */
static __noinline void print_wkt(uint32_t seq, const char *what, size_t index,
				 const struct nfcs_ndef_record *rec)
{
	struct nfcs_ndef_wkt_error err = {0};
	bool is_text = nfcs_ndef_is_wkt(rec, NFCS_NDEF_WKT_TEXT);
	size_t n = 0;
	int ret;

	if (!is_text && !nfcs_ndef_is_wkt(rec, NFCS_NDEF_WKT_URI)) {
		return;
	}

	/* Cannot fail: rec comes from nfcs_ndef_next(), and the payload fits (msg[]). */
	(void)nfcs_ndef_payload_copy(rec, 0, wkt_payload, sizeof(wkt_payload), &n);

	if (is_text) {
		struct nfcs_ndef_text text;

		ret = nfcs_ndef_text_parse(wkt_payload, n, &text, &err);
		if ((ret == 0) && (text.enc == NFCS_NDEF_TEXT_UTF8)) {
			OUT("tag %" PRIu32 " %s record %zu: Text, language '%s', UTF-8, %zu bytes, "
			    "the first %zu: '%s'",
			    seq, what, index, to_text(lang_text, text.lang, text.lang_len),
			    text.text_len, MIN(text.text_len, WKT_SHOW),
			    to_text(wkt_text, text.text, MIN(text.text_len, WKT_SHOW)));
		} else if (ret == 0) {
			OUT("tag %" PRIu32
			    " %s record %zu: Text, language '%s', UTF-16, %zu bytes, "
			    "the first %zu as hex: %s",
			    seq, what, index, to_text(lang_text, text.lang, text.lang_len),
			    text.text_len, MIN(text.text_len, DUMP_LINE),
			    to_hex(text.text, text.text_len));
		}
	} else {
		struct nfcs_ndef_uri uri;

		ret = nfcs_ndef_uri_parse(wkt_payload, n, &uri, &err);
		if (ret == 0) {
			OUT("tag %" PRIu32 " %s record %zu: URI, code %02x, field %zu bytes, the "
			    "first %zu after the prefix: '%s%s'",
			    seq, what, index, uri.code, uri.field_len, MIN(uri.field_len, WKT_SHOW),
			    uri.prefix, to_text(wkt_text, uri.field, MIN(uri.field_len, WKT_SHOW)));
		}
	}

	if (ret != 0) {
		OUT("tag %" PRIu32 " %s record %zu: malformed %s payload, %d %s: fault %s at "
		    "offset %zu",
		    seq, what, index, is_text ? "Text" : "URI", ret, err_name(ret),
		    wkt_fault_name(err.fault), err.offset);
	}
}

/*
 * Checks the message in msg[0 .. len - 1] with the NDEF codec and prints its
 * first RECORDS_MAX records: TNF, TYPE, ID, payload length and the first
 * DUMP_LINE bytes of the payload, which nfcs_ndef_payload_copy() reads,
 * chunked or not, and the fields of a Text or URI record (print_wkt()); then
 * how many more there are. A malformed message is
 * reported with its fault, record and offset.
 *
 * Kept out of line, so that its frame is not part of read_ndef()'s, which
 * lies on the deepest path of the stack (README.md, "Main stack size").
 */
static __noinline void print_records(uint32_t seq, const char *what, size_t len)
{
	struct nfcs_ndef_iter it;
	struct nfcs_ndef_record rec;
	struct nfcs_ndef_error err = {0};
	uint8_t head[DUMP_LINE];
	size_t index = 0;
	int ret = nfcs_ndef_iter_init(&it, msg, len, &err);

	if (ret != 0) {
		OUT("tag %" PRIu32 " %s: malformed NDEF message, %d %s: fault %s, record %zu at "
		    "offset %zu",
		    seq, what, ret, err_name(ret), fault_name(err.fault), err.record, err.offset);
		return;
	}

	while (nfcs_ndef_next(&it, &rec)) {
		size_t n = 0;

		if (index >= RECORDS_MAX) {
			index++;
			continue;
		}

		OUT("tag %" PRIu32 " %s record %zu at %zu: TNF %d %s, type '%s', id '%s', payload "
		    "%zu bytes in %zu chunk(s)",
		    seq, what, index, rec.offset, (int)rec.tnf, tnf_name(rec.tnf),
		    to_text(type_text, rec.type, rec.type_len),
		    to_text(id_text, rec.id, rec.id_len), rec.payload_len, rec.chunks);
		/* Cannot fail: rec comes from nfcs_ndef_next() and head is not NULL. */
		(void)nfcs_ndef_payload_copy(&rec, 0, head, sizeof(head), &n);
		OUT("tag %" PRIu32 " %s record %zu payload, first %zu bytes: %s", seq, what, index,
		    n, to_hex(head, n));
		print_wkt(seq, what, index, &rec);
		if (nfcs_ndef_is_ext(&rec, "example.com:f")) {
			OUT("tag %" PRIu32 " %s record %zu: the external type this app writes", seq,
			    what, index);
		}
		index++;
	}

	if (index > RECORDS_MAX) {
		OUT("tag %" PRIu32 " %s: %zu more record(s) not printed", seq, what,
		    index - RECORDS_MAX);
	}
}
#endif

static uint32_t us_since(int64_t start)
{
	return (uint32_t)k_ticks_to_us_ceil64(k_uptime_ticks() - start);
}

/*
 * One nfcs_rw_read_ndef() into msg[], with its result printed. @p what names
 * the read in the log, @p proto is the target's protocol. On 0, *len holds
 * the length read.
 */
static int read_ndef(uint32_t seq, enum nfcs_protocol proto, const char *what, size_t *len)
{
	int64_t start = k_uptime_ticks();
	int ret = nfcs_rw_read_ndef(&stack, msg, sizeof(msg), len);
	uint32_t us = us_since(start);

	counts.read[code_index(ret)]++;
	if (ret == 0) {
		OUT("tag %" PRIu32 " %s: 0 OK, %" PRIu32 " us, %u bytes", seq, what, us,
		    (unsigned int)*len);
		dump(what, seq, msg, *len);
#if defined(CONFIG_NFC_STACK_NDEF)
		print_records(seq, what, *len);
#endif
	} else if (ret == -EMSGSIZE) {
		OUT("tag %" PRIu32 " %s: %d %s, %" PRIu32 " us: the tag holds %u bytes, the "
		    "buffer has %u (CONFIG_NDEF_RW_MSG_SIZE)",
		    seq, what, ret, err_name(ret), us, (unsigned int)*len,
		    (unsigned int)sizeof(msg));
	} else {
		OUT("tag %" PRIu32 " %s: %d %s, %" PRIu32 " us: %s", seq, what, ret, err_name(ret),
		    us, read_meaning(proto, ret));
	}

	if (isodep_session_may_be_over(proto, ret)) {
		OUT("tag %" PRIu32 " %s: the ISO-DEP session may be over; release the target", seq,
		    what);
	}

	return ret;
}

#if defined(CONFIG_NDEF_RW_WRITE)
/*
 * Builds the Text and URI payloads with ndef_wkt.h, then write_msg[] from the
 * three records with nfcs_ndef_append(): TNF well-known with the names of
 * ndef_wkt.h as TYPE for the first two. Kept out of line so that recs[] is
 * not part of main()'s frame, which is on the deepest stack path (README.md,
 * "Main stack size"); it runs once, before the loop.
 */
static __noinline int build_write_msg(void)
{
	struct nfcs_ndef_new_record recs[] = {
		{
			.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
			.type = NFCS_NDEF_WKT_TEXT,
			.payload = write_text_payload,
		},
		{
			.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
			.type = NFCS_NDEF_WKT_URI,
			.payload = write_uri_payload,
		},
		{
			.tnf = NFCS_NDEF_TNF_EXTERNAL,
			.type = "example.com:f",
			.id = "b",
			.payload = write_blob,
			.payload_len = sizeof(write_blob),
		},
	};
	size_t n = 0;
	int ret;

	ret = nfcs_ndef_text_build(write_text_payload, sizeof(write_text_payload), &n,
				   &write_text_rec);
	if (ret != 0) {
		return ret;
	}
	/* At most sizeof(write_text_payload), so it fits PAYLOAD_LENGTH. */
	recs[0].payload_len = (uint32_t)n;

	ret = nfcs_ndef_uri_build(write_uri_payload, sizeof(write_uri_payload), &n, write_uri);
	if (ret != 0) {
		return ret;
	}
	recs[1].payload_len = (uint32_t)n;

	write_len = 0;
	for (size_t i = 0; i < ARRAY_SIZE(recs); i++) {
		ret = nfcs_ndef_append(write_msg, sizeof(write_msg), &write_len, &recs[i]);
		if (ret != 0) {
			return ret;
		}
	}

	return 0;
}

/*
 * Writes write_msg[], reads it back and compares. Runs only after a read that
 * returned 0 or -ENOENT: rw.h's codes that say the tag holds a message the
 * app has printed, or none. On an ISO-DEP target whose session the write may
 * have ended (rw.h, "A failed NDEF call on a Type 4 tag") the read back is
 * not made: it could only return -EPROTO without sending anything. A read
 * back that fails after a write that succeeded counts as a compare that
 * differs: what the tag holds was not confirmed. Returns the code after
 * which the stack has to be stopped, or 0.
 */
static int write_and_check(uint32_t seq, enum nfcs_protocol proto)
{
	int64_t start = k_uptime_ticks();
	int ret = nfcs_rw_write_ndef(&stack, write_msg, write_len);
	uint32_t us = us_since(start);
	bool written = ret == 0;
	size_t len = 0;

	counts.write[code_index(ret)]++;
	if (ret == 0) {
		OUT("tag %" PRIu32 " write %u bytes: 0 OK, %" PRIu32 " us", seq,
		    (unsigned int)write_len, us);
	} else {
		OUT("tag %" PRIu32 " write %u bytes: %d %s, %" PRIu32 " us: %s", seq,
		    (unsigned int)write_len, ret, err_name(ret), us, write_meaning(proto, ret));
	}

	if ((ret == -EIO) || (ret == -ECANCELED)) {
		return ret;
	}

	if (isodep_session_may_be_over(proto, ret)) {
		OUT("tag %" PRIu32 " read back: skipped, the ISO-DEP session may be over; release "
		    "the target; take the tag away and present it again to read it",
		    seq);
		return 0;
	}

	/* Read back after a failed write too: it shows what the tag holds now. */
	ret = read_ndef(seq, proto, "read back", &len);
	if (ret == 0) {
		size_t n = MIN(len, write_len);
		size_t diff = n;

		for (size_t i = 0; i < n; i++) {
			if (msg[i] != write_msg[i]) {
				diff = i;
				break;
			}
		}

		if ((diff == n) && (len == write_len)) {
			counts.verify_match++;
			OUT("tag %" PRIu32 " compare: match, %u bytes", seq, (unsigned int)len);
		} else {
			counts.verify_differ++;
			OUT("tag %" PRIu32
			    " compare: differ at offset %u (read %u bytes, wrote %u)",
			    seq, (unsigned int)diff, (unsigned int)len, (unsigned int)write_len);
		}
	} else if (written) {
		counts.verify_differ++;
		OUT("tag %" PRIu32 " compare: not made, the read back after the write gave %d %s",
		    seq, ret, err_name(ret));
	}

	return ((ret == -EIO) || (ret == -ECANCELED)) ? ret : 0;
}
#endif

/*
 * Reports the target nfcs_process() activated, reads its NDEF message,
 * writes one if the build asks for it, and releases it with SLEEP. Returns
 * 0, or the code after which the stack has to be stopped and started again.
 */
static int on_target(const struct nfcs_target *target)
{
	enum nfcs_protocol proto = target->protocol;
	uint32_t seq = ++counts.found;
	size_t len = 0;
	int ret;

	OUT("tag %" PRIu32 " found: id %u bytes %s, protocol %s, max_xfer %u", seq, target->id_len,
	    to_hex(target->id, MIN(target->id_len, NFCS_TARGET_ID_MAX)), proto_name(proto),
	    target->max_xfer);

	if (proto == NFCS_PROTO_T2T) {
		counts.found_t2t++;
	} else if (proto == NFCS_PROTO_ISO_DEP) {
		counts.found_isodep++;
	} else {
		counts.found_other++;
	}

	/* Any protocol: one without a tag layer is answered -ENOTSUP (rw.h). */
	ret = read_ndef(seq, proto, "read", &len);

#if defined(CONFIG_NDEF_RW_WRITE)
	if ((ret == 0) || (ret == -ENOENT)) {
		ret = write_and_check(seq, proto);
	} else if ((ret != -EIO) && (ret != -ECANCELED)) {
		OUT("tag %" PRIu32 " write: skipped, the read did not return 0 or -ENOENT", seq);
	}
#endif

	if ((ret == -EIO) || (ret == -ECANCELED)) {
		return ret;
	}

	ret = nfcs_rw_release(&stack, NFCS_RELEASE_SLEEP);
	OUT("tag %" PRIu32 " release SLEEP: %d %s", seq, ret, err_name(ret));
	if (ret == 0) {
		counts.release_ok++;
	} else {
		counts.release_err++;
	}

	return ret;
}

/*
 * Stops the stack after -EIO from nfcs_process() or a call on the target, as
 * stack.h says, or after a code that is not expected. The start follows in
 * main(), also when nfcs_stop() returns -EIO: the stack is stopped all the
 * same.
 */
static void stop_for_restart(int cause)
{
	int ret;

	counts.restarts++;
	OUT("%d %s: stopping the stack to start it again", cause, err_name(cause));
	ret = nfcs_stop(&stack);
	OUT("stop: %d %s", ret, err_name(ret));
}

/* Prints the count of every code, in the order of codes[], then "other". */
static void print_codes(const char *what, const uint32_t *c)
{
	BUILD_ASSERT(ARRAY_SIZE(codes) == 14U, "the format below names 14 codes");

	OUT("summary %s: OK %" PRIu32 ", ENOENT %" PRIu32 ", EMSGSIZE %" PRIu32 ", ENOTSUP %" PRIu32
	    ", ENOSPC %" PRIu32 ", EACCES %" PRIu32 ", EPROTO %" PRIu32 ", ETIMEDOUT %" PRIu32
	    ", EBADMSG %" PRIu32 ", ENOTCONN %" PRIu32 ", ECANCELED %" PRIu32 ", EBUSY %" PRIu32
	    ", EINVAL %" PRIu32 ", EIO %" PRIu32 ", other %" PRIu32,
	    what, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], c[12],
	    c[13], c[14]);
}

static void print_summary(void)
{
	OUT("summary: no-tag waits %" PRIu32 ", tags %" PRIu32 ", T2T %" PRIu32 ", ISO-DEP %" PRIu32
	    ", other %" PRIu32 ", compare match %" PRIu32 " differ %" PRIu32
	    ", releases OK %" PRIu32 " failed %" PRIu32 ", stack errors %" PRIu32
	    ", restarts %" PRIu32,
	    counts.no_tag, counts.found, counts.found_t2t, counts.found_isodep, counts.found_other,
	    counts.verify_match, counts.verify_differ, counts.release_ok, counts.release_err,
	    counts.stack_err, counts.restarts);
	print_codes("reads", counts.read);
	if (IS_ENABLED(CONFIG_NDEF_RW_WRITE)) {
		print_codes("writes", counts.write);
	}

#if !defined(CONFIG_ARCH_POSIX)
	size_t unused = 0;
	int ret = k_thread_stack_space_get(k_current_get(), &unused);

	OUT("main stack: %d %s, %u of %u bytes never used", ret, err_name(ret),
	    (unsigned int)unused, (unsigned int)CONFIG_MAIN_STACK_SIZE);
#endif
}

int main(void)
{
	const struct device *chip = DEVICE_DT_GET(CHIP_NODE);
	struct nfcs_event event;
	int64_t next_summary = k_uptime_get() + SUMMARY_MS;
	bool started = false;
	int ret;

	OUT("board %s, chip %s (" CHIP_COMPAT "), device ready %s", CONFIG_BOARD_TARGET, chip->name,
	    device_is_ready(chip) ? "yes" : "no");
	OUT("buffer %u bytes, write %s, poll period %d ms, summary every %d ms",
	    (unsigned int)sizeof(msg), IS_ENABLED(CONFIG_NDEF_RW_WRITE) ? "on" : "off",
	    CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS, SUMMARY_MS);
	OUT("tick %d Hz, device PM %s, runtime PM %s, thread stack %d bytes",
	    CONFIG_SYS_CLOCK_TICKS_PER_SEC, IS_ENABLED(CONFIG_PM_DEVICE) ? "y" : "n",
	    IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? "y" : "n", CONFIG_MAIN_STACK_SIZE);
	OUT("ISO-DEP targets %s (CONFIG_NFC_STACK_DIGITAL_ISODEP), tag layers T2T %s T4T %s, NDEF "
	    "codec %s",
	    IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ? "y" : "n",
	    IS_ENABLED(CONFIG_NFC_STACK_TAG_T2T) ? "y" : "n",
	    IS_ENABLED(CONFIG_NFC_STACK_TAG_T4T) ? "y" : "n",
	    IS_ENABLED(CONFIG_NFC_STACK_NDEF) ? "y" : "n");
#if defined(CONFIG_NDEF_RW_WRITE)
	ret = build_write_msg();
	if (ret != 0) {
		OUT("build the message to write: %d %s", ret, err_name(ret));
		return 0;
	}
	dump("message to write", 0, write_msg, write_len);
#endif

	while (true) {
		if (!started) {
			ret = nfcs_start(&stack, &discovery);
			OUT("start NFC-A discovery: %d %s", ret, err_name(ret));
			if (ret == 0) {
				started = true;
			} else {
				/* Not started, so nothing to stop, -EIO included (stack.h). */
				counts.stack_err++;
				k_msleep(START_RETRY_MS);
			}
		} else {
			ret = nfcs_process(&stack, &event, K_MSEC(PROCESS_WAIT_MS));
			if (ret == -EAGAIN) {
				counts.no_tag++;
				ret = 0;
			} else if (ret == 0) {
				/* NFCS_EVT_TARGET_FOUND is the only event (stack.h). */
				ret = on_target(event.target);
			} else {
				counts.stack_err++;
				OUT("process: %d %s", ret, err_name(ret));
			}

			/* -EIO as stack.h prescribes; any other code here is not expected. */
			if (ret != 0) {
				stop_for_restart(ret);
				started = false;
			}
		}

		if (k_uptime_get() >= next_summary) {
			print_summary();
			next_summary += SUMMARY_MS;
		}
	}

	return 0;
}
