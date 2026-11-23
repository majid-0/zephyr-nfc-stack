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
 *          include/nfc_stack/ndef_wkt.h states them
 */

/**
 * @file
 * @brief Stack instance, discovery and events.
 *
 * Run context. The stack has no thread of its own. It runs in whichever
 * thread calls nfcs_process(); that thread is the pump. Every call in this
 * header and in rw.h must come from the pump thread, except nfcs_stop(),
 * which may come from any thread. No call may come from an interrupt.
 *
 * Memory. A stack instance is one statically allocated object, defined with
 * NFCS_STACK_DT_DEFINE() or NFCS_STACK_DEFINE(). The stack allocates nothing
 * at run time. Buffers passed to it are owned by the caller and borrowed for
 * the duration of the call, unless a parameter says otherwise.
 *
 * Getting a stack. A chip's devicetree node names its backend; the
 * application defines a stack on it once, at file scope, and starts it:
 *
 * @code{.c}
 * NFCS_STACK_DT_DEFINE(reader, DT_NODELABEL(nfc));
 *
 * const struct nfcs_discovery_cfg cfg = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
 * int ret = nfcs_start(&reader, &cfg);
 * @endcode
 *
 * Here @c nfc is the label of an enabled node with compatible st,st25r3916
 * or st,st25r3916b, built with CONFIG_NFC_STACK_DIGITAL.
 *
 * Error codes have one meaning across the stack:
 *
 * - @c -EINVAL: an argument is wrong (for the NDEF codec: also a record to
 *   add that NDEF 1.0 does not allow, or a Text or URI payload to build that
 *   Text RTD 1.0 or URI RTD 1.0 does not allow, or that is longer than one
 *   record's PAYLOAD_LENGTH in NDEF 1.0 holds).
 * - @c -ENOTSUP: this backend or build does not do that, or the tag uses
 *   something the stack does not implement (for a Type 2 tag: a mapping
 *   major version other than 1, or more than four lock or reserved areas;
 *   for a Type 4 tag: a mapping major
 *   version other than 2, mapping 3.x included, an MLc of 1, or a message,
 *   or a range of one read with nfcs_rw_read_ndef_range(), whose bytes
 *   file offsets up to 7FFFh do not reach in pieces of at most 255 bytes;
 *   rw.h states these limits), or the target takes commands too
 *   short for its tag layer (an ISO-DEP target whose max_xfer is below 260
 *   bytes).
 * - @c -EALREADY: start when started, or stop when stopped.
 * - @c -EBUSY: the stack is in a state that does not allow the call, or a
 *   second thread entered it.
 * - @c -ENOTCONN: there is no active target, or the backend lost it.
 * - @c -ENOENT: the tag holds no NDEF data, or no NDEF message.
 * - @c -ENOSPC: the message does not fit the tag.
 * - @c -EACCES: the tag does not grant write access, or refused a write
 *   of nfcs_rw_write_ndef().
 * - @c -EAGAIN: a wait ended with nothing to report; state is unchanged.
 * - @c -ETIMEDOUT: the target did not answer in time.
 * - @c -EBADMSG: the answer was damaged on air.
 * - @c -EPROTO: the answer breaks the protocol, the tag refused a command
 *   (any command of nfcs_rw_exchange(); a READ, a file select or a
 *   ReadBinary of the NDEF calls), or the tag's memory structure breaks its
 *   mapping, or a message given to the NDEF codec breaks NFC Forum NDEF 1.0
 *   (ndef.h), or a Text or URI payload given to ndef_wkt.h breaks Text RTD
 *   1.0 or URI RTD 1.0. A refused WRITE or UpdateBinary of nfcs_rw_write_ndef() is
 *   @c -EACCES instead. On an ISO-DEP target it also means that an earlier
 *   exchange failed and the target has not been released since.
 * - @c -EMSGSIZE: a command, an answer, a message or a payload does not fit.
 * - @c -ECANCELED: nfcs_stop() interrupted the call.
 * - @c -EIO: the chip did not behave; stop the stack and start it again.
 * - @c -ENODEV: the device is not ready.
 *
 * ISO-DEP targets. After an exchange with an ISO-DEP target has returned
 * @c -ETIMEDOUT, @c -EBADMSG or @c -EPROTO, directly or inside an NDEF call,
 * release it with nfcs_rw_release(): until it has been released and found
 * again, every exchange with it returns @c -EPROTO and sends nothing
 * (struct nfcs_xfer in xfer.h).
 *
 * After -EIO, per call:
 *
 * - nfcs_start(): the stack is not started. Call nfcs_start() again; there
 *   is nothing to stop.
 * - nfcs_process(): the stack is started and discovering, no target is
 *   active. Call nfcs_stop(), then nfcs_start().
 * - nfcs_rw_exchange(), nfcs_rw_ndef_len(), nfcs_rw_read_ndef(),
 *   nfcs_rw_read_ndef_range(), nfcs_rw_write_ndef() and nfcs_rw_release():
 *   the target stays active and the stack started.
 *   Call nfcs_stop(), which drops the target, then nfcs_start().
 * - nfcs_stop(): the stack is stopped all the same, but the chip may not be
 *   idle: its field may still be on, or it may not have been put into its
 *   low-power state. nfcs_start() may be called again; the next stop, and
 *   the end of the next poll that finds nothing, try again to bring the
 *   chip to idle.
 */

#ifndef NFC_STACK_STACK_H_
#define NFC_STACK_STACK_H_

#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Radio technology. */
enum nfcs_tech {
	NFCS_TECH_A,
	NFCS_TECH_B,
	NFCS_TECH_F,
	NFCS_TECH_V,
	/** How many entries come before this one; no target ever reports it. */
	NFCS_TECH_COUNT,
};

/** Bit for @p tech in a technology mask. */
#define NFCS_TECH_BIT(tech) BIT(tech)

/** Every technology bit. */
#define NFCS_TECH_MASK (BIT(NFCS_TECH_COUNT) - 1U)

/** Protocol spoken with an activated target. */
enum nfcs_protocol {
	NFCS_PROTO_T2T,
	NFCS_PROTO_T3T,
	NFCS_PROTO_ISO_DEP,
	NFCS_PROTO_T5T,
};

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
};

/**
 * Longest target identifier, in bytes: a triple-size NFCID1 (NFC Forum
 * Digital Protocol 1.0, section 4.7.2).
 */
#define NFCS_TARGET_ID_MAX 10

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
	/** Identifier the target was found with; for NFC-A its NFCID1, first byte first. */
	uint8_t id[NFCS_TARGET_ID_MAX];
	/** Number of bytes at @c id; 0 when the backend has none. Bytes of @c id after these are 0.
	 */
	uint8_t id_len;
};

/** Event kinds returned by nfcs_process(). */
enum nfcs_event_type {
	/** A target was activated; @c target is valid. */
	NFCS_EVT_TARGET_FOUND,
};

/** One event. */
struct nfcs_event {
	/** What happened. */
	enum nfcs_event_type type;
	/** The activated target; @ref NFCS_EVT_TARGET_FOUND only. */
	const struct nfcs_target *target;
};

/** What to discover. */
struct nfcs_discovery_cfg {
	/** Technologies to poll for; a mask of NFCS_TECH_BIT() values. */
	uint32_t poll_techs;
};

struct nfcs_backend;

/**
 * @brief One stack instance. Define with NFCS_STACK_DT_DEFINE() or NFCS_STACK_DEFINE().
 *
 * The fields are private to the stack.
 */
struct nfcs_stack {
	/** @cond INTERNAL_HIDDEN */
	const struct nfcs_backend *backend;
	struct k_sem *idle;
	atomic_t flags;
	atomic_t in_backend;
	uint8_t state;
	struct nfcs_target target;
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

/* Internal: 1 when this build defines a backend for node @p _node_id. */
#define NFCS_BACKEND_DT_EXISTS(_node_id)                                                           \
	(IS_ENABLED(CONFIG_NFC_STACK_DIGITAL) && DT_NODE_HAS_STATUS_OKAY(_node_id) &&              \
	 (DT_NODE_HAS_COMPAT(_node_id, st_st25r3916) ||                                            \
	  DT_NODE_HAS_COMPAT(_node_id, st_st25r3916b)))

/** @endcond */

/**
 * @brief Define a stack instance on the backend of a devicetree node.
 *
 * The node is a chip: an enabled node with compatible st,st25r3916 or
 * st,st25r3916b, in a build with CONFIG_NFC_STACK_DIGITAL. Its backend is
 * defined by the stack; this macro declares it and defines the stack on it,
 * as NFCS_STACK_DEFINE() does. Any other node is a build error that names
 * the node. Use it once per node, at file scope.
 *
 * Only one stack may run on a backend, since the stack is what keeps a
 * second thread out of it. So the macro also defines one object, not static,
 * named after the node's dependency ordinal (DT_DEP_ORD(), the same number
 * the backend's own name carries). A second use on the same node, in the
 * same file or in another, fails to link with a multiple definition of
 * `nfcs_stack_dt_define_used_twice_on_node_<N>`; N is the node's ordinal in
 * the build's devicetree_generated.h. NFCS_STACK_DEFINE() has no such check.
 *
 * @param _name    Name of the `struct nfcs_stack` variable.
 * @param _node_id Devicetree node identifier, for example
 *                 `DT_NODELABEL(nfc)`.
 */
#define NFCS_STACK_DT_DEFINE(_name, _node_id)                                                      \
	BUILD_ASSERT(                                                                              \
		NFCS_BACKEND_DT_EXISTS(_node_id),                                                  \
		"NFCS_STACK_DT_DEFINE: node " DT_NODE_PATH(                                        \
			_node_id) " has no NFC stack "                                             \
				  "backend: it needs status \"okay\", compatible st,st25r3916 or " \
				  "st,st25r3916b, and CONFIG_NFC_STACK_DIGITAL=y");                \
	extern const struct nfcs_backend NFCS_BACKEND_DT_NAME(_node_id);                           \
	extern const uint8_t NFCS_STACK_DT_ONCE_NAME(_node_id);                                    \
	const uint8_t NFCS_STACK_DT_ONCE_NAME(_node_id) = 0U;                                      \
	NFCS_STACK_DEFINE(_name, &NFCS_BACKEND_DT_NAME(_node_id))

/**
 * @brief Start discovery.
 *
 * @param stack The stack.
 * @param cfg   What to discover. Read during the call only.
 *
 * @retval 0          Discovery is running.
 * @retval -EINVAL    An argument is wrong, or @p cfg asks for nothing.
 * @retval -ENOTSUP   The backend cannot poll for a technology @p cfg names.
 * @retval -EALREADY  The stack is already started.
 * @retval -ECANCELED nfcs_stop() was called during the start.
 * @retval -EIO       The chip did not behave.
 * @retval -ENODEV    The device is not ready.
 */
int nfcs_start(struct nfcs_stack *stack, const struct nfcs_discovery_cfg *cfg);

/**
 * @brief Stop the stack.
 *
 * May be called from any thread, not from an interrupt. A call blocked in
 * nfcs_process() or in a reader/writer function returns @c -ECANCELED,
 * unless the backend ends the exchange under way with a result of its own
 * (such as @c -ENOTCONN for a target that is gone), which is returned
 * instead; an NDEF call then sends no further exchange. The
 * call returns once no thread is inside the chip backend and the chip is
 * idle. An active target is dropped.
 *
 * @param stack The stack.
 *
 * @retval 0          The stack is stopped and the chip is idle.
 * @retval -EINVAL    @p stack is NULL.
 * @retval -EALREADY  The stack is not started, or is already being stopped.
 * @retval -EIO       The chip did not behave. The stack is stopped all the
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
 * they were placed; the others are reported by later polls.
 *
 * Thread only; it blocks. A poll that has started runs to its end, so the
 * call can return after @p timeout by up to the length of one poll. The
 * backend bounds that length: for the digital backend (ST25R3916 and
 * ST25R3916B) a poll sends at most 422 frames, each within the chip layer's
 * bound for one frame, plus the start-up guard time of an ISO-DEP card it
 * activates (subsys/nfc_stack/backend/digital/digital_backend.h,
 * wait_event(), gives the whole sum).
 *
 * @param stack   The stack.
 * @param event   Where to store the event.
 * @param timeout How long to wait. K_FOREVER is allowed; nfcs_stop() ends
 *                the wait. The call may return later by up to one poll
 *                (above).
 *
 * @retval 0           @p event holds one event.
 * @retval -EINVAL     An argument is wrong.
 * @retval -EBUSY      The stack is not started, a target is active and has
 *                     not been released, or another thread is inside the
 *                     stack.
 * @retval -EAGAIN     Nothing happened within @p timeout. State is unchanged.
 * @retval -ECANCELED  nfcs_stop() was called.
 * @retval -EIO        The chip did not behave.
 */
int nfcs_process(struct nfcs_stack *stack, struct nfcs_event *event, k_timeout_t timeout);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_STACK_H_ */
