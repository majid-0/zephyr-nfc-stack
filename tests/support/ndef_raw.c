/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NDEF 1.0 (NFCForum-TS-NDEF_1.0, 2006-07-24) sections 3.1, 3.2 to 3.2.9,
 *          Figures 3 and 4
 */

#include <string.h>

#include <zephyr/sys/byteorder.h>

#include "ndef_raw.h"

void ndef_raw_init(struct ndef_raw *w, uint8_t *buf, size_t cap)
{
	w->buf = buf;
	w->cap = cap;
	w->len = 0U;
	w->overflow = false;
}

void ndef_raw_bytes(struct ndef_raw *w, const void *data, size_t n)
{
	if (w->overflow || n > w->cap - w->len || (data == NULL && n > 0U)) {
		w->overflow = true;
		return;
	}
	if (n > 0U) {
		memcpy(&w->buf[w->len], data, n);
		w->len += n;
	}
}

void ndef_raw_fill(struct ndef_raw *w, uint8_t value, size_t n)
{
	if (w->overflow || n > w->cap - w->len) {
		w->overflow = true;
		return;
	}
	memset(&w->buf[w->len], value, n);
	w->len += n;
}

size_t ndef_raw_header(struct ndef_raw *w, uint8_t flags, uint8_t type_len, uint32_t payload_len,
		       uint8_t id_len)
{
	size_t start = w->len;
	uint8_t be[4];

	/* NDEF Figure 3: flags octet, then TYPE_LENGTH. */
	ndef_raw_bytes(w, &flags, 1U);
	ndef_raw_bytes(w, &type_len, 1U);

	if ((flags & NDEF_RAW_SR) != 0U) {
		/* NDEF 3.2.9, Figure 4: one octet. */
		uint8_t one = (uint8_t)payload_len;

		ndef_raw_bytes(w, &one, 1U);
	} else {
		/* NDEF 3.2.9, 3.1: four octets, most significant first. */
		sys_put_be32(payload_len, be);
		ndef_raw_bytes(w, be, sizeof(be));
	}

	if ((flags & NDEF_RAW_IL) != 0U) {
		/* NDEF 3.2.5: ID_LENGTH is there only with IL set. */
		ndef_raw_bytes(w, &id_len, 1U);
	}

	return start;
}

size_t ndef_raw_record(struct ndef_raw *w, uint8_t flags, const char *type, const char *id,
		       const uint8_t *payload, uint32_t payload_len)
{
	size_t type_len = (type != NULL) ? strlen(type) : 0U;
	size_t id_len = ((flags & NDEF_RAW_IL) != 0U && id != NULL) ? strlen(id) : 0U;
	size_t start;

	if (type_len > UINT8_MAX || id_len > UINT8_MAX) {
		w->overflow = true;
		return w->len;
	}

	start = ndef_raw_header(w, flags, (uint8_t)type_len, payload_len, (uint8_t)id_len);
	/* NDEF Figure 3: TYPE, ID, PAYLOAD, in that order. */
	ndef_raw_bytes(w, type, type_len);
	ndef_raw_bytes(w, id, id_len);
	if (payload != NULL) {
		ndef_raw_bytes(w, payload, payload_len);
	}

	return start;
}
