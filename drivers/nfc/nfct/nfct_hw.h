/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.1.6, 8.1.7, 8.1.10 (tasks, events,
 *          interrupts), 8.13.3 (pin configuration), 8.13.12 (digital modulation signal) and
 *          8.13.14 (NFCT registers)
 */

/**
 * @file
 * @brief The one way the NFCT driver reaches the peripheral.
 *
 * Internal to the driver. Every register access goes through
 * nfct_hw_read() and nfct_hw_write(), and the crystal oscillator the
 * peripheral needs (datasheet section 8.13.1) through the three clock calls.
 * Two implementations exist and one is linked: nfct_hw_soc.c, the
 * peripheral of the SoC, and nfct_model.c, a model of the peripheral for
 * tests on boards that have none (NFC_STACK_NFCT_MODEL).
 *
 * Offsets, fields and values below are those of the register list of
 * section 8.13.14; a field is named after the register and the field as
 * the datasheet names them.
 */

#ifndef NFC_STACK_DRIVERS_NFC_NFCT_HW_H_
#define NFC_STACK_DRIVERS_NFC_NFCT_HW_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @name Tasks: write NFCT_TRIGGER to trigger (sections 8.1.6, 8.13.14.1 to 8.13.14.8) @{ */
#define NFCT_TASKS_ACTIVATE     0x000U
#define NFCT_TASKS_DISABLE      0x004U
#define NFCT_TASKS_SENSE        0x008U
#define NFCT_TASKS_STARTTX      0x00CU
#define NFCT_TASKS_STOPTX       0x010U
#define NFCT_TASKS_ENABLERXDATA 0x01CU
#define NFCT_TASKS_GOIDLE       0x024U
#define NFCT_TASKS_GOSLEEP      0x028U
/** Value that triggers a task (section 8.1.6). */
#define NFCT_TRIGGER            1U
/** @} */

/**
 * @name Events: 1 when generated, cleared by writing 0 (sections 8.1.7,
 * 8.13.14.17 to 8.13.14.31)
 * @{
 */
#define NFCT_EVENTS_READY             0x100U
#define NFCT_EVENTS_FIELDDETECTED     0x104U
#define NFCT_EVENTS_FIELDLOST         0x108U
#define NFCT_EVENTS_TXFRAMESTART      0x10CU
#define NFCT_EVENTS_TXFRAMEEND        0x110U
#define NFCT_EVENTS_RXFRAMESTART      0x114U
#define NFCT_EVENTS_RXFRAMEEND        0x118U
#define NFCT_EVENTS_ERROR             0x11CU
#define NFCT_EVENTS_RXERROR           0x128U
#define NFCT_EVENTS_ENDRX             0x12CU
#define NFCT_EVENTS_ENDTX             0x130U
#define NFCT_EVENTS_AUTOCOLRESSTARTED 0x138U
#define NFCT_EVENTS_COLLISION         0x148U
#define NFCT_EVENTS_SELECTED          0x14CU
#define NFCT_EVENTS_STARTED           0x150U
/** @} */

/** @name SHORTS, offset 0x200 (section 8.13.14.47) @{ */
#define NFCT_SHORTS                         0x200U
#define NFCT_SHORTS_FIELDDETECTED_ACTIVATE  BIT(0)
#define NFCT_SHORTS_FIELDLOST_SENSE         BIT(1)
#define NFCT_SHORTS_TXFRAMEEND_ENABLERXDATA BIT(5)
/** @} */

/**
 * @name INTEN, INTENSET, INTENCLR (sections 8.13.14.48 to 8.13.14.50): one
 * bit per event
 * @{
 */
#define NFCT_INTEN                 0x300U
#define NFCT_INTENSET              0x304U
#define NFCT_INTENCLR              0x308U
#define NFCT_INT_READY             BIT(0)
#define NFCT_INT_FIELDDETECTED     BIT(1)
#define NFCT_INT_FIELDLOST         BIT(2)
#define NFCT_INT_TXFRAMESTART      BIT(3)
#define NFCT_INT_TXFRAMEEND        BIT(4)
#define NFCT_INT_RXFRAMESTART      BIT(5)
#define NFCT_INT_RXFRAMEEND        BIT(6)
#define NFCT_INT_ERROR             BIT(7)
#define NFCT_INT_RXERROR           BIT(10)
#define NFCT_INT_ENDRX             BIT(11)
#define NFCT_INT_ENDTX             BIT(12)
#define NFCT_INT_AUTOCOLRESSTARTED BIT(14)
#define NFCT_INT_COLLISION         BIT(18)
#define NFCT_INT_SELECTED          BIT(19)
#define NFCT_INT_STARTED           BIT(20)
/** Every interrupt bit the register list defines. */
#define NFCT_INT_ALL                                                                               \
	(NFCT_INT_READY | NFCT_INT_FIELDDETECTED | NFCT_INT_FIELDLOST | NFCT_INT_TXFRAMESTART |    \
	 NFCT_INT_TXFRAMEEND | NFCT_INT_RXFRAMESTART | NFCT_INT_RXFRAMEEND | NFCT_INT_ERROR |      \
	 NFCT_INT_RXERROR | NFCT_INT_ENDRX | NFCT_INT_ENDTX | NFCT_INT_AUTOCOLRESSTARTED |         \
	 NFCT_INT_COLLISION | NFCT_INT_SELECTED | NFCT_INT_STARTED)
/** @} */

/** @name Status registers (sections 8.13.14.51 to 8.13.14.55) @{ */
/** Write 1 to clear a bit. */
#define NFCT_ERRORSTATUS                   0x404U
#define NFCT_ERRORSTATUS_FRAMEDELAYTIMEOUT BIT(0)
/** Write 1 to clear a bit. */
#define NFCT_FRAMESTATUS_RX                0x40CU
#define NFCT_FRAMESTATUS_RX_CRCERROR       BIT(0)
#define NFCT_FRAMESTATUS_RX_PARITYSTATUS   BIT(2)
#define NFCT_FRAMESTATUS_RX_OVERRUN        BIT(3)
#define NFCT_FRAMESTATUS_RX_ALL                                                                    \
	(NFCT_FRAMESTATUS_RX_CRCERROR | NFCT_FRAMESTATUS_RX_PARITYSTATUS |                         \
	 NFCT_FRAMESTATUS_RX_OVERRUN)
#define NFCT_NFCTAGSTATE               0x410U
#define NFCT_NFCTAGSTATE_MASK          GENMASK(2, 0)
/** Disabled or sense. */
#define NFCT_NFCTAGSTATE_DISABLED      0U
#define NFCT_NFCTAGSTATE_RAMPUP        2U
#define NFCT_NFCTAGSTATE_IDLE          3U
#define NFCT_NFCTAGSTATE_RECEIVE       4U
#define NFCT_NFCTAGSTATE_FRAMEDELAY    5U
#define NFCT_NFCTAGSTATE_TRANSMIT      6U
#define NFCT_SLEEPSTATE                0x420U
#define NFCT_SLEEPSTATE_SLEEPA         BIT(0)
#define NFCT_FIELDPRESENT              0x43CU
#define NFCT_FIELDPRESENT_FIELDPRESENT BIT(0)
#define NFCT_FIELDPRESENT_LOCKDETECT   BIT(1)
/** @} */

/** @name Frame timing controller (sections 8.13.7, 8.13.14.56 to 8.13.14.58) @{ */
#define NFCT_FRAMEDELAYMIN             0x504U
/** FRAMEDELAYMIN is 16 bits wide. */
#define NFCT_FRAMEDELAYMIN_MAX         0xFFFFU
#define NFCT_FRAMEDELAYMAX             0x508U
/** FRAMEDELAYMAX is 20 bits wide. */
#define NFCT_FRAMEDELAYMAX_MAX         0xFFFFFU
#define NFCT_FRAMEDELAYMODE            0x50CU
#define NFCT_FRAMEDELAYMODE_FREERUN    0U
#define NFCT_FRAMEDELAYMODE_WINDOW     1U
#define NFCT_FRAMEDELAYMODE_EXACTVAL   2U
#define NFCT_FRAMEDELAYMODE_WINDOWGRID 3U
/** @} */

/** @name EasyDMA and frame configuration (sections 8.13.4, 8.13.14.59 to 8.13.14.64) @{ */
#define NFCT_PACKETPTR                    0x510U
#define NFCT_MAXLEN                       0x514U
/** MAXLEN takes 0 to 257. */
#define NFCT_MAXLEN_MAX                   257U
#define NFCT_TXD_FRAMECONFIG              0x518U
#define NFCT_TXD_FRAMECONFIG_PARITY       BIT(0)
/** 1: unused bits are discarded at the start of the frame, 0: at its end. */
#define NFCT_TXD_FRAMECONFIG_DISCARDSTART BIT(1)
#define NFCT_TXD_FRAMECONFIG_SOF          BIT(2)
#define NFCT_TXD_FRAMECONFIG_CRC16TX      BIT(4)
/** Reset value of TXD.FRAMECONFIG: parity, discard at start, SoF, CRC16TX. */
#define NFCT_TXD_FRAMECONFIG_RESET        0x17U
#define NFCT_TXD_AMOUNT                   0x51CU
#define NFCT_AMOUNT_DATABITS_MASK         GENMASK(2, 0)
#define NFCT_AMOUNT_DATABYTES_SHIFT       3U
#define NFCT_AMOUNT_DATABYTES_MASK        GENMASK(11, 3)
#define NFCT_RXD_FRAMECONFIG              0x520U
#define NFCT_RXD_FRAMECONFIG_PARITY       BIT(0)
#define NFCT_RXD_FRAMECONFIG_SOF          BIT(2)
#define NFCT_RXD_FRAMECONFIG_CRC16RX      BIT(4)
/** Reset value of RXD.FRAMECONFIG: parity, SoF, CRC16RX. */
#define NFCT_RXD_FRAMECONFIG_RESET        0x15U
#define NFCT_RXD_AMOUNT                   0x524U
/** @} */

/** @name Identity for automatic collision resolution (sections 8.13.8, 8.13.14.68 to 8.13.14.73) @{
 */
#define NFCT_NFCID1_LAST               0x590U
#define NFCT_NFCID1_SECONDLAST         0x594U
#define NFCT_NFCID1_THIRDLAST          0x598U
#define NFCT_AUTOCOLRESCONFIG          0x59CU
/** MODE: 1 disables automatic collision resolution, 0 enables it. */
#define NFCT_AUTOCOLRESCONFIG_DISABLED BIT(0)
/** Bit 1 must be written as 1 whenever the register is written. */
#define NFCT_AUTOCOLRESCONFIG_BIT1     BIT(1)
#define NFCT_SENSRES                   0x5A0U
#define NFCT_SENSRES_BITFRAMESDD_MASK  GENMASK(4, 0)
/** RFU5, shall be 0. */
#define NFCT_SENSRES_RFU5              BIT(5)
#define NFCT_SENSRES_NFCIDSIZE_SHIFT   6U
#define NFCT_SENSRES_NFCIDSIZE_MASK    GENMASK(7, 6)
#define NFCT_SENSRES_NFCIDSIZE_SINGLE  0U
#define NFCT_SENSRES_NFCIDSIZE_DOUBLE  1U
#define NFCT_SENSRES_NFCIDSIZE_TRIPLE  2U
#define NFCT_SENSRES_PLATFCONFIG_MASK  GENMASK(11, 8)
/** RFU74, shall be 0. */
#define NFCT_SENSRES_RFU74_MASK        GENMASK(15, 12)
#define NFCT_SELRES                    0x5A4U
/** RFU10, RFU43 and RFU7, shall be 0. */
#define NFCT_SELRES_RFU_MASK           (GENMASK(1, 0) | GENMASK(4, 3) | BIT(7))
/**
 * The RFU bits CONFIG_NFC_STACK_NFCT_SELRES_RFU lets a SEL_RES carry: bits 0, 3 and 4
 * (in RFU10 and RFU43), the ones the bench run presented on air (doc/status.md).
 */
#define NFCT_SELRES_RFU_BENCH_MASK     (BIT(0) | BIT(3) | BIT(4))
/** CASCADE, controlled by the peripheral; shall be written 0. */
#define NFCT_SELRES_CASCADE            BIT(2)
#define NFCT_SELRES_PROTOCOL_MASK      GENMASK(6, 5)
#define NFCT_MODULATIONCTRL            0x52CU
#define NFCT_MODULATIONPSEL            0x538U
#define NFCT_PADCONFIG                 0x6D4U
#define NFCT_PADCONFIG_ENABLE          BIT(0)
/** @} */

/** One NFCT peripheral: what an implementation needs to reach it. */
struct nfct_hw {
	/** Base address of the register block (devicetree reg). */
	uintptr_t base;
	/** Its interrupt line (devicetree interrupts). */
	unsigned int irq;
};

/**
 * @brief Read a register.
 *
 * Any context; does not block.
 *
 * @param hw  The peripheral.
 * @param off Offset of the register, one of the NFCT_* offsets above.
 *
 * @return The value read.
 */
uint32_t nfct_hw_read(const struct nfct_hw *hw, uint32_t off);

/**
 * @brief Write a register, trigger a task or clear an event.
 *
 * Any context; does not block.
 *
 * @param hw  The peripheral.
 * @param off Offset of the register, one of the NFCT_* offsets above.
 * @param val The value.
 */
void nfct_hw_write(const struct nfct_hw *hw, uint32_t off, uint32_t val);

/**
 * @brief Whether the crystal oscillator the peripheral needs can be requested.
 *
 * Thread only; does not block.
 *
 * @param hw The peripheral.
 *
 * @return true if its clock controller is ready.
 */
bool nfct_hw_clock_ready(const struct nfct_hw *hw);

/**
 * @brief Request the crystal oscillator and wait until it runs.
 *
 * The peripheral needs it running before it is activated (section 8.13.1).
 * Thread only; blocks for up to @p timeout.
 *
 * @param hw      The peripheral.
 * @param timeout Longest wait.
 *
 * @retval 0    It runs; one request is held until nfct_hw_clock_off().
 * @retval -EIO It did not start in time or could not be requested; no
 *              request is held.
 */
int nfct_hw_clock_on(const struct nfct_hw *hw, k_timeout_t timeout);

/**
 * @brief Give back the request of nfct_hw_clock_on().
 *
 * Thread only; does not block.
 *
 * @param hw The peripheral.
 */
void nfct_hw_clock_off(const struct nfct_hw *hw);

/**
 * @brief Least time from field detection to activation, and from activation to the field re-check.
 *
 * CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US where the part needs it, 0
 * otherwise. Any context; does not block.
 *
 * @param hw The peripheral.
 *
 * @return Microseconds; 0 for none.
 */
uint32_t nfct_hw_activate_delay_us(const struct nfct_hw *hw);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_NFC_NFCT_HW_H_ */
