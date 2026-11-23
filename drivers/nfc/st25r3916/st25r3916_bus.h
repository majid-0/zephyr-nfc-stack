/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2, 4.3.1, 4.3.3, 4.4
 */

/*
 * Host interface of the ST25R3916 and ST25R3916B: registers, direct commands,
 * the FIFO and the passive target memory, over SPI.
 *
 * Private to the chip layer. Every call is one SPI frame unless it says
 * otherwise, blocks until the frame is done, and must come from a thread. The
 * calls take no lock: the stack lets one thread at a time into a chip layer.
 *
 * A register is named by its identifier from st25r3916_reg.h: the address,
 * with ST25R3916_SPACE_B set for a register in space B. Any address from 00h
 * to 3Fh in either space is an identifier, whether or not the chip has a
 * register there; a value with any other bit set is not.
 *
 * Return codes shared by every call:
 *   0        the frame was sent
 *   -EINVAL  an argument is out of range; nothing was sent
 *   -EIO     the SPI controller reported an error
 *
 * The chip does not acknowledge a frame, so 0 does not mean the chip acted on
 * it. Buffers are borrowed for the call and handed to the SPI controller as
 * they are, next to a one or two byte header on this layer's stack. A
 * controller that cannot transfer from such memory (for example one that
 * needs DMA-capable buffers) fails the call with -EIO.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_BUS_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_BUS_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>

/** Areas of the passive target memory that can be loaded on their own. */
enum st25r3916_pt_area {
	/** NFC-A identity and responses, 15 bytes from location 0. */
	ST25R3916_PT_AREA_A_CONFIG,
	/** NFC-F system code and polling response, 21 bytes from location 15. */
	ST25R3916_PT_AREA_F_CONFIG,
	/** NFC-F slot numbers, 12 bytes from location 36. */
	ST25R3916_PT_AREA_TSN,
};

/**
 * @brief Read consecutive registers of one space.
 *
 * @param dev Chip device.
 * @param reg Identifier of the first register.
 * @param buf Where the values go, one byte per register.
 * @param len Number of registers, at least 1. The last one must not be past
 *            address 3Fh.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p reg is not a register identifier or @p len is out of
 *         range.
 * @retval -EIO on a bus error.
 */
int st25r3916_reg_read_burst(const struct device *dev, uint16_t reg, uint8_t *buf, size_t len);

/**
 * @brief Write consecutive registers of one space.
 *
 * @param dev Chip device.
 * @param reg Identifier of the first register.
 * @param buf The values, one byte per register.
 * @param len Number of registers, at least 1. The last one must not be past
 *            address 3Fh.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p reg is not a register identifier or @p len is out of
 *         range.
 * @retval -EIO on a bus error.
 */
int st25r3916_reg_write_burst(const struct device *dev, uint16_t reg, const uint8_t *buf,
			      size_t len);

/**
 * @brief Read one register.
 *
 * @param dev Chip device.
 * @param reg Register identifier.
 * @param val Where the value goes.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p reg is not a register identifier.
 * @retval -EIO on a bus error.
 */
static inline int st25r3916_reg_read(const struct device *dev, uint16_t reg, uint8_t *val)
{
	return st25r3916_reg_read_burst(dev, reg, val, 1);
}

/**
 * @brief Write one register.
 *
 * @param dev Chip device.
 * @param reg Register identifier.
 * @param val The value.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p reg is not a register identifier.
 * @retval -EIO on a bus error.
 */
static inline int st25r3916_reg_write(const struct device *dev, uint16_t reg, uint8_t val)
{
	return st25r3916_reg_write_burst(dev, reg, &val, 1);
}

/**
 * @brief Change some bits of one register and leave the others as they are.
 *
 * Reads the register, and writes it back only if the new value differs. That
 * is two frames at most. Not for the interrupt registers, which clear when
 * read.
 *
 * @param dev  Chip device.
 * @param reg  Register identifier.
 * @param mask Bits to change.
 * @param val  New value of those bits, in place. Bits outside @p mask are
 *             ignored.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p reg is not a register identifier.
 * @retval -EIO on a bus error.
 */
int st25r3916_reg_update(const struct device *dev, uint16_t reg, uint8_t mask, uint8_t val);

/**
 * @brief Send one direct command.
 *
 * The chip starts the command when the frame ends. Some commands take time
 * and report through an interrupt; this call does not wait for that.
 *
 * @param dev Chip device.
 * @param cmd A ST25R3916_CMD_ code.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p cmd is not in the direct command range C0h to FFh.
 * @retval -EIO on a bus error.
 */
int st25r3916_cmd(const struct device *dev, uint8_t cmd);

/**
 * @brief Write one test register.
 *
 * One frame: the Test access command, then an ordinary register write. This
 * call exists for the power-on write the ST25R3916 datasheet asks for.
 *
 * @param dev  Chip device.
 * @param addr Test register address, 00h to 3Fh.
 * @param val  The value.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p addr is above 3Fh.
 * @retval -EIO on a bus error.
 */
int st25r3916_test_write(const struct device *dev, uint8_t addr, uint8_t val);

/**
 * @brief Append bytes to the FIFO.
 *
 * The chip takes FIFO frames only while its oscillator runs and is stable.
 *
 * @param dev Chip device.
 * @param buf The bytes.
 * @param len 1 to ST25R3916_FIFO_SIZE.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p len is out of range.
 * @retval -EIO on a bus error.
 */
int st25r3916_fifo_load(const struct device *dev, const uint8_t *buf, size_t len);

/**
 * @brief Take bytes out of the FIFO.
 *
 * The caller reads the FIFO status registers first to learn how many bytes
 * there are. The chip returns zeros for bytes it does not have.
 *
 * @param dev Chip device.
 * @param buf Where the bytes go.
 * @param len 1 to ST25R3916_FIFO_SIZE.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p len is out of range.
 * @retval -EIO on a bus error.
 */
int st25r3916_fifo_read(const struct device *dev, uint8_t *buf, size_t len);

/**
 * @brief Load one area of the passive target memory, from its first location.
 *
 * The chip takes these frames only while its oscillator runs and is stable.
 *
 * @param dev  Chip device.
 * @param area Which area.
 * @param buf  The bytes.
 * @param len  1 to the size of the area, so that the next area is not
 *             overwritten.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p area is unknown or @p len is out of range.
 * @retval -EIO on a bus error.
 */
int st25r3916_pt_memory_load(const struct device *dev, enum st25r3916_pt_area area,
			     const uint8_t *buf, size_t len);

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_BUS_H_ */
