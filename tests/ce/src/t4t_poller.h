/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 14.6 and 16.1 to 16.2
 *          (Tables 54 to 63, 74 to 78; the poll-side columns)
 */

/**
 * @file
 * @brief A remote reader of the Type 4 suites: RATS and the ISO-DEP block
 *        protocol, poll side, written from Digital 2.3 for these tests.
 *
 * It sends each frame to the emulating stack through the fake radio
 * (ce_step()) and runs nfcs_process() once per frame. It checks what the
 * card sends against the poll-side rules (block number, chained blocks not
 * empty and within FSD) with ztest assertions.
 */

#ifndef NFC_STACK_TEST_CE_T4T_POLLER_H_
#define NFC_STACK_TEST_CE_T4T_POLLER_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/xfer.h>

#include "common.h"

/** SEL_RES of a Type 4A tag: b7 b6 = 01b. Digital 2.3 Table 20. */
#define T4P_SEL_RES 0x20U
/** RATS PARAM: FSDI 8h (FSD 256), DID 0. Digital 2.3 Tables 55, 56. */
#define T4P_PARAM   0x80U

/* PCB values. Digital 2.3 Tables 75 to 77. */
#define T4P_I      0x02U
#define T4P_CHAIN  0x10U
#define T4P_DIDF   0x08U
#define T4P_NADF   0x04U
#define T4P_R_ACK  0xA2U
#define T4P_R_NAK  0xB2U
#define T4P_S_DESL 0xC2U
#define T4P_S_WTX  0xF2U

/** NFC-A identity of a Type 4A tag. */
extern const struct nfcs_listen_a t4p_id;

/** One reader. */
struct t4p {
	/** The emulating stack. */
	struct nfcs_stack *stack;
	/** Reader block number. Req 16.2.4.1. */
	uint8_t bn;
	/** Send the DID field with this value. */
	bool use_did;
	uint8_t did;
	/** FSC of the ATS, FSD of the RATS. */
	uint16_t fsc;
	uint16_t fsd;
	/** @ref NFCS_EVT_CE_NDEF_WRITTEN and @ref NFCS_EVT_CE_DEACTIVATED seen. */
	unsigned int written;
	unsigned int left;
	/** Frames sent by the card, and blocks it chained, over the reader's life. */
	unsigned int card_chained;
	unsigned int reader_chained;
};

/** FSC or FSD for a code of Digital 2.3 Tables 56 and 60; RFU taken as Ch. */
uint16_t t4p_fs(uint8_t code);

/** FSCI the stack is expected to announce for frames of @p frame_max bytes without CRC_A. */
uint8_t t4p_expected_fsci(size_t frame_max);

/** Start @p stack on @p profile, field on, activation; a fresh reader. */
void t4p_start(struct t4p *r, struct nfcs_stack *stack, const struct nfcs_ce_profile *profile);

/**
 * Send one frame of @p len bytes as the reader and run the stack once.
 *
 * Counts the events. @return What the card sent, or NULL.
 */
const struct fake_rf_sent *t4p_frame(struct t4p *r, const uint8_t *data, size_t len);

/** RATS with @p param; checks the ATS and takes FSC and FSD. @return The ATS. */
const struct fake_rf_sent *t4p_rats(struct t4p *r, uint8_t param);

/** Build the prologue of a block of PCB @p pcb into @p blk; @return its length. */
size_t t4p_prologue(const struct t4p *r, uint8_t pcb, uint8_t *blk);

/**
 * One command APDU and its whole response, with chaining both ways.
 *
 * @retval 0          The response is at @p rsp.
 * @retval -ETIMEDOUT The card did not answer a block.
 * @retval -EMSGSIZE  The response is longer than @p cap.
 */
int t4p_apdu(struct t4p *r, const uint8_t *cmd, size_t len, uint8_t *rsp, size_t cap,
	     size_t *rsp_len);

/** t4p_apdu() that expects success; @return the status word. */
uint16_t t4p_sw(struct t4p *r, const uint8_t *cmd, size_t len, uint8_t *rsp, size_t cap,
		size_t *rsp_len);

/** An nfcs_exchange_fn over t4p_apdu(); @p ctx is a struct t4p. */
int t4p_exchange(void *ctx, struct nfcs_xfer *xfer);

/** The two commands that select the NDEF Tag Application and then file @p fid. */
void t4p_select(struct t4p *r, uint16_t fid);

#endif /* NFC_STACK_TEST_CE_T4T_POLLER_H_ */
