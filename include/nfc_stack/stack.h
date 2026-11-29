/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 1.0, section 4.7.2 (identifier length); for the error
 *          table, NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2 (lock and
 *          reserved areas), 6.1 and 6.1.1 (mapping major version 1),
 *          and NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) section 5.1.1, Table 5
 *          (mapping major version 2), Table 4 (MLc), Tables 17 and 25 (offset 7FFFh);
 *          NFC Forum NDEF 1.0 (2006-07-24), only as include/nfc_stack/ndef.h states it;
 *          NFC Forum Text RTD 1.0 and URI RTD 1.0 (2006-07-24), only as
 *          include/nfc_stack/ndef_wkt.h states them; for the activation data, NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) sections 6.6.3 (SENS_RES, Table 9), 6.8.2
 *          (SEL_RES) and 14.6.2 (the RATS Response, Table 58, Reqs 14.6.2.4 to 14.6.2.6)
 *          and NFC Forum NCI 2.0 sections 7.1 (Table 68) and 8.3.2 (Table 95); for the vendor
 *          interface, NFC Forum NCI 2.0 Tables 133 and 134 (proprietary ranges)
 */

/**
 * @file
 * @brief Stack instance, discovery and events.
 *
 * Run context. The stack has no thread of its own. It runs in whichever
 * thread calls nfcs_process(); that thread is the pump, the thread that
 * called nfcs_start() (nfcs_start() records it). Every call of this header
 * and of rw.h comes from the pump thread, from another thread it returns
 * @c -EPERM, except nfcs_stop(), nfcs_last_fault() and the calls that are
 * legal while the stack is stopped: nfcs_start(), nfcs_set_event_cb() and
 * nfcs_set_frame_tap(). Those have no pump yet and may come from any
 * thread. No call may come from an interrupt: each returns @c -EPERM from one.
 * nfcs_stop() from the pump while it is inside the backend (in a
 * card-emulation handler or the frame tap) also returns @c -EPERM.
 *
 * Memory. A stack instance is one statically allocated object, defined with
 * NFCS_STACK_DT_DEFINE() or NFCS_STACK_DEFINE(). The stack allocates nothing
 * at run time. Buffers passed to it are owned by the caller and borrowed for
 * the duration of the call, unless a parameter says otherwise.
 *
 * Getting a stack. The application defines a stack once, at file scope, on
 * the devicetree node of its radio, and starts it:
 *
 * @code{.c}
 * NFCS_STACK_DT_DEFINE(reader, DT_NODELABEL(nfc));
 *
 * const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
 * int ret = nfcs_start(&reader, &cfg);
 * @endcode
 *
 * Here @c nfc is the label of an enabled node for which the build has a
 * backend (it polls) or a radio of rf.h (it emulates a card, ce.h), or both
 * (it does either, one per run). The README lists which nodes have which.
 *
 * Error codes. errors.h holds the table: one meaning for each code across
 * the stack, and what the caller does. The notes on a code that go beyond the
 * table (tag layers, the NDEF codec, vendor primitives) are in errors.h too;
 * each function says below which codes it returns and when. In every call the
 * checks run in one order: arguments (@c -EINVAL), calling context
 * (@c -EPERM), state (@c -EBUSY, @c -EALREADY, @c -ECANCELED), session
 * (@c -ENOTCONN).
 *
 * ISO-DEP targets. After an exchange with an ISO-DEP target has returned
 * @c -ETIMEDOUT, @c -EBADMSG or @c -EPROTO, directly or inside an NDEF call,
 * release it with nfcs_rw_release(): until it has been released and found
 * again, every exchange with it returns @c -EPROTO and sends nothing
 * (struct nfcs_xfer in xfer.h).
 *
 * After -EIO, per call:
 *
 * - nfcs_process() and every nfcs_rw_*() call: the stack is in FAULT, and
 *   only nfcs_stop() is legal. Every other call is refused with @c -EBUSY
 *   (the state does not allow it) and reaches no chip; nfcs_start() is
 *   refused with @c -EALREADY. Call nfcs_stop(), which drops any target,
 *   then nfcs_start(). This holds on the listen side (card emulation) too.
 *   nfcs_last_fault() says what showed the fault.
 * - nfcs_start(): the stack is not started. Call nfcs_start() again; there
 *   is nothing to stop.
 * - nfcs_stop(): the stack is stopped all the same, but the chip may not be
 *   idle: its field may still be on, or it may not have been put into its
 *   low-power state. The failed step is in nfcs_last_fault(), unless the
 *   run already holds a record (a stop after a fault): the first fault of
 *   a run is kept (errors.h). nfcs_start()
 *   may be called again; the next stop, and the end of the next poll that
 *   finds nothing, try again to bring the chip to idle.
 */

#ifndef NFC_STACK_STACK_H_
#define NFC_STACK_STACK_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include <nfc_stack/errors.h>
#include <nfc_stack/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_stack Stack instance, discovery and events
 * @ingroup nfc_stack
 * @brief Define a stack, start and stop discovery or card emulation, and take its events.
 * @{
 */

/** What to do with the target when it is released. Discovery resumes either way. */
enum nfcs_release {
	/**
	 * Put the target to sleep. It is not reported again while it stays in
	 * the field, also when other targets lie beside it. Once it has been
	 * absent for one complete poll and comes back, it is reported again.
	 * A complete poll is one in which the backend went on looking until no
	 * further target answered, and no target answered again after it was
	 * put to sleep; a target that stays on the antenna but
	 * answers nothing for the whole of such a poll (one too weakly coupled,
	 * for example) counts as absent. A target that shows a new identifier
	 * every time it is powered cannot be recognised and is reported again
	 * at once. A backend may bound how many released targets it
	 * remembers; past that bound the one released longest ago is
	 * forgotten and reported again, even while it stays in the field. A
	 * backend may also bound how many targets one poll looks at; while
	 * that many released targets stay in the field, a further target is
	 * not found.
	 */
	NFCS_RELEASE_SLEEP,
	/**
	 * Forget the target at once. If it is still in the field it is found
	 * and reported again.
	 */
	NFCS_RELEASE_DROP,
	/**
	 * Forget the target, as with @ref NFCS_RELEASE_DROP, and reset the
	 * operating field: it is switched off, nothing is sent to the target
	 * first, and it stays off for at least tFIELD_OFF, 5.1 ms (Activity
	 * 2.3 Req 7.1.1.1, Appendix C Table 26), before discovery resumes.
	 * Every card in the field then starts from power-off. The targets
	 * released earlier with @ref NFCS_RELEASE_SLEEP stay remembered: they
	 * are reported again only once they have missed one complete poll, as
	 * that value says. Discovery resumes as soon as the field may go on
	 * again, without waiting for the backend's poll period.
	 */
	NFCS_RELEASE_FIELD_RESET,
};

/**
 * Longest target identifier, in bytes: a triple-size NFCID1 (NFC Forum
 * Digital Protocol 1.0, section 4.7.2).
 */
#define NFCS_TARGET_ID_MAX 10U

/**
 * @brief An activated target.
 *
 * Owned by the stack. Valid from @ref NFCS_EVT_TARGET_FOUND until the target
 * is released or the stack is stopped.
 */
struct nfcs_target {
	/** Technology the target was found with. */
	enum nfcs_tech tech;
	/** Protocol the target was activated with. */
	enum nfcs_protocol protocol;
	/** Largest command, in bytes, for one exchange. */
	uint16_t max_xfer;
	/**
	 * Identifier the target was found with; for NFC-A its NFCID1, first
	 * byte first; for NFC-V its 8-byte UID in the order INVENTORY_RES
	 * carries it, least significant byte first and the E0h byte last
	 * (Digital 2.3 sections 9.5.2 and 9.6.2; ISO/IEC 15693-3:2019 clause
	 * 4.1). The printed form of a UID is the reverse. For NFC-F it is the 8-byte
	 * NFCID2, the IDm of the card, first byte first as SENSF_RES carries it
	 * (Digital 2.3 Tables 45 and 46).
	 */
	uint8_t id[NFCS_TARGET_ID_MAX];
	/** Number of bytes at @c id; 0 when the backend has none. Bytes of @c id after these are 0.
	 */
	uint8_t id_len;
};

/**
 * @brief NFC-A activation data of a target: what it answered to SENS_REQ
 * and SEL_REQ.
 *
 * With the protocol of the target, enough to tell a card family from
 * another. Read with nfcs_target_nfca().
 */
struct nfcs_nfca_params {
	/**
	 * SENS_RES, byte 1 (anticollision information) first, as on air.
	 * NFC Forum Digital Protocol 2.3 section 6.6.3, Table 9; on an NCI
	 * controller the SENS_RES Response of RF_INTF_ACTIVATED_NTF (NCI 2.0
	 * section 7.1, Table 68). On a backend that polls on the host it is
	 * the SENS_RES of the request that preceded the target's collision
	 * resolution; when other targets answered that request with other
	 * values, so that no valid SENS_RES was received, both bytes are 00h,
	 * which no Listener sends (Digital 2.3 Req 6.6.3.9).
	 */
	uint8_t sens_res[2];
	/**
	 * SEL_RES of the last cascade level. Digital 2.3 section 6.8.2; on an
	 * NCI controller the SEL_RES Response of Table 68.
	 */
	uint8_t sel_res;
};

/** Most bytes of a SENSB_RES from byte 2 on: NFCID0 to the extended byte. */
#define NFCS_NFCB_SENSB_RES_MAX 12

/** Most bytes of an ATTRIB Response kept. */
#define NFCS_NFCB_ATTRIB_RES_MAX 16

/**
 * @brief NFC-B activation data of a target: its SENSB_RES and, when ISO-DEP
 * was activated, its ATTRIB Response.
 *
 * With the protocol of the target, enough to tell a card family from another
 * (the application data and protocol info of the SENSB_RES). Read with
 * nfcs_target_nfcb(). The identifier of the target, its NFCID0 (PUPI), is
 * also in @c id of struct nfcs_target.
 */
struct nfcs_nfcb_params {
	/**
	 * SENSB_RES from byte 2 on, as on air: NFCID0, Application Data and
	 * Protocol Info, and the extended byte when the card sent it. NFC Forum
	 * Digital Protocol 2.3 section 7.6.2, Table 28; on an NCI controller the
	 * SENSB_RES Response of RF_INTF_ACTIVATED_NTF (NCI 2.0 section 7.1,
	 * Table 70). On a backend that polls on the host it is the answer the
	 * device gave when it was resolved.
	 */
	uint8_t sensb_res[NFCS_NFCB_SENSB_RES_MAX];
	/** Number of bytes at @c sensb_res: 11 or 12. 0 in a candidate of a backend that has none.
	 */
	uint8_t sensb_res_len;
	/**
	 * The ATTRIB Response, as on air. Digital 2.3 section 15.6.2, Table 73;
	 * on an NCI controller the activation parameter of NCI 2.0 Table 96.
	 * Empty (@c attrib_res_len 0) in a candidate and for a target that
	 * offers no ISO-DEP, to which no ATTRIB was sent. Of one longer than
	 * @ref NFCS_NFCB_ATTRIB_RES_MAX bytes the first
	 * @ref NFCS_NFCB_ATTRIB_RES_MAX are kept.
	 */
	uint8_t attrib_res[NFCS_NFCB_ATTRIB_RES_MAX];
	/** Number of bytes at @c attrib_res. */
	uint8_t attrib_res_len;
};

/**
 * Most bytes of a RATS Response from its format byte T0 on: a TL of at most
 * 20 (NFC Forum Digital Protocol 2.3 Req 14.6.2.6) less the TL byte.
 */
#define NFCS_ISO_DEP_ATS_MAX 19

/**
 * @brief ISO-DEP activation data of a target: its RATS Response (ATS).
 *
 * Read with nfcs_target_iso_dep().
 */
struct nfcs_iso_dep_params {
	/**
	 * The RATS Response from byte 2 on: T0, the interface bytes TA(1),
	 * TB(1) and TC(1) that T0 announces, then the historical bytes. The
	 * length byte TL is not included. Digital 2.3 section 14.6.2,
	 * Table 58; on an NCI controller the RATS Response of
	 * RF_INTF_ACTIVATED_NTF, which starts at the same byte (NCI 2.0
	 * section 8.3.2, Table 95). A Reader/Writer may accept a longer RATS
	 * Response than a Listener may send (Req 14.6.2.5); of one longer than
	 * @ref NFCS_ISO_DEP_ATS_MAX bytes from T0 on, the first
	 * @ref NFCS_ISO_DEP_ATS_MAX are kept.
	 */
	uint8_t ats[NFCS_ISO_DEP_ATS_MAX];
	/** Number of bytes at @c ats: TL - 1, at most @ref NFCS_ISO_DEP_ATS_MAX. */
	uint8_t ats_len;
};

/**
 * @brief Vendor interface of a target activated with @ref NFCS_PROTO_VENDOR.
 *
 * Read with nfcs_target_vendor(). The values are the controller's own, as
 * its driver header names them.
 */
struct nfcs_vendor_params {
	/**
	 * RF Protocol the controller reported the target with, from the range
	 * NFC Forum NCI 2.0 Table 133 leaves to proprietary use (80h to FEh).
	 */
	uint8_t protocol;
	/**
	 * RF Interface it was activated on, from the range NCI 2.0 Table 134
	 * leaves to proprietary use (80h to FEh).
	 */
	uint8_t intf;
};

/**
 * @brief A target a poll found, before it is activated.
 *
 * Read with nfcs_targets() after @ref NFCS_EVT_TARGETS_FOUND.
 */
struct nfcs_candidate {
	/** Technology the target answered on. */
	enum nfcs_tech tech;
	/** Its identifier, as @c id of struct nfcs_target says. */
	uint8_t id[NFCS_TARGET_ID_MAX];
	/** Number of bytes at @c id; 0 when the backend has none. */
	uint8_t id_len;
	/** SENS_RES and SEL_RES, as struct nfcs_nfca_params says; NFC-A only, else zero. */
	struct nfcs_nfca_params nfca;
	/** SENSB_RES, as struct nfcs_nfcb_params says; NFC-B only, else zero. */
	struct nfcs_nfcb_params nfcb;
	/**
	 * The protocols the target offers: a mask of BIT() of enum nfcs_protocol
	 * values. nfcs_select() takes one of them.
	 */
	uint8_t protocols;
};

/** Event kinds returned by nfcs_process(). */
enum nfcs_event_type {
	/** A target was activated; @c target is valid. */
	NFCS_EVT_TARGET_FOUND,
	/**
	 * Card emulation: the reader's field came or went; @c field_present
	 * says which. Only on a radio that reports it
	 * (@ref NFCS_RF_FEAT_FIELD_INFO of rf.h).
	 */
	NFCS_EVT_FIELD,
	/** Card emulation: a reader activated the emulated card (ce.h). */
	NFCS_EVT_CE_ACTIVATED,
	/**
	 * Card emulation: the card left the activated state, to the idle or
	 * the sleep state, or the field went away (ce.h).
	 */
	NFCS_EVT_CE_DEACTIVATED,
	/**
	 * Card emulation, Type 4 tag: a reader wrote NLEN of the NDEF file and
	 * left it above 0; the message buffer holds the new message (ce.h).
	 */
	NFCS_EVT_CE_NDEF_WRITTEN,
	/**
	 * A poll found one or more targets and the discovery is manual
	 * (@ref NFCS_DISCOVERY_SELECT_MANUAL); @c count says how many. Read them
	 * with nfcs_targets() and choose one with nfcs_select().
	 */
	NFCS_EVT_TARGETS_FOUND,
};

/** One event. */
struct nfcs_event {
	/** What happened. */
	enum nfcs_event_type type;
	/** The activated target; @ref NFCS_EVT_TARGET_FOUND only. */
	const struct nfcs_target *target;
	/** A field is present; @ref NFCS_EVT_FIELD only. */
	bool field_present;
	/** Number of candidates; @ref NFCS_EVT_TARGETS_FOUND only. */
	uint8_t count;
};

/**
 * @brief Listener of the events of a stack.
 *
 * Called with every event nfcs_process() returns, in the thread that called
 * nfcs_process() (the pump), once the stack has the event and just before
 * nfcs_process() returns it with 0. The stack has no thread of its own, so
 * this is the one place an event is seen; a session runner that pumps the
 * stack in a loop of its own dispatches from here. @p event is valid during
 * the call only; its @c target as the event says (struct nfcs_target). The
 * callback must not block and must call nothing on the stack.
 *
 * @param event The event.
 * @param user  The pointer given to nfcs_set_event_cb().
 */
typedef void (*nfcs_event_cb)(const struct nfcs_event *event, void *user);

/**
 * @brief One frame as it went out or came in, for a trace.
 *
 * Called in the pump thread, after the exchange of the frame and before the
 * call that made it returns; it must not block and must call nothing on the
 * stack. On a backend that polls on the host (the digital backend) it sees
 * every frame the backend hands to the radio, in order: those of detection,
 * collision resolution and activation, the commands of nfcs_rw_exchange()
 * and of the NDEF calls, and every frame a protocol has the backend send on
 * its own (a resend, an ISO-DEP block, a waiting-time extension, SLP_REQ,
 * S(DESELECT)); each as the radio carries it (rf.h, struct nfcs_rf_frame):
 * no parity bits, NFC-F with its LEN byte first, no EoD on a frame sent nor
 * on an answer the radio checks (NFCS_RF_RX_CRC), the EoD on an answer the
 * backend checks itself (a Type 2 answer keeps its CRC_A, Digital 2.3
 * section 6.4, since its 4-bit ACK has none). On an NCI
 * controller it sees what the host and the controller pass as frames: each
 * data message to the target and each answer (on the Frame RF Interface with
 * the Status octet taken off, NFC-F with LEN first; on the ISO-DEP RF
 * Interface one APDU), the SLP_REQ the host sends, and the SENSF_REQ and
 * each SENSF_RES of nfcs_rw_t3t_poll() (rw.h), LEN first, as the host would
 * have sent and received them; detection, collision resolution and
 * activation run inside the controller and are not seen.
 *
 * A sent frame comes with @p tx true and @p rx_status 0; @p bits counts its
 * data bits (7 for a SENS_REQ, 0 for an NFC-V Isolated EoF Frame, which has
 * no data and comes with @p data NULL). A frame that came in comes with
 * @p tx false, also one damaged on air: @p rx_status then holds the
 * NFCS_RF_RX_* bits of rf.h (on a controller RF_FRAME_CORRUPTED is
 * @ref NFCS_RF_RX_CRC_ERR), and @p bits what was received. No answer at
 * all, a timeout, gives no call; nor does a frame the radio or the
 * controller refused before it went out.
 *
 * @param user      The pointer given to nfcs_set_frame_tap().
 * @param tx        true for a frame sent.
 * @param data      The frame's bits, bit 0 of data[0] first on air.
 * @param bits      Number of bits at @p data.
 * @param rx_status 0, or for a damaged frame received its NFCS_RF_RX_* bits.
 */
typedef void (*nfcs_frame_tap)(void *user, bool tx, const uint8_t *data, size_t bits,
			       uint32_t rx_status);

struct nfcs_ce_profile;

/**
 * Discovery flag: do not activate a target on one's own. A poll that finds
 * targets reports @ref NFCS_EVT_TARGETS_FOUND, also for one target, and the
 * application chooses with nfcs_select(). Polling only.
 */
#define NFCS_DISCOVERY_SELECT_MANUAL BIT(0)

/** What to discover: either technologies to poll for, or one card to emulate. */
struct nfcs_discovery_cfg {
	/** Technologies to poll for; a mask of NFCS_TECH_BIT() values. */
	uint32_t poll_techs;
	/** Flags: @ref NFCS_DISCOVERY_SELECT_MANUAL, or 0. Must be 0 with @c listen. */
	uint32_t flags;
	/**
	 * A card to emulate instead (ce.h); NULL to poll. With it,
	 * @c poll_techs must be 0. Borrowed until nfcs_stop().
	 */
	const struct nfcs_ce_profile *listen;
};

struct nfcs_backend;
struct nfcs_rf;

/** @cond INTERNAL_HIDDEN */

/* Internal: core state. Written only by nfcs_state_set() (core/state.c). */
enum nfcs_state {
	/* Not started (zero: a defined stack starts here). */
	NFCS_STATE_STOPPED,
	/* Polling for targets. */
	NFCS_STATE_DISCOVERING,
	/* A poll found targets and the application chooses (manual discovery). */
	NFCS_STATE_CANDIDATES,
	/* One polled target is activated; exchanges are allowed. */
	NFCS_STATE_ACTIVE,
	/* A card is presented; no reader has activated it. */
	NFCS_STATE_LISTENING,
	/* A reader has activated the emulated card. */
	NFCS_STATE_CE_ACTIVE,
	/* The chip misbehaved (-EIO); only nfcs_stop() is legal. */
	NFCS_STATE_FAULT,
	/* nfcs_stop() is bringing the stack down. */
	NFCS_STATE_STOPPING,
	NFCS_STATE_COUNT,
};

#if defined(CONFIG_NFC_STACK_CE)
/* Internal: the card emulation state of a stack (ce.h). Written by the pump only. */
struct nfcs_stack_ce {
	const struct nfcs_ce_profile *profile;
	bool asleep;
	bool from_sleep;
	uint8_t rx[CONFIG_NFC_STACK_CE_FRAME_MAX];
	uint8_t tx[CONFIG_NFC_STACK_CE_FRAME_MAX];
	/* Parity bits of rx and tx for the raw kind: one per byte, laid out as in rf.h. */
	uint8_t rx_par[(CONFIG_NFC_STACK_CE_FRAME_MAX + 7) / 8];
	uint8_t tx_par[(CONFIG_NFC_STACK_CE_FRAME_MAX + 7) / 8];
	/* Where answer times are recorded (ce.h, nfcs_ce_latency_attach()); NULL for nowhere. */
	struct nfcs_ce_latency *latency;
};
#endif

/** @endcond */

/**
 * @brief One stack instance. Define with NFCS_STACK_DT_DEFINE() or NFCS_STACK_DEFINE().
 *
 * The fields are private to the stack.
 */
struct nfcs_stack {
	/** @cond INTERNAL_HIDDEN */
	const struct nfcs_backend *backend;
	const struct nfcs_rf *rf;
	struct k_sem *idle;
	atomic_t flags;
	atomic_t in_backend;
	enum nfcs_state state;
	/* The pump thread, recorded by nfcs_start(); read while the stack is started. */
	k_tid_t pump;
	/* The first fault since nfcs_start(); written under a lock (core/stack.c). */
	struct nfcs_fault fault;
	/* Candidates the last poll resolved, while the state is CANDIDATES. */
	uint8_t cand_count;
	struct nfcs_target target;
	struct nfcs_nfca_params nfca;
	struct nfcs_nfcb_params nfcb;
	struct nfcs_iso_dep_params iso_dep;
	struct nfcs_vendor_params vendor;
	nfcs_event_cb event_cb;
	void *event_user;
#if defined(CONFIG_NFC_STACK_CE)
	struct nfcs_stack_ce ce;
#endif
	/** @endcond */
};

/**
 * @brief Define a stack instance.
 *
 * @param _name    Name of the `struct nfcs_stack` variable.
 * @param _backend Pointer to the chip backend the stack runs on. It must
 *                 outlive the stack.
 */
#define NFCS_STACK_DEFINE(_name, _backend)                                                         \
	static K_SEM_DEFINE(_name##_idle, 0, 1);                                                   \
	extern struct nfcs_stack _name;                                                            \
	struct nfcs_stack _name = {                                                                \
		.backend = (_backend),                                                             \
		.idle = &_name##_idle,                                                             \
	}

/** @cond INTERNAL_HIDDEN */

/*
 * Internal: the name of the backend instance a backend defines for devicetree
 * node @p _node_id, for NFCS_STACK_DT_DEFINE() and the backends only. The
 * node's dependency ordinal makes it unique.
 */
#define NFCS_BACKEND_DT_NAME(_node_id) UTIL_CAT(nfcs_backend_dt_, DT_DEP_ORD(_node_id))

/*
 * Internal: the name of the object NFCS_STACK_DT_DEFINE() defines once per
 * node, so that a second use on the same node is a link error that names it.
 */
#define NFCS_STACK_DT_ONCE_NAME(_node_id)                                                          \
	UTIL_CAT(nfcs_stack_dt_define_used_twice_on_node_, DT_DEP_ORD(_node_id))

/*
 * Internal: a weak reference to @p _sym. When no file of the build defines
 * it, its address is NULL; that is how NFCS_STACK_DT_DEFINE() tells which
 * provider a node has.
 */
#define NFCS_STACK_DT_WEAK_EXTERN(_type, _sym) extern _type __weak _sym

/** @endcond */

/**
 * @brief Define a stack instance on the radio of a devicetree node.
 *
 * The node must be enabled (status "okay"); any other node is a build error
 * that names it. What the stack runs on is chosen at link time, by name,
 * without the macro knowing any chip: a backend defined for the node (the
 * one a backend registers as `nfcs_backend_dt_<N>`) when the build has one,
 * so the stack polls, and the node's radio of rf.h (`nfcs_rf_dt_<N>`,
 * NFCS_RF_DT_GET()) when the build has one, so the stack emulates a card
 * (ce.h). A stack with both emulates on the backend when it listens on any
 * technology, else on the radio (nfcs_start()); one with the radio only
 * cannot poll.
 * N is the node's dependency ordinal (DT_DEP_ORD()) in the build's
 * devicetree_generated.h. A node for which the build defines neither is not
 * a build error: nfcs_start() returns @c -ENODEV. Use it once per node, at
 * file scope.
 *
 * Only one stack may run on a node, since the stack is what keeps a second
 * thread out of it. So the macro also defines one object, not static, named
 * after the node's dependency ordinal. A second use on the same node, in the
 * same file or in another, fails to link with a multiple definition of
 * `nfcs_stack_dt_define_used_twice_on_node_<N>`. NFCS_STACK_DEFINE() has no
 * such check.
 *
 * @param _name    Name of the `struct nfcs_stack` variable.
 * @param _node_id Devicetree node identifier, for example
 *                 `DT_NODELABEL(nfc)`.
 */
#define NFCS_STACK_DT_DEFINE(_name, _node_id)                                                      \
	BUILD_ASSERT(DT_NODE_HAS_STATUS_OKAY(_node_id),                                            \
		     "NFCS_STACK_DT_DEFINE: node " DT_NODE_PATH(_node_id) " is not enabled");      \
	NFCS_STACK_DT_WEAK_EXTERN(const struct nfcs_backend, NFCS_BACKEND_DT_NAME(_node_id));      \
	NFCS_STACK_DT_WEAK_EXTERN(const struct nfcs_rf, NFCS_RF_DT_NAME(_node_id));                \
	extern const uint8_t NFCS_STACK_DT_ONCE_NAME(_node_id);                                    \
	const uint8_t NFCS_STACK_DT_ONCE_NAME(_node_id) = 0U;                                      \
	static K_SEM_DEFINE(_name##_idle, 0, 1);                                                   \
	extern struct nfcs_stack _name;                                                            \
	struct nfcs_stack _name = {                                                                \
		.backend = &NFCS_BACKEND_DT_NAME(_node_id),                                        \
		.rf = &NFCS_RF_DT_NAME(_node_id),                                                  \
		.idle = &_name##_idle,                                                             \
	}

/**
 * @brief Start discovery, or card emulation.
 *
 * Thread only; blocks for the chip. A run polls or emulates, not both. A
 * start that polls runs on the stack's backend. With @c listen of @p cfg set
 * the stack emulates that card (ce.h) on its backend when the backend listens
 * on any technology, otherwise on its radio, on a stack that has both as on
 * one with a radio only; nfcs_stop(), nfcs_process() and the reader calls
 * then follow the run. On a radio it claims the radio for the calling
 * thread, which becomes the pump, sets listen NFC-A at 106 kbit/s and
 * presents the profile's identity; on a backend whose controller answers
 * the reader itself it has the controller listen (ce.h, Controller), and the
 * calling thread is the pump. The arguments are checked in this order: NULL
 * pointers, a mask bit outside @ref NFCS_TECH_MASK, nothing asked for, a flag
 * that is unknown or given with @c listen (@c -EINVAL); both asked for (@c -ENOTSUP); an interrupt
 * (@c -EPERM); a started stack (@c -EALREADY); a stack with neither backend nor radio
 * (@c -ENODEV); then the role and the profile. A call that gets past the
 * check for a started stack records the calling thread as the pump and clears
 * the fault record of the earlier run (nfcs_last_fault()), unless it is then
 * refused with @c -EINVAL or @c -ENOTSUP, which keeps that record (errors.h).
 *
 * @param stack The stack.
 * @param cfg   What to discover. Read during the call only; its profile is
 *              borrowed until nfcs_stop().
 *
 * @retval 0          Discovery, or emulation, is running.
 * @retval -EINVAL    An argument is wrong, or @p cfg asks for nothing; or the
 *                    profile is malformed (ce.h).
 * @retval -ENOTSUP   The backend cannot poll for a technology @p cfg names;
 *                    @p cfg asks to poll and to emulate; it asks to emulate in
 *                    a build without CONFIG_NFC_STACK_CE, on a backend that
 *                    does not listen and has no radio beside it, a profile
 *                    other than an ISO-DEP card on a backend that listens, or
 *                    on a radio that cannot emulate the profile
 *                    (ce.h); or it asks to poll on a stack that runs on a
 *                    radio; or it asks for @ref NFCS_DISCOVERY_SELECT_MANUAL
 *                    on a backend that does not offer manual selection.
 * @retval -EPERM     Called from an interrupt.
 * @retval -EALREADY  The stack is already started, FAULT and a stop under way
 *                    included.
 * @retval -ECANCELED nfcs_stop() was called during the start.
 * @retval -EBUSY     Card emulation: another thread holds the radio.
 * @retval -EIO       The chip did not behave; the cause is in
 *                    nfcs_last_fault(). Or, on a radio, the release that a
 *                    stop left owed failed (nothing was started).
 * @retval -ENODEV    The device is not ready, or the build defines neither a
 *                    backend nor a radio for the stack's node.
 */
int nfcs_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg);

/**
 * @brief Stop the stack.
 *
 * May be called from any thread, not from an interrupt, and not from the
 * pump while it is inside the backend (a card-emulation handler, the frame
 * tap: the stop would wait for the pump to leave it). A call blocked in
 * nfcs_process() or in a reader/writer function returns @c -ECANCELED,
 * unless the backend ends the exchange under way with a result of its own
 * (such as @c -ENOTCONN for a target that is gone), which is returned
 * instead; an NDEF call then sends no further exchange. The
 * call returns once no thread is inside the chip backend and the chip is
 * idle. An active target is dropped.
 *
 * The wait has no time limit of its own: it lasts until the thread inside
 * the backend has left it. Each backend bounds that by its abort (its header
 * states how a blocked op ends), and a card-emulation handler or a frame tap
 * that does not return blocks the stop for as long; they must return.
 *
 * Card emulation: the radio's claim belongs to the pump thread (rf.h). A
 * pump blocked in nfcs_process() stops the listener and releases the radio
 * before it returns @c -ECANCELED; a stop from the pump does it in the
 * call; a stop from another thread while the pump is not inside the stack
 * takes the claim from the idle pump and does it itself (rf.h, Run
 * context). In each case the call returns once the listener is stopped and
 * the radio released, so the identity is no longer presented; the pump's
 * next nfcs_process() returns @c -EBUSY.
 *
 * @param stack The stack.
 *
 * @retval 0          The stack is stopped and the chip is idle.
 * @retval -EINVAL    @p stack is NULL.
 * @retval -EPERM     Called from an interrupt, or from the pump while it is
 *                    inside the backend. Nothing was done.
 * @retval -EALREADY  The stack is not started, or is already being stopped.
 * @retval -EIO       A clean-up step failed: the backend's stop, or the
 *                    release of the radio. The step and its cause are in
 *                    nfcs_last_fault(), unless the run already holds a
 *                    record: after a fault the first one is kept
 *                    (errors.h). The stack is stopped all the
 *                    same, but the chip may not be idle: its field may still
 *                    be on, or it may not be in its low-power state.
 *                    nfcs_start() may be called again; the next stop, and the
 *                    end of the next poll that finds nothing, try again to
 *                    bring the chip to idle ("After -EIO" at the top of this
 *                    file).
 */
int nfcs_stop(struct nfcs_stack *stack);

/**
 * @brief Run the stack until one event occurs.
 *
 * When several targets answer at once the stack activates the first one the
 * backend resolves. Which one that is depends on the targets' identifiers
 * and on how strongly each couples to the antenna, not on the order in which
 * they were placed; the others are reported by later polls. With
 * @ref NFCS_DISCOVERY_SELECT_MANUAL it activates none: it returns
 * @ref NFCS_EVT_TARGETS_FOUND and the state is CANDIDATES, where only
 * nfcs_targets(), nfcs_select() and nfcs_stop() are legal. A call of this
 * function in that state drops the candidates and polls again.
 *
 * Pump thread only, not an interrupt; it blocks. A poll that has started runs to its end, so the
 * call can return after @p timeout by up to the length of one poll. The
 * backend bounds that length, and its documentation states the bound (for
 * the digital backend: subsys/nfc_stack/backend/digital/digital_backend.h,
 * wait_event()).
 *
 * Card emulation (ce.h): the call waits for the reader, answers every frame
 * inside the call, and returns for @ref NFCS_EVT_FIELD,
 * @ref NFCS_EVT_CE_ACTIVATED, @ref NFCS_EVT_CE_DEACTIVATED and
 * @ref NFCS_EVT_CE_NDEF_WRITTEN only. It
 * returns after @p timeout by at most the radio's
 * @ref NFCS_RF_LIMIT_TRANSPORT_MS and the answer to a frame under way.
 *
 * @param stack   The stack.
 * @param event   Where to store the event.
 * @param timeout How long to wait. K_FOREVER is allowed; nfcs_stop() ends
 *                the wait. The call may return later by up to one poll
 *                (above).
 *
 * @retval 0           @p event holds one event.
 * @retval -EINVAL     An argument is wrong.
 * @retval -EPERM      Called from an interrupt, or from a thread other than
 *                     the pump.
 * @retval -EBUSY      The state does not allow the call: the stack is not
 *                     started, is in FAULT, or has a target that has not
 *                     been released; or, on a backend that polls through a
 *                     radio of rf.h, another user holds the radio. Nothing
 *                     was done.
 * @retval -EAGAIN     Nothing happened within @p timeout. State is unchanged.
 * @retval -ECANCELED  nfcs_stop() was called.
 * @retval -EIO        The chip did not behave; the stack is in FAULT and the
 *                     cause is in nfcs_last_fault(). Or, on a radio, the
 *                     release that a stop left owed failed.
 */
int nfcs_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout);

/**
 * @brief Copy out the candidates of @ref NFCS_EVT_TARGETS_FOUND.
 *
 * Pump thread only, not an interrupt; does not block. Legal in the state the
 * event leaves, until nfcs_select(), the next nfcs_process() or nfcs_stop().
 *
 * @param stack The stack.
 * @param out   Where to copy the candidates; the index of one is the index
 *              nfcs_select() takes.
 * @param cap   Number of candidates @p out holds; at least 1.
 * @param count Out: how many candidates there are, also when @p out is too small.
 *
 * @retval 0          All candidates are copied.
 * @retval -EINVAL    An argument is NULL, or @p cap is 0.
 * @retval -EPERM     Called from an interrupt, or from a thread other than the pump.
 * @retval -EBUSY     The stack is not holding candidates. Nothing was done.
 * @retval -EMSGSIZE  @p cap is below @p count; the first @p cap are copied.
 * @retval -ECANCELED nfcs_stop() was called.
 * @retval -EIO       The chip did not behave; the stack is in FAULT and the
 *                    cause is in nfcs_last_fault().
 */
int nfcs_targets(struct nfcs_stack *stack, struct nfcs_candidate *out, size_t cap, size_t *count);

/**
 * @brief Activate one of the candidates.
 *
 * Pump thread only, not an interrupt; it blocks for at most @p timeout, plus
 * the backend's own bound. On 0 the session is as after
 * @c NFCS_EVT_TARGET_FOUND: the state is ACTIVE and the exchanges of rw.h
 * are legal.
 *
 * @param stack    The stack.
 * @param index    Candidate to activate, below the count of the event.
 * @param protocol Protocol to activate it with; one the candidate offers.
 * @param timeout  How long to wait for the activation. K_FOREVER is allowed;
 *                 nfcs_stop() ends the wait.
 * @param target   Out: the activated target, valid as struct nfcs_target says.
 *
 * @retval 0          The target is active.
 * @retval -EINVAL    An argument is wrong, @p index is not a candidate, or the
 *                    backend refuses @p protocol for it. The candidates stay.
 * @retval -EPERM     Called from an interrupt, or from a thread other than the pump.
 * @retval -EBUSY     The stack is not holding candidates. Nothing was done.
 * @retval -ECANCELED nfcs_stop() was called.
 * @retval -ENOTCONN  The target left before it was active; discovery resumed.
 * @retval -ETIMEDOUT The activation did not finish within @p timeout; discovery resumed.
 * @retval -EIO       The chip did not behave; the stack is in FAULT and the
 *                    cause is in nfcs_last_fault().
 */
int nfcs_select(struct nfcs_stack *stack, uint8_t index, enum nfcs_protocol protocol,
		k_timeout_t timeout, const struct nfcs_target **target);

/**
 * @brief Set or clear the listener of the stack's events.
 *
 * Any thread, not an interrupt, while the stack is stopped. The listener
 * stays set across nfcs_stop() and nfcs_start() until it is set again.
 *
 * @param stack The stack.
 * @param cb    The listener (nfcs_event_cb), or NULL for none.
 * @param user  Passed to @p cb.
 *
 * @retval 0       Set.
 * @retval -EINVAL @p stack is NULL.
 * @retval -EPERM  Called from an interrupt.
 * @retval -EBUSY  The stack is started.
 */
int nfcs_set_event_cb(struct nfcs_stack *stack, nfcs_event_cb cb, void *user);

/**
 * @brief Set or clear the frame tap of the stack.
 *
 * Any thread, not an interrupt, while the stack is stopped. The tap stays
 * set across nfcs_stop() and nfcs_start() until it is set again; it sees
 * the frames of polling sessions only (nfcs_frame_tap), not those of card
 * emulation.
 *
 * @param stack The stack.
 * @param tap   The tap, or NULL for none.
 * @param user  Passed to @p tap.
 *
 * @retval 0        Set.
 * @retval -EINVAL  @p stack is NULL.
 * @retval -EPERM   Called from an interrupt.
 * @retval -EBUSY   The stack is started.
 * @retval -ENOTSUP The stack runs on no backend, or on one that has no tap
 *                  (clearing it is 0 all the same).
 */
int nfcs_set_frame_tap(struct nfcs_stack *stack, nfcs_frame_tap tap, void *user);

/**
 * @brief The NFC-A activation data of an activated target.
 *
 * Read only; the data is the stack's, filled in by its backend when it
 * activated the target. @p t must be the very pointer @c target of the
 * @ref NFCS_EVT_TARGET_FOUND event, not a copy of the structure: the data
 * is found from that address. Call it from the thread that runs the stack
 * (the pump), not from an interrupt; it does not block. The same holds for
 * nfcs_target_nfcb(), nfcs_target_iso_dep() and nfcs_target_vendor().
 *
 * @code{.c}
 * const struct nfcs_nfca_params *a = nfcs_target_nfca(event.target);
 *
 * if ((a != NULL) && (a->sel_res == 0x00)) {
 *         // a Type 2 tag platform device
 * }
 * @endcode
 *
 * @param t The target of the event.
 *
 * @return The data, valid as long as the target is (struct nfcs_target):
 *         until it is released or the stack is stopped. NULL when @p t is
 *         NULL, the target was not found with NFC-A, or it is no longer
 *         active.
 */
const struct nfcs_nfca_params *nfcs_target_nfca(const struct nfcs_target *t);

/**
 * @brief The NFC-B activation data of an activated target.
 *
 * As nfcs_target_nfca(), for a target found with NFC-B: its SENSB_RES, and
 * its ATTRIB Response when it was activated with @c NFCS_PROTO_ISO_DEP.
 *
 * @param t The target of the event.
 *
 * @return The data, valid as long as the target is. NULL when @p t is NULL,
 *         the target was not found with NFC-B, or it is no longer active.
 */
const struct nfcs_nfcb_params *nfcs_target_nfcb(const struct nfcs_target *t);

/**
 * @brief The ISO-DEP activation data of an activated target.
 *
 * As nfcs_target_nfca(), for the RATS Response of a target activated with
 * @c NFCS_PROTO_ISO_DEP.
 *
 * @param t The target of the event.
 *
 * @return The data, valid as long as the target is. NULL when @p t is NULL,
 *         ISO-DEP is not running on the target (its protocol is not
 *         @c NFCS_PROTO_ISO_DEP), or it is no longer active.
 */
const struct nfcs_iso_dep_params *nfcs_target_iso_dep(const struct nfcs_target *t);

/**
 * @brief The vendor interface of an activated target.
 *
 * As nfcs_target_nfca(), for a target activated with
 * @ref NFCS_PROTO_VENDOR.
 *
 * @param t The target of the event.
 *
 * @return The protocol and interface values, valid as long as the target
 *         is. NULL when @p t is NULL, its protocol is not
 *         @ref NFCS_PROTO_VENDOR, or it is no longer active.
 */
const struct nfcs_vendor_params *nfcs_target_vendor(const struct nfcs_target *t);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_STACK_H_ */
