/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Table 17 (nfcid10); NFC Forum Type 2
 *          Tag Operation 1.1 (2011-05-31) Appendix B.1; NFC Forum Type 4 Tag Operation 3.0
 *          (2014-01-23) Appendix C
 */

/**
 * @file
 * @brief Backend conformance: op-level cases of struct nfcs_backend_api
 *        (subsys/nfc_stack/backend/backend.h, include/nfc_stack/stack.h,
 *        xfer.h) that any backend for an NFC-A poller passes.
 *
 * test_conformance.c holds the cases. They reach the backend only through
 * its api pointer, and its field only through a struct conf_desc, which
 * the suite of each backend fills in: how to put a Type 2 tag (a t2t_tag)
 * or an ISO-DEP card (a t4t_tag) in the field, take it out, and fault its
 * next answer, and what the backend's documentation states where backends
 * differ. The NCI backend's suite (fixture.c) is the first; the digital
 * backend's emulated ST25R3916 fits the same description.
 */

#ifndef NFC_STACK_TEST_NCI_BACKEND_CONFORMANCE_H_
#define NFC_STACK_TEST_NCI_BACKEND_CONFORMANCE_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include "backend.h"
#include "t2t_tag.h"
#include "t4t_tag.h"

/** A fault of the field, played on the next exchange of a target. */
enum conf_fault {
	/** No answer. */
	CONF_FAULT_SILENT,
	/** An answer damaged on air. */
	CONF_FAULT_CORRUPT,
	/** Nothing comes back, for longer than any wait of the exchange. */
	CONF_FAULT_HANG,
};

/** A backend and its field, for the conformance cases. */
struct conf_desc {
	/** Name, for messages. */
	const char *name;
	/** The backend instance. */
	const struct nfcs_backend *be;
	/** Empty field, no fault, the chip's emulator restarted; the backend is stopped. */
	void (*reset)(void);
	/** Put a Type 2 tag in slot @p slot with NFCID1 @p id; 0 on success. */
	int (*add_t2t)(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len);
	/** Put an ISO-DEP card holding @p tag in slot @p slot; 0 on success. */
	int (*add_t4t)(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len);
	/** Take the target of @p slot out of the field. */
	void (*remove)(uint8_t slot);
	/** Put it back. */
	void (*give_back)(uint8_t slot);
	/** Fault the next exchange of the target of @p slot. */
	void (*fault)(uint8_t slot, enum conf_fault fault);
	/** Violations of the chip's rules its emulator counted. */
	uint32_t (*violations)(void);
	/** Long enough for a poll to find what is in the field. */
	k_timeout_t find_timeout;
	/** Long enough for a poll to find nothing, and short. */
	k_timeout_t quiet_timeout;
	/** max_xfer of an ISO-DEP target, as the backend documents it. */
	uint16_t isodep_max_xfer;
	/** The backend sends a Type 2 command again after a damaged answer (Digital 2.3 12.6). */
	bool t2t_retries;
	/** NFCS_XFER_NO_RX on an ISO-DEP target is -EINVAL. */
	bool isodep_no_rx_einval;
};

/** The description the conformance cases run against; defined by the backend's suite. */
extern const struct conf_desc *conf;

/** Tag models for slots 0 to 3; conf_before() sets them up as below. */
extern struct t2t_tag conf_t2t[4];
extern struct t4t_tag conf_t4t[4];

/** NFCID1s: single size (not 08h, Digital 2.3 Table 17), double and triple size. */
extern const uint8_t conf_id4[4];
extern const uint8_t conf_id7[7];
extern const uint8_t conf_id10[10];

/**
 * Before each case, provided by the backend's suite: conf->reset(); each
 * conf_t2t a Type 2 tag of T2TOP Appendix B.1 (16 blocks), each conf_t4t a
 * Type 4 tag of T4TOP Appendix C (t4t_spec_b) with an empty NDEF file.
 */
void conf_before(void *f);

/** After each case, provided by the backend's suite: stop; no rule of the chip broken. */
void conf_after(void *f);

#endif /* NFC_STACK_TEST_NCI_BACKEND_CONFORMANCE_H_ */
