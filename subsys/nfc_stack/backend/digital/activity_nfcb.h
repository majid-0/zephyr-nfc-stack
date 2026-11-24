/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2.3 (Symbols 21 to 26), 9.3.1
 *          (Table 11), 9.3.5 (Figure 9, Requirements 30); NFC Forum Digital Protocol 2.3
 *          (2021-08-03) sections 7.4, 7.9 and 15.6, Appendix B.3; ISO/IEC 14443-3:2018
 *          clauses 7.3, 7.6 (anticollision with slots)
 */

/**
 * @file
 * @brief The NFC-B poll activities over the radio interface (rf.h).
 *
 * Technology Detection for NFC-B (Activity 2.3 section 9.2.3, Symbols 22 to
 * 24), Collision Resolution for NFC-B (section 9.3.5, Figure 9) and the
 * activation of a Type 4B Tag Platform device with ATTRIB (Digital 2.3
 * section 15.6), each a function on a claimed radio (struct nfcs_rf) whose
 * field is on. The field, GTB before the first request (Activity 2.3 NOTE
 * to Symbol 22) and the radio's mode belong to the caller; this module only
 * sends frames, with NFCS_RF_TX_CRC and NFCS_RF_RX_CRC (the radio adds and
 * checks CRC_B, Digital 2.3 section 7.4).
 *
 * Frame delay times kept here: FDTB,PP,MIN after every ALLB_REQ, SENSB_REQ
 * and SLOT_MARKER before the next command (Digital 2.3 Reqs 7.9.2.1,
 * 7.9.2.3), and FDTB,POLL,MIN = TR2B,MIN after every other answer (Req
 * 7.9.3.1). Both are kept by sleeping in the caller's thread; an abort of
 * the radio (nfcs_rf_abort()) ends the sleep and the call returns
 * -ECANCELED (activity_wait.h).
 *
 * A "Valid" answer (Activity 2.3 section 9.3.5) is one the radio received
 * without error (0 from nfcs_rf_transceive()) that decodes as a SENSB_RES
 * (nfcs_dig_nfcb_sensb_parse()). An answer received damaged (-EBADMSG), too
 * long (-EMSGSIZE), with a bit count that is not whole bytes, or that does
 * not decode, is the "invalid SENSB_RES" the Activity reads as a collision
 * (chosen: the radio cannot tell a superposition of two answers from one
 * damaged answer). -ETIMEDOUT is no answer. Any other code (-EIO,
 * -ECANCELED, -EBUSY) ends the activity and is returned unchanged.
 *
 * Configuration parameters, fixed or given: CON_EXT_SENSB_RES from the
 * caller; CON_DEVICES_LIMIT_B from the caller, capped by the caller's
 * array; the maximum NI the poller supports NFCS_DIG_NFCB_NI_MAX (16 slots,
 * Activity 2.3 Symbol 18, chosen).
 */

#ifndef NFC_STACK_BACKEND_ACTIVITY_NFCB_H_
#define NFC_STACK_BACKEND_ACTIVITY_NFCB_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#include <nfc_stack/rf.h>

#include "digital_nfcb.h"

/** Pacing of one NFC-B poll: when the next command may go out. */
struct nfcs_act_nfcb_pace {
	k_timepoint_t next;
};

/** Bytes 2 to 13 of a SENSB_RES: NFCID0, Application Data, Protocol Info, extended byte. */
#define NFCS_ACT_NFCB_SENSB_RES_MAX 12U

/**
 * Bytes of an ATTRIB Response kept: the first byte (MBLI, DID) and what a Higher layer
 * response adds (Digital 2.3 Table 73), cut at this size.
 */
#define NFCS_ACT_NFCB_ATTRIB_RES_MAX 16U

/** A device found by Collision Resolution. */
struct nfcs_act_nfcb_dev {
	struct nfcs_dig_nfcb_sensb res;
	/** The SENSB_RES as received, from byte 2 on (Digital 2.3 Table 28): 11 or 12 bytes. */
	uint8_t sensb_res[NFCS_ACT_NFCB_SENSB_RES_MAX];
	/** Bytes at @c sensb_res. */
	uint8_t sensb_res_len;
	/** Put to SLEEP_B with a SLPB_REQ that was answered (INT_NFCIDX_SLEEP[]). */
	bool asleep;
};

/** A device activated with ATTRIB. */
struct nfcs_act_nfcb_active {
	/** The ATTRIB Response as received (Digital 2.3 Table 73), cut at the maximum. */
	uint8_t res[NFCS_ACT_NFCB_ATTRIB_RES_MAX];
	/** Bytes at @c res. */
	uint8_t res_len;
	/** DID sent and confirmed, 0 when the device does not support DID. */
	uint8_t did;
	/** MBLI of the ATTRIB Response. */
	uint8_t mbli;
	/** FSC of the device, in bytes. */
	uint16_t fsc;
	/** FWT plus delta FWTB, for each ISO-DEP block, in 1/fc. */
	uint32_t fwt_fc;
	/**
	 * Least time from the end of the ATTRIB Response to the next frame, in
	 * 1/fc (nfcs_dig_nfcb_after_attrib_fc()). Kept by the caller.
	 */
	uint32_t guard_fc;
};

/** Set the radio up for NFC-B poll at 106 kbit/s both ways (Digital 2.3 Req 7.5.1.1). */
int nfcs_act_nfcb_mode(const struct nfcs_rf *rf);

/** Start the pacing of a poll: the first command may go at once. */
void nfcs_act_nfcb_pace_init(struct nfcs_act_nfcb_pace *pace);

/**
 * @brief Technology Detection for NFC-B: one SENSB_REQ with N = 1.
 *
 * Activity 2.3 Symbols 22 to 24 (SENSB_REQ chosen over ALLB_REQ: devices in
 * SLEEP_B stay asleep).
 *
 * @param ext   CON_EXT_SENSB_RES: PARAM b5.
 * @param found Out: true when something answered (FOUND_B), valid or not.
 *
 * @retval 0 Done; @p found says whether a device is there.
 * @retval other The radio's error, unchanged.
 */
int nfcs_act_nfcb_detect(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, bool ext,
			 bool *found);

/**
 * @brief Collision Resolution for NFC-B (Activity 2.3 section 9.3.5).
 *
 * Starts with ALLB_REQ, N = 1 (Symbol 1). A Valid answer is stored; while
 * the limit allows and the slot count is above 1, the next slots are opened
 * with SLOT_MARKER (Symbol 25), every earlier device of the round put to
 * SLEEP_B when a new one is found (Symbol 10). With a collision pending and
 * no device found in the round, N is raised to the next value (Symbol 19)
 * up to 16; with one found, the last is put to sleep and a SENSB_REQ opens
 * the next round (Symbols 21 to 23). The last device resolved stays in
 * READY_B_DECL. A device whose NFCID0 is already stored (it did not go to
 * sleep) is not stored twice.
 *
 * @param ext        CON_EXT_SENSB_RES.
 * @param limit      CON_DEVICES_LIMIT_B; 0 for collision detection only.
 * @param devs       Room for @p max devices.
 * @param count      Out: devices stored, in the order found.
 * @param coll_pend  Out: INT_COLL_PEND.
 *
 * @retval 0 Done.
 * @retval other The radio's error, unchanged; @p count devices are valid.
 */
int nfcs_act_nfcb_resolve(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, bool ext,
			  uint8_t limit, struct nfcs_act_nfcb_dev *devs, size_t max, size_t *count,
			  bool *coll_pend);

/**
 * @brief Wake the devices in SLEEP_B: ALLB_REQ with N = 1.
 *
 * Activity 2.3 section 9.4.5 Symbols 1 and 2. Every device in SLEEP_B answers
 * in slot 1 and enters READY_B_DECL; the answer, damaged or not, is not
 * used. The caller clears @c asleep of its devices afterwards.
 *
 * @param ext CON_EXT_SENSB_RES.
 *
 * @retval 0     Sent, whether or not anything answered.
 * @retval other The radio's error, unchanged (-EIO, -ECANCELED...).
 */
int nfcs_act_nfcb_wake(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace, bool ext);

/**
 * @brief Activate a Type 4B Tag Platform device with ATTRIB.
 *
 * Digital 2.3 section 15.6, sent once (nT4BT,RETRY,ATTRIB = 0, Table 115,
 * the poll minimum: chosen). A device the resolution left in READY_B_DECL
 * is activated as it is. A device put to SLEEP_B (@c asleep) is woken first
 * with ALLB_REQ, N = 1, as Activity 2.3 section 9.4.5 Symbols 0 to 2 say; its
 * answer, if any, is not used, and the devices that answered with it wait in
 * READY_B_DECL for the ATTRIB, which only the one named by its NFCID0 takes.
 * The caller clears @c asleep of every device afterwards (Symbol 2). The
 * extended SENSB_RES is asked for in the wake when @p dev carried it.
 *
 * @param fsdi FSDI to announce (nfcs_dig_nfcb_attrib()).
 * @param did  DID to assign, used only when the device supports DID.
 *
 * @retval 0        Active; @p out filled.
 * @retval -ENOTSUP Not a Type 4B Tag Platform device (Digital 2.3 Req
 *                  7.6.2.21: anything else is out of scope).
 * @retval -EINVAL  @p fsdi or @p did out of range.
 * @retval -EPROTO  The answer had another DID (Req 15.6.2.5) or was empty.
 * @retval other    The radio's error, unchanged (-ETIMEDOUT, -EBADMSG...).
 */
int nfcs_act_nfcb_activate(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace,
			   const struct nfcs_act_nfcb_dev *dev, uint8_t fsdi, uint8_t did,
			   struct nfcs_act_nfcb_active *out);

/**
 * @brief Put @p dev to SLEEP_B with SLPB_REQ (Digital 2.3 section 7.8).
 *
 * @retval 0       Answered with SLPB_RES.
 * @retval -EPROTO Answered with something else.
 * @retval other   The radio's error, unchanged.
 */
int nfcs_act_nfcb_sleep(const struct nfcs_rf *rf, struct nfcs_act_nfcb_pace *pace,
			struct nfcs_act_nfcb_dev *dev);

#endif /* NFC_STACK_BACKEND_ACTIVITY_NFCB_H_ */
