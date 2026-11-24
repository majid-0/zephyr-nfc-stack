/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.3, 4.3.3, 5.3.1, 5.3.5, 5.4.5, 5.4.7, 5.4.9, 6.1-6.5,
 *          7.3.3, 10.6.1, 10.6.2, 10.7, 11 (preamble), 13.2.1, Tables 14, 19, 24, 25, 35-38, 73,
 *          92-95, 98; NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.1, 11.1.2.1, 11.4.3,
 *          11.5.4, 13, 15.2.1, Tables 19, 20, 30, 35, 36, 39; NXP AN12988 Rev 1.6 section 7.5;
 *          NFC Forum NCI 2.0 Tables 5, 11, 12
 */

/*
 * The PN7160 chip part under the NCI core: its instance, its chip interface
 * tables, its description table, and its own initialisation steps.
 *
 * Private to the chip part. Everything NCI 2.0 defines is the core's
 * (subsys/nfc_stack/nci/nci.h); this part adds only what the PN7160's
 * documents add:
 * - the transports (pn7160_bus.h) and the IRQ pin as pending();
 * - hard_reset(): DWL_REQ inactive, VEN low at least 10 us, VEN high;
 * - vendor_init(): the manufacturer bytes of CORE_RESET_NTF, the
 *   proprietary activation, the clock and supply configuration;
 * - ntf_hook(): decodes the chip's own notifications for the log;
 * - the description table with the values UM11495 gives.
 */

#ifndef NFC_STACK_DRIVERS_NFC_PN7160_PRIV_H_
#define NFC_STACK_DRIVERS_NFC_PN7160_PRIV_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"
#include "pn7160_bus.h"

/** tWL(VEN), shortest VEN low pulse that resets the chip, in us. Data sheet Table 36. */
#define PN7160_VEN_LOW_US 10U

/**
 * tboot, longest time from VEN high to host communication, in us. Data sheet
 * Table 36. The boot_time_us of the description.
 */
#define PN7160_BOOT_US 2500U

/**
 * Longest wait for a response or CORE_RESET_NTF, in ms. Chosen, not a chip
 * value: neither NCI 2.0 nor UM11495 gives one; to be set as tuned by a
 * bench run that measures the latencies.
 */
#define PN7160_RSP_TIMEOUT_MS 100U

/**
 * Longest wait for CORE_SET_CONFIG_RSP, an EEPROM write (UM11495 chapter 11
 * preamble), in ms. Chosen, not a chip value, as PN7160_RSP_TIMEOUT_MS.
 */
#define PN7160_CONFIG_RSP_TIMEOUT_MS 1000U

/**
 * Longest wait for a credit on the Static RF Connection, in ms. Chosen, not
 * a chip value: neither NCI 2.0 nor UM11495 says when the chip gives its one
 * credit back (UM11495 section 5.3.1); long enough for a card's longest
 * frame waiting time, about 5 s. To be set as tuned by a bench run.
 */
#define PN7160_CREDIT_TIMEOUT_MS 5000U

/**
 * Times a refused packet is sent again. Chosen: UM11495 sections 4.2.3 and
 * 4.3.3 say to send it again and give no count.
 */
#define PN7160_WRITE_RETRIES 3U

/**
 * Wait before a refused packet is sent again, in ms: UM11495 section 4.3.3,
 * Figure 20 gives it for SPI; chosen for I2C, where section 4.2.3 gives none.
 */
#define PN7160_WRITE_RETRY_DELAY_MS 5U

/**
 * Remote NFC Endpoints one NFC-A poll reports at most: PA_DEVICES_LIMIT,
 * default 0x02. UM11495 section 5.3.5, Table 14.
 */
#define PN7160_POLL_DEVICES_MAX 2U

/**
 * Presence octet of RF_ISO_DEP_NACK_PRESENCE_NTF for a card still in the
 * field, 0x01; 0x00 means it is gone. UM11495 section 7.3.3, Table 73 (NCI
 * 2.0 section 8.3.2.5 codes it as a Status instead).
 */
#define PN7160_NAK_PRESENCE_OK 0x01U

/**
 * TOTAL_DURATION, one discovery period, default 0x03E8: 1000 ms. UM11495
 * section 5.3.5, Table 14.
 */
#define PN7160_DISCOVERY_PERIOD_MS 1000U

/**
 * Bytes of manufacturer specific information in CORE_RESET_NTF: hardware
 * version (the model ID), ROM code version, FLASH major, FLASH minor.
 * UM11495 section 6.2, Table 35.
 */
#define PN7160_MFR_INFO_LEN 4U

/** OID of NCI_PROPRIETARY_ACT_CMD/RSP, GID 1111b, no payload. UM11495 section 6.3.1, Table 36. */
#define PN7160_OID_PROP_ACT 0x02U

/**
 * OID of CORE_SET_POWER_MODE_CMD/RSP, GID 1111b, one octet Mode; its response
 * is one octet Status. UM11495 section 10.6.1, Tables 92 to 95.
 */
#define PN7160_OID_POWER_MODE 0x00U

/** Mode 0x00 of CORE_SET_POWER_MODE_CMD: Standby mode disabled. UM11495 Table 93. */
#define PN7160_POWER_MODE_STANDBY_OFF 0x00U

/** Mode 0x01 of CORE_SET_POWER_MODE_CMD: Standby mode enabled. UM11495 Table 93. */
#define PN7160_POWER_MODE_STANDBY_ON 0x01U

/** OID of RF_PLL_UNLOCKED_NTF in the RF Management group. UM11495 Table 19, section 10.7. */
#define PN7160_OID_RF_PLL_UNLOCKED_NTF 0x21U

/** OID of RF_TXLDO_ERROR_NTF in the RF Management group. UM11495 Table 19, section 10.7. */
#define PN7160_OID_RF_TXLDO_ERROR_NTF 0x23U

/**
 * First Reset Trigger of CORE_RESET_NTF that is the chip's own (0xA0 assert,
 * 0xA1 over temperature, 0xA3 core or watchdog reset). With them the
 * notification is not NCI compliant: for 0xA0, Table 25 lists the trigger,
 * the Configuration Status and a 4-byte program counter, while the text of
 * the section calls the counter a parameter appended at the end. UM11495
 * section 5.4.9, Tables 24, 25. The core reads none of these fields.
 */
#define PN7160_RESET_TRIGGER_PROP_FIRST 0xA0U

/** Byte of a proprietary configuration tag: tags are 0xA0 then one byte. UM11495 section 5.4.7. */
#define PN7160_CFG_TAG_PREFIX         0xA0U
/** CLOCK_SEL_CFG, 1 byte. UM11495 Table 98. */
#define PN7160_CFG_CLOCK_SEL          0x03U
/** PMU_CFG, 11 bytes. UM11495 Table 98. */
#define PN7160_CFG_PMU                0x0EU
/** PLL_SETTING, 8 bytes. UM11495 Table 98. */
#define PN7160_CFG_PLL_SETTING        0x20U
/** DPLL_SETTING, 8 bytes. UM11495 Table 98. */
#define PN7160_CFG_DPLL_SETTING       0x26U
/** CLOCK_SEL_CFG bit 3: 1 XTAL mode, 0 PLL mode. UM11495 Table 98. */
#define PN7160_CLOCK_SEL_XTAL         BIT(3)
/**
 * CLOCK_SEL_CFG bit 4: a higher voltage during the crystal's start-up kick,
 * the internal LDO bypassed; firmware 12.50.11 and later, RFU before.
 * UM11495 Table 98; data sheet Rev 4.2 section 6.3.
 */
#define PN7160_CLOCK_SEL_KICK_BOOST   BIT(4)
/** PMU_CFG bytes holding the VUP input for device on and device off. UM11495 Table 98. */
#define PN7160_PMU_VUP_BYTE_ON        2U
/** See PN7160_PMU_VUP_BYTE_ON. */
#define PN7160_PMU_VUP_BYTE_OFF       3U
/** PMU_CFG VUP input field, bits 1-0: 01b CFG1, 10b CFG2. UM11495 Table 98. */
#define PN7160_PMU_VUP_MASK           0x03U
/** PMU_CFG byte 2 bit 6: the DC/DC is used in reader mode, device on. UM11495 Table 98. */
#define PN7160_PMU_DCDC_READER        BIT(6)
/** PMU_CFG byte with the TXLDO output voltage codes. UM11495 Table 98, byte 7. */
#define PN7160_PMU_TXLDO_BYTE         7U
/** Byte 7 bits 7-4: TXLDO output voltage code with the DC/DC bypassed. UM11495 Table 98. */
#define PN7160_PMU_TXLDO_BYPASS_SHIFT 4U
/** Byte 7 bits 3-0: TXLDO output voltage code with the DC/DC used. UM11495 Table 98. */
#define PN7160_PMU_TXLDO_DCDC_SHIFT   0U
/** Width of one byte 7 voltage code. UM11495 Table 98. */
#define PN7160_PMU_TXLDO_CODE_MASK    0x0FU
/** PMU_CFG byte with the TXLDO check. UM11495 Table 98, byte 9. */
#define PN7160_PMU_CHECK_BYTE         9U
/** Byte 9 bit 7: TXLDO check for VUP expected at 5 V. UM11495 Table 98. */
#define PN7160_PMU_CHECK_5V           BIT(7)
/** Byte 9 bit 6: TXLDO check for VUP expected at 3.6 V. UM11495 Table 98. */
#define PN7160_PMU_CHECK_3V6          BIT(6)
/** VUP voltages at which the TXLDO check may be on, in uV. NXP AN12988 Rev 1.6 section 7.5. */
#define PN7160_CHECK_5V_UV            5000000U
/** See PN7160_CHECK_5V_UV. */
#define PN7160_CHECK_3V6_UV           3600000U
/** VDD(UP) range in reader mode, in uV. Data sheet Rev 4.2 section 13, Table 30. */
#define PN7160_VDD_UP_MIN_UV          2800000U
/** See PN7160_VDD_UP_MIN_UV. */
#define PN7160_VDD_UP_MAX_UV          5800000U
/**
 * VBAT maximum, in uV: in configuration 1 VDD(UP) is VBAT. Data sheet Rev 4.2
 * section 13, Table 30; section 11.4.3.1.
 */
#define PN7160_VBAT_MAX_UV            5500000U
/**
 * Headroom between VDD(UP) and the TXLDO output VDD(TX), in uV: VDD(TX) is
 * set at most VDD(UP) minus this. Data sheet Rev 4.2 Table 19 (drop at most
 * 0.3 V) and Table 20 note 1.
 */
#define PN7160_TXLDO_DROP_UV          300000U
/**
 * Highest TXLDO output in configuration 1, in uV. Data sheet Rev 4.2 Table 20.
 */
#define PN7160_TXLDO_CFG1_MAX_UV      3600000U

/** The chip's constant part of an instance, from devicetree. */
struct pn7160_config {
	/** The core's part; first member (nci.h, Instance). */
	struct nfcs_nci_config nci;
	/** The bus. */
	struct pn7160_bus_cfg bus;
	/** IRQ input. */
	struct gpio_dt_spec irq;
	/** VEN output. */
	struct gpio_dt_spec ven;
	/** DWL_REQ output; port NULL when the board ties it low. */
	struct gpio_dt_spec dwl_req;
	/**
	 * nxp,clock as an index of its enum, or -1 when absent: the clock
	 * parameters are then not read.
	 */
	int8_t clock;
	/**
	 * nxp,txldo-config: 1 for "cfg1", 2 for "cfg2" (the VUP field values),
	 * or 0 when absent.
	 */
	uint8_t txldo;
	/**
	 * nxp,vdd-up-microvolt, or 0 when absent. PMU_CFG is read only when
	 * this or @p txldo is set.
	 */
	uint32_t vdd_up_uv;
};

/** The chip's state of an instance. */
struct pn7160_data {
	/** The core's part; first member (nci.h, Instance). */
	struct nfcs_nci_data nci;
	/** The device, for the IRQ pin callback. */
	const struct device *dev;
	/** Callback on the IRQ pin; calls nfcs_nci_rx_signal() only. */
	struct gpio_callback irq_cb;
	/** Responses of the commands vendor_init() sends. */
	uint8_t rsp[NFCS_NCI_CTRL_PAYLOAD_MAX];
	/** Model and firmware from the last vendor_init(). */
	struct pn7160_version version;
	/** @p version is valid: vendor_init() succeeded since the last power loss. */
	bool version_valid;
};

/**
 * The description of the PN7160 for the core:
 * - boot_time_us PN7160_BOOT_US; rsp_timeout_ms PN7160_RSP_TIMEOUT_MS;
 *   config_rsp_timeout_ms PN7160_CONFIG_RSP_TIMEOUT_MS; credit_timeout_ms
 *   PN7160_CREDIT_TIMEOUT_MS; write_retries PN7160_WRITE_RETRIES;
 *   write_retry_delay_ms PN7160_WRITE_RETRY_DELAY_MS.
 * - config_nonvolatile true: every CORE_SET_CONFIG_CMD is an EEPROM write
 *   (UM11495 chapter 11 preamble).
 * - For the NCI backend: poll_devices_max PN7160_POLL_DEVICES_MAX;
 *   nak_presence_ok PN7160_NAK_PRESENCE_OK; discovery_period_ms
 *   PN7160_DISCOVERY_PERIOD_MS; with CONFIG_NFC_STACK_PN7160_TAGCMD the
 *   one vendor RF interface pn7160_tagcmd_intf, none without.
 * The chip's one credit per connection (UM11495 section 5.3.1) needs no
 * entry: the core takes credits from each RF_INTF_ACTIVATED_NTF.
 */
extern const struct nfcs_nci_chip_desc pn7160_desc;

#ifdef CONFIG_NFC_STACK_PN7160_TAGCMD
/**
 * The TAG-CMD RF Interface as a vendor RF interface of the NCI backend
 * (include/nfc_stack/drivers/pn7160.h; pn7160_tagcmd.c). In the description
 * with CONFIG_NFC_STACK_PN7160_TAGCMD only.
 */
extern const struct nfcs_nci_vendor_intf pn7160_tagcmd_intf;
#endif

#ifdef CONFIG_NFC_STACK_PN7160_I2C
/** Chip interface of a PN7160 on I2C: the I2C transport and the functions below. */
extern const struct nfcs_nci_chip_api pn7160_api_i2c;
#endif

#ifdef CONFIG_NFC_STACK_PN7160_SPI
/** Chip interface of a PN7160 on SPI: the SPI transport and the functions below. */
extern const struct nfcs_nci_chip_api pn7160_api_spi;
#endif

/**
 * @brief Check that the GPIO controllers of IRQ, VEN and DWL_REQ (when wired)
 * are ready. Part of both transports' ready().
 *
 * @param dev Chip device.
 *
 * @retval 0 if they are.
 * @retval -ENODEV if one is not.
 */
int pn7160_pins_ready(const struct device *dev);

/**
 * @brief hard_reset(): DWL_REQ inactive (the chip enters download mode when
 * it is high at a reset, by VEN or by CORE_RESET_CMD: UM11495 section 13.2.1,
 * data sheet section 11.5.4; it stays inactive, so every later CORE_RESET_CMD
 * finds it so), then VEN low for PN7160_VEN_LOW_US (busy wait), then VEN high.
 * The data sheet allows DWL_REQ to change at any time before VEN rises (Table
 * 39, tt(DWL_REQ-VEN) >= 0).
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EBUSY if the device is suspended.
 * @retval -EIO if a pin could not be driven.
 */
int pn7160_hard_reset(const struct device *dev);

/**
 * @brief vendor_init() of the PN7160.
 *
 * Pass 0:
 * 1. The manufacturer specific information of CORE_RESET_NTF must hold at
 *    least PN7160_MFR_INFO_LEN bytes; byte 0 is the model ID, bytes 1 to 3
 *    the firmware version (UM11495 Table 35; data sheet section 6.1). Kept
 *    for pn7160_version_get().
 * 2. NCI_PROPRIETARY_ACT_CMD; its response Status must be STATUS_OK. Only
 *    the Status is read (UM11495 Tables 37 and 38 disagree on the length of
 *    the rest). After it the chip may send its own notifications (UM11495
 *    section 6.3.1, Figures 34 and 35).
 * 3. If the devicetree names nxp,clock, nxp,txldo-config or
 *    nxp,vdd-up-microvolt: one CORE_GET_CONFIG_CMD for CLOCK_SEL_CFG (and
 *    PLL_SETTING and DPLL_SETTING for a PLL clock) and PMU_CFG (for the last
 *    two properties). With none of the three named, nothing is read or
 *    written. The configuration is never written blindly:
 *    - PMU_CFG: starting from what was read, the VUP field of bytes 2 and 3
 *      is set from nxp,txldo-config; then, from nxp,vdd-up-microvolt, byte 7
 *      gets the TXLDO output voltage (the highest code at least
 *      PN7160_TXLDO_DROP_UV below VDD(UP), and at most
 *      PN7160_TXLDO_CFG1_MAX_UV with VUP field cfg1; the nibble of the DC/DC
 *      bit of byte 2) and byte 9 the TXLDO check (on only at 5 V or 3.6 V).
 *      If the result differs from what was read, PMU_CFG is written back with
 *      only those fields changed. The derived voltage and the check are
 *      logged once at info level.
 *    - Clock: if a clock parameter differs, it is written only with
 *      CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG; without it a warning names
 *      the difference and the option, and nothing is written.
 *    What is written goes in one CORE_SET_CONFIG_CMD (an EEPROM write; the
 *    core logs it at warning level, and so does this step, by name), and the
 *    call returns NFCS_NCI_VENDOR_INIT_AGAIN: the values take effect after
 *    CORE_RESET_CMD and CORE_INIT_CMD (UM11495 chapter 11 preamble).
 * Pass 1: steps 1 and 2 again, then reads what pass 0 wrote once more: it
 * must match.
 * Last, on the pass that returns 0: CORE_SET_POWER_MODE_CMD with Mode 0x00,
 * Standby mode disabled (UM11495 section 10.6.1), for the session this
 * initialisation starts (the NCI backend initialises the chip at each start
 * and only then). The chip takes Standby mode as enabled after a reset, so
 * the command is sent at every initialisation. A failure or a Status other
 * than STATUS_OK is logged at warning level and is not an error.
 *
 * Why: firmware 12.50.05 on the bench missed or was slow to find a tag in
 * the discovery after the chip had entered Standby, and in the pauses of a
 * discovery's poll loop the chip enters Standby again (UM11495 section
 * 10.6.2). With Standby disabled from the initialisation on, 0 of 36 rounds
 * failed, 11 of 36 without. Cost while the session runs: the Idle current,
 * typ. 4.55 mA instead of typ. 20 uA (data sheet Rev 4.2 Table 35); between
 * sessions pn7160_session_end() and device PM take it back.
 *
 * Tags of this chip's configuration are two octets (UM11495 section 5.4.7),
 * not the one octet of NCI 2.0 Tables 11 and 12; this step builds and parses
 * them itself.
 *
 * @param dev  Chip device.
 * @param info What CORE_RESET_NTF and CORE_INIT_RSP reported.
 * @param pass 0 or 1.
 *
 * @retval 0 on success.
 * @retval NFCS_NCI_VENDOR_INIT_AGAIN on pass 0 after a write.
 * @retval -ECANCELED, -EBUSY or -EIO from nfcs_nci_cmd().
 * @retval -EIO if the manufacturer information is shorter than
 *         PN7160_MFR_INFO_LEN; NCI_PROPRIETARY_ACT_RSP or CORE_GET_CONFIG_RSP
 *         or CORE_SET_CONFIG_RSP has a Status other than STATUS_OK or is
 *         malformed; or a value written on pass 0 still differs on pass 1.
 */
int pn7160_vendor_init(const struct device *dev, const struct nfcs_nci_info *info,
		       unsigned int pass);

/**
 * @brief session_end(): Standby mode back on when VEN stays high.
 *
 * With runtime PM enabled on the device and the session's reference the last
 * one (pm_device_runtime_usage() at most 1), nothing is sent: the put that
 * follows suspends it, VEN low (Hard Power Down, data sheet Rev 4.2 section
 * 11.1.2.1), and the next resume and initialisation start from a reset,
 * where Standby is enabled again anyway. Otherwise (no CONFIG_PM_DEVICE, no
 * runtime PM on the device, or another reference held) VEN stays high after
 * the session:
 * CORE_SET_POWER_MODE_CMD with Mode 0x01, Standby mode enabled (UM11495
 * section 10.6.1, Table 93), so that the chip idles in Standby, typ. 20 uA,
 * not in Idle, typ. 4.55 mA (data sheet Table 35). A refusal is logged at
 * warning level.
 *
 * @param dev Chip device, initialised.
 *
 * @retval 0 on success, or when the put will suspend the device.
 * @retval -ECANCELED, -EBUSY or -EIO from nfcs_nci_cmd().
 * @retval -EIO if the Status is not STATUS_OK or the response is empty.
 */
int pn7160_session_end(const struct device *dev);

/**
 * @brief ntf_hook(): logs the chip's own notifications with their meaning.
 *
 * - CORE_RESET_NTF with a Reset Trigger from PN7160_RESET_TRIGGER_PROP_FIRST:
 *   error level, the reason (0xA0 assert, with its program counter; 0xA1
 *   over temperature; 0xA3 watchdog or core reset; UM11495 section 5.4.9). The
 *   core already serves it as a reset by the chip without reading its fields.
 * - RF_PLL_UNLOCKED_NTF: error level, the clock does not match the stored
 *   clock configuration; names nxp,clock and
 *   CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG (UM11495 section 10.7).
 * - RF_TXLDO_ERROR_NTF: error level, the transmitter supply does not match
 *   PMU_CFG; names nxp,txldo-config and nxp,vdd-up-microvolt (UM11495
 *   section 10.7).
 * Everything else: nothing.
 *
 * @param dev     Chip device.
 * @param gid     Group Identifier.
 * @param oid     Opcode Identifier.
 * @param payload Notification payload.
 * @param len     Its length.
 */
void pn7160_ntf_hook(const struct device *dev, uint8_t gid, uint8_t oid, const uint8_t *payload,
		     size_t len);

#endif /* NFC_STACK_DRIVERS_NFC_PN7160_PRIV_H_ */
