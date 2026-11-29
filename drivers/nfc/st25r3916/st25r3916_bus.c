/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 sections 4.3.3, 4.4.17; ST DS13541 Rev 11 sections 4.3.3, 4.4.16
 */

/*
 * SPI frames of the ST25R3916 and ST25R3916B.
 *
 * Every frame starts with a header of one or two bytes that this file builds
 * on the stack: the mode byte, preceded by the Register space-B access
 * command when the register is in space B, or by the Test access command for
 * a test register. The payload is the caller's buffer,
 * sent or filled in place as the second buffer of the same transfer, so no
 * payload is ever copied. While the chip clocks data out on a read, the bytes
 * it returns during the header are thrown away.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/util.h>

#include "st25r3916_bus.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* Longest header: the space B or test access prefix and a register mode byte. */
#define HDR_MAX_LEN 2

/*
 * Send the header, then the caller's bytes, in one frame. With no payload
 * (a direct command) the frame is the header alone.
 */
static int bus_write(const struct device *dev, uint8_t *hdr, size_t hdr_len, const uint8_t *data,
		     size_t len)
{
	const struct st25r3916_config *cfg = dev->config;
	const struct spi_buf tx_buf[] = {
		{.buf = hdr, .len = hdr_len},
		/* The SPI API takes a mutable pointer; a write only reads it. */
		{.buf = (void *)data, .len = len},
	};
	const struct spi_buf_set tx = {
		.buffers = tx_buf,
		.count = (len > 0U) ? ARRAY_SIZE(tx_buf) : 1U,
	};
	int ret;

	ret = spi_write_dt(&cfg->bus, &tx);
	if (ret < 0) {
		LOG_ERR("SPI write, mode 0x%02x: %d", hdr[hdr_len - 1], ret);
		return -EIO;
	}

	return 0;
}

/* Send the header, then clock the chip's answer into the caller's buffer. */
static int bus_read(const struct device *dev, uint8_t *hdr, size_t hdr_len, uint8_t *data,
		    size_t len)
{
	const struct st25r3916_config *cfg = dev->config;
	const struct spi_buf tx_buf[] = {
		{.buf = hdr, .len = hdr_len},
	};
	const struct spi_buf rx_buf[] = {
		/* Nothing useful comes back while the header goes out. */
		{.buf = NULL, .len = hdr_len},
		{.buf = data, .len = len},
	};
	const struct spi_buf_set tx = {.buffers = tx_buf, .count = ARRAY_SIZE(tx_buf)};
	const struct spi_buf_set rx = {.buffers = rx_buf, .count = ARRAY_SIZE(rx_buf)};
	int ret;

	ret = spi_transceive_dt(&cfg->bus, &tx, &rx);
	if (ret < 0) {
		LOG_ERR("SPI read, mode 0x%02x: %d", hdr[hdr_len - 1], ret);
		return -EIO;
	}

	return 0;
}

/*
 * Check that @p len registers from @p reg exist in one space. Returns the
 * header length written to @p hdr, or -EINVAL.
 */
static int reg_header(uint16_t reg, size_t len, uint8_t mode, uint8_t hdr[HDR_MAX_LEN])
{
	uint16_t addr = reg & ST25R3916_SPI_ADDR_MASK;
	size_t n = 0;

	if ((reg & ~(ST25R3916_RS_B | ST25R3916_SPI_ADDR_MASK)) != 0U) {
		return -EINVAL;
	}

	if ((len == 0U) || (len > ((size_t)ST25R3916_REG_COUNT - (size_t)addr))) {
		return -EINVAL;
	}

	/* A space B access is the space-B command, then the ordinary mode byte. */
	if ((reg & ST25R3916_RS_B) != 0U) {
		hdr[n++] = ST25R3916_CMD_REGISTER_SPACE_B_ACCESS;
	}
	hdr[n++] = mode | (uint8_t)addr;

	return (int)n;
}

int st25r3916_reg_read_burst(const struct device *dev, uint16_t reg, uint8_t *buf, size_t len)
{
	uint8_t hdr[HDR_MAX_LEN];
	int hdr_len;

	hdr_len = reg_header(reg, len, ST25R3916_SPI_REG_READ, hdr);
	if (hdr_len < 0) {
		return hdr_len;
	}

	__ASSERT_NO_MSG(dev != NULL);
	__ASSERT_NO_MSG(buf != NULL);

	return bus_read(dev, hdr, (size_t)hdr_len, buf, len);
}

int st25r3916_reg_write_burst(const struct device *dev, uint16_t reg, const uint8_t *buf,
			      size_t len)
{
	uint8_t hdr[HDR_MAX_LEN];
	int hdr_len;

	hdr_len = reg_header(reg, len, ST25R3916_SPI_REG_WRITE, hdr);
	if (hdr_len < 0) {
		return hdr_len;
	}

	__ASSERT_NO_MSG(dev != NULL);
	__ASSERT_NO_MSG(buf != NULL);

	return bus_write(dev, hdr, (size_t)hdr_len, buf, len);
}

int st25r3916_reg_update(const struct device *dev, uint16_t reg, uint8_t mask, uint8_t val)
{
	uint8_t old;
	uint8_t new;
	int ret;

	ret = st25r3916_reg_read(dev, reg, &old);
	if (ret < 0) {
		return ret;
	}

	new = (uint8_t)((old & (uint8_t)~mask) | (val & mask));
	if (new == old) {
		return 0;
	}

	return st25r3916_reg_write(dev, reg, new);
}

int st25r3916_cmd(const struct device *dev, uint8_t cmd)
{
	uint8_t hdr[1] = {cmd};

	/* Direct command codes are the bytes whose top two bits are both set. */
	if ((cmd & ST25R3916_SPI_CMD) != ST25R3916_SPI_CMD) {
		return -EINVAL;
	}

	__ASSERT_NO_MSG(dev != NULL);

	return bus_write(dev, hdr, sizeof(hdr), NULL, 0);
}

int st25r3916_test_write(const struct device *dev, uint8_t addr, uint8_t val)
{
	uint8_t hdr[HDR_MAX_LEN];

	if ((addr & ~ST25R3916_SPI_ADDR_MASK) != 0U) {
		return -EINVAL;
	}

	__ASSERT_NO_MSG(dev != NULL);

	/*
	 * Test access chained with an ordinary register write in one frame
	 * (DS12484 section 4.4.17; DS13541 section 4.4.16).
	 */
	hdr[0] = ST25R3916_CMD_TEST_ACCESS;
	hdr[1] = ST25R3916_SPI_REG_WRITE | addr;

	return bus_write(dev, hdr, sizeof(hdr), &val, 1);
}

int st25r3916_fifo_load(const struct device *dev, const uint8_t *buf, size_t len)
{
	uint8_t hdr[1] = {ST25R3916_SPI_FIFO_LOAD};

	if ((len == 0U) || (len > ST25R3916_FIFO_SIZE)) {
		return -EINVAL;
	}

	__ASSERT_NO_MSG(dev != NULL);
	__ASSERT_NO_MSG(buf != NULL);

	return bus_write(dev, hdr, sizeof(hdr), buf, len);
}

int st25r3916_fifo_read(const struct device *dev, uint8_t *buf, size_t len)
{
	uint8_t hdr[1] = {ST25R3916_SPI_FIFO_READ};

	if ((len == 0U) || (len > ST25R3916_FIFO_SIZE)) {
		return -EINVAL;
	}

	__ASSERT_NO_MSG(dev != NULL);
	__ASSERT_NO_MSG(buf != NULL);

	return bus_read(dev, hdr, sizeof(hdr), buf, len);
}

int st25r3916_pt_memory_load(const struct device *dev, enum st25r3916_pt_area area,
			     const uint8_t *buf, size_t len)
{
	uint8_t hdr[1];
	size_t max_len;

	/* Each area has its own load mode, which starts at the area's first location. */
	switch (area) {
	case ST25R3916_PT_AREA_A_CONFIG:
		hdr[0] = ST25R3916_SPI_PT_MEMORY_LOAD_A_CONFIG;
		max_len = ST25R3916_PT_MEMORY_A_CONFIG_LEN;
		break;
	case ST25R3916_PT_AREA_F_CONFIG:
		hdr[0] = ST25R3916_SPI_PT_MEMORY_LOAD_F_CONFIG;
		max_len = ST25R3916_PT_MEMORY_F_CONFIG_LEN;
		break;
	case ST25R3916_PT_AREA_TSN:
		hdr[0] = ST25R3916_SPI_PT_MEMORY_LOAD_TSN;
		max_len = ST25R3916_PT_MEMORY_TSN_LEN;
		break;
	default:
		return -EINVAL;
	}

	/* The chip would carry on into the next area; stop at the end of this one. */
	if ((len == 0U) || (len > max_len)) {
		return -EINVAL;
	}

	__ASSERT_NO_MSG(dev != NULL);
	__ASSERT_NO_MSG(buf != NULL);

	return bus_write(dev, hdr, sizeof(hdr), buf, len);
}
