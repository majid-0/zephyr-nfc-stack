/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.3.1, 4.3.3, 4.5 (Tables 58 to 65)
 */

/*
 * Interrupt service of the ST25R3916 and ST25R3916B.
 *
 * The GPIO callback only gives a semaphore. Every status read happens in the
 * waiting thread. The chip keeps its IRQ pin high while an unmasked status
 * bit is set, but the GPIO interrupt fires on the edge, so the semaphore says
 * only that the pin went high at some time. The wait therefore trusts the pin
 * level, not the semaphore: it reads the status registers while the pin is
 * high and sleeps only while it is low.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/clock.h>
#include <zephyr/sys/util.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* Four status registers and four mask registers, one byte each. */
#define IRQ_REG_COUNT 4

/*
 * Interrupt word bits that name an interrupt on both chips. Bit 0 of the
 * Main and bit 2 of the Passive target registers are reserved on both.
 * DS12484 and DS13541 Tables 58 to 61.
 */
#define IRQ_VALID_COMMON                                                                           \
	(ST25R3916_IRQ_MAIN(ST25R3916_BIT_M_OSC | ST25R3916_BIT_M_WL | ST25R3916_BIT_M_RXS |       \
			    ST25R3916_BIT_M_RXE | ST25R3916_BIT_M_TXE | ST25R3916_BIT_M_COL |      \
			    ST25R3916_BIT_M_RX_REST) |                                             \
	 ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_M_DCT | ST25R3916_BIT_M_NRE | ST25R3916_BIT_M_GPE | \
				 ST25R3916_BIT_M_EON | ST25R3916_BIT_M_EOF | ST25R3916_BIT_M_CAC | \
				 ST25R3916_BIT_M_CAT | ST25R3916_BIT_M_NFCT) |                     \
	 ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_M_CRC | ST25R3916_BIT_M_PAR |                       \
				 ST25R3916_BIT_M_ERR2 | ST25R3916_BIT_M_ERR1 |                     \
				 ST25R3916_BIT_M_WT | ST25R3916_BIT_M_WAM | ST25R3916_BIT_M_WPH) | \
	 ST25R3916_IRQ_PT(ST25R3916_BIT_M_PPON2 | ST25R3916_BIT_M_SL_WL | ST25R3916_BIT_M_APON |   \
			  ST25R3916_BIT_M_RXE_PTA | ST25R3916_BIT_M_WU_F |                         \
			  ST25R3916_BIT_M_WU_A_STAR | ST25R3916_BIT_M_WU_A))

/*
 * Bit 0 of the Error and wake-up registers is the capacitive wake-up on the
 * ST25R3916 and reserved on the ST25R3916B. DS12484 Tables 60 and 64; DS13541
 * Tables 60 and 64.
 */
#define IRQ_VALID_ST25R3916_ONLY ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_M_WCAP)

/* Interrupt word bits that exist on the chip this device drives. */
static uint32_t irq_valid(const struct device *dev)
{
	const struct st25r3916_config *cfg = dev->config;

	if (cfg->ic_type == ST25R3916_IC_TYPE_ST25R3916) {
		return IRQ_VALID_COMMON | IRQ_VALID_ST25R3916_ONLY;
	}

	return IRQ_VALID_COMMON;
}

/* Interrupt context: note the time and wake the waiting thread, nothing else. */
static void irq_pin_callback(const struct device *port, struct gpio_callback *cb,
			     gpio_port_pins_t pins)
{
	struct st25r3916_data *data = CONTAINER_OF(cb, struct st25r3916_data, irq_cb);

	ARG_UNUSED(port);
	ARG_UNUSED(pins);

	(void)atomic_set(&data->irq_edge, (atomic_val_t)k_cycle_get_32());
	k_sem_give(&data->irq_sem);
}

/*
 * Read the four status registers in one frame; the chip clears each one as
 * it is read (section 4.3.1). What was read joins what was collected and
 * goes to @p word. Reserved bits are dropped.
 */
static int irq_read_word(const struct device *dev, uint32_t *word)
{
	struct st25r3916_data *data = dev->data;
	uint8_t buf[IRQ_REG_COUNT];
	uint32_t read;
	int ret;

	/* The status registers are at consecutive addresses, read with auto-increment. */
	ret = st25r3916_reg_read_burst(dev, ST25R3916_REG_MAIN_INTERRUPT, buf, sizeof(buf));
	if (ret < 0) {
		return ret;
	}

	/* The Main interrupt register is the first byte and goes to bits 7:0. */
	read = sys_get_le32(buf) & irq_valid(dev);
	if (((read & ~data->irq_collected) & ST25R3916_IRQ_RXE) != 0U) {
		/* The edge that woke this read, or an earlier one: see st25r3916_data. */
		data->rxe_cyc = (uint32_t)atomic_get(&data->irq_edge);
	}
	data->irq_collected |= read;
	*word = read;

	return 0;
}

/* irq_read_word() for a caller that needs only what was collected. */
static int irq_read(const struct device *dev)
{
	uint32_t word;

	return irq_read_word(dev, &word);
}

/*
 * The sleep before the next read once the pin stayed high past
 * ST25R3916_IRQ_MAX_READS reads: @p step_us, or what is left of the wait if
 * that is shorter.
 */
static k_timeout_t reread_timeout(k_timepoint_t end, uint32_t step_us)
{
	k_timeout_t left = sys_timepoint_timeout(end);
	k_ticks_t step = (k_ticks_t)k_us_to_ticks_ceil64(step_us);

	if (K_TIMEOUT_EQ(left, K_FOREVER) || (left.ticks > step)) {
		return K_TICKS(step);
	}
	return left;
}

/*
 * A read past ST25R3916_IRQ_MAX_READS with the pin still high. A read that
 * finds a bit is the chip at work: a source that sets again as it is read
 * keeps the pin high (R-9), and the wait reads on. Reads that find nothing
 * for ST25R3916_IRQ_STUCK_MS in a row, across waits, are a pin that does not
 * follow the chip, which drops it once the bits that raised it are read
 * (DS13541 section 4.3.1): -EIO.
 */
static int silent_check(const struct device *dev, uint32_t word)
{
	struct st25r3916_data *data = dev->data;

	if (word != 0U) {
		data->irq_silent = false;
		return 0;
	}
	if (!data->irq_silent) {
		data->irq_silent = true;
		data->irq_silent_end = sys_timepoint_calc(K_MSEC(ST25R3916_IRQ_STUCK_MS));
		return 0;
	}
	if (sys_timepoint_expired(data->irq_silent_end)) {
		LOG_ERR("%s: IRQ pin high for %u ms with nothing in the status registers: the "
			"line does not follow the chip",
			dev->name, (unsigned int)ST25R3916_IRQ_STUCK_MS);
		data->irq_silent = false;
		return -EIO;
	}
	return 0;
}

int st25r3916_irq_init(const struct device *dev)
{
	const struct st25r3916_config *cfg = dev->config;
	struct st25r3916_data *data = dev->data;
	int ret;

	data->dev = dev;
	data->irq_collected = 0U;
	data->irq_silent = false;
	(void)k_sem_init(&data->irq_sem, 0, 1);

	gpio_init_callback(&data->irq_cb, irq_pin_callback, BIT(cfg->irq.pin));

	ret = gpio_add_callback_dt(&cfg->irq, &data->irq_cb);
	if (ret < 0) {
		LOG_ERR("%s: IRQ pin callback: %d", dev->name, ret);
		return -EIO;
	}

	/* The pin is level-driven; the edge only wakes the thread. */
	ret = gpio_pin_interrupt_configure_dt(&cfg->irq, GPIO_INT_EDGE_TO_ACTIVE);
	if (ret < 0) {
		LOG_ERR("%s: IRQ pin interrupt: %d", dev->name, ret);
		(void)gpio_remove_callback_dt(&cfg->irq, &data->irq_cb);
		return -EIO;
	}

	return 0;
}

int st25r3916_irq_set_enabled(const struct device *dev, uint32_t irqs)
{
	uint8_t buf[IRQ_REG_COUNT];

	/*
	 * A mask bit at 1 keeps the pin low for that interrupt. Reserved bits
	 * keep their default of 0. DS12484 and DS13541 Tables 58 to 61.
	 */
	sys_put_le32(~irqs & irq_valid(dev), buf);

	/* The mask registers are at consecutive addresses, written with auto-increment. */
	return st25r3916_reg_write_burst(dev, ST25R3916_REG_MASK_MAIN_INTERRUPT, buf, sizeof(buf));
}

int st25r3916_irq_clear(const struct device *dev)
{
	struct st25r3916_data *data = dev->data;
	int ret;

	/*
	 * The semaphore is left alone: if an older edge gave it, the next
	 * wait wakes once, finds the pin low and sleeps again.
	 */
	ret = irq_read(dev);
	data->irq_collected = 0U;

	return ret;
}

int st25r3916_irq_poll(const struct device *dev, uint32_t irqs, uint32_t *seen)
{
	struct st25r3916_data *data = dev->data;
	int ret;

	__ASSERT_NO_MSG(seen != NULL);

	ret = irq_read(dev);
	if (ret < 0) {
		return ret;
	}

	*seen = data->irq_collected & irqs;
	data->irq_collected &= ~irqs;

	return 0;
}

int st25r3916_irq_pending(const struct device *dev, uint32_t irqs, uint32_t *pending)
{
	struct st25r3916_data *data = dev->data;
	int ret;

	__ASSERT_NO_MSG(pending != NULL);

	ret = irq_read(dev);
	if (ret < 0) {
		return ret;
	}

	*pending = data->irq_collected & irqs;

	return 0;
}

void st25r3916_irq_post(const struct device *dev, uint32_t irqs)
{
	struct st25r3916_data *data = dev->data;

	data->irq_collected |= irqs & irq_valid(dev);
}

static int irq_wait(const struct device *dev, uint32_t irqs, k_timeout_t timeout, uint32_t *seen,
		    bool abortable)
{
	const struct st25r3916_config *cfg = dev->config;
	struct st25r3916_data *data = dev->data;
	k_timepoint_t end;
	unsigned int reads = 0U;
	uint32_t streak = 0U;
	uint32_t step_us = ST25R3916_IRQ_REREAD_US;
	bool noted = false;
	uint32_t word;
	uint32_t hit;
	int active;
	int ret;

	if (irqs == 0U) {
		return -EINVAL;
	}

	__ASSERT_NO_MSG(seen != NULL);

	/*
	 * One deadline for the whole call, however often the thread wakes up.
	 * It is counted from the last tick, which may be almost one tick ago,
	 * so a finite wait gets one tick more and never ends early.
	 */
	if (!K_TIMEOUT_EQ(timeout, K_NO_WAIT) && !K_TIMEOUT_EQ(timeout, K_FOREVER)) {
		end = sys_timepoint_calc(K_TICKS(timeout.ticks + 1));
	} else {
		end = sys_timepoint_calc(timeout);
	}

	for (;;) {
		if (abortable && st25r3916_abort_marked(dev)) {
			return -ECANCELED;
		}

		hit = data->irq_collected & irqs;
		if (hit != 0U) {
			data->irq_collected &= ~hit;
			*seen = hit;
			return 0;
		}

		/*
		 * The pin, not the semaphore, says whether something is pending.
		 * This covers an interrupt that was pending before the call, and
		 * a bit set in a register just after the burst read it: the pin
		 * then stays high and no new edge comes.
		 */
		active = gpio_pin_get_dt(&cfg->irq);
		if (active < 0) {
			LOG_ERR("%s: IRQ pin read: %d", dev->name, active);
			return -EIO;
		}

		if (active != 0) {
			if (reads >= ST25R3916_IRQ_MAX_READS) {
				/*
				 * Still high after the reads in a row: an unmasked source
				 * sets again as fast as it is read (DS13541 section 4.3.1:
				 * the pin goes low only once every bit that raised it is
				 * read), or the pin does not follow the chip. Neither is a
				 * fault of the wait: read again at a bounded rate until the
				 * deadline. While the pin stays high no edge comes, so the
				 * semaphore cannot be what wakes the next read.
				 */
				if (!noted) {
					LOG_WRN("%s: IRQ pin high after %u status reads (read "
						"%08x, waiting for %08x); reading every %u us or "
						"less often",
						dev->name, reads, streak, irqs,
						(unsigned int)ST25R3916_IRQ_REREAD_US);
					noted = true;
				}
				if (sys_timepoint_expired(end)) {
					return -EAGAIN;
				}
				(void)k_sem_take(&data->irq_sem, reread_timeout(end, step_us));
			}

			ret = irq_read_word(dev, &word);
			if (ret < 0) {
				return ret;
			}

			/* Reads that find nothing come less often, up to the longest step. */
			if (reads >= ST25R3916_IRQ_MAX_READS) {
				step_us = (word != 0U)
						  ? ST25R3916_IRQ_REREAD_US
						  : MIN(2U * step_us, ST25R3916_IRQ_REREAD_MAX_US);
				ret = silent_check(dev, word);
				if (ret < 0) {
					return ret;
				}
			}
			streak |= word;
			if (reads < ST25R3916_IRQ_MAX_READS) {
				reads++;
			}
			continue;
		}

		reads = 0U;
		streak = 0U;
		step_us = ST25R3916_IRQ_REREAD_US;
		noted = false;
		data->irq_silent = false;

		/*
		 * The pin is low: sleep until an edge or the deadline. A wake-up
		 * from an edge that is already handled finds the pin low and
		 * sleeps again for what is left of the time.
		 */
		ret = k_sem_take(&data->irq_sem, sys_timepoint_timeout(end));
		if (ret < 0) {
			return -EAGAIN;
		}
	}
}

int st25r3916_irq_wait(const struct device *dev, uint32_t irqs, k_timeout_t timeout, uint32_t *seen)
{
	return irq_wait(dev, irqs, timeout, seen, false);
}

int st25r3916_irq_wait_abortable(const struct device *dev, uint32_t irqs, k_timeout_t timeout,
				 uint32_t *seen)
{
	return irq_wait(dev, irqs, timeout, seen, true);
}
