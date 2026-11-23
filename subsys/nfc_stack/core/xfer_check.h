/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief Argument check shared by everything that accepts a struct nfcs_xfer.
 */

#ifndef NFC_STACK_XFER_CHECK_H_
#define NFC_STACK_XFER_CHECK_H_

#include <stddef.h>

#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Check the caller-supplied fields of an exchange.
 *
 * @param xfer     The exchange.
 * @param max_xfer Largest command the active target accepts, in bytes.
 *
 * @retval 0          The exchange may be attempted.
 * @retval -EINVAL    A pointer is missing, the command is empty, an unknown
 *                    flag is set, or the timeout is K_NO_WAIT or K_FOREVER.
 * @retval -EMSGSIZE  The command is longer than @p max_xfer.
 */
int nfcs_xfer_check(const struct nfcs_xfer *xfer, size_t max_xfer);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_XFER_CHECK_H_ */
