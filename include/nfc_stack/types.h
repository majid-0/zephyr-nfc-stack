/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: for the vendor protocol, NFC Forum NCI 2.0 Tables 133 and 134 (proprietary ranges)
 */

/**
 * @file
 * @brief Types shared by the radio interface and the stack.
 *
 * The radio interface (rf.h) and the stack (stack.h) both name a radio
 * technology, and the stack names a radio of a devicetree node the same way
 * the radio interface does. Those names live here, so that rf.h includes
 * nothing of the stack above it.
 */

/**
 * @defgroup nfc_stack NFC stack
 * @brief The public API of the NFC stack: reader/writer and card emulation.
 *
 * One group per public header sits below this one; the headers of the chip
 * layers are in @ref nfc_stack_drivers.
 */

/**
 * @defgroup nfc_stack_drivers Chip layers
 * @brief The public headers of the chip layers, one group per chip.
 *
 * A chip header is for a backend or a radio provider, and for an application
 * only where a chip's own request (a vendor primitive, a version read) is
 * wanted. A chip layer includes no other chip's header.
 */

#ifndef NFC_STACK_TYPES_H_
#define NFC_STACK_TYPES_H_

#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_types Shared types and version
 * @ingroup nfc_stack
 * @brief Radio technology, protocol and version names shared by rf.h and stack.h.
 *
 * Nothing here is a function: the macros and enumerations name things, and no
 * run context applies.
 * @{
 */

/**
 * @name Version
 *
 * The version of the stack's API, by semantic versioning 2.0.0: the major
 * number changes when a symbol of the public API is removed or changed, the
 * minor number when one is added, the patch number for a change that touches
 * no symbol. CHANGELOG.md lists the changes of each version.
 * @{
 */
/** Major version of the API. */
#define NFCS_VERSION_MAJOR 1
/** Minor version of the API. */
#define NFCS_VERSION_MINOR 1
/** Patch version of the API. */
#define NFCS_VERSION_PATCH 1
/** @} */

/** Radio technology. */
enum nfcs_tech {
	NFCS_TECH_A,
	NFCS_TECH_B,
	NFCS_TECH_F,
	NFCS_TECH_V,
	/** How many entries come before this one; no target ever reports it. */
	NFCS_TECH_COUNT,
};

/** Bit for @p tech in a technology mask. */
#define NFCS_TECH_BIT(tech) BIT((unsigned int)(tech))

/** Every technology bit. */
#define NFCS_TECH_MASK (BIT((unsigned int)NFCS_TECH_COUNT) - 1U)

/** Protocol spoken with an activated target. */
enum nfcs_protocol {
	NFCS_PROTO_T2T,
	NFCS_PROTO_T3T,
	NFCS_PROTO_ISO_DEP,
	NFCS_PROTO_T5T,
	/**
	 * The target is activated on a controller's vendor interface: an RF
	 * interface of the range NFC Forum NCI 2.0 Table 134 leaves to
	 * proprietary use. Exchanges carry that interface's payloads, and
	 * nfcs_rw_vendor() runs its vendor primitives; the chip's driver header
	 * (include/nfc_stack/drivers/) says what both are. nfcs_target_vendor()
	 * gives the interface. No tag layer reads such a target: the NDEF calls
	 * return @c -ENOTSUP.
	 */
	NFCS_PROTO_VENDOR,
	/**
	 * The target offers no protocol above its technology, such as a Type B
	 * card without ISO-DEP (its SENSB_RES says no Type 4B Tag Platform): it
	 * is activated and exchanges carry its frames as they are, the
	 * technology's CRC added and checked and nothing else. No tag layer
	 * reads such a target: the NDEF calls return @c -ENOTSUP.
	 */
	NFCS_PROTO_NONE,
};

/** @cond INTERNAL_HIDDEN */

/*
 * Internal: the name of the radio a provider defines for devicetree node
 * @p _node_id. The node's dependency ordinal makes it unique. Used by
 * NFCS_RF_DT_GET() of rf.h, by the providers and by NFCS_STACK_DT_DEFINE()
 * of stack.h.
 */
#define NFCS_RF_DT_NAME(_node_id) UTIL_CAT(nfcs_rf_dt_, DT_DEP_ORD(_node_id))

/** @endcond */

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TYPES_H_ */
