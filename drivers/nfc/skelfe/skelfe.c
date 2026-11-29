/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is skelfe_reg.h)
 */

/*
 * SKELETON: the chip layer of a register-level front end on SPI, with an IRQ
 * pin and device power management (doc/porting.md, "Front-end path", steps 1 and 3).
 *
 * To start a port: copy drivers/nfc/skelfe/ to drivers/nfc/<chip>/, rename
 * skelfe and SKELFE to the chip, replace skelfe_reg.h with the chip's
 * registers, and rewrite what each PORT comment names from the data sheet.
 * The layer includes nothing of the stack; its interface is
 * <nfc_stack/drivers/skelfe.h>.
 */

#define DT_DRV_COMPAT vnd_skelfe

#include <errno.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>

#include <nfc_stack/drivers/skelfe.h>

#include "skelfe_reg.h"

/* After the Zephyr headers it renames on Zephyr 4.4 (doc/porting.md, "Common to both paths"). */
#include <nfc_stack/compat.h>

LOG_MODULE_REGISTER(nfcs_l0_skelfe, CONFIG_NFC_STACK_SKELFE_LOG_LEVEL);

/* PORT: the SPI mode of the chip. skelfe_reg.h: mode 0, MSB first. */
#define SKELFE_SPI_OPERATION (SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB)

/* Steps of the oscillator poll in skelfe_open(), in microseconds. Chosen. */
#define OSC_POLL_US 50U

/* Air time of one bit at 106 kbit/s: 128 carrier periods, rounded up to whole microseconds. */
#define BIT_US 10U

BUILD_ASSERT(SKELFE_FIFO_SIZE == SKELFE_MAX_FRAME);
BUILD_ASSERT(SKELFE_FWT_FC_MAX == (SKELFE_FWT_MAX * SKELFE_FWT_UNIT_FC));

struct skelfe_config {
	struct spi_dt_spec spi;
	struct gpio_dt_spec irq;
};

struct skelfe_data {
	const struct device *dev;
	struct gpio_callback irq_cb;
	/* Given by the IRQ pin and by skelfe_wake(); the owner waits on it. */
	struct k_sem wake;
	bool (*aborted)(const void *ctx);
	const void *ctx;
	/* skelfe_open() succeeded and skelfe_close() has not run since. */
	bool open;
};

/* Register access. PORT: the chip's SPI frame (skelfe_reg.h). */

static int spi_regs_get(const struct device *dev, uint8_t addr, uint8_t *buf, size_t len)
{
	const struct skelfe_config *cfg = dev->config;
	uint8_t cmd = (uint8_t)((addr & SKELFE_ADDR_MASK) | SKELFE_SPI_READ);
	const struct spi_buf tx = {.buf = &cmd, .len = 1U};
	const struct spi_buf rx[2] = {{.buf = NULL, .len = 1U}, {.buf = buf, .len = len}};
	const struct spi_buf_set txs = {.buffers = &tx, .count = 1U};
	const struct spi_buf_set rxs = {.buffers = rx, .count = 2U};

	return (spi_transceive_dt(&cfg->spi, &txs, &rxs) == 0) ? 0 : -EIO;
}

static int spi_regs_put(const struct device *dev, uint8_t addr, const uint8_t *buf, size_t len)
{
	const struct skelfe_config *cfg = dev->config;
	uint8_t cmd = (uint8_t)(addr & SKELFE_ADDR_MASK);
	const struct spi_buf tx[2] = {{.buf = &cmd, .len = 1U}, {.buf = (void *)buf, .len = len}};
	const struct spi_buf_set txs = {.buffers = tx, .count = 2U};

	return (spi_write_dt(&cfg->spi, &txs) == 0) ? 0 : -EIO;
}

static int reg_get(const struct device *dev, uint8_t addr, uint8_t *val)
{
	return spi_regs_get(dev, addr, val, 1U);
}

static int reg_set(const struct device *dev, uint8_t addr, uint8_t val)
{
	return spi_regs_put(dev, addr, &val, 1U);
}

static int command(const struct device *dev, uint8_t cmd)
{
	return reg_set(dev, SKELFE_REG_CMD, cmd);
}

/* Interrupt context: wake the owner, nothing else. */
static void irq_callback(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	struct skelfe_data *data = CONTAINER_OF(cb, struct skelfe_data, irq_cb);

	ARG_UNUSED(port);
	ARG_UNUSED(pins);
	k_sem_give(&data->wake);
}

void skelfe_wake(const struct device *dev)
{
	struct skelfe_data *data = dev->data;

	k_sem_give(&data->wake);
}

static bool abort_pending(const struct skelfe_data *data)
{
	return (data->aborted != NULL) && data->aborted(data->ctx);
}

/*
 * Wait until the chip raises one of @p want, the abort is pending, or @p end.
 * The interrupt bits read on the way are or-ed into @p seen. Every wake,
 * spurious or not, reads the chip once: the pin may have risen before the
 * wait began.
 */
static int wait_irq(const struct device *dev, uint8_t want, k_timepoint_t end, uint8_t *seen)
{
	struct skelfe_data *data = dev->data;
	uint8_t irq;

	for (;;) {
		if (reg_get(dev, SKELFE_REG_IRQ, &irq) != 0) {
			return -EIO;
		}
		*seen |= irq;
		if ((*seen & want) != 0U) {
			return 0;
		}
		if (abort_pending(data)) {
			return -ECANCELED;
		}
		if (k_sem_take(&data->wake, sys_timepoint_timeout(end)) != 0) {
			/* Once more: the interrupt may have come with the end of the wait. */
			if (reg_get(dev, SKELFE_REG_IRQ, &irq) != 0) {
				return -EIO;
			}
			*seen |= irq;
			return ((*seen & want) != 0U) ? 0 : -ETIMEDOUT;
		}
	}
}

/* End the command, clear the receiver and the interrupts: the chip quiet, field as it was. */
static int quiet(const struct device *dev)
{
	uint8_t irq;
	int ret = command(dev, SKELFE_CMD_STOP);

	if (ret == 0) {
		ret = reg_get(dev, SKELFE_REG_IRQ, &irq);
	}
	return ret;
}

int skelfe_open(const struct device *dev, bool (*aborted)(const void *ctx), const void *ctx)
{
	struct skelfe_data *data = dev->data;
	uint8_t val = 0U;
	uint32_t waited = 0U;
	int ret;

	if (!device_is_ready(dev)) {
		return -ENODEV;
	}
	/* PORT: the holder took the runtime PM reference before this call (rf_skelfe.c). */
	data->aborted = aborted;
	data->ctx = ctx;
	k_sem_reset(&data->wake);

	/* PORT: the chip's wake-up sequence. Here: oscillator on, wait until stable. */
	ret = reg_set(dev, SKELFE_REG_CTRL, SKELFE_CTRL_OSC_EN);
	while (ret == 0) {
		ret = reg_get(dev, SKELFE_REG_STATUS, &val);
		if ((ret != 0) || ((val & SKELFE_STATUS_OSC_OK) != 0U)) {
			break;
		}
		if (waited >= SKELFE_OSC_START_US) {
			LOG_ERR("%s: oscillator not stable after %u us", dev->name, waited);
			ret = -EIO;
			break;
		}
		k_busy_wait(OSC_POLL_US);
		waited += OSC_POLL_US;
	}
	if (ret == 0) {
		ret = skelfe_reset(dev);
	}
	if (ret != 0) {
		(void)reg_set(dev, SKELFE_REG_CTRL, 0U);
		return -EIO;
	}
	data->open = true;
	return 0;
}

int skelfe_close(const struct device *dev)
{
	struct skelfe_data *data = dev->data;
	int ret;
	int ret2;

	if (!data->open) {
		return 0;
	}
	ret = skelfe_reset(dev);
	ret2 = reg_set(dev, SKELFE_REG_CTRL, 0U);
	data->open = false;
	data->aborted = NULL;
	k_sem_reset(&data->wake);
	return ((ret == 0) && (ret2 == 0)) ? 0 : -EIO;
}

int skelfe_reset(const struct device *dev)
{
	struct skelfe_data *data = dev->data;
	uint8_t irq;
	int ret = command(dev, SKELFE_CMD_RESET);

	if (ret == 0) {
		ret = reg_get(dev, SKELFE_REG_IRQ, &irq);
	}
	k_sem_reset(&data->wake);
	return ret;
}

int skelfe_mode_poll_a(const struct device *dev)
{
	return reg_set(dev, SKELFE_REG_MODE, SKELFE_MODE_POLL_A_106);
}

int skelfe_field(const struct device *dev, bool on)
{
	uint8_t seen = 0U;
	int ret;

	if (!on) {
		return command(dev, SKELFE_CMD_FIELD_OFF);
	}
	ret = command(dev, SKELFE_CMD_FIELD_ON);
	if (ret != 0) {
		return ret;
	}
	ret = wait_irq(dev, SKELFE_IRQ_FIELD | SKELFE_IRQ_EXT_FIELD,
		       sys_timepoint_calc(K_MSEC(SKELFE_FIELD_ON_MS)), &seen);
	if ((ret == 0) && ((seen & SKELFE_IRQ_EXT_FIELD) != 0U)) {
		return -EAGAIN;
	}
	if (ret == -ECANCELED) {
		/* Leave the field as it was: off. */
		(void)command(dev, SKELFE_CMD_FIELD_OFF);
		(void)quiet(dev);
	} else if (ret == -ETIMEDOUT) {
		LOG_ERR("%s: field on: no answer from the chip", dev->name);
		(void)command(dev, SKELFE_CMD_FIELD_OFF);
		ret = -EIO;
	} else {
		/* 0 or -EIO. */
	}
	return ret;
}

static uint16_t get16(const uint8_t *b)
{
	return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

/* The answer: its length, damage and bytes. @p irq holds SKELFE_IRQ_DONE. */
static int read_answer(const struct device *dev, struct skelfe_frame *frame, uint8_t irq)
{
	uint8_t stat = 0U;
	uint8_t b[2];
	size_t bits;
	size_t bytes;
	int ret;

	ret = spi_regs_get(dev, SKELFE_REG_RXBITS, b, sizeof(b));
	if (ret != 0) {
		return ret;
	}
	bits = get16(b);
	if ((irq & SKELFE_IRQ_OVERFLOW) != 0U) {
		LOG_DBG("answer longer than the FIFO");
		return -EMSGSIZE;
	}
	bytes = DIV_ROUND_UP(bits, 8U);
	if (bytes > frame->rx_cap) {
		LOG_DBG("answer of %zu bits, room for %zu bytes", bits, frame->rx_cap);
		return -EMSGSIZE;
	}
	if (bytes > 0U) {
		ret = spi_regs_get(dev, SKELFE_REG_FIFO, frame->rx, bytes);
		if (ret != 0) {
			return ret;
		}
	}
	frame->rx_bits = bits;
	if ((irq & SKELFE_IRQ_ERR) == 0U) {
		return 0;
	}

	ret = reg_get(dev, SKELFE_REG_RXSTAT, &stat);
	if (ret != 0) {
		return ret;
	}
	/* PORT: map the chip's damage bits. Here they are the same bits. */
	frame->rx_status =
		stat & (SKELFE_RX_PARITY | SKELFE_RX_CRC_ERR | SKELFE_RX_FRAMING | SKELFE_RX_COLL);
	if ((stat & SKELFE_RXSTAT_COLL) != 0U) {
		ret = spi_regs_get(dev, SKELFE_REG_COLLPOS, b, sizeof(b));
		if (ret != 0) {
			return ret;
		}
		frame->coll_pos = get16(b);
	}
	return -EBADMSG;
}

int skelfe_transceive(const struct device *dev, struct skelfe_frame *frame)
{
	size_t tx_bytes = DIV_ROUND_UP(frame->tx_bits, 8U);
	/* FWT in the chip's units, rounded up. PORT: the chip's timer. */
	uint32_t fwt = DIV_ROUND_UP((uint64_t)frame->fwt_fc, SKELFE_FWT_UNIT_FC);
	uint8_t regs[5];
	uint8_t seen = 0U;
	k_timepoint_t end;
	uint32_t bound_us;
	int ret;

	frame->rx_bits = 0U;
	frame->rx_status = 0U;
	frame->coll_pos = 0U;
	if ((frame->flags & SKELFE_NO_RX) != 0U) {
		/* No answer: the waiting time is not read. */
		fwt = 0U;
	}
	if ((fwt != 0U) && (frame->fwt_fc > SKELFE_FWT_FC_MAX)) {
		return -EINVAL;
	}
	if (((frame->flags & SKELFE_NO_RX) == 0U) && (fwt == 0U)) {
		return -EINVAL;
	}
	if ((tx_bytes == 0U) || (tx_bytes > SKELFE_FIFO_SIZE)) {
		return -EINVAL;
	}

	/* The frame options, the bit count and the waiting time: five registers from FRAME on. */
	regs[0] = frame->flags &
		  (SKELFE_TX_CRC | SKELFE_RX_CRC | SKELFE_SHORT | SKELFE_SDD | SKELFE_NO_RX);
	regs[1] = (uint8_t)(frame->tx_bits & 0xFFU);
	regs[2] = (uint8_t)(frame->tx_bits >> 8);
	regs[3] = (uint8_t)(fwt & 0xFFU);
	regs[4] = (uint8_t)(fwt >> 8);
	ret = spi_regs_put(dev, SKELFE_REG_FRAME, regs, sizeof(regs));
	if (ret == 0) {
		ret = spi_regs_put(dev, SKELFE_REG_FIFO, frame->tx, tx_bytes);
	}
	if (ret == 0) {
		ret = command(dev, SKELFE_CMD_TRANSCEIVE);
	}
	if (ret != 0) {
		(void)quiet(dev);
		return ret;
	}

	/*
	 * Bound: the frame's air time, the waiting time, the longest answer
	 * and the transport. PORT: the chip's own limits.
	 */
	bound_us = (uint32_t)((frame->tx_bits + 16U) * BIT_US) +
		   (uint32_t)(((uint64_t)fwt * SKELFE_FWT_UNIT_FC * 1000000U) / SKELFE_FC_HZ) +
		   (SKELFE_TRANSPORT_MS * 1000U);
	end = sys_timepoint_calc(K_USEC(bound_us));
	ret = wait_irq(dev, SKELFE_IRQ_DONE | SKELFE_IRQ_TIMEOUT, end, &seen);
	if (ret == 0) {
		if ((seen & SKELFE_IRQ_DONE) != 0U) {
			ret = ((frame->flags & SKELFE_NO_RX) != 0U) ? 0
								    : read_answer(dev, frame, seen);
		} else {
			ret = -ETIMEDOUT;
		}
	} else if (ret == -ETIMEDOUT) {
		LOG_ERR("%s: transceive: the chip did not end the command", dev->name);
		ret = -EIO;
	} else {
		/* -ECANCELED or -EIO. */
	}
	if ((ret != 0) && (ret != -EBADMSG)) {
		/* -EBADMSG leaves an answer that is read already; every other error clears. */
		(void)quiet(dev);
		frame->rx_bits = 0U;
	}
	return ret;
}

static int skelfe_pm_action(const struct device *dev, enum pm_device_action action)
{
	const struct skelfe_data *data = dev->data;
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;
	int ret;

	switch (action) {
	case PM_DEVICE_ACTION_SUSPEND:
		/*
		 * PORT: refuse while the chip is in use: a counted runtime PM reference
		 * (the runtime suspend has dropped its own already), except during a
		 * delayed suspend, whose state is suspending (a get that arrives then
		 * raises the count before it waits for it), or without runtime PM the
		 * open flag.
		 */
		(void)pm_device_state_get(dev, &state);
		if (pm_device_runtime_is_enabled(dev) ? ((pm_device_runtime_usage(dev) > 0) &&
							 (state != PM_DEVICE_STATE_SUSPENDING))
						      : data->open) {
			return -EBUSY;
		}
		/* PORT: the chip's lowest power state. Here: oscillator off. */
		ret = reg_set(dev, SKELFE_REG_CTRL, 0U);
		if ((ret != 0) && (state == PM_DEVICE_STATE_SUSPENDING)) {
			/*
			 * PORT: Zephyr's delayed suspend work asserts that this action returns 0
			 * and has given the device up already, so a failed power-down is logged
			 * and the device counted suspended. The next RESUME brings the chip up
			 * from whatever state it is in: here skelfe_open() writes the oscillator
			 * on and resets the chip, whatever it was. A suspend that runs at once
			 * returns its error.
			 */
			LOG_ERR("%s: delayed suspend failed: %d; the device is counted suspended",
				dev->name, ret);
			ret = 0;
		}
		return ret;
	case PM_DEVICE_ACTION_RESUME:
		/* skelfe_open() starts the oscillator. */
		return 0;
	default:
		return -ENOTSUP;
	}
}

static int skelfe_init(const struct device *dev)
{
	const struct skelfe_config *cfg = dev->config;
	struct skelfe_data *data = dev->data;
	uint8_t id = 0U;
	int ret;

	data->dev = dev;
	(void)k_sem_init(&data->wake, 0, 1);

	if (!spi_is_ready_dt(&cfg->spi) || !gpio_is_ready_dt(&cfg->irq)) {
		LOG_ERR("%s: SPI bus or IRQ GPIO controller not ready", dev->name);
		return -ENODEV;
	}
	/* PORT: how the chip tells it is there. */
	ret = reg_get(dev, SKELFE_REG_ID, &id);
	if ((ret != 0) || (id != SKELFE_ID_VALUE)) {
		LOG_ERR("%s: identity 0x%02x, not 0x%02x (%d)", dev->name, id, SKELFE_ID_VALUE,
			ret);
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(&cfg->irq, GPIO_INPUT);
	if (ret == 0) {
		gpio_init_callback(&data->irq_cb, irq_callback, BIT(cfg->irq.pin));
		ret = gpio_add_callback_dt(&cfg->irq, &data->irq_cb);
	}
	if (ret == 0) {
		ret = gpio_pin_interrupt_configure_dt(&cfg->irq, GPIO_INT_EDGE_TO_ACTIVE);
	}
	if (ret != 0) {
		LOG_ERR("%s: IRQ pin: %d", dev->name, ret);
		return ret;
	}
	return pm_device_driver_init(dev, skelfe_pm_action);
}

#define SKELFE_DEFINE(inst)                                                                        \
	static const struct skelfe_config skelfe_config_##inst = {                                 \
		.spi = SPI_DT_SPEC_INST_GET(inst, SKELFE_SPI_OPERATION),                           \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
	};                                                                                         \
	static struct skelfe_data skelfe_data_##inst;                                              \
	PM_DEVICE_DT_INST_DEFINE(inst, skelfe_pm_action);                                          \
	DEVICE_DT_INST_DEFINE(inst, skelfe_init, PM_DEVICE_DT_INST_GET(inst), &skelfe_data_##inst, \
			      &skelfe_config_##inst, POST_KERNEL,                                  \
			      CONFIG_NFC_STACK_SKELFE_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(SKELFE_DEFINE)
