/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Text RTD 1.0 (NFCForum-TS-RTD_Text_1.0, 2006-07-24) sections 3.2.1, 3.3,
 *          Tables 2 and 3; NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0, 2006-07-24)
 *          sections 3.2.1, 3.2.2, 3.2.3, Tables 2 and 3; NFC Forum NDEF 1.0
 *          (NFCForum-TS-NDEF_1.0, 2006-07-24) section 3.2.9; RFC 3629 (UTF-8, November 2003)
 *          section 4
 */

/*
 * Payloads of the well-known Text and URI records. The contract, the order
 * of the checks and every CHOSEN behaviour are in
 * include/nfc_stack/ndef_wkt.h. "TEXT" below is NFC Forum Text RTD 1.0,
 * "URI" is NFC Forum URI RTD 1.0, "NDEF" is NFC Forum NDEF 1.0, "RFC 3629"
 * is IETF RFC 3629. Part of the NDEF codec, and logs to its module.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/ndef_wkt.h>

LOG_MODULE_DECLARE(nfcs_l4_ndef, CONFIG_NFC_STACK_NDEF_LOG_LEVEL);

/* The status byte of a Text payload: TEXT Table 3. Bit 6 is RFU (TEXT 3.2.1). */
#define STATUS_UTF16    BIT(7)          /* TEXT Table 3: 1 for UTF-16 */
#define STATUS_LANG_LEN GENMASK(5, 0)   /* TEXT Table 3, 3.3: mask 0x3F */
#define LANG_MAX        STATUS_LANG_LEN /* six bits of length: TEXT Table 3, 3.3 */
#define US_ASCII_MAX    0x7FU           /* the language code is US-ASCII: TEXT Table 2 */

/* Octets 0 to 31 in a URI make the record one to discard: URI 3.2.3. */
#define URI_CONTROL_MAX 0x1FU

/* The most one record's PAYLOAD_LENGTH holds, 32 bits: NDEF 3.2.9. */
#define PAYLOAD_LENGTH_MAX UINT32_MAX

/* The identifier code takes the first octet of a URI payload: URI Table 2. */
#define URI_CODE_LEN 1U
/* The status byte takes the first octet of a Text payload: TEXT Table 2. */
#define STATUS_LEN   1U

/*
 * CHOSEN: a debug dump of a payload shows at most its first DUMP_MAX octets,
 * and the line before it gives the whole length. Zephyr's hexdump length is
 * a 12-bit field, so a longer dump would be cut short without a word.
 */
#define DUMP_MAX 64U

/*
 * URI Table 3: what each identifier code stands for, indexed by the code.
 * 0x00 puts nothing in front (URI 3.2.2). 0x24 to 0xFF are RFU, read as 0x00
 * and never written (URI 3.2.2); they have no entry here.
 */
static const char *const uri_prefix[] = {
	"",                           /* 0x00 */
	"http://www.",                /* 0x01 */
	"https://www.",               /* 0x02 */
	"http://",                    /* 0x03 */
	"https://",                   /* 0x04 */
	"tel:",                       /* 0x05 */
	"mailto:",                    /* 0x06 */
	"ftp://anonymous:anonymous@", /* 0x07 */
	"ftp://ftp.",                 /* 0x08 */
	"ftps://",                    /* 0x09 */
	"sftp://",                    /* 0x0A */
	"smb://",                     /* 0x0B */
	"nfs://",                     /* 0x0C */
	"ftp://",                     /* 0x0D */
	"dav://",                     /* 0x0E */
	"news:",                      /* 0x0F */
	"telnet://",                  /* 0x10 */
	"imap:",                      /* 0x11 */
	"rtsp://",                    /* 0x12 */
	"urn:",                       /* 0x13 */
	"pop:",                       /* 0x14 */
	"sip:",                       /* 0x15 */
	"sips:",                      /* 0x16 */
	"tftp:",                      /* 0x17 */
	"btspp://",                   /* 0x18 */
	"btl2cap://",                 /* 0x19 */
	"btgoep://",                  /* 0x1A */
	"tcpobex://",                 /* 0x1B */
	"irdaobex://",                /* 0x1C */
	"file://",                    /* 0x1D */
	"urn:epc:id:",                /* 0x1E */
	"urn:epc:tag:",               /* 0x1F */
	"urn:epc:pat:",               /* 0x20 */
	"urn:epc:raw:",               /* 0x21 */
	"urn:epc:",                   /* 0x22 */
	"urn:nfc:",                   /* 0x23 */
};

/* The first RFU identifier code: URI Table 3. */
#define URI_CODE_RFU 0x24U

BUILD_ASSERT(ARRAY_SIZE(uri_prefix) == URI_CODE_RFU, "URI Table 3 has codes 0x00 to 0x23");

/*
 * One alternative of UTF8-char in RFC 3629 section 4: a lead octet from
 * @c first to @c last, then @c tails octets, the first of them from @c lo
 * to @c hi and each other one a UTF8-tail.
 */
struct utf8_form {
	uint8_t first;
	uint8_t last;
	uint8_t tails;
	uint8_t lo;
	uint8_t hi;
};

/* UTF8-tail: RFC 3629 section 4. */
#define UTF8_TAIL_FIRST 0x80U
#define UTF8_TAIL_LAST  0xBFU

/* UTF8-1 to UTF8-4: RFC 3629 section 4. A lead octet in none of them matches no UTF8-char. */
static const struct utf8_form utf8_forms[] = {
	{0x00U, 0x7FU, 0U, 0U, 0U},                          /* UTF8-1 */
	{0xC2U, 0xDFU, 1U, UTF8_TAIL_FIRST, UTF8_TAIL_LAST}, /* UTF8-2 */
	{0xE0U, 0xE0U, 2U, 0xA0U, UTF8_TAIL_LAST},           /* UTF8-3 */
	{0xE1U, 0xECU, 2U, UTF8_TAIL_FIRST, UTF8_TAIL_LAST}, /* UTF8-3 */
	{0xEDU, 0xEDU, 2U, UTF8_TAIL_FIRST, 0x9FU},          /* UTF8-3 */
	{0xEEU, 0xEFU, 2U, UTF8_TAIL_FIRST, UTF8_TAIL_LAST}, /* UTF8-3 */
	{0xF0U, 0xF0U, 3U, 0x90U, UTF8_TAIL_LAST},           /* UTF8-4 */
	{0xF1U, 0xF3U, 3U, UTF8_TAIL_FIRST, UTF8_TAIL_LAST}, /* UTF8-4 */
	{0xF4U, 0xF4U, 3U, UTF8_TAIL_FIRST, 0x8FU},          /* UTF8-4 */
};

/*
 * Reads @p s as UTF8-char after UTF8-char from its first octet (RFC 3629
 * section 4). Returns the offset of the lead octet of the first UTF8-char
 * that does not match, or @p len when all of @p s matches.
 */
static size_t utf8_check(const uint8_t *s, size_t len)
{
	size_t pos = 0;

	while (pos < len) {
		const struct utf8_form *form = NULL;

		for (size_t i = 0; i < ARRAY_SIZE(utf8_forms); i++) {
			if ((s[pos] >= utf8_forms[i].first) && (s[pos] <= utf8_forms[i].last)) {
				form = &utf8_forms[i];
				break;
			}
		}

		if ((form == NULL) || (form->tails > len - pos - 1U)) {
			return pos;
		}

		for (size_t k = 1; k <= form->tails; k++) {
			uint8_t lo = (k == 1U) ? form->lo : UTF8_TAIL_FIRST;
			uint8_t hi = (k == 1U) ? form->hi : UTF8_TAIL_LAST;

			if ((s[pos + k] < lo) || (s[pos + k] > hi)) {
				return pos;
			}
		}

		pos += 1U + form->tails;
	}

	return len;
}

/* Returns the offset of the first octet of @p s that is 0x00 to 0x1F (URI 3.2.3), or @p len. */
static size_t control_check(const uint8_t *s, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		if (s[i] <= URI_CONTROL_MAX) {
			return i;
		}
	}

	return len;
}

/* Stores @p fault and @p offset in @p err, when it is not NULL, and returns -EPROTO. */
static int wkt_fault(struct nfcs_ndef_wkt_error *err, enum nfcs_ndef_wkt_fault fault, size_t offset)
{
	LOG_DBG("payload is malformed: fault %d at octet %zu", (int)fault, offset);
	if (err != NULL) {
		err->fault = fault;
		err->offset = offset;
	}

	return -EPROTO;
}

/* Dumps a payload at debug level, at most DUMP_MAX octets of it. */
static void wkt_dump(const char *what, const uint8_t *payload, size_t len)
{
	size_t n = MIN(len, (size_t)DUMP_MAX);

	LOG_DBG("%s payload: %zu octets, the first %zu dumped", what, len, n);
	if (n > 0U) {
		LOG_HEXDUMP_DBG(payload, n, what);
	}
}

int nfcs_ndef_text_parse(const uint8_t *payload, size_t len, struct nfcs_ndef_text *text,
			 struct nfcs_ndef_wkt_error *err)
{
	uint8_t lang_len;

	if ((text == NULL) || ((payload == NULL) && (len > 0U))) {
		LOG_DBG("text_parse: text is NULL, or payload is NULL with length %zu", len);
		return -EINVAL;
	}

	wkt_dump("text_parse", payload, len);

	if (len == 0U) {
		LOG_DBG("text_parse: no status byte");
		return wkt_fault(err, NFCS_NDEF_WKT_FAULT_EMPTY, 0);
	}

	lang_len = payload[0] & STATUS_LANG_LEN;
	if (lang_len > len - STATUS_LEN) {
		LOG_DBG("text_parse: language code of %u octets, %zu after the status byte",
			lang_len, len - STATUS_LEN);
		return wkt_fault(err, NFCS_NDEF_WKT_FAULT_TEXT_LANG_TRUNCATED, 0);
	}

	/* Bit 6, RFU, is ignored: TEXT 3.2.1. */
	text->enc =
		((payload[0] & STATUS_UTF16) != 0U) ? NFCS_NDEF_TEXT_UTF16 : NFCS_NDEF_TEXT_UTF8;
	text->lang_len = lang_len;
	text->lang = (lang_len > 0U) ? &payload[STATUS_LEN] : NULL;
	/* m = payload length - language code length - 1: TEXT 3.2.1. */
	text->text_len = len - STATUS_LEN - lang_len;
	text->text = (text->text_len > 0U) ? &payload[STATUS_LEN + lang_len] : NULL;

	LOG_DBG("text_parse: %s, language code %u octets, text %zu octets",
		(text->enc == NFCS_NDEF_TEXT_UTF16) ? "UTF-16" : "UTF-8", lang_len, text->text_len);

	return 0;
}

#ifdef CONFIG_NFC_STACK_NDEF_BUILD
int nfcs_ndef_text_build(uint8_t *buf, size_t cap, size_t *len,
			 const struct nfcs_ndef_new_text *text)
{
	size_t lang_len = 0;
	size_t need;

	if ((buf == NULL) || (len == NULL) || (text == NULL) || (text->lang == NULL) ||
	    ((text->text == NULL) && (text->text_len > 0U)) ||
	    ((text->enc != NFCS_NDEF_TEXT_UTF8) && (text->enc != NFCS_NDEF_TEXT_UTF16))) {
		LOG_DBG("text_build: a pointer is NULL, or the encoding is not UTF-8 or UTF-16");
		return -EINVAL;
	}

	/* 1 to 63 octets (TEXT 3.3, Table 3), each US-ASCII (TEXT Table 2). */
	while ((lang_len <= LANG_MAX) && (text->lang[lang_len] != '\0')) {
		if ((uint8_t)text->lang[lang_len] > US_ASCII_MAX) {
			LOG_DBG("text_build: language code octet %zu is above 0x7F", lang_len);
			return -EINVAL;
		}
		lang_len++;
	}
	if ((lang_len == 0U) || (lang_len > LANG_MAX)) {
		LOG_DBG("text_build: language code is empty or longer than %u octets",
			(unsigned int)LANG_MAX);
		return -EINVAL;
	}

	/*
	 * One record's PAYLOAD_LENGTH holds at most 0xFFFFFFFF (NDEF 3.2.9). NDEF
	 * carries a longer payload in chunks, which this builder does not make.
	 */
	if ((uint64_t)text->text_len > (uint64_t)PAYLOAD_LENGTH_MAX - STATUS_LEN - lang_len) {
		LOG_DBG("text_build: text of %zu octets exceeds one record's PAYLOAD_LENGTH",
			text->text_len);
		return -EINVAL;
	}

	need = STATUS_LEN + lang_len + text->text_len;
	if (need > cap) {
		LOG_DBG("text_build: payload needs %zu octets, buffer has %zu", need, cap);
		*len = need;
		return -EMSGSIZE;
	}

	/* TEXT Table 2: status byte, language code, text. Bit 6 written 0: TEXT 3.2.1. */
	buf[0] = (uint8_t)(((text->enc == NFCS_NDEF_TEXT_UTF16) ? STATUS_UTF16 : 0U) | lang_len);
	(void)memcpy(&buf[STATUS_LEN], text->lang, lang_len);
	if (text->text_len > 0U) {
		(void)memcpy(&buf[STATUS_LEN + lang_len], text->text, text->text_len);
	}
	*len = need;

	wkt_dump("text_build", buf, need);

	return 0;
}
#endif /* CONFIG_NFC_STACK_NDEF_BUILD */

int nfcs_ndef_uri_parse(const uint8_t *payload, size_t len, struct nfcs_ndef_uri *uri,
			struct nfcs_ndef_wkt_error *err)
{
	const uint8_t *field;
	size_t field_len;
	size_t at;

	if ((uri == NULL) || ((payload == NULL) && (len > 0U))) {
		LOG_DBG("uri_parse: uri is NULL, or payload is NULL with length %zu", len);
		return -EINVAL;
	}

	wkt_dump("uri_parse", payload, len);

	if (len == 0U) {
		LOG_DBG("uri_parse: no identifier code");
		return wkt_fault(err, NFCS_NDEF_WKT_FAULT_EMPTY, 0);
	}

	field = &payload[URI_CODE_LEN];
	field_len = len - URI_CODE_LEN;

	at = control_check(field, field_len);
	if (at < field_len) {
		LOG_DBG("uri_parse: octet 0x%02x at offset %zu is 0x00 to 0x1F", field[at],
			URI_CODE_LEN + at);
		return wkt_fault(err, NFCS_NDEF_WKT_FAULT_URI_CONTROL, URI_CODE_LEN + at);
	}

	at = utf8_check(field, field_len);
	if (at < field_len) {
		LOG_DBG("uri_parse: not UTF-8 from offset %zu, lead octet 0x%02x",
			URI_CODE_LEN + at, field[at]);
		return wkt_fault(err, NFCS_NDEF_WKT_FAULT_URI_UTF8, URI_CODE_LEN + at);
	}

	uri->code = payload[0];
	/* An RFU code is read as 0x00: URI 3.2.2. */
	uri->prefix = (uri->code < URI_CODE_RFU) ? uri_prefix[uri->code] : uri_prefix[0];
	uri->field = (field_len > 0U) ? field : NULL;
	uri->field_len = field_len;

	LOG_DBG("uri_parse: code 0x%02x%s, field %zu octets", uri->code,
		(uri->code < URI_CODE_RFU) ? "" : " (RFU, read as 0x00)", field_len);

	return 0;
}

#ifdef CONFIG_NFC_STACK_NDEF_BUILD
int nfcs_ndef_uri_build(uint8_t *buf, size_t cap, size_t *len, const char *uri)
{
	const uint8_t *octets = (const uint8_t *)uri;
	size_t uri_len;
	size_t at;
	size_t need;
	size_t skip = 0;
	uint8_t code = 0;

	if ((buf == NULL) || (len == NULL) || (uri == NULL) || (uri[0] == '\0')) {
		LOG_DBG("uri_build: a pointer is NULL, or the URI is empty");
		return -EINVAL;
	}

	uri_len = strlen(uri);

	at = control_check(octets, uri_len);
	if (at < uri_len) {
		LOG_DBG("uri_build: octet 0x%02x at %zu is 0x01 to 0x1F", octets[at], at);
		return -EINVAL;
	}

	at = utf8_check(octets, uri_len);
	if (at < uri_len) {
		LOG_DBG("uri_build: not UTF-8 from octet %zu, lead octet 0x%02x", at, octets[at]);
		return -EINVAL;
	}

	/* The longest string of URI Table 3, 0x01 to 0x23, that starts the URI. */
	for (size_t c = 1; c < URI_CODE_RFU; c++) {
		size_t n = strlen(uri_prefix[c]);

		if ((n > skip) && (strncmp(uri, uri_prefix[c], n) == 0)) {
			code = (uint8_t)c;
			skip = n;
		}
	}

	need = URI_CODE_LEN + uri_len - skip;
	if (need > cap) {
		LOG_DBG("uri_build: payload needs %zu octets, buffer has %zu", need, cap);
		*len = need;
		return -EMSGSIZE;
	}

	/* URI Table 2: identifier code, then the rest of the URI. */
	buf[0] = code;
	(void)memcpy(&buf[URI_CODE_LEN], &uri[skip], uri_len - skip);
	*len = need;

	LOG_DBG("uri_build: code 0x%02x, field %zu octets", code, uri_len - skip);
	wkt_dump("uri_build", buf, need);

	return 0;
}
#endif /* CONFIG_NFC_STACK_NDEF_BUILD */
