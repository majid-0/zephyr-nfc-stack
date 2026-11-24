/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.9 and 12.6.1.2 (its NOTE),
 *          Tables 10, 11, 20 and 21; NFC Forum Digital Protocol 1.0 (2010-11-17) Table 53
 *          (NACK); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) RQ_T2T_CSE_017; NFC Forum
 *          NCI 2.0 section 8.2.1, Tables 70, 74, 96; NFC Forum Digital Protocol 2.3 Tables 28,
 *          33 (SENSB_RES), section 15.6.2 (ATTRIB Response)
 */

/**
 * @file
 * @brief The tag models of tests/support as remote targets of the emulated
 *        NCI controller (subsys/nfc_stack/nci/nci_emul_rf.h).
 *
 * A Type 2 tag: a t2t_tag at air level (t2t_tag.h, @c air). The join does
 * what the tag does on air that the model leaves to its card: a NACK is
 * answered as 4 bits, and after a NACK or a command the tag does not answer
 * (other than the passive ACK of SECTOR SELECT packet 2) the tag falls back
 * to IDLE (Digital 2.3, NOTE under Req 12.6.1.2) and answers nothing until
 * it is activated again; SLP_REQ (Table 21) puts it to sleep, unanswered; a
 * new poll powers it up, sector 0 (T2TOP RQ_T2T_CSE_017).
 *
 * An ISO-DEP card: a t4t_tag behind the controller's ISO-DEP RF Interface:
 * one APDU in, one out; a model that gives no answer is a timeout.
 *
 * The same card on NFC-B: found with the parameters of NCI 2.0 Table 70.
 *
 * A Type 5 tag: a t5t_tag behind the controller's Frame RF Interface on NFC-V:
 * one request in, one response out, both from the flags byte on without CRC_V
 * (NCI 2.0 section 8.2.1); no answer from the model is silence.
 *
 * Not thread-safe; one emulated controller drives a target at a time.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_NCI_RF_TAGS_H_
#define NFC_STACK_TESTS_SUPPORT_NCI_RF_TAGS_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nci_emul_rf.h"
#include "t2t_tag.h"
#include "t4t_tag.h"
#include "t5t_tag.h"

/** SEL_RES of a Type 2 tag: b6 b3 = 00b. Digital 2.3 Table 20. */
#define NCI_RF_SEL_RES_T2T     0x00U
/** SEL_RES of an ISO-DEP device: b6 = 1b. Digital 2.3 Table 20. */
#define NCI_RF_SEL_RES_ISO_DEP 0x20U

/** A Type 2 tag joined to the emulated controller. */
struct nci_rf_t2t {
	struct t2t_tag *tag;
	/** Activated and not fallen back. */
	bool active;
	/** Frames received, SLP_REQ included. */
	uint32_t frames;
	/** SLP_REQ frames received. */
	uint32_t slp_reqs;
	/** Activations. */
	uint32_t activations;
};

/** An ISO-DEP card joined to the emulated controller. */
struct nci_rf_t4t {
	struct t4t_tag *tag;
	/** APDUs received. */
	uint32_t apdus;
	/** Activations. */
	uint32_t activations;
};

/** A Type 5 tag joined to the emulated controller. */
struct nci_rf_t5t {
	struct t5t_tag *tag;
	/** Frames received. */
	uint32_t frames;
	/** Activations. */
	uint32_t activations;
};

/**
 * @brief Put a Type 2 tag in the field of @p emul at @p slot, with NFCID1
 *        @p id of @p len bytes (4, 7 or 10); its model is set to air level.
 *
 * @retval 0 or -EINVAL.
 */
int nci_rf_t2t_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t2t *j,
		   struct t2t_tag *tag, const uint8_t *id, uint8_t len);

/**
 * @brief Put an ISO-DEP card holding @p tag in the field of @p emul at
 *        @p slot, with NFCID1 @p id of @p len bytes.
 *
 * @retval 0 or -EINVAL.
 */
int nci_rf_t4t_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t4t *j,
		   struct t4t_tag *tag, const uint8_t *id, uint8_t len);

/**
 * @brief Put an ISO-DEP card holding @p tag in the field of @p emul at @p slot, found with
 *        NFC-B: its NFCID0 @p nfcid0 (4 bytes) is the first of its SENSB_RES Response.
 *
 * @retval 0 or -EINVAL.
 */
int nci_rf_t4t_b_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t4t *j,
		     struct t4t_tag *tag, const uint8_t nfcid0[4]);

/**
 * @brief Put a Type 5 tag in the field of @p emul at @p slot, found with NFC-V: its UID is
 *        that of @p tag, its DSFID @p dsfid. A request goes to the model as it came, from
 *        its flags byte on, with no CRC.
 *
 * @retval 0 or -EINVAL.
 */
int nci_rf_t5t_add(struct nfcs_nci_emul *emul, uint8_t slot, struct nci_rf_t5t *j,
		   struct t5t_tag *tag, uint8_t dsfid);

#endif /* NFC_STACK_TESTS_SUPPORT_NCI_RF_TAGS_H_ */
