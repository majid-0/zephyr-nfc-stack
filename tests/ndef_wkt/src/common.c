/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum URI RTD 1.0 (NFCForum-TS-RTD_URI_1.0, 2006-07-24) section 3.2.2, Table 3
 */

#include <string.h>

#include <zephyr/ztest.h>

#include "common.h"

/* URI 3.2.2, Table 3 (printed pages 5 and 6), one entry per code. */
const char *const doc_uri_prefix[DOC_URI_CODES] = {
	"",                           /* 0x00: no prepending */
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

void raw_init(struct raw_pl *p)
{
	memset(p->b, 0, sizeof(p->b));
	p->n = 0U;
}

void raw_byte(struct raw_pl *p, uint8_t v)
{
	zassert_true(p->n < sizeof(p->b), "raw payload full");
	p->b[p->n++] = v;
}

void raw_bytes(struct raw_pl *p, const void *d, size_t n)
{
	zassert_true(n <= sizeof(p->b) - p->n, "raw payload full");
	if (n > 0U) {
		memcpy(&p->b[p->n], d, n);
	}
	p->n += n;
}

void raw_str(struct raw_pl *p, const char *s)
{
	raw_bytes(p, s, strlen(s));
}

void raw_fill(struct raw_pl *p, uint8_t v, size_t n)
{
	zassert_true(n <= sizeof(p->b) - p->n, "raw payload full");
	memset(&p->b[p->n], v, n);
	p->n += n;
}
