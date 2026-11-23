/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.6.3 (Table 10) and 6.7.2 (NFCID1)
 */

/* Shared state and steps of the NFCT chip layer suite. */

#ifndef NFC_STACK_TEST_NFCT_COMMON_H_
#define NFC_STACK_TEST_NFCT_COMMON_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/nfct.h>

#include "nfct_hw.h"
#include "nfct_model.h"

/** A wait long enough for any event the model raises at once. */
#define T_WAIT K_MSEC(100)

extern const struct device *const t_dev;
/** What the cancel function given to nfct_open() answers. */
extern volatile bool t_cancel;
/** How often it was asked. */
extern volatile unsigned int t_cancel_asked;
extern uint8_t t_rx[300];
extern struct nfct_evt t_evt;

/** Identities with single, double and triple size NFCID1 (Digital 2.3 Table 10). */
extern const struct nfct_id t_id4;
extern const struct nfct_id t_id7;
extern const struct nfct_id t_id10;

/** nfct_wait() into t_evt and t_rx. */
int t_wait(k_timeout_t timeout);

/** Wait for one event of @p type. */
void t_expect(enum nfct_evt_type type);

/** Open the device with the test's cancel function. */
void t_open(void);

/** Open and start listening with @p id, no field. */
void t_listen(const struct nfct_id *id);

/** Listening with @p id, field on, collision resolution run, SELECTED taken. */
void t_selected(const struct nfct_id *id);

/** The reader sends @p bits of @p data with @p flags; the listener must hear it. */
void t_send(const uint8_t *data, size_t bits, uint32_t flags);

/** The reader sends @p len bytes with CRC_A; expect them as one frame. */
void t_frame(const uint8_t *data, size_t len);

#endif /* NFC_STACK_TEST_NFCT_COMMON_H_ */
