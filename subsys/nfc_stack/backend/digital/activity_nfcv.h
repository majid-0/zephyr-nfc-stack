/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 9.5.2, 9.6, 9.7, 18.6 and
 *          Appendix B.5 (Table 112), B.11 (Table 118);
 *          NFC Forum Activity 2.3 (2023-02-03) sections 9.2 and 9.3.7 (Requirements 32);
 *          NFC Forum Type 5 Tag 1.0 (2018) section 5, Tables 13 and 15;
 *          ISO/IEC 15693-3:2019 clauses 4.1 (UID) and 8 (anticollision)
 */

/**
 * @file
 * @brief NFC-V poll on the host, over a radio of <nfc_stack/rf.h>.
 *
 * The commands of Digital 2.3 section 9.6 (INVENTORY_REQ, INVENTORY_RES),
 * the NFC-V parts of the Technology Detection and Collision Resolution
 * Activities (Activity 2.3 sections 9.2, 9.3.7), and the exchange function
 * of the Type 5 tag layer (t5t.h) with the error recovery of Digital 2.3
 * section 18.6. Every frame goes through nfcs_rf_transceive() on a radio the
 * caller has claimed, with the field on and the mode set to poll NFC-V
 * (nfcs_act_nfcv_mode()); the radio adds and checks CRC_V.
 *
 * Identifiers. A UID is kept in the order INVENTORY_RES carries it, least
 * significant byte first, the E0h byte last (Digital 2.3 Figure 34 and
 * Table 52; ISO/IEC 15693-3:2019 clause 4.1), which is the order the Type 5
 * layer sends it in and the order of struct nfcs_target's @c id for NFC-V.
 *
 * Run context. The caller's thread; the calls sleep. An abort of the radio
 * (nfcs_rf_abort()) ends a call with @c -ECANCELED.
 *
 * Not wired into a backend yet: the digital backend reaches the chip
 * directly until it moves onto rf.h.
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_ACTIVITY_NFCV_H_
#define NFC_STACK_BACKEND_DIGITAL_ACTIVITY_NFCV_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/xfer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Bytes of a UID. Digital 2.3 section 9.5.2, Figure 34. */
#define NFCS_DIG_NFCV_UID_LEN 8U

/** Byte 8 of every UID of the Type 5 Tag Platform. Digital 2.3 section 9.5.2. */
#define NFCS_DIG_NFCV_UID_MSB 0xE0U

/** Command code of INVENTORY_REQ, byte 2. Digital 2.3 Table 50. */
#define NFCS_DIG_NFCV_CMD_INVENTORY 0x01U

/**
 * INV_FLAG, Digital 2.3 Table 51: b3 INVENTORY_REQ (04h), b2 High Data Rate
 * (02h), b1 0 (one sub-carrier), b6 Number of Slots (20h: 1 slot, 0: 16
 * slots), b8 b7 b5 b4 RFU 0.
 */
#define NFCS_DIG_NFCV_INV_FLAG_16 0x06U
#define NFCS_DIG_NFCV_INV_FLAG_1  0x26U

/** Largest MASK_LEN in 16 slot mode and in 1 slot mode. Digital 2.3 Req 9.6.1.6. */
#define NFCS_DIG_NFCV_MASK_LEN_MAX_16 60U
#define NFCS_DIG_NFCV_MASK_LEN_MAX_1  64U

/** Slots of the 16 slot mode, and the slot number's bits. Digital 2.3 section 9.6. */
#define NFCS_DIG_NFCV_SLOTS     16U
#define NFCS_DIG_NFCV_SLOT_BITS 4U

/** Longest INVENTORY_REQ: three bytes and 8 bytes of mask. Digital 2.3 Table 50, Req 9.6.1.8. */
#define NFCS_DIG_NFCV_INV_REQ_MAX (3U + 8U)

/** INVENTORY_RES: RES_FLAG, DSFID, UID. Digital 2.3 Table 52, Req 9.6.2.1. */
#define NFCS_DIG_NFCV_INV_RES_LEN 10U

/**
 * Frame waits, carrier periods (Digital 2.3 Appendix B.5, Table 112, Poll
 * Mode values): an answer to a Read-Alike Command, INVENTORY_REQ and the
 * Isolated EoF included, starts by FDTV,LISTEN,MAX1; to a Write-Alike
 * Command by FDTV,LISTEN,MAX2 (Reqs 9.7.1.3, 9.7.1.5). Chosen: the tolerance
 * Delta TV,POLL Table 112 does not give is not added.
 */
#define NFCS_DIG_NFCV_FWT_READ_FC  4394U
#define NFCS_DIG_NFCV_FWT_WRITE_FC 270644U

/**
 * Times between frames, in microseconds, rounded up from Table 112:
 * FDTV,POLL 4202/fc after an answer (Req 9.7.3.1), FDTV,INVENT_NORES
 * 4394/fc + 2048/fc after an INVENTORY_REQ or Isolated EoF left unanswered
 * (section 9.7.2), FDTV,POLL after any other unanswered frame; GTV 5 ms
 * from the field going on to the first frame (section 9.7.5).
 */
#define NFCS_DIG_NFCV_FDT_POLL_US 310U
#define NFCS_DIG_NFCV_GT_US       5000U

/**
 * nT5T,RETRY,ERROR: resends after a Timeout or Transmission Error, Digital
 * 2.3 Req 18.6.1.1, 18.6.1.2; Table 118 allows 2 to 5. Chosen: 2.
 */
#define NFCS_DIG_NFCV_RETRY 2U

/**
 * Devices one Collision Resolution stores at most (CON_DEVICES_LIMIT_V,
 * Activity 2.3 section 9.3.7, a configuration parameter). Chosen: 4, as
 * NFC-A's limit in this tree.
 */
#define NFCS_ACT_NFCV_DEVICES_MAX 4U

/**
 * Chosen bound on the rounds of 16 slots one Collision Resolution sends
 * (Activity 2.3 Symbol 17 returns to Symbol 6 while collisions are
 * pending; the specification sets no bound). With masks growing by 4 bits a
 * round, 15 rounds separate any two UIDs (60 bits, Req 9.6.1.6) along one
 * path.
 */
#define NFCS_ACT_NFCV_ROUNDS_MAX 32U

/** One device found. */
struct nfcs_act_nfcv_device {
	/** UID, least significant byte first. */
	uint8_t uid[NFCS_DIG_NFCV_UID_LEN];
	/** DSFID, byte 2 of INVENTORY_RES. */
	uint8_t dsfid;
};

/** The outcome of one Collision Resolution. */
struct nfcs_act_nfcv_result {
	struct nfcs_act_nfcv_device dev[NFCS_ACT_NFCV_DEVICES_MAX];
	/** Devices at @c dev, in the order found. */
	size_t count;
	/** INT_COLL_PEND: collisions were left unresolved (Activity 2.3 section 9.3.7). */
	bool coll_pend;
};

/**
 * @brief Build an INVENTORY_REQ.
 *
 * Digital 2.3 Table 50 and Reqs 9.6.1.3 to 9.6.1.10: INV_FLAG, 01h,
 * MASK_LEN, then (MASK_LEN + 7) / 8 mask bytes holding the MASK_LEN least
 * significant bits of @p mask, least significant byte first, padded with 0.
 *
 * @param buf      At least NFCS_DIG_NFCV_INV_REQ_MAX bytes.
 * @param one_slot 1 slot mode, else 16 slot mode.
 * @param mask_len 0 to NFCS_DIG_NFCV_MASK_LEN_MAX_16 or _MAX_1.
 * @param mask     The mask value.
 *
 * @return The length in bytes, or -EINVAL for a NULL @p buf or a MASK_LEN
 *         out of range.
 */
int nfcs_dig_nfcv_inventory_req(uint8_t *buf, bool one_slot, uint8_t mask_len, uint64_t mask);

/**
 * @brief Check an INVENTORY_RES and take its fields.
 *
 * Digital 2.3 Reqs 9.6.2.1, 9.6.2.3 and 9.6.2.5: 10 bytes, RES_FLAG 00h, and
 * (chosen, the MAY of 9.6.2.5) a UID whose byte 8 is E0h.
 *
 * @retval 0       A Valid Response; @p dev filled.
 * @retval -EPROTO A Syntax Error: another length, RES_FLAG or UID.
 * @retval -EINVAL A NULL argument.
 */
int nfcs_dig_nfcv_inventory_res(const uint8_t *res, size_t len, struct nfcs_act_nfcv_device *dev);

/**
 * @brief Whether a Type 5 command is a Write-Alike Command.
 *
 * Type 5 Tag 1.0 Table 13: the commands that may use the Special Frame,
 * WRITE_SINGLE_BLOCK (21h), LOCK_SINGLE_BLOCK (22h), EXTENDED_WRITE_SINGLE_
 * BLOCK (31h) and EXTENDED_LOCK_SINGLE_BLOCK (32h), are Write-Alike; every
 * other command is Read-Alike. The code is byte 2 (Table 14).
 */
bool nfcs_dig_nfcv_write_alike(const uint8_t *cmd, size_t len);

/**
 * @brief Set the radio to poll NFC-V (26 kbit/s both ways).
 *
 * @return As nfcs_rf_set_mode().
 */
int nfcs_act_nfcv_mode(const struct nfcs_rf *rf);

/**
 * @brief Technology Detection for NFC-V: one INVENTORY_REQ in 1 slot mode.
 *
 * Activity 2.3 section 9.2 (NFC-V): any answer, damaged or not, shows an
 * NFC-V device. The caller has switched the field on GTV before
 * (NFCS_DIG_NFCV_GT_US).
 *
 * @retval 0           A device answered.
 * @retval -ETIMEDOUT  None did.
 * @retval <0          The radio's error (-ECANCELED, -EIO, ...).
 */
int nfcs_act_nfcv_detect(const struct nfcs_rf *rf);

/**
 * @brief Collision Resolution for NFC-V.
 *
 * Activity 2.3 section 9.3.7, Symbols 0 to 18: INVENTORY_REQ in 1 slot
 * mode; on a collision, rounds of 16 slots (INVENTORY_REQ, then 15 Isolated
 * EoF Frames), each collided slot extending the mask by the slot number's 4
 * bits, until no collision is pending, @p limit devices are found or
 * NFCS_ACT_NFCV_ROUNDS_MAX rounds have been sent. A Correct Frame that is
 * not a Valid Response is passed over (Symbol 11); a UID found twice is
 * stored once. A collision in a round whose MASK_LEN is already above 56,
 * which cannot grow by 4 bits within NFCS_DIG_NFCV_MASK_LEN_MAX_16, is
 * dropped and leaves @c coll_pend set.
 *
 * @param limit CON_DEVICES_LIMIT_V, 0 to NFCS_ACT_NFCV_DEVICES_MAX; 0 only
 *              detects a collision.
 *
 * @retval 0          @p out holds what was found (maybe nothing).
 * @retval -EINVAL    A NULL argument or @p limit too large.
 * @retval <0         The radio's error other than -ETIMEDOUT and -EBADMSG.
 */
int nfcs_act_nfcv_resolve(const struct nfcs_rf *rf, size_t limit, struct nfcs_act_nfcv_result *out);

/**
 * @brief The exchange function of the Type 5 tag layer; type nfcs_exchange_fn.
 *
 * @p ctx is the radio (const struct nfcs_rf *). One command as a Standard
 * Frame with CRC_V added and checked by the radio, waiting
 * NFCS_DIG_NFCV_FWT_READ_FC or, for a Write-Alike Command,
 * NFCS_DIG_NFCV_FWT_WRITE_FC; a Write-Alike Command with the Option_flag
 * (REQ_FLAG b7, Type 5 Tag 1.0 Table 15) as a Special Frame
 * (NFCS_RF_SPECIAL_FRAME; a radio that cannot send one returns -ENOTSUP).
 * After a Timeout Error or a Transmission Error the command is sent again,
 * up to NFCS_DIG_NFCV_RETRY times (Digital 2.3 section 18.6). Each frame
 * waits NFCS_DIG_NFCV_FDT_POLL_US first. NFCS_XFER_NO_RX is carried.
 * @c timeout must be finite: K_FOREVER and K_NO_WAIT are refused. It cuts
 * the wait for each frame short when it is below the frame wait above
 * (xfer.h); a longer one does not lengthen it.
 *
 * @retval 0          The answer is at @c rx, @c rx_len bytes, without CRC_V.
 * @retval -EINVAL    @c timeout is K_FOREVER or K_NO_WAIT, or an argument is NULL.
 * @retval -ETIMEDOUT No answer to any try.
 * @retval -EBADMSG   Only damaged answers.
 * @retval -EMSGSIZE  The answer does not fit @c rx_cap (not resent).
 * @retval <0         The radio's other errors, unchanged.
 */
int nfcs_dig_nfcv_exchange(void *ctx, struct nfcs_xfer *xfer);

/**
 * @brief nfcs_dig_nfcv_exchange() for a caller that holds the radio as a const pointer.
 *
 * @param rf   The claimed radio.
 * @param xfer The exchange.
 *
 * @return As nfcs_dig_nfcv_exchange().
 */
int nfcs_dig_nfcv_exchange_rf(const struct nfcs_rf *rf, struct nfcs_xfer *xfer);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_DIGITAL_ACTIVITY_NFCV_H_ */
