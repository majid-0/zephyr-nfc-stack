/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * One NCI backend (nci_backend.h) for every enabled devicetree node of an
 * NFC controller whose chip part runs on the NCI core, named
 * NFCS_BACKEND_DT_NAME(node) (stack.h), as the digital backend names its
 * own: an application reaches it with NFCS_STACK_DEFINE() and, once that
 * macro covers NCI controllers, with NFCS_STACK_DT_DEFINE().
 *
 * This file is the one place that lists those chips by compatible; the
 * backend and the core under subsys/nfc_stack/nci/ name none. A new chip
 * part on the NCI core adds its compatible here.
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>

#include <nfc_stack/stack.h>

#include "nci_backend.h"

/* Expanded first, so that the name is a token before it is pasted onto. */
#define NCI_DT_DEFINE_NAMED(_name, _node_id) NFCS_NCI_BACKEND_DEFINE(_name, DEVICE_DT_GET(_node_id))
#define NCI_DT_DEFINE(_node_id) NCI_DT_DEFINE_NAMED(NFCS_BACKEND_DT_NAME(_node_id), _node_id);

DT_FOREACH_STATUS_OKAY(nxp_pn7160, NCI_DT_DEFINE)
