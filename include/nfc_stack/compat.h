/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief Zephyr version compatibility, internal to the module.
 *
 * The module builds on upstream Zephyr 4.5 and on Zephyr 4.4 (the one in
 * nRF Connect SDK v3.4). Code in the module is written against the 4.5 names;
 * this header supplies a 4.5 name where the older Zephyr has the same thing
 * under another name. Each mapping checks for the symbol itself, not for a
 * version number, so it stays out of the way on any Zephyr that has the new
 * name. A mapping never changes a value or a behaviour: it only renames.
 *
 * Include it after the Zephyr header that defines the symbol.
 *
 * Internal, not API. It sits beside the public headers only because the chip
 * layers and the stack both include it, and a chip layer includes nothing
 * from the stack's own directories. Applications do not include it; no file
 * outside include/nfc_stack, subsys/nfc_stack, drivers/nfc and tests does
 * (scripts/check_gates.sh). It is left out of the generated documentation
 * (the INTERNAL_HIDDEN condition below) and of the API snapshot.
 */

#ifndef NFC_STACK_COMPAT_H_
#define NFC_STACK_COMPAT_H_

/** @cond INTERNAL_HIDDEN */

/*
 * SPI controller mode. Zephyr 4.5 renamed SPI_OP_MODE_MASTER to
 * SPI_OP_MODE_CONTROLLER (same value, 0); Zephyr 4.4 has only the old name.
 */
#if defined(ZEPHYR_INCLUDE_DRIVERS_SPI_H_) && !defined(SPI_OP_MODE_CONTROLLER)
#define SPI_OP_MODE_CONTROLLER SPI_OP_MODE_MASTER
#endif

/** @endcond */

#endif /* NFC_STACK_COMPAT_H_ */
