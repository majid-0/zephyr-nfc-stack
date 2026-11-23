/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NXP UM11495 Rev 1.8 sections 4.2.2-4.2.5, 4.3.1-4.3.6, 5.3.1, 5.4.7, 5.4.9, 6.1-6.3,
 *          11.2.1, 13.2.1, Tables 5, 7, 10, 14, 35-38, 73, 98, 99; NXP PN7160/PN7161 data
 *          sheet Rev 4.2 sections 6.1, 11.1.2.1, 11.2, 11.5.4, 15.2.1, Tables 15, 36, 42
 */

/*
 * The emulated PN7160: the chip's buses, pins and own commands in front of
 * the generic emulated NCI controller (nci_emul.h), for tests.
 *
 * One emulator per enabled nxp,pn7160 node, on Zephyr's emulated I2C bus or
 * emulated SPI bus as the node sits:
 * - I2C (UM11495 section 4.2): a write is one packet as it is; a read may be
 *   split into parts (header, then payload; section 4.2.5); more clocks than
 *   the packet give zeros (Figure 17). A write the chip cannot take is
 *   NACKed (section 4.2.3): the transfer fails with -EIO.
 * - SPI (UM11495 section 4.3): the first byte of a frame is the direction,
 *   0xFF read, bit 7 clear write, anything else discards the frame (Table 7,
 *   section 4.3.6); MISO is 0xFF when idle; the first MISO byte of a write
 *   the chip cannot take is not 0xFF (section 4.3.3). A frame lasts while
 *   the controller holds chip select (SPI_HOLD_ON_CS), so a split read is
 *   one frame with one direction byte (section 4.3.5). Mode 0, 8-bit, MSB
 *   first (data sheet Table 15), at most 7 MHz (data sheet section 11.2.2.1).
 * - IRQ (UM11495 sections 4.2.4, 4.3.4): driven active, at the polarity of
 *   the node's flags, while a packet waits; inactive after a whole packet is
 *   read, then active again for the next.
 * - VEN (data sheet sections 11.1.2.1, 15.2.1): low is Hard Power Down: the
 *   chip loses everything and answers nothing. A rise after at least 10 us
 *   low resets it; host traffic is refused for 2.5 ms (tboot).
 * - DWL_REQ (UM11495 section 13.2.1): high at a reset, by VEN or by
 *   CORE_RESET_CMD, enters download mode, in which NCI is not answered.
 * - CORE_RESET_NTF reports manufacturer 0x04 and the four bytes of UM11495
 *   Table 35: model 0x61 (PN7160) and firmware 12.50.05 (data sheet section
 *   6.1, its example).
 * - NCI_PROPRIETARY_ACT_CMD (UM11495 section 6.3.1) is answered with a
 *   settable Status and four build-number bytes (Tables 37, 38).
 * - The proprietary configuration parameters (two-octet tags, UM11495
 *   section 5.4.7) CLOCK_SEL_CFG, PMU_CFG, PLL_SETTING and DPLL_SETTING,
 *   with their defaults (UM11495 Table 98), are non-volatile: they survive
 *   VEN and both reset types. Every CORE_SET_CONFIG_CMD is counted as one
 *   EEPROM write (nfcs_nci_emul_stats.cfg_sets).
 * - RF (nci_emul_rf.h, reached through pn7160_emul_nci()): at most 2 targets
 *   per poll (PA_DEVICES_LIMIT, UM11495 Table 14); the presence octet of
 *   RF_ISO_DEP_NACK_PRESENCE_NTF 0x01 for a card in the field and 0x00 for
 *   one gone (Table 73); every activation with a Max Data Packet Payload Size
 *   of 255 and 1 credit (section 5.3.1, Table 10). A discovery period of
 *   5 ms, a test value.
 */

#ifndef NFC_STACK_DRIVERS_NFC_PN7160_EMUL_H_
#define NFC_STACK_DRIVERS_NFC_PN7160_EMUL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

#include "nci_emul.h"

/** Configuration tags, 0xA0 then one octet. UM11495 section 5.4.7, Table 98. */
#define PN7160_EMUL_TAG_CLOCK_SEL    0xA003U
/** See PN7160_EMUL_TAG_CLOCK_SEL. */
#define PN7160_EMUL_TAG_PMU          0xA00EU
/** See PN7160_EMUL_TAG_CLOCK_SEL. */
#define PN7160_EMUL_TAG_PLL          0xA020U
/** See PN7160_EMUL_TAG_CLOCK_SEL. */
#define PN7160_EMUL_TAG_DPLL         0xA026U
/** TAG_DETECTOR_CFG, default 0x00. UM11495 section 11.2.1, Table 99. */
#define PN7160_EMUL_TAG_TAG_DETECTOR 0xA040U
/** POLL_PROFILE_SEL_CFG, default 0x00. UM11495 section 11.2.1, Table 99. */
#define PN7160_EMUL_TAG_POLL_PROFILE 0xA044U

/** Read transfer lengths the emulator keeps. Test sizing. */
#define PN7160_EMUL_READ_LOG 16U

/** What the emulator counted since its last restart. */
struct pn7160_emul_stats {
	/** VEN rises after a low. */
	uint32_t ven_pulses;
	/** VEN lows shorter than tWL(VEN), 10 us (data sheet Table 36). */
	uint32_t ven_short_pulses;
	/** Shortest VEN low before a rise, in us; UINT32_MAX if none. */
	uint32_t ven_low_min_us;
	/** From the last VEN rise to the first transfer after it, in us; UINT32_MAX if none. */
	uint32_t first_traffic_us;
	/** Resets, by VEN or CORE_RESET_CMD, with DWL_REQ high (UM11495 section 13.2.1). */
	uint32_t dwl_high_at_reset;
	/** Transfers while VEN was low. */
	uint32_t traffic_in_hpd;
	/** Rises of IRQ. */
	uint32_t irq_rises;
	/** I2C write transfers, I2C read transfers. */
	uint32_t i2c_writes;
	uint32_t i2c_reads;
	/** I2C transfers that mixed a write and a read. */
	uint32_t i2c_mixed;
	/** SPI frames: all, read frames, read frames over more than one transfer. */
	uint32_t spi_frames;
	uint32_t spi_read_frames;
	uint32_t spi_split_reads;
	/** SPI frames discarded for their direction byte (UM11495 section 4.3.6). */
	uint32_t spi_discarded;
	/** SPI transfers in a mode, word size, bit order or clock the chip does not take. */
	uint32_t spi_bad_config;
	/** SPI read frames that ended inside a packet. */
	uint32_t spi_read_cut;
	/** Bytes read beyond the end of a packet. */
	uint32_t overreads;
	/** NCI_PROPRIETARY_ACT_CMD received. */
	uint32_t prop_acts;
};

/** The generic controller behind the chip, for the core's tests. */
struct nfcs_nci_emul *pn7160_emul_nci(const struct emul *target);

/** Back to the chip's defaults; the power state follows the VEN pin as it is now. */
void pn7160_emul_restart(const struct emul *target);

/** The counters. */
void pn7160_emul_stats_get(const struct emul *target, struct pn7160_emul_stats *stats);

/**
 * Lengths of the last read transfers (I2C) or read frame transfers (SPI,
 * the direction byte included), oldest first.
 *
 * @return How many were written to @p out.
 */
size_t pn7160_emul_read_lens(const struct emul *target, uint16_t *out, size_t cap);

/** Length of the last write transfer (I2C) or write frame without its direction byte (SPI). */
uint16_t pn7160_emul_last_write_len(const struct emul *target);

/** Direction byte of the last SPI write frame. */
uint8_t pn7160_emul_spi_last_write_dir(const struct emul *target);

/** Let @p skip read transfers through, then fail the next @p count (-EIO). */
void pn7160_emul_fail_read(const struct emul *target, uint32_t skip, uint32_t count);

/** Status of NCI_PROPRIETARY_ACT_RSP: 0x00 OK, 0x03 FAILED (UM11495 Table 38). */
void pn7160_emul_prop_act_status(const struct emul *target, uint8_t status);

/** Whether VEN is high, as the emulator last saw it. */
bool pn7160_emul_ven(const struct emul *target);

/** Whether the chip is in download mode (UM11495 section 13.2.1). */
bool pn7160_emul_download(const struct emul *target);

/** Whether IRQ is at its active level now. */
bool pn7160_emul_irq_active(const struct emul *target);

/**
 * Queue CORE_RESET_NTF with Reset Trigger 0xA0 (assert), Configuration
 * Status @p cfg_status and a 4-byte program counter, little endian (UM11495
 * section 5.4.9, Table 25; NCI 2.0 section 1.11 for the order).
 */
int pn7160_emul_assert_reset(const struct emul *target, uint8_t cfg_status, uint32_t pc);

#endif /* NFC_STACK_DRIVERS_NFC_PN7160_EMUL_H_ */
