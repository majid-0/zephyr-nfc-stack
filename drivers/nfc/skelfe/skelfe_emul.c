/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is skelfe_reg.h)
 */

/*
 * SKELETON: the emulated skelfe (skelfe_emul.h). A port keeps the shape:
 * the bus face (an spi_emul_api), the chip's state under one spin lock, the
 * interrupt line driven from that state after every change, timed events on
 * a timer, a far end a test scripts, and a violation counter for every rule
 * of the data sheet the host breaks. PORT marks what a real chip changes.
 */

#define DT_DRV_COMPAT vnd_skelfe

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/spi_emul.h>
#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/util.h>

#include "skelfe_emul.h"
#include "skelfe_reg.h"

/* Air time of one bit at 106 kbit/s, rounded up to whole microseconds (skelfe_reg.h). */
#define EMUL_BIT_US 10U

/* Registers the emulator keeps, by address. */
#define EMUL_REGS 0x10U

struct skelfe_emul_cfg {
	struct gpio_dt_spec irq;
};

struct skelfe_emul_data {
	const struct emul *target;
	struct k_spinlock lock;
	struct k_timer timer;

	/* The chip. */
	uint8_t reg[EMUL_REGS];
	bool osc;
	bool field;
	bool busy;
	uint8_t irq;
	uint8_t tx[SKELFE_FIFO_SIZE];
	size_t tx_len;
	uint8_t rx[SKELFE_FIFO_SIZE];
	size_t rx_len;
	size_t rx_pos;
	/* What the timer delivers when it expires. */
	uint8_t due_irq;
	uint8_t due_stat;
	size_t due_bits;
	uint16_t due_coll;
	uint8_t due_data[SKELFE_FIFO_SIZE];

	/* The far end. */
	struct skelfe_emul_answer queue[SKELFE_EMUL_QUEUE_LEN];
	size_t q_head;
	size_t q_count;
	struct skelfe_emul_sent sent[SKELFE_EMUL_SENT_LEN];
	size_t sent_total;
	bool ext_field;
	int fail_err;
	/* The next SPI transfer blocks on @p unhold until skelfe_emul_unhold(). */
	bool hold;
	struct k_sem unhold;

	/* Counters. */
	uint32_t transfers;
	uint32_t violations;
	const char *first_violation;
};

static void violate(struct skelfe_emul_data *data, const char *what)
{
	if (data->violations == 0U) {
		data->first_violation = what;
	}
	data->violations++;
}

static uint16_t reg16(const struct skelfe_emul_data *data, uint8_t addr)
{
	return (uint16_t)(data->reg[addr] | ((uint16_t)data->reg[addr + 1U] << 8));
}

static void set16(struct skelfe_emul_data *data, uint8_t addr, uint16_t v)
{
	data->reg[addr] = (uint8_t)(v & 0xFFU);
	data->reg[addr + 1U] = (uint8_t)(v >> 8);
}

static void pin_update(const struct emul *target)
{
	const struct skelfe_emul_cfg *cfg = target->cfg;
	struct skelfe_emul_data *data = target->data;

	(void)gpio_emul_input_set(cfg->irq.port, cfg->irq.pin, (data->irq != 0U) ? 1 : 0);
}

static void clear_rx(struct skelfe_emul_data *data)
{
	data->rx_len = 0U;
	data->rx_pos = 0U;
	set16(data, SKELFE_REG_RXBITS, 0U);
	set16(data, SKELFE_REG_COLLPOS, 0U);
	data->reg[SKELFE_REG_RXSTAT] = 0U;
}

static void stop(struct skelfe_emul_data *data)
{
	(void)k_timer_stop(&data->timer);
	data->busy = false;
	data->tx_len = 0U;
	clear_rx(data);
}

/* The timer: the answer ends, or the waiting time runs out. Interrupt context. */
static void timer_expired(struct k_timer *timer)
{
	struct skelfe_emul_data *data = CONTAINER_OF(timer, struct skelfe_emul_data, timer);
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	if (data->busy) {
		data->busy = false;
		data->rx_len = MIN(DIV_ROUND_UP(data->due_bits, 8U), SKELFE_FIFO_SIZE);
		memcpy(data->rx, data->due_data, data->rx_len);
		data->rx_pos = 0U;
		set16(data, SKELFE_REG_RXBITS, (uint16_t)data->due_bits);
		set16(data, SKELFE_REG_COLLPOS, data->due_coll);
		data->reg[SKELFE_REG_RXSTAT] = data->due_stat;
		data->irq |= data->due_irq;
	}
	k_spin_unlock(&data->lock, key);
	pin_update(data->target);
}

static uint32_t fwt_us(const struct skelfe_emul_data *data)
{
	return (uint32_t)(((uint64_t)reg16(data, SKELFE_REG_FWT) * SKELFE_FWT_UNIT_FC * 1000000U) /
			  SKELFE_FC_HZ);
}

/* Whether the bit count fits the frame options (skelfe_reg.h). PORT: the chip's own rules. */
static bool frame_ok(uint8_t opts, size_t bits)
{
	bool crc = (opts & (SKELFE_FRAME_TX_CRC | SKELFE_FRAME_RX_CRC)) != 0U;

	if ((opts & SKELFE_FRAME_SHORT) != 0U) {
		return !crc && ((opts & SKELFE_FRAME_SDD) == 0U) && (bits >= 1U) && (bits <= 7U);
	}
	if ((opts & SKELFE_FRAME_SDD) != 0U) {
		return !crc && ((opts & SKELFE_FRAME_NO_RX) == 0U) && (bits >= 16U) &&
		       (bits <= 48U);
	}
	return (bits >= 8U) && ((bits % 8U) == 0U);
}

/* SKELFE_CMD_TRANSCEIVE: record the frame, take the far end's answer, time its end. */
static void transceive(struct skelfe_emul_data *data)
{
	uint8_t opts = data->reg[SKELFE_REG_FRAME];
	size_t bits = reg16(data, SKELFE_REG_TXBITS);
	struct skelfe_emul_answer a = {.kind = SKELFE_EMUL_SILENT};
	struct skelfe_emul_sent *s;
	uint32_t tx_us = (uint32_t)bits * EMUL_BIT_US;
	uint32_t at_us;

	if (data->busy) {
		violate(data, "a second frame started while one is under way");
		return;
	}
	if ((data->reg[SKELFE_REG_MODE] != SKELFE_MODE_POLL_A_106) || !data->field) {
		violate(data, "a frame sent without poll mode or field");
		return;
	}
	if (!frame_ok(opts, bits) || (DIV_ROUND_UP(bits, 8U) > data->tx_len)) {
		violate(data, "a bit count that does not fit the frame options or the FIFO");
		return;
	}
	if (((opts & SKELFE_FRAME_NO_RX) == 0U) && (reg16(data, SKELFE_REG_FWT) == 0U)) {
		violate(data, "a frame sent without a frame waiting time");
		return;
	}

	s = &data->sent[data->sent_total % SKELFE_EMUL_SENT_LEN];
	s->opts = opts;
	s->tx_bits = bits;
	s->fwt_fc = (uint32_t)reg16(data, SKELFE_REG_FWT) * SKELFE_FWT_UNIT_FC;
	memcpy(s->tx, data->tx, DIV_ROUND_UP(bits, 8U));
	data->sent_total++;

	data->tx_len = 0U;
	clear_rx(data);
	data->busy = true;
	data->due_irq = SKELFE_IRQ_DONE;
	data->due_stat = 0U;
	data->due_bits = 0U;
	data->due_coll = 0U;

	if ((opts & SKELFE_FRAME_NO_RX) != 0U) {
		k_timer_start(&data->timer, K_USEC(tx_us), K_NO_WAIT);
		return;
	}
	if (data->q_count > 0U) {
		a = data->queue[data->q_head];
		data->q_head = (data->q_head + 1U) % SKELFE_EMUL_QUEUE_LEN;
		data->q_count--;
	}

	switch (a.kind) {
	case SKELFE_EMUL_SILENT:
	case SKELFE_EMUL_LATE:
		data->due_irq = SKELFE_IRQ_TIMEOUT;
		k_timer_start(&data->timer, K_USEC(tx_us + fwt_us(data)), K_NO_WAIT);
		return;
	case SKELFE_EMUL_HOLD:
		/* Ends with SKELFE_CMD_STOP only. */
		return;
	default:
		break;
	}

	data->due_bits = a.bits;
	memcpy(data->due_data, a.data, MIN(DIV_ROUND_UP(a.bits, 8U), SKELFE_FIFO_SIZE));
	if (DIV_ROUND_UP(a.bits, 8U) > SKELFE_FIFO_SIZE) {
		data->due_irq |= SKELFE_IRQ_OVERFLOW;
	}
	switch (a.kind) {
	case SKELFE_EMUL_CRC_BAD:
		/* The chip checks CRC_A only when asked, and an answer below 8 bits has none. */
		if (((opts & SKELFE_FRAME_RX_CRC) != 0U) && (a.bits >= 8U)) {
			data->due_stat = SKELFE_RXSTAT_CRC;
		}
		break;
	case SKELFE_EMUL_PARITY_BAD:
		data->due_stat = SKELFE_RXSTAT_PARITY;
		break;
	case SKELFE_EMUL_FRAMING_BAD:
		data->due_stat = SKELFE_RXSTAT_FRAMING;
		break;
	case SKELFE_EMUL_COLLISION:
		data->due_stat = SKELFE_RXSTAT_COLL;
		data->due_coll = a.coll_pos;
		break;
	default:
		break;
	}
	at_us = tx_us + a.delay_us + (uint32_t)a.bits * EMUL_BIT_US;
	if (a.delay_us > (SKELFE_RX_MAX_MS * 1000U)) {
		/* The chip ends a reception that goes on too long (skelfe_reg.h). */
		at_us = tx_us + (SKELFE_RX_MAX_MS * 1000U);
		data->due_stat = SKELFE_RXSTAT_FRAMING;
		data->due_bits = 0U;
		data->due_irq = SKELFE_IRQ_DONE;
	}
	if (data->due_stat != 0U) {
		data->due_irq |= SKELFE_IRQ_ERR;
	}
	k_timer_start(&data->timer, K_USEC(at_us), K_NO_WAIT);
}

static void command(struct skelfe_emul_data *data, uint8_t cmd)
{
	switch (cmd) {
	case SKELFE_CMD_TRANSCEIVE:
		transceive(data);
		break;
	case SKELFE_CMD_STOP:
		stop(data);
		break;
	case SKELFE_CMD_FIELD_ON:
		if (data->reg[SKELFE_REG_MODE] == SKELFE_MODE_NONE) {
			violate(data, "field on without a mode");
		} else if (data->ext_field) {
			/* Collision avoidance found another field: ours stays off. */
			data->field = false;
			data->irq |= SKELFE_IRQ_EXT_FIELD;
		} else {
			data->field = true;
			data->irq |= SKELFE_IRQ_FIELD;
		}
		break;
	case SKELFE_CMD_FIELD_OFF:
		if (data->busy) {
			violate(data, "field off while a frame is under way");
		}
		stop(data);
		data->field = false;
		break;
	case SKELFE_CMD_RESET:
		stop(data);
		data->field = false;
		data->irq = 0U;
		memset(&data->reg[SKELFE_REG_MODE], 0, EMUL_REGS - SKELFE_REG_MODE);
		break;
	default:
		violate(data, "an unknown code written to CMD");
		break;
	}
}

static uint8_t reg_value(struct skelfe_emul_data *data, uint8_t addr)
{
	uint8_t v;

	switch (addr) {
	case SKELFE_REG_ID:
		return SKELFE_ID_VALUE;
	case SKELFE_REG_CTRL:
		return data->osc ? SKELFE_CTRL_OSC_EN : 0U;
	case SKELFE_REG_STATUS:
		return (data->osc ? SKELFE_STATUS_OSC_OK : 0U) |
		       (data->field ? SKELFE_STATUS_FIELD : 0U) |
		       (data->busy ? SKELFE_STATUS_BUSY : 0U);
	case SKELFE_REG_IRQ:
		v = data->irq;
		data->irq = 0U;
		return v;
	case SKELFE_REG_FIFO:
		if (data->rx_pos >= data->rx_len) {
			violate(data, "FIFO read past the answer");
			return 0U;
		}
		return data->rx[data->rx_pos++];
	default:
		return (addr < EMUL_REGS) ? data->reg[addr] : 0U;
	}
}

static void reg_store(struct skelfe_emul_data *data, uint8_t addr, uint8_t v)
{
	switch (addr) {
	case SKELFE_REG_ID:
	case SKELFE_REG_STATUS:
	case SKELFE_REG_IRQ:
	case SKELFE_REG_RXSTAT:
	case SKELFE_REG_RXBITS:
	case SKELFE_REG_RXBITS + 1U:
	case SKELFE_REG_COLLPOS:
	case SKELFE_REG_COLLPOS + 1U:
		violate(data, "write to a read-only register");
		return;
	case SKELFE_REG_CTRL:
		data->osc = (v & SKELFE_CTRL_OSC_EN) != 0U;
		if (!data->osc) {
			/* PORT: what the chip loses with its oscillator. Here: field and command.
			 */
			stop(data);
			data->field = false;
		}
		return;
	case SKELFE_REG_CMD:
		command(data, v);
		return;
	case SKELFE_REG_FIFO:
		if (data->busy) {
			violate(data, "FIFO write while a frame is under way");
		} else if (data->tx_len >= SKELFE_FIFO_SIZE) {
			violate(data, "FIFO write past its size");
		} else {
			data->tx[data->tx_len++] = v;
		}
		return;
	default:
		if (addr >= EMUL_REGS) {
			violate(data, "write to an unknown address");
			return;
		}
		if (data->busy) {
			violate(data, "configuration written while a frame is under way");
		}
		data->reg[addr] = v;
		return;
	}
}

static int skelfe_emul_io(const struct emul *target, const struct spi_config *config,
			  const struct spi_buf_set *tx_bufs, const struct spi_buf_set *rx_bufs)
{
	struct skelfe_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	size_t pos = 0U;
	uint8_t first = 0U;
	uint8_t addr;
	bool read;
	int err;

	ARG_UNUSED(config);
	if (data->hold) {
		/* A chip that takes its time: the transfer waits, the lock is not held. */
		data->hold = false;
		k_spin_unlock(&data->lock, key);
		(void)k_sem_take(&data->unhold, K_FOREVER);
		key = k_spin_lock(&data->lock);
	}
	data->transfers++;
	if (data->fail_err != 0) {
		err = data->fail_err;
		data->fail_err = 0;
		k_spin_unlock(&data->lock, key);
		return err;
	}
	if ((tx_bufs == NULL) || (tx_bufs->count == 0U) || (tx_bufs->buffers[0].len == 0U)) {
		violate(data, "SPI frame without an address byte");
		k_spin_unlock(&data->lock, key);
		return 0;
	}
	first = *(const uint8_t *)tx_bufs->buffers[0].buf;
	addr = first & SKELFE_ADDR_MASK;
	read = (first & SKELFE_SPI_READ) != 0U;
	if (!data->osc && (addr != SKELFE_REG_ID) && (addr != SKELFE_REG_CTRL) &&
	    (addr != SKELFE_REG_STATUS)) {
		violate(data, "access while the oscillator is off");
	}

	if (read) {
		/* Byte 0 of the frame is the address; the data follow. */
		for (size_t b = 0U; (rx_bufs != NULL) && (b < rx_bufs->count); b++) {
			uint8_t *buf = rx_bufs->buffers[b].buf;

			for (size_t i = 0U; i < rx_bufs->buffers[b].len; i++, pos++) {
				uint8_t v;

				if (pos == 0U) {
					continue;
				}
				v = reg_value(data, addr);
				if (buf != NULL) {
					buf[i] = v;
				}
				if (addr != SKELFE_REG_FIFO) {
					addr++;
				}
			}
		}
	} else {
		for (size_t b = 0U; b < tx_bufs->count; b++) {
			const uint8_t *buf = tx_bufs->buffers[b].buf;

			for (size_t i = 0U; i < tx_bufs->buffers[b].len; i++, pos++) {
				if (pos == 0U) {
					continue;
				}
				reg_store(data, addr, (buf != NULL) ? buf[i] : 0U);
				if (addr != SKELFE_REG_FIFO) {
					addr++;
				}
			}
		}
	}
	k_spin_unlock(&data->lock, key);
	pin_update(target);
	return 0;
}

static const struct spi_emul_api skelfe_emul_spi_api = {
	.io = skelfe_emul_io,
};

void skelfe_emul_far_reset(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);

	data->q_head = 0U;
	data->q_count = 0U;
	data->sent_total = 0U;
	data->ext_field = false;
	data->fail_err = 0;
	data->hold = false;
	k_sem_reset(&data->unhold);
	k_spin_unlock(&data->lock, key);
}

int skelfe_emul_answer(const struct emul *target, const struct skelfe_emul_answer *answer)
{
	struct skelfe_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	int ret = -ENOMEM;

	if (data->q_count < SKELFE_EMUL_QUEUE_LEN) {
		data->queue[(data->q_head + data->q_count) % SKELFE_EMUL_QUEUE_LEN] = *answer;
		data->q_count++;
		ret = 0;
	}
	k_spin_unlock(&data->lock, key);
	return ret;
}

size_t skelfe_emul_sent_count(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	return data->sent_total;
}

bool skelfe_emul_sent(const struct emul *target, size_t i, struct skelfe_emul_sent *out)
{
	struct skelfe_emul_data *data = target->data;
	k_spinlock_key_t key = k_spin_lock(&data->lock);
	bool kept = (i < data->sent_total) && ((data->sent_total - i) <= SKELFE_EMUL_SENT_LEN);

	if (kept) {
		*out = data->sent[i % SKELFE_EMUL_SENT_LEN];
	}
	k_spin_unlock(&data->lock, key);
	return kept;
}

void skelfe_emul_hold(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	data->hold = true;
}

void skelfe_emul_unhold(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	data->hold = false;
	k_sem_give(&data->unhold);
}

void skelfe_emul_external_field(const struct emul *target, bool present)
{
	struct skelfe_emul_data *data = target->data;

	data->ext_field = present;
}

void skelfe_emul_fail_next(const struct emul *target, int err)
{
	struct skelfe_emul_data *data = target->data;

	data->fail_err = err;
}

uint32_t skelfe_emul_transfers(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	return data->transfers;
}

uint32_t skelfe_emul_violations(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	return data->violations;
}

const char *skelfe_emul_violation(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	return (data->first_violation != NULL) ? data->first_violation : "";
}

bool skelfe_emul_field_on(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	return data->field;
}

bool skelfe_emul_osc_on(const struct emul *target)
{
	struct skelfe_emul_data *data = target->data;

	return data->osc;
}

static int skelfe_emul_init(const struct emul *target, const struct device *parent)
{
	struct skelfe_emul_data *data = target->data;

	ARG_UNUSED(parent);
	data->target = target;
	k_timer_init(&data->timer, timer_expired, NULL);
	k_sem_init(&data->unhold, 0, 1);
	return 0;
}

#define SKELFE_EMUL_DEFINE(inst)                                                                   \
	static struct skelfe_emul_data skelfe_emul_data_##inst;                                    \
	static const struct skelfe_emul_cfg skelfe_emul_cfg_##inst = {                             \
		.irq = GPIO_DT_SPEC_INST_GET(inst, irq_gpios),                                     \
	};                                                                                         \
	EMUL_DT_INST_DEFINE(inst, skelfe_emul_init, &skelfe_emul_data_##inst,                      \
			    &skelfe_emul_cfg_##inst, &skelfe_emul_spi_api, NULL)

DT_INST_FOREACH_STATUS_OKAY(SKELFE_EMUL_DEFINE)
