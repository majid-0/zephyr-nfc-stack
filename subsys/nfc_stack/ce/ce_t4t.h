/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2, 5.1, 5.1.2.1, 5.2 and
 *          5.5 (Tables 3, 4, 8, 10 to 25, 28); ISO/IEC 7816-4:2020 sections 5.6, 11.3.2 and
 *          11.3.3 (Tables 6, 7)
 */

/**
 * @file
 * @brief The NDEF Tag Application of an emulated Type 4 tag: one command APDU in, its response out.
 *
 * Internal to the stack. Knows no ISO-DEP: ce_isodep.c hands it each whole
 * command and sends what it returns. The rules are those of ce.h, "Type 4
 * tag, the NDEF Tag Application".
 */

#ifndef NFC_STACK_CE_T4T_H_
#define NFC_STACK_CE_T4T_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/ce.h>

/**
 * @brief Check the profile and build its Capability Container.
 *
 * @param p A profile of kind @ref NFCS_CE_T4T with its data.
 *
 * @retval 0       Ready; no application selected.
 * @retval -EINVAL The message length at the profile is above its buffer.
 */
int nfcs_ce_t4t_start(const struct nfcs_ce_profile *p);

/**
 * @brief Forget the selection, as after an activation.
 *
 * @param p A profile of kind @ref NFCS_CE_T4T with its data.
 */
void nfcs_ce_t4t_reset(const struct nfcs_ce_profile *p);

/**
 * @brief Carry out one command APDU.
 *
 * The response is written over the command, in @c apdu of the profile's
 * data, from its byte 0; the command is read in full first.
 *
 * @param p        A profile of kind @ref NFCS_CE_T4T, started.
 * @param len      Bytes of the command at @c apdu.
 * @param overflow The command was longer than the buffer and is cut short.
 * @param written  Out: an UpdateBinary wrote NLEN and left it above 0.
 *
 * @return Bytes of the response, the status word last; 2 to
 *         CONFIG_NFC_STACK_CE_T4T_APDU_MAX.
 */
size_t nfcs_ce_t4t_apdu(const struct nfcs_ce_profile *p, size_t len, bool overflow, bool *written);

#endif /* NFC_STACK_CE_T4T_H_ */
