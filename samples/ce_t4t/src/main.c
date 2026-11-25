/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES) and 6.8.2
 *          (SEL_RES, Table 19); NFC Forum URI RTD 1.0 (2006-07-24)
 */

/*
 * ce_t4t: the board is a Type 4 tag. A phone or a reader reads its one NDEF record, a URI. The
 * stack answers the reader's frames inside nfcs_process(), in the thread that calls it (ce.h);
 * the app builds the message once and reports the events the stack returns.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/ndef.h>
#include <nfc_stack/ndef_wkt.h>
#include <nfc_stack/stack.h>

/* CHOSEN: bytes of the NDEF message the tag holds; a reader can write one up to this size. */
#define MSG_CAP 64U

/* CHOSEN: how long one nfcs_process() waits for the reader. */
#define PROCESS_WAIT_MS 1000

/* The URI the tag holds; the codec stores the scheme as a prefix code (URI RTD 1.0, Table 3). */
#define TAG_URI "https://example.org"

#define OUT(fmt, ...) printk("ce_t4t: " fmt "\n", ##__VA_ARGS__)

NFCS_STACK_DT_DEFINE(stack, DT_NODELABEL(nfct));

/*
 * SENS_RES 44h 00h: a double-size NFCID1 (Digital 2.3 section 6.6.3); SEL_RES 20h: ISO-DEP, a
 * Type 4A tag (Digital 2.3 section 6.8.2, Table 19). The identifier is CHOSEN.
 */
static const struct nfcs_listen_a card_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x11, 0x21, 0x31, 0x41, 0x51, 0x61},
};

static uint8_t msg[MSG_CAP];
static size_t msg_len;

NFCS_CE_T4T_DEFINE(card, &card_id, msg, sizeof(msg), &msg_len, false);

/* One URI record into msg[]; returns 0 or the error of the codec. */
static int build_message(void)
{
	uint8_t payload[MSG_CAP / 2U];
	size_t plen = 0U;
	struct nfcs_ndef_new_record rec = {
		.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
		.type = "U",
		.payload = payload,
	};
	int ret = nfcs_ndef_uri_build(payload, sizeof(payload), &plen, TAG_URI);

	if (ret != 0) {
		return ret;
	}
	rec.payload_len = (uint32_t)plen;
	msg_len = 0U;

	return nfcs_ndef_append(msg, sizeof(msg), &msg_len, &rec);
}

static void report(const struct nfcs_event *event)
{
	switch (event->type) {
	case NFCS_EVT_FIELD:
		OUT("reader field %s", event->field_present ? "on" : "off");
		break;
	case NFCS_EVT_CE_ACTIVATED:
		OUT("a reader activated the tag");
		break;
	case NFCS_EVT_CE_DEACTIVATED:
		OUT("the tag was deactivated");
		break;
	case NFCS_EVT_CE_NDEF_WRITTEN:
		OUT("a reader wrote a message of %u bytes", (unsigned int)msg_len);
		break;
	default:
		OUT("event %d", (int)event->type);
		break;
	}
}

int main(void)
{
	const struct nfcs_discovery_cfg cfg = {.listen = &card};
	struct nfcs_event event;
	uint32_t idle = 0U;
	int ret = build_message();

	OUT("message: %d, %u bytes", ret, (unsigned int)msg_len);
	if (ret == 0) {
		ret = nfcs_start(&stack, &cfg);
	}
	OUT("start card emulation: %d", ret);

	while (ret == 0) {
		ret = nfcs_process(&stack, &event, K_MSEC(PROCESS_WAIT_MS));
		if (ret == -EAGAIN) {
			if ((idle++ % 10U) == 0U) {
				OUT("waiting for a reader (%u idle waits)", idle);
			}
			ret = 0;
		} else if (ret == 0) {
			report(&event);
		}
	}

	/* An error: only nfcs_stop() is legal (stack.h). samples/pump_thread restarts. */
	OUT("error %d: stopping", ret);
	(void)nfcs_stop(&stack);

	return 0;
}
