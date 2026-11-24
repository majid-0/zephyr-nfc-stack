/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 6.3 to 6.7, 7.1, 9.2.1, 9.2.3, 9.3.1,
 *          9.3.4 (Figure 8), 9.4.4 (Figure 14), 9.6.6 and Appendix C Table 26; NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.9
 */

/**
 * @file
 * @brief The NFC-A poll activities for the Type 2 Tag platform and ISO-DEP
 *        devices.
 *
 * Technology Detection, Collision Resolution, Device Activation and Device
 * Deactivation of Activity 2.3 section 9, for a poller that polls NFC-A only
 * and activates the Type 2 Tag platform and ISO-DEP devices (Device
 * Activation Symbols 0 and 3 to 10; Symbol 12, RATS, is
 * nfcs_dig_isodep_activate() of digital_isodep.h). Each function runs one
 * activity, or the part of it named, by calling digital_nfca.h; the field,
 * the guard time and the radio's claim belong to the caller
 * (digital_backend.h).
 *
 * Configuration parameters, fixed (Activity 2.3 section 9.2.1, Table 8 and
 * section 9.3.1, Table 11): CON_POLL_A = 1, CON_POLL_ACM = CON_POLL_B =
 * CON_POLL_F = CON_POLL_V = CON_POLL_P = 0, CON_BAIL_OUT_A = 0 (moot with one
 * technology), CON_ANTICOLL = 1 (with 0 no Type 2 device could be resolved),
 * CON_DEVICES_LIMIT_A = NFCS_ACT_NFCA_DEVICES_LIMIT.
 *
 * Errors. The functions here return the codes of digital_nfca.h. What each
 * activity does on a Transmission, Protocol or Timeout Error is stated per
 * function. Activity 2.3 gives no retry count for any of them; none is made.
 *
 * Rules for every function here: thread only, never from an interrupt; it
 * blocks, for at most the frames it names, each bounded as in
 * nfcs_dig_nfca_frame(); the radio is owned, in poll NFC-A and has its field
 * on; @p cancel is checked before every frame (by nfcs_dig_nfca_frame()), so
 * a cancel ends the activity before its next frame with -ECANCELED. It logs
 * the cause of every error return and every device found or put to sleep at
 * debug level, in the log module nfc_stack_digital.
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_ACTIVITY_NFCA_H_
#define NFC_STACK_BACKEND_DIGITAL_ACTIVITY_NFCA_H_

#include <stdbool.h>
#include <stdint.h>

#include <nfc_stack/rf.h>
#include <zephyr/sys/atomic.h>

#include "digital_nfca.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * CON_DEVICES_LIMIT_A: devices resolved in one Collision Resolution, after
 * which it ends although collisions may be pending (Activity 2.3 Table 11,
 * an integer with no value given; Req 9.3.4.20). CHOSEN: CONFIG_NFC_STACK_TARGETS_MAX,
 * 1 to 4, default 4. Activity 2.3 has no profiles; the default is the value the
 * NDEF Poll Profile of Activity 1.0 set, and the Profiles specification that
 * replaces it is not on hand. It is also the backend's caps.max_targets and
 * sizes its device list and sleep list.
 */
#define NFCS_ACT_NFCA_DEVICES_LIMIT ((unsigned int)CONFIG_NFC_STACK_TARGETS_MAX)

/**
 * GT_A, Poll Mode: unmodulated carrier before the first poll command after
 * the field is switched on, 5.1 ms. Activity 2.3 Req 7.1.1.2 and the NOTE to
 * Req 9.2.3.18, Appendix C Table 26.
 */
#define NFCS_ACT_GT_A_US 5100U

/**
 * tFIELD_OFF, Poll Mode: least time the field stays off once switched off,
 * 5.1 ms. Activity 2.3 Req 7.1.1.1, Appendix C Table 26.
 */
#define NFCS_ACT_FIELD_OFF_US 5100U

/** One device found by Collision Resolution: an element of INT_NFCIDX[]. */
struct nfcs_act_nfca_device {
	/**
	 * NFCID1, nfcid1_0 first, without cascade tags (Digital 2.3
	 * section 6.7.2, Table 16).
	 */
	uint8_t nfcid1[NFCS_DIG_NFCA_NFCID1_MAX];
	/** Bytes of @c nfcid1: 4, 7 or 10. */
	uint8_t nfcid1_len;
	/** SEL_RES of its last cascade level (GRE_SEL_RES[]). */
	uint8_t sel_res;
	/**
	 * SENS_RES of the request that preceded its resolution, byte 1 first
	 * (Digital 2.3 section 6.6.3, Table 9); 00h 00h when that request got
	 * no valid SENS_RES (several devices with different values), a value
	 * no Listener sends (Req 6.6.3.9).
	 */
	uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN];
	/**
	 * It was sent SLP_REQ and has not been selected since
	 * (INT_NFCIDX_SLEEP[]).
	 */
	bool asleep;
};

/**
 * @brief Technology Detection for NFC-A.
 *
 * Activity 2.3 Reqs 9.2.3.18 to 9.2.3.20 (Symbols 17 to 19): one SENS_REQ
 * (Req 9.2.3.18 allows SENS_REQ or ALL_REQ; SENS_REQ is chosen, as Collision
 * Resolution uses it too, Req 9.3.4.22). If anything answers, one SLP_REQ
 * (Symbol 19), and FOUND_A. A device in READY_A takes that SLP_REQ as OTHER
 * and returns to IDLE (Activity 2.3 Req 6.3.1.5), where the ALL_REQ that
 * starts Collision Resolution finds it again. The SENS_RES is not judged
 * here: Collision Resolution goes on from its own ALL_REQ.
 *
 * The caller has switched the field on and kept GT_A (Activity 2.3
 * Req 7.1.1.2, and the NOTE to Req 9.2.3.18).
 *
 * Frames: one SENS_REQ, and one SLP_REQ when it was answered (with the
 * wait after SLP_REQ of nfcs_dig_nfca_slp_req()).
 *
 * What each outcome of nfcs_dig_nfca_sens_req() means (Symbol 18):
 * - 0, or -EPROTO (a correct frame that is not a Valid Response): a
 *   Response; found.
 * - -EBADMSG: a damaged Response; found. Req 9.2.3.19 counts a SENS_RES with
 *   collisions in b5 to b1 of byte 1 as found. The radio reports a collision
 *   outside an anticollision frame as -EBADMSG without its position, so
 *   every damaged answer counts, a little wider than that requirement names.
 *   Two devices with different SENS_RES (for example different bit frame
 *   SDD codes) always collide, and are found this way.
 * - -ETIMEDOUT: no Response; not found, and no SLP_REQ is sent.
 *
 * @param rf     The radio, as for nfcs_dig_nfca_frame().
 * @param cancel The backend's cancel flag; read only.
 *
 * @retval 0          Found (FOUND_A): Collision Resolution is to run.
 * @retval -ETIMEDOUT Nothing answered.
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set.
 */
int nfcs_act_nfca_detect(const struct nfcs_rf *rf, const atomic_t *cancel);

/**
 * @brief Collision Resolution for NFC-A, after nfcs_act_nfca_detect()
 *        returned 0.
 *
 * Activity 2.3 Reqs 9.3.4.1 to 9.3.4.24 (Figure 8, Symbols 0 to 23) with
 * CON_ANTICOLL = 1 and CON_DEVICES_LIMIT_A = NFCS_ACT_NFCA_DEVICES_LIMIT:
 * 0. ALL_REQ (Symbol 0, Req 9.3.4.1). No answer (-ETIMEDOUT) ends the
 *    activity with no device and @p complete true (Symbol 1, Req 9.3.4.2:
 *    INT_COLL_PEND 0). Any answer, damaged or not valid included, is a
 *    Response, and with CON_ANTICOLL = 1 resolution starts (Symbol 2,
 *    Req 9.3.4.3, to Symbol 4).
 * 1. For each cascade level from 1: nfcs_dig_nfca_sdd_req() with no data
 *    bit; while it reports a collision at CLn bit k (k below 32), set bit k
 *    to 1 and send SDD_REQ again with k + 1 bits (Req 9.3.4.12 allows either
 *    value; 1 is chosen). An SDD_REQ so never carries more than 32 data bits
 *    (Digital 2.3 section 6.7.1, and Req 6.7.1.5: with a byte count of 6 the
 *    bit count is 0). Once nfcs_dig_nfca_sdd_req() reports all 32 CLn bits
 *    known, nfcs_dig_nfca_sel_req() with that CLn. All 32 known includes an
 *    answer whose first reported collision lies in the BCC: its CLn bits
 *    all came before the collision, the BCC is not checked (Digital 2.3
 *    Reqs 6.7.2.10 and 6.7.2.14 verify it only for an answer without
 *    collision), and the SEL_REQ is the check, since only a device whose
 *    CLn it carries answers it (Digital 2.3 section 6.8; Activity 2.3
 *    Reqs 6.3.1.2, 6.3.1.3, 6.4.1.2, 6.4.1.3 and 6.5.1.2 need a matching
 *    CLn, and Reqs 6.3.1.5, 6.4.1.4 and 6.5.1.3 send a device that does not
 *    match back to IDLE or SLEEP_A without an answer). CHOSEN, a departure
 *    from Activity 2.3 Reqs 9.3.4.9 and 9.3.4.14: after any collision in the
 *    answer they lead to Symbol 11 (from Symbol 8 through Symbols 9 and 10),
 *    and Symbol 11 (Req 9.3.4.12) would here need an SDD_REQ with 33 data
 *    bits, which Digital 2.3 section 6.7.1 (at most 32) and Req 6.7.1.5 (a
 *    byte count of 6 takes a bit count of 0) do not allow; the SEL_REQ is
 *    the way out (digital_nfca.h, nfcs_dig_nfca_sdd_collision()). Two answers
 *    equal in all 32 CLn bits have equal BCCs (the BCC is the exclusive-OR
 *    of those bytes, Digital 2.3 Table 16), so a collision first reported in
 *    the BCC means that an earlier one, in a bit where the answers differ,
 *    went unreported. If the SEL_RES says "not complete", the
 *    CLn must start with NFCS_DIG_NFCA_CT and the next cascade level
 *    follows; if it says "complete", the CLn must not start with
 *    NFCS_DIG_NFCA_CT. Either mismatch, and a fourth level, is a CT
 *    inconsistent with the NFCID1 length, which a poller MAY treat as a
 *    Syntax Error (Digital 2.3 Req 6.7.2.8), and this one does: the device is
 *    dropped and the activity ends as for any Protocol Error (Errors,
 *    below). CLn bytes after a CT are NFCID1 bytes; a CLn without CT is the
 *    last.
 * 2. The device is stored in @p devs with its NFCID1 and last SEL_RES, every
 *    kind of device, not only Type 2 (Symbols 17 and 18), unless a device
 *    with the same NFCID1 (length and bytes) is stored already in this
 *    activity. The poller takes every SLP_REQ as acknowledged (Digital 2.3
 *    Req 6.9.2.1), but a device whose SLP_REQ was lost on air, or that lost
 *    power after it, answers the SENS_REQ of Symbol 21 and is resolved
 *    again. CHOSEN: such a repeat is not stored; it is sent SLP_REQ again
 *    (Symbol 20) and the round goes on as below. Every resolution, stored or
 *    repeat, counts toward the limit of NFCS_ACT_NFCA_DEVICES_LIMIT, so a
 *    device that never stays asleep cannot make the activity longer; an
 *    activity in which a repeat was seen never ends with @p complete true.
 *    So @p devs never holds one NFCID1 twice.
 * 3. Symbol 19 (Req 9.3.4.20). If the limit of resolutions is reached, the
 *    activity ends with @p complete false, whether or not a collision was
 *    seen: a device just stored stays selected, a repeat is first sent
 *    SLP_REQ (step 2). Otherwise another round follows,
 *    whether or not a collision was seen at any level of this device: the
 *    poller always "wants to check for further devices in the operating
 *    volume", which Req 9.3.4.20 allows. CHOSEN, because a collision the
 *    radio does not report (a weaker device's answer under a stronger one's)
 *    leaves INT_COLL_PEND at 0 while a device is still unresolved; only the
 *    SENS_REQ of Symbol 21 going unanswered shows that none is left. So
 *    INT_COLL_PEND decides nothing in this poller and is not kept; the
 *    collisions are logged where they are read (digital_nfca.c). The round:
 *    SLP_REQ to this device (Symbol 20, asleep = true), SENS_REQ (Symbol 21),
 *    and then (Symbol 22):
 *    - no answer: the activity ends (Req 9.3.4.23: INT_COLL_PEND 0), with
 *      @p complete true unless a repeat was seen (step 2). Every device
 *      stored is then asleep, and every other device in the field that
 *      answers SENS_REQ would have answered;
 *    - a Valid SENS_RES that does not show bit frame SDD (b5 to b1 of byte 1
 *      with more than one bit set, Digital 2.3 Table 10): the activity ends
 *      with @p complete false (Symbols 3 and 23, Reqs 9.3.4.4 and 9.3.4.24:
 *      INT_COLL_PEND 1);
 *    - any other answer, damaged or not valid included: step 1 for the next
 *      device (Symbol 3 to Symbol 4).
 *
 * Activity 2.3 numbers INT_NFCIDX[] from 0 in Table 14 (m = 0 to M) and
 * stores the first device at INT_NFCIDX[device counter - 1], that is at 0
 * (Req 9.3.4.19); @p devs counts from 0 the same way. State the devices are
 * left in: when the activity ends at the limit with a device just stored,
 * that device is selected (ACTIVE_A, asleep = false) and the ones before it
 * are asleep; in every other end every device stored is asleep (asleep =
 * true), the last one included. The one exception, a known limit: when the
 * fourth resolution is a repeat, its SLP_REQ is the activity's last frame,
 * with no SENS_REQ after it. If that SLP_REQ is not taken either, the device
 * stays selected (ACTIVE_A) although asleep = true, and a Device Activation
 * of it in this poll fails: its ALL_REQ is OTHER for the device, which goes
 * to IDLE without answering (Activity 2.3 Req 6.6.1.5), so the SEL_REQ that
 * follows is not answered. CHOSEN, unchanged: it needs a device that ignores
 * two SLP_REQ in a row. A device that answered an SDD_REQ but did
 * not match its SEL_REQ is back in IDLE (Activity 2.3 Reqs 6.3.1.5, 6.4.1.4
 * and 6.5.1.3, by the cascade level), where the SENS_REQ of Symbol 21
 * reaches it. After an air error the device in progress may
 * instead be left in READY_A or ACTIVE_A; that does no harm, since for it
 * the ALL_REQ of a later Device Activation is OTHER (Activity 2.3
 * Reqs 6.3.1.5 and 6.6.1.5), and it does not answer the SEL_REQ built from
 * another device's NFCID1.
 *
 * Errors. Activity 2.3 says nothing of an error during Collision Resolution
 * and gives no retry. CHOSEN, smallest: a Timeout, Transmission or Protocol
 * Error on any SDD_REQ or SEL_REQ ends the activity; devices stored so far
 * stay (all asleep), the device in progress is dropped, @p complete is
 * false. A collision reported at a CLn bit where the device that answers
 * alone afterwards sends 0 leads to an SDD_REQ (bit set to 1) that nothing
 * answers: a Timeout Error, which ends the activity in the same way.
 *
 * Frames: one ALL_REQ; per cascade level at most 33 SDD_REQ (each collision
 * fixes at least one more of the 32 CLn bits, and a collision at bit 31 or
 * in the BCC leaves none to fix) and one SEL_REQ, so at most 102 frames per
 * resolution (3 levels); at most NFCS_ACT_NFCA_DEVICES_LIMIT resolutions,
 * stored or repeat (step 2). After each resolution one SLP_REQ, except for
 * a device stored by the resolution that reaches the limit, and then one
 * SENS_REQ, except after the resolution that reaches the limit. So, with r
 * resolutions finished:
 * - ending at Symbol 22 or 23: at most 1 + 104 r frames, r below the limit
 *   (313 for r = 3);
 * - ending at the limit (r = 4): at most 1 + 102 r + 2 (r - 1) + 1 = 416,
 *   one fewer when the last resolution stored its device;
 * - ending on an air error: at most 1 + 104 r + 102, r below the limit: up
 *   to 102 frames for the device in progress, which is dropped (415 for
 *   r = 3).
 *
 * @param rf     The radio, as for nfcs_dig_nfca_frame().
 * @param cancel The backend's cancel flag; read only.
 * @param devs   Out: the devices found, in the order resolved, each NFCID1
 *               once. Borrowed.
 * @param count    Out: number of devices in @p devs, 0 to the limit.
 * @param complete Out: true if the activity ended at Symbol 1 (nothing
 *                 answered ALL_REQ) or at Symbol 22 (nothing answered the
 *                 SENS_REQ sent once every device stored was asleep) with
 *                 no repeat seen: every device that answered in this field
 *                 is in @p devs. False if it ended on an air error, at the
 *                 limit, at Symbol 23, or after a repeat (step 2).
 *
 * @retval 0          @p devs, @p count and @p complete are set (count may be
 *                    0).
 * @retval -EIO       The radio misbehaved. The out parameters are undefined.
 * @retval -ECANCELED @p cancel was set. The out parameters are undefined.
 */
int nfcs_act_nfca_resolve(const struct nfcs_rf *rf, const atomic_t *cancel,
			  struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT],
			  uint8_t *count, bool *complete);

/**
 * @brief Device Activation for a Type 2 Tag platform or ISO-DEP device
 *        (INT_PROTOCOL = 011b or 001b), Symbols 0 and 3 to 10.
 *
 * Activity 2.3 Reqs 9.4.4.1 and 9.4.4.4 to 9.4.4.11 (Figure 14): a device
 * that is not asleep is already active and no frame is sent (Symbol 0 to
 * Symbol 11). A device asleep, which Req 9.4.4.1 also takes to mean a Type 2
 * tag that may have fallen back to IDLE after an error (Digital 2.3
 * Req 12.6.1.2), is woken with ALL_REQ (Symbol 3) and selected again with
 * one SEL_REQ per cascade level built from its stored NFCID1 (CT and three
 * bytes for every level but the last), without SDD_REQ. Its size comes from
 * the stored NFCID1 (Symbol 4, Req 9.4.4.5). The optional SLP_REQ of Symbol
 * 2 (Req 9.4.4.3, MAY) is not sent. Symbol 12, RATS, is the caller's; for a
 * Type 2 device the activity then ends (Symbol 13, Req 9.4.4.14).
 *
 * The ALL_REQ counts as answered on 0, -EBADMSG or -EPROTO. Each SEL_RES must
 * say "not complete" before the last level and, at the last, name the
 * platform @p dev was kept for: Type 2 (nfcs_dig_nfca_sel_res_t2t()) when its
 * stored sel_res is Type 2, ISO-DEP (nfcs_dig_isodep_sel_res()) otherwise.
 *
 * After a Collision Resolution that did not end at the limit every device
 * it stored is asleep, so the device kept is activated this way, with
 * frames. A device selected before this call that is not @p dev (the one
 * left ACTIVE_A by a Collision Resolution that ended at the limit) goes to
 * IDLE on the ALL_REQ (Activity 2.3 Req 6.6.1.5); the other woken devices go
 * back to SLEEP_A on the SEL_REQ that does not match them (Reqs 6.3.1.5,
 * 6.4.1.4 and 6.5.1.3, by the cascade level). Two
 * woken devices whose CL1 is the same both answer the CL1 SEL_REQ; if their
 * SEL_RES differ the answer is damaged (-EBADMSG below).
 *
 * A device activated here from SLEEP_A ends in ACTIVE_A*, not ACTIVE_A; it
 * may answer Type 2 commands there as in ACTIVE_A (Activity 2.3 Req 6.6.1.4,
 * which names both states).
 *
 * Frames: none, or one ALL_REQ and up to 3 SEL_REQ.
 *
 * @param rf     The radio, as for nfcs_dig_nfca_frame().
 * @param cancel The backend's cancel flag; read only.
 * @param dev    The device; must have a Type 2 or ISO-DEP SEL_RES and an
 *               NFCID1 of 4, 7 or 10 bytes. asleep is cleared and sel_res
 *               updated on success.
 *
 * @retval 0          @p dev is active.
 * @retval -ETIMEDOUT No answer to ALL_REQ or to a SEL_REQ: the device left.
 * @retval -EBADMSG   A SEL_RES was damaged.
 * @retval -EPROTO    A SEL_RES with the wrong cascade bit or platform, or of
 *                    the wrong length.
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set.
 * @retval -EINVAL    @p dev is asleep and its nfcid1_len is not 4, 7 or 10
 *                    (a caller's error); nothing was sent.
 */
int nfcs_act_nfca_activate(const struct nfcs_rf *rf, const atomic_t *cancel,
			   struct nfcs_act_nfca_device *dev);

/**
 * @brief Put the selected device to sleep with SLP_REQ.
 *
 * Device Deactivation for the Type 2 Tag platform is exactly this, with
 * asleep set on success (Activity 2.3 Reqs 9.6.6.1 and 9.6.6.2). The same
 * call puts to sleep a device that Collision Resolution left selected but
 * that is not kept, and is Symbol 20 of Collision Resolution (Req 9.3.4.21).
 *
 * One frame; SLP_REQ has no answer (nfcs_dig_nfca_slp_req(), which also
 * keeps FDT_A,PP,SLP_REQ,MIN before the next frame).
 *
 * @param rf     The radio, as for nfcs_dig_nfca_frame().
 * @param cancel The backend's cancel flag; read only.
 * @param dev    The device now selected.
 *
 * @retval 0          Sent.
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 */
int nfcs_act_nfca_sleep(const struct nfcs_rf *rf, const atomic_t *cancel,
			struct nfcs_act_nfca_device *dev);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_DIGITAL_ACTIVITY_NFCA_H_ */
