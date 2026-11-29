/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.3.1, 4.5 (Tables 58 to 65)
 */

/*
 * Interrupt service of the ST25R3916 and ST25R3916B.
 *
 * The chip has four interrupt status registers and four mask registers. Its
 * IRQ pin is high while a status bit that is not masked is set, and a status
 * register clears when it is read. This service reads all four in one frame,
 * collects what it read, and lets the caller wait for chosen interrupts.
 *
 * An interrupt is named by one bit of a 32-bit interrupt word: the Main
 * interrupt register in bits 7:0, Timer and NFC in 15:8, Error and wake-up in
 * 23:16 and Passive target in 31:24, each register's bit n at bit n of its
 * byte. The mask registers use the same layout.
 *
 * Private to the chip layer. The GPIO callback only gives a semaphore; every
 * SPI frame is sent from the calling thread. No call here may come from an
 * interrupt, and only one thread may be inside the chip layer at a time; that
 * includes a thread that suspends or resumes the device.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_IRQ_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_IRQ_H_

#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>

#include "st25r3916_reg.h"

/** Place a bit of one interrupt register in the interrupt word. */
#define ST25R3916_IRQ_MAIN(bit)      ((uint32_t)(bit))
#define ST25R3916_IRQ_TIMER_NFC(bit) ((uint32_t)(bit) << 8)
#define ST25R3916_IRQ_ERROR_WUP(bit) ((uint32_t)(bit) << 16)
#define ST25R3916_IRQ_PT(bit)        ((uint32_t)(bit) << 24)

/** The oscillator is stable. */
#define ST25R3916_IRQ_OSC  ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_OSC)
/** A direct command that takes time has finished. */
#define ST25R3916_IRQ_DCT  ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_DCT)
/** The transmission has ended. */
#define ST25R3916_IRQ_TXE  ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_TXE)
/** A reception has started. */
#define ST25R3916_IRQ_RXS  ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXS)
/** The reception has ended. */
#define ST25R3916_IRQ_RXE  ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE)
/** A bit collision was seen in the answer. */
#define ST25R3916_IRQ_COL  ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_COL)
/** The No-response timer ran out. */
#define ST25R3916_IRQ_NRE  ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_NRE)
/** The answer's CRC is wrong. */
#define ST25R3916_IRQ_CRC  ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_CRC)
/** The answer has a parity error. */
#define ST25R3916_IRQ_PAR  ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_PAR)
/** Framing error that did not damage the data. */
#define ST25R3916_IRQ_ERR2 ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_ERR2)
/** Framing error that damaged the data. */
#define ST25R3916_IRQ_ERR1 ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_ERR1)
/** Wake-up mode: the amplitude measurement differs from its reference. DS12484 Table 64. */
#define ST25R3916_IRQ_WAM  ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_WAM)
/** Wake-up mode: the phase measurement differs from its reference. DS12484 Table 64. */
#define ST25R3916_IRQ_WPH  ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_WPH)

/**
 * @brief Set up the semaphore and the GPIO interrupt on the IRQ pin.
 *
 * Called once from device init, after the pin is configured as an input.
 * Sends nothing to the chip.
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO if the GPIO driver refuses the callback or the interrupt.
 */
int st25r3916_irq_init(const struct device *dev);

/**
 * @brief Choose which interrupts raise the IRQ pin.
 *
 * Writes the four mask registers in one frame: an interrupt in @p irqs is
 * unmasked, every other one is masked. Reserved mask bits are written 0.
 * Status bits already set are kept; unmasking one of them raises the pin.
 *
 * @param dev  Chip device.
 * @param irqs Interrupt word of the interrupts to enable; 0 masks them all.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_irq_set_enabled(const struct device *dev, uint32_t irqs);

/**
 * @brief Forget every interrupt that has happened so far.
 *
 * Reads the four status registers, which clears them in the chip, and drops
 * what this service had collected. A wait that follows sees only interrupts
 * that happen after this call.
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_irq_clear(const struct device *dev);

/**
 * @brief Wait until the chip has reported at least one of some interrupts.
 *
 * Returns at once if one of @p irqs was collected earlier. Otherwise waits
 * for the IRQ pin, reads the status registers, and repeats until one of
 * @p irqs shows up or the time is over. The pin is level-driven, so after
 * each read the service reads again while the pin is still high: back to
 * back up to ST25R3916_IRQ_MAX_READS times in a row, then once every
 * ST25R3916_IRQ_REREAD_US (less often, up to ST25R3916_IRQ_REREAD_MAX_US,
 * while the reads find nothing) until the time is over. A pin that stays high
 * while the reads find bits (a source that sets again as fast as it is read)
 * is no fault: it is logged once per episode, with what the reads found, and
 * the wait goes on. A pin that stays high while every read finds nothing does
 * not follow the chip (DS13541 section 4.3.1): after ST25R3916_IRQ_STUCK_MS
 * of that, counted across waits, the wait returns -EIO.
 *
 * The interrupts returned in @p seen are consumed. Other interrupts read
 * along the way stay collected for a later wait. The status registers also
 * report masked interrupts, so @p irqs may name an interrupt that is not
 * enabled; it is then seen only when an enabled one makes the service read.
 *
 * @param dev     Chip device.
 * @param irqs    Interrupt word of the interrupts to wait for; not 0.
 * @param timeout How long to wait. K_NO_WAIT reads while the pin is high, at most
 *                ST25R3916_IRQ_MAX_READS times.
 * @param seen    Where the interrupts of @p irqs that happened go; not 0 on
 *                success, untouched otherwise.
 *
 * @retval 0 if at least one of @p irqs happened.
 * @retval -EINVAL if @p irqs is 0.
 * @retval -EAGAIN if the time is over and none happened. Nothing is consumed.
 * @retval -EIO on a bus error, if the pin cannot be read, or if it stayed high
 *         with nothing read for ST25R3916_IRQ_STUCK_MS.
 */
int st25r3916_irq_wait(const struct device *dev, uint32_t irqs, k_timeout_t timeout,
		       uint32_t *seen);

/**
 * @brief As st25r3916_irq_wait(), but ended by the holder's abort mark.
 *
 * Checks the mark (st25r3916_abort_marked()) before each sleep and after
 * each wake-up, before it looks at the interrupts; st25r3916_abort() gives
 * the semaphore this wait sleeps on. For the waits of a frame only.
 *
 * @param dev     Chip device.
 * @param irqs    As st25r3916_irq_wait().
 * @param timeout As st25r3916_irq_wait().
 * @param seen    As st25r3916_irq_wait().
 *
 * @retval -ECANCELED if the mark is set. Nothing is consumed.
 * @retval otherwise as st25r3916_irq_wait().
 */
int st25r3916_irq_wait_abortable(const struct device *dev, uint32_t irqs, k_timeout_t timeout,
				 uint32_t *seen);

/**
 * @brief Read the status registers once, whatever the IRQ pin shows.
 *
 * For a caller that has to know what the chip reported, masked interrupts
 * included, after a wait ran out: the status registers report masked
 * interrupts too (section 4.3.1). What is read joins what was collected, the
 * interrupts of @p irqs are consumed and returned, and the others stay
 * collected for a later wait.
 *
 * Thread only, never from an interrupt. It blocks for one SPI transfer and
 * does not wait for the chip.
 *
 * @param dev  Chip device.
 * @param irqs Interrupt word of the interrupts to take.
 * @param seen Where the interrupts of @p irqs collected so far go; 0 if none.
 *             Untouched on a bus error.
 *
 * @retval 0 on success, also when none of @p irqs was set.
 * @retval -EIO on a bus error.
 */
int st25r3916_irq_poll(const struct device *dev, uint32_t irqs, uint32_t *seen);

/**
 * @brief Read the status registers once and say which of some interrupts are pending.
 *
 * As st25r3916_irq_poll(), but nothing is consumed: what is read joins what
 * was collected, and a later wait still returns it. For a caller that must
 * know what came before a command that clears the status registers or the
 * FIFO.
 *
 * @param dev     Chip device.
 * @param irqs    Interrupt word of the interrupts to look at.
 * @param pending Where those of @p irqs collected so far go; 0 if none.
 *                Untouched on a bus error.
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_irq_pending(const struct device *dev, uint32_t irqs, uint32_t *pending);

/**
 * @brief Add interrupts to what was collected, as if read from the chip.
 *
 * For an event the caller learned another way (a register that shows it)
 * and that a later wait must still return. Bits that name no interrupt of
 * the chip are dropped. Sends nothing to the chip.
 *
 * @param dev  Chip device.
 * @param irqs Interrupt word of the interrupts to add.
 */
void st25r3916_irq_post(const struct device *dev, uint32_t irqs);

/**
 * Reads in a row with the pin still high, back to back, before a wait reads
 * at the slower rate of ST25R3916_IRQ_REREAD_US. A chosen bound, not a chip
 * value.
 */
#define ST25R3916_IRQ_MAX_READS 8U

/**
 * Time between two reads of a wait once the pin stayed high for
 * ST25R3916_IRQ_MAX_READS reads, in microseconds, rounded up to whole ticks.
 * A chosen value, not a chip value: short against a frame at 106 kbit/s,
 * long against one status read.
 */
#define ST25R3916_IRQ_REREAD_US 100

/**
 * The longest time between two such reads, in microseconds. While the reads
 * find nothing (a pin that does not follow the chip) the time doubles from
 * ST25R3916_IRQ_REREAD_US up to this; a read that finds a bit sets it back.
 * A chosen value, not a chip value.
 */
#define ST25R3916_IRQ_REREAD_MAX_US 1000

/**
 * How long, in milliseconds, the IRQ pin may stay high while every read of
 * the status registers finds nothing before a wait reports -EIO. The pin goes
 * low once the bits that raised it are read (DS13541 section 4.3.1), so such
 * a pin does not follow the chip: a stuck line. Counted across waits, from the
 * first read that found nothing with the pin high past ST25R3916_IRQ_MAX_READS,
 * until a read finds a bit or the pin is low. A chosen value, not a chip
 * value: far above any frame, so a pin slow to fall is not taken for a fault.
 */
#define ST25R3916_IRQ_STUCK_MS 1000

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_IRQ_H_ */
