/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Activity 2.3 (2023-02-03) sections 9.2.2 (GRE_POLL_F), 9.2.3 (Symbols
 *          27 to 30), 9.3.6 (Figure 10, Requirements 31); NFC Forum Digital Protocol 2.3
 *          (2021-08-03) sections 8.6, 8.7.1, 8.7.2 and Appendix B.4
 */

/**
 * @file
 * @brief The NFC-F poll activities over the radio interface (rf.h).
 *
 * Technology Detection for NFC-F (Activity 2.3 Symbols 28 to 30) and
 * Collision Resolution for NFC-F (section 9.3.6), on a claimed radio whose
 * field is on, at fc/64 or fc/32 (Digital 2.3 Req 8.6.1.3). GTF before the
 * first SENSF_REQ is the caller's. Frames carry LEN first and go with
 * NFCS_RF_TX_CRC and NFCS_RF_RX_CRC (the radio adds and checks CRC_F).
 *
 * After every SENSF_REQ the activity waits until the last time slot has
 * ended and FDTF,PP,MIN has passed (Digital 2.3 Req 8.7.2.1), whether or not
 * an answer came, so that the next command never cuts into a slot. An abort
 * of the radio (nfcs_rf_abort()) ends that wait and the call returns
 * -ECANCELED (activity_wait.h).
 *
 * KNOWN LIMIT: nfcs_rf_transceive() returns one answer per frame, the first
 * the radio receives. Of several SENSF_RES in different time slots only the
 * earliest is seen; the others are lost for that SENSF_REQ. Two devices in
 * the same earliest slot reach the poller as one damaged answer (-EBADMSG),
 * which sets INT_COLL_PEND (chosen: the Activity names no collision flag
 * for NFC-F beyond Symbol 0).
 */

#ifndef NFC_STACK_BACKEND_ACTIVITY_NFCF_H_
#define NFC_STACK_BACKEND_ACTIVITY_NFCF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/rf.h>

#include "digital_nfcf.h"

/** Elements of GRE_POLL_F[]: four. Activity 2.3 section 9.2.2. */
#define NFCS_ACT_NFCF_GRE_MAX 4U

/** FDTF,PP,MIN less TR1F: TR0F,PP,MIN, poll value, in 1/fc. Digital 2.3 Table 111. */
#define NFCS_ACT_NFCF_TR0_PP_FC ((106U * 64U) + 16U)

/**
 * @brief Set the radio up for NFC-F poll at @p rate both ways.
 *
 * @retval -EINVAL A rate other than NFCS_BITRATE_212 or NFCS_BITRATE_424.
 * @retval other   nfcs_rf_set_mode().
 */
int nfcs_act_nfcf_mode(const struct nfcs_rf *rf, enum nfcs_bitrate rate);

/**
 * @brief Technology Detection for NFC-F: SENSF_REQ with TSN 03h, SC FFFFh,
 *        RC 00h (Activity 2.3 Symbol 28).
 *
 * @param rate  The rate set with nfcs_act_nfcf_mode().
 * @param gre   GRE_POLL_F[]: room for NFCS_ACT_NFCF_GRE_MAX.
 * @param n_gre Out: Valid answers stored (0 or 1, KNOWN LIMIT).
 * @param found Out: FOUND_F, something answered, valid or not.
 *
 * @retval 0     Done.
 * @retval other The radio's error, unchanged.
 */
int nfcs_act_nfcf_detect(const struct nfcs_rf *rf, enum nfcs_bitrate rate,
			 struct nfcs_dig_nfcf_sensf *gre, size_t *n_gre, bool *found);

/**
 * @brief Collision Resolution for NFC-F (Activity 2.3 section 9.3.6).
 *
 * Symbol 1: the Valid answers of detection are taken. Below @p limit
 * (CON_DEVICES_LIMIT_F), a SENSF_REQ with TSN 0Fh, RC 00h, SC FFFFh
 * (Symbol 3), and when an answer to it names NFC-DEP, one with RC 01h
 * (Symbol 6); each answer with an NFCID2 not stored yet is stored (Symbols
 * 4, 7), up to @p max.
 *
 * @param devs      Out: the devices, detection's first.
 * @param count     Out: how many.
 * @param coll_pend Out: INT_COLL_PEND (file comment).
 *
 * @retval 0     Done.
 * @retval other The radio's error, unchanged; @p count devices are valid.
 */
int nfcs_act_nfcf_resolve(const struct nfcs_rf *rf, enum nfcs_bitrate rate, uint8_t limit,
			  const struct nfcs_dig_nfcf_sensf *gre, size_t n_gre,
			  struct nfcs_dig_nfcf_sensf *devs, size_t max, size_t *count,
			  bool *coll_pend);

/**
 * @brief One SENSF_REQ with @p sc, @p rc and @p tsn, as the poll of a Type 3
 *        target (rw.h, nfcs_rw_t3t_poll()): the same frame, wait and slot
 *        window as detection's (Digital 2.3 Req 8.7.2.1), at @p rate.
 *
 * @param res   Out: the answer, decoded; written only with *@p valid.
 * @param valid Out: a Valid SENSF_RES came (section 8.6.2); false for none,
 *              a damaged one or one that is not valid.
 *
 * @retval 0       Done.
 * @retval -EINVAL An RC or TSN Tables 43 and 44 do not define.
 * @retval other   The radio's error but -ETIMEDOUT, unchanged.
 */
int nfcs_act_nfcf_poll(const struct nfcs_rf *rf, enum nfcs_bitrate rate, uint16_t sc, uint8_t rc,
		       uint8_t tsn, struct nfcs_dig_nfcf_sensf *res, bool *valid);

#endif /* NFC_STACK_BACKEND_ACTIVITY_NFCF_H_ */
