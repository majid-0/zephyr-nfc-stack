/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 6.3.2.1 (Short Frame length), 6.3.3 (Standard
 *          Frame), 6.3.4.2 (Bit Oriented SDD Frame, part 1 length), 6.6.3 (Table 10, NFCID1
 *          size and bit frame SDD in SENS_RES), 6.7.2 (Table 16, cascade tag), 6.8.2 (Table 20,
 *          cascade bit), 7.6.2 (Table 28, the length of Protocol Info), 9.3.1.3, 9.3.2 and 9.3.3
 *          (NFC-V frames)
 */

/*
 * The dispatch layer of <nfc_stack/rf.h>. Every public call checks, in the
 * order rf.h states, what can be judged without the chip, keeps the record
 * of the radio's state in struct nfcs_rf_state, and only then calls the
 * provider (rf_provider.h). No chip code here; nothing is allocated.
 *
 * Concurrency. Only the owner thread changes the record, except for four
 * bits: the claim bit, which nfcs_rf_claim() takes with an atomic
 * compare-and-swap from any thread, the abort bit, which nfcs_rf_abort() sets
 * from any thread or interrupt, the open bit of a session, which the
 * stack's pump thread changes, and the in-call bit. Every bit is in one
 * atomic word; the other members are written by the owner only, except the
 * owner of a session and the link from a radio to its open session, which
 * the pump thread writes in nfcs_rf_session_open() and
 * nfcs_rf_session_close().
 *
 * The in-call bit is set, in one compare-and-swap that also requires the
 * claim bit, for the whole of every call the owner makes on a radio's own
 * handle, and by nfcs_rf_claim() together with the claim bit. A thread that
 * is not the owner may call nfcs_rf_release() or nfcs_rf_listen_stop() while
 * no call is in progress: it takes the in-call bit the same way, writes
 * itself as the owner (one aligned pointer) and then runs as the owner. The
 * former owner either holds the bit first, and the other thread gets
 * @c -EBUSY, or finds it taken or the owner changed once it holds it, and
 * gets @c -EBUSY. Release clears the claim and in-call bits together. The
 * capability queries,
 * nfcs_rf_abort() and nfcs_rf_abort_pending() may run in an interrupt and
 * therefore log nothing.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>

#include "rf_provider.h"

LOG_MODULE_REGISTER(nfcs_l1_rf, CONFIG_NFC_STACK_RF_LOG_LEVEL);

/* Bits of struct nfcs_rf_state.flags. */
enum rf_flag {
	/* Radio handle: a thread owns it. */
	RF_CLAIMED,
	/* A mode is set: role, tech, tx_rate and rx_rate hold it. */
	RF_MODE,
	/* Poll: the field is on. */
	RF_FIELD,
	/* Listen: an identity is presented. */
	RF_LISTENING,
	/* Listen: started with NFCS_RF_CALLER_PARITY. */
	RF_LISTEN_PARITY,
	/* Listen: the frame of the last NFCS_RF_LISTEN_DATA waits for an answer. */
	RF_DATA_PENDING,
	/* nfcs_rf_abort() was called and is not cleared. */
	RF_ABORT,
	/* Session handle: open. Radio handle: a session on it is open. */
	RF_SESSION_OPEN,
	/*
	 * Radio handle: a call of the owner is in progress, or another thread is
	 * taking the claim in nfcs_rf_release() or nfcs_rf_listen_stop(). Set
	 * only while RF_CLAIMED is set.
	 */
	RF_IN_CALL,
	/*
	 * Radio handle: a stack has attached to the radio (nfcs_rf_attach()):
	 * nfcs_rf_claim() is refused, nfcs_rf_claim_attached() is the stack's
	 * own way in.
	 */
	RF_ATTACHED,
};

/* Number of features in enum nfcs_rf_feature. */
#define RF_FEATURE_COUNT ((uint32_t)NFCS_RF_FEAT_LISTEN_AUTO_SLEEP + 1U)

/* Number of bit rates in enum nfcs_bitrate. */
#define RF_BITRATE_COUNT ((uint32_t)NFCS_BITRATE_V_26 + 1U)

/* Bits of one byte. */
#define RF_BYTE_BITS 8U

/* A Short Frame carries fewer than 8 data bits (Digital 2.3, 6.3.2.1). */
#define RF_SHORT_BITS_MAX 7U

/* Part 1 of a Bit Oriented SDD Frame: 16 to 48 data bits (Digital 2.3, 6.3.4.2). */
#define RF_SDD_BITS_MIN 16U
#define RF_SDD_BITS_MAX 48U

/* SENS_RES byte 1, b8-b7: NFCID1 size (Digital 2.3, 6.6.3, Table 10). */
#define RF_SENS_RES_SIZE_MASK   0xC0U
#define RF_SENS_RES_SIZE_SINGLE 0x00U
#define RF_SENS_RES_SIZE_DOUBLE 0x40U
#define RF_SENS_RES_SIZE_TRIPLE 0x80U

/* NFCID1 sizes, in bytes: single, double, triple (Digital 2.3, 6.6.3, Table 10). */
#define RF_NFCID1_SINGLE 4U
#define RF_NFCID1_DOUBLE 7U
#define RF_NFCID1_TRIPLE 10U

/* SENS_RES byte 1, b5-b1: bit frame SDD (Digital 2.3, 6.6.3, Table 10). */
#define RF_SENS_RES_SDD_MASK 0x1FU

/* The cascade tag CT (Digital 2.3, 6.7.2, Table 16 and 6.7.2.9). */
#define RF_CASCADE_TAG 0x88U

/*
 * The first byte of the last cascade level, which must not be CT: nfcid10 of a
 * single-size NFCID1 and nfcid13 of a double-size one (Digital 2.3, 6.7.2.5).
 */
#define RF_NFCID1_SINGLE_CL1 0U
#define RF_NFCID1_DOUBLE_CL2 3U

/* SEL_RES b3: cascade bit, 1b = NFCID1 not complete (Digital 2.3, 6.8.2, Table 20). */
#define RF_SEL_RES_CASCADE 0x04U

/* Protocol Info of SENSB_RES: 3 bytes, or 4 with the extended byte (Digital 2.3, 7.6.2, Table 28).
 */
#define RF_PI_LEN     3U
#define RF_PI_LEN_EXT 4U

/* The frame options of which a frame carries at most one. */
#define RF_FRAME_KINDS                                                                             \
	(NFCS_RF_SHORT_FRAME | NFCS_RF_SDD_FRAME | NFCS_RF_CALLER_PARITY | NFCS_RF_SPECIAL_FRAME | \
	 NFCS_RF_ISOLATED_EOF)

/* The frame options that ask the radio for an EoD. */
#define RF_FRAME_CRC (NFCS_RF_TX_CRC | NFCS_RF_RX_CRC)

/* The tiers that carry frames through this interface. */
#define RF_FRAME_TIERS (NFCS_TIER_RF | NFCS_TIER_FRAME)

/* The options of nfcs_rf_listen_send() that move the listener after the answer. */
#define RF_THEN_OPTIONS (NFCS_RF_THEN_SLEEP | NFCS_RF_THEN_IDLE)

static bool flag_test(const struct nfcs_rf *rf, enum rf_flag bit)
{
	return atomic_test_bit(&rf->state->flags, (int)bit);
}

static void flag_set(const struct nfcs_rf *rf, enum rf_flag bit)
{
	atomic_set_bit(&rf->state->flags, (int)bit);
}

static void flag_clear(const struct nfcs_rf *rf, enum rf_flag bit)
{
	atomic_clear_bit(&rf->state->flags, (int)bit);
}

/* The record after nfcs_rf_claim(), nfcs_rf_reset() and nfcs_rf_chip_reset(). */
static void record_as_claimed(const struct nfcs_rf *rf)
{
	flag_clear(rf, RF_MODE);
	flag_clear(rf, RF_FIELD);
	flag_clear(rf, RF_LISTENING);
	flag_clear(rf, RF_LISTEN_PARITY);
	flag_clear(rf, RF_DATA_PENDING);
}

/* The record of a stopped listener. */
static void record_not_listening(const struct nfcs_rf *rf)
{
	flag_clear(rf, RF_LISTENING);
	flag_clear(rf, RF_LISTEN_PARITY);
	flag_clear(rf, RF_DATA_PENDING);
}

static bool tech_valid(enum nfcs_tech tech)
{
	return (uint32_t)tech < (uint32_t)NFCS_TECH_COUNT;
}

static bool role_valid(enum nfcs_rf_role role)
{
	return (uint32_t)role < (uint32_t)NFCS_RF_ROLE_COUNT;
}

static bool feature(const struct nfcs_rf *rf, enum nfcs_rf_feature feat)
{
	return (rf->caps->features & BIT((uint32_t)feat)) != 0U;
}

/*
 * The checks of a call on a radio's own handle up to the owner thread: a
 * session handle, an open session on the radio, a NULL operation, the owner.
 * @p rf is not NULL.
 */
static int check_handle(const struct nfcs_rf *rf, bool has_op, const char *call)
{
	if (rf->session) {
		LOG_DBG("%s: not allowed on a session handle", call);
		return -EBUSY;
	}
	if (flag_test(rf, RF_SESSION_OPEN)) {
		LOG_DBG("%s: a session on the radio is open", call);
		return -EBUSY;
	}
	if (!has_op) {
		LOG_DBG("%s: the radio has no such operation", call);
		return -ENOTSUP;
	}
	return 0;
}

/* The caller owns @p rf: a direct handle it claimed, or the pump of a session. */
static bool is_owner(const struct nfcs_rf *rf)
{
	if (k_is_in_isr()) {
		return false;
	}
	if (!flag_test(rf, rf->session ? RF_SESSION_OPEN : RF_CLAIMED)) {
		return false;
	}
	return rf->state->owner == k_current_get();
}

static int check_owner(const struct nfcs_rf *rf, const char *call)
{
	if (!is_owner(rf)) {
		LOG_DBG("%s: not the owner thread", call);
		return -EBUSY;
	}
	return 0;
}

static int check_abort(const struct nfcs_rf *rf, const char *call)
{
	if (flag_test(rf, RF_ABORT)) {
		LOG_DBG("%s: abort pending", call);
		return -ECANCELED;
	}
	return 0;
}

/* The in-call and claim bits as masks of the flags word, unsigned. */
#define RF_IN_CALL_MASK  BIT((uint32_t)RF_IN_CALL)
#define RF_CLAIMED_MASK  BIT((uint32_t)RF_CLAIMED)
#define RF_ATTACHED_MASK BIT((uint32_t)RF_ATTACHED)

/*
 * The flags word with @p set set and @p clear cleared. The bits are worked
 * on unsigned; every flag is a low bit, so the value converts back as is.
 */
static atomic_val_t flags_with(atomic_val_t word, unsigned long set, unsigned long clear)
{
	unsigned long bits = ((unsigned long)word | set) & ~clear;

	return (atomic_val_t)bits;
}

/* Whether @p bits of the flags word @p word are set. */
static bool flags_have(atomic_val_t word, unsigned long bits)
{
	return (((unsigned long)word) & bits) != 0UL;
}

/*
 * Sets the in-call bit of @p rf in one step, only while the radio is claimed
 * and no call is in progress. True when this call set it.
 */
static bool call_take(const struct nfcs_rf *rf)
{
	atomic_val_t old;

	do {
		old = atomic_get(&rf->state->flags);
		if (!flags_have(old, RF_CLAIMED_MASK) || flags_have(old, RF_IN_CALL_MASK)) {
			return false;
		}
	} while (!atomic_cas(&rf->state->flags, old, flags_with(old, RF_IN_CALL_MASK, 0UL)));
	return true;
}

/* Ends a claim: no owner, the claim and in-call bits cleared together. */
static void claim_end(const struct nfcs_rf *rf)
{
	atomic_val_t old;

	rf->state->owner = NULL;
	do {
		old = atomic_get(&rf->state->flags);
	} while (!atomic_cas(&rf->state->flags, old,
			     flags_with(old, 0UL, RF_CLAIMED_MASK | RF_IN_CALL_MASK)));
}

/*
 * The entry of a call on a radio's own handle: the owner marks its call as
 * in progress (*@p marked true). Any other caller, a session handle and a
 * NULL @p rf are left to the call's own checks (*@p marked false). -EBUSY when
 * the caller was the owner but another thread is taking or has taken the
 * claim (rf.h, Run context).
 */
static int call_begin(const struct nfcs_rf *rf, bool *marked, const char *call)
{
	*marked = false;
	if ((rf == NULL) || rf->session || !is_owner(rf)) {
		return 0;
	}
	if (!call_take(rf)) {
		LOG_DBG("%s: another thread is taking the claim", call);
		return -EBUSY;
	}
	if (rf->state->owner != k_current_get()) {
		flag_clear(rf, RF_IN_CALL);
		LOG_DBG("%s: another thread took the claim", call);
		return -EBUSY;
	}
	*marked = true;
	return 0;
}

/* The end of a call that call_begin() marked. */
static void call_end(const struct nfcs_rf *rf, bool marked)
{
	if (marked) {
		flag_clear(rf, RF_IN_CALL);
	}
}

/*
 * nfcs_rf_release() and nfcs_rf_listen_stop(), after the handle checks: take
 * the in-call bit, from the owner or, while no call is in progress, from any
 * other thread, which then becomes the owner (rf.h, Run context). On 0 the
 * caller is the owner and holds the in-call bit.
 */
static int claim_take_over(const struct nfcs_rf *rf, const char *call)
{
	const k_tid_t self = k_current_get();

	if (k_is_in_isr()) {
		LOG_DBG("%s: from an interrupt", call);
		return -EBUSY;
	}
	if (!call_take(rf)) {
		LOG_DBG("%s: not claimed, or a call on the radio is in progress", call);
		return -EBUSY;
	}
	if (rf->state->owner != self) {
		rf->state->owner = self;
		LOG_DBG("%s: claim taken from another thread", call);
	}
	return 0;
}

/* The common entry of an owner-only call on a radio's own handle. */
static int enter(const struct nfcs_rf *rf, bool has_op, const char *call)
{
	int ret = check_handle(rf, has_op, call);

	if (ret == 0) {
		ret = check_owner(rf, call);
	}
	return ret;
}

/* The mode set is @p role on @p tech. */
static bool mode_is(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech)
{
	return flag_test(rf, RF_MODE) && (rf->state->role == (uint8_t)role) &&
	       (rf->state->tech == (uint8_t)tech);
}

static bool mode_is_poll(const struct nfcs_rf *rf)
{
	return flag_test(rf, RF_MODE) && (rf->state->role == (uint8_t)NFCS_RF_ROLE_POLL);
}

static bool rates_106(const struct nfcs_rf *rf)
{
	return (rf->state->tx_rate == (uint8_t)NFCS_BITRATE_106) &&
	       (rf->state->rx_rate == (uint8_t)NFCS_BITRATE_106);
}

static bool any_tier(const struct nfcs_rf *rf, enum nfcs_rf_role role)
{
	for (uint32_t t = 0U; t < (uint32_t)NFCS_TECH_COUNT; t++) {
		if (rf->caps->tiers[role][t] != 0U) {
			return true;
		}
	}
	return false;
}

/* Bytes that @p bits occupy. */
static size_t bits_to_bytes(size_t bits)
{
	return (bits + (RF_BYTE_BITS - 1U)) / RF_BYTE_BITS;
}

/* Largest frame of @p tech with @p flags: with caller parity, its own limit (rf.h). */
static uint32_t frame_limit(const struct nfcs_rf_caps *caps, enum nfcs_tech tech, uint32_t flags)
{
	return ((flags & NFCS_RF_CALLER_PARITY) != 0U) ? caps->max_frame_caller_parity[tech]
						       : caps->max_frame[tech];
}

/* Whole bytes, at least one (Digital 2.3, 6.3.3 and 9.3.1.3). */
static bool whole_bytes(size_t bits)
{
	return (bits >= RF_BYTE_BITS) && ((bits % RF_BYTE_BITS) == 0U);
}

uint8_t nfcs_rf_tiers(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech)
{
	if ((rf == NULL) || !role_valid(role) || !tech_valid(tech)) {
		return 0U;
	}
	return rf->caps->tiers[role][tech];
}

bool nfcs_rf_has(const struct nfcs_rf *rf, enum nfcs_rf_feature feature_id)
{
	if ((rf == NULL) || ((uint32_t)feature_id >= RF_FEATURE_COUNT)) {
		return false;
	}
	return feature(rf, feature_id);
}

uint32_t nfcs_rf_limit(const struct nfcs_rf *rf, enum nfcs_rf_limit limit, enum nfcs_tech tech)
{
	const struct nfcs_rf_caps *caps;
	bool per_tech;
	uint32_t value;

	if (rf == NULL) {
		return 0U;
	}
	caps = rf->caps;

	switch (limit) {
	case NFCS_RF_LIMIT_NFCID1_MAX:
		return caps->nfcid1_max;
	case NFCS_RF_LIMIT_TRANSPORT_MS:
		return caps->transport_ms;
	case NFCS_RF_LIMIT_FWT_FC_MAX:
		return caps->fwt_fc_max;
	case NFCS_RF_LIMIT_MAX_FRAME:
	case NFCS_RF_LIMIT_REPLY_US:
	case NFCS_RF_LIMIT_POLL_BITRATES:
	case NFCS_RF_LIMIT_LISTEN_BITRATES:
	case NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY:
		per_tech = true;
		break;
	default:
		per_tech = false;
		break;
	}

	if (!per_tech || !tech_valid(tech)) {
		return 0U;
	}

	switch (limit) {
	case NFCS_RF_LIMIT_MAX_FRAME:
		value = caps->max_frame[tech];
		break;
	case NFCS_RF_LIMIT_REPLY_US:
		value = caps->reply_us[tech];
		break;
	case NFCS_RF_LIMIT_POLL_BITRATES:
		value = caps->bitrates[NFCS_RF_ROLE_POLL][tech];
		break;
	case NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY:
		value = caps->max_frame_caller_parity[tech];
		break;
	default:
		value = caps->bitrates[NFCS_RF_ROLE_LISTEN][tech];
		break;
	}
	return value;
}

/*
 * Sets the claim and in-call bits together, only when the radio is not
 * claimed and is attached exactly when @p attached says.
 */
static bool claim_take(const struct nfcs_rf *rf, bool attached)
{
	atomic_val_t old;

	do {
		old = atomic_get(&rf->state->flags);
		if (flags_have(old, RF_CLAIMED_MASK) ||
		    (flags_have(old, RF_ATTACHED_MASK) != attached)) {
			return false;
		}
	} while (!atomic_cas(&rf->state->flags, old,
			     flags_with(old, RF_CLAIMED_MASK | RF_IN_CALL_MASK, 0UL)));
	return true;
}

/* nfcs_rf_claim() and nfcs_rf_claim_attached(). */
static int claim_call(const struct nfcs_rf *rf, bool attached, const char *call)
{
	int ret;

	if (rf == NULL) {
		LOG_DBG("%s: no radio", call);
		return -EINVAL;
	}
	ret = check_handle(rf, rf->api->claim != NULL, call);
	if (ret != 0) {
		return ret;
	}
	if (k_is_in_isr()) {
		LOG_DBG("%s: from an interrupt", call);
		return -EBUSY;
	}
	if (!claim_take(rf, attached)) {
		LOG_DBG("%s: owned already, or %s", call,
			attached ? "no stack attached" : "a stack is attached");
		return -EBUSY;
	}

	flag_clear(rf, RF_ABORT);
	record_as_claimed(rf);
	rf->state->owner = k_current_get();

	ret = rf->api->claim(rf);
	if (ret != 0) {
		LOG_DBG("%s: provider %d, not claimed", call, ret);
		claim_end(rf);
		return ret;
	}
	flag_clear(rf, RF_IN_CALL);
	LOG_DBG("claimed%s", attached ? " by the attached stack" : "");
	return 0;
}

int nfcs_rf_claim(const struct nfcs_rf *rf)
{
	return claim_call(rf, false, "claim");
}

int nfcs_rf_claim_attached(const struct nfcs_rf *rf)
{
	return claim_call(rf, true, "claim_attached");
}

int nfcs_rf_attach(const struct nfcs_rf *rf)
{
	atomic_val_t old;
	int ret;

	if (rf == NULL) {
		LOG_DBG("attach: no radio");
		return -EINVAL;
	}
	ret = check_handle(rf, rf->api->claim != NULL, "attach");
	if (ret != 0) {
		return ret;
	}
	if ((rf->api->ready != NULL) && !rf->api->ready(rf)) {
		LOG_DBG("attach: the chip is not ready");
		return -ENODEV;
	}
	do {
		old = atomic_get(&rf->state->flags);
		if (flags_have(old, RF_CLAIMED_MASK | RF_ATTACHED_MASK)) {
			LOG_DBG("attach: claimed, or a stack is attached");
			return -EBUSY;
		}
	} while (!atomic_cas(&rf->state->flags, old, flags_with(old, RF_ATTACHED_MASK, 0UL)));
	LOG_DBG("attached");
	return 0;
}

int nfcs_rf_detach(const struct nfcs_rf *rf)
{
	atomic_val_t old;

	if ((rf == NULL) || rf->session) {
		LOG_DBG("detach: no radio, or a session handle");
		return -EINVAL;
	}
	do {
		old = atomic_get(&rf->state->flags);
		if (!flags_have(old, RF_ATTACHED_MASK)) {
			LOG_DBG("detach: no stack attached");
			return -EALREADY;
		}
		if (flags_have(old, RF_CLAIMED_MASK)) {
			LOG_DBG("detach: claimed; release first");
			return -EBUSY;
		}
	} while (!atomic_cas(&rf->state->flags, old, flags_with(old, 0UL, RF_ATTACHED_MASK)));
	LOG_DBG("detached");
	if ((rf->api->detach != NULL) && (rf->api->detach(rf) != 0)) {
		LOG_DBG("detach: the provider's clean-up failed");
		return -EIO;
	}
	return 0;
}

int nfcs_rf_release(const struct nfcs_rf *rf)
{
	int ret;

	if (rf == NULL) {
		LOG_DBG("release: no radio");
		return -EINVAL;
	}
	ret = check_handle(rf, rf->api->release != NULL, "release");
	if (ret != 0) {
		return ret;
	}
	if (!flag_test(rf, RF_CLAIMED)) {
		LOG_DBG("release: nobody owns it");
		return -EALREADY;
	}
	ret = claim_take_over(rf, "release");
	if (ret != 0) {
		return ret;
	}

	flag_clear(rf, RF_ABORT);
	ret = rf->api->release(rf);
	if (ret != 0) {
		LOG_DBG("release: provider %d, released all the same", ret);
	}
	/*
	 * A claim of no attached stack (a direct claim, or a card-emulation session) ends here:
	 * the provider's clean-up of a detach runs too, so that a suspend the release delayed is
	 * done when the call returns. An attached stack's claim ends between two polls; its
	 * detach does that at the stop.
	 */
	if (!flag_test(rf, RF_ATTACHED) && (rf->api->detach != NULL) &&
	    (rf->api->detach(rf) != 0)) {
		LOG_DBG("release: the provider's clean-up failed");
		ret = -EIO;
	}
	record_as_claimed(rf);
	claim_end(rf);
	LOG_DBG("released");
	return ret;
}

static int set_mode_call(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
			 enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate)
{
	uint8_t rates;
	bool pending;
	bool same;
	int ret;

	if (rf == NULL) {
		LOG_DBG("set_mode: no radio");
		return -EINVAL;
	}
	ret = enter(rf, rf->api->set_mode != NULL, "set_mode");
	if (ret != 0) {
		return ret;
	}
	if (!role_valid(role) || !tech_valid(tech) || ((uint32_t)tx_rate >= RF_BITRATE_COUNT) ||
	    ((uint32_t)rx_rate >= RF_BITRATE_COUNT)) {
		LOG_DBG("set_mode: unknown role %d, tech %d or rate %d/%d", (int)role, (int)tech,
			(int)tx_rate, (int)rx_rate);
		return -EINVAL;
	}
	if ((rf->caps->tiers[role][tech] & RF_FRAME_TIERS) == 0U) {
		LOG_DBG("set_mode: no frame tier for role %d tech %d", (int)role, (int)tech);
		return -ENOTSUP;
	}
	rates = rf->caps->bitrates[role][tech];
	if (((rates & BIT((uint32_t)tx_rate)) == 0U) || ((rates & BIT((uint32_t)rx_rate)) == 0U)) {
		LOG_DBG("set_mode: rate %d/%d outside mask 0x%02x", (int)tx_rate, (int)rx_rate,
			rates);
		return -ENOTSUP;
	}
	same = mode_is(rf, role, tech);
	if (same && flag_test(rf, RF_LISTEN_PARITY) &&
	    ((tx_rate != NFCS_BITRATE_106) || (rx_rate != NFCS_BITRATE_106))) {
		LOG_DBG("set_mode: caller parity listener needs 106 kbit/s");
		return -ENOTSUP;
	}

	/* Cleared for the provider, set again unless set_mode succeeds. */
	pending = atomic_test_and_clear_bit(&rf->state->flags, RF_ABORT);
	if (pending) {
		LOG_DBG("set_mode: abort cleared for the call");
	}
	ret = rf->api->set_mode(rf, role, tech, tx_rate, rx_rate);
	if ((ret != 0) && pending) {
		flag_set(rf, RF_ABORT);
	}
	if (ret == -ENOTSUP) {
		LOG_DBG("set_mode: provider -ENOTSUP, mode as before");
		return ret;
	}
	if (ret != 0) {
		LOG_DBG("set_mode: provider %d, no mode set", ret);
		record_as_claimed(rf);
		return ret;
	}
	if (!same) {
		record_as_claimed(rf);
	}
	rf->state->role = (uint8_t)role;
	rf->state->tech = (uint8_t)tech;
	rf->state->tx_rate = (uint8_t)tx_rate;
	rf->state->rx_rate = (uint8_t)rx_rate;
	flag_set(rf, RF_MODE);
	LOG_DBG("mode: role %d tech %d rates %d/%d%s", (int)role, (int)tech, (int)tx_rate,
		(int)rx_rate, same ? ", field and listener kept" : "");
	return 0;
}

int nfcs_rf_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
		     enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate)
{
	bool marked;
	int ret = call_begin(rf, &marked, "set_mode");

	if (ret == 0) {
		ret = set_mode_call(rf, role, tech, tx_rate, rx_rate);
		call_end(rf, marked);
	}
	return ret;
}

static int reset_call(const struct nfcs_rf *rf)
{
	int ret;

	if (rf == NULL) {
		LOG_DBG("reset: no radio");
		return -EINVAL;
	}
	ret = enter(rf, rf->api->reset != NULL, "reset");
	if (ret != 0) {
		return ret;
	}

	if (flag_test(rf, RF_ABORT)) {
		LOG_DBG("reset: abort cleared");
	}
	flag_clear(rf, RF_ABORT);
	ret = rf->api->reset(rf);
	/* Not cut short by an abort: the end state on every return (rf.h). */
	record_as_claimed(rf);
	LOG_DBG("reset: %d", ret);
	return ret;
}

int nfcs_rf_reset(const struct nfcs_rf *rf)
{
	bool marked;
	int ret = call_begin(rf, &marked, "reset");

	if (ret == 0) {
		ret = reset_call(rf);
		call_end(rf, marked);
	}
	return ret;
}

static int chip_reset_call(const struct nfcs_rf *rf)
{
	int ret;

	if (rf == NULL) {
		LOG_DBG("chip_reset: no radio");
		return -EINVAL;
	}
	ret = enter(rf, rf->api->chip_reset != NULL, "chip_reset");
	if (ret == 0) {
		ret = check_abort(rf, "chip_reset");
	}
	if (ret != 0) {
		return ret;
	}

	ret = rf->api->chip_reset(rf);
	/* Not cut short by an abort: the end state on every return (rf.h). */
	record_as_claimed(rf);
	LOG_DBG("chip_reset: %d", ret);
	return ret;
}

int nfcs_rf_chip_reset(const struct nfcs_rf *rf)
{
	bool marked;
	int ret = call_begin(rf, &marked, "chip_reset");

	if (ret == 0) {
		ret = chip_reset_call(rf);
		call_end(rf, marked);
	}
	return ret;
}

static int field_call(const struct nfcs_rf *rf, bool on)
{
	int ret;

	if (rf == NULL) {
		LOG_DBG("field: no radio");
		return -EINVAL;
	}
	ret = enter(rf, rf->api->field != NULL, "field");
	if (ret != 0) {
		return ret;
	}
	if (!mode_is_poll(rf)) {
		LOG_DBG("field: no poll mode set");
		return -EBUSY;
	}
	ret = check_abort(rf, "field");
	if (ret != 0) {
		return ret;
	}
	if (flag_test(rf, RF_FIELD) == on) {
		return 0;
	}

	ret = rf->api->field(rf, on);
	if (ret != 0) {
		LOG_DBG("field %d: provider %d", on ? 1 : 0, ret);
		return ret;
	}
	if (on) {
		flag_set(rf, RF_FIELD);
	} else {
		flag_clear(rf, RF_FIELD);
	}
	LOG_DBG("field %s", on ? "on" : "off");
	return 0;
}

int nfcs_rf_field(const struct nfcs_rf *rf, bool on)
{
	bool marked;
	int ret = call_begin(rf, &marked, "field");

	if (ret == 0) {
		ret = field_call(rf, on);
		call_end(rf, marked);
	}
	return ret;
}

/*
 * The frame rules of struct nfcs_rf_frame that do not depend on the
 * technology (rf.h), for nfcs_rf_transceive().
 */
static int check_frame_format(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	const uint32_t flags = frame->flags;
	const uint32_t kind = flags & RF_FRAME_KINDS;
	const bool no_rx = (flags & NFCS_RF_NO_RX) != 0U;

	if (((flags & ~(uint32_t)NFCS_RF_FRAME_FLAGS_MASK) != 0U) ||
	    ((flags & RF_THEN_OPTIONS) != 0U)) {
		LOG_DBG("transceive: option 0x%08x unknown or for listen_send only", flags);
		return -EINVAL;
	}
	if ((kind & (kind - 1U)) != 0U) {
		LOG_DBG("transceive: options 0x%08x exclude each other", kind);
		return -EINVAL;
	}
	if ((kind != NFCS_RF_ISOLATED_EOF) && (frame->tx == NULL)) {
		LOG_DBG("transceive: no tx");
		return -EINVAL;
	}

	switch (kind) {
	case NFCS_RF_SHORT_FRAME:
		if ((frame->tx_bits == 0U) || (frame->tx_bits > RF_SHORT_BITS_MAX) ||
		    ((flags & RF_FRAME_CRC) != 0U)) {
			LOG_DBG("transceive: short frame of %zu bits, options 0x%08x",
				frame->tx_bits, flags);
			return -EINVAL;
		}
		break;
	case NFCS_RF_SDD_FRAME:
		if ((frame->tx_bits < RF_SDD_BITS_MIN) || (frame->tx_bits > RF_SDD_BITS_MAX) ||
		    ((flags & RF_FRAME_CRC) != 0U) || no_rx) {
			LOG_DBG("transceive: SDD frame of %zu bits, options 0x%08x", frame->tx_bits,
				flags);
			return -EINVAL;
		}
		break;
	case NFCS_RF_CALLER_PARITY:
		if (!whole_bytes(frame->tx_bits) || ((flags & RF_FRAME_CRC) != 0U) ||
		    (frame->tx_par == NULL) || (!no_rx && (frame->rx_par == NULL))) {
			LOG_DBG("transceive: caller parity frame of %zu bits, options 0x%08x",
				frame->tx_bits, flags);
			return -EINVAL;
		}
		break;
	case NFCS_RF_ISOLATED_EOF:
		if ((flags & NFCS_RF_TX_CRC) != 0U) {
			LOG_DBG("transceive: isolated EoF with TX_CRC");
			return -EINVAL;
		}
		break;
	case NFCS_RF_SPECIAL_FRAME:
		if (no_rx) {
			LOG_DBG("transceive: special frame with NO_RX");
			return -EINVAL;
		}
		if (!whole_bytes(frame->tx_bits)) {
			LOG_DBG("transceive: %zu bits, not whole bytes", frame->tx_bits);
			return -EINVAL;
		}
		break;
	default:
		if (!whole_bytes(frame->tx_bits)) {
			LOG_DBG("transceive: %zu bits, not whole bytes", frame->tx_bits);
			return -EINVAL;
		}
		break;
	}

	if (!no_rx) {
		if ((frame->rx == NULL) || (frame->rx_cap == 0U)) {
			LOG_DBG("transceive: no rx buffer");
			return -EINVAL;
		}
		if ((frame->fwt_fc == 0U) || (frame->fwt_fc > rf->caps->fwt_fc_max)) {
			LOG_DBG("transceive: fwt_fc %u outside 1 to %u", frame->fwt_fc,
				rf->caps->fwt_fc_max);
			return -EINVAL;
		}
	}
	return 0;
}

/* The checks of a frame against the mode set on a radio's own handle. */
static int check_frame_mode(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	const uint32_t flags = frame->flags;
	const uint32_t kind = flags & RF_FRAME_KINDS;
	const uint32_t a_only = NFCS_RF_SHORT_FRAME | NFCS_RF_SDD_FRAME | NFCS_RF_CALLER_PARITY;
	const uint32_t v_only = NFCS_RF_SPECIAL_FRAME | NFCS_RF_ISOLATED_EOF;
	const bool no_rx = (flags & NFCS_RF_NO_RX) != 0U;
	const enum nfcs_tech tech = (enum nfcs_tech)rf->state->tech;
	uint8_t tiers;

	if ((((kind & a_only) != 0U) && (tech != NFCS_TECH_A)) ||
	    (((kind & v_only) != 0U) && (tech != NFCS_TECH_V))) {
		LOG_DBG("transceive: option 0x%08x not for tech %d", kind, (int)tech);
		return -EINVAL;
	}
	tiers = rf->caps->tiers[NFCS_RF_ROLE_POLL][tech];
	if (((tiers & NFCS_TIER_RF) == 0U) && ((kind != 0U) || ((flags & NFCS_RF_TX_CRC) == 0U) ||
					       (!no_rx && ((flags & NFCS_RF_RX_CRC) == 0U)))) {
		LOG_DBG("transceive: options 0x%08x need the RF tier", flags);
		return -ENOTSUP;
	}
	if ((kind == NFCS_RF_CALLER_PARITY) &&
	    (!feature(rf, NFCS_RF_FEAT_POLL_CALLER_PARITY) || !rates_106(rf))) {
		LOG_DBG("transceive: caller parity not carried in this mode");
		return -ENOTSUP;
	}
	if (kind == NFCS_RF_SPECIAL_FRAME) {
		LOG_DBG("transceive: NFC-V option 0x%08x not carried", kind);
		return -ENOTSUP;
	}
	if (bits_to_bytes(frame->tx_bits) > frame_limit(rf->caps, tech, flags)) {
		LOG_DBG("transceive: %zu bits above %u bytes", frame->tx_bits,
			frame_limit(rf->caps, tech, flags));
		return -EMSGSIZE;
	}
	return 0;
}

void nfcs_rf_tap_set(const struct nfcs_rf *rf, nfcs_frame_tap tap, void *user)
{
	if ((rf == NULL) || (rf->state == NULL)) {
		return;
	}
	rf->state->tap = tap;
	rf->state->tap_user = user;
}

/* The frame tap of a transceive the provider was handed (rf_provider.h, nfcs_rf_tap_set()). */
static void tap_frame(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame, int ret)
{
	nfcs_frame_tap tap = rf->state->tap;
	bool eof = (frame->flags & NFCS_RF_ISOLATED_EOF) != 0U;

	if ((tap == NULL) ||
	    ((ret != 0) && (ret != -ETIMEDOUT) && (ret != -EBADMSG) && (ret != -EMSGSIZE))) {
		return;
	}
	tap(rf->state->tap_user, true, eof ? NULL : frame->tx, eof ? 0U : frame->tx_bits, 0U);
	if (((ret == 0) && (frame->rx_bits > 0U)) || (ret == -EBADMSG)) {
		tap(rf->state->tap_user, false, frame->rx, frame->rx_bits,
		    (ret == 0) ? 0U : frame->rx_status);
	}
}

static int transceive_call(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame)
{
	int ret;

	if ((rf == NULL) || (frame == NULL)) {
		LOG_DBG("transceive: no radio or frame");
		return -EINVAL;
	}

	if (rf->session) {
		if (rf->api->transceive == NULL) {
			LOG_DBG("transceive: the radio has no such operation");
			return -ENOTSUP;
		}
		/* A session that is not open has no owner (rf_provider.h). */
		ret = check_owner(rf, "transceive");
		if (ret == 0) {
			ret = check_frame_format(rf, frame);
		}
	} else {
		ret = enter(rf, rf->api->transceive != NULL, "transceive");
		if ((ret == 0) && (!mode_is_poll(rf) || !flag_test(rf, RF_FIELD))) {
			LOG_DBG("transceive: no poll mode or field off");
			ret = -EBUSY;
		}
		if (ret == 0) {
			ret = check_frame_format(rf, frame);
		}
		if (ret == 0) {
			ret = check_frame_mode(rf, frame);
		}
	}
	if (ret == 0) {
		ret = check_abort(rf, "transceive");
	}
	if (ret != 0) {
		return ret;
	}

	frame->rx_bits = 0U;
	frame->rx_status = 0U;
	frame->coll_bit = 0U;
	ret = rf->api->transceive(rf, frame);
	if (ret != 0) {
		LOG_DBG("transceive: provider %d, status 0x%x, %zu bits", ret, frame->rx_status,
			frame->rx_bits);
	}
	tap_frame(rf, frame, ret);
	return ret;
}

int nfcs_rf_transceive(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame)
{
	bool marked;
	int ret = call_begin(rf, &marked, "transceive");

	if (ret == 0) {
		ret = transceive_call(rf, frame);
		call_end(rf, marked);
	}
	return ret;
}

static int lpcd_wait_call(const struct nfcs_rf *rf, k_timeout_t timeout)
{
	int ret;

	if (rf == NULL) {
		LOG_DBG("lpcd_wait: no radio");
		return -EINVAL;
	}
	ret = enter(rf, rf->api->lpcd_wait != NULL, "lpcd_wait");
	if (ret != 0) {
		return ret;
	}
	if (!mode_is_poll(rf) || flag_test(rf, RF_FIELD)) {
		LOG_DBG("lpcd_wait: no poll mode or field on");
		return -EBUSY;
	}
	ret = check_abort(rf, "lpcd_wait");
	if (ret != 0) {
		return ret;
	}
	if (K_TIMEOUT_EQ(timeout, K_NO_WAIT)) {
		return -EAGAIN;
	}

	ret = rf->api->lpcd_wait(rf, timeout);
	if (ret != 0) {
		LOG_DBG("lpcd_wait: provider %d", ret);
	}
	return ret;
}

int nfcs_rf_lpcd_wait(const struct nfcs_rf *rf, k_timeout_t timeout)
{
	bool marked;
	int ret = call_begin(rf, &marked, "lpcd_wait");

	if (ret == 0) {
		ret = lpcd_wait_call(rf, timeout);
		call_end(rf, marked);
	}
	return ret;
}

/* The checks every listen start call shares, up to its arguments. */
static int listen_enter(const struct nfcs_rf *rf, bool has_op, enum nfcs_tech tech,
			const char *call)
{
	int ret = enter(rf, has_op, call);

	if (ret != 0) {
		return ret;
	}
	if (!mode_is(rf, NFCS_RF_ROLE_LISTEN, tech)) {
		LOG_DBG("%s: the mode set is not listen tech %d", call, (int)tech);
		return -EBUSY;
	}
	if (flag_test(rf, RF_LISTENING)) {
		LOG_DBG("%s: listening already", call);
		return -EALREADY;
	}
	return 0;
}

/* The record after a listen start call returned @p ret. */
static int listen_started(const struct nfcs_rf *rf, int ret, bool parity, const char *call)
{
	if (ret != 0) {
		LOG_DBG("%s: provider %d", call, ret);
		return ret;
	}
	flag_clear(rf, RF_DATA_PENDING);
	if (parity) {
		flag_set(rf, RF_LISTEN_PARITY);
	} else {
		flag_clear(rf, RF_LISTEN_PARITY);
	}
	flag_set(rf, RF_LISTENING);
	LOG_DBG("%s: listening", call);
	return 0;
}

/* SENS_RES byte 1 names the NFCID1 size @p len (Digital 2.3, 6.6.3, Table 10). */
static bool sens_res_size_matches(uint8_t sens_res1, uint8_t len)
{
	const uint8_t size = sens_res1 & RF_SENS_RES_SIZE_MASK;

	switch (len) {
	case RF_NFCID1_SINGLE:
		return size == RF_SENS_RES_SIZE_SINGLE;
	case RF_NFCID1_DOUBLE:
		return size == RF_SENS_RES_SIZE_DOUBLE;
	case RF_NFCID1_TRIPLE:
		return size == RF_SENS_RES_SIZE_TRIPLE;
	default:
		return false;
	}
}

/*
 * @p id leaves the radio's own collision resolution possible (rf.h, struct
 * nfcs_listen_a): at most one bit frame SDD bit, no CT where the last cascade
 * level starts with a byte of the NFCID1, no cascade bit in SEL_RES.
 */
static bool identity_resolvable(const struct nfcs_listen_a *id)
{
	const uint8_t sdd = id->sens_res[0] & RF_SENS_RES_SDD_MASK;

	if ((sdd & (sdd - 1U)) != 0U) {
		return false;
	}
	if ((id->nfcid1_len == RF_NFCID1_SINGLE) &&
	    (id->nfcid1[RF_NFCID1_SINGLE_CL1] == RF_CASCADE_TAG)) {
		return false;
	}
	if ((id->nfcid1_len == RF_NFCID1_DOUBLE) &&
	    (id->nfcid1[RF_NFCID1_DOUBLE_CL2] == RF_CASCADE_TAG)) {
		return false;
	}
	return (id->sel_res & RF_SEL_RES_CASCADE) == 0U;
}

static int listen_start_a_call(const struct nfcs_rf *rf, const struct nfcs_listen_a *id,
			       uint32_t flags)
{
	const bool parity = (flags & NFCS_RF_CALLER_PARITY) != 0U;
	int ret;

	if ((rf == NULL) || (id == NULL)) {
		LOG_DBG("listen_start_a: no radio or identity");
		return -EINVAL;
	}
	ret = listen_enter(rf, rf->api->listen_start_a != NULL, NFCS_TECH_A, "listen_start_a");
	if (ret != 0) {
		return ret;
	}
	if ((flags & ~(uint32_t)NFCS_RF_CALLER_PARITY) != 0U) {
		LOG_DBG("listen_start_a: unknown flags 0x%08x", flags);
		return -EINVAL;
	}
	if (!sens_res_size_matches(id->sens_res[0], id->nfcid1_len)) {
		LOG_DBG("listen_start_a: NFCID1 of %u bytes, SENS_RES 0x%02x", id->nfcid1_len,
			id->sens_res[0]);
		return -EINVAL;
	}
	if (!identity_resolvable(id)) {
		LOG_DBG("listen_start_a: SENS_RES 0x%02x, SEL_RES 0x%02x or CT breaks SDD",
			id->sens_res[0], id->sel_res);
		return -EINVAL;
	}
	if (!feature(rf, NFCS_RF_FEAT_LISTEN_AUTO_SDD)) {
		LOG_DBG("listen_start_a: the radio does not answer collision resolution");
		return -ENOTSUP;
	}
	if (id->nfcid1_len > rf->caps->nfcid1_max) {
		LOG_DBG("listen_start_a: NFCID1 of %u bytes above %u", id->nfcid1_len,
			rf->caps->nfcid1_max);
		return -ENOTSUP;
	}
	if (parity &&
	    (!feature(rf, NFCS_RF_FEAT_LISTEN_CALLER_PARITY) || !rates_106(rf) ||
	     ((rf->caps->tiers[NFCS_RF_ROLE_LISTEN][NFCS_TECH_A] & NFCS_TIER_RF) == 0U))) {
		LOG_DBG("listen_start_a: caller parity not carried in this mode");
		return -ENOTSUP;
	}
	ret = check_abort(rf, "listen_start_a");
	if (ret != 0) {
		return ret;
	}

	ret = rf->api->listen_start_a(rf, id, flags);
	return listen_started(rf, ret, parity, "listen_start_a");
}

int nfcs_rf_listen_start_a(const struct nfcs_rf *rf, const struct nfcs_listen_a *id, uint32_t flags)
{
	bool marked;
	int ret = call_begin(rf, &marked, "listen_start_a");

	if (ret == 0) {
		ret = listen_start_a_call(rf, id, flags);
		call_end(rf, marked);
	}
	return ret;
}

static int listen_start_b_call(const struct nfcs_rf *rf, const struct nfcs_listen_b *id)
{
	int ret;

	if ((rf == NULL) || (id == NULL)) {
		LOG_DBG("listen_start_b: no radio or identity");
		return -EINVAL;
	}
	/* The operation, the owner and the state before the arguments (rf.h, Checks). */
	ret = listen_enter(rf, rf->api->listen_start_b != NULL, NFCS_TECH_B, "listen_start_b");
	if (ret != 0) {
		return ret;
	}
	if ((id->protocol_info_len != 0U) && (id->protocol_info_len != RF_PI_LEN) &&
	    (id->protocol_info_len != RF_PI_LEN_EXT)) {
		/* Protocol Info is 3 bytes, or 4 with the extended byte. Digital 2.3 Table 28. */
		LOG_DBG("listen_start_b: Protocol Info of %u bytes", id->protocol_info_len);
		return -EINVAL;
	}
	ret = check_abort(rf, "listen_start_b");
	if (ret != 0) {
		return ret;
	}

	ret = rf->api->listen_start_b(rf, id);
	return listen_started(rf, ret, false, "listen_start_b");
}

int nfcs_rf_listen_start_b(const struct nfcs_rf *rf, const struct nfcs_listen_b *id)
{
	bool marked;
	int ret = call_begin(rf, &marked, "listen_start_b");

	if (ret == 0) {
		ret = listen_start_b_call(rf, id);
		call_end(rf, marked);
	}
	return ret;
}

static int listen_start_f_call(const struct nfcs_rf *rf, const struct nfcs_listen_f *id)
{
	int ret;

	if ((rf == NULL) || (id == NULL)) {
		LOG_DBG("listen_start_f: no radio or identity");
		return -EINVAL;
	}
	ret = listen_enter(rf, rf->api->listen_start_f != NULL, NFCS_TECH_F, "listen_start_f");
	if (ret == 0) {
		ret = check_abort(rf, "listen_start_f");
	}
	if (ret != 0) {
		return ret;
	}

	ret = rf->api->listen_start_f(rf, id);
	return listen_started(rf, ret, false, "listen_start_f");
}

int nfcs_rf_listen_start_f(const struct nfcs_rf *rf, const struct nfcs_listen_f *id)
{
	bool marked;
	int ret = call_begin(rf, &marked, "listen_start_f");

	if (ret == 0) {
		ret = listen_start_f_call(rf, id);
		call_end(rf, marked);
	}
	return ret;
}

static int listen_start_v_call(const struct nfcs_rf *rf, const struct nfcs_listen_v *id)
{
	int ret;

	if ((rf == NULL) || (id == NULL)) {
		LOG_DBG("listen_start_v: no radio or identity");
		return -EINVAL;
	}
	ret = listen_enter(rf, rf->api->listen_start_v != NULL, NFCS_TECH_V, "listen_start_v");
	if (ret == 0) {
		ret = check_abort(rf, "listen_start_v");
	}
	if (ret != 0) {
		return ret;
	}

	ret = rf->api->listen_start_v(rf, id);
	return listen_started(rf, ret, false, "listen_start_v");
}

int nfcs_rf_listen_start_v(const struct nfcs_rf *rf, const struct nfcs_listen_v *id)
{
	bool marked;
	int ret = call_begin(rf, &marked, "listen_start_v");

	if (ret == 0) {
		ret = listen_start_v_call(rf, id);
		call_end(rf, marked);
	}
	return ret;
}

/* The checks of a call that needs a listener, up to its arguments. */
static int listening_enter(const struct nfcs_rf *rf, bool has_op, bool needs_frame,
			   const char *call)
{
	int ret = enter(rf, has_op, call);

	if (ret != 0) {
		return ret;
	}
	if (!flag_test(rf, RF_LISTENING)) {
		LOG_DBG("%s: not listening", call);
		return -EBUSY;
	}
	if (needs_frame && !flag_test(rf, RF_DATA_PENDING)) {
		LOG_DBG("%s: no frame waits for an answer", call);
		return -EBUSY;
	}
	return 0;
}

static int listen_wait_call(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			    k_timeout_t timeout)
{
	int ret;

	if ((rf == NULL) || (evt == NULL)) {
		LOG_DBG("listen_wait: no radio or event");
		return -EINVAL;
	}
	ret = listening_enter(rf, rf->api->listen_wait != NULL, false, "listen_wait");
	if (ret != 0) {
		return ret;
	}
	if ((evt->rx == NULL) || (evt->rx_cap == 0U) ||
	    (flag_test(rf, RF_LISTEN_PARITY) && (evt->rx_par == NULL))) {
		LOG_DBG("listen_wait: no buffer");
		return -EINVAL;
	}
	ret = check_abort(rf, "listen_wait");
	if (ret != 0) {
		return ret;
	}

	if (flag_test(rf, RF_DATA_PENDING)) {
		ret = rf->api->listen_skip(rf, NFCS_RF_LISTEN_KEEP);
		if (ret != 0) {
			LOG_DBG("listen_wait: leaving the last frame: provider %d", ret);
			return ret;
		}
		flag_clear(rf, RF_DATA_PENDING);
	}

	evt->rx_bits = 0U;
	evt->field_present = false;
	evt->to_sleep = false;
	ret = rf->api->listen_wait(rf, evt, timeout);
	if (ret != 0) {
		LOG_DBG("listen_wait: provider %d", ret);
		return ret;
	}
	if (evt->type == NFCS_RF_LISTEN_DATA) {
		flag_set(rf, RF_DATA_PENDING);
	}
	LOG_DBG("listen event %d, %zu bits", (int)evt->type, evt->rx_bits);
	return 0;
}

int nfcs_rf_listen_wait(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			k_timeout_t timeout)
{
	bool marked;
	int ret = call_begin(rf, &marked, "listen_wait");

	if (ret == 0) {
		ret = listen_wait_call(rf, evt, timeout);
		call_end(rf, marked);
	}
	return ret;
}

/* The rules of an answer to nfcs_rf_listen_send() (rf.h). */
static int check_answer(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	const uint32_t then = frame->flags & RF_THEN_OPTIONS;
	const uint32_t flags = frame->flags & ~(uint32_t)RF_THEN_OPTIONS;
	const bool parity = flag_test(rf, RF_LISTEN_PARITY);
	const enum nfcs_tech tech = (enum nfcs_tech)rf->state->tech;
	const bool tech_ab = (tech == NFCS_TECH_A) || (tech == NFCS_TECH_B);
	bool ok;

	if ((then == RF_THEN_OPTIONS) || ((then == NFCS_RF_THEN_SLEEP) && !tech_ab)) {
		LOG_DBG("listen_send: options 0x%08x on tech %d", frame->flags, (int)tech);
		return -EINVAL;
	}
	if (frame->tx == NULL) {
		LOG_DBG("listen_send: no tx");
		return -EINVAL;
	}

	if (flags == NFCS_RF_SHORT_FRAME) {
		/* A frame of fewer than 8 bits, without a parity bit, in either case. */
		ok = (tech == NFCS_TECH_A) && (frame->tx_bits != 0U) &&
		     (frame->tx_bits <= RF_SHORT_BITS_MAX);
	} else if (parity) {
		ok = (flags == NFCS_RF_CALLER_PARITY) && whole_bytes(frame->tx_bits) &&
		     (frame->tx_par != NULL);
	} else {
		ok = ((flags & ~(uint32_t)NFCS_RF_TX_CRC) == 0U) && whole_bytes(frame->tx_bits);
	}
	if (!ok) {
		LOG_DBG("listen_send: %zu bits with options 0x%08x", frame->tx_bits, frame->flags);
		return -EINVAL;
	}
	return 0;
}

static int listen_send_call(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	const struct nfcs_rf_caps *caps;
	enum nfcs_tech tech;
	int ret;

	if ((rf == NULL) || (frame == NULL)) {
		LOG_DBG("listen_send: no radio or frame");
		return -EINVAL;
	}
	ret = listening_enter(rf, rf->api->listen_send != NULL, true, "listen_send");
	if (ret == 0) {
		ret = check_answer(rf, frame);
	}
	if (ret != 0) {
		return ret;
	}

	caps = rf->caps;
	tech = (enum nfcs_tech)rf->state->tech;
	if (((caps->tiers[NFCS_RF_ROLE_LISTEN][tech] & NFCS_TIER_RF) == 0U) &&
	    ((frame->flags & ~(uint32_t)RF_THEN_OPTIONS) != NFCS_RF_TX_CRC)) {
		LOG_DBG("listen_send: options 0x%08x need the RF tier", frame->flags);
		return -ENOTSUP;
	}
	if (bits_to_bytes(frame->tx_bits) > frame_limit(caps, tech, frame->flags)) {
		LOG_DBG("listen_send: %zu bits above %u bytes", frame->tx_bits,
			frame_limit(caps, tech, frame->flags));
		return -EMSGSIZE;
	}
	ret = check_abort(rf, "listen_send");
	if (ret != 0) {
		return ret;
	}

	ret = rf->api->listen_send(rf, frame);
	if ((ret == 0) || (ret == -ETIMEDOUT)) {
		flag_clear(rf, RF_DATA_PENDING);
	}
	if (ret != 0) {
		LOG_DBG("listen_send: provider %d", ret);
	}
	return ret;
}

int nfcs_rf_listen_send(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	bool marked;
	int ret = call_begin(rf, &marked, "listen_send");

	if (ret == 0) {
		ret = listen_send_call(rf, frame);
		call_end(rf, marked);
	}
	return ret;
}

static int listen_skip_call(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next)
{
	enum nfcs_tech tech;
	int ret;

	if (rf == NULL) {
		LOG_DBG("listen_skip: no radio");
		return -EINVAL;
	}
	ret = listening_enter(rf, rf->api->listen_skip != NULL, true, "listen_skip");
	if (ret != 0) {
		return ret;
	}
	tech = (enum nfcs_tech)rf->state->tech;
	if ((uint32_t)next > (uint32_t)NFCS_RF_LISTEN_GO_SLEEP) {
		LOG_DBG("listen_skip: unknown next %d", (int)next);
		return -EINVAL;
	}
	if ((next == NFCS_RF_LISTEN_GO_SLEEP) && (tech != NFCS_TECH_A) && (tech != NFCS_TECH_B)) {
		LOG_DBG("listen_skip: no sleep state on tech %d", (int)tech);
		return -EINVAL;
	}
	ret = check_abort(rf, "listen_skip");
	if (ret != 0) {
		return ret;
	}

	ret = rf->api->listen_skip(rf, next);
	if (ret != 0) {
		LOG_DBG("listen_skip: provider %d", ret);
		return ret;
	}
	flag_clear(rf, RF_DATA_PENDING);
	LOG_DBG("listen_skip: %d", (int)next);
	return 0;
}

int nfcs_rf_listen_skip(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next)
{
	bool marked;
	int ret = call_begin(rf, &marked, "listen_skip");

	if (ret == 0) {
		ret = listen_skip_call(rf, next);
		call_end(rf, marked);
	}
	return ret;
}

int nfcs_rf_listen_stop(const struct nfcs_rf *rf)
{
	int ret;

	if (rf == NULL) {
		LOG_DBG("listen_stop: no radio");
		return -EINVAL;
	}
	ret = check_handle(rf, rf->api->listen_stop != NULL, "listen_stop");
	if (ret == 0) {
		ret = claim_take_over(rf, "listen_stop");
	}
	if (ret != 0) {
		return ret;
	}
	if (!flag_test(rf, RF_LISTENING)) {
		LOG_DBG("listen_stop: not listening");
		flag_clear(rf, RF_IN_CALL);
		return -EALREADY;
	}

	ret = rf->api->listen_stop(rf);
	if ((ret == 0) || (ret == -EIO)) {
		record_not_listening(rf);
	}
	flag_clear(rf, RF_IN_CALL);
	LOG_DBG("listen_stop: %d", ret);
	return ret;
}

void nfcs_rf_abort(const struct nfcs_rf *rf)
{
	const struct nfcs_rf *session = NULL;

	if (rf == NULL) {
		return;
	}
	flag_set(rf, RF_ABORT);
	rf->api->abort(rf);

	/* On the radio's own handle, the open session is aborted too (rf.h). */
	if (!rf->session) {
		session = rf->state->session;
	}
	if (session != NULL) {
		flag_set(session, RF_ABORT);
		session->api->abort(session);
	}
}

bool nfcs_rf_abort_pending(const struct nfcs_rf *rf)
{
	if (rf == NULL) {
		return false;
	}
	return flag_test(rf, RF_ABORT);
}

/* @p op is non-NULL exactly when @p cap holds. */
static bool iff(const void *op, bool cap)
{
	return (op != NULL) == cap;
}

int nfcs_rf_provider_check(const struct nfcs_rf *rf)
{
	const struct nfcs_rf_api *api;
	const struct nfcs_rf_caps *caps;
	bool claim;
	bool listen;
	bool ok;

	if ((rf == NULL) || (rf->api == NULL) || (rf->caps == NULL) || (rf->state == NULL) ||
	    (rf->api->abort == NULL)) {
		return -EINVAL;
	}
	api = rf->api;
	caps = rf->caps;
	claim = api->claim != NULL;
	listen = any_tier(rf, NFCS_RF_ROLE_LISTEN);

	ok = iff(api->claim, (caps->features & BIT(NFCS_RF_FEAT_DIRECT_CLAIM)) != 0U) &&
	     iff(api->release, claim) && iff(api->set_mode, claim) && iff(api->reset, claim) &&
	     iff(api->chip_reset, claim) &&
	     iff(api->field, !rf->session && any_tier(rf, NFCS_RF_ROLE_POLL)) &&
	     iff(api->transceive, any_tier(rf, NFCS_RF_ROLE_POLL)) &&
	     iff(api->lpcd_wait, (caps->features & BIT(NFCS_RF_FEAT_LPCD)) != 0U) &&
	     iff(api->listen_start_a, caps->tiers[NFCS_RF_ROLE_LISTEN][NFCS_TECH_A] != 0U) &&
	     iff(api->listen_start_b, caps->tiers[NFCS_RF_ROLE_LISTEN][NFCS_TECH_B] != 0U) &&
	     iff(api->listen_start_f, caps->tiers[NFCS_RF_ROLE_LISTEN][NFCS_TECH_F] != 0U) &&
	     iff(api->listen_start_v, caps->tiers[NFCS_RF_ROLE_LISTEN][NFCS_TECH_V] != 0U) &&
	     iff(api->listen_wait, listen) && iff(api->listen_send, listen) &&
	     iff(api->listen_skip, listen) && iff(api->listen_stop, listen);

	/*
	 * On a session handle only transceive and abort may be set; with the
	 * rules above that leaves claim, LPCD and every listen tier unset.
	 */
	if (ok && rf->session) {
		ok = !claim && (api->lpcd_wait == NULL) && !listen;
	}
	/* ready() belongs with the claim: a radio a stack can attach to. */
	if (ok && (api->ready != NULL)) {
		ok = claim;
	}
	return ok ? 0 : -EPROTO;
}

int nfcs_rf_session_open(const struct nfcs_rf *session, k_tid_t pump)
{
	const struct nfcs_rf *radio;

	if ((session == NULL) || !session->session || (pump == NULL)) {
		LOG_DBG("session_open: not a session handle, or no pump");
		return -EINVAL;
	}
	if (flag_test(session, RF_SESSION_OPEN)) {
		LOG_DBG("session_open: open already");
		return -EALREADY;
	}
	radio = session->radio;
	if ((radio != NULL) && flag_test(radio, RF_SESSION_OPEN)) {
		LOG_DBG("session_open: another session on the radio is open");
		return -EBUSY;
	}

	/* Owner and abort first, the open bits last (rf_provider.h). */
	session->state->owner = pump;
	flag_clear(session, RF_ABORT);
	if (radio != NULL) {
		radio->state->session = session;
		flag_set(radio, RF_SESSION_OPEN);
	}
	flag_set(session, RF_SESSION_OPEN);
	LOG_DBG("session open");
	return 0;
}

int nfcs_rf_session_close(const struct nfcs_rf *session)
{
	const struct nfcs_rf *radio;

	if ((session == NULL) || !session->session) {
		LOG_DBG("session_close: not a session handle");
		return -EINVAL;
	}
	if (!atomic_test_and_clear_bit(&session->state->flags, RF_SESSION_OPEN)) {
		LOG_DBG("session_close: not open");
		return -EALREADY;
	}
	radio = session->radio;
	if (radio != NULL) {
		flag_clear(radio, RF_SESSION_OPEN);
		radio->state->session = NULL;
	}
	session->state->owner = NULL;
	LOG_DBG("session closed");
	return 0;
}
