/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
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

#include <zephyr/kernel.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/stack.h>

#if defined(CONFIG_NFC_STACK_CE_T4T)
#include "ce_t4t.h"
#endif

#if defined(CONFIG_NFC_STACK_CE)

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
