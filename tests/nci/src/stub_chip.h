/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/*
 * Stub chip parts for the NCI core suite: controllers with no bus, each in
 * front of its own generic emulated controller. They prove that the core
 * runs with a chip part that adds no step of its own.
 *
 * - stub:        no vendor_init, no ntf_hook, boot 0, volatile configuration.
 * - stub_nv:     as stub, with non-volatile configuration.
 * - stub_vendor: vendor_init and ntf_hook that the tests control, 20 ms boot.
 * - stub_bad:    ready() fails; its device init must fail.
 */

#ifndef NFC_STACK_TEST_STUB_CHIP_H_
#define NFC_STACK_TEST_STUB_CHIP_H_

#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>

#include "nci.h"
#include "nci_emul.h"
#include "nci_test.h"

extern const struct nci_target stub_target;
extern const struct nci_target stub_nv_target;
extern const struct nci_target stub_vendor_target;

/** The device whose ready() fails. */
extern const struct device *const stub_bad_dev;

/** Boot time of stub_vendor, in us. */
#define STUB_VENDOR_BOOT_US 20000U

/** One call of stub_vendor's ntf_hook. */
struct stub_ntf {
	uint8_t gid;
	uint8_t oid;
	uint8_t len;
	uint8_t payload[16];
};

/** What stub_vendor's hooks do and saw. */
struct stub_vendor_ctl {
	/**
	 * Not 0: every stub's hard_reset() returns it and leaves the
	 * controller as it is.
	 */
	int hard_reset_rc;
	/** Called by vendor_init(); NULL: return 0. */
	int (*vendor_init)(const struct device *dev, const struct nfcs_nci_info *info,
			   unsigned int pass);
	/** Passes vendor_init() was called with, in order. */
	unsigned int passes[4];
	size_t pass_count;
	/** Notifications the hook saw. */
	struct stub_ntf ntfs[16];
	size_t ntf_count;
	/** What stub_vendor's session_state() returns. */
	int session_state_rc;
	/** The states session_state() was called with, in order. */
	enum nfcs_nci_session_state states[8];
	size_t state_count;
	/** Calls of stub_vendor's session_end(), and whether the core held it initialised. */
	unsigned int end_calls;
	unsigned int end_calls_ready;
	/** Called by every stub's read() after a packet was read; NULL: nothing. */
	void (*read_hook)(const struct device *dev, const uint8_t *pkt, size_t len);
};

extern struct stub_vendor_ctl stub_vendor_ctl;

#endif /* NFC_STACK_TEST_STUB_CHIP_H_ */
