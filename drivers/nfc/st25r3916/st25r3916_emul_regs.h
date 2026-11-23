/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 section 4.5; ST DS13541 Rev 11 section 4.5
 */

/*
 * Which registers each chip has, whether the host can write them, and the
 * value each holds after power-up. The reset value is built from the per-bit
 * defaults in each register's table; a bit whose default is printed as "-"
 * counts as 0. One value was read on a chip instead and is marked so. Which
 * of them the Set default command restores is the emulator's business.
 *
 * Include this from the emulator only: it defines the tables.
 */

#ifndef NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_REGS_H_
#define NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_REGS_H_

#include <stdint.h>

#include <zephyr/sys/util.h>

#define ST25R3916_EMUL_REG_EXISTS   BIT(0)
#define ST25R3916_EMUL_REG_WRITABLE BIT(1)

struct st25r3916_emul_reg {
	uint8_t flags;
	uint8_t reset;
};

#define ST25R3916_EMUL_RW (ST25R3916_EMUL_REG_EXISTS | ST25R3916_EMUL_REG_WRITABLE)
#define ST25R3916_EMUL_RO ST25R3916_EMUL_REG_EXISTS

/* ST25R3916. First index: 0 is space A, 1 is space B. DS12484 Rev 8. */
static const struct st25r3916_emul_reg st25r3916_emul_regs[2][64] = {
	{
		/* Space A. */
		[0x00] = {ST25R3916_EMUL_RW, 0x00}, /* Table 19 */
		[0x01] = {ST25R3916_EMUL_RW, 0x00}, /* Table 20 */
		[0x02] = {ST25R3916_EMUL_RW, 0x00}, /* Table 21 */
		[0x03] = {ST25R3916_EMUL_RW, 0x08}, /* Table 22 */
		[0x04] = {ST25R3916_EMUL_RW, 0x00}, /* Table 25 */
		[0x05] = {ST25R3916_EMUL_RW, 0x00}, /* Table 27 */
		[0x06] = {ST25R3916_EMUL_RW, 0x00}, /* Table 29 */
		[0x07] = {ST25R3916_EMUL_RW, 0x00}, /* Table 30 */
		[0x08] = {ST25R3916_EMUL_RW, 0x00}, /* Table 32 */
		[0x09] = {ST25R3916_EMUL_RW, 0x00}, /* Table 33 */
		[0x0A] = {ST25R3916_EMUL_RW, 0x00}, /* Table 36 */
		[0x0B] = {ST25R3916_EMUL_RW, 0x00}, /* Table 40 */
		[0x0C] = {ST25R3916_EMUL_RW, 0x2C}, /* Table 41 */
		[0x0D] = {ST25R3916_EMUL_RW, 0xD8}, /* Table 42 */
		[0x0E] = {ST25R3916_EMUL_RW, 0x00}, /* Table 43 */
		[0x0F] = {ST25R3916_EMUL_RW, 0x08}, /* Table 48 */
		[0x10] = {ST25R3916_EMUL_RW, 0x00}, /* Table 49 */
		[0x11] = {ST25R3916_EMUL_RW, 0x00}, /* Table 50 */
		[0x12] = {ST25R3916_EMUL_RW, 0x00}, /* Table 51 */
		[0x13] = {ST25R3916_EMUL_RW, 0x00}, /* Table 53 */
		[0x14] = {ST25R3916_EMUL_RW, 0x00}, /* Table 54 */
		[0x15] = {ST25R3916_EMUL_RW, 0x80}, /* Table 55 */
		[0x16] = {ST25R3916_EMUL_RW, 0x00}, /* Table 58 */
		[0x17] = {ST25R3916_EMUL_RW, 0x00}, /* Table 59 */
		[0x18] = {ST25R3916_EMUL_RW, 0x00}, /* Table 60 */
		[0x19] = {ST25R3916_EMUL_RW, 0x00}, /* Table 61 */
		[0x1A] = {ST25R3916_EMUL_RO, 0x00}, /* Table 62 */
		[0x1B] = {ST25R3916_EMUL_RO, 0x00}, /* Table 63 */
		[0x1C] = {ST25R3916_EMUL_RO, 0x00}, /* Table 64 */
		[0x1D] = {ST25R3916_EMUL_RO, 0x00}, /* Table 65 */
		[0x1E] = {ST25R3916_EMUL_RO, 0x00}, /* Table 66 */
		[0x1F] = {ST25R3916_EMUL_RO, 0x00}, /* Table 67 */
		[0x20] = {ST25R3916_EMUL_RO, 0x00}, /* Table 68 */
		[0x21] = {ST25R3916_EMUL_RO, 0x00}, /* Table 69 */
		[0x22] = {ST25R3916_EMUL_RW, 0x00}, /* Table 70 */
		[0x23] = {ST25R3916_EMUL_RW, 0x00}, /* Table 71 */
		[0x24] = {ST25R3916_EMUL_RO, 0x00}, /* Table 72 */
		[0x25] = {ST25R3916_EMUL_RO, 0x00}, /* Table 73 */
		[0x26] = {ST25R3916_EMUL_RW, 0x80}, /* Table 74 */
		[0x27] = {ST25R3916_EMUL_RW, 0x80}, /* Table 75 */
		[0x28] = {ST25R3916_EMUL_RW, 0x70}, /* Table 76 */
		[0x29] = {ST25R3916_EMUL_RW, 0x70}, /* Table 80 */
		[0x2A] = {ST25R3916_EMUL_RW, 0x33}, /* Table 83 */
		[0x2B] = {ST25R3916_EMUL_RW, 0x33}, /* Table 86 */
		[0x2C] = {ST25R3916_EMUL_RW, 0x00}, /* Table 90 */
		[0x2D] = {ST25R3916_EMUL_RO, 0x00}, /* Table 93 */
		[0x2E] = {ST25R3916_EMUL_RO, 0x00}, /* Table 95 */
		[0x2F] = {ST25R3916_EMUL_RW, 0x00}, /* Table 96 */
		[0x30] = {ST25R3916_EMUL_RO, 0x00}, /* Table 97 */
		[0x31] = {ST25R3916_EMUL_RO, 0x00}, /* Table 98 */
		[0x32] = {ST25R3916_EMUL_RW, 0x00}, /* Table 103 */
		[0x33] = {ST25R3916_EMUL_RW, 0x00}, /* Table 105 */
		[0x34] = {ST25R3916_EMUL_RW, 0x00}, /* Table 106 */
		[0x35] = {ST25R3916_EMUL_RO, 0x00}, /* Table 107 */
		[0x36] = {ST25R3916_EMUL_RO, 0x00}, /* Table 108 */
		[0x37] = {ST25R3916_EMUL_RW, 0x00}, /* Table 109 */
		[0x38] = {ST25R3916_EMUL_RW, 0x00}, /* Table 110 */
		[0x39] = {ST25R3916_EMUL_RO, 0x00}, /* Table 111 */
		[0x3A] = {ST25R3916_EMUL_RO, 0x00}, /* Table 112 */
		[0x3B] = {ST25R3916_EMUL_RW, 0x00}, /* Table 113 */
		[0x3C] = {ST25R3916_EMUL_RW, 0x00}, /* Table 114 */
		[0x3D] = {ST25R3916_EMUL_RO, 0x00}, /* Table 115 */
		[0x3E] = {ST25R3916_EMUL_RO, 0x00}, /* Table 116 */
		[0x3F] = {ST25R3916_EMUL_RO, 0x2A}, /* Table 117 */
	},
	{
		/* Space B. */
		[0x05] = {ST25R3916_EMUL_RW, 0x00}, /* Table 38 */
		[0x06] = {ST25R3916_EMUL_RW, 0x00}, /* Table 39 */
		[0x0B] = {ST25R3916_EMUL_RW, 0x0C}, /* Table 44 */
		[0x0C] = {ST25R3916_EMUL_RW, 0x93}, /* Table 46 */
		[0x0D] = {ST25R3916_EMUL_RW, 0x00}, /* Table 47 */
		[0x0F] = {ST25R3916_EMUL_RW, 0x00}, /* Table 56 */
		[0x15] = {ST25R3916_EMUL_RW, 0x33}, /* Table 57 */
		[0x28] = {ST25R3916_EMUL_RW, 0x10}, /* Table 79 */
		[0x29] = {ST25R3916_EMUL_RW, 0x7C}, /* Table 82 */
		[0x2A] = {ST25R3916_EMUL_RW, 0x00}, /* Table 84 */
		[0x2B] = {ST25R3916_EMUL_RO, 0x00}, /* Table 89 */
		[0x2C] = {ST25R3916_EMUL_RO, 0x00}, /* Table 91 */
		[0x30] = {ST25R3916_EMUL_RW, 0x00}, /* Table 99 */
		[0x31] = {ST25R3916_EMUL_RW, 0x00}, /* Table 100 */
		[0x32] = {ST25R3916_EMUL_RW, 0x00}, /* Table 101 */
		[0x33] = {ST25R3916_EMUL_RW, 0x00}, /* Table 102 */
	},
};

/* ST25R3916B. First index: 0 is space A, 1 is space B. DS13541 Rev 11. */
static const struct st25r3916_emul_reg st25r3916b_emul_regs[2][64] = {
	{
		/* Space A. */
		[0x00] = {ST25R3916_EMUL_RW, 0x00}, /* Table 20 */
		[0x01] = {ST25R3916_EMUL_RW, 0x00}, /* Table 21 */
		[0x02] = {ST25R3916_EMUL_RW, 0x00}, /* Table 22 */
		[0x03] = {ST25R3916_EMUL_RW, 0x08}, /* Table 23 */
		[0x04] = {ST25R3916_EMUL_RW, 0x00}, /* Table 26 */
		[0x05] = {ST25R3916_EMUL_RW, 0x00}, /* Table 28 */
		[0x06] = {ST25R3916_EMUL_RW, 0x00}, /* Table 30 */
		[0x07] = {ST25R3916_EMUL_RW, 0x00}, /* Table 31 */
		[0x08] = {ST25R3916_EMUL_RW, 0x00}, /* Table 33 */
		[0x09] = {ST25R3916_EMUL_RW, 0x00}, /* Table 34 */
		[0x0A] = {ST25R3916_EMUL_RW, 0x00}, /* Table 37 */
		/*
		 * 08h, z600k 1: read on a chip after Set default, 2026-11-17
		 * (ST25R3916B, IC revision 1, on nrf54lm20dk); DS13541 Table 40
		 * prints 00h. Taken for power-up as well, which was not read.
		 */
		[0x0B] = {ST25R3916_EMUL_RW, 0x08},
		[0x0C] = {ST25R3916_EMUL_RW, 0x2D}, /* Table 41 */
		[0x0D] = {ST25R3916_EMUL_RW, 0xD8}, /* Table 42 */
		[0x0E] = {ST25R3916_EMUL_RW, 0x00}, /* Table 43 */
		[0x0F] = {ST25R3916_EMUL_RW, 0x0C}, /* Table 48 */
		[0x10] = {ST25R3916_EMUL_RW, 0x00}, /* Table 49 */
		[0x11] = {ST25R3916_EMUL_RW, 0x00}, /* Table 50 */
		[0x12] = {ST25R3916_EMUL_RW, 0x00}, /* Table 51 */
		[0x13] = {ST25R3916_EMUL_RW, 0x00}, /* Table 53 */
		[0x14] = {ST25R3916_EMUL_RW, 0x00}, /* Table 54 */
		[0x15] = {ST25R3916_EMUL_RW, 0x80}, /* Table 55 */
		[0x16] = {ST25R3916_EMUL_RW, 0x00}, /* Table 58 */
		[0x17] = {ST25R3916_EMUL_RW, 0x00}, /* Table 59 */
		[0x18] = {ST25R3916_EMUL_RW, 0x00}, /* Table 60 */
		[0x19] = {ST25R3916_EMUL_RW, 0x00}, /* Table 61 */
		[0x1A] = {ST25R3916_EMUL_RO, 0x00}, /* Table 62 */
		[0x1B] = {ST25R3916_EMUL_RO, 0x00}, /* Table 63 */
		[0x1C] = {ST25R3916_EMUL_RO, 0x00}, /* Table 64 */
		[0x1D] = {ST25R3916_EMUL_RO, 0x00}, /* Table 65 */
		[0x1E] = {ST25R3916_EMUL_RO, 0x00}, /* Table 66 */
		[0x1F] = {ST25R3916_EMUL_RO, 0x00}, /* Table 67 */
		[0x20] = {ST25R3916_EMUL_RO, 0x00}, /* Table 68 */
		[0x21] = {ST25R3916_EMUL_RO, 0x00}, /* Table 69 */
		[0x22] = {ST25R3916_EMUL_RW, 0x00}, /* Table 70 */
		[0x23] = {ST25R3916_EMUL_RW, 0x00}, /* Table 71 */
		[0x24] = {ST25R3916_EMUL_RO, 0x00}, /* Table 72 */
		[0x25] = {ST25R3916_EMUL_RO, 0x00}, /* Table 73 */
		[0x26] = {ST25R3916_EMUL_RW, 0x80}, /* Table 74 */
		[0x27] = {ST25R3916_EMUL_RW, 0x80}, /* Table 75 */
		[0x28] = {ST25R3916_EMUL_RW, 0x70}, /* Table 76 */
		[0x29] = {ST25R3916_EMUL_RW, 0x60}, /* Table 80 */
		[0x2A] = {ST25R3916_EMUL_RW, 0x33}, /* Table 83 */
		[0x2B] = {ST25R3916_EMUL_RW, 0x22}, /* Table 86 */
		[0x2C] = {ST25R3916_EMUL_RW, 0x00}, /* Table 90 */
		[0x2D] = {ST25R3916_EMUL_RO, 0x00}, /* Table 93 */
		[0x2E] = {ST25R3916_EMUL_RO, 0x00}, /* Table 95 */
		[0x31] = {ST25R3916_EMUL_RO, 0x00}, /* Table 98 */
		[0x32] = {ST25R3916_EMUL_RW, 0x00}, /* Table 103 */
		[0x33] = {ST25R3916_EMUL_RW, 0x00}, /* Table 105 */
		[0x34] = {ST25R3916_EMUL_RW, 0x00}, /* Table 106 */
		[0x35] = {ST25R3916_EMUL_RO, 0x00}, /* Table 113 */
		[0x36] = {ST25R3916_EMUL_RO, 0x00}, /* Table 114 */
		[0x37] = {ST25R3916_EMUL_RW, 0x00}, /* Table 115 */
		[0x38] = {ST25R3916_EMUL_RW, 0x00}, /* Table 116 */
		[0x39] = {ST25R3916_EMUL_RO, 0x00}, /* Table 117 */
		[0x3A] = {ST25R3916_EMUL_RO, 0x00}, /* Table 118 */
		[0x3B] = {ST25R3916_EMUL_RW, 0x00}, /* Table 119 */
		[0x3F] = {ST25R3916_EMUL_RO, 0x31}, /* Table 121 */
	},
	{
		/* Space B. */
		[0x05] = {ST25R3916_EMUL_RW, 0x00}, /* Table 38 */
		[0x06] = {ST25R3916_EMUL_RW, 0x00}, /* Table 39 */
		[0x0B] = {ST25R3916_EMUL_RW, 0x0C}, /* Table 44 */
		[0x0C] = {ST25R3916_EMUL_RW, 0x93}, /* Table 46 */
		[0x0D] = {ST25R3916_EMUL_RW, 0x00}, /* Table 47 */
		[0x0F] = {ST25R3916_EMUL_RW, 0x00}, /* Table 56 */
		[0x15] = {ST25R3916_EMUL_RW, 0x33}, /* Table 57 */
		[0x28] = {ST25R3916_EMUL_RW, 0x10}, /* Table 79 */
		[0x29] = {ST25R3916_EMUL_RW, 0x7C}, /* Table 82 */
		[0x2A] = {ST25R3916_EMUL_RW, 0x00}, /* Table 84 */
		[0x2B] = {ST25R3916_EMUL_RO, 0x00}, /* Table 89 */
		[0x2C] = {ST25R3916_EMUL_RO, 0x00}, /* Table 91 */
		[0x2E] = {ST25R3916_EMUL_RW, 0x00}, /* Table 96 */
		[0x2F] = {ST25R3916_EMUL_RW, 0x00}, /* Table 97 */
		[0x30] = {ST25R3916_EMUL_RW, 0x00}, /* Table 99 */
		[0x31] = {ST25R3916_EMUL_RW, 0x00}, /* Table 100 */
		[0x32] = {ST25R3916_EMUL_RW, 0x00}, /* Table 101 */
		[0x33] = {ST25R3916_EMUL_RW, 0x00}, /* Table 102 */
		[0x34] = {ST25R3916_EMUL_RW, 0x00}, /* Table 107 */
		[0x35] = {ST25R3916_EMUL_RW, 0x00}, /* Table 108 */
		[0x36] = {ST25R3916_EMUL_RW, 0x00}, /* Table 109 */
		[0x37] = {ST25R3916_EMUL_RW, 0x00}, /* Table 110 */
		[0x38] = {ST25R3916_EMUL_RW, 0x00}, /* Table 111 */
		[0x39] = {ST25R3916_EMUL_RO, 0x00}, /* Table 112 */
	},
};

#endif /* NFC_STACK_DRIVERS_NFC_ST25R3916_EMUL_REGS_H_ */
