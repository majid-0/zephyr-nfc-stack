/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Included before every source by scripts/misra_changed.py when it checks a file with the
 * compile database of a Zephyr build (--include of cppcheck). Cppcheck is not GCC: it
 * defines none of the macros GCC predefines, and Zephyr's toolchain and devicetree headers
 * stop on their absence. These are the ones of arm-zephyr-eabi-gcc for a Cortex-M target
 * (32-bit, little-endian) that those headers read.
 */

#ifndef MISRA_PRELUDE_H_
#define MISRA_PRELUDE_H_

#define __GNUC__       14
#define __GNUC_MINOR__ 3

#define __ORDER_LITTLE_ENDIAN__ 1234
#define __ORDER_BIG_ENDIAN__    4321

#define __CHAR_BIT__         8
#define __SIZEOF_SHORT__     2
#define __SIZEOF_INT__       4
#define __SIZEOF_LONG__      4
#define __SIZEOF_LONG_LONG__ 8
#define __SIZEOF_POINTER__   4
#define __SIZEOF_SIZE_T__    4
#define __SIZEOF_PTRDIFF_T__ 4

/* Cortex-M3 (-mcpu=cortex-m3 -mthumb). */
#define __thumb__            1
#define __ARM_ARCH           7
#define __ARM_ARCH_7M__      1
#define __ARM_ARCH_PROFILE   'M'
#define __ARM_ARCH_ISA_THUMB 2
#define __ARM_ARCH_ISA_ARM   0

/*
 * Cppcheck cannot parse a register variable with an asm label (the context switch of
 * Cortex-M in a kernel header). A call-style __asm__("...") goes; the statement form
 * __asm__ volatile(...) has no parenthesis after __asm__ and stays.
 */
#define __asm__(...)

/* The largest size_t, which <stdint.h> gives as SIZE_MAX. */
#define __SIZE_MAX__ 0xffffffffU

/* The integer constant macros of <stdint.h>, which the generated devicetree header uses. */
#define INT8_C(x)   x
#define UINT8_C(x)  x
#define INT16_C(x)  x
#define UINT16_C(x) x
#define INT32_C(x)  x
#define UINT32_C(x) x##U
#define INT64_C(x)  x##LL
#define UINT64_C(x) x##ULL

#endif /* MISRA_PRELUDE_H_ */
