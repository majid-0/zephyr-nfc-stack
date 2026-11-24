/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * The application the footprint of every profile is measured on
 * (scripts/footprint.py, doc/footprint.md). It starts a stack and calls what
 * the build offers, so that the linker keeps exactly the parts of the stack
 * the profile has: a reader on the ST25R3916 or the PN7160 node reads, writes
 * and walks an NDEF message, and the NFCT node emulates a card. A call whose
 * option is off is not compiled. Built for the size of the image and run on
 * nothing: no card is ever in the field, so nothing here is checked.
 */

#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/ndef.h>
#include <nfc_stack/ndef_wkt.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

/* The message buffer of the reader, and of a Type 4 tag that is emulated. */
#define MSG_CAP 64U

#if defined(CONFIG_NFC_STACK_ST25R3916)
NFCS_STACK_DT_DEFINE(st_stack, DT_NODELABEL(nfc_st));
#endif
#if defined(CONFIG_NFC_STACK_PN7160)
NFCS_STACK_DT_DEFINE(nci_stack, DT_NODELABEL(nfc_nci));
#endif
#if defined(CONFIG_NFC_STACK_NFCT)
NFCS_STACK_DT_DEFINE(nfct_stack, DT_NODELABEL(nfct));
#endif

#if defined(CONFIG_NFC_STACK_CE_T2T)
/* SENS_RES 44h 00h: double-size NFCID1; SEL_RES 00h: Type 2 tag. Digital 2.3 Req 6.8.2.3. */
static const struct nfcs_listen_a card_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x00,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
};
#endif

#if defined(CONFIG_NFC_STACK_CE_T4T)
/* SEL_RES 20h: ISO-DEP (Type 4A). Digital 2.3 Table 19. */
static const struct nfcs_listen_a card4_id = {
	.sens_res = {0x44, 0x00},
	.sel_res = 0x20,
	.nfcid1_len = 7U,
	.nfcid1 = {0x04, 0x11, 0x21, 0x31, 0x41, 0x51, 0x61},
};
static uint8_t card4_msg[MSG_CAP];
static size_t card4_msg_len;

NFCS_CE_T4T_DEFINE(card4, &card4_id, card4_msg, sizeof(card4_msg), &card4_msg_len, false);
#endif

#if defined(CONFIG_NFC_STACK_CE_T2T)
static uint8_t card_mem[NFCS_CE_T2T_MEM_MIN];

NFCS_CE_T2T_DEFINE(card, &card_id, card_mem, sizeof(card_mem), false);
#endif

/* What a reader does with a message it has read: walk it, and read a Text or URI record. */
static void walk_message(const uint8_t *msg, size_t len)
{
	if (IS_ENABLED(CONFIG_NFC_STACK_NDEF)) {
		struct nfcs_ndef_iter it;
		struct nfcs_ndef_record rec;

		if (nfcs_ndef_iter_init(&it, msg, len, NULL) == 0) {
			while (nfcs_ndef_next(&it, &rec)) {
				if (IS_ENABLED(CONFIG_NFC_STACK_NDEF_WKT)) {
					struct nfcs_ndef_text text;
					struct nfcs_ndef_uri uri;

					(void)nfcs_ndef_text_parse(rec.payload, rec.payload_len,
								   &text, NULL);
					(void)nfcs_ndef_uri_parse(rec.payload, rec.payload_len,
								  &uri, NULL);
				}
			}
		}
	}
}

/* A message of one Text record and one URI record, to write to a tag. */
static size_t build_message(uint8_t *msg, size_t cap)
{
	size_t len = 0U;

	if (IS_ENABLED(CONFIG_NFC_STACK_NDEF_BUILD)) {
		uint8_t payload[MSG_CAP / 2U];
		size_t plen = 0U;
		struct nfcs_ndef_new_record rec = {
			.tnf = NFCS_NDEF_TNF_WELL_KNOWN,
			.type = "U",
			.payload = payload,
		};

		if (IS_ENABLED(CONFIG_NFC_STACK_NDEF_WKT)) {
			(void)nfcs_ndef_uri_build(payload, sizeof(payload), &plen,
						  "https://example.org");
		}
		rec.payload_len = (uint32_t)plen;
		(void)nfcs_ndef_append(msg, cap, &len, &rec);
	}

	return len;
}

/* A reader: start polling, and with the first target found read, write and release it. */
static void __maybe_unused reader(struct nfcs_stack *stack)
{
	struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
	struct nfcs_event evt;
	uint8_t msg[MSG_CAP];
	size_t len = 0U;

	if (IS_ENABLED(CONFIG_NFC_STACK_POLL_B)) {
		cfg.poll_techs |= NFCS_TECH_BIT(NFCS_TECH_B);
	}
	if (IS_ENABLED(CONFIG_NFC_STACK_POLL_F)) {
		cfg.poll_techs |= NFCS_TECH_BIT(NFCS_TECH_F);
	}
	if (IS_ENABLED(CONFIG_NFC_STACK_POLL_V)) {
		cfg.poll_techs |= NFCS_TECH_BIT(NFCS_TECH_V);
	}

	if (nfcs_start(stack, &cfg) != 0) {
		return;
	}

	if ((nfcs_process(stack, &evt, K_NO_WAIT) == 0) && (evt.type == NFCS_EVT_TARGET_FOUND) &&
	    IS_ENABLED(CONFIG_NFC_STACK_RW)) {
		if (nfcs_rw_read_ndef(stack, msg, sizeof(msg), &len) == 0) {
			walk_message(msg, len);
		}
		if (IS_ENABLED(CONFIG_NFC_STACK_TAG_T2T_WRITE) ||
		    IS_ENABLED(CONFIG_NFC_STACK_TAG_T4T_WRITE) ||
		    IS_ENABLED(CONFIG_NFC_STACK_TAG_T5T_WRITE)) {
			len = build_message(msg, sizeof(msg));
			if (len != 0U) {
				(void)nfcs_rw_write_ndef(stack, msg, len);
			}
		}
		(void)nfcs_rw_release(stack, NFCS_RELEASE_SLEEP);
	}

	(void)nfcs_stop(stack);
}

#if defined(CONFIG_NFC_STACK_CE_T2T) || defined(CONFIG_NFC_STACK_CE_T4T)
/* A card: emulate the kind the build has, and wait for a reader that never comes. */
static void __maybe_unused emulate(struct nfcs_stack *stack)
{
	struct nfcs_discovery_cfg cfg = {0};
	struct nfcs_event evt;

#if defined(CONFIG_NFC_STACK_CE_T4T)
	cfg.listen = &card4;
#else
	cfg.listen = &card;
#endif

	if (nfcs_start(stack, &cfg) == 0) {
		(void)nfcs_process(stack, &evt, K_NO_WAIT);
		(void)nfcs_stop(stack);
	}
}
#endif

int main(void)
{
#if defined(CONFIG_NFC_STACK_ST25R3916)
	if (IS_ENABLED(CONFIG_NFC_STACK_POLL)) {
		reader(&st_stack);
	}
#endif
#if defined(CONFIG_NFC_STACK_PN7160)
	if (IS_ENABLED(CONFIG_NFC_STACK_POLL)) {
		reader(&nci_stack);
	}
#endif
#if defined(CONFIG_NFC_STACK_NFCT) &&                                                              \
	(defined(CONFIG_NFC_STACK_CE_T2T) || defined(CONFIG_NFC_STACK_CE_T4T))
	emulate(&nfct_stack);
#endif

	return 0;
}
