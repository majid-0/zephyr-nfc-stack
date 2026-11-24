/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: none
 */

/**
 * @file
 * @brief The interface between the core and a chip backend.
 *
 * Internal to the stack. A backend makes one chip look like a controller:
 * it discovers and activates targets, exchanges data with the active one,
 * and reports listen-side events. A chip that does this itself is wrapped
 * thinly; for a chip that only moves frames the backend does it on the host.
 *
 * At most one thread is inside a backend at a time. The only call that may
 * arrive from another thread, or from an interrupt, is abort().
 */

#ifndef NFC_STACK_BACKEND_H_
#define NFC_STACK_BACKEND_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include <nfc_stack/stack.h>
#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** What a backend can do. */
struct nfcs_backend_caps {
	/** Technologies it can poll for; a mask of NFCS_TECH_BIT() values. */
	uint32_t poll_techs;
	/** Technologies it can listen on; a mask of NFCS_TECH_BIT() values. */
	uint32_t listen_techs;
	/** Largest command, in bytes, for one exchange. */
	uint16_t max_xfer;
	/** Targets it can hold as candidates after one discovery. */
	uint8_t max_targets;
};

/** Event kinds a backend reports. */
enum nfcs_backend_event_type {
	/**
	 * Targets answered; @c count candidates wait for select(). In manual
	 * discovery (@ref NFCS_DISCOVERY_SELECT_MANUAL) also for one target.
	 */
	NFCS_BE_EVT_DISCOVERED,
	/** One target is active; @c target is filled in. */
	NFCS_BE_EVT_ACTIVATED,
	/** The active target, or the reader, is gone. */
	NFCS_BE_EVT_DEACTIVATED,
	/** A reader activated the emulated card. */
	NFCS_BE_EVT_LISTEN_ACTIVATED,
	/** A command for the emulated card is in the caller's buffer. */
	NFCS_BE_EVT_LISTEN_DATA,
};

/** One backend event. */
struct nfcs_backend_event {
	/** In: buffer for a received command. Borrowed for the call. */
	uint8_t *rx;
	/** In: bytes available at @c rx. */
	size_t rx_cap;
	/** Out: what happened. */
	enum nfcs_backend_event_type type;
	/** Out: number of candidates; @ref NFCS_BE_EVT_DISCOVERED only. */
	uint8_t count;
	/** Out: the activated target; @ref NFCS_BE_EVT_ACTIVATED only. */
	struct nfcs_target target;
	/**
	 * Out: its NFC-A activation data, as stack.h defines it;
	 * @ref NFCS_BE_EVT_ACTIVATED of a target found with NFC-A only.
	 */
	struct nfcs_nfca_params nfca;
	/**
	 * Out: its NFC-B activation data, as stack.h defines it;
	 * @ref NFCS_BE_EVT_ACTIVATED of a target found with NFC-B only.
	 */
	struct nfcs_nfcb_params nfcb;
	/**
	 * Out: its RATS Response, as stack.h defines it;
	 * @ref NFCS_BE_EVT_ACTIVATED of a target activated with ISO-DEP only.
	 */
	struct nfcs_iso_dep_params iso_dep;
	/**
	 * Out: its vendor interface, as stack.h defines it;
	 * @ref NFCS_BE_EVT_ACTIVATED of a target activated with
	 * @ref NFCS_PROTO_VENDOR only.
	 */
	struct nfcs_vendor_params vendor;
	/** Out: command length; @ref NFCS_BE_EVT_LISTEN_DATA only. */
	size_t rx_len;
	/**
	 * Out: the command was longer than @c rx_cap and is not at @c rx;
	 * @ref NFCS_BE_EVT_LISTEN_DATA only. It still wants an answer.
	 */
	bool rx_overflow;
};

struct nfcs_backend;

/** Backend operations. Every op is mandatory unless stated otherwise. */
struct nfcs_backend_api {
	/** Report what the backend can do. Does not touch the chip. */
	int (*get_caps)(const struct nfcs_backend *be, struct nfcs_backend_caps *caps);

	/**
	 * Arm discovery for a poll list or for a listen profile.
	 * Returns -ENOTSUP when @p cfg asks for both.
	 */
	int (*discovery_start)(const struct nfcs_backend *be, const struct nfcs_discovery_cfg *cfg);

	/**
	 * Block until one event occurs. Returns -EAGAIN when @p timeout ends
	 * with nothing to report. Candidates of an earlier
	 * @ref NFCS_BE_EVT_DISCOVERED that were not selected by then are no
	 * longer valid; select() needs a new @ref NFCS_BE_EVT_DISCOVERED.
	 */
	int (*wait_event)(const struct nfcs_backend *be, struct nfcs_backend_event *evt,
			  k_timeout_t timeout);

	/**
	 * Choose candidate @p index after @ref NFCS_BE_EVT_DISCOVERED, to be
	 * activated with @p protocol, one the candidate offers. An
	 * @ref NFCS_BE_EVT_ACTIVATED event follows. Returns -EINVAL when
	 * @p index is not a candidate or the candidate does not offer
	 * @p protocol; the candidates stay.
	 */
	int (*select)(const struct nfcs_backend *be, uint8_t index, enum nfcs_protocol protocol);

	/**
	 * Copy out the candidates of the last @ref NFCS_BE_EVT_DISCOVERED:
	 * min(@p cap, n) of them to @p out, and n to @p count. Valid after that
	 * event until select(), the next wait_event() or stop(). Returns -EBUSY
	 * when there are no candidates.
	 */
	int (*candidates)(const struct nfcs_backend *be, struct nfcs_candidate *out, uint8_t cap,
			  uint8_t *count);

	/** Exchange one command with the active target; see struct nfcs_xfer. */
	int (*exchange)(const struct nfcs_backend *be, struct nfcs_xfer *xfer);

	/** Send the response to the last @ref NFCS_BE_EVT_LISTEN_DATA command. */
	int (*send)(const struct nfcs_backend *be, const uint8_t *tx, size_t tx_len,
		    k_timeout_t timeout);

	/**
	 * Release the active target and resume discovery. A target that has
	 * already left the field is not an error. @p mode is one of enum
	 * nfcs_release; NFCS_RELEASE_FIELD_RESET keeps the field off for at
	 * least tFIELD_OFF before the next poll.
	 */
	int (*deactivate)(const struct nfcs_backend *be, enum nfcs_release mode);

	/**
	 * Check the active target. Returns 0 when it answered, -ENOTCONN
	 * when it is gone, -EAGAIN when the backend cannot tell without
	 * disturbing the session. Called only when the application asks.
	 */
	int (*presence)(const struct nfcs_backend *be);

	/**
	 * Make a blocked op return -ECANCELED. Safe from any thread and from
	 * an interrupt. The backend stays cancelled until stop().
	 */
	void (*abort)(const struct nfcs_backend *be);

	/**
	 * Bring the chip to idle and clear a pending abort. The core calls
	 * it once no thread is inside the backend. It must be safe to call
	 * when discovery was never started or has already been stopped.
	 */
	int (*stop)(const struct nfcs_backend *be);

	/**
	 * Run vendor primitive @p op on the active target, which is on a
	 * vendor interface (@ref NFCS_PROTO_VENDOR); see nfcs_rw_vendor() in
	 * rw.h for the arguments and the codes. The core has checked the
	 * pointers and the timeout. Optional: NULL for a backend with no
	 * vendor interface, which the core reports as -ENOTSUP.
	 */
	int (*vendor)(const struct nfcs_backend *be, uint32_t op, const void *in, size_t in_len,
		      void *out, size_t out_cap, size_t *out_len, k_timeout_t timeout);

	/**
	 * Set or clear (@p tap NULL) the frame tap of stack.h: from the next
	 * discovery_start() on, call @p tap with every frame as
	 * nfcs_frame_tap says, in the thread of the op that sends or receives
	 * it. The core calls it only while no discovery runs (before
	 * discovery_start() or after stop()). Optional: NULL for a backend
	 * with no tap, which the core reports as -ENOTSUP.
	 */
	int (*set_tap)(const struct nfcs_backend *be, nfcs_frame_tap tap, void *user);

	/**
	 * Activate the active target again in place (rw.h,
	 * nfcs_rw_reactivate()). On 0 @p evt is filled as for
	 * @ref NFCS_BE_EVT_ACTIVATED, with the same identifier. -ENOTCONN when
	 * the target did not come back: it is released, as with
	 * NFCS_RELEASE_DROP, and discovery resumes. Optional: NULL for a
	 * backend that cannot, which the core reports as -ENOTSUP.
	 */
	int (*reactivate)(const struct nfcs_backend *be, struct nfcs_backend_event *evt);

	/**
	 * Type 3 polling while an NFC-F Type 3 target is active (rw.h,
	 * nfcs_rw_t3t_poll()). The core has checked the arguments and the
	 * target. Optional: NULL for a backend without it (-ENOTSUP).
	 */
	int (*t3t_poll)(const struct nfcs_backend *be, uint16_t sc, uint8_t rc, uint8_t tsn,
			uint8_t *res, size_t res_cap, size_t *res_count);

	/**
	 * Take the record of an op's @c -EIO. The caller calls it after every op
	 * that returned @c -EIO, before any other op, and after a stop() that
	 * failed: the core inside the bracket of the op (nfcs_backend_leave()),
	 * so that no stop() runs at the same time. From this call on the
	 * backend owes the chip a reset, which the next stop() makes (section
	 * 11 of the stack's architecture: a stop after a fault resets the chip).
	 * It fills @p out with what the backend noted when it raised the
	 * @c -EIO: the layer that first saw it, the code or status that showed
	 * it and, when there is one, the NCI status or chip register value
	 * (errors.h, struct nfcs_fault), or, when it noted no cause, its own
	 * layer with cause @c -EIO; and clears the note. It must not touch the
	 * chip. Returns 0 when @p out is filled; any other value means the
	 * backend has no record, and the core records layer
	 * @ref NFCS_FAULT_BACKEND with the op's code. Optional: NULL records the
	 * same and owes nothing.
	 */
	int (*fault)(const struct nfcs_backend *be, struct nfcs_fault *out);
};

/**
 * @brief One backend instance.
 *
 * Follows the Zephyr device model: @c config is constant and can live in
 * read-only memory, @c data is the mutable state. Both are statically
 * allocated by the backend's definition macro.
 */
struct nfcs_backend {
	/** Its operations. */
	const struct nfcs_backend_api *api;
	/** Constant configuration, including the chip's device. */
	const void *config;
	/** Mutable state. */
	void *data;
};

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_H_ */
