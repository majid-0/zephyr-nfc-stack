/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief A scripted radio provider for tests of <nfc_stack/rf.h>.
 *
 * The fake stands where a chip layer stands: behind the operations table of
 * rf_provider.h. It does what a provider does and nothing the dispatch layer
 * does: it plays the answers and listen steps a test queued, records every
 * frame it was asked to send, keeps a model of the chip (field, mode,
 * listener) and wakes on abort. It repeats none of the dispatch checks; it
 * counts the calls that reach it and the ones that break the provider's
 * preconditions (another thread than the claimer, an abort pending at entry).
 * Release and listen stop from another thread move the claim to that thread
 * (rf.h, Run context) and are counted as handovers, not as broken
 * preconditions.
 *
 * A test composes the capability table and the operations table of each
 * radio itself, from the operations below, so one fake can be a full front
 * end, a listen-only radio or a controller with the frame tier only.
 * Everything is statically allocated.
 */

#ifndef NFC_STACK_RF_FAKE_H_
#define NFC_STACK_RF_FAKE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include <nfc_stack/rf.h>

#include "rf_provider.h"

/** Largest frame, in bytes, the fake keeps in a queue entry or a record. */
#define FAKE_RF_FRAME_MAX         64U
/**
 * Largest frame with caller parity, in bytes, of the tables that have
 * caller parity: FAKE_RF_FRAME_MAX x 8 / 9, as a radio that carries each
 * parity bit as one more bit of its buffer (chosen).
 */
#define FAKE_RF_CALLER_PARITY_MAX 56U
/** Parity bytes for @ref FAKE_RF_FRAME_MAX data bytes. */
#define FAKE_RF_PAR_MAX           (FAKE_RF_FRAME_MAX / 8U)
/** Answers and listen steps a test can queue at once. */
#define FAKE_RF_QUEUE_LEN         16U
/** Frames the fake remembers; older ones are overwritten. */
#define FAKE_RF_SENT_LEN          16U

/** The provider operations, to name one in a hold or an injected error. */
enum fake_rf_op {
	FAKE_RF_OP_CLAIM,
	FAKE_RF_OP_RELEASE,
	FAKE_RF_OP_SET_MODE,
	FAKE_RF_OP_RESET,
	FAKE_RF_OP_CHIP_RESET,
	FAKE_RF_OP_FIELD,
	FAKE_RF_OP_TRANSCEIVE,
	FAKE_RF_OP_LPCD_WAIT,
	FAKE_RF_OP_LISTEN_START_A,
	FAKE_RF_OP_LISTEN_START_B,
	FAKE_RF_OP_LISTEN_START_F,
	FAKE_RF_OP_LISTEN_START_V,
	FAKE_RF_OP_LISTEN_WAIT,
	FAKE_RF_OP_LISTEN_SEND,
	FAKE_RF_OP_LISTEN_SKIP,
	FAKE_RF_OP_LISTEN_STOP,
	FAKE_RF_OP_COUNT,
};

/** What the far end does with the next frame sent in poll. */
enum fake_rf_answer_kind {
	/** Answers with the bits given. */
	FAKE_RF_ANS_OK,
	/** Does not answer. */
	FAKE_RF_ANS_NONE,
	/** Answers after the frame waiting time: too late, never delivered. */
	FAKE_RF_ANS_LATE,
	/** Answers with a damaged EoD. */
	FAKE_RF_ANS_CRC_BAD,
	/** Answers with a wrong parity bit. */
	FAKE_RF_ANS_PARITY_BAD,
	/** Two devices answer; they differ from bit @c coll_bit on. */
	FAKE_RF_ANS_COLLISION,
	/** Answers with a broken frame format. */
	FAKE_RF_ANS_FRAMING_BAD,
	/** Nothing comes and the call blocks until aborted. */
	FAKE_RF_ANS_HOLD,
};

/** One queued answer. */
struct fake_rf_answer {
	enum fake_rf_answer_kind kind;
	uint8_t data[FAKE_RF_FRAME_MAX];
	size_t bits;
	uint8_t par[FAKE_RF_PAR_MAX];
	uint16_t coll_bit;
	/** Time the answer takes, in milliseconds; an abort ends it. */
	uint32_t delay_ms;
};

/** What a remote reader does, one step at a time, while the fake listens. */
enum fake_rf_step_kind {
	/** Its field comes on. */
	FAKE_RF_STEP_FIELD_ON,
	/** Its field goes away. */
	FAKE_RF_STEP_FIELD_OFF,
	/** It runs activation; the fake answers from the identity. */
	FAKE_RF_STEP_ACTIVATE,
	/** It sends a frame. */
	FAKE_RF_STEP_FRAME,
	/** It sends a frame that arrives damaged. */
	FAKE_RF_STEP_FRAME_DAMAGED,
	/**
	 * It sends SLP_REQ (NFC-A) or SLPB_REQ (NFC-B), the step's bytes. A
	 * radio with NFCS_RF_FEAT_LISTEN_AUTO_SLEEP goes to sleep on it;
	 * without it the frame is delivered as any other.
	 */
	FAKE_RF_STEP_SLEEP_REQ,
};

/** One queued listen step. */
struct fake_rf_step {
	enum fake_rf_step_kind kind;
	uint8_t data[FAKE_RF_FRAME_MAX];
	size_t bits;
	uint8_t par[FAKE_RF_PAR_MAX];
};

/** The fake's model of the listener. */
enum fake_rf_listener {
	FAKE_RF_LISTENER_OFF,
	FAKE_RF_LISTENER_IDLE,
	FAKE_RF_LISTENER_ACTIVE,
	FAKE_RF_LISTENER_SLEEP,
};

/** One frame the fake was asked to send. */
struct fake_rf_sent {
	/** true for nfcs_rf_listen_send(), false for nfcs_rf_transceive(). */
	bool listen;
	uint32_t flags;
	uint8_t tx[FAKE_RF_FRAME_MAX];
	size_t tx_bits;
	uint8_t tx_par[FAKE_RF_PAR_MAX];
	uint32_t fwt_fc;
	/** The mode programmed when it was sent. */
	uint8_t role;
	uint8_t tech;
	uint8_t tx_rate;
	uint8_t rx_rate;
};

/** State of one fake radio, shared by its direct handle and its session handle. */
struct fake_rf {
	struct k_spinlock lock;
	struct k_sem wake;

	/* What the test scripted. */
	struct fake_rf_answer answers[FAKE_RF_QUEUE_LEN];
	size_t answer_head;
	size_t answer_count;
	struct fake_rf_step steps[FAKE_RF_QUEUE_LEN];
	size_t step_head;
	size_t step_count;
	int fail_next[FAKE_RF_OP_COUNT];
	atomic_t hold_mask;
	atomic_t unhold;
	bool external_field;
	unsigned int lpcd_changes;
	/* Technology of the target a session handle reaches. */
	uint8_t session_tech;
	/* Virtual time since the last frame was delivered in listen, in microseconds. */
	uint32_t reply_clock_us;

	/* The chip as the fake models it. */
	bool claimed;
	k_tid_t claimer;
	bool mode_set;
	uint8_t role;
	uint8_t tech;
	uint8_t tx_rate;
	uint8_t rx_rate;
	bool field_on;
	enum fake_rf_listener listener;
	uint8_t listen_tech;
	uint32_t listen_flags;
	bool frame_pending;
	bool field_off_evt_due;
	struct nfcs_listen_a id_a;
	struct nfcs_listen_b id_b;
	struct nfcs_listen_f id_f;
	struct nfcs_listen_v id_v;

	/* What the fake saw. */
	struct fake_rf_sent sent[FAKE_RF_SENT_LEN];
	size_t sent_total;
	unsigned int calls[FAKE_RF_OP_COUNT];
	unsigned int calls_total;
	/* Provider preconditions broken by the caller: wrong thread, abort pending at entry. */
	unsigned int wrong_thread;
	unsigned int aborted_at_entry;
	/* Release or listen stop from another thread than the claimer, which takes the claim. */
	unsigned int handovers;
	/*
	 * Promises of the dispatch layer broken (rf_provider.h): field() to the
	 * state the field is in, lpcd_wait() with K_NO_WAIT, listen_wait() with
	 * a frame unanswered, out fields not cleared at entry.
	 */
	unsigned int dispatch_breaks;
};

/** @name Operations, to compose a struct nfcs_rf_api from. @{ */
int fake_rf_claim(const struct nfcs_rf *rf);
int fake_rf_release(const struct nfcs_rf *rf);
int fake_rf_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
		     enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate);
int fake_rf_reset(const struct nfcs_rf *rf);
int fake_rf_chip_reset(const struct nfcs_rf *rf);
int fake_rf_field(const struct nfcs_rf *rf, bool on);
int fake_rf_transceive(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame);
int fake_rf_lpcd_wait(const struct nfcs_rf *rf, k_timeout_t timeout);
int fake_rf_listen_start_a(const struct nfcs_rf *rf, const struct nfcs_listen_a *id,
			   uint32_t flags);
int fake_rf_listen_start_b(const struct nfcs_rf *rf, const struct nfcs_listen_b *id);
int fake_rf_listen_start_f(const struct nfcs_rf *rf, const struct nfcs_listen_f *id);
int fake_rf_listen_start_v(const struct nfcs_rf *rf, const struct nfcs_listen_v *id);
int fake_rf_listen_wait(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			k_timeout_t timeout);
int fake_rf_listen_send(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame);
int fake_rf_listen_skip(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next);
int fake_rf_listen_stop(const struct nfcs_rf *rf);
void fake_rf_abort(const struct nfcs_rf *rf);
/** @} */

/** Every operation; a radio whose capabilities are all non-zero. */
extern const struct nfcs_rf_api fake_rf_api_all;

/**
 * Define a radio named @p _name on the fake @p _fake, with the capability
 * table @p _caps and the operations table @p _api.
 */
#define FAKE_RF_DEFINE(_name, _fake, _caps, _api)                                                  \
	static struct nfcs_rf_state _name##_state;                                                 \
	const struct nfcs_rf _name = {                                                             \
		.api = (_api),                                                                     \
		.caps = (_caps),                                                                   \
		.data = (_fake),                                                                   \
		.state = &_name##_state,                                                           \
		.session = false,                                                                  \
		.radio = NULL,                                                                     \
	}

/**
 * As FAKE_RF_DEFINE(), for a session handle on the same fake whose radio's
 * own handle is @p _radio (NULL for none).
 */
#define FAKE_RF_SESSION_DEFINE(_name, _fake, _caps, _api, _radio)                                  \
	static struct nfcs_rf_state _name##_state;                                                 \
	const struct nfcs_rf _name = {                                                             \
		.api = (_api),                                                                     \
		.caps = (_caps),                                                                   \
		.data = (_fake),                                                                   \
		.state = &_name##_state,                                                           \
		.session = true,                                                                   \
		.radio = (_radio),                                                                 \
	}

/** Forget every script, record and model state; wake and end any hold. */
void fake_rf_reset_all(struct fake_rf *fake);

/** Queue an answer for the next frame sent in poll. */
void fake_rf_push_answer(struct fake_rf *fake, const struct fake_rf_answer *answer);

/** Queue a listen step. Any thread; wakes a blocked listen wait. */
void fake_rf_push_step(struct fake_rf *fake, const struct fake_rf_step *step);

/**
 * The next call of @p op returns @p err after doing what that call does on
 * that error; for set_mode, @c -ENOTSUP is a refused pair of rates and
 * changes nothing.
 */
void fake_rf_fail_next(struct fake_rf *fake, enum fake_rf_op op, int err);

/**
 * The next call of @p op blocks until fake_rf_unhold(); an abort does not end
 * it. Only claim, release, set_mode, reset and chip_reset hold, the calls an
 * abort never cuts short; transceive blocks through @ref FAKE_RF_ANS_HOLD, and
 * lpcd_wait and listen_wait block while nothing is scripted, both until an
 * abort.
 */
void fake_rf_hold(struct fake_rf *fake, enum fake_rf_op op);

/** End a hold without an abort: the held call goes on as if not held. */
void fake_rf_unhold(struct fake_rf *fake);

/** The technology of the target a session handle on @p fake reaches. */
void fake_rf_set_session_tech(struct fake_rf *fake, enum nfcs_tech tech);

/** Another device's field is present (true) or not. */
void fake_rf_set_external_field(struct fake_rf *fake, bool present);

/** Something comes near the antenna: the next low-power card detection sees it. */
void fake_rf_lpcd_change(struct fake_rf *fake);

/** Let @p us microseconds pass since the last frame delivered in listen. */
void fake_rf_advance_us(struct fake_rf *fake, uint32_t us);

/**
 * Frame @p i (0 the first since the last reset) the fake was asked to send.
 *
 * @return The record, or NULL if there is no such frame or it was overwritten.
 */
const struct fake_rf_sent *fake_rf_sent_frame(const struct fake_rf *fake, size_t i);

#endif /* NFC_STACK_RF_FAKE_H_ */
