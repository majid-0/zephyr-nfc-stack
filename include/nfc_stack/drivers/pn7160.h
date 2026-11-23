/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP PN7160/PN7161 data sheet Rev 4.2 sections 6.1, 7, 11.1.2.1, Table 2;
 *          NXP UM11495 Rev 1.8 sections 6.2, 13.2.1, Table 35
 */

/*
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
 * Not done here, by design: firmware download (DWL_REQ is held inactive,
 * UM11495 section 13.2.1), the WKUP_REQ and CLK_REQ pins.
 */

#ifndef NFC_STACK_DRIVERS_PN7160_H_
#define NFC_STACK_DRIVERS_PN7160_H_

#include <stdint.h>

#include <zephyr/device.h>

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_PN7160_H_ */
