/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/** @file The emulated chip behind the radio under test, shared by the suites of this app. */

#ifndef NFC_STACK_TEST_RF_ST25R3916_TARGET_H_
#define NFC_STACK_TEST_RF_ST25R3916_TARGET_H_

#include <zephyr/drivers/emul.h>

/** The emulated chip of node "nfc", behind rf_conf_target.rf. */
extern const struct emul *const target_emul;

/** The far end of the conformance suite back to no card, no script and no record. */
void target_far_end_reset(void);

#endif /* NFC_STACK_TEST_RF_ST25R3916_TARGET_H_ */
