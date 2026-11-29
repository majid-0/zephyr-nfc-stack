/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 3.1, 3.3, 7.1, 9.1 to 9.6 and
 *          Appendix C;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6, 12, 14 and 16;
 *          NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) section 5.3 (Table 5) and Appendix D;
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.8.3.3 (SECTOR SELECT packet 2)
 */

/**
 * @file
 * @brief The digital backend: an NFC-A reader on the host, over any radio.
 *
 * Implements struct nfcs_backend_api over a radio of <nfc_stack/rf.h> with
 * the RF tier for poll NFC-A (the host provider of ARCHITECTURE amendment
 * A7): the radio only moves frames. The
 * poll runs on the host: activity_nfca.h for the activities, digital_nfca.h
 * for the NFC-A commands, digital_t2t.h for the Type 2 exchange,
 * digital_isodep.h for the Type 4A activation and the ISO-DEP exchange. The
 * radio is reached only through the calls of <nfc_stack/rf.h> and the
 * attach of rf_provider.h; this file names no chip.
 *
 * Scope: poll, NFC-A, 106 kbit/s, Type 2 Tag platform and, with
 * CONFIG_NFC_STACK_DIGITAL_ISODEP, ISO-DEP devices (Type 4A,
 * digital_isodep.h). With CONFIG_NFC_STACK_POLL_B, _POLL_F and
 * _POLL_V also NFC-B, NFC-F and NFC-V, polled after NFC-A in that order
 * (activity_nfcb.h, activity_nfcf.h, activity_nfcv.h): the devices of the
 * first technology that has any are reported. NFC-B (a Type 4B device as
 * ISO-DEP, any other with NFCS_PROTO_NONE: frames as they are, CRC_B by the
 * radio) and NFC-V (a Type 5 device) keep up to NFCS_ACT_NFCA_DEVICES_LIMIT
 * devices as candidates, as NFC-A does; a single one is activated and
 * reported at once. NFC-F keeps the first device (a Type 3 device; exchange:
 * command and answer without LEN). Targets of these technologies are
 * released as with DROP, and are never on the sleep list (digital_backend.c,
 * poll_one_tech()). No listen side.
 *
 * Known departure: Initial RF Collision Avoidance before the field is
 * switched on (Activity 2.3 Reqs 3.1.1.1, 3.3.1.1 to 3.3.1.3, 7.1.1.4 and
 * 9.2.3.15; its times in Appendix C Table 26) is the radio's
 * (nfcs_rf_field(), rf.h); where the radio does not make it, its provider
 * says so, and its -EAGAIN is taken as the radio misbehaving.
 *
 * Run context. No thread of its own: everything runs inside the ops, in the
 * caller's thread. One thread inside at a time (the core guarantees it).
 * Only abort() may come from another thread or an interrupt.
 *
 * Cancel. abort() sets @c cancelled and gives @c wake. The flag is read
 * before every frame and after every sleep; a blocked op then returns
 * -ECANCELED. A frame already handed to the radio runs to its end (the
 * radio's own abort, nfcs_rf_abort(), is not used) unless
 * CONFIG_NFC_STACK_POLL_LPCD is set and the radio has NFCS_RF_FEAT_LPCD:
 * then abort() also calls it on the attached radio (a frame in flight is cut
 * short, -ECANCELED), since the wait between polls is blocked in the chip and
 * only that call ends it (rf.h, Abort: within 30 ms). The activities of
 * NFC-B, NFC-F and NFC-V (a poll, the ATTRIB of a chosen NFC-B device,
 * t3t_poll()) read the radio's abort, not the flag (activity_wait.h): an
 * abort() while one runs also calls nfcs_rf_abort() on the attached radio,
 * so the activity ends at its next frame or wait, its frame in flight cut
 * short. The exchanges of these technologies are not activities: an NFC-V
 * exchange reads the flag only before its first frame, and runs at most its
 * resends, each bounded by its FWT (activity_nfcv.h). The radio's abort is
 * sticky until a claim or a release; stop() gives the radio back, and a
 * call that finds it pending returns -ECANCELED, never -EIO. Until
 * stop(), every op but get_caps(), presence(), send(), abort() and stop()
 * returns -ECANCELED at once, before any other code it could return (for
 * example before discovery_start()'s -EBUSY in POLLING). send() returns
 * -ENOTSUP always, cancelled or not.
 *
 * Sleeps. Waits under 1 ms are k_busy_wait(). Waits of 1 ms and more are
 * k_sem_take() on @c wake with the wait as timeout: a sleep that abort() can
 * end (k_wakeup() would miss an abort() that comes just before the sleep
 * starts, include/zephyr/kernel.h, k_wakeup()).
 *
 * The radio. discovery_start() attaches the backend to the radio
 * (nfcs_rf_attach(), rf_provider.h) and stop() detaches it: from the one to
 * the other a direct nfcs_rf_claim() returns -EBUSY, and a radio claimed
 * directly keeps discovery_start() out. Inside that time the backend holds
 * the radio (nfcs_rf_claim_attached()) only while it polls, has candidates
 * or has an active target, and gives it back (nfcs_rf_release()) when a
 * poll finds nothing, on release, on an error and in stop(). Each poll
 * claims it, sets poll NFC-A at 106 kbit/s and switches the field on.
 * Thread: the radio is claimed by the thread that calls wait_event() (the
 * pump); stop() may give it back from another thread (rf.h, Run context).
 * With CONFIG_NFC_STACK_POLL_LPCD, on a radio with NFCS_RF_FEAT_LPCD, the
 * radio is also held, in poll NFC-A mode with the field off, during the wait
 * between polls inside wait_event() (Power, below); when wait_event() returns
 * -EAGAIN it has been given back.
 *
 * Power. Between polls the radio is released, so the chip is in its
 * lowest-power state (rf.h, nfcs_rf_release(); with runtime PM the radio
 * provider suspends its chip there). With CONFIG_NFC_STACK_POLL_LPCD, on a
 * radio with NFCS_RF_FEAT_LPCD, wait_event() instead keeps the radio held and
 * the chip in its low-power card detection (nfcs_rf_lpcd_wait(); on the
 * ST25R3916 its Wake-up mode) for the wait between two polls: the next poll
 * follows a detection, not before tFIELD_OFF (Activity 2.3 Req 7.1.1.1), or
 * the poll period, whichever comes first. The radio is given back when the
 * caller's wait ends before the poll is due. Without the option or the
 * feature the wait is the one above.
 *
 * A failed release. nfcs_rf_release() releases the radio whatever it
 * returns, but after -EIO the chip may not have reached its lowest-power
 * state (for example a failed suspend, which keeps the provider's power
 * reference, rf_provider.h). The backend then owes a release (@c
 * release_owed): the next poll claims as usual (the provider takes no
 * second reference) and releases at its end, and stop() claims and releases
 * once more. Until one succeeds the chip is not suspended.
 *
 * States (@c state):
 *
 * | State      | Field, radio  | Entered by                                 |
 * |------------|---------------|--------------------------------------------|
 * | IDLE       | off, none     | definition, stop()                         |
 * | POLLING    | off, none (*) | discovery_start(), deactivate(), no find   |
 * | CANDIDATES | on, held      | wait_event() reporting DISCOVERED          |
 * | SELECTED   | on, held      | select()                                   |
 * | ACTIVE     | on, held      | wait_event() reporting ACTIVATED           |
 *
 * (*) On and held only inside wait_event() while a poll runs, and after a
 * cancel until stop(). With CONFIG_NFC_STACK_POLL_LPCD the radio is held,
 * the field off, also while wait_event() waits for the next poll (The radio,
 * above). After a failed release one is owed (above); IDLE likewise.
 *
 * The sleep list. NFCS_RELEASE_SLEEP keeps its meaning in stack.h although
 * the field goes off between polls and with it every device's SLEEP_A
 * state: the backend remembers the NFCID1 of each target released with
 * SLEEP (@c slept) and does not report a device with a remembered NFCID1
 * again until it has missed one complete poll. A complete poll is one in
 * which nothing answered the SENS_REQ of detection, or whose Collision
 * Resolution reported @c complete (activity_nfca.h): it ended with nothing
 * answering a SENS_REQ sent once every device it had found was asleep. A
 * poll in which a device's answer was hidden under another's still finds
 * it in a later round, so it is complete only once that device too was
 * resolved. A poll that ends at the device limit, at Symbol 23 of Collision
 * Resolution or on an air error, or in which a device answered again after
 * its SLP_REQ and was resolved a second time (activity_nfca.h, step 2), is
 * not complete and forgets nothing. A
 * device missing from a complete poll answered none of its frames: it has
 * left the field, or it is in the field but did not answer for the length
 * of that poll (too weakly coupled, for example). The backend cannot tell
 * the two apart and forgets it either way; it is reported again once it
 * answers. A device with a random NFCID1 (single size, nfcid1_0 =
 * NFCS_DIG_NFCA_NFCID1_RANDOM) gets a new one at every field reset, so it
 * cannot be recognised; a device with a fixed non-unique NFCID1 (single
 * size, nfcid1_0 = xFh, NFCS_DIG_NFCA_NFCID1_NONUNIQUE) may share it with
 * another tag, so remembering it could hide that other tag (Digital 2.3
 * Table 17). Neither is remembered; both are reported again at the next
 * poll. That is the "as far as its technology allows" of stack.h.
 * NFCS_RELEASE_DROP remembers nothing; stop() forgets all. The list lives
 * behind nfcs_digital_slept_add() and nfcs_digital_slept_poll() only.
 *
 * KNOWN LIMIT: remembered tags still on the antenna are resolved at every
 * poll and count toward NFCS_ACT_NFCA_DEVICES_LIMIT although they are not
 * reported. Four of them keep a fifth, new tag from being resolved, and so
 * from being reported, for as long as they stay; since that poll ends at
 * the limit and is not complete, they are not forgotten either.
 *
 * The poll (one, inside wait_event() in POLLING once @c next_poll has come):
 * 1. nfcs_rf_claim_attached() unless the radio is held,
 *    nfcs_rf_set_mode() (poll, NFC-A, 106 kbit/s both ways),
 *    nfcs_rf_field() on.
 * 2. Sleep GT_A (NFCS_ACT_GT_A_US; Activity 2.3 Req 7.1.1.2 and the NOTE to
 *    Req 9.2.3.18).
 * 3. nfcs_act_nfca_detect() (SENS_REQ, and SLP_REQ when answered); on 0,
 *    nfcs_act_nfca_resolve() (from ALL_REQ). It resolves one device after
 *    another, each put to sleep before the next SENS_REQ, until a SENS_REQ
 *    goes unanswered, the limit of resolutions is reached, or it ends on an
 *    air error or at Symbol 23 (activity_nfca.h). A device resolved a second
 *    time is put to sleep again and not stored twice, so the devices it
 *    returns have distinct NFCID1s.
 * 4. nfcs_digital_slept_poll() with the devices resolved and @c complete
 *    from nfcs_act_nfca_resolve(); when detect returned -ETIMEDOUT, with no
 *    device and @c complete true.
 * 5. Of the devices resolved, only those with a Type 2 SEL_RES
 *    (nfcs_dig_nfca_sel_res_t2t()) or, with CONFIG_NFC_STACK_DIGITAL_ISODEP,
 *    an ISO-DEP SEL_RES (nfcs_dig_isodep_sel_res(): b7 b6 = 01b or 11b), and
 *    no remembered NFCID1 are kept, in the order resolved. Each other one
 *    gets a debug line with the reason; if it is the one left selected
 *    (only when resolution ended at the limit), nfcs_act_nfca_sleep() is
 *    called for it. The others are asleep already.
 * 6. None kept: the poll found nothing. One kept: nfcs_act_nfca_activate(),
 *    which sends no frame if the device is the one left selected at the
 *    limit and otherwise wakes it with ALL_REQ and selects it with one
 *    SEL_REQ per cascade level; for an ISO-DEP device then
 *    nfcs_dig_isodep_activate() into @c isodep; then ACTIVATED. Several:
 *    DISCOVERED.
 * "Found nothing" also covers -ETIMEDOUT from detect, and any error but -EIO
 * and -ECANCELED from either activation. After it: field off, put,
 * @c next_poll = now + the larger of CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS
 * and tFIELD_OFF (NFCS_ACT_FIELD_OFF_US); within
 * CONFIG_NFC_STACK_DIGITAL_POLL_START_MS of discovery_start() (@c start_until)
 * CONFIG_NFC_STACK_DIGITAL_POLL_START_PERIOD_MS takes the place of the
 * period, so that a card that missed the first SENS_REQ is found soon after
 * the start (the start window). No air error leaves the backend:
 * the core passes wait_event()'s code to nfcs_process(), which has no code
 * for one.
 *
 * Tap. set_tap() keeps the frame tap of stack.h; discovery_start() puts it
 * on the radio once attached (nfcs_rf_tap_set(), rf_provider.h) and stop()
 * takes it off before the detach, so it sees every frame of the backend's
 * sessions, each as nfcs_rf_transceive() carries it, and none of a direct
 * user of the radio.
 *
 * Logging: log module nfcs_l2_digital, registered in digital_backend.c. A
 * debug line at every state change and every error return, with the cause,
 * and at every change of the sleep list. Nothing is logged in abort().
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_BACKEND_H_
#define NFC_STACK_BACKEND_DIGITAL_BACKEND_H_

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#include <nfc_stack/rf.h>

#include "backend.h"
#include "activity_nfca.h"
#include "activity_nfcb.h"
#include "activity_nfcv.h"
#include "digital_isodep.h"
#include "digital_t2t.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * CHOSEN, not from a document: largest command for one exchange, in bytes,
 * 512, the size of NFCS_DIG_ISODEP_MAX_XFER. It is caps.max_xfer and the
 * target's max_xfer. A Type 2 command is one frame: one longer than the
 * radio's NFCS_RF_LIMIT_MAX_FRAME is refused by the radio (-EMSGSIZE).
 */
#define NFCS_DIGITAL_MAX_XFER 512U

/**
 * Bytes of the work buffer of a backend: CONFIG_NFC_STACK_DIGITAL_BUF_SIZE
 * (Kconfig, which gives the default and its bounds). The command a caller may
 * send is NFCS_DIGITAL_MAX_XFER whatever this is: a command is cut into
 * frames from the caller's buffer, never copied whole.
 */
#define NFCS_DIGITAL_BUF_SIZE ((size_t)CONFIG_NFC_STACK_DIGITAL_BUF_SIZE)

/**
 * The largest frame of NFC-F, LEN byte included: LEN codes at most 255 bytes.
 * Digital 2.3 Req 8.4.1.3.
 */
#define NFCS_DIGITAL_NFCF_FRAME_MAX 255U

/**
 * A Type 2 READ response and its CRC_A: 16 + 2 bytes. Type 2 Tag Operation
 * 1.1 Table 3, Digital 2.3 Req 6.4.1.4.
 */
#define NFCS_DIGITAL_T2T_FRAME_MAX (NFCS_DIG_T2T_READ_RESP_LEN + NFCS_DIG_NFCA_CRC_A_LEN)

/* The buffer holds the largest frame of every enabled feature (Kconfig, the option's help). */
BUILD_ASSERT(NFCS_DIGITAL_BUF_SIZE >= NFCS_DIGITAL_T2T_FRAME_MAX,
	     "NFC_STACK_DIGITAL_BUF_SIZE: a Type 2 READ response does not fit");
BUILD_ASSERT(!IS_ENABLED(CONFIG_NFC_STACK_POLL_F) ||
		     (NFCS_DIGITAL_BUF_SIZE >= NFCS_DIGITAL_NFCF_FRAME_MAX),
	     "NFC_STACK_DIGITAL_BUF_SIZE: an NFC-F frame does not fit");
BUILD_ASSERT(!IS_ENABLED(CONFIG_NFC_STACK_DIGITAL_ISODEP) ||
		     (NFCS_DIGITAL_BUF_SIZE >= NFCS_DIG_ISODEP_BUF_SIZE),
	     "NFC_STACK_DIGITAL_BUF_SIZE: the two blocks of an ISO-DEP frame do not fit");

/**
 * NFCID1s the sleep list holds. CHOSEN, not from a document: the device
 * limit, so that every target of one discovery can be released with SLEEP.
 */
#define NFCS_DIGITAL_SLEPT_MAX NFCS_ACT_NFCA_DEVICES_LIMIT

/** Backend states; see the table in the file comment. */
enum nfcs_digital_state {
	NFCS_DIGITAL_IDLE,
	NFCS_DIGITAL_POLLING,
	NFCS_DIGITAL_CANDIDATES,
	NFCS_DIGITAL_SELECTED,
	NFCS_DIGITAL_ACTIVE,
};

/** Constant part of a digital backend. */
struct nfcs_digital_config {
	/** The radio: a direct handle with the RF tier for poll NFC-A. */
	const struct nfcs_rf *rf;
	/** Given by abort(), taken by every sleep. */
	struct k_sem *wake;
};

/** One NFCID1 in the sleep list. */
struct nfcs_digital_slept {
	/** NFCID1, nfcid1_0 first. */
	uint8_t nfcid1[NFCS_DIG_NFCA_NFCID1_MAX];
	/** Bytes of @c nfcid1: 4, 7 or 10. */
	uint8_t nfcid1_len;
};

/** Mutable part of a digital backend. Private to the backend. */
struct nfcs_digital_data {
	/** Non-zero from abort() until stop(). */
	atomic_t cancelled;
	/**
	 * Non-zero while an NFC-B, NFC-F or NFC-V activity runs, which reads
	 * the radio's abort only: abort() then aborts the radio too (Cancel).
	 */
	atomic_t in_other;
	/** An enum nfcs_digital_state. */
	uint8_t state;
	/** The backend has attached to the radio (discovery_start() to stop()). */
	bool attached;
	/** The backend holds the radio: nfcs_rf_claim_attached() succeeded. */
	bool held;
	/** Technologies polled, from discovery_start(): NFCS_TECH_BIT() values. */
	uint8_t poll_techs;
	/** Technology of the active target (an enum nfcs_tech); NFC-A unless one of B, F, V. */
	uint8_t active_tech;
	/** A release of the radio failed and is owed (header, A failed release). */
	bool release_owed;
	/**
	 * What showed an -EIO, noted where it was raised, until fault() hands it
	 * on (backend.h); layer NFCS_FAULT_NONE when nothing is noted. Cleared by
	 * fault() and at the start of stop().
	 */
	struct nfcs_fault fault;
	/**
	 * fault() was called since the last stop: the chip is not trusted, and
	 * stop() resets it (nfcs_rf_chip_reset()). Set by fault() only; cleared
	 * by stop(), and by discovery_start(), which begins a new session after a
	 * start or a stop that failed.
	 */
	bool reset_owed;
	/** The frame tap of set_tap(), put on the radio from attach to detach (header, Tap). */
	nfcs_frame_tap tap;
	void *tap_user;
	/** Devices kept in @c devs (Type 2 or ISO-DEP): candidates, or 1 with the active one. */
	uint8_t count;
	/** Index in @c devs of the device chosen by select() or active. */
	uint8_t index;
	/** An enum nfcs_protocol: the one select() chose, which the activation uses. */
	uint8_t proto;
	/**
	 * discovery_start() was given NFCS_DISCOVERY_SELECT_MANUAL: a poll that
	 * keeps one device reports it as a candidate too.
	 */
	bool manual;
	/**
	 * The device of NFC-B, NFC-F or NFC-V held in CANDIDATES and SELECTED
	 * (manual mode): the target a poll_one_tech() poll activated, which
	 * select() hands on without a frame.
	 */
	struct nfcs_target other;
	/**
	 * Devices of the last NFC-B or NFC-V resolution, in the order resolved
	 * (@c count of them while @c active_tech is NFC-B or NFC-V): the
	 * candidates, or the one active. Each technology polls and activates
	 * on its own, so a poll lists the devices of one technology.
	 */
	struct nfcs_act_nfcb_dev bdevs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	struct nfcs_act_nfcv_device vdevs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	/** Pacing of the NFC-B commands: an activation by select() goes on from the poll's. */
	struct nfcs_act_nfcb_pace bpace;
	/**
	 * Type 2: a SECTOR SELECT packet 1 has been started since the last
	 * successful activation, whatever came back, so the backend does not
	 * know the tag's sector. Set when packet 1 is handed to
	 * nfcs_dig_t2t_exchange(); cleared only by an activation that succeeds,
	 * the one of a recovery included (exchange()).
	 */
	bool t2t_ss_started;
	/**
	 * Type 2: the last exchange was a SECTOR SELECT packet 1 that was
	 * acknowledged, so a 4-byte command now is its packet 2 (exchange()).
	 * Cleared by the next exchange and by every activation, also one that
	 * fails.
	 */
	bool t2t_ss_p2_due;
	/**
	 * Type 2: the sector the caller last selected, as far as the backend
	 * knows (exchange()): 0 after every activation that succeeds;
	 * NFCS_DIG_T2T_SECNO_RFU ("not known") from the moment a packet 1 is
	 * handed to nfcs_dig_t2t_exchange(); the SecNo of a packet 2 that got
	 * its passive ACK. Changed by nothing else, errors of READ and WRITE
	 * included.
	 */
	uint8_t t2t_sector;
	/** Entries in @c slept, oldest first. */
	uint8_t slept_count;
	/** Earliest start of the next poll. */
	k_timepoint_t next_poll;
	/**
	 * End of the start window (CONFIG_NFC_STACK_DIGITAL_POLL_START_MS), set by
	 * discovery_start().
	 */
	k_timepoint_t start_until;
	/**
	 * Earliest next field-on: tFIELD_OFF after the field was last switched
	 * off. In the past if it was never switched off.
	 */
	k_timepoint_t field_on_ok;
	/** Devices of the last Collision Resolution; kept ones first. */
	struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	/** The sleep list: NFCID1s of targets released with SLEEP. */
	struct nfcs_digital_slept slept[NFCS_DIGITAL_SLEPT_MAX];
	/** ISO-DEP state of the active target; valid in ACTIVE when its SEL_RES is ISO-DEP. */
	struct nfcs_dig_isodep isodep;
	/**
	 * The answer to a Type 2 exchange, CRC_A included; for ISO-DEP
	 * the two blocks of digital_isodep.h (NFCS_DIG_ISODEP_BUF_SIZE); for NFC-F
	 * the frame with its LEN byte. NFCS_DIGITAL_BUF_SIZE bytes, asserted
	 * above to hold the largest frame of every enabled feature.
	 */
	uint8_t buf[CONFIG_NFC_STACK_DIGITAL_BUF_SIZE];
};

/**
 * @brief Remember a target released with NFCS_RELEASE_SLEEP.
 *
 * Called by deactivate() once SLP_REQ, or S(DESELECT) whatever its answer
 * on air (a stated departure, deactivate() below), was sent and the field is
 * off. Nothing is added for a
 * random NFCID1 (single size, nfcid1_0 = NFCS_DIG_NFCA_NFCID1_RANDOM), for a
 * fixed non-unique one (single size, nfcid1_0 = xFh; both Digital 2.3
 * Table 17), or for one already in the list. A full list drops
 * its oldest entry first.
 *
 * Pure bookkeeping on @p data: thread only (as every op but abort()), does
 * not block, touches no radio.
 *
 * @param data The backend's data.
 * @param dev  The device released.
 */
void nfcs_digital_slept_add(struct nfcs_digital_data *data, const struct nfcs_act_nfca_device *dev);

/**
 * @brief Apply the sleep list to the result of one poll.
 *
 * Every device whose NFCID1 (length and bytes) is in the list gets its bit
 * in the returned mask (bit i for @p devs[i]). If @p complete is true, every
 * list entry that matched no device is forgotten: the poll saw every device
 * that answered, so that tag has left the field or did not answer for the
 * whole poll (file comment, the sleep list). If @p complete is false the
 * list is not changed, since a device in it may simply not have been
 * reached.
 *
 * Pure bookkeeping on @p data: thread only, does not block, touches no radio.
 *
 * @param data     The backend's data.
 * @param devs     Devices of this poll's Collision Resolution.
 * @param count    Entries in @p devs, 0 to NFCS_ACT_NFCA_DEVICES_LIMIT.
 * @param complete True if nothing answered the SENS_REQ of detection, or if
 *                 nfcs_act_nfca_resolve() reported @c complete (it ended at
 *                 Symbol 1 or Symbol 22, activity_nfca.h).
 *
 * @return The mask of devices in @p devs that are not to be reported.
 */
uint8_t nfcs_digital_slept_poll(struct nfcs_digital_data *data,
				const struct nfcs_act_nfca_device *devs, uint8_t count,
				bool complete);

/** The ops; reached through an instance's `api` pointer only. */
extern const struct nfcs_backend_api nfcs_digital_api;

/**
 * @brief Define a digital backend named @p _name over the radio @p _rf.
 *
 * The `const struct nfcs_backend`, its config, its data and its wake
 * semaphore, all in static storage. @p _rf is any radio of rf.h, its own
 * handle, an expression usable in a static initialiser; whether it can poll
 * NFC-A is checked by discovery_start(). backend/digital_dt.c defines one
 * per devicetree node a register-level radio provider serves, named
 * NFCS_BACKEND_DT_NAME(node) for NFCS_STACK_DT_DEFINE() (stack.h). A test
 * defines one over any radio, the fake provider's included.
 */
#define NFCS_DIGITAL_DEFINE(_name, _rf)                                                            \
	static K_SEM_DEFINE(_name##_wake, 0, 1);                                                   \
	static struct nfcs_digital_data _name##_data;                                              \
	static const struct nfcs_digital_config _name##_config = {                                 \
		.rf = (_rf),                                                                       \
		.wake = &_name##_wake,                                                             \
	};                                                                                         \
	extern const struct nfcs_backend _name;                                                    \
	const struct nfcs_backend _name = {                                                        \
		.api = &nfcs_digital_api,                                                          \
		.config = &_name##_config,                                                         \
		.data = &_name##_data,                                                             \
	}

/*
 * What each op of the digital backend does. The ops and their api object
 * are static in digital_backend.c; they are reached through an instance's
 * `api` pointer only. Every op
 * is thread only unless stated; none may be called from an interrupt except
 * abort().
 *
 * get_caps(be, caps)
 *   Writes poll_techs = the technologies this build polls (NFC-A, and
 *   NFC-B, NFC-F and NFC-V with CONFIG_NFC_STACK_POLL_B, _F and _V),
 *   listen_techs = 0,
 *   max_xfer = NFCS_DIGITAL_MAX_XFER, max_targets =
 *   NFCS_ACT_NFCA_DEVICES_LIMIT. Does not touch the radio, does not block.
 *   Returns 0.
 *
 * discovery_start(be, cfg)
 *   Does not touch the chip, does not block. IDLE -> POLLING, attached to
 *   the radio (nfcs_rf_attach(), file comment); @c next_poll
 *   is left as stop() set it (or as defined, in the past), so the first
 *   poll is due at once, unless the field was switched off less than
 *   tFIELD_OFF ago: then it is due when tFIELD_OFF has passed. The sleep
 *   list is empty (stop() emptied it, or it never had an entry).
 *   0         started.
 *   -EINVAL   @p cfg is NULL.
 *   -ENOTSUP  cfg->poll_techs is 0 or names a technology this build does
 *             not poll (struct nfcs_discovery_cfg has no listen request to
 *             refuse), or the radio has no RF tier for a poll technology
 *             asked for, or no direct claim.
 *   -ENODEV   the radio's chip device is not ready (nfcs_rf_attach()).
 *   -EBUSY    not IDLE, or the radio has another user: claimed directly
 *             (nfcs_rf_claim()), or another stack attached. From a
 *             successful start until stop() a direct claim fails with
 *             -EBUSY in turn.
 *   -ECANCELED cancelled.
 *   On error nothing changes.
 *
 * wait_event(be, evt, timeout)
 *   Blocks until an event, @p timeout, a cancel or an error. @p timeout may
 *   be K_NO_WAIT or K_FOREVER. evt->rx and evt->rx_cap are not used.
 *   A poll that has started runs to its end, so the call can return after
 *   @p timeout by up to one poll, which takes at most
 *     R + S + G + Nf x (500 us + B(7, NFCS_DIG_NFCA_NRT_FC(1))) + P + I + E
 *   with B() the bound of nfcs_dig_nfca_frame() (digital_nfca.h; 7 bytes, a
 *   SEL_REQ, is the longest NFC-A command sent, with the CRC_A the radio
 *   adds):
 *   - R: nfcs_rf_claim_attached(), the radio's wake-up, bounded by its
 *     provider; none while the radio is held;
 *   - S: nfcs_rf_set_mode() and nfcs_rf_field() on, bounded by the provider;
 *   - G: the GT_A sleep, 5.1 ms rounded up to whole system ticks plus two
 *     ticks;
 *   - Nf frames: one SENS_REQ and one SLP_REQ of detection, one ALL_REQ;
 *     for each of at most d = NFCS_ACT_NFCA_DEVICES_LIMIT resolutions
 *     (a device resolved a second time counts again, activity_nfca.h), at
 *     most 3 cascade levels of at most 33 SDD_REQ and one SEL_REQ; after
 *     each resolution one SLP_REQ and one SENS_REQ, except that the one
 *     that reaches the limit is followed by no SENS_REQ and, when it stored
 *     a device, by no SLP_REQ; one SLP_REQ in step 5, only for a device
 *     left selected at the limit; one ALL_REQ and 3 SEL_REQ in the
 *     activation. The bound is reached at the limit: Nf <= 2 + 1 + 102 d +
 *     2 (d - 1) + 1 + 4 = 104 d + 6 = 422, whichever resolution comes last
 *     (an air error during the last resolution gives at most 421; ending at
 *     Symbol 22 after j < d resolutions gives 3 + 104 j + 4, at most 319).
 *     With k cards in the field it is lower when the chip reports no
 *     collision that is not one, and every card stays asleep after its
 *     SLP_REQ: an SDD_REQ after a collision carries the collided bit set to
 *     1 (Activity 2.3 Req 9.3.4.12) and only cards whose bits match answer
 *     it (Digital 2.3 section 6.7.1), so each collision leaves fewer cards
 *     answering and a cascade level sees at most k - 1 of them: Nf <=
 *     3 d (k + 1) + 2 d + 7 with d = min(k, 4) (for k below 4, k rounds each
 *     end with one SLP_REQ and one SENS_REQ, the last one unanswered, and no
 *     step 5 SLP_REQ; for k of 4 or more one frame fewer). A damaged answer
 *     the chip reports as a collision (digital_nfca.h,
 *     nfcs_dig_nfca_sdd_collision()) costs SDD_REQ beyond that, and a card
 *     that does not stay asleep costs rounds, but neither passes 422;
 *   - P: the 600 us busy wait after each SLP_REQ (nfcs_dig_nfca_slp_req(),
 *     FDT_A,PP,SLP_REQ,MIN), at most d + 1 of them (detection, then one per
 *     round, or d - 1 rounds and one more at the limit, for a device seen
 *     again or in step 5);
 *   - I: for an ISO-DEP device, one RATS, 500 us + B(2,
 *     NFCS_DIG_ISODEP_RATS_WAIT_FC), and the SFGT sleep of
 *     nfcs_dig_isodep_activate() (at most 5.41 s plus two ticks for SFGI 14);
 *     none for a Type 2 device;
 *   - E: at the end of a poll that gives no event, nfcs_rf_field() off and
 *     nfcs_rf_release(), which puts the chip in its lowest-power state.
 *   The bound is formal: it lets every frame run to the bound rf.h gives
 *   nfcs_rf_transceive(), where a frame on air takes a few ms. In
 *   SELECTED the activation's 4 frames, I and E come before the loop below.
 *   In POLLING: loop { if @c next_poll has come, run a poll (file comment);
 *   if it gives an event, return it; else sleep until the earlier of
 *   @c next_poll and the end of @p timeout (with CONFIG_NFC_STACK_POLL_LPCD,
 *   in low-power card detection, which a detection ends early: Power); at
 *   the end of @p timeout return -EAGAIN }. With K_NO_WAIT one poll runs if it is due.
 *   In SELECTED: nfcs_act_nfca_activate() on the chosen device, for the
 *   protocol NFCS_PROTO_ISO_DEP then nfcs_dig_isodep_activate(); on 0 -> ACTIVE and
 *   ACTIVATED; on an air error from either the device is gone (field off,
 *   put, POLLING) and the call returns DEACTIVATED at once, without polling
 *   on: the loop above, and discovery, resume at the next wait_event().
 *   In CANDIDATES (select() was not called): the candidates are dropped as
 *   after a poll that found nothing, and the loop above goes on.
 *   Events:
 *   - NFCS_BE_EVT_ACTIVATED (POLLING or SELECTED -> ACTIVE), target =
 *     { tech NFCS_TECH_A, protocol NFCS_PROTO_T2T, or NFCS_PROTO_ISO_DEP
 *     when nfcs_dig_isodep_sel_res() of its SEL_RES; max_xfer
 *     NFCS_DIGITAL_MAX_XFER for Type 2, NFCS_DIG_ISODEP_MAX_XFER for ISO-DEP
 *     (the same value, asserted); id = the device's NFCID1, nfcid1_0 first,
 *     id_len = its length, 4, 7 or 10 }. NFCS_TARGET_ID_MAX (stack.h) is at
 *     least NFCS_DIG_NFCA_NFCID1_MAX; the implementation asserts it at build
 *     time.
 *   - NFCS_BE_EVT_DISCOVERED (POLLING -> CANDIDATES), count = devices kept,
 *     2 to NFCS_ACT_NFCA_DEVICES_LIMIT; 1 to the limit with
 *     NFCS_DISCOVERY_SELECT_MANUAL.
 *   - NFCS_BE_EVT_DEACTIVATED (SELECTED -> POLLING): the chosen device's
 *     activation failed on air.
 *   No other event.
 *   0          @p evt holds the event.
 *   -EAGAIN    @p timeout ended with nothing to report; still POLLING, field
 *              off, the radio given back (a release owed after a failed one,
 *              file comment).
 *              Candidates of an earlier DISCOVERED that were not selected
 *              are dropped.
 *   -EIO       the radio misbehaved (any of its calls returned -EIO, or a
 *              code this layer does not expect). The field is switched off
 *              and the radio given back as far as it allows (a failed
 *              release is owed, file comment); POLLING; @c next_poll = now +
 *              tFIELD_OFF.
 *   -ECANCELED cancelled. Field and radio stay as they were for stop().
 *   -EBUSY     IDLE or ACTIVE.
 *
 * select(be, index, protocol)
 *   CANDIDATES -> SELECTED with @c index = @p index and @c proto = @p protocol.
 *   No frame, does not block; the activation runs in the next wait_event(),
 *   which reports it, and sends RATS only when @p protocol is NFCS_PROTO_ISO_DEP.
 *   0          chosen.
 *   -EINVAL    @p index >= the count reported, or the device does not offer
 *              @p protocol (candidates() gives what it offers); the
 *              candidates stay.
 *   -EBUSY     not CANDIDATES.
 *   -ECANCELED cancelled.
 *
 * candidates(be, out, cap, count)
 *   In CANDIDATES: devs[0..count) as struct nfcs_candidate, min(@p cap, count)
 *   of them to @p out and count to @p count: tech NFCS_TECH_A, id = NFCID1
 *   with its length, nfca.sens_res and nfca.sel_res as the ACTIVATED event
 *   gives them, protocols = BIT(NFCS_PROTO_T2T) for a Type 2 SEL_RES,
 *   BIT(NFCS_PROTO_ISO_DEP) for an ISO-DEP one (never both, Digital 2.3
 *   Table 20). No frame, does not block.
 *   0          copied.
 *   -EBUSY     not CANDIDATES.
 *
 * NFCS_DISCOVERY_SELECT_MANUAL in the configuration of discovery_start(): a
 * poll that keeps one device reports it as DISCOVERED with count 1 and
 * enters CANDIDATES, instead of activating it. NFC-B devices stay as they were
 * resolved: candidates() gives each with tech NFCS_TECH_B, id = NFCID0,
 * nfcb.sensb_res (byte 2 on, as received) and protocols = BIT(NFCS_PROTO_ISO_DEP)
 * for a Type 4B device, else BIT(NFCS_PROTO_NONE); select(i, that protocol)
 * goes to SELECTED, -EINVAL for any other, and the next wait_event()
 * activates it: ATTRIB for ISO-DEP (a device in SLEEP_B first woken with
 * ALLB_REQ, Activity 2.3 section 9.4.5), for NFCS_PROTO_NONE no ATTRIB, the
 * others put to sleep again so that its frames reach it alone. NFC-V devices
 * likewise, protocols = BIT(NFCS_PROTO_T5T), with no frame to activate (the
 * Type 5 commands carry the UID). NFC-F: the device is activated by the poll
 * already (one protocol, no choice to make): candidates() gives it with tech,
 * id, id_len, a zero nfca and protocols = BIT(its protocol); select(0, that
 * protocol) goes to SELECTED, -EINVAL for any other; the next wait_event()
 * reports ACTIVATED with that target and sends no frame. Not selected, the
 * devices are dropped as above: field off, radio given back.
 *
 * exchange(be, xfer)
 *   By the protocol of the active target.
 *   Type 2: nfcs_dig_t2t_exchange() with @c buf. Waits for each answer as
 *   that function's step 1 says: for READ, WRITE and SECTOR SELECT packet 1
 *   at most FDT_T2T,x,MAX + Delta T_POLL less NFCS_DIG_T2T_NRT_MARGIN_FC,
 *   and never longer than @c xfer->timeout; for any other command as long as
 *   @c xfer->timeout says. A READ or WRITE whose answer is damaged is sent
 *   once more by that function (Digital 2.3 Req 12.6.1.1). An answer to a
 *   READ that is a 4-bit ACK or NACK, or not 16 bytes, is -EPROTO there.
 *   Recovery after a Protocol or Timeout Error (Digital 2.3 Req 12.6.1.2,
 *   its first option; Activity 2.3 Req 9.4.4.1). Such an error to READ,
 *   WRITE or SECTOR SELECT makes the tag fall back to IDLE or SLEEP_A (the
 *   NOTE under Req 12.6.1.2, in the states of the Type 2 Tag Technical
 *   Specification it refers to). Where the tag's sector is then is not
 *   given: Type 2 Tag Operation 1.1 RQ_T2T_CSE_017 gives sector 0 only after
 *   power-up or a protocol infringement it does not define, and its Appendix
 *   D keeps a tag that refused packet 2 in its old sector. KNOWN LIMIT: the
 *   backend takes a newly activated tag to be in sector 0; it does not know
 *   it. After an activation that followed an error of a SECTOR SELECT packet
 *   the sector is not known, and the caller selects again before it
 *   addresses a block. "Recovery" below is: the device is marked
 *   asleep and nfcs_act_nfca_activate() runs once (one ALL_REQ, one SEL_REQ
 *   per cascade level, no SLP_REQ); its -EIO or -ECANCELED is returned as it
 *   is, and if it fails on air the first error is returned, the tag may no
 *   longer be listening, and the caller is to release it with deactivate().
 *   The backend keeps one flag for the active Type 2 target,
 *   @c t2t_ss_started: "a SECTOR SELECT packet 1 has been started since the
 *   last activation that succeeded". It is set for every packet 1 handed to
 *   nfcs_dig_t2t_exchange(), whatever comes back (ACK, NACK, a damaged
 *   frame, silence, a wait the caller cut, -EIO or -ECANCELED) and also with
 *   NFCS_XFER_NO_RX: from then on the backend does not know the tag's
 *   sector. Only an activation that succeeds clears it, the one of a
 *   recovery included; a recovery whose activation fails, on air or with
 *   -EIO or -ECANCELED, leaves it set, so a caller that sends a READ or
 *   WRITE again without releasing the target still gets no resend after
 *   its next recovery. Packet 2 is expected (a second flag) only after an
 *   ACK to packet 1; every activation, also one that fails, ends that.
 *   With the flag the backend keeps @c t2t_sector, the sector the caller
 *   last selected: 0 after every activation that succeeds (with the flag
 *   cleared), not known (NFCS_DIG_T2T_SECNO_RFU) from the moment a packet 1
 *   is handed over (with the flag set), and the SecNo of a packet 2 once its
 *   passive ACK came (a SecNo of FFh, or a packet 2 sent with
 *   NFCS_XFER_NO_RX, leaves it not known). Nothing else changes it: after an
 *   error of a READ or WRITE it still names the sector the command was meant
 *   for. The tag layer keeps its own S from the same exchanges
 *   (subsys/nfc_stack/tag/t2t.h, "Sectors"). Where the two differ, the one
 *   that knows less acts safely: the tag layer takes the sector as not known
 *   after any error of a SECTOR SELECT packet and selects again before its
 *   next block, while the backend takes sector 0 after a good activation;
 *   after a recovery whose activation failed, which the tag layer cannot
 *   see, the backend's record keeps the sector it named, and its next
 *   recovery that succeeds selects that sector again before any resend.
 *   By command and outcome:
 *   - READ or WRITE, -EPROTO (a NACK, any other 4-bit value, and for a READ
 *     the answers above) or -ETIMEDOUT: recovery. Let f and s be the flag
 *     and @c t2t_sector when the error came. If the recovery's activation
 *     succeeded:
 *     - f clear: the command is sent once more by nfcs_dig_t2t_exchange()
 *       and its result is the result of the exchange (the tag is taken to be
 *       in sector 0, where the command was meant to go).
 *     - f set and s known: the backend selects s again, then sends the
 *       command once more, and that result is the result of the exchange.
 *       To select: packet 1 (NFCS_DIG_T2T_SECTOR_SELECT,
 *       NFCS_DIG_T2T_SECTOR_SELECT_2) through nfcs_dig_t2t_exchange() with
 *       @c xfer->timeout, which must be acknowledged; then packet 2 (s and
 *       three bytes 00h), whose answer is looked for during at least
 *       NFCS_DIG_T2T_SEL2_WAIT_FC (20 ms; up to one system tick more,
 *       digital_t2t.h) and must not come. Both update the flag
 *       and @c t2t_sector as any packet 1 and 2 do, so after a good
 *       selection the flag is set and @c t2t_sector is s again. Also for s =
 *       0: CHOSEN, so that the resend lands in s whether or not the tag's
 *       fall-back reset its sector (Type 2 Tag Operation 1.1 Appendix D and
 *       Digital 2.3 Req 12.6.1.2 disagree on whether it falls back at all).
 *       If the selection fails in any way (no ACK to packet 1, an answer to
 *       packet 2, -EIO, -ECANCELED), there is no further recovery and no
 *       resend: -EIO and -ECANCELED are returned as they are, any other
 *       failure as the first error; @c t2t_sector is then not known.
 *     - f set and s not known: the first error is returned and nothing more
 *       is sent: the tag's sector is not known, and the command may have
 *       been meant for another sector, where a WRITE resent could land in
 *       the wrong sector and succeed.
 *     "Data Exchange" again (Req 12.6.1.2) is read as: the command resent
 *     for READ and WRITE in the sector it was meant for, left to the caller
 *     for SECTOR SELECT. CHOSEN.
 *   - SECTOR SELECT packet 1. The flag is set before it is sent. Nothing is
 *     ever sent again: the caller repeats the sequence from packet 1. By
 *     outcome, and the tag's state after it:
 *     - an ACK: 0; the tag waits for packet 2, still in its old sector;
 *     - -EPROTO (a NACK, any other 4-bit value) or a -ETIMEDOUT after the
 *       full wait: recovery, then the first error. After a recovery that
 *       succeeded the tag is active, taken to be in sector 0 (its sector is
 *       not known, KNOWN LIMIT above), and the flag is clear;
 *       after one that failed the tag may not be listening and the flag
 *       stays set;
 *     - -EBADMSG (damaged, packet 1 has no retry): returned with no
 *       recovery. The tag may have sent an ACK that was damaged and wait for
 *       packet 2, or may have fallen back to IDLE or SLEEP_A;
 *       the sector is unknown until the next activation;
 *     - -ETIMEDOUT after a wait the caller cut (below): no recovery; the
 *       tag may still answer late and then wait for packet 2;
 *     - with NFCS_XFER_NO_RX: 0, no answer looked at; the tag may wait for
 *       packet 2 or have fallen back, as after -EBADMSG;
 *     - -EMSGSIZE, -EIO, -ECANCELED: returned as they are; whether packet 1
 *       reached the tag is not known.
 *     In every case but the ACK, a 4-byte command that follows is not taken
 *     as packet 2 (it is NFCS_DIG_T2T_CMD_OTHER and returned as it is); if
 *     the tag takes it as packet 2 and changes sector, the flag is already
 *     set, so no READ or WRITE is resent into the wrong sector.
 *   - SECTOR SELECT packet 2, recognised as a command of
 *     NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN bytes in the exchange right after a
 *     packet 1 that got an ACK: its silence is the passive ACK and is
 *     returned as -ETIMEDOUT with no recovery. The window for an answer is
 *     the caller's timeout for a caller's packet 2 (digital_t2t.h, step 1:
 *     packet 2 is NFCS_DIG_T2T_CMD_OTHER; the tag layer gives it
 *     NFCS_T2T_SEL2_TIMEOUT_MS, at least 21 ms, 30 ms at a 100 Hz tick), and
 *     at least NFCS_DIG_T2T_SEL2_WAIT_FC for the backend's own packet 2.
 *     Both are longer than PAT_T2T,SL,MAX of Digital 1.0 Req 9.8.3.3, a
 *     departure t2t.h and digital_t2t.h state. The flag stays set, whatever
 *     sector it named, and @c t2t_sector becomes that SecNo. Any answer to it, an ACK, a NACK, a
 * damaged or a whole frame, is a Protocol Error (same Req): recovery, then -EPROTO, nothing resent.
 * With NFCS_XFER_NO_RX no answer is looked at and the result is returned as it is.
 *   - Caller's timeout. An -ETIMEDOUT after a wait that @c xfer->timeout cut
 *     short (the @c cut that nfcs_dig_t2t_exchange() reports: the time left
 *     of the timeout, measured once when it chose its wait, was shorter than
 *     the document's wait for READ, WRITE or SECTOR SELECT packet 1) is
 *     returned with no recovery and nothing resent: the tag was not given
 *     the time it is allowed, so no Timeout Error in the document's sense
 *     has occurred. With an absolute timeout the decision is likewise the
 *     one the exchange made when it chose its wait: a wait made in full is
 *     a Timeout Error and is recovered, however near the deadline is by
 *     then. The tag may still answer late, and a WRITE may still be carried
 *     out. The caller either releases the target, or waits out the
 *     document's time and goes on; the next command then meets a tag in
 *     step.
 *   - -EMSGSIZE (the answer does not fit @c xfer->rx_cap), -EBADMSG after
 *     the retry, -EIO and -ECANCELED: returned as they are, no recovery. An
 *     answer too long for the caller's buffer breaks no rule of the tag.
 *   - Any other command: returned as nfcs_dig_t2t_exchange() returns it; no
 *     recovery.
 *   State the tag is left in. After 0: as the command left it; after a
 *   resend that followed a selection, in the sector selected, the flag set.
 *   After a recovery that ended in its activation and was followed by no
 *   selection: active again, taken to be in sector 0, the flag clear. After a failed
 *   selection: possibly not listening, the flag set, @c t2t_sector not known.
 *   After a recovery whose activation failed: possibly not
 *   listening, the flag unchanged. After the second failure of a resent
 *   READ or WRITE (its -EPROTO or -ETIMEDOUT is returned as it is) the tag
 *   may again not be listening; the next READ or WRITE recovers it in the
 *   same way. After a
 *   wait the caller cut short: possibly still busy with the command.
 *   An SLP_REQ (50h 00h) sent through this call is not recognised: the
 *   1.1 ms that must follow it (FDT_A,PP,SLP_REQ,MIN) is not kept, and the
 *   backend still holds the target active. It must not be sent this way;
 *   release the target with deactivate().
 *   Bound. A Type 2 exchange sends the command at most four times (the
 *   first frame and its retry, and after a recovery the same two again)
 *   with one activation and at most one selection (one packet 1, one packet
 *   2) between, and returns within four times the bound of
 *   nfcs_dig_t2t_exchange()'s one frame, plus one ALL_REQ and three SEL_REQ,
 *   each 500 us + B(7, NFCS_DIG_NFCA_NRT_FC(1)), plus the bound of one frame
 *   of packet 1 with @c xfer->timeout and of one frame of packet 2 with the
 *   no-response time NFCS_DIG_T2T_SEL2_WAIT_FC. No selection follows the
 *   recovery of a READ or WRITE sent while the flag was clear.
 *   ISO-DEP: nfcs_dig_isodep_exchange() with @c isodep and @c buf.
 *   @c xfer->timeout is a budget for the whole answer, checked between
 *   blocks; a wait for a card block already begun lasts as long as the
 *   protocol requires, and the S(WTX) response owed to the first request
 *   after each I-block or R-block is sent even once the budget has run out
 *   (Digital 2.3 Req 16.2.5.2), so the call may overrun the budget by one
 *   protocol wait, one extended wait and the times of two frames (that
 *   function's Bound). Once it has returned
 *   -ETIMEDOUT, -EBADMSG or -EPROTO, or -ECANCELED or -EIO, after a frame of
 *   it went out, the session is dead: every later exchange returns -EPROTO
 *   at once and sends nothing, until deactivate() releases the target and a
 *   poll activates it again (that function's Session). -EMSGSIZE for an
 *   answer that did not fit leaves the session usable.
 *   Returns within the bound the function called states. The state stays
 *   ACTIVE whatever the result.
 *   Codes: those of the function called, and -ENOTCONN when not ACTIVE.
 *
 * send(be, tx, tx_len, timeout)
 *   -ENOTSUP always. Does not block.
 *
 * deactivate(be, mode)
 *   NFCS_RELEASE_SLEEP: Type 2, nfcs_act_nfca_sleep() (Activity 2.3
 *   Reqs 9.6.6.1 and 9.6.6.2); ISO-DEP, nfcs_dig_isodep_deselect() (Activity
 *   2.3 Req 9.6.5.1), also
 *   on a dead session, whose -ETIMEDOUT, -EBADMSG and -EPROTO are logged
 *   and count as released, since the field goes off next. Its -EIO and
 *   -ECANCELED as below. KNOWN DEPARTURE from Activity 2.3 Req 9.6.5.2,
 *   which sets the sleep flag only on receipt of the S(DESELECT) response:
 *   a release whose S(DESELECT) got no clean answer still counts as
 *   released with SLEEP, and the card is remembered in the sleep list. If abort()
 *   came during the frame, -ECANCELED (below). NFCS_RELEASE_DROP: no
 *   frame. Then field off, the radio given back, and only then, for SLEEP,
 *   nfcs_digital_slept_add(); ACTIVE -> POLLING, @c next_poll = now + the
 *   larger of the poll period and tFIELD_OFF. Blocks for at most one
 *   SLP_REQ or S(DESELECT), the field-off and the radio's release. With DROP a device still
 *   in the field is found again at the next poll; with SLEEP it is not
 *   reported while it stays (the sleep list), unless its NFCID1 is random
 *   or non-unique. NFCS_RELEASE_FIELD_RESET: as DROP, but @c next_poll =
 *   now + tFIELD_OFF only, the least the field stays off (Activity 2.3 Req
 *   7.1.1.1); the sleep list is kept.
 *   0          released.
 *   -EINVAL    @p mode is none of the three values.
 *   -ENOTCONN  not ACTIVE.
 *   -EIO       the radio misbehaved; still ACTIVE (rw.h: "the target stays
 *              active"), the field may already be off; nothing remembered;
 *              only stop() follows. After a failed field-off the radio is
 *              still held; after a failed release one is owed.
 *   -ECANCELED cancelled, before the call or during its SLP_REQ or
 *              S(DESELECT) (the frame then ran to its end); state unchanged:
 *              still ACTIVE, field on, radio held; nothing remembered;
 *              only stop() follows.
 *
 * reactivate(be, evt)
 *   ACTIVE NFC-A device only (another technology -ENOTSUP, not ACTIVE
 *   -ENOTCONN). ISO-DEP: nfcs_dig_isodep_deselect() first, its air errors
 *   ignored. Then the device's sleep flag set and nfcs_act_nfca_activate()
 *   (ALL_REQ, a SEL_REQ per cascade level of its NFCID1; Activity 2.3
 *   section 9.4), once more after a -ETIMEDOUT (a card still in ACTIVE_A
 *   takes the first ALL_REQ as OTHER and returns to IDLE, Req 6.6.1.5); for
 *   ISO-DEP then nfcs_dig_isodep_activate() (RATS), a new session. The field
 *   stays on. 0: @p evt as for ACTIVATED; the Type 2 sector taken to be 0,
 *   no SECTOR SELECT started. An air error left: field off, the radio given
 *   back, nothing remembered, ACTIVE -> POLLING after the poll period,
 *   -ENOTCONN. -EIO, -ECANCELED: still ACTIVE, as for deactivate(). Blocks
 *   for at most an S(DESELECT), two activations and a RATS.
 *
 * t3t_poll(be, sc, rc, tsn, res, res_cap, res_count)
 *   With CONFIG_NFC_STACK_POLL_F; ACTIVE NFC-F target only (another
 *   technology -ENOTSUP, not ACTIVE -ENOTCONN). nfcs_act_nfcf_poll() at
 *   212 kbit/s, the rate of poll_f(): one SENSF_REQ, the wait to the end of
 *   its last slot; a Valid SENSF_RES is stored as rw.h says, RD FFh FFh when
 *   it has none; nothing answering, a damaged or an invalid answer, 0 with
 *   *res_count 0. At most one response (activity_nfcf.h, KNOWN LIMIT). The
 *   state stays ACTIVE. The radio's -EIO, -ECANCELED; any other radio error
 *   -EIO. Blocks for TDELAY + (TSN + 1) TTIMESLOT + FDTF,PP,MIN and the
 *   frame.
 *
 * presence(be)
 *   No frame, does not block. -EAGAIN when ACTIVE (a Type 2 device can only
 *   be checked with a command of the tag layer's choosing; the documents
 *   describe no ISO-DEP presence check); -ENOTCONN otherwise.
 *
 * abort(be)
 *   Any thread or an interrupt; does not block; does not log. Sets
 *   @c cancelled and gives @c wake; on an attached radio it also calls
 *   nfcs_rf_abort() while an NFC-B, NFC-F or NFC-V activity runs, and with
 *   CONFIG_NFC_STACK_POLL_LPCD on a radio with NFCS_RF_FEAT_LPCD (Cancel). An abort() that arrives
 * while stop() runs may stay pending after it (stop() clears the flag at one point in its run); the
 * core does not abort during stop().
 *
 * stop(be)
 *   Any state, also IDLE; any thread (rf.h lets another thread give the
 *   radio back while no call is in progress on it). If the radio is held:
 *   nfcs_rf_field() off, then nfcs_rf_release(); both are attempted. If a
 *   release is owed: the radio is claimed and released again. Then: @c cancelled
 *   cleared (a give left on @c wake costs the next sleep one more loop),
 *   candidates dropped, sleep list emptied, IDLE,
 *   and @c next_poll = @c field_on_ok: the earliest moment a new discovery
 *   may switch the field on, tFIELD_OFF after it was last switched off (by
 *   this call or earlier), or now if that has passed. The poll period does
 *   not apply after stop(). Last, the backend detaches from the radio, so
 *   that a direct claim may take it. Blocks for the field-off and the
 *   radio's release.
 *   0    the field is off and the radio given back.
 *   -EIO field-off or release failed; the backend is IDLE and detached all
 *        the same. After a failed release one is owed: the next stop(), or
 *        the end of the next poll, gives it again. After a failed
 *        field-off the field may be on.
 */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_DIGITAL_BACKEND_H_ */
