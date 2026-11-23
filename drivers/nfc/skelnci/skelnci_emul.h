/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none (an invented chip; its data sheet is skelnci.h)
 */

/*
 * SKELETON: the emulated skelnci (doc/porting.md, "NCI path", step 6). It is
 * a personality in front of the generic emulated NCI controller
 * (nci_emul.h) and its RF side (nci_emul_rf.h): the chip's I2C face, its
 * IRQ and EN pins, its one proprietary command and its defaults, written
 * from skelnci.h and not from the chip part. Every breach of the chip's
 * rules is counted as a violation of the generic controller
 * (nfcs_nci_emul_violate()), where the suites read it.
 */

#ifndef NFC_STACK_DRIVERS_SKELNCI_EMUL_H_
#define NFC_STACK_DRIVERS_SKELNCI_EMUL_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>

#include "nci_emul.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The generic emulated controller behind the chip, for the suites' scripts. */
struct nfcs_nci_emul *skelnci_emul_nci(const struct emul *target);

/** Back to the chip's power-on defaults, the field empty; the pins as they are. */
void skelnci_emul_restart(const struct emul *target);

/** The next @p count reads after @p skip more fail with a NACK. */
void skelnci_emul_fail_read(const struct emul *target, uint32_t skip, uint32_t count);

/** EN is high: the chip is powered. */
bool skelnci_emul_powered(const struct emul *target);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_DRIVERS_SKELNCI_EMUL_H_ */
