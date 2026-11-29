/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 1.11, 3.2-3.6, 4.1-4.3, 4.4.4, 5.2.5, 7.3.1, 12, 12.2,
 *          12.3.1, Tables 2-8, 10-12, 15, 18, 35, 37, 129, 133, 134, 139
 */

/**
 * @file
 * @brief The chip-independent NCI 2.0 core: its calls for a backend, and the
 * interface a chip part implements below it.
 *
 * Internal to the stack. The core moves NCI messages between the host and an
 * NFC controller and runs the parts of NCI that do not depend on RF: the
 * reset and initialisation sequence, segmentation and reassembly, matching a
 * command to its response, notifications, data messages on the Static RF
 * Connection with credit-based flow control, and abort. It knows nothing of
 * discovery, RF interfaces or tags: the caller builds those commands and
 * reads those notifications. It names no chip: everything that differs from
 * one controller to the next comes through struct nfcs_nci_chip_api and the
 * constant struct nfcs_nci_chip_desc that a chip part provides.
 *
 * Instance. A controller is one Zephyr device that its chip part defines.
 * The device's API is a struct nfcs_nci_chip_api; its config struct starts
 * with a struct nfcs_nci_config, and its data struct with a struct
 * nfcs_nci_data, as their first members, so that the core reaches its own
 * state from the device alone and a caller needs no chip header. The chip
 * part's device init calls nfcs_nci_instance_init() before anything else
 * of this header is used.
 *
 * Run context. One thread owns a device: it makes every upward call of this
 * header except nfcs_nci_abort(), which may come from any thread and from an
 * interrupt. The core takes no lock against a second thread. The chip part
 * calls nfcs_nci_rx_signal() from its interrupt; all bus traffic happens
 * inside the owner's calls, through the chip interface. Calls block; each
 * takes a timeout or states its bound.
 *
 * Buffers. Every buffer is the caller's and is borrowed for the call. The
 * core keeps received packets in its receive ring of
 * CONFIG_NFC_STACK_NCI_RX_BUF_SIZE bytes until a call takes them: a
 * notification can arrive at any time (NCI 2.0 section 3.2.1), so can a data
 * message once a connection exists (section 3.3), and the core reads what the
 * controller offers before every write and while it waits (section 12.3.1:
 * the controller's request line is its flow control).
 *
 * Order. Notifications and data messages are returned by nfcs_nci_wait_msg()
 * in the order in which their first packet arrived. A response is returned
 * only by the nfcs_nci_cmd() that sent its command; a response with no
 * command waiting for it is dropped (NCI 2.0 section 3.2.2).
 *
 * Owed response. A command whose call ended before its response came (an
 * abort, a full ring, a controller that did not answer in time) leaves that
 * response owed: NCI 2.0 section 3.2.1 allows no new command before it.
 * Whichever call reads the next response while one is owed drops it and
 * settles the debt; until then the next nfcs_nci_cmd() first waits for it.
 * nfcs_nci_init() clears it.
 *
 * Receive ring. Its size, CONFIG_NFC_STACK_NCI_RX_BUF_SIZE, is at least two
 * packets of the longest size (NFCS_NCI_PKT_MAX; the host has to receive 255
 * octets of payload, NCI 2.0 sections 3.2 and 3.3), and its default follows
 * whether ISO-DEP is built. A message is returned once all its packets are in
 * the ring; one that cannot fit whole is dropped and reported (-EMSGSIZE).
 * Room is accounted by the payload length in the header of the packet read,
 * not by the longest packet. When a packet read does not fit and the ring holds
 * only packets of messages that are not complete, the oldest of those
 * messages is dropped to make room, and the next nfcs_nci_wait_msg() reports
 * it with -EMSGSIZE. That one report covers one or more messages: every
 * message dropped since the last nfcs_nci_wait_msg(); its fields describe
 * the first of them. When the ring holds complete messages and has less room
 * than NFCS_NCI_PKT_MAX bytes, the core reads nothing more: the controller
 * keeps its packet and its request, and a call that needs to read or to
 * write returns -EBUSY until nfcs_nci_wait_msg() has taken messages. Nothing
 * is lost.
 *
 * Connections. Only the Static RF Connection is served. Data packets with
 * any other Conn ID are dropped: the core creates no Dynamic Logical
 * Connection, and the Static HCI Connection is not served (NCI 2.0 section
 * 3.6).
 *
 * Fields. The core reads only the fields it needs from a message and ignores
 * octets after them (NCI 2.0 section 3.2.2), so a controller that appends
 * fields to a standard message is served as it is.
 *
 * Messages the core acts on itself:
 * - CORE_CONN_CREDITS_NTF and the credit field of a received data packet add
 *   credits (NCI 2.0 section 4.4.4, Table 18). CORE_CONN_CREDITS_NTF is not
 *   returned.
 * - RF_INTF_ACTIVATED_NTF with an RF interface other than NFCEE Direct opens
 *   the Static RF Connection with the Max Data Packet Payload Size (octet 4)
 *   and the Initial Number of Credits (octet 5) it carries (NCI 2.0 section
 *   7.3.1, Table 78). It is also returned. One shorter than 6 octets is
 *   returned and opens nothing.
 * - RF_DEACTIVATE_NTF closes the Static RF Connection, whatever its type and
 *   reason. It is also returned. A failed Sleep deactivation leaves the RF
 *   interface active in the controller (NCI 2.0 section 5.2.5) while the core
 *   considers the connection closed: the caller, which asked for the
 *   deactivation, does not send data after it.
 * - A CORE_RESET_NTF that no reset of the core asked for means the
 *   controller reset itself (NCI 2.0 section 4.1). Its group and opcode
 *   alone say so: none of its fields is read, so a layout of the controller's
 *   own for a proprietary Reset Trigger (0xA0 to 0xFF, NCI 2.0 Table 5) is
 *   served too. The core then counts as reset by the controller: the call
 *   that saw it returns -EIO, so do nfcs_nci_cmd() and nfcs_nci_data_send()
 *   until nfcs_nci_init(), and the notification is returned by
 *   nfcs_nci_wait_msg() as it came, in its place in the order.
 *   nfcs_nci_wait_msg() keeps working in that state.
 *
 * Configuration. CORE_GET_CONFIG_CMD and CORE_SET_CONFIG_CMD (NCI 2.0
 * section 4.3) go through nfcs_nci_cmd() like any command. When the chip
 * description says that configuration writes are non-volatile, the core
 * logs every CORE_SET_CONFIG_CMD at warning level and waits longer for its
 * response (struct nfcs_nci_chip_desc). It does not parse the parameters:
 * how long a parameter's ID is may be the controller's own.
 *
 * State. Every upward call but nfcs_nci_init(), nfcs_nci_abort() and
 * nfcs_nci_abort_clear() needs a controller that nfcs_nci_init()
 * initialised since boot and since the chip part last reported
 * nfcs_nci_power_lost(), and returns -EBUSY otherwise. A failed
 * nfcs_nci_init() leaves the controller not initialised.
 *
 * Errors follow the stack's table: -EIO means the controller did not behave,
 * and calls for nfcs_nci_init(). That includes a controller that does not
 * answer a command within its response time, and one that does not give back
 * a credit within its credit time: a credit is the controller's own
 * acknowledgement that its buffer is free (NCI 2.0 section 4.4.4), not a
 * card's answer. -EAGAIN is a wait with nothing to report; -ECANCELED is an
 * abort.
 */

#ifndef NFC_STACK_NCI_H_
#define NFC_STACK_NCI_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#ifdef __cplusplus
extern "C" {
#endif

/** NCI packet header length in bytes. NCI 2.0 sections 3.4.2, 3.4.3. */
#define NFCS_NCI_HDR_LEN 3U

/**
 * Longest NCI packet in bytes, either way: the header and a 255-byte
 * payload. NCI 2.0 sections 3.4.2, 3.4.3 (payload length is one octet).
 */
#define NFCS_NCI_PKT_MAX (NFCS_NCI_HDR_LEN + 255U)

/**
 * Most packets the core reads in a row, while the controller keeps its
 * request active (NCI 2.0 section 12.3.1), before a write or after a wait.
 * Every packet is at least its header (NCI 2.0 sections 3.4.2, 3.4.3), so this
 * is as many packets as the receive ring could hold. Derived, not a standard
 * value: a controller whose request stays active longer misbehaves, and the
 * call returns -EIO.
 */
#define NFCS_NCI_DRAIN_PKTS_MAX ((size_t)CONFIG_NFC_STACK_NCI_RX_BUF_SIZE / NFCS_NCI_HDR_LEN)

/**
 * Longest Control Message payload, in bytes, either way. NCI 2.0 section
 * 3.2. A command payload longer than the controller's Max Control Packet
 * Payload Size is sent in segments (NCI 2.0 section 3.5).
 */
#define NFCS_NCI_CTRL_PAYLOAD_MAX 255U

/** Message Type of a Data Packet. NCI 2.0 section 3.4.1, Table 2. */
#define NFCS_NCI_MT_DATA 0x0U

/** Message Type of a Notification. NCI 2.0 section 3.4.1, Table 2. */
#define NFCS_NCI_MT_NTF 0x3U

/** GID of the NCI Core group. NCI 2.0 Table 139. */
#define NFCS_NCI_GID_CORE 0x0U

/** GID reserved for proprietary messages, 1111b. NCI 2.0 Table 139. */
#define NFCS_NCI_GID_PROPRIETARY 0xFU

/** OID of CORE_SET_CONFIG_CMD/RSP in the Core group. NCI 2.0 Table 139, Table 11. */
#define NFCS_NCI_OID_CORE_SET_CONFIG 0x02U

/** OID of CORE_GET_CONFIG_CMD/RSP in the Core group. NCI 2.0 Table 139, Table 12. */
#define NFCS_NCI_OID_CORE_GET_CONFIG 0x03U

/** Status STATUS_OK. NCI 2.0 Table 129. */
#define NFCS_NCI_STATUS_OK 0x00U

/** First RF Protocol value for proprietary use. NCI 2.0 Table 133. */
#define NFCS_NCI_RF_PROTO_PROP_FIRST 0x80U
/** Last RF Protocol value for proprietary use. NCI 2.0 Table 133. */
#define NFCS_NCI_RF_PROTO_PROP_LAST  0xFEU

/** RF Interface: NFCEE Direct RF Interface. NCI 2.0 Table 134. */
#define NFCS_NCI_RF_INTF_NFCEE_DIRECT 0x00U
/** RF Interface: Frame RF Interface. NCI 2.0 Table 134. */
#define NFCS_NCI_RF_INTF_FRAME        0x01U
/** RF Interface: ISO-DEP RF Interface. NCI 2.0 Table 134. */
#define NFCS_NCI_RF_INTF_ISO_DEP      0x02U
/** RF Interface: NFC-DEP RF Interface. NCI 2.0 Table 134. */
#define NFCS_NCI_RF_INTF_NFC_DEP      0x03U
/** First RF Interface value for proprietary use. NCI 2.0 Table 134. */
#define NFCS_NCI_RF_INTF_PROP_FIRST   0x80U
/** Last RF Interface value for proprietary use. NCI 2.0 Table 134. */
#define NFCS_NCI_RF_INTF_PROP_LAST    0xFEU

/**
 * RF interfaces nfcs_nci_init() keeps from CORE_INIT_RSP. Chosen, not a
 * standard value: NCI 2.0 Table 134 defines five and leaves 0x80 to 0xFE to
 * proprietary interfaces; a controller that reports more has the rest left
 * out of the list.
 */
#define NFCS_NCI_RF_INTERFACES_MAX 8U

/**
 * Bytes of the Manufacturer Specific Information of CORE_RESET_NTF that
 * nfcs_nci_init() keeps. Chosen, not a standard value: NCI 2.0 Table 5 allows
 * up to 255; the bytes after these are dropped.
 */
#define NFCS_NCI_MFR_INFO_MAX 8U

/**
 * What a chip part's vendor_init() returns when it wrote configuration that
 * takes effect only after another CORE_RESET_CMD and CORE_INIT_CMD: the core
 * runs both again, then calls vendor_init() once more with pass 1.
 */
#define NFCS_NCI_VENDOR_INIT_AGAIN 1

/**
 * The states of a session that matter to a controller's power: what the user
 * of the controller (the NCI backend) tells the chip part through
 * nfcs_nci_session_state(). A chip part maps them to its power modes.
 */
enum nfcs_nci_session_state {
	/** Polling for targets: none is found yet, or the last one was released. */
	NFCS_NCI_SESSION_DISCOVERING,
	/** A target is found or active: candidates, selection, activation, exchanges. */
	NFCS_NCI_SESSION_TARGET,
	/** Armed as a card: no reader has activated it. */
	NFCS_NCI_SESSION_LISTENING,
	/** A reader has activated the emulated card. */
	NFCS_NCI_SESSION_CARD_ACTIVE,
};

/** What the controller reported in its reset and initialisation. */
struct nfcs_nci_info {
	/**
	 * NCI version from CORE_RESET_NTF: major in the high nibble, minor in
	 * the low one; 0x20 is NCI 2.0. NCI 2.0 Table 6.
	 */
	uint8_t nci_version;
	/** Manufacturer ID from CORE_RESET_NTF. NCI 2.0 Table 5. */
	uint8_t manufacturer_id;
	/** Bytes kept in @p mfr_info, at most NFCS_NCI_MFR_INFO_MAX. */
	uint8_t mfr_info_len;
	/**
	 * Manufacturer Specific Information of CORE_RESET_NTF as it came (NCI
	 * 2.0 Table 5). The core does not interpret it; a chip part's
	 * vendor_init() may.
	 */
	uint8_t mfr_info[NFCS_NCI_MFR_INFO_MAX];
	/**
	 * The controller kept its NCI RF configuration over the reset:
	 * Configuration Status 0x00 of CORE_RESET_NTF (NCI 2.0 Table 7). Always
	 * false after a reset that asked to reset the configuration.
	 */
	bool config_kept;
	/**
	 * NFCC Features from CORE_INIT_RSP, octet 0 first, as they came (NCI 2.0
	 * Tables 8, 10): among them the kinds of Listen Mode Routing the
	 * controller supports (octet 1).
	 */
	uint8_t features[4];
	/** Max Routing Table Size from CORE_INIT_RSP, in octets (NCI 2.0 Table 8). */
	uint16_t max_routing_table;
	/**
	 * Max Control Packet Payload Size from CORE_INIT_RSP, 32 to 255 (NCI 2.0
	 * Table 8): the longest command packet payload the controller takes.
	 */
	uint8_t max_ctrl_payload;
	/** Number of entries in @p rf_interfaces. */
	uint8_t rf_interface_count;
	/**
	 * RF interfaces from CORE_INIT_RSP, in the order the controller listed
	 * them, as NCI 2.0 Table 134 numbers them, proprietary values included.
	 * Their extension lists are not kept.
	 */
	uint8_t rf_interfaces[NFCS_NCI_RF_INTERFACES_MAX];
};

/**
 * Vendor RF interfaces of one chip description the NCI backend maps.
 * Chosen, not a standard value: room for more than the one interface of the
 * chips the stack has; further entries of a description are ignored.
 */
#define NFCS_NCI_VENDOR_INTF_MAX 2U

/**
 * @brief How the payloads of a vendor RF interface are built and read.
 *
 * Byte work only: no function here touches the bus, blocks or keeps state.
 * The NCI backend sends what they build as one data message on the Static
 * RF Connection, waits for one data message in answer, and hands it back to
 * them. Every function is mandatory.
 */
struct nfcs_nci_vendor_ops {
	/**
	 * @brief Build the data message of one raw exchange.
	 *
	 * @param tx      The command, @p tx_len bytes, at least 1.
	 * @param tx_len  Its length.
	 * @param msg     Where the data message payload goes.
	 * @param cap     Bytes available at @p msg.
	 * @param msg_len Out: its length.
	 *
	 * @retval 0 on success.
	 * @retval -EMSGSIZE if it does not fit @p cap.
	 */
	int (*xchg_wrap)(const uint8_t *tx, size_t tx_len, uint8_t *msg, size_t cap,
			 size_t *msg_len);

	/**
	 * @brief Read the data message that answered a raw exchange.
	 *
	 * @param msg    The data message payload.
	 * @param len    Its length.
	 * @param rx     Where the answer goes.
	 * @param rx_cap Bytes available at @p rx.
	 * @param rx_len Out: bytes of the answer, on success.
	 *
	 * @retval 0 on success.
	 * @retval -EMSGSIZE if the answer does not fit @p rx_cap.
	 * @retval -ETIMEDOUT, -EBADMSG, -EPROTO as the controller reported them
	 *         (stack.h meanings).
	 * @retval -EIO if the message is not one the interface defines.
	 */
	int (*xchg_unwrap)(const uint8_t *msg, size_t len, uint8_t *rx, size_t rx_cap,
			   size_t *rx_len);

	/**
	 * @brief Build the data message of vendor primitive @p op.
	 *
	 * @retval 0 on success, with @p msg_len set.
	 * @retval -ENOTSUP if @p op is not a primitive of the interface.
	 * @retval -EINVAL if @p in is not what the primitive takes.
	 * @retval -EMSGSIZE if it does not fit @p cap.
	 */
	int (*op_wrap)(uint32_t op, const uint8_t *in, size_t in_len, uint8_t *msg, size_t cap,
		       size_t *msg_len);

	/**
	 * @brief Read the data message that answered primitive @p op.
	 *
	 * @retval 0 on success, with @p out_len set.
	 * @retval -EACCES if the controller refused the primitive.
	 * @retval -EMSGSIZE if the answer does not fit @p out_cap.
	 * @retval -ETIMEDOUT, -EBADMSG, -EPROTO as the controller reported them.
	 * @retval -EIO if the message is not one the interface defines.
	 */
	int (*op_unwrap)(uint32_t op, const uint8_t *msg, size_t len, uint8_t *out, size_t out_cap,
			 size_t *out_len);
};

/**
 * @brief The defaults a chip gives three Listen B parameters whose default
 * NCI 2.0 Table 35 leaves to the controller ("NFCC decides", or an NFCID0 it
 * generates), as the chip's document states them. The backend writes them
 * back where a listen start does not state the parameter, so that nothing of
 * an earlier card is presented (nci_backend.h, Listen). The other Listen B
 * parameters have a default in NCI 2.0 itself (LB_APPLICATION_DATA 00000000h,
 * LB_BIT_RATE 106 kbit/s), and only the ISO-DEP bit of LB_SENSB_INFO is the
 * host's.
 */
struct nfcs_nci_listen_b_defaults {
	/** LB_NFCID0. */
	uint8_t nfcid0[4];
	/** LB_SFGI. */
	uint8_t sfgi;
	/** LB_FWI_ADC_FO; only the host's bits are written (NCI 2.0 Table 37). */
	uint8_t fwi_adc_fo;
};

/**
 * @brief One vendor RF interface of a controller: an RF Protocol and an RF
 * Interface of the ranges NCI 2.0 Tables 133 and 134 leave to proprietary
 * use (0x80 to 0xFE), mapped to each other in Poll Mode, and its payloads.
 */
struct nfcs_nci_vendor_intf {
	/** RF Protocol, 0x80 to 0xFE. NCI 2.0 Table 133. */
	uint8_t protocol;
	/** RF Interface, 0x80 to 0xFE. NCI 2.0 Table 134. */
	uint8_t intf;
	/**
	 * Bytes xchg_wrap() adds to a command: a command may be the
	 * activation's Max Data Packet Payload Size less these.
	 */
	uint8_t xchg_overhead;
	/** How its payloads are built and read. */
	const struct nfcs_nci_vendor_ops *ops;
};

/**
 * How long a controller takes and how it stores its configuration, as its
 * documents give it or as chosen for it. Constant; one per chip part. The
 * core reads it; the NCI backend (nci_backend.h) reads the fields marked
 * "Backend" and the core does not.
 */
struct nfcs_nci_chip_desc {
	/**
	 * Microseconds from the return of hard_reset() until the controller
	 * takes host traffic. The core sends nothing before. 0 for none.
	 */
	uint32_t boot_time_us;
	/**
	 * Longest wait, in milliseconds, for a response or for CORE_RESET_NTF.
	 * NCI 2.0 gives none (section 3.2.1); a controller that exceeds it has
	 * not answered.
	 */
	uint32_t rsp_timeout_ms;
	/**
	 * Longest wait, in milliseconds, for CORE_SET_CONFIG_RSP when
	 * @p config_nonvolatile is set. Unused otherwise.
	 */
	uint32_t config_rsp_timeout_ms;
	/**
	 * Longest wait, in milliseconds, for a credit on the Static RF
	 * Connection, each time nfcs_nci_data_send() has none left. NCI 2.0
	 * gives none (section 4.4.4); a controller that exceeds it has not
	 * answered.
	 */
	uint32_t credit_timeout_ms;
	/** How many times a packet the transport refused is sent again. */
	uint8_t write_retries;
	/** Milliseconds between a refused packet and its next sending. */
	uint32_t write_retry_delay_ms;
	/**
	 * Every CORE_SET_CONFIG_CMD writes non-volatile memory: the core logs
	 * each at warning level and waits @p config_rsp_timeout_ms for its
	 * response. Backend too: after writing listen parameters it resets and
	 * initialises the controller once more, so that they take effect.
	 */
	bool config_nonvolatile;
	/**
	 * Backend. Remote NFC Endpoints the controller reports at most after one
	 * NFC-A poll: its PA_DEVICES_LIMIT as it leaves it (NCI 2.0 Table 24 leaves
	 * the default to the controller). 1 or more.
	 */
	uint8_t poll_devices_max;
	/**
	 * Backend. The octet of RF_ISO_DEP_NAK_PRESENCE_NTF that says the card
	 * answered the R(NAK): STATUS_OK, 0x00, in NCI 2.0 section 8.3.2.5. Every
	 * other value says it did not.
	 */
	uint8_t nak_presence_ok;
	/**
	 * Backend. The least time, in milliseconds, between the response to an
	 * RF_DEACTIVATE_CMD and the next RF_DISCOVER_CMD: a discovery started sooner
	 * may not poll. A rule of the chip, not of NCI 2.0, which gives none; the
	 * chip part states its document. 0 for a controller without such a rule.
	 */
	uint32_t rf_discover_floor_ms;
	/**
	 * Backend. One discovery period in ms: the controller's TOTAL_DURATION
	 * (NCI 2.0 section 7.1) as it leaves it. A target in the field is found
	 * again at least once in each period.
	 */
	uint32_t discovery_period_ms;
	/**
	 * Backend. Vendor RF interfaces of the controller, NULL for none
	 * (struct nfcs_nci_vendor_intf); at most NFCS_NCI_VENDOR_INTF_MAX are
	 * used. Each is mapped only when CORE_INIT_RSP lists its interface.
	 */
	const struct nfcs_nci_vendor_intf *vendor_intfs;
	/** Backend. Entries at @p vendor_intfs. */
	uint8_t vendor_intf_count;
	/**
	 * Backend. The chip's own defaults of the Listen B parameters whose
	 * default NCI 2.0 leaves to the controller (struct
	 * nfcs_nci_listen_b_defaults), NULL for none: then the controller keeps
	 * what it holds of them when a listen start does not state them.
	 */
	const struct nfcs_nci_listen_b_defaults *listen_b_defaults;
};

/**
 * @brief The interface a chip part implements: its device API.
 *
 * Every function is called by the core only, from the owner thread, inside
 * an upward call of this header (nfcs_nci_instance_init() for ready()). None
 * may be called from an interrupt. Each moves at most one packet and blocks
 * only for its own bus transfer, except as stated.
 */
struct nfcs_nci_chip_api {
	/**
	 * @brief Check that the transport can be used: its bus controller and
	 * pins are ready.
	 *
	 * @param dev The controller.
	 *
	 * @retval 0 if it can.
	 * @retval -ENODEV if it cannot.
	 */
	int (*ready)(const struct device *dev);

	/**
	 * @brief Tell whether the controller asks the host to read a packet.
	 *
	 * The controller's out-of-band request (NCI 2.0 sections 12.2, 12.3.1):
	 * for a chip with a request line, its level. Does not touch the bus.
	 *
	 * @param dev The controller.
	 *
	 * @retval 1 if a packet waits.
	 * @retval 0 if none does.
	 * @retval -EIO if the request could not be read.
	 */
	int (*pending)(const struct device *dev);

	/**
	 * @brief Write one whole packet.
	 *
	 * The core calls it only after pending() returned 0.
	 *
	 * @param dev The controller.
	 * @param pkt The packet, header included.
	 * @param len Its length, NFCS_NCI_HDR_LEN to NFCS_NCI_PKT_MAX.
	 *
	 * @retval 0 if the controller took the packet.
	 * @retval -EAGAIN if the controller refused it, not ready to receive:
	 *         the whole packet is to be sent again. The core reads first if
	 *         pending() then says a packet waits, then waits
	 *         write_retry_delay_ms and sends it again, at most write_retries
	 *         times; after that the call returns -EIO.
	 * @retval -EIO if the transfer failed otherwise.
	 */
	int (*write)(const struct device *dev, const uint8_t *pkt, size_t len);

	/**
	 * @brief Read one whole packet: the header, then the payload length it
	 * gives.
	 *
	 * The core calls it only after pending() returned 1.
	 *
	 * @param dev The controller.
	 * @param pkt Where the packet goes, NFCS_NCI_PKT_MAX bytes.
	 * @param len Out: bytes read, NFCS_NCI_HDR_LEN plus the payload length.
	 *
	 * @retval 0 on success.
	 * @retval -EIO if the transfer failed. The controller may still hold the
	 *         rest of the packet.
	 */
	int (*read)(const struct device *dev, uint8_t *pkt, size_t *len);

	/**
	 * @brief Reset the controller by hardware and let it start.
	 *
	 * Called first by nfcs_nci_init(). Returns when the controller has been
	 * released from reset; the core then waits boot_time_us before any
	 * traffic. May busy-wait for the reset pulse the chip needs; must not
	 * block longer.
	 *
	 * @param dev The controller.
	 *
	 * @retval 0 on success.
	 * @retval -EBUSY if the device is suspended.
	 * @retval -EIO if a pin could not be driven.
	 */
	int (*hard_reset)(const struct device *dev);

	/**
	 * @brief Run the chip's own initialisation steps. Optional (NULL: none).
	 *
	 * Called by nfcs_nci_init() after a successful CORE_INIT_RSP, with what
	 * the controller reported. While it runs, nfcs_nci_cmd() accepts calls
	 * although the controller does not yet count as initialised; no other
	 * upward call may be made. Every command it sends is bounded as
	 * nfcs_nci_cmd() states; it waits for nothing else.
	 *
	 * @param dev  The controller.
	 * @param info What CORE_RESET_NTF and CORE_INIT_RSP reported.
	 * @param pass 0 the first time; 1 after it returned
	 *             NFCS_NCI_VENDOR_INIT_AGAIN and the core ran CORE_RESET_CMD
	 *             and CORE_INIT_CMD again.
	 *
	 * @retval 0 when the chip is ready.
	 * @retval NFCS_NCI_VENDOR_INIT_AGAIN, on pass 0 only, when it wrote
	 *         configuration that takes effect at the next reset and
	 *         initialisation. On pass 1 the core takes it as -EIO.
	 * @retval -ECANCELED, -EBUSY or -EIO as nfcs_nci_cmd() returned them, or
	 *         -EIO when the chip did not report or answer as its documents
	 *         say. nfcs_nci_init() returns the code; any other negative code
	 *         becomes -EIO.
	 */
	int (*vendor_init)(const struct device *dev, const struct nfcs_nci_info *info,
			   unsigned int pass);

	/**
	 * @brief See every notification. Optional (NULL: none).
	 *
	 * Called once for each notification when its last segment is in, before
	 * the core acts on it, proprietary groups and the controller's own
	 * layouts of standard ones included. Observes only: it may log, it may
	 * not change the message, call this header or touch the bus. The core
	 * then handles and returns the notification as if no hook were set.
	 *
	 * @param dev     The controller.
	 * @param gid     Group Identifier.
	 * @param oid     Opcode Identifier.
	 * @param payload The notification payload, segments joined.
	 * @param len     Its length.
	 */
	void (*ntf_hook)(const struct device *dev, uint8_t gid, uint8_t oid, const uint8_t *payload,
			 size_t len);

	/**
	 * @brief Follow the state of the session. Optional (NULL: none).
	 *
	 * Called through nfcs_nci_session_state() with an initialised
	 * controller, once for each change of the session's state, the first
	 * call of a session included: a chip part may take that first call as
	 * the opening of the session, which nfcs_nci_session_end() closes. It
	 * sets the chip's power mode for the state. Its commands are bounded
	 * as nfcs_nci_cmd() states; it waits for nothing else. The user
	 * ignores a failure beyond a debug line, so a refused mode leaves the
	 * session running.
	 *
	 * @param dev   The controller, initialised.
	 * @param state The state the session entered.
	 *
	 * @retval 0 on success.
	 * @retval -ECANCELED, -EBUSY or -EIO as nfcs_nci_cmd() returned them, or
	 *         -EIO when the chip refused.
	 * @retval -EINVAL if @p state is none of the values above.
	 */
	int (*session_state)(const struct device *dev, enum nfcs_nci_session_state state);

	/**
	 * @brief Leave the session's power behaviour. Optional (NULL: none).
	 *
	 * Called through nfcs_nci_session_end() when a session ends, before
	 * its user gives back the device's runtime PM reference, whether the
	 * controller is initialised or not (nfcs_nci_ready() tells): a chip
	 * part that keeps a mark of the session open clears it here on every
	 * path, a start that failed included. A chip that is kept from a
	 * power-saving mode while a session runs is given that mode back here
	 * when the controller is initialised, for the time the device stays
	 * powered after the put: no runtime PM on the device, or another
	 * reference held. Its commands are bounded as nfcs_nci_cmd() states; it
	 * waits for nothing else.
	 *
	 * @param dev The controller.
	 *
	 * @retval 0 on success.
	 * @retval -ECANCELED, -EBUSY or -EIO as nfcs_nci_cmd() returned them, or
	 *         -EIO when the chip refused.
	 */
	int (*session_end)(const struct device *dev);
};

/**
 * The core's constant part of an instance: the first member of the chip
 * part's device config struct.
 */
struct nfcs_nci_config {
	/** What the controller supports and its bounds. */
	const struct nfcs_nci_chip_desc *desc;
};

/**
 * The core's state of an instance: the first member of the chip part's
 * device data struct. The members are the core's own; a chip part only
 * provides the storage and never reads or writes them. The implementation
 * may change them without changing this interface.
 */
struct nfcs_nci_data {
	/** Given by nfcs_nci_rx_signal() and nfcs_nci_abort(); the owner waits on it. */
	struct k_sem wake;
	/** Abort requested; power lost. Set from any context. */
	atomic_t flags;
	/** Not initialised, initialising, or initialised. */
	uint8_t state;
	/** The controller sent a CORE_RESET_NTF that no reset of the core asked for. */
	bool chip_reset;
	/** nfcs_nci_init() is inside vendor_init(): nfcs_nci_cmd() is accepted. */
	bool in_vendor_init;
	/** nfcs_nci_init() is in its reset or initialisation step: other messages are dropped. */
	bool init_filter;
	/** A command waits for its response. */
	bool want_rsp;
	/** Group and opcode of that command. */
	uint8_t want_gid;
	/** See @p want_gid. */
	uint8_t want_oid;
	/** Its whole response is in @p ring. */
	bool rsp_ready;
	/** nfcs_nci_init() waits for CORE_RESET_NTF. */
	bool want_reset_ntf;
	/** That notification is in @p ring. */
	bool reset_ntf_ready;
	/** A response is owed (see Owed response above). */
	bool rsp_owed;
	/** Group and opcode of the command whose response is owed. */
	uint8_t owed_gid;
	/** See @p owed_gid. */
	uint8_t owed_oid;
	/** Max Control Packet Payload Size of the last CORE_INIT_RSP; 0 before. */
	uint8_t max_ctrl_payload;
	/** The Static RF Connection is open. */
	bool conn_open;
	/** Its Max Data Packet Payload Size. */
	uint8_t conn_max_payload;
	/** Its credits; 0xFF for no flow control (NCI 2.0 Table 15). */
	uint8_t conn_credits;
	/** Packets of a dropped message still come, per stream (control, data). */
	bool discard[2];
	/** First header octet of that message, Packet Boundary Flag clear. */
	uint8_t discard_b0[2];
	/** Its Opcode Identifier, for a control message. */
	uint8_t discard_oid[2];
	/** One or more dropped messages wait to be reported by nfcs_nci_wait_msg(). */
	bool drop_pending;
	/** Packets of the first of them are still being discarded and counted. */
	bool drop_counting;
	/** Message Type of the first of them. */
	uint8_t drop_mt;
	/** Its Group Identifier. */
	uint8_t drop_gid;
	/** Its Opcode Identifier. */
	uint8_t drop_oid;
	/** Payload bytes of it that were seen. */
	size_t drop_len;
	/** Bytes in use in @p ring, from its start. */
	size_t ring_used;
	/** One packet as read, before it goes into @p ring. */
	uint8_t pkt[NFCS_NCI_PKT_MAX];
	/** One packet as it is sent. */
	uint8_t tx[NFCS_NCI_PKT_MAX];
	/** Received messages not yet taken, in the order their first packet came. */
	uint8_t ring[CONFIG_NFC_STACK_NCI_RX_BUF_SIZE];
};

/**
 * @brief Prepare an instance. Called by the chip part's device init.
 *
 * Sets the core's state to not initialised and checks the transport with
 * ready(). Touches no bus. Thread, once, before any other call of this
 * header for @p dev. Does not block.
 *
 * @param dev The controller.
 *
 * @retval 0 on success.
 * @retval -ENODEV if ready() said the transport cannot be used.
 */
int nfcs_nci_instance_init(const struct device *dev);

/**
 * @brief Wake the owner: the controller asks for a read.
 *
 * Called by the chip part when the controller's request becomes active.
 * Any context, including an interrupt. Does not block. Touches no bus: the
 * owner reads, inside its call.
 *
 * @param dev The controller.
 */
void nfcs_nci_rx_signal(const struct device *dev);

/**
 * @brief Report that the controller lost its state: it was powered down.
 *
 * Called by the chip part's power management when it suspends the device.
 * Afterwards every upward call but nfcs_nci_init(), nfcs_nci_abort() and
 * nfcs_nci_abort_clear() returns -EBUSY until nfcs_nci_init() succeeds. Any thread; the owner must
 * not be inside a call for @p dev. Does not block.
 *
 * @param dev The controller.
 */
void nfcs_nci_power_lost(const struct device *dev);

/**
 * @brief Reset the controller and run NCI reset and initialisation.
 *
 * In this order:
 * 1. Empties the receive ring and forgets credits, the Static RF Connection
 *    and any response still owed.
 * 2. hard_reset(), then waits boot_time_us.
 * 3. Reads and drops whatever the controller offers before the first
 *    command, without waiting for more: at most NFCS_NCI_DRAIN_PKTS_MAX
 *    packets.
 * 4. CORE_RESET_CMD with Reset Type 0x00 (@p keep_config) or 0x01, its
 *    response, then CORE_RESET_NTF. Other messages in between are dropped
 *    (NCI 2.0 section 4.1). A controller that holds the response back until
 *    earlier packets are read is served: the core reads while it waits.
 * 5. CORE_INIT_CMD with Feature Enable 0x0000 (NCI 2.0 Table 9) and its
 *    response.
 * 6. vendor_init() with pass 0, if the chip part has one. If it returns
 *    NFCS_NCI_VENDOR_INIT_AGAIN, steps 4 and 5 again, then vendor_init() with
 *    pass 1.
 *
 * Bound: each response and CORE_RESET_NTF is awaited at most rsp_timeout_ms,
 * so steps 2 to 5 take at most boot_time_us and 3 waits of rsp_timeout_ms;
 * step 6 adds the bound of each command vendor_init() sends (nfcs_nci_cmd())
 * and, when it asks for a second pass, 3 more waits and those of its
 * commands again. A refused write adds at most write_retries waits of
 * write_retry_delay_ms. Each wait ends at most its time rounded up to whole
 * system ticks, plus two ticks, after it starts, or at most one packet read
 * later when the controller keeps offering packets during it; each read before
 * a write reads at most NFCS_NCI_DRAIN_PKTS_MAX packets. The call returns
 * within the sum of its waits plus the time of its bus transfers, at any tick
 * rate. Every wait ends early on nfcs_nci_abort().
 *
 * @param dev         The controller. Must be resumed.
 * @param keep_config Ask the controller to keep its NCI RF configuration
 *                    (Reset Type 0x00); whether it did is in @p info.
 * @param info        Filled with what the controller reported, on success
 *                    only.
 *
 * @retval 0 on success. The controller is initialised; the Static RF
 *         Connection is closed.
 * @retval -EINVAL if @p info is NULL.
 * @retval -EBUSY if the device is suspended (hard_reset() said so), or
 *         vendor_init() met a full receive ring.
 * @retval -ECANCELED if nfcs_nci_abort() was called and not cleared.
 * @retval -ENOTSUP if CORE_RESET_NTF reports an NCI major version other
 *         than 2 (NCI 2.0 section 4.1). An NCI 1.x controller sends no
 *         CORE_RESET_NTF (its version is in CORE_RESET_RSP): it fails with
 *         -EIO, no CORE_RESET_NTF within the bound.
 * @retval -EIO if the controller did not answer within a bound above; on a
 *         transport error; a write still refused after the resends; a status
 *         other than STATUS_OK in CORE_RESET_RSP or CORE_INIT_RSP; a
 *         CORE_RESET_NTF whose Reset Trigger is not 0x02 (read first, before
 *         any other field), whose Configuration Status does not fit the Reset
 *         Type (NCI 2.0 section 4.1), or that is shorter than its own
 *         Manufacturer Specific Information Length says; a CORE_INIT_RSP
 *         shorter than its fields or interface list, or with a Max Control
 *         Packet Payload Size outside 32 to 255 (NCI 2.0 Table 8); the
 *         controller kept its request active for more than
 *         NFCS_NCI_DRAIN_PKTS_MAX packets in a row; or vendor_init() failed,
 *         or asked for a third pass.
 */
int nfcs_nci_init(const struct device *dev, bool keep_config, struct nfcs_nci_info *info);

/**
 * @brief Tell whether the controller is initialised and still as that left it.
 *
 * True after nfcs_nci_init() succeeded, until the chip part reports
 * nfcs_nci_power_lost() or the controller reports a reset of its own (see
 * State above). For the user that wants to skip a reset and initialisation of
 * a controller that stayed powered. Any thread. Does not block, touches no bus.
 *
 * @param dev The controller.
 *
 * @return true if every upward call but nfcs_nci_init() would be served,
 *         false if it would return -EBUSY or -EIO.
 */
bool nfcs_nci_ready(const struct device *dev);

/**
 * @brief Tell the chip part the state of the session: its session_state().
 *
 * For the user of the controller (the NCI backend), once for each change of
 * the session's state, so that the chip part sets its power mode for it.
 * Returns 0 without a call when the chip part has no session_state(). Thread,
 * the owner. Bound: that of each command session_state() sends
 * (nfcs_nci_cmd()).
 *
 * @param dev   The controller.
 * @param state The state the session entered.
 *
 * @retval 0 on success, or when the chip part has no session_state().
 * @retval -EBUSY if the controller is not initialised; the chip part was not
 *         called.
 * @retval -ECANCELED or -EIO as session_state() returned them; any other
 *         negative code becomes -EIO.
 */
int nfcs_nci_session_state(const struct device *dev, enum nfcs_nci_session_state state);

/**
 * @brief End a session on the controller: the chip part's session_end().
 *
 * For the user of the controller (the NCI backend) when its session ends,
 * before it gives back its runtime PM reference: at stop, and after a start
 * that failed. Calls session_end() whether or not the controller is
 * initialised (the hook asks nfcs_nci_ready() before it sends anything), and
 * does nothing and returns 0 when the chip part has none. Thread, the owner.
 * Bound: that of each command session_end() sends (nfcs_nci_cmd()).
 *
 * @param dev The controller.
 *
 * @retval 0 on success, or when there was nothing to do.
 * @retval -ECANCELED, -EBUSY or -EIO as session_end() returned them; any
 *         other negative code becomes -EIO.
 */
int nfcs_nci_session_end(const struct device *dev);

/**
 * @brief Send one command and wait for its response.
 *
 * First takes any response still owed to an earlier command that ended
 * without it (NCI 2.0 section 3.2.1 forbids a new command before it), then
 * sends the command, in segments of the controller's Max Control Packet
 * Payload Size if it is longer (NCI 2.0 section 3.5), then waits for a
 * response with the same GID and OID and joins its segments. A response with
 * another GID or OID is dropped and the wait goes on (NCI 2.0 section 3.2.2).
 * Notifications and data messages that arrive meanwhile stay in the receive
 * ring for nfcs_nci_wait_msg().
 *
 * The response is returned as the controller sent it, Status octet
 * included: the call does not judge the Status.
 *
 * Reset and initialisation belong to nfcs_nci_init(); this call refuses
 * CORE_RESET_CMD and CORE_INIT_CMD. It may also be called by a chip part's
 * vendor_init() during nfcs_nci_init().
 *
 * Bound: the owed response, if any, is awaited as long as its command's
 * response; the response at most rsp_timeout_ms, or config_rsp_timeout_ms
 * for CORE_SET_CONFIG_CMD when config_nonvolatile is set; a refused write
 * adds at most write_retries waits of write_retry_delay_ms. Each wait ends
 * at most its time rounded up to whole system ticks, plus two ticks, after it
 * starts, or at most one packet read later when the controller keeps offering
 * packets during it; each read before a write reads at most
 * NFCS_NCI_DRAIN_PKTS_MAX packets. Every wait ends early on nfcs_nci_abort().
 *
 * @param dev      The controller.
 * @param gid     Group Identifier, 0 to 15. NCI 2.0 section 3.4.2.
 * @param oid      Opcode Identifier, 0 to 63. NCI 2.0 section 3.4.2.
 * @param payload  Command payload; may be NULL if @p len is 0.
 * @param len      Payload length, 0 to NFCS_NCI_CTRL_PAYLOAD_MAX.
 * @param rsp      Where the response payload goes.
 * @param rsp_cap  Bytes available at @p rsp.
 * @param rsp_len  Out: bytes of the response payload, on success only.
 *
 * @retval 0 if the response arrived; it is at @p rsp.
 * @retval -EINVAL if @p gid or @p oid is out of range, @p len is above
 *         NFCS_NCI_CTRL_PAYLOAD_MAX, @p payload is NULL with a length,
 *         @p rsp or @p rsp_len is NULL, or the command is CORE_RESET_CMD or
 *         CORE_INIT_CMD. Nothing was sent.
 * @retval -EBUSY if the controller is not initialised (and the call does not
 *         come from vendor_init()), or the receive ring is full of complete
 *         messages while the controller has more to send: the core may not
 *         write then, nor read more. Take messages with nfcs_nci_wait_msg()
 *         until it returns -EAGAIN. If the command had been sent, its
 *         response is owed.
 * @retval -EMSGSIZE if the response does not fit @p rsp_cap. It was read
 *         and dropped.
 * @retval -ECANCELED if nfcs_nci_abort() was called and not cleared. If the
 *         command had been sent, its response stays owed.
 * @retval -EIO if no response, or no owed response, came within its bound
 *         (it stays owed); on a transport error, a write still refused after
 *         the resends, a CORE_RESET_NTF the controller sent on its own now
 *         or earlier, or a controller that kept its request active for more
 *         than NFCS_NCI_DRAIN_PKTS_MAX packets in a row before a write. A
 *         command cut off mid-segment leaves the controller in an unknown
 *         state. In every case call nfcs_nci_init().
 */
int nfcs_nci_cmd(const struct device *dev, uint8_t gid, uint8_t oid, const uint8_t *payload,
		 size_t len, uint8_t *rsp, size_t rsp_cap, size_t *rsp_len);

/** One notification or data message, as nfcs_nci_wait_msg() returns it. */
struct nfcs_nci_msg {
	/** Out: NFCS_NCI_MT_NTF or NFCS_NCI_MT_DATA. */
	uint8_t mt;
	/** Out: Group Identifier of a notification; 0 for a data message. */
	uint8_t gid;
	/** Out: Opcode Identifier of a notification; 0 for a data message. */
	uint8_t oid;
	/** In: where the payload goes, its segments joined. */
	uint8_t *payload;
	/** In: bytes available at @p payload. */
	size_t cap;
	/**
	 * Out: bytes of the payload. After -EMSGSIZE: the bytes of the
	 * dropped message that were seen (of the first one, when the report
	 * covers more than one).
	 */
	size_t len;
};

/**
 * @brief Wait for the next notification or data message.
 *
 * Returns the oldest complete message in the receive ring, or reads the
 * controller until one is complete. A data message is always on the Static
 * RF Connection: data packets on it while it is closed, and on any other
 * Conn ID, are dropped (NCI 2.0 section 3.6). A data packet's credits are
 * counted when it is read (NCI 2.0 section 4.4.4). Works also after the
 * controller reset itself, so that its CORE_RESET_NTF can be taken.
 *
 * With K_NO_WAIT the call is a poll: it does not wait, reads what the
 * controller already offers, at most NFCS_NCI_DRAIN_PKTS_MAX packets (a full
 * ring ends the read early, not the call), then returns the oldest complete
 * message, or -EAGAIN. With any other timeout it waits, and a wait during
 * which the controller keeps offering packets ends at most one packet read
 * after the timeout.
 *
 * @param dev     The controller.
 * @param msg     The message; @p payload and @p cap in, the rest out.
 * @param timeout How long to wait for a complete message; K_NO_WAIT to poll.
 *
 * @retval 0 if a message is at @p msg.
 * @retval -EINVAL if @p msg is NULL, or its @p payload is NULL with a
 *         capacity.
 * @retval -EBUSY if the controller is not initialised (see State above).
 * @retval -EAGAIN if no message was complete within @p timeout, which a
 *         stream of packets the core keeps nothing of does not extend beyond
 *         one more packet read. Segments of an incomplete message stay in the
 *         receive ring.
 * @retval -EMSGSIZE if the next message is longer than @p cap, or than the
 *         receive ring can hold whole, or was dropped to make room in a
 *         ring full of incomplete messages; one such report covers one or
 *         more messages dropped since the last call. It is gone; @p len
 *         gives the bytes of it that were seen.
 * @retval -ECANCELED if nfcs_nci_abort() was called and not cleared.
 * @retval -EIO on a transport error, or if the controller kept its request
 *         active for more than NFCS_NCI_DRAIN_PKTS_MAX packets in a row.
 */
int nfcs_nci_wait_msg(const struct device *dev, struct nfcs_nci_msg *msg, k_timeout_t timeout);

/**
 * @brief Send one data message on the Static RF Connection.
 *
 * Splits the payload into segments of the connection's Max Data Packet
 * Payload Size (NCI 2.0 section 3.5) and sends each when a credit is free,
 * waiting for credits as needed; with an Initial Number of Credits of 0xFF
 * there is no flow control and no wait (NCI 2.0 Table 15, section 4.4.4).
 * Messages that arrive meanwhile stay in the receive ring.
 *
 * Bound: each wait for a credit lasts at most credit_timeout_ms; a refused
 * write adds at most write_retries waits of write_retry_delay_ms. Each wait
 * ends at most its time rounded up to whole system ticks, plus two ticks,
 * after it starts, or at most one packet read later when the controller keeps
 * offering packets during it; each read before a write reads at most
 * NFCS_NCI_DRAIN_PKTS_MAX packets. Every wait ends early on nfcs_nci_abort().
 *
 * @param dev     The controller.
 * @param payload Data message payload; may be NULL if @p len is 0.
 * @param len     Payload length; 0 sends an empty data message.
 *
 * @retval 0 if every segment was handed to the controller.
 * @retval -EINVAL if @p payload is NULL with a length.
 * @retval -EBUSY if the controller is not initialised, or the receive ring
 *         is full of complete messages while the controller has more to send
 *         (see nfcs_nci_cmd()).
 * @retval -ENOTCONN if the Static RF Connection is closed, or was closed by
 *         RF_DEACTIVATE_NTF during the call.
 * @retval -ECANCELED if nfcs_nci_abort() was called and not cleared.
 * @retval -EIO if a credit did not come back within credit_timeout_ms; on a
 *         transport error, a write still refused after the resends, a
 *         CORE_RESET_NTF the controller sent on its own now or earlier, or a
 *         controller that kept its request active for more than
 *         NFCS_NCI_DRAIN_PKTS_MAX packets in a row before a write.
 *
 * After -ECANCELED or -EIO some segments may have been sent and the rest
 * not: the controller holds part of a message. Deactivate the RF interface
 * or call nfcs_nci_init() before the next data message.
 */
int nfcs_nci_data_send(const struct device *dev, const uint8_t *payload, size_t len);

/**
 * @brief Make a blocked call return -ECANCELED, and every later blocking
 * call too, until nfcs_nci_abort_clear().
 *
 * Touches no bus. Any context, including an interrupt. Does not block.
 *
 * @param dev The controller.
 */
void nfcs_nci_abort(const struct device *dev);

/**
 * @brief Clear an abort. Owner thread only. Does not block.
 *
 * A response owed to a command the abort cut off stays owed (see
 * nfcs_nci_cmd()).
 *
 * @param dev The controller.
 */
void nfcs_nci_abort_clear(const struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_NCI_H_ */
