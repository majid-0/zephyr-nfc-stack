/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.3.3, 4.4, 4.5;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.1, 6.3, 6.4 and 6.10 (frames on
 *          air, Figure 8)
 */

/*
 * Test back door of the ST25R3916 and ST25R3916B emulator.
 *
 * The emulator sits on an emulated SPI bus and answers the chip's SPI frames.
 * Tests use these calls to look at and change its state without going through
 * the bus. None of them sends or counts a frame. They may be called from a
 * thread or an interrupt (a k_timer expiry, for example).
 *
 * An interrupt word names status bits the same way in every call here: the
 * Main interrupt register in bits 7:0, Timer and NFC interrupt in 15:8, Error
 * and wake-up interrupt in 23:16 and Passive target interrupt in 31:24, each
 * register's bit n at bit n of its byte.
 *
 * The emulator drives the node's irq-gpios line on an emulated GPIO
 * controller once the driver has made that line an input.
 *
 * A "violation" is anything the host did on the bus that the datasheets
 * forbid, leave undefined, or that the emulator does not model. The emulator
 * counts them and keeps a short reason for the last one.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include "st25r3916_reg.h"

/** Number of recent frames whose bytes the emulator keeps: enough for a whole bring-up. */
#define ST25R3916_EMUL_FRAME_LOG_DEPTH 64

/** Bytes kept per frame: a space-B prefix, a mode byte and a full FIFO. */
#define ST25R3916_EMUL_FRAME_LOG_BYTES 514

/** Number of recent direct commands the emulator keeps. */
#define ST25R3916_EMUL_CMD_LOG_DEPTH 16

/**
 * @brief Put the emulated chip back in its power-up state.
 *
 * Registers and test registers take their reset values, the FIFO and the
 * passive target memory are emptied, the oscillator is off, no command or RF
 * frame runs, and the frame log, the command log, the record of transmitted
 * frames, the queued answers, the listeners, the air log and the violation
 * count are cleared.
 * Every setting made with the calls below goes back to its default, and any
 * pending injected failure, armed interrupt or stuck pin is dropped. The IRQ
 * pin goes low.
 *
 * @param target The emulator.
 */
void st25r3916_emul_reset(const struct emul *target);

/**
 * @brief Read the stored value of a register.
 *
 * Has no side effect: an interrupt register is not cleared. A register the
 * chip does not have reads its stored value, which stays 0 unless
 * st25r3916_emul_reg_set() changed it.
 *
 * @param target The emulator.
 * @param reg    Register identifier, as in st25r3916_reg.h.
 * @param val    Where the value goes.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p reg is not a register identifier.
 */
int st25r3916_emul_reg_get(const struct emul *target, uint16_t reg, uint8_t *val);

/**
 * @brief Set the stored value of a register, whatever its access type.
 *
 * Only the stored byte changes, and the IRQ pin follows it at once: setting
 * an unmasked interrupt bit raises the pin and gives the driver an edge, as
 * st25r3916_emul_irq_raise() does, and clearing it or setting its mask bit
 * lowers the pin. Nothing else follows: setting the en bit this way does not
 * start the emulated oscillator (st25r3916_emul_make_ready() does), and no
 * command starts or stops. A register the chip does not have still reads 0
 * on the bus.
 *
 * @param target The emulator.
 * @param reg    Register identifier, as in st25r3916_reg.h.
 * @param val    The value.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p reg is not a register identifier.
 */
int st25r3916_emul_reg_set(const struct emul *target, uint16_t reg, uint8_t val);

/**
 * @brief Append bytes to the FIFO, as received data would be.
 *
 * Updates the FIFO status registers. Bytes that do not fit are dropped and
 * set the overflow flag.
 *
 * @param target The emulator.
 * @param buf    The bytes.
 * @param len    How many.
 *
 * @return Number of bytes stored.
 */
size_t st25r3916_emul_fifo_fill(const struct emul *target, const uint8_t *buf, size_t len);

/**
 * @brief Copy the FIFO contents without taking them out.
 *
 * @param target The emulator.
 * @param buf    Where the bytes go, oldest first.
 * @param size   Size of @p buf.
 *
 * @return Number of bytes in the FIFO, which may be more than @p size.
 */
size_t st25r3916_emul_fifo_peek(const struct emul *target, uint8_t *buf, size_t size);

/**
 * @brief Copy the whole passive target memory.
 *
 * @param target The emulator.
 * @param buf    Where the ST25R3916_PT_MEMORY_SIZE bytes go, location 0 first.
 */
void st25r3916_emul_pt_memory_get(const struct emul *target, uint8_t *buf);

/**
 * @brief Number of direct commands received since the last reset.
 *
 * Only commands the chip has and accepted count. A space-B prefix in front
 * of a register access is not a command here, and neither is a Test access
 * prefix in front of a register write.
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_cmd_count(const struct emul *target);

/**
 * @brief Get one recent direct command.
 *
 * @param target The emulator.
 * @param back   0 for the most recent, 1 for the one before, and so on.
 * @param cmd    Where the command byte goes.
 *
 * @retval 0 on success.
 * @retval -ENOENT if the log does not reach that far back.
 */
int st25r3916_emul_cmd_get(const struct emul *target, size_t back, uint8_t *cmd);

/**
 * @brief Number of frames received since the last reset.
 *
 * Every SPI transfer that reached the chip counts, including those that
 * caused a violation. A transfer failed with st25r3916_emul_fail() does not.
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_frame_count(const struct emul *target);

/**
 * @brief Get the bytes the host sent in one recent frame.
 *
 * @param target The emulator.
 * @param back   0 for the most recent frame, 1 for the one before, and so on.
 * @param buf    Where the bytes go.
 * @param size   Size of @p buf.
 *
 * @return Length of the frame in bytes, which may be more than @p size or
 *         than ST25R3916_EMUL_FRAME_LOG_BYTES (only that many are kept).
 * @retval -ENOENT if the log does not reach that far back.
 */
int st25r3916_emul_frame_get(const struct emul *target, size_t back, uint8_t *buf, size_t size);

/**
 * @brief Whether the oscillator was running and stable when a recent frame
 *        started.
 *
 * Stable means en set and the start-up over: the state in which the chip takes
 * FIFO and passive target memory frames and the commands that need en.
 *
 * @param target The emulator.
 * @param back   0 for the most recent frame, 1 for the one before, and so on.
 *
 * @retval 1 if it was.
 * @retval 0 if it was not.
 * @retval -ENOENT if the log does not reach that far back.
 */
int st25r3916_emul_frame_osc_stable(const struct emul *target, size_t back);

/**
 * @brief Number of violations since the last reset.
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_violations(const struct emul *target);

/**
 * @brief Short description of the last violation.
 *
 * @param target The emulator.
 *
 * @return A constant string; "none" if there was no violation.
 */
const char *st25r3916_emul_violation_reason(const struct emul *target);

/**
 * @brief Make some of the next SPI transfers fail.
 *
 * The next @p skip transfers go through as usual, then the @p count after
 * them return @p err without reaching the chip. A new call replaces the
 * previous one.
 *
 * @param target The emulator.
 * @param skip   Transfers to let through first.
 * @param count  Transfers to fail.
 * @param err    Negative error code the bus returns.
 */
void st25r3916_emul_fail(const struct emul *target, uint32_t skip, uint32_t count, int err);

/**
 * @brief Make chosen writes of one register fail on the bus.
 *
 * A test fault, not chip behaviour. The SPI transfers that write register
 * @p reg of space A, alone or in a burst that starts at a lower address,
 * with a value v for which (v & @p mask) == @p match: the next @p skip of
 * them go through, the @p count after them return -EIO without reaching the
 * chip. A new call replaces the previous one; @p count 0 cancels.
 * st25r3916_emul_reset() clears it.
 *
 * @param target The emulator.
 * @param reg    Register address in space A.
 * @param mask   Bits of the value compared.
 * @param match  Their value.
 * @param skip   Matching transfers to let through first.
 * @param count  Matching transfers to fail.
 */
void st25r3916_emul_fail_write(const struct emul *target, uint8_t reg, uint8_t mask, uint8_t match,
			       uint32_t skip, uint32_t count);

/**
 * @brief Make chosen direct commands fail on the bus.
 *
 * A test fault, not chip behaviour. The SPI transfers that are the one byte
 * @p cmd: the next @p skip go through, the @p count after them return -EIO
 * without reaching the chip. A new call replaces the previous one; @p count 0
 * cancels. st25r3916_emul_reset() clears it.
 *
 * @param target The emulator.
 * @param cmd    The direct command code.
 * @param skip   Matching transfers to let through first.
 * @param count  Matching transfers to fail.
 */
void st25r3916_emul_fail_cmd(const struct emul *target, uint8_t cmd, uint32_t skip, uint32_t count);

/**
 * @brief Make the next writes of Operation control that clear en fail.
 *
 * The next @p count SPI transfers that start with a write of Operation
 * control whose value has en clear return -EIO without reaching the chip,
 * so a suspend to Power-down fails while every other transfer goes through.
 * 0 cancels. st25r3916_emul_reset() clears it.
 *
 * @param target The emulator.
 * @param count  Such transfers to fail.
 */
void st25r3916_emul_fail_power_down(const struct emul *target, uint32_t count);

/**
 * @brief Put the chip in Ready mode at once.
 *
 * Sets en in Operation control and makes the oscillator stable, with osc_ok
 * set, as if en had been written over the bus and the start-up were over.
 * Raises no interrupt and checks nothing: the power-on test write is not
 * asked for.
 *
 * @param target The emulator.
 */
void st25r3916_emul_make_ready(const struct emul *target);

/**
 * @brief Choose how long the oscillator takes to start.
 *
 * Applies to the next time en goes from 0 to 1 over the bus. When the time is
 * over the chip sets osc_ok and I_osc. The default after a reset is 1 ms.
 *
 * @param target The emulator.
 * @param delay  The start-up time; K_NO_WAIT for a stable oscillator as soon
 *               as en is written, K_FOREVER for one that never starts.
 */
void st25r3916_emul_set_osc_delay(const struct emul *target, k_timeout_t delay);

/**
 * @brief Choose how Adjust regulators runs.
 *
 * Applies to the next accepted command. When the time is over the chip puts
 * @p display in the Regulator display register (space B, 2Ch) and sets
 * I_dct. The defaults after a reset are 2 ms and 90h.
 *
 * @param target  The emulator.
 * @param delay   How long it runs; K_NO_WAIT to finish as the frame ends,
 *                K_FOREVER for a command that never finishes.
 * @param display Value of the Regulator display register afterwards.
 */
void st25r3916_emul_set_adjust_regulators(const struct emul *target, k_timeout_t delay,
					  uint8_t display);

/**
 * @brief Choose how Trigger RC calibration runs on the ST25R3916B.
 *
 * Applies to the next command. When the time is over the chip puts @p readout
 * in bits 2:0 of the AWS time 6 register (space B, 39h) and sets I_dct. The
 * defaults after a reset are 1 ms and 03h. The ST25R3916 does not have the
 * command.
 *
 * @param target  The emulator.
 * @param delay   How long it runs; K_NO_WAIT to finish as the frame ends,
 *                K_FOREVER for a command that never finishes.
 * @param readout The calibration readout, 0 to 7.
 */
void st25r3916_emul_set_rc_calibration(const struct emul *target, k_timeout_t delay,
				       uint8_t readout);

/**
 * @brief Whether Adjust regulators or Trigger RC calibration is running.
 *
 * A command made never to finish counts as running until en is cleared or
 * Set default or Stop all activities is received. Set default or Stop all
 * activities alone in a frame also ends a command that runs normally, without
 * its result or its interrupt, though that frame is a violation.
 *
 * @param target The emulator.
 */
bool st25r3916_emul_cmd_running(const struct emul *target);

/**
 * @brief Number of frames received while a command made never to finish ran.
 *
 * Such frames are decoded and are no violation, because a host must be able
 * to recover from a chip that never reports, so this count is how a test sees
 * them. The frame that ends the command (en cleared, Set default or Stop all
 * activities) counts; frames after it do not. Also counted in
 * st25r3916_emul_frame_count(). Cleared by st25r3916_emul_reset().
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_hung_frame_count(const struct emul *target);

/**
 * @brief Set interrupt status bits, as the chip does when events happen.
 *
 * The IRQ pin rises if one of them is not masked.
 *
 * @param target The emulator.
 * @param irqs   Interrupt word of the bits to set.
 */
void st25r3916_emul_irq_raise(const struct emul *target, uint32_t irqs);

/**
 * @brief Set interrupt status bits just after their register is next read.
 *
 * Each bit is set the next time its status register is read over the bus,
 * right after the read has cleared that register, in the same frame. This
 * models an interrupt that arrives while the host reads: the IRQ pin is
 * updated only when the frame ends, so a pin that was high stays high and
 * shows no new edge.
 *
 * @param target The emulator.
 * @param irqs   Interrupt word of the bits to set; adds to bits already armed.
 */
void st25r3916_emul_irq_raise_after_read(const struct emul *target, uint32_t irqs);

/**
 * @brief Set interrupts again after each of the next reads of the status registers.
 *
 * Models a source that sets its status bit again while the host reads, so
 * that the IRQ pin stays high across reads (a field detector that chatters,
 * or events that come faster than the reads). After each read of the four
 * status registers, @p irqs are set again, @p reads times; the pin follows
 * the masks as usual. A call replaces an earlier one; 0 reads ends it.
 *
 * @param target The emulator.
 * @param irqs   Interrupt word of the bits to set again.
 * @param reads  Reads after which they are set again.
 */
void st25r3916_emul_irq_reassert(const struct emul *target, uint32_t irqs, uint32_t reads);

/**
 * @brief Hold the IRQ pin high whatever the interrupt registers say.
 *
 * @param target The emulator.
 * @param stuck  true to hold it high, false to let it follow the chip again.
 */
void st25r3916_emul_irq_pin_stuck(const struct emul *target, bool stuck);

/**
 * @brief Level the emulator drives on the IRQ pin.
 *
 * @param target The emulator.
 *
 * @return 1 for high, 0 for low.
 */
int st25r3916_emul_irq_pin_get(const struct emul *target);

/**
 * @brief Read a test register written through Test access.
 *
 * @param target The emulator.
 * @param addr   Test register address, 00h to 3Fh.
 * @param val    Where the value goes.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p addr is above 3Fh.
 */
int st25r3916_emul_test_reg_get(const struct emul *target, uint8_t addr, uint8_t *val);

/**
 * @brief Whether the power-on test write was made.
 *
 * True once test register ST25R3916_TEST_POWER_ON_ADDR has been written
 * ST25R3916_TEST_POWER_ON_VALUE since the last power-up or Set default
 * (DS12484 Rev 8 section 4.1, page 23). The ST25R3916 counts a violation
 * when en is set while this is false; the ST25R3916B keeps track but needs
 * no such write.
 *
 * @param target The emulator.
 */
bool st25r3916_emul_power_on_test_write_done(const struct emul *target);

/*
 * The reader side of the RF: the chip as an NFC-A initiator at fc/128 both
 * ways, with a scripted card on the other side of the field. A transmit
 * command sends a frame; the end of the transmission, the answer and the
 * No-response timer follow as timed events. What the card answers, and what
 * the chip reports about that answer, is set beforehand with
 * st25r3916_emul_answer_push(): the emulator plays the script and adds only
 * what the datasheets fix, such as no CRC error while the chip was told not to
 * check the CRC.
 */

/** Bytes a scripted answer can hold: more than the FIFO, so that an overflow can be scripted. */
#define ST25R3916_EMUL_ANSWER_MAX_LEN (ST25R3916_FIFO_SIZE + 8)

/** Scripted answers the emulator holds at once. */
#define ST25R3916_EMUL_ANSWER_QUEUE_DEPTH 4

/** Transmitted frames whose record the emulator keeps. */
#define ST25R3916_EMUL_RF_LOG_DEPTH 4

/**
 * @name What the chip reports about a scripted answer
 * @{
 */
/** I_crc, if the chip checks the CRC of this answer. */
#define ST25R3916_EMUL_ANSWER_CRC_ERROR      BIT(0)
/** I_par, unless no_rx_par is set. */
#define ST25R3916_EMUL_ANSWER_PARITY_ERROR   BIT(1)
/** I_err2, the soft framing error. */
#define ST25R3916_EMUL_ANSWER_SOFT_ERROR     BIT(2)
/** I_err1, the hard framing error. */
#define ST25R3916_EMUL_ANSWER_HARD_ERROR     BIT(3)
/** I_col, and the Collision display register takes collision_display. */
#define ST25R3916_EMUL_ANSWER_COLLISION      BIT(4)
/** np_lb in FIFO status 2: the last byte came without its parity bit. */
#define ST25R3916_EMUL_ANSWER_NO_PARITY_LAST BIT(5)
/** fifo_ovr in FIFO status 2, whether or not the bytes fit. */
#define ST25R3916_EMUL_ANSWER_FIFO_OVERFLOW  BIT(6)
/** fifo_unf in FIFO status 2 at the end of the reception, as a broken chip would show. */
#define ST25R3916_EMUL_ANSWER_FIFO_UNDERFLOW BIT(8)
/**
 * I_nre together with I_rxe, as if the answer had started just as the
 * No-response timer expired.
 */
#define ST25R3916_EMUL_ANSWER_WITH_NRE       BIT(9)
/**
 * The error interrupts and I_col come half-way through the answer, before
 * I_rxe. Without this flag they come together with I_rxe.
 */
#define ST25R3916_EMUL_ANSWER_ERRORS_FIRST   BIT(7)
/** @} */

/** One answer of the scripted card. */
struct st25r3916_emul_answer {
	/** Time from the end of the transmission to the start of the answer, in carrier periods. */
	uint32_t delay_fc;
	/**
	 * The bytes as the chip puts them in the FIFO, CRC bytes included if
	 * the card sends a CRC and the chip keeps it. For a frame sent with
	 * no_rx_par, the stream received, parity bits included, 8 bit periods
	 * on air per byte. Copied by
	 * st25r3916_emul_answer_push(). Bytes past the FIFO are dropped and set
	 * fifo_ovr.
	 */
	const uint8_t *data;
	/** Number of bytes at @p data, counting a partial last byte. */
	size_t len;
	/** fifo_lb: valid bits in the last byte, 1 to 7, or 0 if it is whole. */
	uint8_t last_bits;
	/** ST25R3916_EMUL_ANSWER_ flags. */
	uint32_t flags;
	/** Value of the Collision display register with ST25R3916_EMUL_ANSWER_COLLISION. */
	uint8_t collision_display;
};

/** What the chip did with one transmit command, as the emulator recorded it. */
struct st25r3916_emul_rf_frame {
	/** The transmit command: one of the ST25R3916_CMD_TRANSMIT_ codes. */
	uint8_t cmd;
	/** Bytes taken from the FIFO, counting a partial last byte; 0 for REQA and WUPA. */
	uint16_t len;
	/** ntx: whole bytes announced in the Number of transmitted bytes registers. */
	uint16_t ntx;
	/** nbtx: bits sent after the last whole byte. */
	uint8_t last_bits;
	/** The chip appended a CRC: Transmit with CRC. */
	bool tx_crc;
	/** ISO14443A settings and Auxiliary definition bits when the command came. */
	bool antcl;
	bool no_tx_par;
	bool no_rx_par;
	bool no_crc_rx;
	/**
	 * The chip checks the CRC of the answer: no_crc_rx, antcl and no_rx_par
	 * clear, and no REQA or WUPA switched the check off since it was last
	 * switched on (DS12484 and DS13541 section 4.4.4, Table 27/28, 36/37).
	 */
	bool crc_check;
	/** rx_en was set: the answer can be received. */
	bool rx_en;
	/** Timer and EMV control bits. */
	bool nrt_step;
	bool nrt_emv;
	/** No-response timer register value, and the time it stands for in carrier periods. */
	uint16_t nrt;
	uint32_t nrt_fc;
	/** Mask receive timer register value, and its time in carrier periods. */
	uint8_t mrt;
	uint32_t mrt_fc;
	/** Stop all activities was received since the previous transmit command. */
	bool stop_before;
	/** targ was set: a passive target's answer (st25r3916_emul_listen.h). */
	bool targ;
	/** The bytes sent, @p len of them. */
	uint8_t bytes[ST25R3916_FIFO_SIZE];
};

/**
 * @name Faults of the RF side, for st25r3916_emul_rf_faults()
 * @{
 */
/** A transmission never ends: no I_txe, no reception, no No-response timer. */
#define ST25R3916_EMUL_RF_NO_TXE    BIT(0)
/**
 * A reception that started never ends: no I_rxe, and no error or collision
 * interrupt after I_rxs except those an answer with
 * ST25R3916_EMUL_ANSWER_ERRORS_FIRST raises half-way.
 */
#define ST25R3916_EMUL_RF_NO_RXE    BIT(1)
/**
 * The start of an answer is detected and stops the No-response timer, but
 * I_rxs is not raised. With ST25R3916_EMUL_RF_NO_RXE the chip then shows
 * nothing of the answer but a timer that stopped without I_nre.
 */
#define ST25R3916_EMUL_RF_NO_RXS    BIT(2)
/**
 * The No-response timer, once started, never runs out and is not stopped by
 * a detected start: no I_nre, an answer is received whenever it comes, and
 * nrt_on stays 1 until Stop all activities, Set default or clearing en, tx_en
 * or rx_en stops it.
 */
#define ST25R3916_EMUL_RF_NRT_HANGS BIT(3)
/** @} */

/**
 * @brief Queue the card's answer to a coming frame.
 *
 * Each transmit command the chip carries out takes the oldest queued answer,
 * received or not; with none queued the card stays silent.
 *
 * @param target The emulator.
 * @param answer The answer; its bytes are copied.
 *
 * @retval 0 on success.
 * @retval -EINVAL if the answer has more than ST25R3916_EMUL_ANSWER_MAX_LEN
 *         bytes, no data for its length, @p last_bits above 7, or
 *         @p last_bits with no byte.
 * @retval -ENOMEM if ST25R3916_EMUL_ANSWER_QUEUE_DEPTH answers are queued.
 */
int st25r3916_emul_answer_push(const struct emul *target,
			       const struct st25r3916_emul_answer *answer);

/**
 * @brief Drop every queued answer.
 *
 * @param target The emulator.
 */
void st25r3916_emul_answer_clear(const struct emul *target);

/**
 * @brief Number of queued answers no frame has taken yet.
 *
 * @param target The emulator.
 */
size_t st25r3916_emul_answers_queued(const struct emul *target);

/**
 * @brief Number of frames the chip transmitted since the last reset.
 *
 * Counts the transmit commands the chip carried out; one that was a violation
 * is not carried out and does not count.
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_rf_frame_count(const struct emul *target);

/**
 * @brief Get the record of one recent transmitted frame.
 *
 * @param target The emulator.
 * @param back   0 for the most recent, 1 for the one before, and so on.
 * @param frame  Where the record goes.
 *
 * @retval 0 on success.
 * @retval -ENOENT if the log does not reach that far back.
 */
int st25r3916_emul_rf_frame_get(const struct emul *target, size_t back,
				struct st25r3916_emul_rf_frame *frame);

/**
 * @brief Make the RF side fail from the next event on.
 *
 * A transmission or reception already made never to end stays so until Stop
 * all activities, Set default or clearing en, tx_en or rx_en ends it.
 * Register writes while a transmission never ends are no violation, because
 * a host must be able to recover from a chip that never reports.
 *
 * @param target The emulator.
 * @param faults ST25R3916_EMUL_RF_ flags; 0 for a chip that works.
 */
void st25r3916_emul_rf_faults(const struct emul *target, uint32_t faults);

/**
 * @brief Whether a frame is in progress.
 *
 * True from a transmit command until its reception ends, the No-response
 * timer expires or Stop all activities, Set default or Clear FIFO (during the
 * transmission) ends it; also while the No-response timer runs.
 *
 * @param target The emulator.
 */
bool st25r3916_emul_rf_busy(const struct emul *target);

/*
 * Listeners: card models on the other side of the field, an alternative to
 * the scripted answers above. While the field is on (en and tx_en set), every
 * transmit command the chip carries out hands its frame, as it goes on air,
 * to each registered listener. The answers are superposed bit period by bit
 * period and played as the reception: a clean answer, a collision, nothing,
 * or a damaged frame, with the interrupts, FIFO status and Collision display
 * value that follow from the bits. A test may script how the chip shows answers that
 * differ to an anticollision frame instead (st25r3916_emul_mix_set()). A listener is told when the
 * field goes on and off. A queued scripted answer takes precedence: while one is queued, the next
 * transmit command takes it and no listener sees that frame.
 *
 * The listener callbacks run with the emulator's lock held, from the thread
 * that made the SPI transfer or set the register: they must not block or
 * call back into the emulator.
 */

/** Listeners the emulator holds at once: more than the four devices one poll resolves. */
#define ST25R3916_EMUL_LISTENERS_MAX 6

/**
 * Bit periods one listener answer may hold: 264 bytes, each with its parity
 * bit. A test limit, not a chip value: room for an ISO-DEP block of FSD =
 * 256 bytes, CRC_A included, and 8 bytes more for a card model that sends a
 * frame longer than FSD on purpose.
 */
#define ST25R3916_EMUL_LISTEN_SLOTS_MAX (264 * 9)

/** A frame the chip sent, as a listener in the field receives it. */
struct st25r3916_emul_poll_frame {
	/**
	 * Data bits, bit 0 of data[0] first on air; the CRC_A the chip
	 * appended (Transmit with CRC) included, low byte first.
	 */
	const uint8_t *data;
	/**
	 * Number of data bits; fewer than 8 is a short frame. Without @c parity
	 * these are the bits of the FIFO stream as they went on air, parity
	 * bits the host put in the stream included.
	 */
	uint16_t bits;
	/**
	 * Each whole byte was followed by its parity bit (no_tx_par clear).
	 * False: the chip sent the FIFO as a bit stream and added nothing
	 * (DS12484 Table 27; DS13541 Table 28).
	 */
	bool parity;
};

/** A listener's answer, as the bit periods it puts on air. */
struct st25r3916_emul_listen_frame {
	/** From the end of the poll frame to the start of the answer, in carrier periods. */
	uint32_t delay_fc;
	/** Number of bit periods, data and parity bits alike, 1 to the maximum. */
	uint16_t slots;
	/** Bit period i is bit (i % 8) of sym[i / 8]: 1 for a logic 1. */
	uint8_t sym[DIV_ROUND_UP(ST25R3916_EMUL_LISTEN_SLOTS_MAX, 8)];
};

/** One listener: its callbacks and their context. */
struct st25r3916_emul_listener {
	/** The field went on (@p on true) or off. */
	void (*field)(void *ctx, bool on);
	/**
	 * A frame on air. Return true and fill @p answer to answer it, false to
	 * stay silent. @p answer is zeroed before the call.
	 */
	bool (*frame)(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		      struct st25r3916_emul_listen_frame *answer);
	/** Passed to both callbacks. */
	void *ctx;
};

/**
 * @brief Register a listener.
 *
 * The listener is copied. Its field callback is called at once with the
 * present state of the field. st25r3916_emul_reset() and
 * st25r3916_emul_listeners_clear() remove every listener.
 *
 * @param target   The emulator.
 * @param listener The listener.
 *
 * @retval 0 on success.
 * @retval -EINVAL if a callback is NULL.
 * @retval -ENOMEM if ST25R3916_EMUL_LISTENERS_MAX listeners are registered.
 */
int st25r3916_emul_listener_add(const struct emul *target,
				const struct st25r3916_emul_listener *listener);

/** Reading of where the chip's EoF ends, and pause, until st25r3916_emul_set_eof(). */
#define ST25R3916_EMUL_EOF_READING_DEFAULT 1
/** CHOSEN, not from a document: see st25r3916_emul_set_eof(). */
#define ST25R3916_EMUL_PAUSE_FC_DEFAULT    32

/**
 * @brief Choose where the chip's EoF ends, relative to the poller's last pause.
 *
 * The chip's Mask receive and No-response timers start at the end of the EoF
 * (DS12484 4.2.7, DS13541 4.2.6); a listener's delay_fc is FDT_A,LISTEN,
 * counted from the end of the poller's last pause (Digital 2.3 Figure 8).
 * The offset between the two is an assumption of the emulator (the
 * Assumptions block of st25r3916_emul.c): with @p reading 1 the EoF ends with
 * its logic 0 bit, 128 - @p pause_fc after the end of the last pause after a
 * last bit of 0 and 192 - @p pause_fc after a 1; with @p reading 2 one bit
 * duration (128/fc) later. The pause length is not given by Digital 2.3
 * (section 6.1.1 leaves V2 to [ANALOG]); the default,
 * ST25R3916_EMUL_PAUSE_FC_DEFAULT, is CHOSEN. Kept across
 * st25r3916_emul_reset(). Thread only, with no frame on air.
 *
 * @param target   The emulator.
 * @param reading  1 or 2.
 * @param pause_fc The pause length in carrier periods, 1 to 63.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a reading other than 1 or 2, or a pause out of range.
 */
int st25r3916_emul_set_eof(const struct emul *target, uint8_t reading, uint8_t pause_fc);

/**
 * @brief The offset st25r3916_emul_set_eof() describes, in carrier periods,
 *        for a frame whose last bit before EoF is @p last_bit (0 or 1).
 *
 * @param target   The emulator.
 * @param last_bit The frame's last bit before EoF.
 *
 * @return The carrier periods from the end of the last pause to the end of EoF.
 */
uint32_t st25r3916_emul_eof_offset_fc(const struct emul *target, uint8_t last_bit);

/**
 * @brief Remove every listener. They are not told anything.
 *
 * Also drops the mix script (st25r3916_emul_mix_set()) and its count.
 *
 * @param target The emulator.
 */
void st25r3916_emul_listeners_clear(const struct emul *target);

/**
 * @brief Set how strongly a listener couples to the antenna.
 *
 * Only the order counts: where the mix script has the chip show one answer
 * (st25r3916_emul_mix_set()), it shows the strongest one's. A listener is
 * registered with strength 0; among equal strengths the one registered first
 * is the strongest. Thread only.
 *
 * @param target   The emulator.
 * @param ctx      The @c ctx the listener was registered with.
 * @param strength Its strength; higher is stronger.
 *
 * @retval 0 on success.
 * @retval -ENOENT if no listener has that @p ctx.
 */
int st25r3916_emul_listener_strength(const struct emul *target, const void *ctx, uint8_t strength);

/**
 * @name What the chip shows of a contested answer, for st25r3916_emul_mix_set()
 * @{
 */
/** Every bit period in which the answers differ is a collision (the default). */
#define ST25R3916_EMUL_MIX_COLLIDE     0
/** The strongest answer alone, with no collision: the others are hidden. */
#define ST25R3916_EMUL_MIX_CAPTURE     1
/**
 * The strongest answer, with the first collision reported at frame bit @c at
 * (a data bit), counted as the Collision display counts, from the first bit of
 * the frame sent; the reception ends there. Past the strongest answer's end:
 * as CAPTURE.
 */
#define ST25R3916_EMUL_MIX_LATE        2
/** As LATE, at the parity bit after @c at data bits of the frame (c_pb set). */
#define ST25R3916_EMUL_MIX_LATE_PARITY 3
/** @} */

/** Steps a mix script holds. */
#define ST25R3916_EMUL_MIX_SCRIPT_MAX 32

/** One step of the mix script: how one contested answer is shown. */
struct st25r3916_emul_mix {
	/** ST25R3916_EMUL_MIX_ value. */
	uint8_t kind;
	/** For LATE and LATE_PARITY: the frame bit of the first collision reported. */
	uint16_t at;
	/**
	 * For every kind but COLLIDE: a frame bit, counted as @c at, of the
	 * strongest answer whose value the chip gets wrong (damage), or 0 for
	 * none.
	 */
	uint16_t flip;
};

/**
 * @brief Script what the chip shows of contested answers to anticollision
 *        frames.
 *
 * A contested answer is the answer to a frame sent with antcl in which at
 * least two listeners answered and their answers differ in a bit period.
 * Each takes the next step of the script; past its end (unless @p loop) and
 * with no script, ST25R3916_EMUL_MIX_COLLIDE. Answers that are not contested,
 * and every frame without antcl, are superposed as always. A test's choice,
 * not chip behaviour the datasheets give (Assumptions in st25r3916_emul.c,
 * "Capture"). Replaces an earlier script; st25r3916_emul_reset() and
 * st25r3916_emul_listeners_clear() drop it. Thread only.
 *
 * @param target The emulator.
 * @param steps  The steps; copied. May be NULL when @p count is 0.
 * @param count  Number of steps, 0 to ST25R3916_EMUL_MIX_SCRIPT_MAX.
 * @param loop   Start the script again after its last step.
 *
 * @retval 0 on success.
 * @retval -EINVAL for too many steps, no steps for a count, or an unknown kind.
 */
int st25r3916_emul_mix_set(const struct emul *target, const struct st25r3916_emul_mix *steps,
			   size_t count, bool loop);

/**
 * @brief Number of contested answers to anticollision frames since the last
 *        st25r3916_emul_mix_set(), st25r3916_emul_listeners_clear() or reset,
 *        whether a script step applied to them or not.
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_mix_contested(const struct emul *target);

/**
 * @brief Run @p fn with the emulator's lock held.
 *
 * For a test that changes a listener's state while another thread may be
 * making SPI transfers, so that no frame sees the change half made.
 *
 * @param target The emulator.
 * @param fn     The function; it must not block or call into the emulator.
 * @param arg    Passed to @p fn.
 */
void st25r3916_emul_listeners_run(const struct emul *target, void (*fn)(void *arg), void *arg);

/**
 * @brief Something comes near the antenna: the next wake-up measurement sees it.
 *
 * In Wake-up mode (wu set, en clear in Operation control, DS12484 section
 * 4.2.5) every measurement the Wake-up timer control register enables
 * reports the change at once with its interrupt: I_wam, I_wph and, on the
 * ST25R3916, I_wcap (DS12484 Tables 103 and 64). Outside Wake-up mode, or
 * with no measurement enabled, the change stays pending until Wake-up mode
 * is entered with one. The measured values, the references and the
 * auto-averaging are not modelled, nor the timeout between measurements.
 * Any thread.
 *
 * @param target The emulator.
 */
void st25r3916_emul_wake_up_change(const struct emul *target);

/**
 * @brief Whether the chip is in Wake-up mode: wu set and en clear in Operation control.
 *
 * @param target The emulator.
 */
bool st25r3916_emul_wake_up_active(const struct emul *target);

/**
 * @brief How many times Wake-up mode was entered since the last reset.
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_wake_up_entries(const struct emul *target);

/**
 * @brief Whether the field is on: en and tx_en set in Operation control.
 *
 * @param target The emulator.
 */
bool st25r3916_emul_field_is_on(const struct emul *target);

/*
 * The air log: what happened on air, with times, for tests that check the
 * timing a reader keeps. Times are from k_cycle_get_64(), in microseconds.
 */

/** Events the air log keeps; older ones are dropped. */
#define ST25R3916_EMUL_AIR_LOG_DEPTH 512

/** Bytes of a transmitted frame the air log keeps. */
#define ST25R3916_EMUL_AIR_LOG_BYTES 16

/** @name Kinds of air log event @{ */
/** The field went on. */
#define ST25R3916_EMUL_AIR_FIELD_ON  0
/** The field went off. */
#define ST25R3916_EMUL_AIR_FIELD_OFF 1
/** A transmit command was carried out. */
#define ST25R3916_EMUL_AIR_FRAME     2
/** @} */

/** @name How a frame of the air log ended @{ */
/** Not yet ended. */
#define ST25R3916_EMUL_AIR_OPEN  0
/** An answer was received: I_rxe. */
#define ST25R3916_EMUL_AIR_RX    1
/** No answer within the No-response time: I_nre. */
#define ST25R3916_EMUL_AIR_NRE   2
/** Ended otherwise: Stop all activities, Set default, a field or receiver switched off. */
#define ST25R3916_EMUL_AIR_ENDED 3
/** @} */

/** One event of the air log. */
struct st25r3916_emul_air_event {
	/** ST25R3916_EMUL_AIR_FIELD_ON, _FIELD_OFF or _FRAME. */
	uint8_t kind;
	/** For a frame: ST25R3916_EMUL_AIR_OPEN, _RX, _NRE or _ENDED. */
	uint8_t outcome;
	/** For a frame: the transmit command. */
	uint8_t cmd;
	/** For a frame: valid bits in the last byte sent, 0 if whole. */
	uint8_t last_bits;
	/** For a frame: Transmit with CRC, the chip appended CRC_A. */
	bool tx_crc;
	/** For a frame: antcl was set. */
	bool antcl;
	/**
	 * For a frame: bit i set if listener i answered and its answer started
	 * after the Mask receive time.
	 */
	uint8_t answered;
	/** For a frame: bytes taken from the FIFO, counting a partial last byte. */
	uint16_t len;
	/** For a frame: the No-response time the chip was set to, in carrier periods. */
	uint32_t nrt_fc;
	/** For a frame: the Mask receive time the chip was set to, in carrier periods. */
	uint32_t mrt_fc;
	/** Time of the field change, or of the transmit command. */
	int64_t start_us;
	/** For a frame: the time it ended (end of the answer, I_nre, or the stop). */
	int64_t end_us;
	/** For a frame: its first bytes. */
	uint8_t bytes[ST25R3916_EMUL_AIR_LOG_BYTES];
};

/**
 * @brief Number of events logged since the last reset or clear.
 *
 * @param target The emulator.
 */
uint32_t st25r3916_emul_air_count(const struct emul *target);

/**
 * @brief Get one event of the air log.
 *
 * @param target The emulator.
 * @param index  0 for the first event since the last reset or clear.
 * @param event  Where the event goes.
 *
 * @retval 0 on success.
 * @retval -ENOENT if there is no such event, or it was dropped.
 */
int st25r3916_emul_air_get(const struct emul *target, uint32_t index,
			   struct st25r3916_emul_air_event *event);

/**
 * @brief Empty the air log.
 *
 * @param target The emulator.
 */
void st25r3916_emul_air_clear(const struct emul *target);

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_H_ */
