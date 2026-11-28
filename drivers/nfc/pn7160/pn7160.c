/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.1, 7, 11.1.2.1, 11.2.1, 11.2.2,
 *          11.5.4, 15.2.1, Tables 2, 15, 36, 39; NXP UM11495 Rev 1.8 sections 4.2.1, 4.2.4,
 *          4.3.4, 5.3.1, 5.4.9, 7.3.2, 7.4, 10.2, 10.3, 10.4.1, 10.5.1.1, 10.6.1, 10.7, 11.2.1,
 *          13.2.1, Tables 5, 14, 19, 24, 25, 68, 77, 78, 98, 99; NFC Forum NCI 2.0 Tables 96,
 *          139; NXP RN00185
 * Rev 3.0 section 4
 */

/*
 * The PN7160 and PN7161 under the NCI core: devices from devicetree, the
 * pins, the hard reset, device power management, and the chip's own
 * notifications in the log.
 *
 * One compatible, nxp,pn7160, on an I2C or an SPI bus; the bus of each
 * instance picks its transport. Init checks the bus and the pins, holds VEN
 * low (Hard Power Down, data sheet section 11.1.2.1) and DWL_REQ inactive,
 * and arms the IRQ pin; the chip stays powered down until the core
 * initialises it with nfcs_nci_init().
 *
 * Poll technologies for the NCI backend. The chip needs no setting of its own
 * to poll NFC-B or NFC-V: both are named in the RF_DISCOVER_CMD (UM11495 section
 * 10.2 for NFC-B; section 10.3 for ISO 15693, which the NFC Forum does not
 * list, as NFC_V_PASSIVE_POLL_MODE). NFC-B with ISO-DEP goes through the ISO-DEP
 * RF Interface (section 7.3.2, Table 68) with the ATTRIB Response as activation
 * parameter (NCI 2.0 Table 96). A Type 5 tag goes through the Frame RF
 * Interface as PROTOCOL_T5T (section 7.4.1, Table 77): its activation
 * parameters are the flags, DSFID and UID of the INVENTORY response (section
 * 7.4.2, Table 78), its data messages carry the request from the flags byte
 * on and the response with a Status octet (section 7.4.3); the chip parses the
 * Option flag (a TI tag, section 7.4.3.1). It finds two ISO 15693 tags at most
 * (CON_DEVICE_LIMIT, Table 14; section 7.4.4). The guard time before the first NFC-B and ISO 15693
 * command (GT_NFC-B_CFG, GT_15693_CFG, 0xA048 and 0xA04A) is the chip's own and is left as it is.
 * The contactless interface settings that shape the field for every technology
 * are those of pn7160_vendor.c.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/pn7160.h>

#include "nci.h"
#include "pn7160_bus.h"
#include "pn7160_priv.h"

/* After pn7160_bus.h, which includes the SPI header when SPI is built. */
#include <nfc_stack/compat.h>

LOG_MODULE_REGISTER(nfcs_l0_pn7160, CONFIG_NFC_STACK_PN7160_LOG_LEVEL);

#define DT_DRV_COMPAT nxp_pn7160

/* RF Management group. NCI 2.0 Table 139. */
#define GID_RF 0x1U

/* OID of CORE_RESET_NTF in the Core group. NCI 2.0 Table 139. */
#define OID_CORE_RESET 0x00U

/* OID of CORE_GENERIC_ERROR_NTF in the Core group. NCI 2.0 Table 139. */
#define OID_CORE_GENERIC_ERROR 0x07U

/* Its proprietary Status for a crystal start that failed and was retried. UM11495 Table 98. */
#define STATUS_XTAL_RETRY 0xE9U

/* The chip's own Reset Triggers of CORE_RESET_NTF. UM11495 section 5.4.9, Table 24. */
#define RESET_TRIGGER_ASSERT    0xA0U
#define RESET_TRIGGER_OVER_TEMP 0xA1U
#define RESET_TRIGGER_CORE      0xA3U

/* Program counter of an assert reset: after trigger and configuration status, 4 bytes. Table 25. */
#define RESET_ASSERT_PC     2U
#define RESET_ASSERT_PC_LEN 4U

/* Highest SPI clock, 7 MHz. Data sheet section 11.2.2.1. */
#define PN7160_SPI_MAX_HZ 7000000U

/* I2C target addresses, set by I2C_ADR1 and I2C_ADR0. UM11495 section 4.2.1, Table 5. */
#define PN7160_I2C_ADDR_FIRST 0x28U
#define PN7160_I2C_ADDR_LAST  0x2BU

/*
 * SPI mode 0, 8-bit frames, most significant bit first: the mode the chip is
 * set to at production. Data sheet section 11.2.2.2, Table 15.
 */
#define PN7160_SPI_OPERATION (SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB)

/*
 * An RF_DISCOVER_CMD sent less than 25 ms after the RF_DEACTIVATE_RSP may not
 * poll (NXP RN00185 Rev 3.0 section 4, firmware 12.50.10); the host waits at least
 * that long.
 */
#define PN7160_RF_DISCOVER_FLOOR_MS 25U

/* LB_NFCID0 00000000h, LB_SFGI 00h, LB_FWI_ADC_FO 05h. UM11495 section 5.3.5, Table 14. */
static const struct nfcs_nci_listen_b_defaults pn7160_listen_b = {
	.nfcid0 = {0x00U, 0x00U, 0x00U, 0x00U},
	.sfgi = 0x00U,
	.fwi_adc_fo = 0x05U,
};

const struct nfcs_nci_chip_desc pn7160_desc = {
	.boot_time_us = PN7160_BOOT_US,
	.rsp_timeout_ms = PN7160_RSP_TIMEOUT_MS,
	.config_rsp_timeout_ms = PN7160_CONFIG_RSP_TIMEOUT_MS,
	.credit_timeout_ms = PN7160_CREDIT_TIMEOUT_MS,
	.write_retries = PN7160_WRITE_RETRIES,
	.write_retry_delay_ms = PN7160_WRITE_RETRY_DELAY_MS,
	.config_nonvolatile = true,
	.poll_devices_max = PN7160_POLL_DEVICES_MAX,
	.nak_presence_ok = PN7160_NAK_PRESENCE_OK,
	.discovery_period_ms = PN7160_DISCOVERY_PERIOD_MS,
	.rf_discover_floor_ms = PN7160_RF_DISCOVER_FLOOR_MS,
	.listen_b_defaults = &pn7160_listen_b,
#ifdef CONFIG_NFC_STACK_PN7160_TAGCMD
	.vendor_intfs = &pn7160_tagcmd_intf,
	.vendor_intf_count = 1U,
#endif
};

#ifdef CONFIG_NFC_STACK_PN7160_I2C
const struct nfcs_nci_chip_api pn7160_api_i2c = {
	.ready = pn7160_i2c_ready,
	.pending = pn7160_pending,
	.write = pn7160_i2c_write,
	.read = pn7160_i2c_read,
	.hard_reset = pn7160_hard_reset,
	.vendor_init = pn7160_vendor_init,
	.ntf_hook = pn7160_ntf_hook,
	.session_state = pn7160_session_state,
	.session_end = pn7160_session_end,
};
#endif

#ifdef CONFIG_NFC_STACK_PN7160_SPI
const struct nfcs_nci_chip_api pn7160_api_spi = {
	.ready = pn7160_spi_ready,
	.pending = pn7160_pending,
	.write = pn7160_spi_write,
	.read = pn7160_spi_read,
	.hard_reset = pn7160_hard_reset,
	.vendor_init = pn7160_vendor_init,
	.ntf_hook = pn7160_ntf_hook,
	.session_state = pn7160_session_state,
	.session_end = pn7160_session_end,
};
#endif

int pn7160_pins_ready(const struct device *dev)
{
	const struct pn7160_config *cfg = dev->config;

	if (!gpio_is_ready_dt(&cfg->irq) || !gpio_is_ready_dt(&cfg->ven) ||
	    ((cfg->dwl_req.port != NULL) && !gpio_is_ready_dt(&cfg->dwl_req))) {
		LOG_ERR("%s: a GPIO controller of IRQ, VEN or DWL_REQ is not ready", dev->name);
		return -ENODEV;
	}

	return 0;
}

int pn7160_pending(const struct device *dev)
{
	const struct pn7160_config *cfg = dev->config;
	int level;

	/* IRQ active: the chip holds a packet. UM11495 sections 4.2.4, 4.3.4. */
	level = gpio_pin_get_dt(&cfg->irq);
	if (level < 0) {
		return -EIO;
	}

	return (level != 0) ? 1 : 0;
}

/* Interrupt context: wake the owner, nothing else. */
static void irq_callback(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	struct pn7160_data *data = CONTAINER_OF(cb, struct pn7160_data, irq_cb);

	ARG_UNUSED(port);
	ARG_UNUSED(pins);

	nfcs_nci_rx_signal(data->dev);
}

int pn7160_hard_reset(const struct device *dev)
{
	const struct pn7160_config *cfg = dev->config;
	struct pn7160_data *data = dev->data;

#ifdef CONFIG_PM_DEVICE
	enum pm_device_state state;

	if ((pm_device_state_get(dev, &state) == 0) && (state != PM_DEVICE_STATE_ACTIVE)) {
		LOG_DBG("%s: suspended; no reset", dev->name);
		return -EBUSY;
	}
#endif

	data->version_valid = false;
	/*
	 * VEN is about to rise: a session is open from here, so that device PM
	 * does not take VEN low in the middle of the start (session_end() closes it).
	 */
	data->session_open = true;

	/* DWL_REQ low at every reset, or the chip starts its download mode (UM11495 13.2.1). */
	if ((cfg->dwl_req.port != NULL) && (gpio_pin_set_dt(&cfg->dwl_req, 0) < 0)) {
		LOG_ERR("%s: DWL_REQ could not be driven", dev->name);
		return -EIO;
	}

	if (gpio_pin_set_dt(&cfg->ven, 0) < 0) {
		LOG_ERR("%s: VEN could not be driven low", dev->name);
		return -EIO;
	}

	/* tWL(VEN). Data sheet section 15.2.1, Table 36. */
	k_busy_wait(PN7160_VEN_LOW_US);

	if (gpio_pin_set_dt(&cfg->ven, 1) < 0) {
		LOG_ERR("%s: VEN could not be driven high", dev->name);
		return -EIO;
	}

	LOG_DBG("%s: VEN pulsed; the chip boots", dev->name);

	return 0;
}

int pn7160_version_get(const struct device *dev, struct pn7160_version *ver)
{
	struct pn7160_data *data = dev->data;

	if (ver == NULL) {
		return -EINVAL;
	}
	if (!data->version_valid) {
		return -EBUSY;
	}

	*ver = data->version;

	return 0;
}

void pn7160_ntf_hook(const struct device *dev, uint8_t gid, uint8_t oid, const uint8_t *payload,
		     size_t len)
{
	if ((gid == NFCS_NCI_GID_CORE) && (oid == OID_CORE_RESET) && (len >= 1U) &&
	    (payload[0] >= PN7160_RESET_TRIGGER_PROP_FIRST)) {
		/* UM11495 section 5.4.9, Tables 24 and 25. */
		switch (payload[0]) {
		case RESET_TRIGGER_ASSERT:
			if (len >= (RESET_ASSERT_PC + RESET_ASSERT_PC_LEN)) {
				LOG_ERR("%s: the chip reset itself after an assert, program "
					"counter bytes %02x %02x %02x %02x",
					dev->name, payload[RESET_ASSERT_PC],
					payload[RESET_ASSERT_PC + 1U],
					payload[RESET_ASSERT_PC + 2U],
					payload[RESET_ASSERT_PC + 3U]);
			} else {
				LOG_ERR("%s: the chip reset itself after an assert", dev->name);
			}
			break;
		case RESET_TRIGGER_OVER_TEMP:
			LOG_ERR("%s: the chip reset itself after overheating", dev->name);
			break;
		case RESET_TRIGGER_CORE:
			LOG_ERR("%s: the chip reset itself: core or watchdog reset", dev->name);
			break;
		default:
			LOG_ERR("%s: the chip reset itself, reason 0x%02x", dev->name, payload[0]);
			break;
		}
		return;
	}

	if ((gid == NFCS_NCI_GID_CORE) && (oid == OID_CORE_GENERIC_ERROR) && (len >= 1U) &&
	    (payload[0] == STATUS_XTAL_RETRY)) {
		/* ENABLE_OTHER_NTF_CFG, UM11495 Table 98: one notification per retry. */
		LOG_WRN("%s: the crystal failed its start and was retried (CORE_GENERIC_ERROR_NTF "
			"E9h); RF may stay off meanwhile",
			dev->name);
		return;
	}

	if ((gid == GID_RF) && (oid == PN7160_OID_RF_PLL_UNLOCKED_NTF)) {
		/* UM11495 section 10.7. */
		LOG_ERR("%s: PLL not locked: the clock does not match the chip's clock "
			"configuration; check nxp,clock and "
			"CONFIG_NFC_STACK_PN7160_WRITE_CLOCK_CFG",
			dev->name);
	} else if ((gid == GID_RF) && (oid == PN7160_OID_RF_TXLDO_ERROR_NTF)) {
		LOG_ERR("%s: transmitter supply error: the supply does not match PMU_CFG; "
			"check nxp,txldo-config and nxp,vdd-up-microvolt",
			dev->name);
	} else {
		/* Nothing of the chip's own. */
	}
}

static int pn7160_pm_action(const struct device *dev, enum pm_device_action action)
{
	const struct pn7160_config *cfg = dev->config;
	struct pn7160_data *data = dev->data;
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;

	switch (action) {
	case PM_DEVICE_ACTION_SUSPEND:
		/*
		 * In use: with runtime PM, a reference is held; without it, a session is
		 * open. Zephyr's asynchronous suspend work asserts that this action
		 * succeeds, so it is refused only for a holder that is still there:
		 * not during a delayed suspend, whose state is suspending (a get that
		 * arrives then raises the count before it waits for it).
		 */
		(void)pm_device_state_get(dev, &state);
		if ((pm_device_runtime_is_enabled(dev) && (pm_device_runtime_usage(dev) > 0) &&
		     (state != PM_DEVICE_STATE_SUSPENDING)) ||
		    (!pm_device_runtime_is_enabled(dev) && data->session_open)) {
			LOG_DBG("%s: suspend refused, the device is in use", dev->name);
			return -EBUSY;
		}
		/* VEN low: Hard Power Down, all state lost. Data sheet section 11.1.2.1. */
		if (gpio_pin_set_dt(&cfg->ven, 0) < 0) {
			LOG_ERR("%s: VEN could not be driven low", dev->name);
			/*
			 * Zephyr's delayed suspend work asserts that this action returns 0 and has
			 * given the device up already: it is counted suspended. The state is
			 * dropped as for a suspend; nfcs_nci_init() resets the chip by VEN before
			 * the next session, so whatever state it is in does not matter.
			 */
			if (state != PM_DEVICE_STATE_SUSPENDING) {
				return -EIO;
			}
			LOG_ERR("%s: delayed suspend failed; the device is counted suspended",
				dev->name);
		}
		data->version_valid = false;
		nfcs_nci_power_lost(dev);
		LOG_DBG("%s: suspended, VEN low", dev->name);
		return 0;
	case PM_DEVICE_ACTION_TURN_ON:
	case PM_DEVICE_ACTION_RESUME:
		/* The chip stays in Hard Power Down until nfcs_nci_init(). */
		return 0;
	default:
		return -ENOTSUP;
	}
}

static int pn7160_init(const struct device *dev)
{
	const struct pn7160_config *cfg = dev->config;
	struct pn7160_data *data = dev->data;
	int ret;

	data->dev = dev;
	data->version_valid = false;

	ret = nfcs_nci_instance_init(dev);
	if (ret < 0) {
		return ret;
	}

	/* VEN low from the start: the chip is in Hard Power Down until it is initialised. */
	ret = gpio_pin_configure_dt(&cfg->ven, GPIO_OUTPUT_INACTIVE);
	if (ret < 0) {
		LOG_ERR("%s: VEN pin configuration: %d", dev->name, ret);
		return ret;
	}

	if (cfg->dwl_req.port != NULL) {
		ret = gpio_pin_configure_dt(&cfg->dwl_req, GPIO_OUTPUT_INACTIVE);
		if (ret < 0) {
			LOG_ERR("%s: DWL_REQ pin configuration: %d", dev->name, ret);
			return ret;
		}
	}

	ret = gpio_pin_configure_dt(&cfg->irq, GPIO_INPUT);
	if (ret < 0) {
		LOG_ERR("%s: IRQ pin configuration: %d", dev->name, ret);
		return ret;
	}

	gpio_init_callback(&data->irq_cb, irq_callback, BIT(cfg->irq.pin));
	ret = gpio_add_callback_dt(&cfg->irq, &data->irq_cb);
	if (ret < 0) {
		LOG_ERR("%s: IRQ pin callback: %d", dev->name, ret);
		return ret;
	}

	/* The level says whether a packet waits; the edge only wakes the owner. */
	ret = gpio_pin_interrupt_configure_dt(&cfg->irq, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		LOG_ERR("%s: IRQ pin interrupt: %d", dev->name, ret);
		(void)gpio_remove_callback_dt(&cfg->irq, &data->irq_cb);
		return ret;
	}

	return pm_device_driver_init(dev, pn7160_pm_action);
}

/* The bus part of the config and the chip interface of instance @p inst. */
#define PN7160_BUS_I2C(inst)                                                                       \
	BUILD_ASSERT((DT_INST_REG_ADDR(inst) >= PN7160_I2C_ADDR_FIRST) &&                          \
			     (DT_INST_REG_ADDR(inst) <= PN7160_I2C_ADDR_LAST),                     \
		     "the PN7160 answers only at I2C addresses 0x28 to 0x2b");

#define PN7160_BUS_SPI(inst)                                                                       \
	BUILD_ASSERT(DT_INST_PROP(inst, spi_max_frequency) <= PN7160_SPI_MAX_HZ,                   \
		     "spi-max-frequency is above what the chip takes");                            \
	BUILD_ASSERT(!DT_INST_PROP(inst, spi_cpol) && !DT_INST_PROP(inst, spi_cpha) &&             \
			     !DT_INST_PROP(inst, spi_lsb_first) &&                                 \
			     !DT_INST_PROP(inst, spi_cs_high) && !DT_INST_PROP(inst, spi_hold_cs), \
		     "spi-cpol, spi-cpha, spi-lsb-first, spi-cs-high and spi-hold-cs do not fit "  \
		     "the chip");

#define PN7160_BUS_CFG(inst)                                                                       \
	COND_CODE_1(DT_INST_ON_BUS(inst, i2c), ({.i2c = I2C_DT_SPEC_INST_GET(inst)}),              \
		    ({                                                                             \
			    .spi = SPI_DT_SPEC_INST_GET(inst, PN7160_SPI_OPERATION),               \
			    .spi_hold = SPI_CONFIG_DT_INST(inst,                                   \
							   PN7160_SPI_OPERATION | SPI_HOLD_ON_CS | \
								   SPI_LOCK_ON),                   \
		    }))

#define PN7160_API(inst) COND_CODE_1(DT_INST_ON_BUS(inst, i2c), (&pn7160_api_i2c), (&pn7160_api_spi))

/*
 * The supply of instance @p inst: nxp,vdd-up-microvolt within the VDD(UP) range
 * of the data sheet Rev 4.2 Table 30, and at most VBAT's maximum with "cfg1"
 * (the first of the nxp,txldo-config enum), where VDD(UP) is VBAT (section
 * 11.4.3.1).
 */
#define PN7160_SUPPLY(inst)                                                                        \
	BUILD_ASSERT(                                                                              \
		(DT_INST_PROP_OR(inst, nxp_vdd_up_microvolt, 0) ==                                 \
		 0) || ((DT_INST_PROP_OR(inst, nxp_vdd_up_microvolt, 0) >=                         \
			 PN7160_VDD_UP_MIN_UV) &&                                                  \
			(DT_INST_PROP_OR(inst, nxp_vdd_up_microvolt, 0) <= PN7160_VDD_UP_MAX_UV)), \
		"nxp,vdd-up-microvolt is outside 2.8 V to 5.8 V, the VDD(UP) range of the "        \
		"data sheet, Table 30");                                                           \
	BUILD_ASSERT(                                                                              \
		DT_INST_ENUM_IDX_OR(inst, nxp_txldo_config, -1) != 0 ||                            \
			DT_INST_PROP_OR(inst, nxp_vdd_up_microvolt, 0) <= PN7160_VBAT_MAX_UV,      \
		"nxp,vdd-up-microvolt is above 5.5 V with nxp,txldo-config \"cfg1\": VDD(UP) "     \
		"is VBAT then, at most 5.5 V (data sheet, Table 30)");

/*
 * nxp,standby-timeout-ms of instance @p inst within the range of
 * TO_BEFORE_STDBY_CFG (UM11495 Table 98).
 */
#define PN7160_STANDBY(inst)                                                                       \
	BUILD_ASSERT(                                                                              \
		(DT_INST_PROP(inst, nxp_standby_timeout_ms) >= PN7160_STANDBY_TIMEOUT_MIN_MS) &&   \
			(DT_INST_PROP(inst, nxp_standby_timeout_ms) <=                             \
			 PN7160_STANDBY_TIMEOUT_MAX_MS),                                           \
		"nxp,standby-timeout-ms is outside 50 to 65535, the range of "                     \
		"TO_BEFORE_STDBY_CFG (UM11495, Table 98)");

/*
 * The poll settings of instance @p inst that the devicetree declares
 * (UM11495 section 11.2.1, Table 99), within their ranges; the properties
 * left out count as in range. nxp,tag-detector "on" is index 1 of its enum, and
 * nxp,poll-profile "emvco" too: the chip disables the detector with the EMVCo
 * profile (UM11495 section 10.5.1.1, Note). With CONFIG_NFC_STACK_POLL_LPCD the
 * node declares the detector on.
 */
#define PN7160_DET(inst)                                                                           \
	BUILD_ASSERT((DT_INST_PROP_OR(inst, nxp_tag_detector_threshold, 0) >= 0) &&                \
			     (DT_INST_PROP_OR(inst, nxp_tag_detector_threshold, 0) <= 255),        \
		     "nxp,tag-detector-threshold is outside 0 to 255, the range of "               \
		     "TAG_DETECTOR_THRESHOLD_CFG (UM11495, Table 99)");                            \
	BUILD_ASSERT((DT_INST_PROP_OR(inst, nxp_tag_detector_fallback_count, 0) == 0) ||           \
			     ((DT_INST_PROP_OR(inst, nxp_tag_detector_fallback_count, 0) >= 2) &&  \
			      (DT_INST_PROP_OR(inst, nxp_tag_detector_fallback_count, 0) <= 255)), \
		     "nxp,tag-detector-fallback-count is not 0 or 2 to 255, the values of "        \
		     "TAG_DETECTOR_FALLBACK_CNT_CFG (UM11495, Table 99)");                         \
	BUILD_ASSERT((DT_INST_PROP_OR(inst, nxp_techdet_after_lpcd, 0) >= 0) &&                    \
			     (DT_INST_PROP_OR(inst, nxp_techdet_after_lpcd, 0) <= 255),            \
		     "nxp,techdet-after-lpcd is outside 0 to 255, the octet of "                   \
		     "TechDet_AFTER_LPCD_CFG (UM11495, Table 99)");                                \
	BUILD_ASSERT((DT_INST_PROP_OR(inst, nxp_guard_time_nfca, 1) >= 1) &&                       \
			     (DT_INST_PROP_OR(inst, nxp_guard_time_nfca, 1) <= 65535),             \
		     "nxp,guard-time-nfca is outside 1 to 65535, the range of GT_NFC-AP_CFG "      \
		     "(UM11495, Table 99)");                                                       \
	BUILD_ASSERT(!((DT_INST_ENUM_IDX_OR(inst, nxp_tag_detector, 0) == 1) &&                    \
		       (DT_INST_ENUM_IDX_OR(inst, nxp_poll_profile, 0) == 1)),                     \
		     "nxp,tag-detector \"on\" with nxp,poll-profile \"emvco\": the chip disables " \
		     "the detector with the EMVCo profile (UM11495, section 10.5.1.1, Note)");     \
	BUILD_ASSERT(!IS_ENABLED(CONFIG_NFC_STACK_POLL_LPCD) ||                                    \
			     (DT_INST_NODE_HAS_PROP(inst, nxp_tag_detector) &&                     \
			      (DT_INST_ENUM_IDX_OR(inst, nxp_tag_detector, 0) == 1)),              \
		     "CONFIG_NFC_STACK_POLL_LPCD needs nxp,tag-detector = \"on\" on this node: "   \
		     "Standby in the pauses of the discovery without the detector is the mode "    \
		     "that found targets late on the bench (doc/status.md)");

/* BIT(@p idx) of enum pn7160_det when instance @p inst declares property @p prop, else 0. */
#define PN7160_DET_BIT(inst, prop, idx) (DT_INST_NODE_HAS_PROP(inst, prop) ? BIT(idx) : 0)

/* The declared settings, as the det_declared and det members of struct pn7160_config. */
#define PN7160_DET_DECLARED(inst)                                                                  \
	(PN7160_DET_BIT(inst, nxp_tag_detector, PN7160_DET_TAG_DETECTOR) |                         \
	 PN7160_DET_BIT(inst, nxp_tag_detector_threshold, PN7160_DET_THRESHOLD) |                  \
	 PN7160_DET_BIT(inst, nxp_tag_detector_fallback_count, PN7160_DET_FALLBACK) |              \
	 PN7160_DET_BIT(inst, nxp_techdet_after_lpcd, PN7160_DET_TECHDET) |                        \
	 PN7160_DET_BIT(inst, nxp_poll_profile, PN7160_DET_PROFILE) |                              \
	 PN7160_DET_BIT(inst, nxp_guard_time_nfca, PN7160_DET_GUARD_TIME))

/* The enum indexes are the octets of TAG_DETECTOR_CFG and POLL_PROFILE_SEL_CFG: 0x00, 0x01. */
#define PN7160_DET_VALUES(inst)                                                                    \
	{                                                                                          \
		[PN7160_DET_TAG_DETECTOR] = DT_INST_ENUM_IDX_OR(inst, nxp_tag_detector, 0),        \
		[PN7160_DET_THRESHOLD] = DT_INST_PROP_OR(inst, nxp_tag_detector_threshold, 0),     \
		[PN7160_DET_FALLBACK] = DT_INST_PROP_OR(inst, nxp_tag_detector_fallback_count, 0), \
		[PN7160_DET_TECHDET] = DT_INST_PROP_OR(inst, nxp_techdet_after_lpcd, 0),           \
		[PN7160_DET_PROFILE] = DT_INST_ENUM_IDX_OR(inst, nxp_poll_profile, 0),             \
		[PN7160_DET_GUARD_TIME] = DT_INST_PROP_OR(inst, nxp_guard_time_nfca, 0),           \
	}

/*
 * The contactless interface block that property @p prop of instance @p inst
 * declares, as an array of its own; the build fails for a length other than
 * @p len, that of the block in UM11495 Table 101. Nothing without the property.
 */
#define PN7160_RF_ARRAY(inst, prop, len)                                                           \
	COND_CODE_1(DT_INST_NODE_HAS_PROP(inst, prop),                                             \
		    (static const uint8_t pn7160_##prop##_##inst[] = DT_INST_PROP(inst, prop);      \
		     BUILD_ASSERT(DT_INST_PROP_LEN(inst, prop) == (len),                           \
				  "an nxp,rf-* property has not the length of its block "          \
				  "(UM11495, Table 101)");),                                       \
		    ())

/* What goes in struct pn7160_config for property @p prop: its array, or none. */
#define PN7160_RF_DECL(inst, prop)                                                                 \
	COND_CODE_1(DT_INST_NODE_HAS_PROP(inst, prop),                                             \
		    ({.val = pn7160_##prop##_##inst, .len = DT_INST_PROP_LEN(inst, prop)}),        \
		    ({0}))

/* The seven blocks, with their lengths. UM11495 Table 101. */
#define PN7160_RF_ARRAYS(inst)                                                                     \
	PN7160_RF_ARRAY(inst, nxp_rf_dlma_ctrl, 12)                                                \
	PN7160_RF_ARRAY(inst, nxp_rf_dlma_rssi, 148)                                               \
	PN7160_RF_ARRAY(inst, nxp_rf_dlma_tx, PN7160_RF_BLOCK_MAX)                                 \
	PN7160_RF_ARRAY(inst, nxp_rf_rext_rssi, 4)                                                 \
	PN7160_RF_ARRAY(inst, nxp_rf_rfld, 6)                                                      \
	PN7160_RF_ARRAY(inst, nxp_rf_nfcld, 4)                                                     \
	PN7160_RF_ARRAY(inst, nxp_rf_dpc, 87)

/*
 * One device for instance @p inst. nxp,clock is kept as its enum index;
 * nxp,txldo-config as the VUP field value it names, 1 for "cfg1" and 2 for
 * "cfg2" (UM11495 Table 98), so its enum index plus one.
 */
#define PN7160_DEFINE(inst)                                                                        \
	PN7160_SUPPLY(inst)                                                                        \
	PN7160_STANDBY(inst)                                                                       \
	PN7160_DET(inst)                                                                           \
	PN7160_RF_ARRAYS(inst)                                                                     \
	COND_CODE_1(DT_INST_ON_BUS(inst, i2c), (PN7160_BUS_I2C(inst)), (PN7160_BUS_SPI(inst)))                                                                                \
	static const struct pn7160_config pn7160_config_##inst = {                                 \
		.nci = {.desc = &pn7160_desc},                                                     \
		.bus = PN7160_BUS_CFG(inst),                                                       \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
		.ven = GPIO_DT_SPEC_INST_GET(inst, ven_gpios),                                     \
		.dwl_req = GPIO_DT_SPEC_INST_GET_OR(inst, dwl_req_gpios, {0}),                     \
		.clock = DT_INST_ENUM_IDX_OR(inst, nxp_clock, -1),                                 \
		.txldo = DT_INST_ENUM_IDX_OR(inst, nxp_txldo_config, -1) + 1,                      \
		.vdd_up_uv = DT_INST_PROP_OR(inst, nxp_vdd_up_microvolt, 0),                       \
		.standby_ms = DT_INST_PROP(inst, nxp_standby_timeout_ms),                          \
		.standby_disable = DT_INST_PROP(inst, nxp_standby_disable),                        \
		.rf =                                                                              \
			{                                                                          \
				[PN7160_RF_DLMA_CTRL] = PN7160_RF_DECL(inst, nxp_rf_dlma_ctrl),    \
				[PN7160_RF_DLMA_RSSI] = PN7160_RF_DECL(inst, nxp_rf_dlma_rssi),    \
				[PN7160_RF_DLMA_TX] = PN7160_RF_DECL(inst, nxp_rf_dlma_tx),        \
				[PN7160_RF_REXT_RSSI] = PN7160_RF_DECL(inst, nxp_rf_rext_rssi),    \
				[PN7160_RF_RFLD] = PN7160_RF_DECL(inst, nxp_rf_rfld),              \
				[PN7160_RF_NFCLD] = PN7160_RF_DECL(inst, nxp_rf_nfcld),            \
				[PN7160_RF_DPC] = PN7160_RF_DECL(inst, nxp_rf_dpc),                \
			},                                                                         \
		.det_declared = PN7160_DET_DECLARED(inst),                                         \
		.det = PN7160_DET_VALUES(inst),                                                    \
	};                                                                                         \
	static struct pn7160_data pn7160_data_##inst;                                              \
	PM_DEVICE_DT_INST_DEFINE(inst, pn7160_pm_action);                                          \
	DEVICE_DT_INST_DEFINE(inst, pn7160_init, PM_DEVICE_DT_INST_GET(inst), &pn7160_data_##inst, \
			      &pn7160_config_##inst, POST_KERNEL,                                  \
			      CONFIG_NFC_STACK_PN7160_INIT_PRIORITY, PN7160_API(inst));

DT_INST_FOREACH_STATUS_OKAY(PN7160_DEFINE)
