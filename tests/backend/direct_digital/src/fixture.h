/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ, 30h);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Table 10 (SENS_RES)
 */

/**
 * @file
 * @brief Fixture of the direct-use suite on the digital backend: one stack on
 *        the emulated ST25R3916B of node "nfc", NFC-A card models in its
 *        field, a frame tap that records, and readers of the chip's air log.
 *
 * Every test starts with the stack stopped, no tap, no listener, no card,
 * and an empty air log.
 */

#ifndef NFC_STACK_TEST_DIRECT_DIGITAL_FIXTURE_H_
#define NFC_STACK_TEST_DIRECT_DIGITAL_FIXTURE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "nfca_card.h"
#include "nfca_card_emul.h"
#include "st25r3916_emul.h"

extern struct nfcs_stack dd_stack;
extern const struct emul *const dd_emul;

/** Cards the tests can put in the field. */
#define DD_CARDS  2
/** Type 2 memory of each card. */
#define DD_MEMORY 256

extern struct nfca_card dd_cards[DD_CARDS];
extern struct nfca_card_config dd_cfgs[DD_CARDS];
extern uint8_t dd_memory[DD_CARDS][DD_MEMORY];

/** READ command code. T2TOP 1.1 section 5.1. */
#define DD_T2T_READ 0x30U

/** Long enough for a poll to find a card. */
#define DD_FIND_TIMEOUT K_SECONDS(2)

/** One frame the tap saw. */
struct dd_frame {
	bool tx;
	size_t bits;
	uint32_t rx_status;
	uint8_t data[24];
	k_tid_t thread;
};

/** Frames the tap keeps. */
#define DD_TAP_MAX 160

extern struct dd_frame dd_tap_log[DD_TAP_MAX];
extern size_t dd_tap_count;
/** Frames the tap saw beyond DD_TAP_MAX. */
extern size_t dd_tap_lost;

/** The tap that records into dd_tap_log. */
void dd_tap(void *user, bool tx, const uint8_t *data, size_t bits, uint32_t rx_status);

/** A Type 2 card at @p i with a 7-byte NFCID1 ending in @p last, and @p sel_res. */
void dd_card_add(size_t i, uint8_t last, uint8_t sel_res);

/** nfcs_start() for @p techs; asserts 0. */
void dd_start(uint32_t techs);

/** nfcs_process() until TARGET_FOUND; asserts it. */
const struct nfcs_target *dd_find(void);

/** One READ of block @p block through nfcs_rw_exchange(); its result. */
int dd_read(uint8_t block, uint8_t *rx);

/** Air log events: count and one event. */
uint32_t dd_air_count(void);
struct st25r3916_emul_air_event dd_air(uint32_t i);

void dd_before(void *fixture);
void dd_after(void *fixture);

#endif /* NFC_STACK_TEST_DIRECT_DIGITAL_FIXTURE_H_ */
