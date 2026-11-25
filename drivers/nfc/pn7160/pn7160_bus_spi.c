/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.3.1-4.3.5, Table 7, Figures 19-22;
 *          NFC Forum NCI 2.0 sections 3.4.2, 3.4.3
 */

/*
 * The PN7160's SPI transport. Every transaction starts with a direction
 * byte (UM11495 section 4.3.2, Table 7). A write is refused when the first
 * byte the chip sends back is not 0xFF (UM11495 section 4.3.3, Figure 20).
 * A read keeps chip select low from the direction byte to the last payload
 * byte, with one direction byte (UM11495 section 4.3.5, Figure 22).
 *
 * This transport has run only against the emulated chip, not on a PN7160.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>

#include "nci.h"
#include "pn7160_bus.h"
#include "pn7160_priv.h"

LOG_MODULE_DECLARE(nfcs_l0_pn7160, CONFIG_NFC_STACK_PN7160_LOG_LEVEL);

int pn7160_spi_ready(const struct device *dev)
{
	const struct pn7160_config *cfg = dev->config;

	if (!spi_is_ready_dt(&cfg->bus.spi)) {
		LOG_ERR("%s: SPI bus or chip select not ready", dev->name);
		return -ENODEV;
	}

	return pn7160_pins_ready(dev);
}

int pn7160_spi_write(const struct device *dev, const uint8_t *pkt, size_t len)
{
	const struct pn7160_config *cfg = dev->config;
	uint8_t dir = PN7160_SPI_DIR_WRITE;
	uint8_t first = 0U;
	/* The SPI API takes no const buffer, so the packet goes out from a copy. */
	uint8_t out[NFCS_NCI_PKT_MAX];
	const struct spi_buf tx[] = {
		{.buf = &dir, .len = 1U},
		{.buf = out, .len = len},
	};
	const struct spi_buf rx[] = {
		{.buf = &first, .len = 1U},
	};
	const struct spi_buf_set tx_set = {.buffers = tx, .count = ARRAY_SIZE(tx)};
	const struct spi_buf_set rx_set = {.buffers = rx, .count = ARRAY_SIZE(rx)};
	int ret;

	if (len > sizeof(out)) {
		LOG_DBG("%s: SPI write of %zu bytes, at most %zu", dev->name, len, sizeof(out));
		return -EMSGSIZE;
	}
	(void)memcpy(out, pkt, len);

	ret = spi_transceive_dt(&cfg->bus.spi, &tx_set, &rx_set);
	if (ret < 0) {
		LOG_ERR("%s: SPI write failed: %d", dev->name, ret);
		return -EIO;
	}

	if (first != PN7160_SPI_IDLE) {
		LOG_DBG("%s: SPI write refused (0x%02x)", dev->name, first);
		return -EAGAIN;
	}

	return 0;
}

int pn7160_spi_read(const struct device *dev, uint8_t *pkt, size_t *len)
{
	const struct pn7160_config *cfg = dev->config;
	uint8_t dir = PN7160_SPI_DIR_READ;
	const struct spi_buf tx[] = {
		{.buf = &dir, .len = 1U},
	};
	const struct spi_buf rx_hdr[] = {
		{.buf = NULL, .len = 1U},
		{.buf = pkt, .len = NFCS_NCI_HDR_LEN},
	};
	const struct spi_buf_set tx_set = {.buffers = tx, .count = ARRAY_SIZE(tx)};
	const struct spi_buf_set rx_hdr_set = {.buffers = rx_hdr, .count = ARRAY_SIZE(rx_hdr)};
	size_t payload;
	int ret;

	/*
	 * Direction byte and header, chip select held low after it and the bus
	 * kept (SPI_LOCK_ON) until spi_release(), so that no other device's
	 * transfer comes while the chip is selected; the payload is read with
	 * the same configuration, which owns the lock.
	 */
	ret = spi_transceive(cfg->bus.spi.bus, &cfg->bus.spi_hold, &tx_set, &rx_hdr_set);
	if (ret < 0) {
		LOG_ERR("%s: SPI header read failed: %d", dev->name, ret);
		(void)spi_release(cfg->bus.spi.bus, &cfg->bus.spi_hold);
		return -EIO;
	}

	payload = pkt[2];
	if (payload == 0U) {
		/* Chip select rises: the packet is read. */
		ret = spi_release(cfg->bus.spi.bus, &cfg->bus.spi_hold);
		if (ret < 0) {
			LOG_ERR("%s: SPI release failed: %d", dev->name, ret);
			return -EIO;
		}
	} else {
		const struct spi_buf rx_payload[] = {
			{.buf = &pkt[NFCS_NCI_HDR_LEN], .len = payload},
		};
		const struct spi_buf_set rx_payload_set = {.buffers = rx_payload,
							   .count = ARRAY_SIZE(rx_payload)};

		ret = spi_read(cfg->bus.spi.bus, &cfg->bus.spi_hold, &rx_payload_set);
		/* Chip select rises and the bus is given back. */
		(void)spi_release(cfg->bus.spi.bus, &cfg->bus.spi_hold);
		if (ret < 0) {
			LOG_ERR("%s: SPI payload read failed: %d", dev->name, ret);
			return -EIO;
		}
	}

	*len = NFCS_NCI_HDR_LEN + payload;

	return 0;
}
