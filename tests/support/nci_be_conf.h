/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.4, 5.2, 7.1 and 8.3.2, Tables 68, 78, 95, 129 and 139;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) Table 20 (SEL_RES)
 */

/**
 * @file
 * @brief The fixture of the backend conformance library (tests/backend/conformance/lib/be_conf.h)
 *        for the NCI backend on an emulated controller, shared by every chip part's suite.
 *
 * How to put a Type 2 tag or an ISO-DEP card in the field of the emulated controller, take it
 * out, fault its next answer, make the controller misbehave, and read how often the backend
 * reset it. What differs between chips is a @ref nci_be_chip, which the suite defines; the
 * descriptor itself is the suite's, with @ref NCI_BE_CONF_COMMON for its shared fields:
 *
 * @code
 * const struct be_conf_desc be_conf_target = {
 *	.name = "nci/chip",
 *	.be = &NODE_BACKEND,
 *	.t2t = conf_t2t,
 *	.t4t = conf_t4t,
 *	NCI_BE_CONF_COMMON,
 * };
 * @endcode
 *
 * The suite also declares the library's ZTEST_SUITEs in its own src directory: Twister finds
 * the suite names there.
 */

#ifndef NFC_STACK_TESTS_SUPPORT_NCI_BE_CONF_H_
#define NFC_STACK_TESTS_SUPPORT_NCI_BE_CONF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include "be_conf.h"
#include "nci_backend.h"
#include "nci_emul.h"
#include "nci_emul_rf.h"
#include "t2t_tag.h"
#include "t4t_tag.h"

/** What the fixture needs of the chip part; defined by the suite. */
struct nci_be_chip {
	/** The backend the cases drive. */
	const struct nfcs_backend *be;
	/** The generic emulated controller behind the chip. */
	struct nfcs_nci_emul *(*nci)(void);
	/** Stop the backend, restart the emulated chip and tell the host it lost power. */
	void (*reset)(void);
	/** Make the chip reset itself; NULL when the emulator cannot (the case is skipped). */
	bool (*self_reset)(void);
};

extern const struct nci_be_chip nci_be_chip;

int nci_be_add_t2t(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len);
int nci_be_add_t4t(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len);
int nci_be_add_isodep(uint8_t slot, const uint8_t *id, uint8_t len, const uint8_t *ats, size_t n,
		      uint8_t sens_res[2]);
void nci_be_reset(void);
void nci_be_finish(void);
void nci_be_remove(uint8_t slot);
void nci_be_give_back(uint8_t slot);
void nci_be_fault(uint8_t slot, enum be_conf_fault fault);
bool nci_be_chip_fault(enum be_conf_chip kind);
void nci_be_resets_mark(void);
uint32_t nci_be_resets_seen(void);

/* NCI 2.0 Table 129: FAILED, and a status of the chip (E0h) it does not define. */
#define NCI_BE_ST_FAILED     0x03U
#define NCI_BE_ST_CHIP_FAULT 0xE0U

/** The fields of be_conf_desc that are the same for every chip part on the NCI backend. */
#define NCI_BE_CONF_COMMON                                                                         \
	.reset = nci_be_reset, .finish = nci_be_finish, .add_t2t = nci_be_add_t2t,                 \
	.add_t4t = nci_be_add_t4t, .add_isodep = nci_be_add_isodep, .remove = nci_be_remove,       \
	.give_back = nci_be_give_back, .fault = nci_be_fault, .chip_fault = nci_be_chip_fault,     \
	.resets_mark = nci_be_resets_mark, .resets_seen = nci_be_resets_seen,                      \
	.find_timeout = K_SECONDS(2), .quiet_timeout = K_MSEC(100), .recover_ms = 5000U,           \
	.isodep_max_xfer = NFCS_NCI_BACKEND_APDU_MAX, .ats_longest = NFCS_NCI_EMUL_RF_RATS_MAX,    \
	.presence_asks = true, .fault_layer = NFCS_FAULT_NCI,                                      \
	.fault_detail = {NCI_BE_ST_FAILED, NCI_BE_ST_CHIP_FAULT, BE_CONF_DETAIL_ANY},              \
	.sens_res_of_selected = true

#endif /* NFC_STACK_TESTS_SUPPORT_NCI_BE_CONF_H_ */
