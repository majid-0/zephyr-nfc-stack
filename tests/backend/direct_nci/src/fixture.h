/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.1 (READ, 30h)
 */

/**
 * @file
 * @brief Fixture of the direct-use suite on the NCI backend: one stack on the
 *        emulated PN7160 of node "nfc", the tag models of tests/support in
 *        its field, and a frame tap that records.
 *
 * Every test starts with the stack stopped, no tap, no listener, the
 * emulated chip restarted and an empty field; it ends with the stack stopped
 * and no rule of the chip broken.
 */

#ifndef NFC_STACK_TEST_DIRECT_NCI_FIXTURE_H_
#define NFC_STACK_TEST_DIRECT_NCI_FIXTURE_H_

#include <stdbool.h>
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

extern struct nfcs_stack dn_stack;
extern const struct emul *const dn_emul;

extern struct t2t_tag dn_t2t;
extern struct nci_rf_t2t dn_t2t_join;
extern struct t4t_tag dn_t4t;
extern struct nci_rf_t4t dn_t4t_join;
extern const uint8_t dn_id_t2t[7];
extern const uint8_t dn_id_t4t[4];

/** READ command code. T2TOP 1.1 section 5.1. */
#define DN_T2T_READ 0x30U

#define DN_FIND_TIMEOUT K_SECONDS(2)

/** The generic emulated controller behind the chip. */
struct nfcs_nci_emul *dn_nci(void);

/** One frame the tap saw. */
struct dn_frame {
	bool tx;
	size_t bits;
	uint32_t rx_status;
	uint8_t data[24];
	k_tid_t thread;
};

#define DN_TAP_MAX 64

extern struct dn_frame dn_tap_log[DN_TAP_MAX];
extern size_t dn_tap_count;

void dn_tap(void *user, bool tx, const uint8_t *data, size_t bits, uint32_t rx_status);

/** A Type 2 tag of 64 blocks in slot 0. */
void dn_t2t_add(void);

/** A Type 4 tag in slot 1. */
void dn_t4t_add(void);

void dn_start(uint32_t techs);
const struct nfcs_target *dn_find(void);
int dn_read(uint8_t block, uint8_t *rx);

void dn_before(void *fixture);
void dn_after(void *fixture);

#endif /* NFC_STACK_TEST_DIRECT_NCI_FIXTURE_H_ */
