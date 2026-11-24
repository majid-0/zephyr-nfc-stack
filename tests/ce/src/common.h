/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/** @file Fixture of the card emulation suite: stacks on scripted radios. */

#ifndef NFC_STACK_TEST_CE_COMMON_H_
#define NFC_STACK_TEST_CE_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#include "fake_backend.h"
#include "rf_fake.h"

/** Reply time of the fake radios, in microseconds (the fake's own choice). */
#define CE_REPLY_US 2000U

/** The fake behind every radio of the suite. */
extern struct fake_rf ce_fake;
/** The fake backend of node ce_both. */
extern struct fake_backend *const ce_both_fake;

/** On node ce_radio: listen NFC-A at the RF and frame tiers, collision resolution, field info. */
extern struct nfcs_stack ce_stack;
/** On node ce_frame: as ce_radio, but the frame tier only. */
extern struct nfcs_stack ce_frame_stack;
/** On node ce_nosdd: the RF tier but no collision resolution of its own. */
extern struct nfcs_stack ce_nosdd_stack;
/** On node ce_both: a backend and a radio. */
extern struct nfcs_stack ce_both_stack;
/** On node ce_slow: as ce_frame, but the radio states no reply time. */
extern struct nfcs_stack ce_slow_stack;
/** Largest frame of the radio of node ce_small: too small for a Type 4 tag. */
#define CE_SMALL_FRAME 29U
/** On node ce_small: as ce_frame, but frames of CE_SMALL_FRAME bytes. */
extern struct nfcs_stack ce_small_stack;
/** On node ce_raw: as ce_radio, with caller parity in listen. */
extern struct nfcs_stack ce_raw_stack;
/** On node ce_bfv: the frame tier in listen NFC-A, NFC-B, NFC-F and NFC-V. */
extern struct nfcs_stack ce_bfv_stack;
/** On node ce_st25r: the listen side of rf_st25r3916 (NFC-A, RF tier, no reply time). */
extern struct nfcs_stack ce_st25r_stack;
/** On node ce_nfct: the listen side of rf_nfct (NFC-A, RF tier, caller parity, auto sleep). */
extern struct nfcs_stack ce_nfct_stack;
/** On node ce_bare: neither. */
extern struct nfcs_stack ce_bare_stack;

/** NFC-A identity of a Type 2 tag, double-size NFCID1. */
extern const struct nfcs_listen_a ce_id_t2t;

/** ztest `before`: stop every stack, reset the fakes. */
void ce_before(void *fixture);
/** ztest `after`: the fake saw no provider precondition broken. */
void ce_after(void *fixture);

/** Queue a listen step of @p kind with @p len bytes of @p data (@p bits when not whole). */
void ce_step(enum fake_rf_step_kind kind, const uint8_t *data, size_t bits);

/** Run nfcs_process() on @p stack with K_NO_WAIT and expect event @p type. */
void ce_expect_event(struct nfcs_stack *stack, enum nfcs_event_type type);

/** Queue an activation and expect @ref NFCS_EVT_CE_ACTIVATED. */
void ce_activate(struct nfcs_stack *stack);

/**
 * Send one frame of @p bits bits to @p stack as the reader and run it.
 *
 * @param left Out: the stack reported @ref NFCS_EVT_CE_DEACTIVATED.
 * @return The frame the stack sent, or NULL when it sent none.
 */
const struct fake_rf_sent *ce_frame(struct nfcs_stack *stack, const uint8_t *data, size_t bits,
				    bool *left);

/** @name Handlers that answer nothing (NFCS_CE_SILENT), for profiles that never run. @{ */
enum nfcs_ce_action ce_silent_frame(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				    size_t rsp_cap, size_t *rsp_bits);
enum nfcs_ce_action ce_silent_apdu(void *user, const uint8_t *cmd, size_t cmd_len, uint8_t *rsp,
				   size_t rsp_cap, size_t *rsp_len);
enum nfcs_ce_action ce_silent_raw(void *user, const uint8_t *cmd, const uint8_t *cmd_par,
				  size_t cmd_bits, uint8_t *rsp, uint8_t *rsp_par, size_t rsp_cap,
				  size_t *rsp_bits);
/** @} */

#endif /* NFC_STACK_TEST_CE_COMMON_H_ */
