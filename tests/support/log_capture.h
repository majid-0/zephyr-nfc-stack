/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * A log backend for tests: it keeps the last messages of every log module,
 * with their level and source, so that a test can check that a component
 * logged what its header promises. Needs CONFIG_LOG and
 * CONFIG_LOG_MODE_IMMEDIATE, so that a message is kept before the call that
 * logged it returns.
 */

#ifndef NFC_STACK_TEST_LOG_CAPTURE_H_
#define NFC_STACK_TEST_LOG_CAPTURE_H_

#include <stddef.h>
#include <stdint.h>

/**
 * Messages kept; older ones are dropped. The trace of one start now holds the
 * commands and responses of a PN7160's contactless interface blocks, some 30 lines.
 */
#define LOG_CAPTURE_DEPTH 96U

/** Forget every message kept. */
void log_capture_clear(void);

/** Messages logged since the last clear (also those no longer kept). */
size_t log_capture_count(void);

/**
 * Messages kept whose level is @p level or more severe (LOG_LEVEL_ERR is the
 * most severe), whose source name contains @p source (NULL: any source), and
 * whose text contains every one of the NULL-terminated list @p words, case
 * ignored.
 */
size_t log_capture_find(uint8_t level, const char *source, const char *const *words);

/** Print the messages kept, for a failing test. */
void log_capture_dump(void);

#endif /* NFC_STACK_TEST_LOG_CAPTURE_H_ */
