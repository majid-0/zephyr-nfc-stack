/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief Conformance suite for radios behind <nfc_stack/rf.h>.
 *
 * A library of ztest cases (suite @c rf_conf) that any radio provider runs.
 * The application that links it defines @ref rf_conf_target: the radio's
 * handles and a far end (struct rf_conf_peer) through which a case scripts
 * what the other device on air does and reads what the radio sent. For the
 * fake provider the far end is the fake's script; for a chip layer it is the
 * emulated chip and the card or reader it talks to.
 *
 * Every case reads the radio's capabilities through the public queries and
 * skips what they exclude; a case that needs a far-end hook the target does
 * not have (a NULL member) is skipped too.
 */

#ifndef NFC_STACK_TEST_RF_CONF_H_
#define NFC_STACK_TEST_RF_CONF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rf.h>

/** Provider operations, to name one in a hold or an injected error. */
enum rf_conf_op {
	RF_CONF_OP_CLAIM,
	RF_CONF_OP_RELEASE,
	RF_CONF_OP_SET_MODE,
	RF_CONF_OP_RESET,
	RF_CONF_OP_CHIP_RESET,
	RF_CONF_OP_FIELD,
	RF_CONF_OP_TRANSCEIVE,
	RF_CONF_OP_LPCD_WAIT,
	RF_CONF_OP_LISTEN_START_A,
	RF_CONF_OP_LISTEN_START_B,
	RF_CONF_OP_LISTEN_START_F,
	RF_CONF_OP_LISTEN_START_V,
	RF_CONF_OP_LISTEN_WAIT,
	RF_CONF_OP_LISTEN_SEND,
	RF_CONF_OP_LISTEN_SKIP,
	RF_CONF_OP_LISTEN_STOP,
	RF_CONF_OP_COUNT,
};

/** What the far end does with the next frame the radio sends in poll. */
enum rf_conf_ans {
	/** Answers with the bits given. */
	RF_CONF_ANS_OK,
	/** Does not answer. */
	RF_CONF_ANS_NONE,
	/** Answers after the frame waiting time. */
	RF_CONF_ANS_LATE,
	/** Answers with a damaged EoD. */
	RF_CONF_ANS_CRC_BAD,
	/** Answers with a wrong parity bit. */
	RF_CONF_ANS_PARITY_BAD,
	/** Two devices answer and differ from @c coll_bit on. */
	RF_CONF_ANS_COLLISION,
	/** Answers with a broken frame format. */
	RF_CONF_ANS_FRAMING_BAD,
	/** Nothing comes until the call is aborted. */
	RF_CONF_ANS_HOLD,
};

/** One answer of the far end. Data and parity are copied when queued. */
struct rf_conf_answer {
	enum rf_conf_ans kind;
	/** Bits on air without SoF, EoF and EoD, numbered as in struct nfcs_rf_frame. */
	const uint8_t *data;
	size_t bits;
	/** Parity bits as on air, laid out as in struct nfcs_rf_frame; may be NULL. */
	const uint8_t *par;
	uint16_t coll_bit;
	/** Time the answer takes to come, in milliseconds. */
	uint32_t delay_ms;
};

/** What a remote reader does while the radio listens. */
enum rf_conf_step_kind {
	RF_CONF_STEP_FIELD_ON,
	RF_CONF_STEP_FIELD_OFF,
	/** Runs activation against the identity. */
	RF_CONF_STEP_ACTIVATE,
	/** Sends a frame. */
	RF_CONF_STEP_FRAME,
	/** Sends a frame that arrives damaged. */
	RF_CONF_STEP_FRAME_DAMAGED,
	/** Sends SLP_REQ (NFC-A) or SLPB_REQ (NFC-B): the step's bytes. */
	RF_CONF_STEP_SLEEP_REQ,
};

/** One step of the remote reader. Data and parity are copied when queued. */
struct rf_conf_step {
	enum rf_conf_step_kind kind;
	const uint8_t *data;
	size_t bits;
	const uint8_t *par;
};

/** The listener state the far end sees. */
enum rf_conf_listener {
	RF_CONF_LISTENER_OFF,
	RF_CONF_LISTENER_IDLE,
	RF_CONF_LISTENER_ACTIVE,
	RF_CONF_LISTENER_SLEEP,
};

/** One frame the radio sent, as the far end received it. */
struct rf_conf_sent {
	/** Sent by nfcs_rf_listen_send(). */
	bool listen;
	/** The frame options it was sent with, where the far end can tell. */
	uint32_t flags;
	const uint8_t *tx;
	size_t tx_bits;
	const uint8_t *tx_par;
	uint32_t fwt_fc;
};

/**
 * The far end of the radio under test. Every member may be NULL; a case
 * that needs a NULL one is skipped.
 */
struct rf_conf_peer {
	/** Back to a quiet far end with no script and no record. */
	void (*reset)(void);
	/** Queue the answer to the next frame sent in poll. */
	void (*answer)(const struct rf_conf_answer *answer);
	/** Queue a step of the remote reader; any thread. */
	void (*step)(const struct rf_conf_step *step);
	/** Frames sent since the last reset. */
	size_t (*sent_count)(void);
	/** Frame @p i since the last reset; false if not kept. */
	bool (*sent)(size_t i, struct rf_conf_sent *out);
	/** Another device's field is present or not. */
	void (*external_field)(bool present);
	/** Something comes near the antenna. */
	void (*lpcd_change)(void);
	/** Let time pass since the last frame received in listen, in microseconds. */
	void (*advance_us)(uint32_t us);
	/** The next call of @p op makes the chip misbehave: it returns @p err. */
	void (*fail_next)(enum rf_conf_op op, int err);
	/**
	 * The next call of @p op, one of claim, release, set_mode, reset and
	 * chip_reset, blocks inside the chip until unhold(); an abort does not
	 * end it, since these calls are never cut short.
	 */
	void (*hold)(enum rf_conf_op op);
	/** End the hold. */
	void (*unhold)(void);
	/** Number of provider operations entered so far (abort not counted). */
	unsigned int (*calls)(void);
	/**
	 * Provider preconditions and dispatch promises of rf_provider.h broken so
	 * far (wrong thread, abort pending at entry, a call that changes nothing,
	 * out fields not cleared).
	 */
	unsigned int (*violations)(void);
	/** The radio's field is on. */
	bool (*field_on)(void);
	/** The listener state. */
	enum rf_conf_listener (*listener)(void);
	/** The identity presented for @p tech, a struct nfcs_listen_a/b/f/v. */
	const void *(*identity)(enum nfcs_tech tech);
};

/** The target accepts a short frame of any 1 to 7 bits, not only the wake-up commands. */
#define RF_CONF_SHORT_ANY BIT(0)

/**
 * The far end can make a claim on a ready chip fail with @c -ENODEV
 * (fail_next). A target without it skips the case that needs it.
 */
#define RF_CONF_CLAIM_ENODEV BIT(1)

/**
 * fail_next acts on exactly the operation named and makes it return exactly
 * the code given. Without it the far end can only make the chip misbehave,
 * which some operations answer with -EIO; a target without it skips the
 * cases that need a given code from a given operation.
 */
#define RF_CONF_FAIL_EXACT BIT(2)

/**
 * In listen, a frame received with a CRC or parity error ends the selection
 * (the radio goes back to collision resolution) instead of being dropped.
 * The case that expects a damaged frame to be dropped while the listener
 * stays selected is skipped, with this reason printed.
 */
#define RF_CONF_DAMAGED_FRAME_ENDS_SELECTION BIT(3)

/** One radio under test. */
struct rf_conf_target {
	const char *name;
	/** The radio's own handle. */
	const struct nfcs_rf *rf;
	/** A session handle on the same radio, or NULL. */
	const struct nfcs_rf *session;
	/** Technology of the target the session handle reaches. */
	enum nfcs_tech session_tech;
	const struct rf_conf_peer *peer;
	/** RF_CONF_* flags. */
	uint32_t flags;
};

/** Defined by the application: the radio the suite runs against. */
extern const struct rf_conf_target rf_conf_target;

/** The lowest frame option bit rf.h does not define. */
#define RF_CONF_UNKNOWN_FLAG (~NFCS_RF_FRAME_FLAGS_MASK & (NFCS_RF_FRAME_FLAGS_MASK + 1U))

/** Skip the running case unless @p cond holds. */
#define RF_CONF_NEED(cond)                                                                         \
	do {                                                                                       \
		if (!(cond)) {                                                                     \
			ztest_test_skip();                                                         \
		}                                                                                  \
	} while (false)

/** Skip unless the far end has hook @p member. */
#define RF_CONF_NEED_PEER(member) RF_CONF_NEED(rf_conf_target.peer->member != NULL)

/* Shortcuts. */
const struct nfcs_rf *rf_conf_rf(void);
const struct nfcs_rf *rf_conf_session(void);
const struct rf_conf_peer *rf_conf_peer(void);

/** Whether the operation behind @p op exists, by the capability rules of the provider table. */
bool rf_conf_has_op(enum rf_conf_op op);

/** Some technology has a non-zero tier for @p role. */
bool rf_conf_any_tier(enum nfcs_rf_role role);

/** The lowest bit rate of @p tech in @p role, or skip if there is none. */
enum nfcs_bitrate rf_conf_rate(enum nfcs_rf_role role, enum nfcs_tech tech);

/** A frame waiting time any poll radio accepts. */
uint32_t rf_conf_fwt(void);

/** Assert that the far end saw no broken precondition; nothing without the hook. */
void rf_conf_no_violations(void);

/** Provider calls so far, 0 without the hook. */
unsigned int rf_conf_calls(void);

/** Claim the radio from this thread unless it holds it; skip without NFCS_RF_FEAT_DIRECT_CLAIM. */
void rf_conf_claim(void);

/** Claim, set poll mode for @p tech at its lowest rate and switch the field on; or skip. */
void rf_conf_poll(enum nfcs_tech tech);

/** As rf_conf_poll(), skipping unless the tiers include @p tier. */
void rf_conf_poll_tier(enum nfcs_tech tech, uint8_t tier);

/** Claim and set listen mode for @p tech at its lowest rate; or skip. */
void rf_conf_listen_mode(enum nfcs_tech tech);

/** The default identity for @p tech: a struct nfcs_listen_a/b/f/v. */
const void *rf_conf_default_id(enum nfcs_tech tech);

/** Call the listen start of @p tech with @p id (NULL: the default) and @p flags (NFC-A only). */
int rf_conf_listen_start(enum nfcs_tech tech, const void *id, uint32_t flags);

/** Listen mode and start for @p tech with the default identity; or skip. */
void rf_conf_listening(enum nfcs_tech tech);

/** Queue an answer of kind @p kind with @p bits of @p data. */
void rf_conf_answer(enum rf_conf_ans kind, const uint8_t *data, size_t bits);

/** Queue a reader step. */
void rf_conf_step(enum rf_conf_step_kind kind, const uint8_t *data, size_t bits);

/**
 * The reader switches its field on, as it must before it can activate a
 * listener; with NFCS_RF_FEAT_FIELD_INFO the radio's field event is taken.
 */
void rf_conf_field_on(void);

/** A whole-byte frame with both CRC flags and rf_conf_fwt(). */
void rf_conf_frame(struct nfcs_rf_frame *frame, const uint8_t *tx, size_t tx_bytes, uint8_t *rx,
		   size_t rx_cap);

/** Run @p fn(@p arg) in another thread and return what it returned. */
int rf_conf_other(int (*fn)(void *arg), void *arg);

/** Start @p fn(@p arg) in another thread after @p delay_ms; rf_conf_join() collects it. */
void rf_conf_later(int (*fn)(void *arg), void *arg, uint32_t delay_ms);

/** Wait for the thread of rf_conf_later() and return what @p fn returned. */
int rf_conf_join(void);

/** Uptime, in milliseconds, at which the thread of rf_conf_later() called @p fn. */
int64_t rf_conf_later_at(void);

/** For rf_conf_later(): nfcs_rf_abort() on the handle in @p arg. */
int rf_conf_abort_fn(void *arg);

/** The abort wake bound of rf.h, in milliseconds. */
#define RF_CONF_ABORT_BOUND_MS 30

/** Suite hooks. */
void rf_conf_before(void *fixture);
void rf_conf_after(void *fixture);

#endif /* NFC_STACK_TEST_RF_CONF_H_ */
