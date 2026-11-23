/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4.1-3.4.3 (packet headers: MT, PBF, GID, OID, Conn
 *          ID, payload length), Table 139 (GID and OID definitions)
 */

/* Trace of the NCI core and backend; see nci_trace.h. */

#include <stdarg.h>
#include <stdio.h>

#include <zephyr/logging/log.h>

#include "nci.h"
#include "nci_trace.h"

/* Always at debug level: the option is the switch (nci_trace.h). */
LOG_MODULE_REGISTER(nfc_stack_nci_trace, LOG_LEVEL_DBG);

/* Packet header fields. NCI 2.0 sections 3.4.1 to 3.4.3. */
#define HDR_MT_SHIFT 5U
#define HDR_MT_MASK  0x7U
#define HDR_PBF      BIT(4)
#define HDR_GID_MASK 0x0FU
#define HDR_OID_MASK 0x3FU
#define HDR_CONN_ID  0x0FU

/* Message Types. NCI 2.0 Table 2. */
#define MT_CMD 0x1U
#define MT_RSP 0x2U

/* Control payload bytes printed; the rest is counted only. */
#define PAYLOAD_SHOWN 32U

#define TRACE_LINE_MAX 200U

/* Names of NCI 2.0 Table 139, without the CMD, RSP or NTF suffix, by OID. */
static const char *const core_names[] = {
	"CORE_RESET",           "CORE_INIT",
	"CORE_SET_CONFIG",      "CORE_GET_CONFIG",
	"CORE_CONN_CREATE",     "CORE_CONN_CLOSE",
	"CORE_CONN_CREDITS",    "CORE_GENERIC_ERROR",
	"CORE_INTERFACE_ERROR", "CORE_SET_POWER_SUB_STATE",
};

static const char *const rf_names[] = {
	"RF_DISCOVER_MAP",
	"RF_SET_LISTEN_MODE_ROUTING",
	"RF_GET_LISTEN_MODE_ROUTING",
	"RF_DISCOVER",
	"RF_DISCOVER_SELECT",
	"RF_INTF_ACTIVATED",
	"RF_DEACTIVATE",
	"RF_FIELD_INFO",
	"RF_T3T_POLLING",
	"RF_NFCEE_ACTION",
	"RF_NFCEE_DISCOVERY_REQ",
	"RF_PARAMETER_UPDATE",
	"RF_INTF_EXT_START",
	"RF_INTF_EXT_STOP",
	"RF_EXT_AGG_ABORT",
	"RF_NDEF_ABORT",
	"RF_ISO_DEP_NAK_PRESENCE",
	"RF_SET_FORCED_NFCEE_ROUTING",
};

static const char *const nfcee_names[] = {
	"NFCEE_DISCOVER",
	"NFCEE_MODE_SET",
	"NFCEE_STATUS",
	"NFCEE_POWER_AND_LINK_CNTRL",
};

const char *nfcs_nci_trace_name(uint8_t mt, uint8_t gid, uint8_t oid)
{
	ARG_UNUSED(mt);

	switch (gid) {
	case 0x0U:
		return (oid < ARRAY_SIZE(core_names)) ? core_names[oid] : "?";
	case 0x1U:
		return (oid < ARRAY_SIZE(rf_names)) ? rf_names[oid] : "?";
	case 0x2U:
		return (oid < ARRAY_SIZE(nfcee_names)) ? nfcee_names[oid] : "?";
	case NFCS_NCI_GID_PROPRIETARY:
		return "PROPRIETARY";
	default:
		return "?";
	}
}

static const char *mt_suffix(uint8_t mt)
{
	switch (mt) {
	case MT_CMD:
		return "CMD";
	case MT_RSP:
		return "RSP";
	case NFCS_NCI_MT_NTF:
		return "NTF";
	default:
		return "MT?";
	}
}

/* Appends to @p line at @p at; returns the new length, kept below @p cap. */
static __printf_like(4, 5) size_t put(char *line, size_t at, size_t cap, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (at >= cap) {
		return at;
	}
	va_start(ap, fmt);
	n = vsnprintf(&line[at], cap - at, fmt, ap);
	va_end(ap);
	if (n < 0) {
		return at;
	}

	return MIN(at + (size_t)n, cap - 1U);
}

void nfcs_nci_trace_pkt(const struct device *dev, bool out, const uint8_t *pkt, size_t len)
{
	char line[TRACE_LINE_MAX];
	size_t at = 0U;
	uint8_t mt;
	size_t plen;

	if ((pkt == NULL) || (len < NFCS_NCI_HDR_LEN)) {
		return;
	}
	mt = (pkt[0] >> HDR_MT_SHIFT) & HDR_MT_MASK;
	plen = len - NFCS_NCI_HDR_LEN;

	at = put(line, at, sizeof(line), "%s %s ", dev->name, out ? ">" : "<");
	if (mt == NFCS_NCI_MT_DATA) {
		/* The payload is a tag's: never printed. */
		at = put(line, at, sizeof(line), "DATA conn %u, %u bytes%s", pkt[0] & HDR_CONN_ID,
			 (unsigned int)plen, ((pkt[0] & HDR_PBF) != 0U) ? ", more follow" : "");
		LOG_DBG("%s", line);
		return;
	}

	at = put(line, at, sizeof(line), "%s_%s (GID %u OID 0x%02x), %u bytes%s",
		 nfcs_nci_trace_name(mt, pkt[0] & HDR_GID_MASK, pkt[1] & HDR_OID_MASK),
		 mt_suffix(mt), pkt[0] & HDR_GID_MASK, pkt[1] & HDR_OID_MASK, (unsigned int)plen,
		 ((pkt[0] & HDR_PBF) != 0U) ? ", more follow" : "");
	if (plen > 0U) {
		at = put(line, at, sizeof(line), ":");
		for (size_t i = 0U; i < MIN(plen, (size_t)PAYLOAD_SHOWN); i++) {
			at = put(line, at, sizeof(line), " %02x", pkt[NFCS_NCI_HDR_LEN + i]);
		}
		if (plen > PAYLOAD_SHOWN) {
			at = put(line, at, sizeof(line), " ...");
		}
	}
	LOG_DBG("%s", line);
}

void nfcs_nci_tracef(const char *fmt, ...)
{
	char line[TRACE_LINE_MAX];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n < 0) {
		return;
	}
	LOG_DBG("%s", line);
}
