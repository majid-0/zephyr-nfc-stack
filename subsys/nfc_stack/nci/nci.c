/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 1.11, 3.2-3.6, 4.1-4.3, 4.4.4, 7.3.1, 12.2, 12.3.1,
 *          Tables 2, 3, 5-10, 15, 18, 78, 129, 134, 139
 */

/*
 * The chip-independent NCI 2.0 core: framing, segmentation and reassembly,
 * command and response, notifications, data on the Static RF Connection
 * with credits, reset and initialisation, abort.
 *
 * Receive ring. Every packet the core reads goes into one buffer, kept
 * packed from its start, as one record per message in the order in which
 * the message's first packet came. A message of one packet is kept as it
 * was read: the 3 header bytes and the payload. When a second segment of
 * the same message comes (NCI 2.0 section 3.5), the record becomes a joined
 * record: bit 7 of its second byte is set (an RFU bit in both packet
 * headers, NCI 2.0 sections 3.4.2 and 3.4.3, cleared when a packet is
 * stored) and the payload length takes two bytes, little endian; every
 * further segment's payload is inserted at the end of the record. A record
 * therefore never takes more room than the packets it holds. Bit 4 of the
 * first byte (the Packet Boundary Flag position, NCI 2.0 Table 3) stays set
 * while the message is not complete. Control messages and the data messages
 * of the Static RF Connection are the two streams reassembled independently;
 * each has at most one incomplete record.
 *
 * Room is accounted by the payload length in the header of the packet
 * just read. While the ring holds a complete message and has less room than
 * the longest packet, NFCS_NCI_PKT_MAX bytes, the core reads nothing: the
 * controller keeps its packet. Otherwise it reads, and when the packet does
 * not fit, the ring holds only incomplete messages: the oldest of them is
 * dropped, again, until it fits.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "nci.h"
#include "nci_trace.h"

LOG_MODULE_REGISTER(nfcs_l2_nci, CONFIG_NFC_STACK_NCI_LOG_LEVEL);

BUILD_ASSERT(CONFIG_NFC_STACK_NCI_RX_BUF_SIZE >= 2 * NFCS_NCI_PKT_MAX,
	     "the receive ring must hold two packets of the longest size");

/* Message Types, octet 0 bits 7-5. NCI 2.0 section 3.4.1, Table 2. */
#define MT_CMD 0x1U
#define MT_RSP 0x2U

/* Octet 0: MT in bits 7-5, PBF in bit 4, GID or Conn ID in bits 3-0. NCI 2.0 Figures 7, 8. */
#define HDR_MT_SHIFT 5U
#define HDR_PBF      BIT(4)
#define HDR_ID_MASK  0x0FU

/* Octet 1 of a control packet: OID in bits 5-0. NCI 2.0 section 3.4.2. */
#define HDR_OID_MASK 0x3FU

/* Octet 1 of a data packet: CR (credits) in bits 1-0. NCI 2.0 section 3.4.3. */
#define HDR_CR_MASK 0x03U

/* Octet 1 bit 7 in the ring: a joined record (see the top of this file). */
#define REC_JOINED BIT(7)

/* Header length of a joined record in the ring. */
#define REC_JOINED_HDR_LEN 4U

/* Highest GID and OID. NCI 2.0 section 3.4.2 (4 and 6 bits). */
#define GID_MAX 0x0FU
#define OID_MAX 0x3FU

/* Conn ID of the Static RF Connection. NCI 2.0 section 3.6, Table 4. */
#define CONN_STATIC_RF 0x0U

/* Core group opcodes. NCI 2.0 Table 139. */
#define OID_CORE_RESET        0x00U
#define OID_CORE_INIT         0x01U
#define OID_CORE_CONN_CREDITS 0x06U

/* RF Management group and its opcodes. NCI 2.0 Table 139. */
#define GID_RF                0x1U
#define OID_RF_INTF_ACTIVATED 0x05U
#define OID_RF_DEACTIVATE     0x06U

/* CORE_RESET_CMD Reset Type. NCI 2.0 Table 5. */
#define RESET_TYPE_KEEP  0x00U
#define RESET_TYPE_RESET 0x01U

/* CORE_RESET_NTF fields. NCI 2.0 Table 5. */
#define RESET_NTF_TRIGGER       0U
#define RESET_NTF_CONFIG_STATUS 1U
#define RESET_NTF_VERSION       2U
#define RESET_NTF_MFR_ID        3U
#define RESET_NTF_MFR_LEN       4U
#define RESET_NTF_MFR_INFO      5U
/* Reset Trigger: CORE_RESET_CMD was received. NCI 2.0 Table 5. */
#define RESET_TRIGGER_CMD       0x02U
/* Configuration Status: kept, reset. NCI 2.0 Table 7. */
#define CONFIG_STATUS_KEPT      0x00U
#define CONFIG_STATUS_RESET     0x01U
/* NCI major version this core speaks, the high nibble of NCI Version. NCI 2.0 Table 6. */
#define NCI_MAJOR               0x2U

/* CORE_INIT_CMD Feature Enable: all RFU, 0. NCI 2.0 Table 9. */
#define INIT_FEATURE_ENABLE_LEN 2U

/* CORE_INIT_RSP field offsets. NCI 2.0 Table 8. */
#define INIT_RSP_STATUS     0U
#define INIT_RSP_FEATURES   1U
#define INIT_RSP_MAX_ROUTE  6U
#define INIT_RSP_MAX_CTRL   8U
#define INIT_RSP_INTF_COUNT 13U
#define INIT_RSP_INTF_FIRST 14U
/* Valid Max Control Packet Payload Size. NCI 2.0 Table 8. */
#define INIT_MAX_CTRL_MIN   32U

/* RF_INTF_ACTIVATED_NTF octets. NCI 2.0 Table 78. */
#define ACT_NTF_INTERFACE   1U
#define ACT_NTF_MAX_PAYLOAD 4U
#define ACT_NTF_CREDITS     5U
#define ACT_NTF_MIN_LEN     6U

/* Initial Number of Credits: data flow control not used. NCI 2.0 Table 15. */
#define CREDITS_NO_FLOW_CONTROL 0xFFU
/* Highest credit count kept; 0xFF means no flow control. NCI 2.0 Table 15. */
#define CREDITS_MAX             0xFEU

/* Bits of nfcs_nci_data.flags. */
#define FLAG_ABORT      0
#define FLAG_POWER_LOST 1

/* nfcs_nci_data.state */
#define STATE_NOT_INIT     0U
#define STATE_INITIALISING 1U
#define STATE_READY        2U

/* Streams reassembled independently. NCI 2.0 section 3.5. */
#define STREAM_CTRL 0U
#define STREAM_DATA 1U

/* What a wait waits for. */
enum wait_cond {
	WAIT_RSP,
	WAIT_OWED,
	WAIT_RESET_NTF,
	WAIT_MSG,
	WAIT_CREDIT,
};

static struct nfcs_nci_data *core_data(const struct device *dev)
{
	return (struct nfcs_nci_data *)dev->data;
}

static const struct nfcs_nci_chip_desc *core_desc(const struct device *dev)
{
	const struct nfcs_nci_config *cfg = dev->config;

	return cfg->desc;
}

static const struct nfcs_nci_chip_api *core_api(const struct device *dev)
{
	return (const struct nfcs_nci_chip_api *)dev->api;
}

/*
 * A deadline @p ticks from now. It is counted from the last tick, which may
 * be almost one tick ago, so a finite wait gets one tick more and never ends
 * early.
 */
static k_timepoint_t deadline_ticks(uint64_t ticks)
{
	return sys_timepoint_calc(K_TICKS(ticks + 1U));
}

static k_timepoint_t deadline_ms(uint32_t ms)
{
	return deadline_ticks(k_ms_to_ticks_ceil64(ms));
}

static k_timepoint_t deadline_timeout(k_timeout_t timeout)
{
	/* An absolute timeout names its tick itself; one more tick only for a relative one. */
	if (K_TIMEOUT_EQ(timeout, K_NO_WAIT) || K_TIMEOUT_EQ(timeout, K_FOREVER) ||
	    !Z_IS_TIMEOUT_RELATIVE(timeout)) {
		return sys_timepoint_calc(timeout);
	}

	return sys_timepoint_calc(K_TICKS(timeout.ticks + 1));
}

/* Ring records. */

static bool rec_joined(const struct nfcs_nci_data *d, size_t o)
{
	return (d->ring[o + 1U] & REC_JOINED) != 0U;
}

static size_t rec_hdr_len(const struct nfcs_nci_data *d, size_t o)
{
	return rec_joined(d, o) ? REC_JOINED_HDR_LEN : NFCS_NCI_HDR_LEN;
}

static size_t rec_payload_len(const struct nfcs_nci_data *d, size_t o)
{
	return rec_joined(d, o) ? sys_get_le16(&d->ring[o + 2U]) : d->ring[o + 2U];
}

static size_t rec_size(const struct nfcs_nci_data *d, size_t o)
{
	return rec_hdr_len(d, o) + rec_payload_len(d, o);
}

static const uint8_t *rec_payload(const struct nfcs_nci_data *d, size_t o)
{
	return &d->ring[o + rec_hdr_len(d, o)];
}

static uint8_t rec_mt(const struct nfcs_nci_data *d, size_t o)
{
	return d->ring[o] >> HDR_MT_SHIFT;
}

static uint8_t rec_gid(const struct nfcs_nci_data *d, size_t o)
{
	return d->ring[o] & HDR_ID_MASK;
}

static uint8_t rec_oid(const struct nfcs_nci_data *d, size_t o)
{
	return d->ring[o + 1U] & HDR_OID_MASK;
}

static bool rec_open(const struct nfcs_nci_data *d, size_t o)
{
	return (d->ring[o] & HDR_PBF) != 0U;
}

static unsigned int mt_stream(uint8_t mt)
{
	return (mt == NFCS_NCI_MT_DATA) ? STREAM_DATA : STREAM_CTRL;
}

static void rec_remove(struct nfcs_nci_data *d, size_t o)
{
	size_t size = rec_size(d, o);

	(void)memmove(&d->ring[o], &d->ring[o + size], d->ring_used - (o + size));
	d->ring_used -= size;
}

/* The incomplete record of @p stream, or -1. */
static int rec_find_open(const struct nfcs_nci_data *d, unsigned int stream)
{
	for (size_t o = 0U; o < d->ring_used; o += rec_size(d, o)) {
		if (rec_open(d, o) && (mt_stream(rec_mt(d, o)) == stream)) {
			return (int)o;
		}
	}

	return -1;
}

/* The oldest incomplete record of either stream, or -1. */
static int rec_find_open_any(const struct nfcs_nci_data *d)
{
	for (size_t o = 0U; o < d->ring_used; o += rec_size(d, o)) {
		if (rec_open(d, o)) {
			return (int)o;
		}
	}

	return -1;
}

/* The oldest complete record of Message Type @p mt, or of any type if @p mt is 0xFF; or -1. */
static int rec_find_complete(const struct nfcs_nci_data *d, uint8_t mt)
{
	for (size_t o = 0U; o < d->ring_used; o += rec_size(d, o)) {
		if (!rec_open(d, o) && ((mt == 0xFFU) || (rec_mt(d, o) == mt))) {
			return (int)o;
		}
	}

	return -1;
}

/* The oldest complete notification or data message, or -1. */
static int rec_find_msg(const struct nfcs_nci_data *d)
{
	for (size_t o = 0U; o < d->ring_used; o += rec_size(d, o)) {
		uint8_t mt = rec_mt(d, o);

		if (!rec_open(d, o) && ((mt == NFCS_NCI_MT_NTF) || (mt == NFCS_NCI_MT_DATA))) {
			return (int)o;
		}
	}

	return -1;
}

static void ring_clear(struct nfcs_nci_data *d)
{
	d->ring_used = 0U;
	d->discard[STREAM_CTRL] = false;
	d->discard[STREAM_DATA] = false;
	d->drop_pending = false;
	d->drop_counting = false;
}

/*
 * Drop the rest of a message as its packets come: those of @p stream with
 * the first header octet @p b0 (Packet Boundary Flag clear) and, for a
 * control message, the opcode @p oid.
 */
static void discard_start(struct nfcs_nci_data *d, unsigned int stream, uint8_t b0, uint8_t oid)
{
	d->discard[stream] = true;
	d->discard_b0[stream] = b0;
	d->discard_oid[stream] = oid;
}

/* The discard of @p stream ended: its packets no longer add to a reported length. */
static void discard_end(struct nfcs_nci_data *d, unsigned int stream)
{
	if (d->drop_counting && (mt_stream(d->drop_mt) == stream)) {
		d->drop_counting = false;
	}
}

/*
 * Drop a message whose packets are still coming: report it to the next
 * nfcs_nci_wait_msg() and drop the rest of its packets as they come. One
 * report covers every message dropped before that call; it describes the
 * first, and only the packets of the first add to its length.
 */
static void drop_open(const struct device *dev, size_t o)
{
	struct nfcs_nci_data *d = core_data(dev);
	uint8_t mt = rec_mt(d, o);

	LOG_WRN("%s: receive ring full of incomplete messages: dropped a message (MT %u, %zu "
		"bytes)",
		dev->name, mt, rec_payload_len(d, o));

	/* A response is never returned by nfcs_nci_wait_msg(); its command times out. */
	if ((mt != MT_RSP) && !d->drop_pending) {
		d->drop_pending = true;
		d->drop_mt = mt;
		d->drop_gid = (mt == NFCS_NCI_MT_NTF) ? rec_gid(d, o) : 0U;
		d->drop_oid = (mt == NFCS_NCI_MT_NTF) ? rec_oid(d, o) : 0U;
		d->drop_len = rec_payload_len(d, o);
		d->drop_counting = true;
	}

	discard_start(d, mt_stream(mt), d->ring[o] & (uint8_t)~HDR_PBF, rec_oid(d, o));
	rec_remove(d, o);
}

/* Credits given back for the Static RF Connection. NCI 2.0 section 4.4.4. */
static void credits_add(const struct device *dev, unsigned int n)
{
	struct nfcs_nci_data *d = core_data(dev);

	if (!d->conn_open || (d->conn_credits == CREDITS_NO_FLOW_CONTROL) || (n == 0U)) {
		return;
	}

	d->conn_credits = (uint8_t)MIN((unsigned int)d->conn_credits + n, CREDITS_MAX);
	LOG_DBG("%s: %u credits back, %u now", dev->name, n, d->conn_credits);
}

/* CORE_CONN_CREDITS_NTF: entries of Conn ID and credits. NCI 2.0 Table 18. */
static void credits_ntf(const struct device *dev, const uint8_t *p, size_t len)
{
	size_t n;

	if (len < 1U) {
		LOG_WRN("%s: empty CORE_CONN_CREDITS_NTF dropped", dev->name);
		return;
	}

	n = MIN((size_t)p[0], (len - 1U) / 2U);
	for (size_t i = 0U; i < n; i++) {
		uint8_t conn = p[1U + (2U * i)] & HDR_ID_MASK;

		if (conn == CONN_STATIC_RF) {
			credits_add(dev, p[2U + (2U * i)]);
		}
	}
}

/*
 * A whole notification is at @p o: the chip part sees it, then the core acts
 * on it. Returns whether the record stays in the ring.
 */
static bool ntf_complete(const struct device *dev, size_t o)
{
	struct nfcs_nci_data *d = core_data(dev);
	const struct nfcs_nci_chip_api *api = core_api(dev);
	uint8_t gid = rec_gid(d, o);
	uint8_t oid = rec_oid(d, o);
	const uint8_t *p = rec_payload(d, o);
	size_t len = rec_payload_len(d, o);

	LOG_DBG("%s: NTF %u/0x%02x, %zu bytes", dev->name, gid, oid, len);
	LOG_HEXDUMP_DBG(p, len, "NTF payload");

	if (api->ntf_hook != NULL) {
		api->ntf_hook(dev, gid, oid, p, len);
	}

	if (d->init_filter) {
		/* NCI 2.0 section 4.1: after CORE_RESET_CMD only its RSP and NTF count. */
		if (d->want_reset_ntf && !d->reset_ntf_ready && (gid == NFCS_NCI_GID_CORE) &&
		    (oid == OID_CORE_RESET)) {
			d->reset_ntf_ready = true;
			return true;
		}
		LOG_DBG("%s: NTF %u/0x%02x dropped during reset and initialisation", dev->name, gid,
			oid);
		return false;
	}

	if (gid == NFCS_NCI_GID_CORE) {
		if (oid == OID_CORE_CONN_CREDITS) {
			credits_ntf(dev, p, len);
			return false;
		}
		if (oid == OID_CORE_RESET) {
			/* NCI 2.0 section 4.1: the controller reset itself. No field is read. */
			LOG_ERR("%s: the controller reset itself (CORE_RESET_NTF); "
				"initialise it again",
				dev->name);
			nfcs_nci_tracef("%s: reset by the controller, trigger 0x%02x", dev->name,
					(len > 0U) ? p[0] : 0xFFU);
			d->chip_reset = true;
			d->conn_open = false;
			d->rsp_owed = false;
			return true;
		}
	} else if (gid == GID_RF) {
		if (oid == OID_RF_INTF_ACTIVATED) {
			if ((len >= ACT_NTF_MIN_LEN) &&
			    (p[ACT_NTF_INTERFACE] != NFCS_NCI_RF_INTF_NFCEE_DIRECT) &&
			    (p[ACT_NTF_MAX_PAYLOAD] != 0U)) {
				d->conn_open = true;
				d->conn_max_payload = p[ACT_NTF_MAX_PAYLOAD];
				d->conn_credits = p[ACT_NTF_CREDITS];
				LOG_DBG("%s: Static RF Connection open: max payload %u, credits "
					"0x%02x",
					dev->name, d->conn_max_payload, d->conn_credits);
			} else {
				LOG_DBG("%s: RF_INTF_ACTIVATED_NTF opens no connection", dev->name);
			}
		} else if (oid == OID_RF_DEACTIVATE) {
			if (d->conn_open) {
				LOG_DBG("%s: Static RF Connection closed", dev->name);
			}
			d->conn_open = false;
		} else {
			/* Returned as it is. */
		}
	} else {
		/* Returned as it is. */
	}

	return true;
}

/* A whole response is at @p o. Returns whether the record stays in the ring. */
static bool rsp_complete(const struct device *dev, size_t o)
{
	struct nfcs_nci_data *d = core_data(dev);
	uint8_t gid = rec_gid(d, o);
	uint8_t oid = rec_oid(d, o);

	LOG_DBG("%s: RSP %u/0x%02x, %zu bytes", dev->name, gid, oid, rec_payload_len(d, o));
	LOG_HEXDUMP_DBG(rec_payload(d, o), rec_payload_len(d, o), "RSP payload");

	if (d->want_rsp && !d->rsp_ready && (gid == d->want_gid) && (oid == d->want_oid)) {
		d->rsp_ready = true;
		return true;
	}

	if (d->rsp_owed && (gid == d->owed_gid) && (oid == d->owed_oid)) {
		LOG_DBG("%s: owed response %u/0x%02x taken and dropped", dev->name, gid, oid);
		d->rsp_owed = false;
		return false;
	}

	/* NCI 2.0 section 3.2.2: an unexpected response is ignored. */
	LOG_WRN("%s: unexpected RSP %u/0x%02x dropped", dev->name, gid, oid);

	return false;
}

/* A record at @p o has become complete. */
static void rec_complete(const struct device *dev, size_t o)
{
	struct nfcs_nci_data *d = core_data(dev);
	uint8_t mt = rec_mt(d, o);
	bool keep = true;

	if (mt == NFCS_NCI_MT_NTF) {
		keep = ntf_complete(dev, o);
	} else if (mt == MT_RSP) {
		keep = rsp_complete(dev, o);
	} else {
		LOG_DBG("%s: data message, %zu bytes", dev->name, rec_payload_len(d, o));
	}

	if (!keep) {
		rec_remove(d, o);
	}
}

/* Bytes the packet in d->pkt adds to the incomplete record at @p o. */
static size_t rec_append_len(const struct nfcs_nci_data *d, size_t o)
{
	size_t grow = d->pkt[2];

	if (!rec_joined(d, o)) {
		grow += REC_JOINED_HDR_LEN - NFCS_NCI_HDR_LEN;
	}

	return grow;
}

/*
 * Add the packet in d->pkt to the incomplete record at @p o. The caller has
 * made room: rec_append_len() bytes.
 */
static void rec_append(const struct device *dev, size_t o)
{
	struct nfcs_nci_data *d = core_data(dev);
	size_t p = d->pkt[2];
	size_t plen = rec_payload_len(d, o);
	size_t end = o + rec_size(d, o);
	/* A record that becomes a joined one takes one more header byte. */
	size_t grow = rec_append_len(d, o);

	(void)memmove(&d->ring[end + grow], &d->ring[end], d->ring_used - end);

	if (!rec_joined(d, o)) {
		(void)memmove(&d->ring[o + REC_JOINED_HDR_LEN], &d->ring[o + NFCS_NCI_HDR_LEN],
			      plen);
		d->ring[o + 1U] |= REC_JOINED;
	}

	(void)memcpy(&d->ring[o + REC_JOINED_HDR_LEN + plen], &d->pkt[NFCS_NCI_HDR_LEN], p);
	sys_put_le16((uint16_t)(plen + p), &d->ring[o + 2U]);
	d->ring_used += grow;

	if ((d->pkt[0] & HDR_PBF) == 0U) {
		d->ring[o] &= (uint8_t)~HDR_PBF;
		rec_complete(dev, o);
	}
}

/*
 * Make @p need bytes free in the ring by dropping the oldest incomplete
 * messages. Called only when the ring holds no complete message
 * (service_one()), so at most two records, one per stream, are in it and the
 * ring holds two packets of the longest size: the loop ends.
 *
 * Returns 0 if the room is there, 1 if a message was dropped (the caller
 * classifies its packet again, as it may belong to the dropped message), -1
 * if there is no message to drop (not reached: a complete message stops the
 * read in service_one()); the packet is then dropped.
 */
static int make_room(const struct device *dev, size_t need)
{
	struct nfcs_nci_data *d = core_data(dev);
	int open;

	if ((sizeof(d->ring) - d->ring_used) >= need) {
		return 0;
	}

	open = rec_find_open_any(d);
	if (open < 0) {
		LOG_ERR("%s: no room for a packet of %zu bytes; dropped", dev->name, need);
		return -1;
	}
	drop_open(dev, (size_t)open);

	return 1;
}

/* Store the packet in d->pkt as a new record. */
static void rec_new(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);
	size_t o = d->ring_used;
	size_t len = NFCS_NCI_HDR_LEN + d->pkt[2];

	(void)memcpy(&d->ring[o], d->pkt, len);
	/* RFU bits and the credit field are not kept. NCI 2.0 sections 3.4.2, 3.4.3. */
	if (rec_mt(d, o) == NFCS_NCI_MT_DATA) {
		d->ring[o + 1U] = 0U;
	} else {
		d->ring[o + 1U] &= HDR_OID_MASK;
	}
	d->ring_used += len;

	if (!rec_open(d, o)) {
		rec_complete(dev, o);
	}
}

/*
 * Store the packet in d->pkt, of stream @p stream, or drop it. Returns true
 * if a message was dropped to make room and nothing was stored: the caller
 * calls again, as the packet may belong to the dropped message.
 */
static bool rx_store(const struct device *dev, uint8_t mt, uint8_t id, uint8_t oid, bool last,
		     unsigned int stream)
{
	struct nfcs_nci_data *d = core_data(dev);
	int open;
	int room;

	if (d->discard[stream]) {
		if (((d->pkt[0] & (uint8_t)~HDR_PBF) == d->discard_b0[stream]) &&
		    ((mt == NFCS_NCI_MT_DATA) || (oid == d->discard_oid[stream]))) {
			if (d->drop_counting && (mt_stream(d->drop_mt) == stream)) {
				d->drop_len += d->pkt[2];
			}
			if (last) {
				d->discard[stream] = false;
				discard_end(d, stream);
			}
			return false;
		}
		/* Another message: the dropped one was broken off (NCI 2.0 section 3.2.2). */
		d->discard[stream] = false;
		discard_end(d, stream);
	}

	open = rec_find_open(d, stream);
	if (open >= 0) {
		size_t o = (size_t)open;

		if ((rec_mt(d, o) == mt) && ((mt == NFCS_NCI_MT_DATA) ||
					     ((rec_gid(d, o) == id) && (rec_oid(d, o) == oid)))) {
			room = make_room(dev, rec_append_len(d, o));
			if (room == 0) {
				rec_append(dev, o);
			}
			return room > 0;
		}

		/* NCI 2.0 sections 3.2.2, 3.5: a broken segmented message is ignored. */
		LOG_WRN("%s: segmented message broken off by another; dropped", dev->name);
		rec_remove(d, o);
	}

	if ((mt == MT_RSP) && !d->want_rsp && !d->rsp_owed) {
		LOG_WRN("%s: RSP %u/0x%02x with no command waiting dropped", dev->name, id, oid);
		if (!last) {
			discard_start(d, stream, d->pkt[0] & (uint8_t)~HDR_PBF, oid);
		}
		return false;
	}

	room = make_room(dev, NFCS_NCI_HDR_LEN + (size_t)d->pkt[2]);
	if (room == 0) {
		rec_new(dev);
	}

	return room > 0;
}

/* Handle one packet just read into d->pkt. */
static void rx_packet(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);
	uint8_t mt = d->pkt[0] >> HDR_MT_SHIFT;
	uint8_t id = d->pkt[0] & HDR_ID_MASK;
	uint8_t oid = d->pkt[1] & HDR_OID_MASK;
	bool last = (d->pkt[0] & HDR_PBF) == 0U;
	unsigned int stream;

	if ((mt != NFCS_NCI_MT_DATA) && (mt != MT_RSP) && (mt != NFCS_NCI_MT_NTF)) {
		/* NCI 2.0 Table 2: RFU types are discarded; commands come only from the host. */
		LOG_WRN("%s: packet with MT %u dropped", dev->name, mt);
		return;
	}

	if (mt == NFCS_NCI_MT_DATA) {
		if ((id != CONN_STATIC_RF) || !d->conn_open) {
			/* NCI 2.0 section 3.6: only the Static RF Connection, only while open. */
			LOG_DBG("%s: data packet on Conn ID %u dropped (%s)", dev->name, id,
				d->conn_open ? "not served" : "connection closed");
			return;
		}
		credits_add(dev, d->pkt[1] & HDR_CR_MASK);
	}

	stream = mt_stream(mt);
	while (rx_store(dev, mt, id, oid, last, stream)) {
		/* A message was dropped to make room: classify the packet again. */
	}
}

/*
 * Read one packet if the controller has one and the ring has room.
 *
 * Returns 1 if a packet was read, 0 if none waits, -EBUSY if one waits but
 * the ring holds a complete message and less room than the longest packet,
 * -EIO on a transport error.
 */
static int service_one(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);
	const struct nfcs_nci_chip_api *api = core_api(dev);
	size_t len = 0U;
	int ret;

	ret = api->pending(dev);
	if (ret < 0) {
		LOG_ERR("%s: request line could not be read: %d", dev->name, ret);
		return -EIO;
	}
	if (ret == 0) {
		return 0;
	}

	if (((sizeof(d->ring) - d->ring_used) < NFCS_NCI_PKT_MAX) &&
	    (rec_find_complete(d, 0xFFU) >= 0)) {
		/* The packet may not fit, and the ring empties only through the caller. */
		LOG_DBG("%s: receive ring full; the controller keeps its packet", dev->name);
		return -EBUSY;
	}

	ret = api->read(dev, d->pkt, &len);
	if (ret < 0) {
		LOG_ERR("%s: packet read failed: %d", dev->name, ret);
		return -EIO;
	}
	if ((len < NFCS_NCI_HDR_LEN) || (len != (NFCS_NCI_HDR_LEN + (size_t)d->pkt[2]))) {
		LOG_ERR("%s: packet read with a length of %zu does not match its header", dev->name,
			len);
		return -EIO;
	}

	LOG_HEXDUMP_DBG(d->pkt, len, "rx");
	nfcs_nci_trace_pkt(dev, false, d->pkt, len);
	rx_packet(dev);

	return 1;
}

static bool cond_met(const struct nfcs_nci_data *d, enum wait_cond cond)
{
	switch (cond) {
	case WAIT_RSP:
		return d->rsp_ready;
	case WAIT_OWED:
		return !d->rsp_owed;
	case WAIT_RESET_NTF:
		return d->reset_ntf_ready;
	case WAIT_MSG:
		return d->drop_pending || (rec_find_msg(d) >= 0);
	case WAIT_CREDIT:
		return !d->conn_open || (d->conn_credits > 0U);
	default:
		return true;
	}
}

static bool aborted(const struct nfcs_nci_data *d)
{
	return atomic_test_bit(&d->flags, FLAG_ABORT);
}

/*
 * Read what the controller offers until @p cond holds or @p end passes.
 * With @p fail_on_reset, a CORE_RESET_NTF the controller sent on its own
 * ends the wait with -EIO.
 *
 * The deadline is also checked after a packet was read, so a controller that
 * keeps offering packets cannot hold the wait past it: it ends at most one
 * packet read late. A packet that completes @p cond is still taken, because
 * @p cond is checked before the deadline.
 *
 * Returns 0, -EAGAIN when @p end passed, -ECANCELED, -EBUSY, -EIO.
 */
static int wait_until(const struct device *dev, enum wait_cond cond, k_timepoint_t end,
		      bool fail_on_reset)
{
	struct nfcs_nci_data *d = core_data(dev);
	bool read_one = false;
	int ret;

	for (;;) {
		if (aborted(d)) {
			LOG_DBG("%s: wait %d cancelled by abort", dev->name, (int)cond);
			return -ECANCELED;
		}
		if (fail_on_reset && d->chip_reset) {
			return -EIO;
		}
		if (cond_met(d, cond)) {
			return 0;
		}
		if (read_one && sys_timepoint_expired(end)) {
			LOG_DBG("%s: wait %d ended at its deadline while packets kept coming",
				dev->name, (int)cond);
			return -EAGAIN;
		}

		ret = service_one(dev);
		if (ret < 0) {
			return ret;
		}
		if (ret > 0) {
			read_one = true;
			continue;
		}
		read_one = false;

		/*
		 * Nothing waits: sleep until the request line rises, an abort, or
		 * the deadline. A wake-up for a packet already read finds the line
		 * low and sleeps again for what is left.
		 */
		if (k_sem_take(&d->wake, sys_timepoint_timeout(end)) != 0) {
			LOG_DBG("%s: wait %d ended at its deadline, nothing offered", dev->name,
				(int)cond);
			return -EAGAIN;
		}
	}
}

/*
 * Read while the controller asks to be read: the core writes only when it
 * does not (NCI 2.0 section 12.3.1, the request line as flow control). At
 * most NFCS_NCI_DRAIN_PKTS_MAX packets are read in one call: a controller that
 * still asks after that is not behaving, and the call returns -EIO instead of
 * reading for ever.
 */
static int drain(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);
	size_t count = 0U;
	int ret;

	for (;;) {
		if (aborted(d)) {
			return -ECANCELED;
		}
		if (count >= NFCS_NCI_DRAIN_PKTS_MAX) {
			/* Done if the controller has nothing more; otherwise it is not behaving. */
			ret = core_api(dev)->pending(dev);
			if (ret == 0) {
				return 0;
			}
			LOG_ERR("%s: request still active after %zu packets (%d)", dev->name, count,
				ret);
			return -EIO;
		}
		ret = service_one(dev);
		if (ret <= 0) {
			return ret;
		}
		count++;
	}
}

/*
 * Send the packet in d->tx, @p len bytes, reading first whatever the
 * controller offers, and sending it again when the transport says it was
 * refused. With @p need_conn, fails with -ENOTCONN if the Static RF
 * Connection closed while reading.
 */
static int send_pkt(const struct device *dev, size_t len, bool fail_on_reset, bool need_conn)
{
	struct nfcs_nci_data *d = core_data(dev);
	const struct nfcs_nci_chip_desc *desc = core_desc(dev);
	const struct nfcs_nci_chip_api *api = core_api(dev);
	unsigned int refused = 0U;
	k_timepoint_t end;
	int ret;

	for (;;) {
		ret = drain(dev);
		if (ret < 0) {
			return ret;
		}
		if (fail_on_reset && d->chip_reset) {
			return -EIO;
		}
		if (need_conn && !d->conn_open) {
			return -ENOTCONN;
		}

		LOG_HEXDUMP_DBG(d->tx, len, "tx");
		ret = api->write(dev, d->tx, len);
		if (ret == 0) {
			nfcs_nci_trace_pkt(dev, true, d->tx, len);
			return 0;
		}
		nfcs_nci_tracef("%s: write of %zu bytes refused (%d)", dev->name, len, ret);
		if (ret != -EAGAIN) {
			LOG_ERR("%s: packet write failed: %d", dev->name, ret);
			return -EIO;
		}
		if (refused >= desc->write_retries) {
			LOG_ERR("%s: packet refused %u times", dev->name, refused + 1U);
			return -EIO;
		}
		refused++;
		LOG_DBG("%s: packet refused; sent again in %u ms", dev->name,
			desc->write_retry_delay_ms);

		/*
		 * Wait before the resend, reading if the controller asks meanwhile. The delay is
		 * not checked while packets keep coming: the wait ends when the controller stops
		 * offering, or when a read fails (-EBUSY once the ring is full).
		 */
		end = deadline_ms(desc->write_retry_delay_ms);

		for (;;) {
			if (aborted(d)) {
				return -ECANCELED;
			}
			ret = service_one(dev);
			if (ret < 0) {
				return ret;
			}
			if ((ret == 0) && (k_sem_take(&d->wake, sys_timepoint_timeout(end)) != 0)) {
				break;
			}
		}
	}
}

/* Response bound of command @p gid / @p oid, in ms. */
static uint32_t rsp_timeout_ms(const struct device *dev, uint8_t gid, uint8_t oid)
{
	const struct nfcs_nci_chip_desc *desc = core_desc(dev);

	if (desc->config_nonvolatile && (gid == NFCS_NCI_GID_CORE) &&
	    (oid == NFCS_NCI_OID_CORE_SET_CONFIG)) {
		return desc->config_rsp_timeout_ms;
	}

	return desc->rsp_timeout_ms;
}

/*
 * Send one command, in segments if needed, and wait for its response. Used
 * by nfcs_nci_init() and nfcs_nci_cmd().
 */
static int ctrl_exchange(const struct device *dev, uint8_t gid, uint8_t oid, const uint8_t *payload,
			 size_t len, uint8_t *rsp, size_t rsp_cap, size_t *rsp_len)
{
	struct nfcs_nci_data *d = core_data(dev);
	size_t max = (d->max_ctrl_payload != 0U) ? d->max_ctrl_payload : NFCS_NCI_CTRL_PAYLOAD_MAX;
	bool fail_on_reset = !d->init_filter;
	size_t off = 0U;
	int o;
	size_t plen;
	int ret;

	d->want_rsp = true;
	d->want_gid = gid;
	d->want_oid = oid;
	d->rsp_ready = false;

	/* NCI 2.0 section 3.5: every segment but the last carries exactly max bytes. */
	do {
		size_t seg = MIN(len - off, max);
		bool last = (off + seg) == len;

		d->tx[0] = (uint8_t)((MT_CMD << HDR_MT_SHIFT) | (last ? 0U : HDR_PBF) | gid);
		d->tx[1] = oid;
		d->tx[2] = (uint8_t)seg;
		if (seg > 0U) {
			(void)memcpy(&d->tx[NFCS_NCI_HDR_LEN], &payload[off], seg);
		}

		ret = send_pkt(dev, NFCS_NCI_HDR_LEN + seg, fail_on_reset, false);
		if (ret < 0) {
			/* Not sent whole: no response comes for it. */
			d->want_rsp = false;
			if (off > 0U) {
				LOG_ERR("%s: command %u/0x%02x cut off after %zu of %zu bytes",
					dev->name, gid, oid, off, len);
			}
			return ret;
		}
		off += seg;
	} while (off < len);

	ret = wait_until(dev, WAIT_RSP, deadline_ms(rsp_timeout_ms(dev, gid, oid)), fail_on_reset);
	if (ret < 0) {
		d->want_rsp = false;
		if (d->rsp_ready) {
			/*
			 * The response came, but the wait ended first (an abort seen after the
			 * packet was stored): nothing is owed, and the record is dropped so that
			 * no later command takes it for its own.
			 */
			d->rsp_ready = false;
			o = rec_find_complete(d, MT_RSP);
			if (o >= 0) {
				rec_remove(d, (size_t)o);
			}
		} else if (!d->chip_reset || !fail_on_reset) {
			/* NCI 2.0 section 3.2.1: no new command before this response. */
			d->rsp_owed = true;
			d->owed_gid = gid;
			d->owed_oid = oid;
		} else {
			/* A reset the caller expects: no response is owed. */
		}
		if (ret == -EAGAIN) {
			LOG_ERR("%s: no response to %u/0x%02x within %u ms", dev->name, gid, oid,
				rsp_timeout_ms(dev, gid, oid));
			return -EIO;
		}
		return ret;
	}

	d->want_rsp = false;
	d->rsp_ready = false;
	o = rec_find_complete(d, MT_RSP);
	if (o < 0) {
		/* Cannot happen: rsp_ready is set with the record in place. */
		return -EIO;
	}

	plen = rec_payload_len(d, (size_t)o);
	if (plen > rsp_cap) {
		LOG_ERR("%s: response to %u/0x%02x of %zu bytes does not fit %zu", dev->name, gid,
			oid, plen, rsp_cap);
		rec_remove(d, (size_t)o);
		return -EMSGSIZE;
	}

	(void)memcpy(rsp, rec_payload(d, (size_t)o), plen);
	*rsp_len = plen;
	rec_remove(d, (size_t)o);

	return 0;
}

/* The state allows a call that needs an initialised controller. */
static bool initialised(struct nfcs_nci_data *d)
{
	if (atomic_test_bit(&d->flags, FLAG_POWER_LOST)) {
		d->state = STATE_NOT_INIT;
	}

	return d->state == STATE_READY;
}

int nfcs_nci_instance_init(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);
	const struct nfcs_nci_chip_api *api = core_api(dev);
	int ret;

	(void)k_sem_init(&d->wake, 0, 1);
	(void)atomic_clear(&d->flags);
	d->state = STATE_NOT_INIT;
	d->chip_reset = false;
	d->in_vendor_init = false;
	d->init_filter = false;
	d->want_rsp = false;
	d->rsp_owed = false;
	d->conn_open = false;
	d->max_ctrl_payload = 0U;
	ring_clear(d);

	ret = api->ready(dev);
	if (ret != 0) {
		LOG_ERR("%s: transport not ready: %d", dev->name, ret);
		return -ENODEV;
	}

	return 0;
}

void nfcs_nci_rx_signal(const struct device *dev)
{
	k_sem_give(&core_data(dev)->wake);
}

void nfcs_nci_power_lost(const struct device *dev)
{
	atomic_set_bit(&core_data(dev)->flags, FLAG_POWER_LOST);
}

void nfcs_nci_abort(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);

	atomic_set_bit(&d->flags, FLAG_ABORT);
	k_sem_give(&d->wake);
}

void nfcs_nci_abort_clear(const struct device *dev)
{
	atomic_clear_bit(&core_data(dev)->flags, FLAG_ABORT);
}

/* Wait the controller's boot time, touching nothing. */
static int boot_wait(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);
	uint32_t us = core_desc(dev)->boot_time_us;
	k_timepoint_t end;

	if (us == 0U) {
		return 0;
	}

	end = deadline_ticks(k_us_to_ticks_ceil64(us));
	for (;;) {
		if (aborted(d)) {
			return -ECANCELED;
		}
		if (sys_timepoint_expired(end)) {
			return 0;
		}
		(void)k_sem_take(&d->wake, sys_timepoint_timeout(end));
	}
}

/* Steps 4 and 5 of nfcs_nci_init(): CORE_RESET and CORE_INIT. */
static int reset_and_init(const struct device *dev, bool keep_config, struct nfcs_nci_info *info)
{
	struct nfcs_nci_data *d = core_data(dev);
	uint8_t reset_type = keep_config ? RESET_TYPE_KEEP : RESET_TYPE_RESET;
	uint8_t feature_enable[INIT_FEATURE_ENABLE_LEN] = {0U, 0U};
	uint8_t rsp[NFCS_NCI_CTRL_PAYLOAD_MAX];
	size_t rsp_len = 0U;
	const uint8_t *p;
	size_t len;
	int o;
	size_t n;
	size_t at;
	int ret;

	/* NCI 2.0 section 4.1: all buffered packets are deleted on a reset. */
	ring_clear(d);
	d->conn_open = false;
	d->max_ctrl_payload = 0U;
	d->init_filter = true;
	d->want_reset_ntf = false;
	d->reset_ntf_ready = false;

	ret = ctrl_exchange(dev, NFCS_NCI_GID_CORE, OID_CORE_RESET, &reset_type, 1U, rsp,
			    sizeof(rsp), &rsp_len);
	if (ret == -EMSGSIZE) {
		ret = -EIO;
	}
	if (ret < 0) {
		return ret;
	}
	if ((rsp_len < 1U) || (rsp[0] != NFCS_NCI_STATUS_OK)) {
		LOG_ERR("%s: CORE_RESET_RSP status 0x%02x", dev->name,
			(rsp_len > 0U) ? rsp[0] : 0xFFU);
		return -EIO;
	}

	d->want_reset_ntf = true;
	ret = wait_until(dev, WAIT_RESET_NTF, deadline_ms(core_desc(dev)->rsp_timeout_ms), false);
	d->want_reset_ntf = false;
	nfcs_nci_tracef("%s: init: CORE_RESET_NTF wait ended (%d)", dev->name, ret);
	if (ret == -EAGAIN) {
		LOG_ERR("%s: no CORE_RESET_NTF within %u ms", dev->name,
			core_desc(dev)->rsp_timeout_ms);
		return -EIO;
	}
	if (ret < 0) {
		return ret;
	}

	o = rec_find_complete(d, NFCS_NCI_MT_NTF);
	if (o < 0) {
		return -EIO;
	}
	p = rec_payload(d, (size_t)o);
	len = rec_payload_len(d, (size_t)o);

	/* The Reset Trigger first: a layout of the controller's own may follow it. */
	if ((len < 1U) || (p[RESET_NTF_TRIGGER] != RESET_TRIGGER_CMD)) {
		LOG_ERR("%s: CORE_RESET_NTF trigger 0x%02x, not CORE_RESET_CMD", dev->name,
			(len > 0U) ? p[RESET_NTF_TRIGGER] : 0xFFU);
		ret = -EIO;
	} else if ((len < RESET_NTF_MFR_INFO) ||
		   (len < (RESET_NTF_MFR_INFO + (size_t)p[RESET_NTF_MFR_LEN]))) {
		LOG_ERR("%s: CORE_RESET_NTF of %zu bytes is too short", dev->name, len);
		ret = -EIO;
	} else if ((p[RESET_NTF_CONFIG_STATUS] != CONFIG_STATUS_RESET) &&
		   (!keep_config || (p[RESET_NTF_CONFIG_STATUS] != CONFIG_STATUS_KEPT))) {
		LOG_ERR("%s: CORE_RESET_NTF configuration status 0x%02x for reset type 0x%02x",
			dev->name, p[RESET_NTF_CONFIG_STATUS], reset_type);
		ret = -EIO;
	} else if ((p[RESET_NTF_VERSION] >> 4) != NCI_MAJOR) {
		LOG_ERR("%s: NCI version 0x%02x not supported", dev->name, p[RESET_NTF_VERSION]);
		ret = -ENOTSUP;
	} else {
		info->nci_version = p[RESET_NTF_VERSION];
		info->manufacturer_id = p[RESET_NTF_MFR_ID];
		info->config_kept = p[RESET_NTF_CONFIG_STATUS] == CONFIG_STATUS_KEPT;
		info->mfr_info_len =
			(uint8_t)MIN((size_t)p[RESET_NTF_MFR_LEN], (size_t)NFCS_NCI_MFR_INFO_MAX);
		(void)memcpy(info->mfr_info, &p[RESET_NTF_MFR_INFO], info->mfr_info_len);
		LOG_INF("%s: NCI version 0x%02x, manufacturer 0x%02x, configuration %s", dev->name,
			info->nci_version, info->manufacturer_id,
			info->config_kept ? "kept" : "reset");
	}
	rec_remove(d, (size_t)o);
	if (ret < 0) {
		return ret;
	}

	ret = ctrl_exchange(dev, NFCS_NCI_GID_CORE, OID_CORE_INIT, feature_enable,
			    sizeof(feature_enable), rsp, sizeof(rsp), &rsp_len);
	if (ret == -EMSGSIZE) {
		ret = -EIO;
	}
	if (ret < 0) {
		return ret;
	}
	if ((rsp_len < 1U) || (rsp[INIT_RSP_STATUS] != NFCS_NCI_STATUS_OK)) {
		LOG_ERR("%s: CORE_INIT_RSP status 0x%02x", dev->name,
			(rsp_len > 0U) ? rsp[INIT_RSP_STATUS] : 0xFFU);
		return -EIO;
	}
	if (rsp_len < INIT_RSP_INTF_FIRST) {
		LOG_ERR("%s: CORE_INIT_RSP of %zu bytes is too short", dev->name, rsp_len);
		return -EIO;
	}
	if (rsp[INIT_RSP_MAX_CTRL] < INIT_MAX_CTRL_MIN) {
		LOG_ERR("%s: Max Control Packet Payload Size %u out of range", dev->name,
			rsp[INIT_RSP_MAX_CTRL]);
		return -EIO;
	}

	n = rsp[INIT_RSP_INTF_COUNT];
	at = INIT_RSP_INTF_FIRST;
	info->rf_interface_count = 0U;
	for (size_t i = 0U; i < n; i++) {
		/* Interface, Number of Extensions, the extensions. NCI 2.0 Table 8. */
		if ((at + 2U) > rsp_len || (at + 2U + rsp[at + 1U]) > rsp_len) {
			LOG_ERR("%s: CORE_INIT_RSP interface list cut short", dev->name);
			return -EIO;
		}
		if (info->rf_interface_count < NFCS_NCI_RF_INTERFACES_MAX) {
			info->rf_interfaces[info->rf_interface_count] = rsp[at];
			info->rf_interface_count++;
		}
		at += 2U + rsp[at + 1U];
	}

	(void)memcpy(info->features, &rsp[INIT_RSP_FEATURES], sizeof(info->features));
	info->max_routing_table = sys_get_le16(&rsp[INIT_RSP_MAX_ROUTE]);
	info->max_ctrl_payload = rsp[INIT_RSP_MAX_CTRL];
	d->max_ctrl_payload = info->max_ctrl_payload;
	d->init_filter = false;
	LOG_INF("%s: initialised: max control payload %u, %u RF interfaces", dev->name,
		info->max_ctrl_payload, (unsigned int)n);

	return 0;
}

int nfcs_nci_init(const struct device *dev, bool keep_config, struct nfcs_nci_info *info)
{
	struct nfcs_nci_data *d = core_data(dev);
	const struct nfcs_nci_chip_api *api = core_api(dev);
	struct nfcs_nci_info found = {0};
	unsigned int pass = 0U;
	int64_t t0 = k_uptime_get();
	int64_t elapsed;
	int ret;

	if (info == NULL) {
		return -EINVAL;
	}
	if (aborted(d)) {
		return -ECANCELED;
	}

	/* Step 1: forget everything of the controller's last life. */
	atomic_clear_bit(&d->flags, FLAG_POWER_LOST);
	d->state = STATE_INITIALISING;
	d->chip_reset = false;
	d->in_vendor_init = false;
	d->init_filter = false;
	d->want_rsp = false;
	d->rsp_owed = false;
	d->conn_open = false;
	d->max_ctrl_payload = 0U;
	ring_clear(d);

	/* Step 2. */
	nfcs_nci_tracef("%s: init: hard reset, then %u us boot time; reset type %s", dev->name,
			core_desc(dev)->boot_time_us, keep_config ? "keep" : "reset configuration");
	ret = api->hard_reset(dev);
	if (ret < 0) {
		LOG_ERR("%s: hard reset failed: %d", dev->name, ret);
		ret = (ret == -EBUSY) ? -EBUSY : -EIO;
		goto fail;
	}
	ret = boot_wait(dev);
	if (ret < 0) {
		goto fail;
	}

	/* Step 3: what the controller offers before the first command is dropped. */
	d->init_filter = true;
	ret = drain(dev);
	ring_clear(d);
	if (ret < 0) {
		goto fail;
	}
	elapsed = k_uptime_get() - t0;
	nfcs_nci_tracef("%s: init: boot over, offered packets dropped, after %u ms", dev->name,
			(unsigned int)elapsed);

	for (;;) {
		ret = reset_and_init(dev, keep_config, &found);
		if (ret < 0) {
			goto fail;
		}

		if (api->vendor_init == NULL) {
			break;
		}

		d->in_vendor_init = true;
		ret = api->vendor_init(dev, &found, pass);
		d->in_vendor_init = false;

		if (ret == 0) {
			break;
		}
		if ((ret == NFCS_NCI_VENDOR_INIT_AGAIN) && (pass == 0U)) {
			LOG_INF("%s: the chip part wrote its configuration; reset and "
				"initialisation again",
				dev->name);
			pass = 1U;
			continue;
		}
		LOG_ERR("%s: chip initialisation failed: %d", dev->name, ret);
		if ((ret != -ECANCELED) && (ret != -EBUSY) && (ret != -EIO)) {
			ret = -EIO;
		}
		goto fail;
	}

	d->state = STATE_READY;
	*info = found;
	elapsed = k_uptime_get() - t0;
	nfcs_nci_tracef("%s: init: ready after %u ms, %u passes", dev->name, (unsigned int)elapsed,
			pass + 1U);
	return 0;

fail:
	elapsed = k_uptime_get() - t0;
	nfcs_nci_tracef("%s: init: failed (%d) after %u ms", dev->name, ret, (unsigned int)elapsed);
	d->state = STATE_NOT_INIT;
	d->init_filter = false;
	d->want_rsp = false;
	d->want_reset_ntf = false;
	return ret;
}

bool nfcs_nci_ready(const struct device *dev)
{
	struct nfcs_nci_data *d = core_data(dev);

	return !atomic_test_bit(&d->flags, FLAG_POWER_LOST) && (d->state == STATE_READY) &&
	       !d->chip_reset;
}

int nfcs_nci_session_state(const struct device *dev, enum nfcs_nci_session_state state)
{
	const struct nfcs_nci_chip_api *api = core_api(dev);
	int ret;

	if (api->session_state == NULL) {
		return 0;
	}
	if (!nfcs_nci_ready(dev)) {
		LOG_DBG("%s: session state %d: not initialised", dev->name, (int)state);
		return -EBUSY;
	}
	ret = api->session_state(dev, state);
	nfcs_nci_tracef("%s: session state %d: chip part %d", dev->name, (int)state, ret);
	if ((ret < 0) && (ret != -ECANCELED) && (ret != -EBUSY)) {
		ret = -EIO;
	}
	return (ret > 0) ? 0 : ret;
}

int nfcs_nci_session_end(const struct device *dev)
{
	const struct nfcs_nci_chip_api *api = core_api(dev);
	int ret;

	if (api->session_end == NULL) {
		return 0;
	}
	ret = api->session_end(dev);
	nfcs_nci_tracef("%s: session end: chip part %d", dev->name, ret);
	if ((ret < 0) && (ret != -ECANCELED) && (ret != -EBUSY)) {
		ret = -EIO;
	}
	return (ret > 0) ? 0 : ret;
}

int nfcs_nci_cmd(const struct device *dev, uint8_t gid, uint8_t oid, const uint8_t *payload,
		 size_t len, uint8_t *rsp, size_t rsp_cap, size_t *rsp_len)
{
	struct nfcs_nci_data *d = core_data(dev);
	int ret;

	if ((gid > GID_MAX) || (oid > OID_MAX) || (len > NFCS_NCI_CTRL_PAYLOAD_MAX) ||
	    ((payload == NULL) && (len > 0U)) || (rsp == NULL) || (rsp_len == NULL) ||
	    ((gid == NFCS_NCI_GID_CORE) && ((oid == OID_CORE_RESET) || (oid == OID_CORE_INIT)))) {
		return -EINVAL;
	}
	if (!initialised(d) && !((d->state == STATE_INITIALISING) && d->in_vendor_init)) {
		return -EBUSY;
	}
	if (d->chip_reset) {
		return -EIO;
	}
	if (aborted(d)) {
		return -ECANCELED;
	}

	if (d->rsp_owed) {
		uint32_t ms = rsp_timeout_ms(dev, d->owed_gid, d->owed_oid);

		ret = wait_until(dev, WAIT_OWED, deadline_ms(ms), true);
		if (ret == -EAGAIN) {
			LOG_ERR("%s: owed response to %u/0x%02x did not come within %u ms",
				dev->name, d->owed_gid, d->owed_oid, ms);
			return -EIO;
		}
		if (ret < 0) {
			return ret;
		}
	}

	if ((gid == NFCS_NCI_GID_CORE) && (oid == NFCS_NCI_OID_CORE_SET_CONFIG) &&
	    core_desc(dev)->config_nonvolatile) {
		LOG_WRN("%s: CORE_SET_CONFIG_CMD writes the controller's non-volatile memory",
			dev->name);
	}

	return ctrl_exchange(dev, gid, oid, payload, len, rsp, rsp_cap, rsp_len);
}

int nfcs_nci_wait_msg(const struct device *dev, struct nfcs_nci_msg *msg, k_timeout_t timeout)
{
	struct nfcs_nci_data *d = core_data(dev);
	size_t plen;
	int o;
	int ret;

	if ((msg == NULL) || ((msg->payload == NULL) && (msg->cap > 0U))) {
		return -EINVAL;
	}
	if (!initialised(d)) {
		return -EBUSY;
	}
	if (aborted(d)) {
		return -ECANCELED;
	}

	/*
	 * K_NO_WAIT is a poll: no wait, only the bounded read below, so a packet
	 * the core keeps nothing of does not hide the message behind it. Every
	 * other timeout waits, and ends at most one packet read after it.
	 */
	if (!K_TIMEOUT_EQ(timeout, K_NO_WAIT)) {
		ret = wait_until(dev, WAIT_MSG, deadline_timeout(timeout), false);
		if (ret < 0) {
			return ret;
		}
	}

	/*
	 * Messages go out in the order of their first packet. An older message
	 * may still lack segments the controller already holds: read those
	 * first, without waiting. A full ring ends this early, not the call.
	 */
	ret = drain(dev);
	if ((ret < 0) && (ret != -EBUSY)) {
		return ret;
	}

	if (d->drop_pending) {
		d->drop_pending = false;
		d->drop_counting = false;
		msg->mt = d->drop_mt;
		msg->gid = d->drop_gid;
		msg->oid = d->drop_oid;
		msg->len = d->drop_len;
		return -EMSGSIZE;
	}

	o = rec_find_msg(d);
	if (o < 0) {
		return -EAGAIN;
	}

	msg->mt = rec_mt(d, (size_t)o);
	msg->gid = (msg->mt == NFCS_NCI_MT_NTF) ? rec_gid(d, (size_t)o) : 0U;
	msg->oid = (msg->mt == NFCS_NCI_MT_NTF) ? rec_oid(d, (size_t)o) : 0U;
	plen = rec_payload_len(d, (size_t)o);
	msg->len = plen;

	if (plen > msg->cap) {
		LOG_WRN("%s: message of %zu bytes does not fit %zu; dropped", dev->name, plen,
			msg->cap);
		rec_remove(d, (size_t)o);
		return -EMSGSIZE;
	}

	if (plen > 0U) {
		(void)memcpy(msg->payload, rec_payload(d, (size_t)o), plen);
	}
	rec_remove(d, (size_t)o);

	return 0;
}

int nfcs_nci_data_send(const struct device *dev, const uint8_t *payload, size_t len)
{
	struct nfcs_nci_data *d = core_data(dev);
	const struct nfcs_nci_chip_desc *desc = core_desc(dev);
	size_t off = 0U;
	int ret;

	if ((payload == NULL) && (len > 0U)) {
		return -EINVAL;
	}
	if (!initialised(d)) {
		return -EBUSY;
	}
	if (d->chip_reset) {
		return -EIO;
	}
	if (aborted(d)) {
		return -ECANCELED;
	}
	if (!d->conn_open) {
		return -ENOTCONN;
	}

	do {
		size_t seg = MIN(len - off, (size_t)d->conn_max_payload);
		bool last = (off + seg) == len;

		/* NCI 2.0 section 4.4.4: one credit per packet, none sent without one. */
		if (d->conn_credits != CREDITS_NO_FLOW_CONTROL) {
			ret = wait_until(dev, WAIT_CREDIT, deadline_ms(desc->credit_timeout_ms),
					 true);
			if (ret == -EAGAIN) {
				LOG_ERR("%s: no credit back within %u ms", dev->name,
					desc->credit_timeout_ms);
				return -EIO;
			}
			if (ret < 0) {
				return ret;
			}
			if (!d->conn_open) {
				return -ENOTCONN;
			}
		}

		/* NCI 2.0 section 3.4.3: Conn ID 0, CR 0 from the host. */
		d->tx[0] = (uint8_t)((NFCS_NCI_MT_DATA << HDR_MT_SHIFT) | (last ? 0U : HDR_PBF) |
				     CONN_STATIC_RF);
		d->tx[1] = 0U;
		d->tx[2] = (uint8_t)seg;
		if (seg > 0U) {
			(void)memcpy(&d->tx[NFCS_NCI_HDR_LEN], &payload[off], seg);
		}

		ret = send_pkt(dev, NFCS_NCI_HDR_LEN + seg, true, true);
		if (ret < 0) {
			return ret;
		}

		if ((d->conn_credits != CREDITS_NO_FLOW_CONTROL) && (d->conn_credits > 0U)) {
			d->conn_credits--;
		}
		off += seg;
	} while (off < len);

	return 0;
}
