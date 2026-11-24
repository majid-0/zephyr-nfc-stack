/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief The interface between the rf.h dispatch layer and a radio provider.
 *
 * Internal to the stack. A provider makes one radio reachable through
 * <nfc_stack/rf.h>: it fills a capability table and an operations table and
 * defines one struct nfcs_rf per radio. The public calls of rf.h live in the
 * dispatch layer (rf.c), which checks everything a table can answer and then
 * calls the provider. A provider only does what needs the chip.
 *
 * Split of the checks (chosen):
 *
 * - The dispatch layer checks, in the order rf.h states: NULL handles and
 *   pointers; session-handle rules; a NULL operation (@c -ENOTSUP); the owner
 *   thread; the state it tracks (claimed, mode set, field on, listening, a
 *   frame waiting for an answer); every frame option and length rule of
 *   struct nfcs_rf_frame; the tiers, features and limits of the capability
 *   table; the pending abort. It keeps the owner, that state and the abort
 *   flag in struct nfcs_rf_state. A provider operation is called only with
 *   arguments that passed, from the owner thread, and with no abort pending
 *   at entry, except listen_stop, which may be called with one pending and
 *   must work all the same. The owner thread can change between two
 *   operations: release and listen_stop may be called from a thread other
 *   than the one that claimed the radio (rf.h, Run context), and later
 *   operations then come from that thread. The dispatch layer never runs two
 *   operations of one radio at a time; a provider must not refuse or treat
 *   differently an operation because another thread than the claim's makes it.
 * - The provider checks only what the table cannot say: a listen identity
 *   value the chip cannot present (@c -ENOTSUP), a short frame value the
 *   chip cannot send (@c -ENOTSUP), a pair of two different bit rates the
 *   chip cannot pair (@c -ENOTSUP, before it changes anything), another
 *   device's field at field(on) (@c -EAGAIN), the reply time of
 *   nfcs_rf_listen_send() (@c -ETIMEDOUT), and everything the chip reports.
 *   On a session handle it also checks what depends on the technology of
 *   the session's target, which the dispatch layer does not know: the
 *   technology of a frame option, the tier, the features and
 *   @c max_frame (chosen). It clears the receiver before every transmit and
 *   on every error return.
 * - The dispatch layer calls an operation only when it can change
 *   something: field() only to change the field; lpcd_wait() never with
 *   K_NO_WAIT; listen_wait() only with no frame of an earlier
 *   @ref NFCS_RF_LISTEN_DATA unanswered (it calls listen_skip() with
 *   @ref NFCS_RF_LISTEN_KEEP first); transceive() with @c rx_bits,
 *   @c rx_status and @c coll_bit set to 0, listen_wait() with @c rx_bits,
 *   @c field_present and @c to_sleep cleared.
 * - set_mode(): on a change of role or technology from the mode set before
 *   (or with no mode set) the provider switches the field off and stops a
 *   listener first; on a change of bit rates alone it keeps both.
 * - field(true) applies initial RF collision avoidance itself, as
 *   nfcs_rf_field() in rf.h states it, at the time of the call, and returns
 *   @c -EAGAIN with the field off when another field is present.
 * - Listen. The provider places every answer on the technology's reply grid
 *   (rf.h, @ref NFCS_RF_LIMIT_REPLY_US). After it has reported
 *   @ref NFCS_RF_LISTEN_ACTIVATED it delivers every frame the reader sends,
 *   SLP_REQ and SLPB_REQ included, unless the radio has
 *   @ref NFCS_RF_FEAT_LISTEN_AUTO_SLEEP. listen_send with
 *   @ref NFCS_RF_THEN_SLEEP or @ref NFCS_RF_THEN_IDLE moves the listener to
 *   that state once the answer is sent, and not after @c -ETIMEDOUT.
 * - Abort. The dispatch layer sets the sticky flag and then calls the
 *   provider's abort(), which wakes whatever the provider blocks on (a
 *   semaphore give; no bus access; interrupt-safe). abort() may be called at
 *   any time from boot, before any claim and on an unclaimed radio, and must
 *   then do no harm. Every wait in transceive, lpcd_wait, field, the listen
 *   operations but listen_stop ends when woken and, if
 *   nfcs_rf_abort_pending() is true for the handle the operation was called
 *   with, the operation leaves the chip quiet (field as it was, receiver
 *   closed) and returns @c -ECANCELED. A wake with no abort pending is
 *   spurious (a give left from an abort already cleared, or one aimed at the
 *   other handle of the radio): the wait goes on for the time left. A
 *   provider never clears the flag. It may reset its own wake object inside
 *   claim, release, set_mode and reset, and at the start of an operation
 *   that reads nfcs_rf_abort_pending() after the reset and before it blocks
 *   (so that an abort landing in between is still seen), and nowhere else.
 *   A provider whose wake object ends the chip's operation itself, so that
 *   the wait cannot go on, reports a spurious wake as the operation's
 *   failure on air (transceive: @c -ETIMEDOUT) and states so (chosen).
 * - claim, release, set_mode, reset and chip_reset are never cut short by an
 *   abort: they ignore the flag, run to their end and never return
 *   @c -ECANCELED. Each is bounded by the chip's own timeouts; the provider
 *   states the bound of each in its documentation, and for chip_reset that
 *   is the bound of all its reset steps together. An abort that arrives
 *   during one of them stays pending, and the dispatch check of the next
 *   call catches it.
 * - After a provider operation returns @c -EIO the dispatch layer records the
 *   state rf.h states under "After -EIO": release, set_mode, reset,
 *   chip_reset and listen_stop record their end state (released; no mode;
 *   as after claim; as after claim; not listening), every other operation
 *   leaves the record as before the call. release, reset and chip_reset
 *   record their end state on every return, set_mode on every return but 0
 *   and @c -ENOTSUP.
 * - claim, release and reset clear the abort in the dispatch layer before the
 *   provider operation is called. set_mode clears it before the provider
 *   operation and sets it again when the operation fails, so that it is
 *   cleared only by a set_mode that succeeds. chip_reset never clears it.
 *
 * Mandatory and optional operations. abort() is mandatory. Every other
 * operation may be NULL, and then the public call returns @c -ENOTSUP; a NULL
 * operation must match a zero capability and a non-NULL one a non-zero
 * capability, as listed at each member below. nfcs_rf_provider_check()
 * verifies this for one radio; the conformance suite runs it on every
 * provider.
 *
 * Session handles. A provider that serves a stack session defines a second
 * struct nfcs_rf with @c session true and its own struct nfcs_rf_state, and
 * points its @c radio at the radio's own handle where the radio has one. A
 * radio has at most one session open at a time; nfcs_rf_session_open()
 * refuses a second. On
 * it only transceive and abort may be non-NULL, the capability table
 * describes what transceive carries in a session, and every other public
 * call returns @c -EBUSY before the table is looked at. The stack opens it
 * for its pump thread with nfcs_rf_session_open() once a target is active
 * and closes it when the target goes, which also clears its owner;
 * transceive on a session that is not open returns @c -EBUSY from any
 * thread, and @c -ENOTCONN is the provider's answer when it finds the target
 * gone during an open session. While it is open every call on @c radio but
 * the capability queries and nfcs_rf_abort() returns @c -EBUSY.
 * nfcs_rf_abort() on the session sets its own sticky flag, which only
 * nfcs_rf_session_open() clears, and calls its abort(). nfcs_rf_abort() on
 * @c radio while the session is open sets the flag of @c radio and of the
 * session, and calls the abort() of each once. A session's abort() only
 * wakes what the provider blocks on for the session; it calls nothing in the
 * stack.
 */

#ifndef NFC_STACK_RF_PROVIDER_H_
#define NFC_STACK_RF_PROVIDER_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Number of roles in enum nfcs_rf_role. */
#define NFCS_RF_ROLE_COUNT 2

/**
 * @brief What a radio can do. Constant; the source of every capability query.
 */
struct nfcs_rf_caps {
	/** NFCS_TIER_* mask per role and technology; nfcs_rf_tiers(). */
	uint8_t tiers[NFCS_RF_ROLE_COUNT][NFCS_TECH_COUNT];
	/** Mask of BIT(enum nfcs_rf_feature); nfcs_rf_has(). */
	uint32_t features;
	/** @ref NFCS_RF_LIMIT_MAX_FRAME per technology, in bytes. */
	uint32_t max_frame[NFCS_TECH_COUNT];
	/** @ref NFCS_RF_LIMIT_NFCID1_MAX: 0, 4, 7 or 10. */
	uint8_t nfcid1_max;
	/** @ref NFCS_RF_LIMIT_REPLY_US per technology. */
	uint32_t reply_us[NFCS_TECH_COUNT];
	/** @ref NFCS_RF_LIMIT_TRANSPORT_MS. */
	uint32_t transport_ms;
	/** @ref NFCS_RF_LIMIT_FWT_FC_MAX. */
	uint32_t fwt_fc_max;
	/** @ref NFCS_RF_LIMIT_POLL_BITRATES and _LISTEN_BITRATES per role and technology. */
	uint8_t bitrates[NFCS_RF_ROLE_COUNT][NFCS_TECH_COUNT];
	/**
	 * @ref NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY per technology, in bytes;
	 * 0 without caller parity, at most @c max_frame.
	 */
	uint32_t max_frame_caller_parity[NFCS_TECH_COUNT];
};

struct nfcs_rf;

/**
 * @brief Provider operations.
 *
 * Each is called by the dispatch layer only, from the owner thread (abort()
 * excepted), after the checks of the file comment; each returns the codes of
 * its public call in rf.h that a provider can produce. "Iff" below is the
 * rule a NULL operation must meet.
 */
struct nfcs_rf_api {
	/** Wake the chip. Non-NULL iff @ref NFCS_RF_FEAT_DIRECT_CLAIM. */
	int (*claim)(const struct nfcs_rf *rf);
	/** Field off, listener off, lowest power. Non-NULL iff claim is. */
	int (*release)(const struct nfcs_rf *rf);
	/**
	 * Program the mode (file comment). May return @c -ENOTSUP for two
	 * different rates it cannot pair. Non-NULL iff claim is.
	 */
	int (*set_mode)(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
			enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate);
	/** Field off, listener off, chip up. Non-NULL iff claim is. */
	int (*reset)(const struct nfcs_rf *rf);
	/** The provider's reset steps. Non-NULL iff claim is. */
	int (*chip_reset)(const struct nfcs_rf *rf);
	/**
	 * Switch the field to @p on, which differs from the field as it is.
	 * Non-NULL iff a poll tier is non-zero for some technology, on a direct
	 * handle; NULL on a session handle.
	 */
	int (*field)(const struct nfcs_rf *rf, bool on);
	/** Non-NULL iff a poll tier is non-zero for some technology. */
	int (*transceive)(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame);
	/** Non-NULL iff @ref NFCS_RF_FEAT_LPCD. */
	int (*lpcd_wait)(const struct nfcs_rf *rf, k_timeout_t timeout);
	/** Non-NULL iff the listen tier of NFC-A is non-zero. */
	int (*listen_start_a)(const struct nfcs_rf *rf, const struct nfcs_listen_a *id,
			      uint32_t flags);
	/** Non-NULL iff the listen tier of NFC-B is non-zero. */
	int (*listen_start_b)(const struct nfcs_rf *rf, const struct nfcs_listen_b *id);
	/** Non-NULL iff the listen tier of NFC-F is non-zero. */
	int (*listen_start_f)(const struct nfcs_rf *rf, const struct nfcs_listen_f *id);
	/** Non-NULL iff the listen tier of NFC-V is non-zero. */
	int (*listen_start_v)(const struct nfcs_rf *rf, const struct nfcs_listen_v *id);
	/**
	 * Non-NULL iff a listen tier is non-zero for some technology; so are
	 * listen_send, listen_skip and listen_stop.
	 */
	int (*listen_wait)(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			   k_timeout_t timeout);
	/** See listen_wait. */
	int (*listen_send)(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame);
	/** See listen_wait. */
	int (*listen_skip)(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next);
	/** See listen_wait. */
	int (*listen_stop)(const struct nfcs_rf *rf);
	/**
	 * Mandatory. Wake a blocked operation; the flag is already set. Any
	 * thread or interrupt; no bus access; does not block.
	 */
	void (*abort)(const struct nfcs_rf *rf);
	/**
	 * Optional: whether the chip device is ready, for nfcs_rf_attach().
	 * Any thread; no bus access; does not block. NULL: always ready. May
	 * be non-NULL only where claim is.
	 */
	bool (*ready)(const struct nfcs_rf *rf);
	/**
	 * Optional: called by nfcs_rf_detach() after its checks pass, before it
	 * reports success, and by nfcs_rf_release() after the release of a claim
	 * no stack is attached to (a direct claim, a card-emulation session),
	 * whose release ends its use. The provider leaves the chip in its lowest-power state;
	 * a provider that gives its runtime PM reference back with every release
	 * finishes here a suspend that a delayed release left pending. Owner
	 * thread; may block. NULL: nothing to do. Returns 0 or @c -EIO. May be
	 * non-NULL only where claim is.
	 */
	int (*detach)(const struct nfcs_rf *rf);
};

/**
 * @brief Mutable dispatch state of one radio. Owned by the dispatch layer.
 *
 * A provider reads it only through the functions below.
 */
struct nfcs_rf_state {
	/** @cond INTERNAL_HIDDEN */
	atomic_t flags;
	k_tid_t owner;
	uint8_t role;
	uint8_t tech;
	uint8_t tx_rate;
	uint8_t rx_rate;
	/*
	 * Radio handle: the session handle that is open on it, or NULL. One
	 * aligned pointer, written by the pump thread only before the open
	 * bits are set and after they are cleared.
	 */
	const struct nfcs_rf *session;
	/* The frame tap of nfcs_rf_tap_set(), and its user pointer; NULL for none. */
	nfcs_frame_tap tap;
	void *tap_user;
	/** @endcond */
};

/**
 * @brief One radio, or one session handle.
 *
 * Follows the Zephyr device model: everything but @c state and @c data is
 * constant. Defined statically by the provider; for a devicetree node it is
 * named NFCS_RF_DT_NAME(node_id) (rf.h).
 */
struct nfcs_rf {
	/** Operations. */
	const struct nfcs_rf_api *api;
	/** Capabilities. */
	const struct nfcs_rf_caps *caps;
	/** Constant configuration of the provider, including the chip's device. */
	const void *config;
	/** Mutable state of the provider. */
	void *data;
	/** Mutable state of the dispatch layer. */
	struct nfcs_rf_state *state;
	/** A session handle, not the radio itself. */
	bool session;
	/**
	 * Session handle only: the radio's own handle, which returns
	 * @c -EBUSY while this session is open; NULL when the radio has none
	 * (chosen: the link that lets the dispatch layer refuse it).
	 */
	const struct nfcs_rf *radio;
};

/**
 * @brief Whether an abort is pending on @p rf.
 *
 * For a provider, after every wake-up. Any thread or interrupt.
 *
 * @param rf The radio.
 *
 * @return true if nfcs_rf_abort() was called and not yet cleared.
 */
bool nfcs_rf_abort_pending(const struct nfcs_rf *rf);

/**
 * @brief Set or clear (@p tap NULL) the frame tap of @p rf.
 *
 * For a backend that polls over the radio (stack.h, nfcs_frame_tap): from
 * then on every nfcs_rf_transceive() on @p rf whose frame the provider was
 * handed calls @p tap in the caller's thread, after the provider returned:
 * once for the frame sent, unless the provider returned an error other than
 * @c -ETIMEDOUT, @c -EBADMSG or @c -EMSGSIZE (the frame may not have gone
 * out); once more for the answer, when the call returned 0 with bits
 * received or @c -EBADMSG, with the NFCS_RF_RX_* bits of the frame. An
 * Isolated EoF Frame is reported with no data and 0 bits. The caller sets
 * it while no call on the radio is in progress (before an attach, after a
 * detach). Session handles have no tap of their own.
 *
 * @param rf   The radio's own handle.
 * @param tap  The tap, or NULL.
 * @param user Passed to @p tap.
 */
void nfcs_rf_tap_set(const struct nfcs_rf *rf, nfcs_frame_tap tap, void *user);

/**
 * @brief Check that the operations of @p rf match its capabilities.
 *
 * Applies every "iff" rule of struct nfcs_rf_api and, for a session handle,
 * the session rule of the file comment. Any thread; does not touch the chip.
 *
 * @param rf The radio.
 *
 * @retval 0        The table is consistent.
 * @retval -EINVAL  @p rf is NULL, or has no api, caps, state or abort().
 * @retval -EPROTO  An operation and its capability disagree.
 */
int nfcs_rf_provider_check(const struct nfcs_rf *rf);

/**
 * @brief Open a session handle for @p pump.
 *
 * For the stack, from @p pump, once a target is active. From then on
 * nfcs_rf_transceive() on @p session works from @p pump only.
 *
 * @param session A session handle.
 * @param pump    The stack's pump thread.
 *
 * @retval 0          Open; the session's abort flag is cleared.
 * @retval -EINVAL    @p session is NULL or not a session handle, or @p pump
 *                    is NULL.
 * @retval -EALREADY  Open already.
 * @retval -EBUSY     Another session on the same radio is open.
 */
int nfcs_rf_session_open(const struct nfcs_rf *session, k_tid_t pump);

/**
 * @brief Close a session handle: the target is gone or released.
 *
 * From the pump thread. The session has no owner afterwards, and
 * nfcs_rf_transceive() on it returns @c -EBUSY from any thread.
 *
 * @param session A session handle.
 *
 * @retval 0          Closed.
 * @retval -EINVAL    @p session is NULL or not a session handle.
 * @retval -EALREADY  Not open.
 */
int nfcs_rf_session_close(const struct nfcs_rf *session);

/**
 * @brief Attach a stack to @p rf: keep direct claims out until detached.
 *
 * For the stack whose host provider runs over the radio (the digital
 * backend), at its discovery start. From then on nfcs_rf_claim() returns
 * @c -EBUSY from any thread (rf.h: "a stack is started on it"), and the
 * stack takes and gives the radio around its own work with
 * nfcs_rf_claim_attached() and nfcs_rf_release(), so that the chip is in its
 * lowest-power state whenever the stack does not hold it. Any thread; does
 * not block or touch the chip.
 *
 * @param rf The radio's own handle.
 *
 * @retval 0        Attached.
 * @retval -EINVAL  @p rf is NULL.
 * @retval -EBUSY   @p rf is a session handle, a session on it is open, it is
 *                  claimed, or a stack is attached already.
 * @retval -ENOTSUP No @ref NFCS_RF_FEAT_DIRECT_CLAIM.
 * @retval -ENODEV  The provider's ready() says the chip is not ready.
 */
int nfcs_rf_attach(const struct nfcs_rf *rf);

/**
 * @brief nfcs_rf_claim() for the stack attached to @p rf.
 *
 * As nfcs_rf_claim() in every respect, except that it works only while a
 * stack is attached, and then returns @c -EBUSY where nfcs_rf_claim() would
 * succeed without one.
 *
 * @param rf The radio's own handle.
 *
 * @return The codes of nfcs_rf_claim().
 */
int nfcs_rf_claim_attached(const struct nfcs_rf *rf);

/**
 * @brief End what nfcs_rf_attach() began.
 *
 * Thread only. Does not touch the chip, except through the provider's
 * detach(), which may block for the chip's suspend. The stack releases the
 * radio first.
 *
 * @param rf The radio's own handle.
 *
 * @retval 0          Detached; nfcs_rf_claim() works again.
 * @retval -EIO       Detached, but the provider's detach() failed (the cause is
 *                    in the debug log); nfcs_rf_claim() works again.
 * @retval -EINVAL    @p rf is NULL or a session handle.
 * @retval -EALREADY  No stack is attached.
 * @retval -EBUSY     The radio is claimed.
 */
int nfcs_rf_detach(const struct nfcs_rf *rf);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_RF_PROVIDER_H_ */
