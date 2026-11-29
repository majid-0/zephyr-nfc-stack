/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.1, 7, 11.1.2.1, Table 2;
 *          NXP UM11495 Rev 1.8 sections 5.2 (Table 8), 5.4.1 (Table 15), 5.4.4 (Table 18),
 *          6.2, 7.1.1, 7.1.3-7.1.7, 7.1.9, 7.1.10 (Table 60), 8.1, 13.2.1, Tables 35, 47, 49-51,
 *          55-58, 99 (sections 10.4.1, 10.5.1.1, 10.6.2, 11.2.1); NFC Forum NCI 2.0 section 6.2,
 *          Tables 49, 133, 134
 */

/**
 * @file
 * @brief Chip part of the PN7160 and PN7161 NFC controllers: version read and
 *        the TAG-CMD vendor interface.
 *
 * The PN7160 and PN7161 NFC controllers: what the chip part adds to the
 * stack's shared NCI 2.0 core.
 *
 * The chip is driven through the NCI core, which every NCI controller shares;
 * this header holds only what is the chip's own. The chip part provides the
 * core's chip interface: the I2C and SPI transports, the IRQ, VEN and
 * DWL_REQ pins, the chip's own initialisation steps (the proprietary
 * activation, the clock and supply configuration), and a description of
 * what the chip supports.
 *
 * Power. The device implements Zephyr device power management. Suspend
 * drives VEN low: the chip is in Hard Power Down, its lowest-power state
 * (data sheet section 11.1.2.1), and loses all state; the core then counts it
 * as not initialised. Resume drives nothing; the chip stays in Hard Power
 * Down until the core initialises it again. At boot VEN is also held low.
 *
 * Bus. One devicetree compatible, nxp,pn7160, on an I2C or an SPI bus; the
 * part number fixes which (data sheet section 7, Table 2). The SPI transport
 * has run only against the emulated chip, not on a PN7160.
 *
 * Card emulation. To the host the chip emulates ISO-DEP cards only, on
 * NFC-A and NFC-B (UM11495 section 8.1), and only through the ISO-DEP RF
 * Interface (section 8.1.1: the Frame RF Interface is not supported in
 * listen). The TAG-CMD interface below is a reader/writer interface
 * (section 7.1): it is mapped in Poll Mode only, and nothing can be
 * emulated through it. The stack's NCI backend listens on NFC-A or NFC-B,
 * one at a time, as an ISO-DEP card on the ISO-DEP RF Interface.
 *
 * Low-power card detection. The chip's own detector (UM11495 section 10.4.1)
 * sends pulses of unmodulated RF field between two discoveries and starts a
 * technology detection only when the antenna's impedance changes; the time
 * between the pulses is TOTAL_DURATION. It is set up from the devicetree:
 * nxp,tag-detector, nxp,tag-detector-threshold, nxp,tag-detector-fallback-count,
 * nxp,techdet-after-lpcd, nxp,poll-profile and nxp,guard-time-nfca (section
 * 11.2.1, Table 99). A property left out is not touched; one that is declared
 * is read at initialisation and written only if it differs (an EEPROM cycle),
 * and the chip is then reset and initialised again. With
 * CONFIG_NFC_STACK_POLL_LPCD every node must declare nxp,tag-detector "on", and
 * the chip's Standby mode is on while the session discovers, so that the
 * controller sleeps in the pause of its own discovery loop (section 10.6.2);
 * without the option Standby stays off while discovering. The detector is off
 * with the EMVCo poll profile (section 10.5.1.1, Note), which the build
 * refuses to combine with it.
 *
 * Not done here, by design: firmware download (DWL_REQ is held inactive,
 * UM11495 section 13.2.1), the WKUP_REQ and CLK_REQ pins.
 *
 * The TAG-CMD RF Interface (CONFIG_NFC_STACK_PN7160_TAGCMD, off by default).
 * A proprietary RF interface of the chip (UM11495 sections 5.4.4, 7.1.3),
 * which UM11495 documents for MIFARE Classic and MIFARE Plus cards in
 * security levels 1 and 2 (section 7.1.1, Table 8). With the option on, the
 * chip part declares it to the stack's NCI backend as a vendor RF interface:
 * - Mapping: RF Protocol PN7160_TAGCMD_RF_PROTOCOL to RF Interface
 *   PN7160_TAGCMD_RF_INTF in Poll Mode (RF_DISCOVER_MAP_CMD, UM11495
 *   section 7.1.10, Table 60; NCI 2.0 section 6.2, Table 49), sent only when
 *   CORE_INIT_RSP lists the interface. Type 2 tags stay on the Frame RF
 *   Interface. A target the chip activates on it is reported with
 *   NFCS_PROTO_VENDOR; nfcs_target_vendor() gives the two values.
 * - Raw exchange, nfcs_rw_exchange(): the command goes out as XCHG_DATA_REQ,
 *   the request ID PN7160_TAGCMD_REQ_XCHG_DATA, then the command bytes as
 *   the data field (UM11495 section 7.1.4, Figure 43; Tables 49, 50). The
 *   answer is XCHG_DATA_RSP: the same ID, the data, and one status octet
 *   last (section 7.1.4, Tables 47, 51). The data field is returned whole,
 *   rx_last_bits 0: the chip carries a 4-bit answer in the low nibble of one
 *   data byte with the high nibble 0 and gives no bit count (Table 51), so it
 *   cannot be told from a byte. A status of 11h to 17h is an answer of n
 *   bits, n the status less 10h, in the one data byte: TAG-CMD has the data
 *   mapping of the Frame RF Interface (UM11495 section 7.1.4; NCI 2.0
 *   section 8.2.1.2 and Table 129), though UM11495 Table 47 calls the values
 *   RFU. It is returned as the STATUS_OK form of Table 51 is: that byte with
 *   the bits above n cleared, rx_len 1, rx_last_bits 0; a data field of
 *   another length is -EIO. Which of the two forms the chip sends has not
 *   been read on a chip. Status: PN7160_TAGCMD_STATUS_OK the data;
 *   PN7160_TAGCMD_STATUS_FAILED -EPROTO (the request was refused);
 *   PN7160_TAGCMD_STATUS_RF_TRANSMISSION -EBADMSG;
 *   PN7160_TAGCMD_STATUS_RF_PROTOCOL -EPROTO; PN7160_TAGCMD_STATUS_RF_TIMEOUT
 *   -ETIMEDOUT; any other value (RFU), another ID, or a message shorter than
 *   ID and status, -EIO. A command may be the activation's Max Data Packet
 *   Payload Size less the one ID byte (the target's max_xfer).
 * - One primitive, nfcs_rw_vendor() with op PN7160_TAGCMD_OP_AUTHENTICATE:
 *   the authenticate request of UM11495 section 7.1.9, which the chip
 *   carries out itself (Tables 55, 56). @p in is the request's parameters as
 *   UM11495 lays them out, struct pn7160_tagcmd_auth: 2 bytes (address, key
 *   selector) when the key selector's PN7160_TAGCMD_KEY_SEL_EMBEDDED bit is
 *   clear, 8 bytes (with the key) when it is set; any other length, or an
 *   RFU bit set, is -EINVAL. The bytes are passed on as they are. Nothing
 *   comes back (out_len 0). The answer's status (Tables 57, 58):
 *   PN7160_TAGCMD_STATUS_OK 0; PN7160_TAGCMD_STATUS_FAILED -EACCES (wrong
 *   key, or a time-out during the authentication); the RF codes, which
 *   Table 58 marks as not used, as for the raw exchange; anything else -EIO.
 *   Once it succeeded the chip ciphers the raw exchanges that follow itself
 *   (section 7.1.9); the stack sees plain bytes.
 * - One request at a time: the host waits for the answer to a request
 *   before the next (UM11495 section 7.1.5); the backend refuses to send
 *   while an answer is owed (rw.h, nfcs_rw_vendor()).
 * - Not offered: the sector select request (0x32, Table 49), which Type 2
 *   tags do without on the Frame RF Interface.
 * - Release with NFCS_RELEASE_SLEEP sends RF_DEACTIVATE_CMD (Sleep Mode)
 *   only; whether the chip sends a sleep frame to the card itself on this
 *   interface is not stated in UM11495 and not verified on a chip.
 */

#ifndef NFC_STACK_DRIVERS_PN7160_H_
#define NFC_STACK_DRIVERS_PN7160_H_

#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_drivers_pn7160 PN7160 and PN7161
 * @ingroup nfc_stack_drivers
 * @brief Chip part of the PN7160 and PN7161 on the stack's NCI core.
 * @{
 */

/** Model ID of a PN7160. Data sheet section 6.1. */
#define PN7160_MODEL_ID_PN7160 0x61U

/** Model ID of a PN7161. Data sheet section 6.1. */
#define PN7160_MODEL_ID_PN7161 0x71U

/** The chip's model and firmware, from its last initialisation. */
struct pn7160_version {
	/**
	 * Hardware version, byte 0 of the manufacturer specific information of
	 * CORE_RESET_NTF (UM11495 Table 35): the model ID,
	 * PN7160_MODEL_ID_PN7160 or PN7160_MODEL_ID_PN7161.
	 */
	uint8_t model_id;
	/**
	 * Firmware version, bytes 1 to 3 of that information: ROM code version,
	 * FLASH major version, FLASH minor version (UM11495 Table 35). The data
	 * sheet writes it as fw[0].fw[1].fw[2] in hexadecimal, for example
	 * 12.50.05 (section 6.1).
	 */
	uint8_t fw[3];
};

/**
 * @brief The model and firmware the chip reported when it was last
 * initialised.
 *
 * Thread. Does not block. Touches no bus.
 *
 * @param dev Chip device.
 * @param ver Filled on success only.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p ver is NULL.
 * @retval -EBUSY if the chip was not initialised since boot and since the
 *         last suspend.
 */
int pn7160_version_get(const struct device *dev, struct pn7160_version *ver);

/**
 * RF Protocol value the TAG-CMD interface is mapped from: the first
 * proprietary RF Protocol of the chip, 0x80 (UM11495 section 5.4.1, Table
 * 15; NCI 2.0 Table 133, proprietary range), the one UM11495 Table 60 maps
 * to TAG-CMD. nfcs_vendor_params.protocol of such a target.
 */
#define PN7160_TAGCMD_RF_PROTOCOL 0x80U

/**
 * RF Interface value of TAG-CMD, 0x80. UM11495 section 5.4.4, Table 18; NCI
 * 2.0 Table 134, proprietary range. nfcs_vendor_params.intf of such a target.
 */
#define PN7160_TAGCMD_RF_INTF 0x80U

/** REQ and RSP ID of XCHG_DATA, the raw exchange. UM11495 Tables 49, 50, 51. */
#define PN7160_TAGCMD_REQ_XCHG_DATA 0x10U

/**
 * Vendor primitive number of the authenticate request, for nfcs_rw_vendor():
 * its REQ and RSP ID, 0x40. UM11495 section 7.1.9, Tables 49, 55, 57.
 */
#define PN7160_TAGCMD_OP_AUTHENTICATE 0x40U

/** Key selector bit b7: key A (0) or key B (1). UM11495 Table 56. */
#define PN7160_TAGCMD_KEY_SEL_KEY_B BIT(7)

/** Key selector bits b6 and b5: RFU, 0. UM11495 Table 56. */
#define PN7160_TAGCMD_KEY_SEL_RFU_MASK 0x60U

/**
 * Key selector bit b4: 1, the key is embedded in the request (its third
 * parameter); 0, the chip uses a pre-loaded key. UM11495 Table 56.
 */
#define PN7160_TAGCMD_KEY_SEL_EMBEDDED BIT(4)

/** Key selector bits b3 to b0: the pre-loaded key number, 0 to 15. UM11495 Table 56. */
#define PN7160_TAGCMD_KEY_SEL_NUM_MASK 0x0FU

/** Length of the embedded key, in bytes. UM11495 Table 56, parameter 3. */
#define PN7160_TAGCMD_KEY_LEN 6U

/** Status of a TAG-CMD response: STATUS_OK. UM11495 Tables 47, 58. */
#define PN7160_TAGCMD_STATUS_OK              0x00U
/** STATUS_FAILED. UM11495 Tables 47, 58. */
#define PN7160_TAGCMD_STATUS_FAILED          0x03U
/** RF_TRANSMISSION_ERROR. UM11495 Table 47. */
#define PN7160_TAGCMD_STATUS_RF_TRANSMISSION 0xB0U
/** RF_PROTOCOL_ERROR. UM11495 Table 47. */
#define PN7160_TAGCMD_STATUS_RF_PROTOCOL     0xB1U
/** RF_TIMEOUT_ERROR. UM11495 Table 47. */
#define PN7160_TAGCMD_STATUS_RF_TIMEOUT      0xB2U

/**
 * @brief The parameters of the authenticate request, in the order and the
 * sizes UM11495 Table 56 gives them; the @p in of nfcs_rw_vendor() with
 * PN7160_TAGCMD_OP_AUTHENTICATE.
 *
 * Pass PN7160_TAGCMD_AUTH_LEN bytes when @c key_selector has
 * PN7160_TAGCMD_KEY_SEL_EMBEDDED set, PN7160_TAGCMD_AUTH_LEN_NO_KEY bytes
 * (without @c key) otherwise.
 */
struct pn7160_tagcmd_auth {
	/**
	 * Parameter 1, 1 byte: "Address of the sector to authenticate"
	 * (UM11495 Table 56). Passed on as it is.
	 */
	uint8_t address;
	/**
	 * Parameter 2, 1 byte, the key selector: PN7160_TAGCMD_KEY_SEL_KEY_B,
	 * PN7160_TAGCMD_KEY_SEL_EMBEDDED and a pre-loaded key number in
	 * PN7160_TAGCMD_KEY_SEL_NUM_MASK; the RFU bits 0 (UM11495 Table 56).
	 */
	uint8_t key_selector;
	/**
	 * Parameter 3, 6 bytes, optional: the key, present only with
	 * PN7160_TAGCMD_KEY_SEL_EMBEDDED (UM11495 Table 56). Passed on as it
	 * is; the stack keeps no copy.
	 */
	uint8_t key[PN7160_TAGCMD_KEY_LEN];
};

/** Bytes of the authenticate parameters with the embedded key. UM11495 Table 56. */
#define PN7160_TAGCMD_AUTH_LEN (2U + PN7160_TAGCMD_KEY_LEN)

/** Bytes of the authenticate parameters without a key. UM11495 Table 56. */
#define PN7160_TAGCMD_AUTH_LEN_NO_KEY 2U

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_PN7160_H_ */
