/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * One digital backend (digital/digital_backend.h, the host provider) for
 * every enabled devicetree node of a register-level radio, over that node's
 * radio of <nfc_stack/rf.h>, named NFCS_BACKEND_DT_NAME(node) (stack.h), so
 * that NFCS_STACK_DT_DEFINE() on the node puts the stack on it.
 *
 * This file is the one place that lists those radios by compatible; the
 * host provider under backend/digital/ names none. A radio provider that
 * polls adds its compatibles here, under its own Kconfig symbol, as it adds
 * them to the extern list of rf.h.
 */

#include <zephyr/devicetree.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#include "digital/digital_backend.h"

/* Expanded first, so that the name is a token before it is pasted onto. */
#define DIGITAL_DT_DEFINE_NAMED(_name, _node_id)                                                   \
	NFCS_DIGITAL_DEFINE(_name, NFCS_RF_DT_GET(_node_id))
#define DIGITAL_DT_DEFINE(_node_id)                                                                \
	DIGITAL_DT_DEFINE_NAMED(NFCS_BACKEND_DT_NAME(_node_id), _node_id);

#if defined(CONFIG_NFC_STACK_RF_ST25R3916)
DT_FOREACH_STATUS_OKAY(st_st25r3916, DIGITAL_DT_DEFINE)
DT_FOREACH_STATUS_OKAY(st_st25r3916b, DIGITAL_DT_DEFINE)
#endif
