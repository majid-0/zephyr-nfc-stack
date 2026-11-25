/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.2-4.2.5, Figures 17, 18;
 *          NFC Forum NCI 2.0 sections 3.4.2, 3.4.3
 */

/*
 * The PN7160's I2C transport: a packet goes as it is, with no framing
 * (UM11495 section 4.2.2); a read takes the 3 header bytes, then the
 * payload length they give (UM11495 section 4.2.5).
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/logging/log.h>

#include "nci.h"
#include "pn7160_bus.h"
#include "pn7160_priv.h"

LOG_MODULE_DECLARE(nfcs_l0_pn7160, CONFIG_NFC_STACK_PN7160_LOG_LEVEL);

int pn7160_i2c_ready(const struct device *dev)
{
	const struct pn7160_config *cfg = dev->config;

	if (!i2c_is_ready_dt(&cfg->bus.i2c)) {
		LOG_ERR("%s: I2C bus not ready", dev->name);
		return -ENODEV;
	}

	return pn7160_pins_ready(dev);
}

int pn7160_i2c_write(const struct device *dev, const uint8_t *pkt, size_t len)
{
	const struct pn7160_config *cfg = dev->config;
	int ret;

	ret = i2c_write_dt(&cfg->bus.i2c, pkt, len);
	if (ret < 0) {
		/*
		 * The chip NACKs a packet it has no room for, and wants it again
		 * whole (UM11495 section 4.2.3); the I2C API does not tell a NACK
		 * from another failure.
		 */
		LOG_DBG("%s: I2C write failed (%d); taken as refused", dev->name, ret);
		return -EAGAIN;
	}

	return 0;
}

int pn7160_i2c_read(const struct device *dev, uint8_t *pkt, size_t *len)
{
	const struct pn7160_config *cfg = dev->config;
	size_t payload;
	int ret;

	/* Split read: header, STOP, payload, STOP. UM11495 section 4.2.5, Figure 18. */
	ret = i2c_read_dt(&cfg->bus.i2c, pkt, NFCS_NCI_HDR_LEN);
	if (ret < 0) {
		LOG_ERR("%s: I2C header read failed: %d", dev->name, ret);
		return -EIO;
	}

	payload = pkt[2];
	if (payload > 0U) {
		ret = i2c_read_dt(&cfg->bus.i2c, &pkt[NFCS_NCI_HDR_LEN], payload);
		if (ret < 0) {
			LOG_ERR("%s: I2C payload read failed: %d", dev->name, ret);
			return -EIO;
		}
	}

	*len = NFCS_NCI_HDR_LEN + payload;

	return 0;
}
