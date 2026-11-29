/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4.1-3.4.3 (packet headers), Table 139 (GID and OID
 *          definitions)
 */

/**
 * @file
 * @brief Trace of the NCI core and the NCI backend, for a bench run.
 *
 * Internal to the stack. With CONFIG_NFC_STACK_NCI_TRACE, every control
 * packet the core writes or reads is logged with its message name, and every
 * data packet with its connection and length only: a data payload (the
 * bytes of a tag) is never printed. The core and the backend add lines at
 * their decisions: each reset and its timing, the discovery configuration
 * sent, the sleep list when a discovery starts, and each notification they
 * act on or drop. The lines go to their own log module, nfcs_l2_nci_trace,
 * at debug level, so that they appear without the debug level of the core's
 * module (whose packet dumps include data payloads). Without the option the
 * calls are empty and compile to nothing.
 */

#ifndef NFC_STACK_NCI_TRACE_H_
#define NFC_STACK_NCI_TRACE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/toolchain.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_NFC_STACK_NCI_TRACE)

/**
 * One packet written (@p out) or read, whole, header first.
 *
 * @param dev The controller.
 * @param out true for a packet the host wrote.
 * @param pkt The packet, NFCS_NCI_HDR_LEN bytes or more.
 * @param len Its length.
 */
void nfcs_nci_trace_pkt(const struct device *dev, bool out, const uint8_t *pkt, size_t len);

/** One line of text, printf-style, at most 199 characters; a longer one is cut. */
__printf_like(1, 2) void nfcs_nci_tracef(const char *fmt, ...);

/** The name of an NCI control message, "?" when NCI 2.0 Table 139 names none. */
const char *nfcs_nci_trace_name(uint8_t mt, uint8_t gid, uint8_t oid);

#else

static inline void nfcs_nci_trace_pkt(const struct device *dev, bool out, const uint8_t *pkt,
				      size_t len)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(out);
	ARG_UNUSED(pkt);
	ARG_UNUSED(len);
}

static inline __printf_like(1, 2) void nfcs_nci_tracef(const char *fmt, ...)
{
	ARG_UNUSED(fmt);
}

#endif /* CONFIG_NFC_STACK_NCI_TRACE */

#endif /* NFC_STACK_NCI_TRACE_H_ */
