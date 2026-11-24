/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.1, 4.2, 4.3.1, 4.3.3, 4.4, 4.5, 5.5
 */

/*
 * ST25R3916 and ST25R3916B register map, direct commands and SPI mode bytes.
 *
 * Names follow the datasheets so that each one can be looked up there:
 *
 * - ST25R3916_REG_<TITLE>: the register's title in upper case with the word
 *   "register" dropped. A register in space B has ST25R3916_RS_B set in
 *   its value; the low byte is the address in both spaces.
 * - ST25R3916_BIT_<NAME>: one bit, named as in the register's table.
 * - ST25R3916_FIELD_<NAME>: adjacent bits the datasheet numbers name<n>..name0,
 *   for use with FIELD_PREP() and FIELD_GET(). A value that spans two
 *   registers gets the bit numbers it holds in its name. A field that fills
 *   its register has no macro.
 * - ST25R3916_CMD_<NAME>: a direct command, named as in the command table.
 *
 * Bit names are unique across the chip, so they carry no register prefix.
 * "DS12484" is DS12484 Rev 8 (ST25R3916, ST25R3917) and "DS13541" is DS13541
 * Rev 11 (ST25R3916B, ST25R3917B, ST25R3919B). An entry that exists on one
 * chip only says so.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_REG_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_REG_H_

#include <zephyr/sys/util.h>

/* The FIFO depth, ST25R3916_FIFO_SIZE, is in the chip's public header. */
#include <nfc_stack/drivers/st25r3916.h>

/*
 * First byte of an SPI frame. DS12484 Table 11; DS13541 Table 12.
 * A register address or a command code is ORed into the low six bits of the
 * first three.
 */
#define ST25R3916_SPI_REG_WRITE               0x00
#define ST25R3916_SPI_REG_READ                0x40
#define ST25R3916_SPI_CMD                     0xC0
#define ST25R3916_SPI_FIFO_LOAD               0x80
#define ST25R3916_SPI_FIFO_READ               0x9F
#define ST25R3916_SPI_PT_MEMORY_LOAD_A_CONFIG 0xA0
#define ST25R3916_SPI_PT_MEMORY_LOAD_F_CONFIG 0xA8
#define ST25R3916_SPI_PT_MEMORY_LOAD_TSN      0xAC
#define ST25R3916_SPI_PT_MEMORY_READ          0xBF

/* The low six bits of a register mode byte: the address. Same tables. */
#define ST25R3916_SPI_ADDR_MASK GENMASK(5, 0)

/*
 * Fastest SPI clock. Above 5 MHz the datasheets give the read timing only for
 * an I/O supply of 3.0 V or more. DS12484 Tables 124 and 125; DS13541 Tables
 * 128 and 129.
 */
#define ST25R3916_SPI_MAX_HZ 10000000

/* Registers per space. DS12484 section 4.5; DS13541 section 4.5. */
#define ST25R3916_REG_COUNT 64

/*
 * Passive target memory: first location and length of each area that has a
 * load mode. DS12484 Table 7; DS13541 Table 8.
 */
#define ST25R3916_PT_MEMORY_A_CONFIG_START 0
#define ST25R3916_PT_MEMORY_A_CONFIG_LEN   15
#define ST25R3916_PT_MEMORY_F_CONFIG_START 15
#define ST25R3916_PT_MEMORY_F_CONFIG_LEN   21
#define ST25R3916_PT_MEMORY_TSN_START      36
#define ST25R3916_PT_MEMORY_TSN_LEN        12
#define ST25R3916_PT_MEMORY_SIZE           48

/* IC type code, bits 7:3 of the IC identity register. DS12484 Table 117; DS13541 Table 121. */
#define ST25R3916_IC_TYPE_ST25R3916  0x05
#define ST25R3916_IC_TYPE_ST25R3916B 0x06

/*
 * Carrier frequency in Hz: the 27.12 MHz crystal divided by two. The chip's
 * timers count its periods. DS12484 section 4.2.6; DS13541 section 4.2.5.
 */
#define ST25R3916_FC_HZ 13560000

/*
 * Carrier periods per step of the No-response timer, without and with
 * nrt_step. DS12484 Tables 49 to 51; DS13541 Tables 49 to 51. The fine step
 * is the one in the public header.
 */
#define ST25R3916_NRT_STEP_FC      ST25R3916_NFCA_NO_RESPONSE_STEP_FC
#define ST25R3916_NRT_STEP_LONG_FC 4096

/* om value for ISO14443A as initiator. DS12484 Table 23; DS13541 Table 24. */
#define ST25R3916_OM_ISO14443A 1

/* tx_rate and rx_rate value for fc/128, 106 kbit/s. DS12484 Table 26; DS13541 Table 27. */
#define ST25R3916_RATE_FC_128 0

/*
 * Test register write the ST25R3916 needs once after power-on and again after
 * each Set default: Test access (FCh), then address 04h, then value 10h. Without
 * it the chip's overheat protection can trip below its junction temperature
 * limit. DS12484 Rev 8 section 4.1 (Power-on sequence), page 23. DS13541
 * section 4.1 lists no such write for the ST25R3916B.
 */
#define ST25R3916_TEST_POWER_ON_ADDR  0x04
#define ST25R3916_TEST_POWER_ON_VALUE 0x10

/*
 * Direct commands: the whole byte on the wire. DS12484 Table 13; DS13541
 * Table 14.
 */
#define ST25R3916_CMD_SET_DEFAULT                 0xC0
#define ST25R3916_CMD_STOP_ALL_ACTIVITIES         0xC2
#define ST25R3916_CMD_TRANSMIT_WITH_CRC           0xC4
#define ST25R3916_CMD_TRANSMIT_WITHOUT_CRC        0xC5
#define ST25R3916_CMD_TRANSMIT_REQA               0xC6
#define ST25R3916_CMD_TRANSMIT_WUPA               0xC7
#define ST25R3916_CMD_NFC_INITIAL_FIELD_ON        0xC8
#define ST25R3916_CMD_NFC_RESPONSE_FIELD_ON       0xC9
#define ST25R3916_CMD_GO_TO_SENSE                 0xCD
#define ST25R3916_CMD_GO_TO_SLEEP                 0xCE
#define ST25R3916_CMD_MASK_RECEIVE_DATA           0xD0
#define ST25R3916_CMD_UNMASK_RECEIVE_DATA         0xD1
#define ST25R3916_CMD_CHANGE_AM_MODULATION_STATE  0xD2
#define ST25R3916_CMD_MEASURE_AMPLITUDE           0xD3
#define ST25R3916_CMD_RESET_RX_GAIN               0xD5
#define ST25R3916_CMD_ADJUST_REGULATORS           0xD6
#define ST25R3916_CMD_CALIBRATE_DRIVER_TIMING     0xD8
#define ST25R3916_CMD_MEASURE_PHASE               0xD9
#define ST25R3916_CMD_CLEAR_RSSI                  0xDA
#define ST25R3916_CMD_CLEAR_FIFO                  0xDB
#define ST25R3916_CMD_ENTER_TRANSPARENT_MODE      0xDC
#define ST25R3916_CMD_CALIBRATE_CAPACITIVE_SENSOR 0xDD /* ST25R3916 only */
#define ST25R3916_CMD_MEASURE_CAPACITANCE         0xDE /* ST25R3916 only */
#define ST25R3916_CMD_MEASURE_POWER_SUPPLY        0xDF
#define ST25R3916_CMD_START_GENERAL_PURPOSE_TIMER 0xE0
#define ST25R3916_CMD_START_WAKE_UP_TIMER         0xE1
#define ST25R3916_CMD_START_MASK_RECEIVE_TIMER    0xE2
#define ST25R3916_CMD_START_NO_RESPONSE_TIMER     0xE3
#define ST25R3916_CMD_START_PPON2_TIMER           0xE4
#define ST25R3916_CMD_STOP_NO_RESPONSE_TIMER      0xE8
#define ST25R3916_CMD_TRIGGER_RC_CALIBRATION      0xEA /* ST25R3916B only */
#define ST25R3916_CMD_REGISTER_SPACE_B_ACCESS     0xFB
#define ST25R3916_CMD_TEST_ACCESS                 0xFC

/*
 * Set in a register identifier to select register space B, which both
 * datasheets call Rs-B. DS12484 section 4.5; DS13541 section 4.5.
 */
#define ST25R3916_RS_B BIT(8)

/* Register space A. */

/* IO configuration register 1. DS12484 Table 19; DS13541 Table 20. */
#define ST25R3916_REG_IO_CONFIGURATION_1 0x00
#define ST25R3916_BIT_SINGLE             BIT(7)
#define ST25R3916_BIT_RFO2               BIT(6)
#define ST25R3916_FIELD_I2C_THD          GENMASK(5, 4)
#define ST25R3916_FIELD_OUT_CL           GENMASK(2, 1)
#define ST25R3916_BIT_LF_CLK_OFF         BIT(0)

/* IO configuration register 2. DS12484 Table 20; DS13541 Table 21. */
#define ST25R3916_REG_IO_CONFIGURATION_2 0x01
#define ST25R3916_BIT_SUP3V              BIT(7)
#define ST25R3916_BIT_VSPD_OFF           BIT(6)
#define ST25R3916_BIT_AAT_EN             BIT(5)
#define ST25R3916_BIT_MISO_PD2           BIT(4)
#define ST25R3916_BIT_MISO_PD1           BIT(3)
#define ST25R3916_BIT_IO_DRV_LVL         BIT(2)
#define ST25R3916_BIT_AM_REF_RF          BIT(1)
#define ST25R3916_BIT_ACT_AMSINK         BIT(0) /* ST25R3916B only */
#define ST25R3916_BIT_SLOW_UP            BIT(0) /* ST25R3916 only */

/* Operation control register. DS12484 Table 21; DS13541 Table 22. */
#define ST25R3916_REG_OPERATION_CONTROL 0x02
#define ST25R3916_BIT_EN                BIT(7)
#define ST25R3916_BIT_RX_EN             BIT(6)
#define ST25R3916_BIT_RX_CHN            BIT(5)
#define ST25R3916_BIT_RX_MAN            BIT(4)
#define ST25R3916_BIT_TX_EN             BIT(3)
#define ST25R3916_BIT_WU                BIT(2)
#define ST25R3916_FIELD_EN_FD_C         GENMASK(1, 0)

/* Mode definition register. DS12484 Table 22; DS13541 Table 23. */
#define ST25R3916_REG_MODE_DEFINITION 0x03
#define ST25R3916_BIT_TARG            BIT(7)
#define ST25R3916_FIELD_OM            GENMASK(6, 3)
#define ST25R3916_BIT_TR_AM           BIT(2)
#define ST25R3916_FIELD_NFC_AR        GENMASK(1, 0)

/* Bit rate definition register. DS12484 Table 25; DS13541 Table 26. */
#define ST25R3916_REG_BIT_RATE_DEFINITION 0x04
#define ST25R3916_FIELD_TX_RATE           GENMASK(5, 4)
#define ST25R3916_FIELD_RX_RATE           GENMASK(1, 0)

/* ISO14443A and NFC 106kb/s settings register. DS12484 Table 27; DS13541 Table 28. */
#define ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS 0x05
#define ST25R3916_BIT_NO_TX_PAR                          BIT(7)
#define ST25R3916_BIT_NO_RX_PAR                          BIT(6)
#define ST25R3916_BIT_NFC_F0                             BIT(5)
#define ST25R3916_FIELD_P_LEN                            GENMASK(4, 1)
#define ST25R3916_BIT_ANTCL                              BIT(0)

/* ISO14443B settings register 1. DS12484 Table 29; DS13541 Table 30. */
#define ST25R3916_REG_ISO14443B_SETTINGS_1 0x06
#define ST25R3916_FIELD_EGT                GENMASK(7, 5)
#define ST25R3916_BIT_SOF_0                BIT(4)
#define ST25R3916_BIT_SOF_1                BIT(3)
#define ST25R3916_BIT_EOF                  BIT(2)
#define ST25R3916_BIT_HALF                 BIT(1)
#define ST25R3916_BIT_RX_ST_OM             BIT(0) /* ST25R3916 only */

/* ISO14443B and FeliCa settings register. DS12484 Table 30; DS13541 Table 31. */
#define ST25R3916_REG_ISO14443B_AND_FELICA_SETTINGS 0x07
#define ST25R3916_FIELD_TR1                         GENMASK(7, 6)
#define ST25R3916_BIT_NO_SOF                        BIT(5)
#define ST25R3916_BIT_NO_EOF                        BIT(4)
#define ST25R3916_FIELD_F_P                         GENMASK(1, 0)

/* NFCIP-1 passive target definition register. DS12484 Table 32; DS13541 Table 33. */
#define ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION 0x08
#define ST25R3916_FIELD_FDEL                            GENMASK(7, 4)
#define ST25R3916_BIT_D_AC_AP2P                         BIT(3)
#define ST25R3916_BIT_D_212_424_1R                      BIT(2)
#define ST25R3916_BIT_D_106_AC_A                        BIT(0)

/* Stream mode definition register. DS12484 Table 33; DS13541 Table 34. */
#define ST25R3916_REG_STREAM_MODE_DEFINITION 0x09
#define ST25R3916_FIELD_SCF                  GENMASK(6, 5)
#define ST25R3916_FIELD_SCP                  GENMASK(4, 3)
#define ST25R3916_FIELD_STX                  GENMASK(2, 0)

/* Auxiliary definition register. DS12484 Table 36; DS13541 Table 37. */
#define ST25R3916_REG_AUXILIARY_DEFINITION 0x0A
#define ST25R3916_BIT_NO_CRC_RX            BIT(7)
#define ST25R3916_FIELD_NFC_ID             GENMASK(5, 4)
#define ST25R3916_BIT_MFAZ_CL90            BIT(3)
#define ST25R3916_BIT_DIS_CORR             BIT(2)
#define ST25R3916_FIELD_NFC_N              GENMASK(1, 0)

/* Receiver configuration register 1. DS12484 Table 40; DS13541 Table 40. */
#define ST25R3916_REG_RECEIVER_CONFIGURATION_1 0x0B
#define ST25R3916_BIT_CH_SEL                   BIT(7)
#define ST25R3916_FIELD_LP                     GENMASK(6, 4)
#define ST25R3916_BIT_Z600K                    BIT(3)
#define ST25R3916_BIT_H200                     BIT(2)
#define ST25R3916_BIT_H80                      BIT(1)
#define ST25R3916_BIT_Z12K                     BIT(0)

/* Receiver configuration register 2. DS12484 Table 41; DS13541 Table 41. */
#define ST25R3916_REG_RECEIVER_CONFIGURATION_2 0x0C
#define ST25R3916_BIT_DEMOD_MODE               BIT(7)
#define ST25R3916_BIT_AMD_SEL                  BIT(6)
#define ST25R3916_BIT_SQM_DYN                  BIT(5)
#define ST25R3916_BIT_PULZ_61                  BIT(4)
#define ST25R3916_BIT_AGC_EN                   BIT(3)
#define ST25R3916_BIT_AGC_M                    BIT(2)
#define ST25R3916_BIT_AGC_ALG                  BIT(1)
#define ST25R3916_BIT_AGC6_3                   BIT(0)

/* Receiver configuration register 3. DS12484 Table 42; DS13541 Table 42. */
#define ST25R3916_REG_RECEIVER_CONFIGURATION_3 0x0D
#define ST25R3916_FIELD_RG1_AM                 GENMASK(7, 5)
#define ST25R3916_FIELD_RG1_PM                 GENMASK(4, 2)
#define ST25R3916_BIT_LF_EN                    BIT(1)
#define ST25R3916_BIT_LF_OP                    BIT(0)

/* Receiver configuration register 4. DS12484 Table 43; DS13541 Table 43. */
#define ST25R3916_REG_RECEIVER_CONFIGURATION_4 0x0E
#define ST25R3916_FIELD_RG2_AM                 GENMASK(7, 4)
#define ST25R3916_FIELD_RG2_PM                 GENMASK(3, 0)

/* Mask receive timer register. DS12484 Table 48; DS13541 Table 48. */
#define ST25R3916_REG_MASK_RECEIVE_TIMER 0x0F

/* No-response timer register 1. DS12484 Table 49; DS13541 Table 49. */
#define ST25R3916_REG_NO_RESPONSE_TIMER_1 0x10

/* No-response timer register 2. DS12484 Table 50; DS13541 Table 50. */
#define ST25R3916_REG_NO_RESPONSE_TIMER_2 0x11

/* Timer and EMV control register. DS12484 Table 51; DS13541 Table 51. */
#define ST25R3916_REG_TIMER_AND_EMV_CONTROL 0x12
#define ST25R3916_FIELD_GPTC                GENMASK(7, 5)
#define ST25R3916_BIT_MRT_STEP              BIT(3)
#define ST25R3916_BIT_NRT_NFC               BIT(2)
#define ST25R3916_BIT_NRT_EMV               BIT(1)
#define ST25R3916_BIT_NRT_STEP              BIT(0)

/* General purpose timer register 1. DS12484 Table 53; DS13541 Table 53. */
#define ST25R3916_REG_GENERAL_PURPOSE_TIMER_1 0x13

/* General purpose timer register 2. DS12484 Table 54; DS13541 Table 54. */
#define ST25R3916_REG_GENERAL_PURPOSE_TIMER_2 0x14

/* PPON2 field waiting register. DS12484 Table 55; DS13541 Table 55. */
#define ST25R3916_REG_PPON2_FIELD_WAITING 0x15

/* Mask main interrupt register. DS12484 Table 58; DS13541 Table 58. */
#define ST25R3916_REG_MASK_MAIN_INTERRUPT 0x16
#define ST25R3916_BIT_M_OSC               BIT(7)
#define ST25R3916_BIT_M_WL                BIT(6)
#define ST25R3916_BIT_M_RXS               BIT(5)
#define ST25R3916_BIT_M_RXE               BIT(4)
#define ST25R3916_BIT_M_TXE               BIT(3)
#define ST25R3916_BIT_M_COL               BIT(2)
#define ST25R3916_BIT_M_RX_REST           BIT(1)

/* Mask timer and NFC interrupt register. DS12484 Table 59; DS13541 Table 59. */
#define ST25R3916_REG_MASK_TIMER_AND_NFC_INTERRUPT 0x17
#define ST25R3916_BIT_M_DCT                        BIT(7)
#define ST25R3916_BIT_M_NRE                        BIT(6)
#define ST25R3916_BIT_M_GPE                        BIT(5)
#define ST25R3916_BIT_M_EON                        BIT(4)
#define ST25R3916_BIT_M_EOF                        BIT(3)
#define ST25R3916_BIT_M_CAC                        BIT(2)
#define ST25R3916_BIT_M_CAT                        BIT(1)
#define ST25R3916_BIT_M_NFCT                       BIT(0)

/* Mask error and wake-up interrupt register. DS12484 Table 60; DS13541 Table 60. */
#define ST25R3916_REG_MASK_ERROR_AND_WAKE_UP_INTERRUPT 0x18
#define ST25R3916_BIT_M_CRC                            BIT(7)
#define ST25R3916_BIT_M_PAR                            BIT(6)
#define ST25R3916_BIT_M_ERR2                           BIT(5)
#define ST25R3916_BIT_M_ERR1                           BIT(4)
#define ST25R3916_BIT_M_WT                             BIT(3)
#define ST25R3916_BIT_M_WAM                            BIT(2)
#define ST25R3916_BIT_M_WPH                            BIT(1)
#define ST25R3916_BIT_M_WCAP                           BIT(0) /* ST25R3916 only */

/* Mask passive target interrupt register. DS12484 Table 61; DS13541 Table 61. */
#define ST25R3916_REG_MASK_PASSIVE_TARGET_INTERRUPT 0x19
#define ST25R3916_BIT_M_PPON2                       BIT(7)
#define ST25R3916_BIT_M_SL_WL                       BIT(6)
#define ST25R3916_BIT_M_APON                        BIT(5)
#define ST25R3916_BIT_M_RXE_PTA                     BIT(4)
#define ST25R3916_BIT_M_WU_F                        BIT(3)
#define ST25R3916_BIT_M_WU_A_STAR                   BIT(1)
#define ST25R3916_BIT_M_WU_A                        BIT(0)

/* Main interrupt register, read-only. DS12484 Table 62; DS13541 Table 62. */
#define ST25R3916_REG_MAIN_INTERRUPT 0x1A
#define ST25R3916_BIT_I_OSC          BIT(7)
#define ST25R3916_BIT_I_WL           BIT(6)
#define ST25R3916_BIT_I_RXS          BIT(5)
#define ST25R3916_BIT_I_RXE          BIT(4)
#define ST25R3916_BIT_I_TXE          BIT(3)
#define ST25R3916_BIT_I_COL          BIT(2)
#define ST25R3916_BIT_I_RX_REST      BIT(1)

/* Timer and NFC interrupt register, read-only. DS12484 Table 63; DS13541 Table 63. */
#define ST25R3916_REG_TIMER_AND_NFC_INTERRUPT 0x1B
#define ST25R3916_BIT_I_DCT                   BIT(7)
#define ST25R3916_BIT_I_NRE                   BIT(6)
#define ST25R3916_BIT_I_GPE                   BIT(5)
#define ST25R3916_BIT_I_EON                   BIT(4)
#define ST25R3916_BIT_I_EOF                   BIT(3)
#define ST25R3916_BIT_I_CAC                   BIT(2)
#define ST25R3916_BIT_I_CAT                   BIT(1)
#define ST25R3916_BIT_I_NFCT                  BIT(0)

/* Error and wake-up interrupt register, read-only. DS12484 Table 64; DS13541 Table 64. */
#define ST25R3916_REG_ERROR_AND_WAKE_UP_INTERRUPT 0x1C
#define ST25R3916_BIT_I_CRC                       BIT(7)
#define ST25R3916_BIT_I_PAR                       BIT(6)
#define ST25R3916_BIT_I_ERR2                      BIT(5)
#define ST25R3916_BIT_I_ERR1                      BIT(4)
#define ST25R3916_BIT_I_WT                        BIT(3)
#define ST25R3916_BIT_I_WAM                       BIT(2)
#define ST25R3916_BIT_I_WPH                       BIT(1)
#define ST25R3916_BIT_I_WCAP                      BIT(0) /* ST25R3916 only */

/* Passive target interrupt register, read-only. DS12484 Table 65; DS13541 Table 65. */
#define ST25R3916_REG_PASSIVE_TARGET_INTERRUPT 0x1D
#define ST25R3916_BIT_I_PPON2                  BIT(7)
#define ST25R3916_BIT_I_SL_WL                  BIT(6)
#define ST25R3916_BIT_I_APON                   BIT(5)
#define ST25R3916_BIT_I_RXE_PTA                BIT(4)
#define ST25R3916_BIT_I_WU_F                   BIT(3)
#define ST25R3916_BIT_I_WU_A_STAR              BIT(1)
#define ST25R3916_BIT_I_WU_A                   BIT(0)

/* FIFO status register 1, read-only. DS12484 Table 66; DS13541 Table 66. */
#define ST25R3916_REG_FIFO_STATUS_1 0x1E

/* FIFO status register 2, read-only. DS12484 Table 67; DS13541 Table 67. */
#define ST25R3916_REG_FIFO_STATUS_2 0x1F
#define ST25R3916_FIELD_FIFO_B_9_8  GENMASK(7, 6)
#define ST25R3916_BIT_FIFO_UNF      BIT(5)
#define ST25R3916_BIT_FIFO_OVR      BIT(4)
#define ST25R3916_FIELD_FIFO_LB     GENMASK(3, 1)
#define ST25R3916_BIT_NP_LB         BIT(0)

/* Collision display register, read-only. DS12484 Table 68; DS13541 Table 68. */
#define ST25R3916_REG_COLLISION_DISPLAY 0x20
#define ST25R3916_FIELD_C_BYTE          GENMASK(7, 4)
#define ST25R3916_FIELD_C_BIT           GENMASK(3, 1)
#define ST25R3916_BIT_C_PB              BIT(0)

/* Passive target display register, read-only. DS12484 Table 69; DS13541 Table 69. */
#define ST25R3916_REG_PASSIVE_TARGET_DISPLAY 0x21
#define ST25R3916_FIELD_PTA_STATE            GENMASK(3, 0)

/* Number of transmitted bytes register 1. DS12484 Table 70; DS13541 Table 70. */
#define ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1 0x22

/* Number of transmitted bytes register 2. DS12484 Table 71; DS13541 Table 71. */
#define ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2 0x23
#define ST25R3916_FIELD_NTX                         GENMASK(7, 3)
#define ST25R3916_FIELD_NBTX                        GENMASK(2, 0)

/* Bit rate detection display register, read-only. DS12484 Table 72; DS13541 Table 72. */
#define ST25R3916_REG_BIT_RATE_DETECTION_DISPLAY 0x24
#define ST25R3916_FIELD_NFC_RATE                 GENMASK(5, 4)
#define ST25R3916_BIT_PPT2_ON                    BIT(3)
#define ST25R3916_BIT_GPT_ON                     BIT(2)
#define ST25R3916_BIT_NRT_ON                     BIT(1)
#define ST25R3916_BIT_MRT_ON                     BIT(0)

/* A/D converter output register, read-only. DS12484 Table 73; DS13541 Table 73. */
#define ST25R3916_REG_A_D_CONVERTER_OUTPUT 0x25

/* Antenna tuning control register 1. DS12484 Table 74; DS13541 Table 74. */
#define ST25R3916_REG_ANTENNA_TUNING_CONTROL_1 0x26

/* Antenna tuning control register 2. DS12484 Table 75; DS13541 Table 75. */
#define ST25R3916_REG_ANTENNA_TUNING_CONTROL_2 0x27

/* TX driver register. DS12484 Table 76; DS13541 Table 76. */
#define ST25R3916_REG_TX_DRIVER 0x28
#define ST25R3916_FIELD_AM_MOD  GENMASK(7, 4)
#define ST25R3916_FIELD_D_RES   GENMASK(3, 0)

/* Passive target modulation register. DS12484 Table 80; DS13541 Table 80. */
#define ST25R3916_REG_PASSIVE_TARGET_MODULATION 0x29
#define ST25R3916_FIELD_PTM_RES                 GENMASK(7, 4)
#define ST25R3916_FIELD_PT_RES                  GENMASK(3, 0)

/* External field detector activation threshold register. DS12484 Table 83; DS13541 Table 83. */
#define ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_ACTIVATION_THRESHOLD 0x2A
#define ST25R3916_FIELD_TRG_L                                      GENMASK(6, 4)
#define ST25R3916_FIELD_RFE_T                                      GENMASK(3, 0)

/* External field detector deactivation threshold register. DS12484 Table 86; DS13541 Table 86. */
#define ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_DEACTIVATION_THRESHOLD 0x2B
#define ST25R3916_FIELD_TRG_LD                                       GENMASK(6, 4)
#define ST25R3916_FIELD_RFE_TD                                       GENMASK(3, 0)

/* Regulator voltage control register. DS12484 Table 90; DS13541 Table 90. */
#define ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL 0x2C
#define ST25R3916_BIT_REG_S                     BIT(7)
#define ST25R3916_FIELD_REGE                    GENMASK(6, 3)
#define ST25R3916_FIELD_MPSV                    GENMASK(2, 0)

/* RSSI display register, read-only. DS12484 Table 93; DS13541 Table 93. */
#define ST25R3916_REG_RSSI_DISPLAY 0x2D
#define ST25R3916_FIELD_RSSI_AM    GENMASK(7, 4)
#define ST25R3916_FIELD_RSSI_PM    GENMASK(3, 0)

/* Gain reduction state register, read-only. DS12484 Table 95; DS13541 Table 95. */
#define ST25R3916_REG_GAIN_REDUCTION_STATE 0x2E
#define ST25R3916_FIELD_GS_AM              GENMASK(7, 4)
#define ST25R3916_FIELD_GS_PM              GENMASK(3, 0)

/* Capacitive sensor control register. DS12484 Table 96. ST25R3916 only. */
#define ST25R3916_REG_CAPACITIVE_SENSOR_CONTROL 0x2F
#define ST25R3916_FIELD_CS_MCAL                 GENMASK(7, 3)
#define ST25R3916_FIELD_CS_G                    GENMASK(2, 0)

/* Capacitive sensor display register, read-only. DS12484 Table 97. ST25R3916 only. */
#define ST25R3916_REG_CAPACITIVE_SENSOR_DISPLAY 0x30
#define ST25R3916_FIELD_CS_CAL                  GENMASK(7, 3)
#define ST25R3916_BIT_CS_CAL_END                BIT(2)
#define ST25R3916_BIT_CS_CAL_ERR                BIT(1)

/* Auxiliary display register, read-only. DS12484 Table 98; DS13541 Table 98. */
#define ST25R3916_REG_AUXILIARY_DISPLAY 0x31
#define ST25R3916_BIT_A_CHA             BIT(7)
#define ST25R3916_BIT_EFD_O             BIT(6)
#define ST25R3916_BIT_TX_ON             BIT(5)
#define ST25R3916_BIT_OSC_OK            BIT(4)
#define ST25R3916_BIT_RX_ON             BIT(3)
#define ST25R3916_BIT_RX_ACT            BIT(2)
#define ST25R3916_BIT_EN_PEER           BIT(1)
#define ST25R3916_BIT_EN_AC             BIT(0)

/* Wake-up timer control register. DS12484 Table 103; DS13541 Table 103. */
#define ST25R3916_REG_WAKE_UP_TIMER_CONTROL 0x32
#define ST25R3916_BIT_WUR                   BIT(7)
#define ST25R3916_FIELD_WUT                 GENMASK(6, 4)
#define ST25R3916_BIT_WTO                   BIT(3)
#define ST25R3916_BIT_WAM                   BIT(2)
#define ST25R3916_BIT_WPH                   BIT(1)
#define ST25R3916_BIT_WCAP                  BIT(0) /* ST25R3916 only */

/*
 * Amplitude measurement configuration register. DS12484 Table 105; DS13541 Table 105. In the table
 * bit 1 is printed as am_aew2.
 */
#define ST25R3916_REG_AMPLITUDE_MEASUREMENT_CONFIGURATION 0x33
#define ST25R3916_FIELD_AM_D                              GENMASK(7, 4)
#define ST25R3916_BIT_AM_AAM                              BIT(3)
#define ST25R3916_FIELD_AM_AEW                            GENMASK(2, 1)
#define ST25R3916_BIT_AM_AE                               BIT(0)

/* Amplitude measurement reference register. DS12484 Table 106; DS13541 Table 106. */
#define ST25R3916_REG_AMPLITUDE_MEASUREMENT_REFERENCE 0x34

/*
 * Amplitude measurement auto-averaging display register, read-only. DS12484 Table 107; DS13541
 * Table 113.
 */
#define ST25R3916_REG_AMPLITUDE_MEASUREMENT_AUTO_AVERAGING_DISPLAY 0x35

/* Amplitude measurement display register, read-only. DS12484 Table 108; DS13541 Table 114. */
#define ST25R3916_REG_AMPLITUDE_MEASUREMENT_DISPLAY 0x36

/* Phase measurement configuration register. DS12484 Table 109; DS13541 Table 115. */
#define ST25R3916_REG_PHASE_MEASUREMENT_CONFIGURATION 0x37
#define ST25R3916_FIELD_PM_D                          GENMASK(7, 4)
#define ST25R3916_BIT_PM_AAM                          BIT(3)
#define ST25R3916_FIELD_PM_AEW                        GENMASK(2, 1)
#define ST25R3916_BIT_PM_AE                           BIT(0)

/* Phase measurement reference register. DS12484 Table 110; DS13541 Table 116. */
#define ST25R3916_REG_PHASE_MEASUREMENT_REFERENCE 0x38

/*
 * Phase measurement auto-averaging display register, read-only. DS12484 Table 111; DS13541 Table
 * 117.
 */
#define ST25R3916_REG_PHASE_MEASUREMENT_AUTO_AVERAGING_DISPLAY 0x39

/* Phase measurement display register, read-only. DS12484 Table 112; DS13541 Table 118. */
#define ST25R3916_REG_PHASE_MEASUREMENT_DISPLAY 0x3A

/* Capacitance measurement configuration register. DS12484 Table 113. ST25R3916 only. */
#define ST25R3916_REG_CAPACITANCE_MEASUREMENT_CONFIGURATION 0x3B
#define ST25R3916_FIELD_CM_D                                GENMASK(7, 4)
#define ST25R3916_BIT_CM_AAM                                BIT(3)
#define ST25R3916_FIELD_CM_AEW                              GENMASK(2, 1)
#define ST25R3916_BIT_CM_AE                                 BIT(0)

/* Measurement TX delay. DS13541 Table 119. ST25R3916B only. */
#define ST25R3916_REG_MEASUREMENT_TX_DELAY 0x3B
#define ST25R3916_BIT_M_PHASE_ANA          BIT(7)
#define ST25R3916_BIT_M_AMP_ANA            BIT(6)
#define ST25R3916_FIELD_MEAS_TX_DEL        GENMASK(3, 0)

/* Capacitance measurement reference register. DS12484 Table 114. ST25R3916 only. */
#define ST25R3916_REG_CAPACITANCE_MEASUREMENT_REFERENCE 0x3C

/*
 * Capacitance measurement auto-averaging display register, read-only. DS12484 Table 115. ST25R3916
 * only.
 */
#define ST25R3916_REG_CAPACITANCE_MEASUREMENT_AUTO_AVERAGING_DISPLAY 0x3D

/* Capacitance measurement display register, read-only. DS12484 Table 116. ST25R3916 only. */
#define ST25R3916_REG_CAPACITANCE_MEASUREMENT_DISPLAY 0x3E

/* IC identity register, read-only. DS12484 Table 117; DS13541 Table 121. */
#define ST25R3916_REG_IC_IDENTITY 0x3F
#define ST25R3916_FIELD_IC_TYPE   GENMASK(7, 3)
#define ST25R3916_FIELD_IC_REV    GENMASK(2, 0)

/* Register space B. */

/* EMD suppression configuration register. DS12484 Table 38; DS13541 Table 38. */
#define ST25R3916_REG_EMD_SUPPRESSION_CONFIGURATION (ST25R3916_RS_B | 0x05)
#define ST25R3916_BIT_EMD_EMV                       BIT(7)
#define ST25R3916_BIT_RX_START_EMV                  BIT(6)
#define ST25R3916_FIELD_EMD_THLD                    GENMASK(3, 0)

/* Subcarrier start timer register. DS12484 Table 39; DS13541 Table 39. */
#define ST25R3916_REG_SUBCARRIER_START_TIMER (ST25R3916_RS_B | 0x06)
#define ST25R3916_FIELD_SST                  GENMASK(4, 0)

/* P2P receiver configuration register 1. DS12484 Table 44; DS13541 Table 44. */
#define ST25R3916_REG_P2P_RECEIVER_CONFIGURATION_1 (ST25R3916_RS_B | 0x0B)
#define ST25R3916_BIT_OOK_FD                       BIT(7)
#define ST25R3916_FIELD_OOK_RC                     GENMASK(6, 5)
#define ST25R3916_FIELD_OOK_THD                    GENMASK(4, 3)
#define ST25R3916_FIELD_ASK_RC                     GENMASK(2, 1)
#define ST25R3916_BIT_ASK_THD                      BIT(0)

/* Correlator configuration register 1. DS12484 Table 46; DS13541 Table 46. */
#define ST25R3916_REG_CORRELATOR_CONFIGURATION_1 (ST25R3916_RS_B | 0x0C)

/* Correlator configuration register 2. DS12484 Table 47; DS13541 Table 47. */
#define ST25R3916_REG_CORRELATOR_CONFIGURATION_2 (ST25R3916_RS_B | 0x0D)
#define ST25R3916_FIELD_CORR_S_9_8               GENMASK(1, 0)
#define ST25R3916_BIT_CORR_S8                    BIT(0)

/* Squelch timer register. DS12484 Table 56; DS13541 Table 56. */
#define ST25R3916_REG_SQUELCH_TIMER (ST25R3916_RS_B | 0x0F)

/* NFC field on guard timer register. DS12484 Table 57; DS13541 Table 57. */
#define ST25R3916_REG_NFC_FIELD_ON_GUARD_TIMER (ST25R3916_RS_B | 0x15)

/* Auxiliary modulation setting register. DS12484 Table 79; DS13541 Table 79. */
#define ST25R3916_REG_AUXILIARY_MODULATION_SETTING (ST25R3916_RS_B | 0x28)
#define ST25R3916_BIT_DIS_REG_AM                   BIT(7)
#define ST25R3916_BIT_LM_EXT_POL                   BIT(6)
#define ST25R3916_BIT_LM_EXT                       BIT(5)
#define ST25R3916_BIT_LM_DRI                       BIT(4)
#define ST25R3916_BIT_RES_AM                       BIT(3)
#define ST25R3916_BIT_RGS_AM                       BIT(2) /* ST25R3916B only */

/* TX driver timing register. DS12484 Table 82; DS13541 Table 82. */
#define ST25R3916_REG_TX_DRIVER_TIMING (ST25R3916_RS_B | 0x29)
#define ST25R3916_FIELD_D_RAT_T        GENMASK(7, 4)
#define ST25R3916_BIT_D_TIM_MAN        BIT(3)
#define ST25R3916_FIELD_D_TIM_M        GENMASK(2, 0)

/* Resistive AM modulation register. DS12484 Table 84; DS13541 Table 84. */
#define ST25R3916_REG_RESISTIVE_AM_MODULATION (ST25R3916_RS_B | 0x2A)
#define ST25R3916_BIT_FA3_F                   BIT(7)
#define ST25R3916_FIELD_MD_RES                GENMASK(6, 0)

/*
 * TX driver timing display register, read-only. DS12484 Table 89; DS13541 Table 89. In the table
 * bits 1 and 0 are printed as d_tim_1 and d_tim_0.
 */
#define ST25R3916_REG_TX_DRIVER_TIMING_DISPLAY (ST25R3916_RS_B | 0x2B)
#define ST25R3916_FIELD_D_RAT_R                GENMASK(7, 4)
#define ST25R3916_FIELD_D_TIM_R                GENMASK(2, 0)

/* Regulator display register, read-only. DS12484 Table 91; DS13541 Table 91. */
#define ST25R3916_REG_REGULATOR_DISPLAY (ST25R3916_RS_B | 0x2C)
#define ST25R3916_FIELD_REG             GENMASK(7, 4)
#define ST25R3916_BIT_I_LIM             BIT(0)

/* AWS Config 1 register. DS13541 Table 96. ST25R3916B only. */
#define ST25R3916_REG_AWS_CONFIG_1  (ST25R3916_RS_B | 0x2E)
#define ST25R3916_BIT_VDDRF_CONT    BIT(3)
#define ST25R3916_BIT_VDDRF_RX_ONLY BIT(1)
#define ST25R3916_BIT_RGS_TXONOFF   BIT(0)

/* AWS Config 2 register. DS13541 Table 97. ST25R3916B only. */
#define ST25R3916_REG_AWS_CONFIG_2 (ST25R3916_RS_B | 0x2F)
#define ST25R3916_BIT_AM_SYM       BIT(5)
#define ST25R3916_BIT_EN_MODSINK   BIT(4)
#define ST25R3916_FIELD_AM_FILT    GENMASK(3, 0)

/* Overshoot protection configuration register 1. DS12484 Table 99; DS13541 Table 99. */
#define ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_1 (ST25R3916_RS_B | 0x30)
#define ST25R3916_FIELD_OV_TX_MODE                         GENMASK(7, 6)
#define ST25R3916_FIELD_OV_PATTERN_13_8                    GENMASK(5, 0)

/* Overshoot protection configuration register 2. DS12484 Table 100; DS13541 Table 100. */
#define ST25R3916_REG_OVERSHOOT_PROTECTION_CONFIGURATION_2 (ST25R3916_RS_B | 0x31)

/* Undershoot protection configuration register 1. DS12484 Table 101; DS13541 Table 101. */
#define ST25R3916_REG_UNDERSHOOT_PROTECTION_CONFIGURATION_1 (ST25R3916_RS_B | 0x32)
#define ST25R3916_FIELD_UN_TX_MODE                          GENMASK(7, 6)
#define ST25R3916_FIELD_UN_PATTERN_13_8                     GENMASK(5, 0)

/* Undershoot protection configuration register 2. DS12484 Table 102; DS13541 Table 102. */
#define ST25R3916_REG_UNDERSHOOT_PROTECTION_CONFIGURATION_2 (ST25R3916_RS_B | 0x33)

/* AWS time 1 register. DS13541 Table 107. ST25R3916B only. */
#define ST25R3916_REG_AWS_TIME_1 (ST25R3916_RS_B | 0x34)
#define ST25R3916_FIELD_TMODSW1  GENMASK(3, 0)

/* AWS time 2 register. DS13541 Table 108. ST25R3916B only. */
#define ST25R3916_REG_AWS_TIME_2 (ST25R3916_RS_B | 0x35)
#define ST25R3916_FIELD_TAMMOD1  GENMASK(7, 4)
#define ST25R3916_FIELD_TDRES1   GENMASK(3, 0)

/* AWS time 3 register. DS13541 Table 109. ST25R3916B only. */
#define ST25R3916_REG_AWS_TIME_3 (ST25R3916_RS_B | 0x36)
#define ST25R3916_FIELD_TENTX1   GENMASK(7, 4)
#define ST25R3916_FIELD_TMODS2   GENMASK(3, 0)

/* AWS time 4 register. DS13541 Table 110. ST25R3916B only. */
#define ST25R3916_REG_AWS_TIME_4 (ST25R3916_RS_B | 0x37)
#define ST25R3916_FIELD_TMODSW2  GENMASK(3, 0)

/* AWS time 5 register. DS13541 Table 111. ST25R3916B only. */
#define ST25R3916_REG_AWS_TIME_5 (ST25R3916_RS_B | 0x38)
#define ST25R3916_FIELD_TDRES2   GENMASK(7, 4)

/* AWS time 6 register, read-only. DS13541 Table 112. ST25R3916B only. */
#define ST25R3916_REG_AWS_TIME_6  (ST25R3916_RS_B | 0x39)
#define ST25R3916_FIELD_RC_CAL_RO GENMASK(2, 0)

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_REG_H_ */
