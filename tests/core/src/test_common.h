/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/** @file Fixture shared by the core test suites. */

#ifndef NFC_STACK_TEST_COMMON_H_
#define NFC_STACK_TEST_COMMON_H_

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "fake_backend.h"

/** The stack under test. */
extern struct nfcs_stack test_stack;

/** The fake backend it runs on. */
extern struct fake_backend *const test_fake;

/** Poll for NFC-A only. */
extern const struct nfcs_discovery_cfg test_poll_a;

/** One "target activated" event: NFC-A, Type 2, 64-byte commands. */
extern const struct nfcs_backend_event test_evt_activated[1];

/** ztest `before` hook: stop the stack if a test left it running, reset the fake. */
void test_before(void *fixture);

/** Start the stack and consume @ref test_evt_activated; asserts on failure. */
void test_start_with_target(void);

#endif /* NFC_STACK_TEST_COMMON_H_ */
