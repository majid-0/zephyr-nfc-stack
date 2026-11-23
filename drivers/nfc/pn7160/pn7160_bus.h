/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.1-4.2.5, 4.3.1-4.3.6, Tables 5 and 7;
 *          NXP PN7160/PN7161 data sheet Rev 4.2 sections 11.2.1, 11.2.2, Tables 15 and 42;
 *          NFC Forum NCI 2.0 sections 3.4, 12.2, 12.3
 */

/*
 * Host interface of the PN7160: the transport half of the NCI core's chip
 * interface (struct nfcs_nci_chip_api), over I2C or SPI.
 *
 * Private to the chip part. Each write or read moves exactly one packet (3
 * header bytes and the payload length the header gives), blocks until the
 * transfer is done, and is called by the NCI core from the owner thread.
 * None takes a lock. pn7160_pending() reads the IRQ pin; the write and read
 * functions know nothing of the IRQ, VEN or DWL_REQ pins: the core reads
 * whenever the chip asks and writes only when it does not, which is the
 * chip's rule (UM11495 sections 4.2.4, 4.3.4).
 *
 * I2C (UM11495 section 4.2): the packet goes as it is, with no framing. A
 * read is split: the 3 header bytes in one read transfer, then the payload
 * in a second one when it is not empty (UM11495 section 4.2.5, Figure 18).
 *
 * SPI (UM11495 section 4.3): a direction byte comes first, 0xFF for a read,
 * a value with bit 7 clear for a write (UM11495 Table 7). A read is one
 * transaction with chip select held low across the header and the payload,
 * one direction byte at its start (UM11495 section 4.3.5, Figure 22).
 * Mode 0 (data sheet Table 15).
 *
 * Buffers are borrowed for the call and handed to the bus controller as they
 * are. A controller that cannot transfer from such memory fails the call
 * with -EIO.
 */

#ifndef NFC_STACK_DRIVERS_NFC_PN7160_BUS_H_
#define NFC_STACK_DRIVERS_NFC_PN7160_BUS_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#ifdef CONFIG_NFC_STACK_PN7160_I2C
#include <zephyr/drivers/i2c.h>
#endif
#ifdef CONFIG_NFC_STACK_PN7160_SPI
#include <zephyr/drivers/spi.h>
#endif

#include "nci.h"

/**
 * SPI direction byte of a read. UM11495 section 4.3.2, Table 7.
 */
#define PN7160_SPI_DIR_READ 0xFFU

/**
 * SPI direction byte of a write: any value with bit 7 clear is a write
 * (UM11495 Table 7); this one is chosen.
 */
#define PN7160_SPI_DIR_WRITE 0x00U

/**
 * What the chip sends on MISO while it is ready, and on the first byte of a
 * write it accepts. UM11495 sections 4.3.1, 4.3.3.
 */
#define PN7160_SPI_IDLE 0xFFU

/** The bus of one chip instance, from devicetree. Exactly one is set. */
struct pn7160_bus_cfg {
#ifdef CONFIG_NFC_STACK_PN7160_I2C
	/** I2C bus and 7-bit address, 0x28 to 0x2B (UM11495 Table 5). */
	struct i2c_dt_spec i2c;
#endif
#ifdef CONFIG_NFC_STACK_PN7160_SPI
	/** SPI bus, chip select and mode. */
	struct spi_dt_spec spi;
	/**
	 * The same configuration with SPI_HOLD_ON_CS and SPI_LOCK_ON, for both
	 * parts of a read: chip select stays low and the bus is kept between
	 * them, until spi_release() with this configuration.
	 */
	struct spi_config spi_hold;
#endif
};

/**
 * @brief The chip asks for a read: its IRQ pin is at its active level.
 *
 * The chip drives IRQ active while it holds a packet for the host, releases
 * it once the packet is read, and drives it again for the next (UM11495
 * sections 4.2.4, 4.3.4). The pin's devicetree flags give the level. Same on
 * both buses: the pending() of both chip interface tables.
 *
 * @param dev Chip device.
 *
 * @retval 1 if IRQ is active.
 * @retval 0 if it is not.
 * @retval -EIO if the pin could not be read.
 */
int pn7160_pending(const struct device *dev);

#ifdef CONFIG_NFC_STACK_PN7160_I2C
/**
 * @brief ready() of the I2C transport: the I2C controller and the pins are
 * ready.
 *
 * @param dev Chip device.
 *
 * @retval 0 if they are.
 * @retval -ENODEV if one is not.
 */
int pn7160_i2c_ready(const struct device *dev);

/**
 * @brief write() of the I2C transport: one whole packet, no framing
 * (UM11495 section 4.2.2).
 *
 * @param dev Chip device.
 * @param pkt The packet, header included.
 * @param len Its length, NFCS_NCI_HDR_LEN to NFCS_NCI_PKT_MAX.
 *
 * @retval 0 if the transfer completed.
 * @retval -EAGAIN if the controller reported a failed transfer, which
 *         includes the chip's NACK when it cannot take the packet (UM11495
 *         section 4.2.3): Zephyr's I2C API does not tell a NACK from a bus
 *         fault, so every failed write is a refusal and is sent again. A bus
 *         fault that lasts ends as -EIO in the core after the resends.
 */
int pn7160_i2c_write(const struct device *dev, const uint8_t *pkt, size_t len);

/**
 * @brief read() of the I2C transport: 3 header bytes, STOP, then the
 * payload when it is not empty, STOP (UM11495 section 4.2.5, Figure 18).
 *
 * @param dev Chip device.
 * @param pkt Where the packet goes, NFCS_NCI_PKT_MAX bytes.
 * @param len Out: bytes read.
 *
 * @retval 0 on success.
 * @retval -EIO if a transfer failed.
 */
int pn7160_i2c_read(const struct device *dev, uint8_t *pkt, size_t *len);
#endif /* CONFIG_NFC_STACK_PN7160_I2C */

#ifdef CONFIG_NFC_STACK_PN7160_SPI
/**
 * @brief ready() of the SPI transport: the SPI controller, its chip select
 * and the pins are ready.
 *
 * @param dev Chip device.
 *
 * @retval 0 if they are.
 * @retval -ENODEV if one is not.
 */
int pn7160_spi_ready(const struct device *dev);

/**
 * @brief write() of the SPI transport: PN7160_SPI_DIR_WRITE, then the packet,
 * in one transaction (UM11495 section 4.3.3, Figure 19).
 *
 * @param dev Chip device.
 * @param pkt The packet, header included.
 * @param len Its length, NFCS_NCI_HDR_LEN to NFCS_NCI_PKT_MAX.
 *
 * @retval 0 if the transfer completed and the first byte on MISO was
 *         PN7160_SPI_IDLE.
 * @retval -EAGAIN if the first byte on MISO was anything else: the chip was
 *         not ready and dropped the packet (UM11495 section 4.3.3, Figure 20).
 * @retval -EIO if the SPI controller reported an error.
 */
int pn7160_spi_write(const struct device *dev, const uint8_t *pkt, size_t len);

/**
 * @brief read() of the SPI transport: PN7160_SPI_DIR_READ and the 3 header
 * bytes with chip select held, then the payload, after which chip select
 * rises; one direction byte for the whole packet (UM11495 section 4.3.5,
 * Figure 22).
 *
 * @param dev Chip device.
 * @param pkt Where the packet goes, NFCS_NCI_PKT_MAX bytes.
 * @param len Out: bytes read.
 *
 * @retval 0 on success.
 * @retval -EIO if a transfer failed.
 */
int pn7160_spi_read(const struct device *dev, uint8_t *pkt, size_t *len);
#endif /* CONFIG_NFC_STACK_PN7160_SPI */

#endif /* NFC_STACK_DRIVERS_NFC_PN7160_BUS_H_ */
