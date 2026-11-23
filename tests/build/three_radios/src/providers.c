/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Strong references to what NFCS_STACK_DT_DEFINE() reaches by weak ones: the
 * backend of the ST25R3916B node, the backend of the PN7160 node and the
 * radio of the NFCT node. A provider that the build does not define is an
 * undefined reference here, at link time, instead of -ENODEV at run time.
 * In a file of its own, since a weak declaration in the same file would
 * make these weak too.
 */

#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

extern const struct nfcs_backend NFCS_BACKEND_DT_NAME(DT_NODELABEL(nfc_st));
extern const struct nfcs_backend NFCS_BACKEND_DT_NAME(DT_NODELABEL(nfc_nci));
NFCS_RF_DT_EXTERN(DT_NODELABEL(nfct))

/* Kept, so that the references are not dropped before the link. */
const void *const three_radios_providers[] __used = {
	&NFCS_BACKEND_DT_NAME(DT_NODELABEL(nfc_st)),
	&NFCS_BACKEND_DT_NAME(DT_NODELABEL(nfc_nci)),
	NFCS_RF_DT_GET(DT_NODELABEL(nfct)),
};
