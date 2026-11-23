/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief A scripted exchange function for tests.
 *
 * A script is a list of steps. Each step names the command the code under
 * test must send next and what to give back: an answer, or an error. The
 * script stands in for a chip backend.
 */

#ifndef NFC_STACK_TEST_XFER_SCRIPT_H_
#define NFC_STACK_TEST_XFER_SCRIPT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/xfer.h>

/** One expected command and its scripted outcome. */
struct nfcs_script_step {
	/** The command the code under test must send. */
	const uint8_t *tx;
	/** Its length in bytes. */
	size_t tx_len;
	/** The answer to give back; unused when @c ret is not 0. */
	const uint8_t *rx;
	/** Answer length in bytes. */
	size_t rx_len;
	/** Valid bits in the last answer byte; 0 for a whole byte. */
	uint8_t rx_last_bits;
	/** Returned in place of an answer when not 0. */
	int ret;
};

/** A script and its progress. */
struct nfcs_script {
	/** The steps, in order. */
	const struct nfcs_script_step *steps;
	/** Number of steps. */
	size_t count;
	/** Largest command accepted, as a target would report it. */
	size_t max_xfer;
	/** Index of the next step to play. */
	size_t next;
	/** Set when a command did not match the script. */
	bool failed;
};

/** Start a script from its first step. */
#define NFCS_SCRIPT_INIT(_steps, _max_xfer)                                                        \
	{                                                                                          \
		.steps = (_steps),                                                                 \
		.count = ARRAY_SIZE(_steps),                                                       \
		.max_xfer = (_max_xfer),                                                           \
	}

/**
 * @brief The scripted exchange; has the type nfcs_exchange_fn.
 *
 * @param ctx  A `struct nfcs_script`.
 * @param xfer The exchange.
 *
 * @return The step's outcome. A command that is not the next one in the
 *         script, or that arrives after the last step, marks the script
 *         failed and returns -EIO.
 */
int nfcs_script_exchange(void *ctx, struct nfcs_xfer *xfer);

/** True when every step was played and no command mismatched. */
bool nfcs_script_done(const struct nfcs_script *script);

#endif /* NFC_STACK_TEST_XFER_SCRIPT_H_ */
