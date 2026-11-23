/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip: this file is its data sheet)
 */

/*
 * SKELETON. The facts of "skelnci", an NCI 2.0 controller that does not
 * exist, as its user manual would give them. The chip part (skelnci.c) and
 * the emulated chip (skelnci_emul.c) are both written from this file. Every
 * value is chosen. A port puts its chip's values here, each with the section
 * of the document that gives it.
 *
 * - I2C target at 0x30 to 0x37. A packet is written in one write; the chip
 *   NACKs a packet it cannot take, and wants it again whole. A packet is
 *   read in two reads: its 3-byte header, then the payload length the header
 *   gives.
 * - IRQ output, high while a packet waits for the host.
 * - EN input: low powers the chip down and resets it; it takes host traffic
 *   SKELNCI_BOOT_US after EN rises from a low of at least SKELNCI_RESET_US.
 * - One proprietary command, GET_VERSION.
 */

#ifndef NFC_STACK_DRIVERS_SKELNCI_H_
#define NFC_STACK_DRIVERS_SKELNCI_H_

/* I2C target addresses. */
#define SKELNCI_I2C_ADDR_FIRST 0x30U
#define SKELNCI_I2C_ADDR_LAST  0x37U

/* Shortest EN low that resets the chip, in microseconds. */
#define SKELNCI_RESET_US 20U

/* From EN high to host traffic, in microseconds. */
#define SKELNCI_BOOT_US 5000U

/* GET_VERSION: proprietary group (0xF), no payload; response status, major, minor. */
#define SKELNCI_OID_GET_VERSION 0x01U
#define SKELNCI_VERSION_RSP_LEN 3U

/* PA_DEVICES_LIMIT as the chip leaves it (NCI 2.0 Table 24 leaves it to the chip). */
#define SKELNCI_POLL_DEVICES_MAX 2U

/* TOTAL_DURATION as the chip leaves it, in milliseconds (NCI 2.0 section 7.1). */
#define SKELNCI_DISCOVERY_PERIOD_MS 5U

#endif /* NFC_STACK_DRIVERS_SKELNCI_H_ */
