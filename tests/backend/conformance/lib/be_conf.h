/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) Table 55 (ACK), Table 20 (SEL_RES) and
 *          Table 17 (nfcid10); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) Appendix B.1;
 *          NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) Appendix C and section 5.4.2,
 *          Table 10; include/nfc_stack/errors.h, stack.h and xfer.h and
 *          subsys/nfc_stack/backend/backend.h (the contract under test)
 */

/**
 * @file
 * @brief Conformance suite for the backends behind subsys/nfc_stack/backend/backend.h.
 *
 * A library of ztest cases (suites @c be_conf, @c be_conf_errors and
 * @c be_conf_activation) that any backend of an NFC-A poller runs. The
 * application that links it defines @ref be_conf_target: the backend, and a
 * fixture through which a case puts a target in the field of the backend's
 * emulated chip, takes it out, and makes the chip or the target misbehave.
 * The cases reach the backend through its api pointer only; what they
 * ask of it is what backend.h, stack.h, xfer.h and errors.h say.
 *
 * Twister finds the suites by scanning the sources of the application, so the
 * application declares them, written out, in the file that defines
 * be_conf_target:
 *   ZTEST_SUITE(be_conf, NULL, NULL, be_conf_before, be_conf_after, NULL);
 *   ZTEST_SUITE(be_conf_errors, NULL, NULL, be_conf_before, be_conf_after, NULL);
 *   ZTEST_SUITE(be_conf_activation, NULL, NULL, be_conf_before, be_conf_after, NULL);
 *
 * Every case skips what the fixture cannot do: a NULL hook, or a hook that
 * answers that its emulated chip cannot inject a fault.
 */

#ifndef NFC_STACK_TEST_BE_CONF_H_
#define NFC_STACK_TEST_BE_CONF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/errors.h>
#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#include "backend.h"
#include "t2t_tag.h"
#include "t4t_tag.h"

/** A fault of the target, played on the next exchange with it. */
enum be_conf_fault {
	/** Take back what was armed. */
	BE_CONF_FAULT_NONE,
	/** No answer, however often the backend sends the command itself. */
	BE_CONF_FAULT_SILENT,
	/** An answer damaged on air, however often the backend sends the command itself. */
	BE_CONF_FAULT_CORRUPT,
	/** Nothing comes back, for longer than any wait of the exchange. */
	BE_CONF_FAULT_HANG,
};

/** Where the chip misbehaves. */
enum be_conf_chip {
	/** The next discovery: start() or the first wait_event() returns -EIO. */
	BE_CONF_CHIP_DISCOVERY,
	/** The next exchange with the active target returns -EIO. */
	BE_CONF_CHIP_EXCHANGE,
	/** A started backend: the chip resets itself, the next wait_event() returns -EIO. */
	BE_CONF_CHIP_SELF_RESET,
	BE_CONF_CHIP_COUNT,
};

/** A fault detail the fixture does not give; the case does not look at it. */
#define BE_CONF_DETAIL_ANY UINT32_MAX

/** Slots a case puts targets in: 0 to 3. */
#define BE_CONF_SLOTS 4U

/** The backend and its fixture. */
struct be_conf_desc {
	/** Name, for messages. */
	const char *name;
	/** The backend instance. */
	const struct nfcs_backend *be;
	/** Tag models of slots 0 to 3, held by the suite. */
	struct t2t_tag *t2t;
	/** Type 4 tag models of slots 0 to 3, or NULL. */
	struct t4t_tag *t4t;

	/**
	 * Empty field, no fault, the chip's emulator restarted; the backend is
	 * stopped. May skip the case.
	 */
	void (*reset)(void);
	/** After each case: stop; no rule of the chip broken. */
	void (*finish)(void);
	/** Put a Type 2 tag in slot @p slot with NFCID1 @p id; 0 on success. */
	int (*add_t2t)(uint8_t slot, struct t2t_tag *tag, const uint8_t *id, uint8_t len);
	/** Put an ISO-DEP card holding @p tag in slot @p slot; NULL where the build has no ISO-DEP.
	 */
	int (*add_t4t)(uint8_t slot, struct t4t_tag *tag, const uint8_t *id, uint8_t len);
	/**
	 * Put an ISO-DEP card in slot @p slot whose RATS Response is @p ats, @p n
	 * bytes from T0 on; it answers no command. @p sens_res gets the SENS_RES
	 * it was given. NULL where the build has no ISO-DEP.
	 */
	int (*add_isodep)(uint8_t slot, const uint8_t *id, uint8_t len, const uint8_t *ats,
			  size_t n, uint8_t sens_res[2]);
	/** Take the target of @p slot out of the field. */
	void (*remove)(uint8_t slot);
	/** Put it back. */
	void (*give_back)(uint8_t slot);
	/** Fault the next exchange with the target of @p slot, however often it is sent. */
	void (*fault)(uint8_t slot, enum be_conf_fault fault);
	/**
	 * Make the chip misbehave as @p kind says; true when armed, false when
	 * the emulated chip cannot inject that fault (nothing is armed).
	 */
	bool (*chip_fault)(enum be_conf_chip kind);
	/** Begin counting the resets of the chip. NULL where the fixture cannot see them. */
	void (*resets_mark)(void);
	/** Resets of the chip since the mark: one reset counts 1. */
	uint32_t (*resets_seen)(void);

	/** Long enough for a poll to find what is in the field. */
	k_timeout_t find_timeout;
	/** Long enough for a poll to find nothing, and short. */
	k_timeout_t quiet_timeout;
	/** Time, in milliseconds, the backend has to work again after stop() and start(). */
	uint32_t recover_ms;
	/** max_xfer of an ISO-DEP target, as the backend documents it. */
	uint16_t isodep_max_xfer;
	/** The longest RATS Response, from T0 on, an ISO-DEP card of the fixture can send. */
	uint8_t ats_longest;
	/** presence() asks the target: 0 while it is there, -ENOTCONN when it has gone. */
	bool presence_asks;
	/**
	 * With several targets in the field the SENS_RES of ACTIVATED is the
	 * selected target's own. False where the backend takes it from the
	 * request before collision resolution, in which the answers of all
	 * targets meet (stack.h, struct nfcs_nfca_params).
	 */
	bool sens_res_of_selected;
	/** The layer of the fault record of a chip fault. */
	enum nfcs_fault_layer fault_layer;
	/** The detail of that record, per kind of chip fault. */
	uint32_t fault_detail[BE_CONF_CHIP_COUNT];
};

/** Defined by the application: the backend the suites run against. */
extern const struct be_conf_desc be_conf_target;

/** Skip the running case unless @p cond holds. */
#define BE_CONF_NEED(cond)                                                                         \
	do {                                                                                       \
		if (!(cond)) {                                                                     \
			ztest_test_skip();                                                         \
		}                                                                                  \
	} while (false)

/** The backend and its ops. */
#define BE_CONF_BE  (be_conf_target.be)
#define BE_CONF_API (be_conf_target.be->api)

/** A finite wait for an answer to an exchange. */
#define BE_CONF_XFER_TIMEOUT K_MSEC(100)

/** NFCID1s: single size (not 08h, Digital 2.3 Table 17), double and triple size. */
extern const uint8_t be_conf_id4[4];
extern const uint8_t be_conf_id7[7];
extern const uint8_t be_conf_id10[10];

/** The NDEF Tag Application Select, T4TOP Table 10; its answer ends 90h 00h. */
extern const uint8_t be_conf_select_app[13];

/** READ 30h BNo and its answer of 16 bytes. T2TOP Tables 3, 4. */
#define BE_CONF_READ     0x30U
#define BE_CONF_WRITE    0xA2U
#define BE_CONF_READ_LEN 16U

/** Start discovery for NFC-A; asserts 0. */
void be_conf_start(void);

/** After DISCOVERED: the lowest-numbered protocol candidate @p index offers; asserts it has one. */
enum nfcs_protocol be_conf_proto_of(uint8_t index);

/** wait_event() until ACTIVATED, selecting @p index after DISCOVERED; returns the target. */
struct nfcs_target be_conf_find_index(uint8_t index);

/** be_conf_find_index() of 0. */
struct nfcs_target be_conf_find(void);

/** wait_event() that gives -EAGAIN within the quiet time. */
void be_conf_expect_quiet(void);

/** One exchange; @p rx_len and @p bits are set when it returns 0. */
int be_conf_xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t cap, size_t *rx_len,
		 uint8_t *bits);

/** be_conf_xchg() with a wait of @p timeout, for a backend that sends again on its own. */
int be_conf_xchg_within(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t cap, size_t *rx_len,
			uint8_t *bits, k_timeout_t timeout);

/** READ of block @p bno through exchange(); @p rx holds 16 bytes. */
int be_conf_t2t_read(uint8_t bno, uint8_t *rx);

/** WRITE of block @p bno through exchange(). */
int be_conf_t2t_write(uint8_t bno, const uint8_t data[4]);

/** The NDEF Tag Application Select through exchange(): 0 with the answer ending 90h 00h. */
void be_conf_expect_select_app(void);

/** The build has ISO-DEP cards in the fixture. */
bool be_conf_isodep(void);

/** Put a card in slot @p slot: an ISO-DEP one where the fixture has them, else a Type 2 tag. */
void be_conf_add_card(uint8_t slot, const uint8_t *id, uint8_t len);

/**
 * One exchange the card of be_conf_add_card() answers: the Select of the NDEF
 * Tag Application, or a READ of block 0. Returns the code of exchange().
 */
int be_conf_exchange_once(void);

/** be_conf_exchange_once() that gives 0. */
void be_conf_expect_exchange(void);

/** Suite hooks. */
void be_conf_before(void *fixture);
void be_conf_after(void *fixture);

#endif /* NFC_STACK_TEST_BE_CONF_H_ */
