/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip: this file is its data sheet)
 */

/*
 * SKELETON. The register map of "skelfe", an NFC front end that does not
 * exist. It stands in for the data sheet of a real chip, so that the chip
 * layer (skelfe.c) and the emulated chip (skelfe_emul.c) can both be written
 * from one document, as a port writes both from its chip's data sheet.
 * Every value here is chosen. A port replaces this file with its chip's
 * registers and cites the data sheet section next to each one.
 *
 * The chip moves NFC-A frames at 106 kbit/s in poll; the host runs the
 * protocol. It frames, adds and checks CRC_A and parity, finds the first
 * collided bit, times the frame waiting time, and switches its field on only
 * after it has found no other field (initial RF collision avoidance, done by
 * the chip).
 *
 * SPI: mode 0, most significant bit first, chip select low for one access.
 * The first byte is the address in bits 5-0 and the direction in bit 7 (1:
 * read). Data bytes follow; a burst moves to the next address after each
 * byte, except at SKELFE_REG_FIFO, which a burst reads or writes byte after
 * byte. Only SKELFE_REG_ID, SKELFE_REG_CTRL and SKELFE_REG_STATUS answer
 * while the oscillator is off; any other access then is a host error.
 *
 * IRQ: the pin is high while SKELFE_REG_IRQ is not 0. Reading SKELFE_REG_IRQ
 * returns its bits and clears them.
 */

#ifndef NFC_STACK_DRIVERS_SKELFE_REG_H_
#define NFC_STACK_DRIVERS_SKELFE_REG_H_

#include <zephyr/sys/util.h>

/* Direction bit and address bits of the first byte of an access. */
#define SKELFE_SPI_READ  BIT(7)
#define SKELFE_ADDR_MASK 0x3FU

/* Identity: reads SKELFE_ID_VALUE. */
#define SKELFE_REG_ID   0x00U
#define SKELFE_ID_VALUE 0x5AU

/* Control: the oscillator. Off at power-on. */
#define SKELFE_REG_CTRL    0x01U
#define SKELFE_CTRL_OSC_EN BIT(0)

/* Status, read only. */
#define SKELFE_REG_STATUS    0x02U
/* The oscillator is stable, at most SKELFE_OSC_START_US after SKELFE_CTRL_OSC_EN. */
#define SKELFE_STATUS_OSC_OK BIT(0)
/* The field is on. */
#define SKELFE_STATUS_FIELD  BIT(1)
/* A transceive command runs. */
#define SKELFE_STATUS_BUSY   BIT(2)

/* Mode. Written only while no command runs. */
#define SKELFE_REG_MODE        0x03U
#define SKELFE_MODE_NONE       0x00U
/* Poll NFC-A, 106 kbit/s both ways. */
#define SKELFE_MODE_POLL_A_106 0x01U

/* Frame options of the next transceive command. */
#define SKELFE_REG_FRAME    0x04U
/* Append CRC_A. */
#define SKELFE_FRAME_TX_CRC BIT(0)
/* Check the CRC_A of the answer and remove it; an answer below 8 bits has none. */
#define SKELFE_FRAME_RX_CRC BIT(1)
/* Short frame: 1 to 7 bits, no parity. */
#define SKELFE_FRAME_SHORT  BIT(2)
/* Bit oriented SDD frame of 16 to 48 bits; the answer may split a byte. */
#define SKELFE_FRAME_SDD    BIT(3)
/* Send only; no answer is waited for. */
#define SKELFE_FRAME_NO_RX  BIT(4)

/* Bits to send, low byte first (two registers). The bytes are in the FIFO. */
#define SKELFE_REG_TXBITS 0x05U

/* Frame waiting time in units of SKELFE_FWT_UNIT_FC carrier periods, low byte first (two). */
#define SKELFE_REG_FWT     0x07U
#define SKELFE_FWT_UNIT_FC 128U
#define SKELFE_FWT_MAX     0xFFFFU

/* Command. */
#define SKELFE_REG_CMD        0x09U
/* Clear the receiver, send the FIFO, wait for the answer. */
#define SKELFE_CMD_TRANSCEIVE 0x01U
/* End the running command and clear the receiver; the field stays as it is. */
#define SKELFE_CMD_STOP       0x02U
/* Field on after collision avoidance: SKELFE_IRQ_FIELD or SKELFE_IRQ_EXT_FIELD. */
#define SKELFE_CMD_FIELD_ON   0x03U
/* Field off at once. No interrupt. */
#define SKELFE_CMD_FIELD_OFF  0x04U
/* Field off, mode none, receiver and FIFO cleared; the oscillator stays as it is. */
#define SKELFE_CMD_RESET      0x05U

/* Interrupts; reading clears. */
#define SKELFE_REG_IRQ       0x0AU
/* The transceive command ended with an answer, or, with SKELFE_FRAME_NO_RX, after sending. */
#define SKELFE_IRQ_DONE      BIT(0)
/* No answer started within the frame waiting time. */
#define SKELFE_IRQ_TIMEOUT   BIT(1)
/* The answer was damaged; SKELFE_REG_RXSTAT says how. Comes with SKELFE_IRQ_DONE. */
#define SKELFE_IRQ_ERR       BIT(2)
/* The field is on. */
#define SKELFE_IRQ_FIELD     BIT(3)
/* Another field is present; the field stays off. */
#define SKELFE_IRQ_EXT_FIELD BIT(4)
/* The answer did not fit the FIFO. Comes with SKELFE_IRQ_DONE. */
#define SKELFE_IRQ_OVERFLOW  BIT(5)

/* How the answer was damaged. */
#define SKELFE_REG_RXSTAT     0x0BU
#define SKELFE_RXSTAT_PARITY  BIT(0)
#define SKELFE_RXSTAT_CRC     BIT(1)
#define SKELFE_RXSTAT_FRAMING BIT(2)
#define SKELFE_RXSTAT_COLL    BIT(3)

/* Bits received, low byte first (two). Without the CRC_A that SKELFE_FRAME_RX_CRC removed. */
#define SKELFE_REG_RXBITS 0x0CU

/* Index of the first collided bit, low byte first (two). Valid with SKELFE_RXSTAT_COLL. */
#define SKELFE_REG_COLLPOS 0x0EU

/* FIFO: the bytes to send, then the answer. */
#define SKELFE_REG_FIFO  0x10U
#define SKELFE_FIFO_SIZE 64U

/* Longest time from SKELFE_CTRL_OSC_EN to SKELFE_STATUS_OSC_OK, in microseconds. */
#define SKELFE_OSC_START_US 500U

/*
 * Longest time of SKELFE_CMD_FIELD_ON, collision avoidance included, in
 * milliseconds.
 */
#define SKELFE_FIELD_ON_MS 5U

/*
 * Longest time from the start of an answer to SKELFE_IRQ_DONE, in
 * milliseconds: the chip ends a reception that has not ended by then with
 * SKELFE_RXSTAT_FRAMING.
 */
#define SKELFE_RX_MAX_MS 50U

/* Carrier frequency, Hz. */
#define SKELFE_FC_HZ 13560000U

#endif /* NFC_STACK_DRIVERS_SKELFE_REG_H_ */
