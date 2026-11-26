/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) section 7.6.2, Tables 28, 30 and 33
 *          (the Protocol Info of SENSB_RES, its length and the Platform Type bit)
 */

/**
 * @file
 * @brief The card-emulation engine, as the core sees it.
 *
 * Internal to the stack. The core (core/stack.c, core/listen_be.c) reaches
 * card emulation through this header and no other header of ce/: the engine
 * of a radio (ce_engine.c) and, for a controller that answers the reader
 * itself, the Type 4 tag's NDEF Tag Application (ce_t4t.h, included below).
 * The core holds no card-emulation protocol code.
 */

#ifndef NFC_STACK_CE_ENGINE_H_
#define NFC_STACK_CE_ENGINE_H_

#include <errno.h>
#include <stdbool.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#if defined(CONFIG_NFC_STACK_CE_T4T)
#include "ce_t4t.h"
#endif

#if defined(CONFIG_NFC_STACK_CE)

/** Protocol Info of SENSB_RES: 3 bytes, or 4 with the extended byte. Digital 2.3 Table 28. */
#define NFCS_CE_PI_LEN     3U
#define NFCS_CE_PI_LEN_EXT 4U
/** Protocol Info byte 2, Protocol_Type b1: Type 4B, ISO-DEP supported. Digital 2.3 Table 33. */
#define NFCS_CE_PI_PROTO   1U
#define NFCS_CE_PI_ISO_DEP BIT(0)

/**
 * @brief Check the NFC-B identity of a profile against rf.h and ce.h.
 *
 * Used by both providers, the engine of a radio and the core on a backend,
 * before anything that could refuse with @c -ENOTSUP.
 *
 * @param id     The profile's NFC-B identity, not NULL.
 * @param isodep The profile is an ISO-DEP card (NFCS_CE_APDU_B_DEFINE()).
 *
 * @retval 0       Acceptable.
 * @retval -EINVAL A stated Protocol Info of another length than 3 or 4 bytes,
 *                 or, for an ISO-DEP card, one whose Protocol_Type b1 is 0b.
 */
static inline int nfcs_ce_listen_b_check(const struct nfcs_listen_b *id, bool isodep)
{
	if ((id->protocol_info_len != 0U) && (id->protocol_info_len != NFCS_CE_PI_LEN) &&
	    (id->protocol_info_len != NFCS_CE_PI_LEN_EXT)) {
		return -EINVAL;
	}
	if (isodep && (id->protocol_info_len != 0U) &&
	    ((id->protocol_info[NFCS_CE_PI_PROTO] & NFCS_CE_PI_ISO_DEP) == 0U)) {
		return -EINVAL;
	}
	return 0;
}

/**
 * @brief Claim the stack's radio for the calling thread and start emulating @p p.
 *
 * Pump thread, inside nfcs_backend_enter(). On failure the radio is released.
 *
 * @retval 0 Emulating. Other codes: those of nfcs_start() for card emulation.
 */
int nfcs_listen_start(struct nfcs_stack *stack, const struct nfcs_ce_profile *p);

/**
 * @brief Emulate until one event; see nfcs_process().
 *
 * Pump thread, inside nfcs_backend_enter().
 */
int nfcs_listen_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout);

/**
 * @brief Stop listening and release the radio.
 *
 * Pump thread, or the thread of nfcs_stop() once no thread is inside the
 * stack, which then takes the claim from the idle pump (rf.h, Run context).
 * Works with an abort pending, and clears it (rf.h, nfcs_rf_release()).
 *
 * @retval 0      Released.
 * @retval -EBUSY A call on the radio is in progress; still claimed.
 * @retval -EIO   The chip did not behave; released all the same. The failure
 *                is in the fault record (layer CORE, cause the radio's code).
 */
int nfcs_listen_release(struct nfcs_stack *stack);

#endif /* CONFIG_NFC_STACK_CE */

#endif /* NFC_STACK_CE_ENGINE_H_ */
