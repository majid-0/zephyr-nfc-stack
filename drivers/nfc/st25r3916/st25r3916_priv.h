/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.4, IC identity register
 */

/* Device structures and calls shared by the files of the chip layer. */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_PRIV_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_PRIV_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/atomic.h>

#include <nfc_stack/drivers/st25r3916.h>

/*
 * How long to wait for the oscillator after setting en. The datasheets give
 * no start-up time (DS12484 section 4.2.6; DS13541 section 4.2.5), so this
 * value is chosen, not specified. Measured on the bench,
 * nrf54lm20dk/nrf54lm20b/cpuapp with an ST25R3916B (eight resumes over four
 * runs): 517 to 582 us. The timeout stays.
 */
#define ST25R3916_OSC_START_TIMEOUT K_MSEC(100)

/*
 * How long to wait for Adjust regulators. The command takes 5 ms at most
 * (DS12484 and DS13541 section 4.4.10); the wait is twice that so that a
 * coarse system tick cannot cut it short. Measured on the bench,
 * on the same board and chip as above: 1707 to 2010 us.
 */
#define ST25R3916_ADJUST_REGULATORS_TIMEOUT K_MSEC(10)

/*
 * How long to wait for Trigger RC calibration on the ST25R3916B. DS13541
 * section 4.4.15 gives no duration, so this value is chosen, not specified.
 * Measured on the bench, on the same board and chip as above:
 * 625 to 797 us. The timeout stays.
 */
#define ST25R3916_RC_CALIBRATION_TIMEOUT K_MSEC(10)

/** Constant, per-instance configuration, from devicetree. */
/** The RF-shaping registers a node may declare (st,st25r3916-common.yaml). */
#define ST25R3916_RF_SETTING_COUNT 7

/** One RF-shaping register: its value from devicetree, if the node declares one. */
struct st25r3916_rf_setting {
	/** The register, in space A. */
	uint8_t reg;
	/** The declared value. */
	uint8_t val;
	/** The node declares it; else the register is left at its reset value. */
	bool declared;
};

struct st25r3916_config {
	/** SPI bus and chip select. */
	struct spi_dt_spec bus;
	/** The chip's IRQ output. */
	struct gpio_dt_spec irq;
	/** IC type code the node's compatible stands for: a ST25R3916_IC_TYPE_ value. */
	uint8_t ic_type;
	/** The chip's supply is 2.4 V to 3.6 V (3.3 V supply mode), not above. */
	bool supply_3v3;
	/** Use the stronger drive on the chip's digital outputs. */
	bool strong_io_drive;
	/** Receiver configuration 1 to 4, TX driver, field detector thresholds, in that order. */
	struct st25r3916_rf_setting rf[ST25R3916_RF_SETTING_COUNT];
};

/** Mutable, per-instance state. */
struct st25r3916_data {
	/** The device this state belongs to, for the GPIO callback. */
	const struct device *dev;
	/** Callback on the IRQ pin. */
	struct gpio_callback irq_cb;
	/** Given by the callback when the IRQ pin goes active. */
	struct k_sem irq_sem;
	/** Interrupts read from the chip and not yet consumed by a wait. */
	uint32_t irq_collected;
	/**
	 * The IRQ pin has stayed high with every status read finding nothing
	 * since irq_silent_end less ST25R3916_IRQ_STUCK_MS (st25r3916_irq.c); kept
	 * across waits.
	 */
	bool irq_silent;
	/** When that becomes a stuck line, valid while irq_silent is set. */
	k_timepoint_t irq_silent_end;
	/** k_cycle_get_32() when the IRQ pin last went active, written by the callback. */
	atomic_t irq_edge;
	/**
	 * irq_edge when a status read first collected I_rxe: never later than the
	 * end of that reception, as long as I_rxe is enabled (the pin cannot fall
	 * and rise again while it is set and unread); earlier when another
	 * interrupt raised the pin first.
	 */
	uint32_t rxe_cyc;
	/** The token of the user holding the chip (st25r3916_take()), NULL for none. */
	atomic_ptr_t holder;
	/**
	 * Bit 0: the holder called st25r3916_abort() (ST25R3916_ABORT_MARK).
	 * The bits above count takes and gives, so that a mark belongs to one
	 * holding only.
	 */
	atomic_t abort_state;
	/**
	 * Wake-up mode was left for an abort: the chip is in Power-down and the
	 * bring-up of a resume is owed (st25r3916_wake_up_finish()).
	 */
	bool resume_due;
	/**
	 * A delayed suspend failed, and neither did its own power-down write reach the chip: the
	 * chip may still be in Ready mode, and the next resume starts by writing Power-down.
	 */
	bool power_down_due;
	/**
	 * NFC-A listen: the passive target is ACTIVE or ACTIVE* and the automatic
	 * anticollision is off (d_106_ac_a 1, st25r3916_listen.c), so every frame
	 * is the host's; it is switched on again before the card goes back to
	 * IDLE or HALT.
	 */
	bool pt_host;
	/**
	 * Listen: rxe_cyc of the frame the next answer is for, valid while rx_window is set
	 * (st25r3916_listen.c, the reply window).
	 */
	uint32_t rx_stamp;
	/** Listen: a frame was reported and not yet answered or left. */
	bool rx_window;
	/**
	 * Listen: damage bits (CRC, parity, hard framing) read before the end of
	 * their frame and not yet reported with it. Kept across waits, so that a
	 * wait that returns another event read in the same status read does not
	 * lose them (st25r3916_listen_wait()).
	 */
	uint32_t listen_damage;
	/**
	 * The frame image (ST25R3916_FRAME_IMAGE_SIZE): the FIFO's bytes where they are not the
	 * caller's own. One buffer for uses that never overlap: a poll frame's coded NFC-V stream
	 * or NFC-F frame, built and read back inside st25r3916_poll_transceive(); a listen frame
	 * read with st25r3916_listen_read() into the buffer that st25r3916_frame_image() lends and
	 * copied out in the same call; and an NFC-F listen answer with its CRC_F, built inside
	 * st25r3916_listen_send_f(). A poll mode set ends the listen mode first
	 * (rf_st25r3916.c), and the chip has one holder.
	 */
	uint8_t image[ST25R3916_FRAME_IMAGE_SIZE];
	/** An NFC-V answer decoded from image (st25r3916_poll.c). */
	uint8_t poll_dec[ST25R3916_POLL_V_FRAME_MAX];
};

/** Bit 0 of st25r3916_data.abort_state: the holder's abort mark. */
#define ST25R3916_ABORT_MARK 1UL

/** One take or give in st25r3916_data.abort_state, above the mark. */
#define ST25R3916_HOLDING_STEP 2UL

/**
 * The count of takes and gives in st25r3916_data.abort_state: bits 1 to 30,
 * so the word stays a positive value; the count wraps after 2^30 holdings.
 */
#define ST25R3916_HOLDING_COUNT 0x7FFFFFFEUL

/**
 * @brief Whether the holder of the chip has an abort pending.
 *
 * Any context; reads one word.
 *
 * @param dev Chip device.
 *
 * @return true if st25r3916_abort() set the mark and nothing cleared it.
 */
bool st25r3916_abort_marked(const struct device *dev);

/* st25r3916_check_id() is in the public header. */

/**
 * @brief Device power management of the chip.
 *
 * The device's states map onto the chip's operation modes:
 *
 * - PM_DEVICE_ACTION_TURN_ON: the chip has just been powered, or the MCU was
 *   reset while the chip kept running. Checks that it is the chip devicetree
 *   describes and stops if it is not. Then puts it in a known state and
 *   leaves it in Power-down mode: Operation control written to 0, before Set
 *   default, because the datasheets disagree on whether Set default clears
 *   it; Set default; on the ST25R3916 the power-on test register write its
 *   datasheet asks for (DS12484 section 4.1); the MCU_CLK output and its
 *   low-frequency clock switched off; the supply mode and the I/O drive strength from devicetree,
 *   with every other bit of the two IO configuration registers at 0; every
 *   interrupt masked and cleared.
 * - PM_DEVICE_ACTION_RESUME: Power-down to Ready mode. Enables the
 *   oscillator-stable and command-finished interrupts only and forgets older
 *   ones; writes reg_s to 1 and back to 0 in two frames, while the regulators
 *   are still off; sets en and waits for the oscillator; runs Adjust
 *   regulators; on the ST25R3916B runs Trigger RC calibration. Each wait is
 *   for the chip's interrupt and has a timeout, and nothing is sent to the
 *   chip while a command runs. If a step fails the chip is put back in
 *   Power-down mode with every interrupt masked; after a command that did
 *   not report in time this is sent although the chip may still be busy,
 *   because a chip in that state is not trusted.
 * - PM_DEVICE_ACTION_SUSPEND: Ready to Power-down mode. Masks every interrupt
 *   and clears them, then writes Operation control to 0. The mode changes
 *   with the last frame, so a suspend that fails earlier leaves the chip in
 *   Ready mode. Refused while the chip is in use: with runtime PM while its
 *   usage count is above 0, without it while an owner has taken it
 *   (st25r3916_take()). A SUSPEND that Zephyr's delayed suspend work runs (the
 *   device state is suspending) never fails: Zephyr asserts that it returns 0,
 *   and counts the device suspended. If its steps fail, the failure is logged,
 *   the chip is put in Power-down mode if that can be done, and the action
 *   returns 0; the next RESUME starts by writing Power-down mode if it could not.
 *   A suspend that runs at once returns its error.
 *
 * Adjust regulators switches the chip's transmitter and receiver on while it
 * runs, so every resume drives the antenna for up to 5 ms. Apart from that
 * the field is on only between st25r3916_field_on() and
 * st25r3916_field_off() (the public header); a suspend switches it off as well.
 *
 * Suspend and resume need a thread that may sleep. Called from the idle
 * thread or an interrupt, as system-managed device PM does, they return
 * -ENOTSUP and change nothing: use runtime PM, or run the actions from a
 * thread.
 *
 * @param dev    Chip device.
 * @param action The action.
 *
 * @retval 0 on success.
 * @retval -ENOTSUP for any other action, and for SUSPEND or RESUME from a
 *         context that may not sleep.
 * @retval -EBUSY for SUSPEND while the chip is in use; nothing is changed.
 * @retval -ENODEV if TURN_ON finds another chip than devicetree describes.
 * @retval -EIO on a bus error, or if the oscillator or a command did not
 *         report in time.
 */
int st25r3916_pm_action(const struct device *dev, enum pm_device_action action);

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_PRIV_H_ */
