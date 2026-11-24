/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2.3 and 6.1;
 *          NFC Forum Type 4 Tag Operation 3.0 (T4TOP, 2014-01-23) section 5.1.2, Table 4;
 *          NFC Forum Type 5 Tag 1.0 (T5T) sections 4.3, 4.4;
 *          include/nfc_stack/stack.h and rw.h (the contract under test)
 */

/**
 * @file
 * @brief Fixture of the end-to-end suite on the emulated PN7160: an
 *        application-style stack on the NCI backend of node "nfc", and the
 *        tag models of tests/support in the chip's field.
 *
 * Every test starts with the stack stopped, the emulated chip restarted, an
 * empty field, and ends with the stack stopped and no rule of the chip
 * broken.
 */

#ifndef NFC_STACK_TEST_INTEGRATION_PN7160_ITEST_H_
#define NFC_STACK_TEST_INTEGRATION_PN7160_ITEST_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "nci.h"
#include "nci_emul.h"
#include "nci_emul_rf.h"
#include "nci_rf_tags.h"
#include "t2t_tag.h"
#include "t4t_tag.h"

/** The application's stack. */
extern struct nfcs_stack it_stack;

extern const struct emul *const it_emul;

/** The models: slot 0 a Type 2 tag, slot 1 a Type 4 tag, slot 2 a Type 5 tag. */
extern struct t2t_tag it_t2t;
extern struct t4t_tag it_t4t;
extern struct t5t_tag it_t5t;
extern struct nci_rf_t2t it_t2t_join;
extern struct nci_rf_t4t it_t4t_join;
extern struct nci_rf_t5t it_t5t_join;

extern const uint8_t it_id_t2t[7];
extern const uint8_t it_id_t4t[4];
/** The UID of the Type 5 tag, as INVENTORY_RES carries it: E0h last. */
extern const uint8_t it_id_t5t[8];

/** Long enough for a poll to find the tags. */
#define IT_FIND_TIMEOUT K_SECONDS(2)
/** Room for any message the tests read. */
#define IT_MSG_MAX      1024U

/** The generic emulated controller behind the chip. */
struct nfcs_nci_emul *it_nci(void);

/** Fill @p buf with @p n bytes of test message number @p which. */
void it_msg_fill(unsigned int which, uint8_t *buf, size_t n);

/**
 * A Type 2 tag of mapping 1.0, read/write, with @p data_bytes of data area
 * (a multiple of 8) holding an NDEF Message TLV with @p msg and a
 * Terminator TLV (T2TOP sections 2.3, 6.1), in slot 0.
 */
void it_t2t_add(uint16_t data_bytes, const uint8_t *msg, size_t n);

/**
 * A Type 4 tag of mapping 2.0 with an NDEF file of @p file_size bytes, MLe
 * and MLc of 255 (T4TOP Table 4), holding @p msg, in slot 1.
 */
void it_t4t_add(uint16_t file_size, const uint8_t *msg, size_t n);

/**
 * A Type 5 tag of 64 blocks of 4 bytes, mapping 1.0, read/write, holding an NDEF
 * Message TLV with @p msg and a Terminator TLV (T5T sections 4.3, 4.4), in slot 2.
 */
void it_t5t_add(const uint8_t *msg, size_t n);

/** nfcs_start() for NFC-A; asserts 0. */
void it_start(void);

/** nfcs_start() for the technologies of @p techs, NFCS_TECH_BIT() values; asserts 0. */
void it_start_techs(uint32_t techs);

/** nfcs_process() until TARGET_FOUND; asserts it. Returns the target. */
const struct nfcs_target *it_find(void);

/** nfcs_rw_read_ndef(); asserts 0 and that the message equals @p msg. */
void it_read_expect(const uint8_t *msg, size_t n);

/** Suite hooks. */
void it_before(void *fixture);
void it_after(void *fixture);

#endif /* NFC_STACK_TEST_INTEGRATION_PN7160_ITEST_H_ */
