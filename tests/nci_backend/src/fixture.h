/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/* Fixture of the NCI backend suite: the emulated PN7160 "nfc" and the backend on it. */

#ifndef NFC_STACK_TEST_NCI_BACKEND_FIXTURE_H_
#define NFC_STACK_TEST_NCI_BACKEND_FIXTURE_H_

#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/ztest.h>

#include "backend.h"
#include "conformance.h"
#include "nci_backend.h"
#include "nci_emul.h"
#include "nci_emul_rf.h"
#include "nci_rf_tags.h"

extern const struct nfcs_backend *const fx_be;
extern const struct device *const fx_dev;
extern const struct emul *const fx_emul;

/** The conformance description of the NCI backend on the emulated PN7160. */
extern const struct conf_desc fx_conf;

/** The generic emulated controller behind the chip. */
struct nfcs_nci_emul *fx_nci(void);

/** The joins of the tag models (conformance.h) to the emulated controller, slots 0 to 3. */
extern struct nci_rf_t2t fx_t2t_join[4];
extern struct nci_rf_t4t fx_t4t_join[4];

/** Start discovery for NFC-A; asserts 0. */
void fx_start(void);

/** After DISCOVERED: the lowest-numbered protocol candidate @p index offers; asserts it has one. */
enum nfcs_protocol fx_proto_of(uint8_t index);

/** wait_event() until ACTIVATED, selecting index 0 after DISCOVERED; returns the target. */
struct nfcs_target fx_find(void);

/** Number of RF Management commands with @p oid the host sent since the restart. */
uint32_t fx_rf_cmds(uint8_t oid);

/** Payload of the last RF Management command with @p oid; asserts there is one. */
void fx_rf_cmd_last(uint8_t oid, uint8_t *buf, size_t cap, size_t *len);

#endif /* NFC_STACK_TEST_NCI_BACKEND_FIXTURE_H_ */
