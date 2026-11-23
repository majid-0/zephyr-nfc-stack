/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum NCI 2.0 sections 3.2, 4.1, 4.2
 */

/*
 * Fixture of the NCI core suites. The core tests (test_init.c, test_cmd.c,
 * test_msg.c, test_data.c, test_state.c) are written against "targets": a
 * controller device, the generic emulated controller behind it, and its
 * chip description. tests/nci provides stub chip parts with no bus;
 * tests/drivers/pn7160 provides the PN7160 on I2C and on SPI, so the same
 * tests run on each.
 */

#ifndef NFC_STACK_TEST_NCI_TEST_H_
#define NFC_STACK_TEST_NCI_TEST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "nci.h"
#include "nci_emul.h"

/** One controller the core tests run on. */
struct nci_target {
	const char *name;
	const struct device *dev;
	struct nfcs_nci_emul *emul;
	const struct nfcs_nci_chip_desc *desc;
	/** Back to the emulator's defaults, the chip's own included. */
	void (*restart)(const struct nci_target *t);
	/** Make the transport's next read of a packet fail, after its header where it can. */
	void (*fail_next_read)(const struct nci_target *t);
	/**
	 * Its chip part needs at least this many bytes of Manufacturer Specific
	 * Information to initialise (0 for none).
	 */
	uint8_t mfr_min;
};

/** Number of targets each fixture provides. */
#define NCI_TARGET_COUNT 2U

/** The targets, provided by the suite's fixture. */
extern const struct nci_target *const nci_targets[NCI_TARGET_COUNT];

/**
 * What nfcs_nci_cmd() returned on each target before any test ran; the
 * fixture fills it at boot, after the devices' init.
 */
extern int nci_cmd_before_init[NCI_TARGET_COUNT];

/** Restart every emulator, clear aborts and the log capture. Before each test. */
void nci_fixture_before(void);

/*
 * Slack added to every time bound the core states: two system ticks (nci.h)
 * and the time of the emulated transfers. Tuned: the emulated buses take no
 * time of their own, but QEMU runs the code between two timed points.
 */
#define NCI_TEST_SLACK_US (2U * (1000000U / CONFIG_SYS_CLOCK_TICKS_PER_SEC) + 10000U)

/* Group and opcode of commands the tests send. NCI 2.0 Table 139. */
#define T_GID_CORE            0x0U
#define T_GID_RF              0x1U
#define T_OID_RESET           0x00U
#define T_OID_INIT            0x01U
#define T_OID_SET_CONFIG      0x02U
#define T_OID_GET_CONFIG      0x03U
#define T_OID_CONN_CREDITS    0x06U
#define T_OID_GENERIC_ERROR   0x07U
#define T_OID_RF_DISCOVER_MAP 0x00U
#define T_OID_RF_INTF_ACT     0x05U
#define T_OID_RF_DEACTIVATE   0x06U

/** Microseconds since @p t0 (k_uptime_ticks()). */
uint32_t nci_test_us_since(int64_t t0);

/** Initialise the target, Reset Configuration; asserts success. */
void nci_test_init(const struct nci_target *t, struct nfcs_nci_info *info);

/** Initialise; returns what nfcs_nci_init() returned. */
int nci_test_try_init(const struct nci_target *t, bool keep, struct nfcs_nci_info *info);

/**
 * A command every controller answers: an unknown opcode of the RF group,
 * which NCI 2.0 section 3.2.2 answers with STATUS_SYNTAX_ERROR. Returns what
 * nfcs_nci_cmd() returned; the response goes to @p rsp.
 */
int nci_test_cmd(const struct nci_target *t, uint8_t *rsp, size_t cap, size_t *len);

/** GID and OID of nci_test_cmd(): RF group, OID 0x3E (not defined in NCI 2.0 Table 139). */
#define T_GID_ANY 0x1U
#define T_OID_ANY 0x3EU

/** Detectors that every test expects at zero; asserts and names the first breach. */
void nci_test_assert_clean(const struct nci_target *t);

/** Call nfcs_nci_abort(@p dev) from a timer interrupt after @p ms. */
void nci_test_abort_after(const struct device *dev, uint32_t ms);

/** Stop a pending nci_test_abort_after(). */
void nci_test_abort_cancel(void);

/** Run @p fn(@p arg) from a timer interrupt after @p ms. */
void nci_test_isr_after(uint32_t ms, void (*fn)(void *arg), void *arg);

/** Whether the last nci_test_isr_after() function ran in an interrupt. */
bool nci_test_isr_ran_in_isr(void);

/** Wait for one message; asserts it is a notification with @p gid and @p oid. */
void nci_test_expect_ntf(const struct nci_target *t, uint8_t gid, uint8_t oid, uint8_t *buf,
			 size_t cap, size_t *len);

/** Asserts that nfcs_nci_wait_msg() has nothing within @p ms. */
void nci_test_expect_no_msg(const struct nci_target *t, uint32_t ms);

/** Open the Static RF Connection from the controller and take its notification. */
void nci_test_activate(const struct nci_target *t, uint8_t max_payload, uint8_t credits);

/*
 * Sending data: one place for the call, so that a change of its argument
 * list changes one line. The timeout the tests pass is not used: the bound
 * of a credit wait is the chip description's credit_timeout_ms (nci.h).
 */
#define NCI_TEST_DATA_SEND(dev, payload, len, timeout) nfcs_nci_data_send((dev), (payload), (len))

#endif /* NFC_STACK_TEST_NCI_TEST_H_ */
