/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9 to 1.11, 3.1, 6.3 to 6.10,
 *          B.2; NFC Forum Activity 2.3 (2023-02-03) Reqs 7.1.1.2, 9.3.4.7;
 *          Zephyr 4.5 include/zephyr/sys/crc.h and subsys/crc/crc16_sw.c (CRC routine)
 */

/**
 * @file
 * @brief NFC-A poll commands at 106 kbit/s, one function per command.
 *
 * Each function builds one command of Digital 2.3 section 6, sends it with
 * nfcs_rf_transceive() (<nfc_stack/rf.h>) and checks the answer as section 6
 * asks. The radio is any one with the RF tier for poll NFC-A. This
 * layer does not know the activities: which command comes next and what an
 * error means for the poll belong to activity_nfca.h.
 *
 * Bit order. Bits of a byte are numbered b1 (lowest) to b8 as in Digital
 * 2.3 section 1.9.1, Table 2; b1 goes on air first. "Bit i" of a byte string is bit
 * (i % 8) of byte (i / 8), so a string's bits are counted in the order they
 * go on air.
 *
 * Errors. The glossary of Digital 2.3 (section 1.11) names three kinds; they
 * map to one code each:
 * - Transmission Error (a damaged frame, wrong parity, CRC or BCC): -EBADMSG.
 * - Protocol Error (a correct frame with wrong content or length): -EPROTO.
 * - Timeout Error (no answer in time): -ETIMEDOUT.
 * The radio misbehaving, including a refusal of a frame this layer built
 * (-EINVAL, -ENOTSUP, -EBUSY from nfcs_rf_transceive()), is -EIO. A pending
 * cancel is -ECANCELED, and so is an abort of the radio (rf.h).
 *
 * Rules for every function here that sends a frame:
 * - Thread only, never from an interrupt. It blocks. The calling thread owns
 *   the radio, the poll mode of NFC-A at 106 kbit/s is set and the field is
 *   on (nfcs_rf_claim(), nfcs_rf_set_mode(), nfcs_rf_field()).
 * - It sends exactly one frame, through nfcs_dig_nfca_frame(), so the cancel
 *   check and the wait before the frame described there apply.
 * - Buffers are the caller's and borrowed for the call. Out parameters are
 *   written only on a return of 0.
 * - It logs the cause at debug level at every error return and dumps the
 *   frame it sent and the answer it parsed at debug level, in the log module
 *   nfc_stack_digital.
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_NFCA_H_
#define NFC_STACK_BACKEND_DIGITAL_NFCA_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/rf.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Carrier frequency fc in Hz. Digital 2.3 section 1.11 ("Technology"). */
#define NFCS_DIG_NFCA_FC_HZ 13560000U

/** Carrier periods @p fc in microseconds, rounded up. */
#define NFCS_DIG_NFCA_FC_TO_US(fc)                                                                 \
	((uint32_t)DIV_ROUND_UP((uint64_t)(fc) * 1000000U, NFCS_DIG_NFCA_FC_HZ))

/** One bit duration, poll to listen, at 106 kbit/s (D = 1): 128 fc. Digital 2.3 section 3.1. */
#define NFCS_DIG_NFCA_BD_FC 128U

/**
 * FDT_A,LISTEN,MIN, n = n_A,MIN = 9 (ALL_REQ, SENS_REQ, SDD_REQ, SEL_REQ; the
 * least n for every other command): 9 bd + 20 fc = 1172 fc when the last bit
 * the poller sent before EoF is 0, 9 bd + 84 fc = 1236 fc when it is 1.
 * Digital 2.3 Tables 22 and 23, Figure 8; n_A,MIN in Table 109.
 */
#define NFCS_DIG_NFCA_FDT_LISTEN_0_FC 1172U
#define NFCS_DIG_NFCA_FDT_LISTEN_1_FC 1236U

/** FDT_A,LISTEN,MIN after a frame whose last bit before EoF is @p last (0 or 1). */
#define NFCS_DIG_NFCA_FDT_LISTEN_FC(last)                                                          \
	((last) ? NFCS_DIG_NFCA_FDT_LISTEN_1_FC : NFCS_DIG_NFCA_FDT_LISTEN_0_FC)

/**
 * The time Digital 2.3 Req 6.10.1.5 has the poller ignore any answer, counted
 * like FDT_A,LISTEN from the end of the poller's last pause (Figure 8):
 * FDT_A,LISTEN,MIN - 128 fc, 1044 fc after a last bit of 0, 1108 fc after a
 * last bit of 1. Documentation of the requirement a radio meets with its
 * receive mask (rf.h leaves the mask to the radio).
 */
#define NFCS_DIG_NFCA_IGNORE_0_FC (NFCS_DIG_NFCA_FDT_LISTEN_0_FC - NFCS_DIG_NFCA_BD_FC)
#define NFCS_DIG_NFCA_IGNORE_1_FC (NFCS_DIG_NFCA_FDT_LISTEN_1_FC - NFCS_DIG_NFCA_BD_FC)

/**
 * CHOSEN, not from a document: margin added to FDT_A,LISTEN,MIN in the frame
 * waiting time of every command of this layer, 256 fc (two bit durations).
 * The radio states how late it sees the start of an answer; this margin
 * covers what rf.h leaves to the radio (when it counts an answer as
 * started, its timer's step). The radio provider documents what it adds on
 * top for its chip. To be tuned on a chip.
 *
 * KNOWN DEPARTURE from Digital 2.3 Req 6.10.1.3, which makes an answer to
 * ALL_REQ, SENS_REQ, SDD_REQ or SEL_REQ later than FDT_A,LISTEN,MIN a Timeout
 * Error: an answer up to this margin late, and whatever the radio adds to
 * the wait, is accepted. The poller's tolerance is FDT_A,DELTA + 1 fc late
 * (Req 6.10.1.1), FDT_A,DELTA = 400 ns (Table 109), about 5.4 fc, so about
 * 6.4 fc in all.
 *
 * The receiver is not masked by this layer: rf.h has no receive mask, so
 * Digital 2.3 Req 6.10.1.5 (answers before FDT_A,LISTEN,MIN - 128 fc are
 * ignored) is left to the radio, which states how it meets it.
 */
#define NFCS_DIG_NFCA_NRT_MARGIN_FC (2U * NFCS_DIG_NFCA_BD_FC)

/**
 * Frame waiting time (fwt_fc of struct nfcs_rf_frame) for SENS_REQ, ALL_REQ,
 * SDD_REQ, SEL_REQ and SLP_REQ after a frame whose last bit before EoF is @p last:
 * FDT_A,LISTEN,MIN plus the chosen margin (1428 fc or 1492 fc). The last
 * bit, from nfcs_dig_nfca_last_bit(), matters only here.
 */
#define NFCS_DIG_NFCA_NRT_FC(last) (NFCS_DIG_NFCA_FDT_LISTEN_FC(last) + NFCS_DIG_NFCA_NRT_MARGIN_FC)

/**
 * FDT_A,POLL,MIN, Poll Mode: the least time from the end of a listen frame to
 * the next poll frame, 6780 fc. Digital 2.3 Req 6.10.3.1, Table 109. It is
 * also FDT_A,PP,MIN, the least time from the end of an ALL_REQ, SENS_REQ,
 * SDD_REQ or SEL_REQ that got no answer to the next command (Req 6.10.2.1).
 */
#define NFCS_DIG_NFCA_FDT_POLL_MIN_FC 6780U

/** FDT_A,POLL,MIN in microseconds: 500 (computed, rounded up). */
#define NFCS_DIG_NFCA_FDT_POLL_MIN_US NFCS_DIG_NFCA_FC_TO_US(NFCS_DIG_NFCA_FDT_POLL_MIN_FC)

/**
 * FDT_A,PP,SLP_REQ,MIN, Poll Mode: the least time from the end of an SLP_REQ,
 * which gets no answer, to the start of the next command, 1.1 ms = 1100 us.
 * Digital 2.3 Req 6.10.2.1, Table 109.
 */
#define NFCS_DIG_NFCA_FDT_PP_SLP_REQ_MIN_US 1100U

/** SENS_REQ and ALL_REQ, the 7 data bits of a short frame. Digital 2.3 Tables 8 and 7. */
#define NFCS_DIG_NFCA_SENS_REQ 0x26U
#define NFCS_DIG_NFCA_ALL_REQ  0x52U

/** Data bits of a short frame. Digital 2.3 section 6.3.2. */
#define NFCS_DIG_NFCA_SHORT_FRAME_BITS 7U

/** Bytes of a SENS_RES. Digital 2.3 section 6.6.3, Table 9. */
#define NFCS_DIG_NFCA_SENS_RES_LEN 2U

/** SENS_RES byte 1, b5 to b1: the bit frame SDD code. Digital 2.3 Table 10. */
#define NFCS_DIG_NFCA_SENS_RES_SDD GENMASK(4, 0)

/** SENS_RES byte 2, b4 to b1: the platform information. Digital 2.3 Table 11. */
#define NFCS_DIG_NFCA_SENS_RES_CONF GENMASK(3, 0)

/**
 * SENS_RES byte 2, b4 to b1 = 1100b, the only value Req 6.6.3.9 allows with a
 * bit frame SDD code of 00000b. Digital 2.3 Table 11, Req 6.6.3.9.
 */
#define NFCS_DIG_NFCA_SENS_RES_CONF_1100 0x0CU

/** SEL_CMD of cascade level 1, 2 and 3. Digital 2.3 Table 13. */
#define NFCS_DIG_NFCA_SEL_CMD_CL1 0x93U
#define NFCS_DIG_NFCA_SEL_CMD_CL2 0x95U
#define NFCS_DIG_NFCA_SEL_CMD_CL3 0x97U

/** Highest cascade level. Digital 2.3 section 1.10, Table 3 (CLn, 1 to 3), Table 13. */
#define NFCS_DIG_NFCA_LEVELS_MAX 3U

/**
 * Bits of SEL_CMD and SEL_PAR at the start of an SDD_REQ, counted in its
 * SEL_PAR. Digital 2.3 section 6.7.1, Tables 12, 14 and 15.
 */
#define NFCS_DIG_NFCA_SDD_HDR_BITS 16U

/**
 * SEL_PAR for an SDD_REQ of @p bits bits in all, SEL_CMD and SEL_PAR
 * included: the byte count in b8 to b5, the bit count in b4 to b1. Digital 2.3
 * section 6.7.1, Tables 14 and 15. 20h with no data bit (Activity 2.3
 * Req 9.3.4.7); never above 60h, since this layer sends at most 48 bits
 * (Digital 2.3 Reqs 6.3.4.2 and 6.7.1.5).
 */
#define NFCS_DIG_NFCA_SEL_PAR(bits) ((uint8_t)((((bits) / 8U) << 4) | ((bits) % 8U)))

/** Bytes of one NFCID1 cascade level (NFCID1 CLn). Digital 2.3 Tables 16 and 19. */
#define NFCS_DIG_NFCA_CLN_LEN 4U

/** Bits of one NFCID1 cascade level. */
#define NFCS_DIG_NFCA_CLN_BITS (NFCS_DIG_NFCA_CLN_LEN * 8U)

/** Bytes of a complete SDD_RES: NFCID1 CLn and BCC. Digital 2.3 section 6.7.2, Table 16. */
#define NFCS_DIG_NFCA_SDD_RES_LEN (NFCS_DIG_NFCA_CLN_LEN + 1U)

/** Bits of a complete SDD_RES. */
#define NFCS_DIG_NFCA_SDD_RES_BITS (NFCS_DIG_NFCA_SDD_RES_LEN * 8U)

/** Longest NFCID1: 10 bytes (sizes 4, 7, 10). Digital 2.3 Req 6.6.3.3, Table 10. */
#define NFCS_DIG_NFCA_NFCID1_MAX 10U

/**
 * nfcid1_0 of a single-size NFCID1 whose other three bytes are generated
 * anew on every entry to IDLE from NO_REMOTE_FIELD (and from the NFC-DEP
 * states). Digital 2.3 Table 17, Reqs 6.7.2.2 and 6.7.2.3.
 */
#define NFCS_DIG_NFCA_NFCID1_RANDOM 0x08U

/**
 * Low nibble of nfcid1_0 of a single-size NFCID1 that is a fixed number, not
 * unique: xFh, so nfcid1_0 has b4 to b1 all set. Digital 2.3 Table 17.
 */
#define NFCS_DIG_NFCA_NFCID1_NONUNIQUE GENMASK(3, 0)

/** Bytes of a single-size NFCID1. Digital 2.3 Table 10. */
#define NFCS_DIG_NFCA_NFCID1_SINGLE 4U

/** Cascade tag CT. Digital 2.3 Req 6.7.2.9. */
#define NFCS_DIG_NFCA_CT 0x88U

/** Byte 2 of a SEL_REQ. Digital 2.3 Table 18. */
#define NFCS_DIG_NFCA_SEL_REQ_PAR 0x70U

/** SEL_RES b3: 1 when the NFCID1 is not complete. Digital 2.3 Table 20, Req 6.8.2.3. */
#define NFCS_DIG_NFCA_SEL_RES_CASCADE BIT(2)

/**
 * SEL_RES b7 and b6, valid when b3 is 0: 00b Type 2 Tag platform, 01b Type 4A,
 * 10b NFC-DEP, 11b both. Digital 2.3 Table 20, Reqs 6.8.2.3 to 6.8.2.8.
 */
#define NFCS_DIG_NFCA_SEL_RES_PLATFORM GENMASK(6, 5)

/** SLP_REQ, bytes 1 and 2; CRC_A follows. Digital 2.3 Table 21, Table 5. */
#define NFCS_DIG_NFCA_SLP_REQ_0 0x50U
#define NFCS_DIG_NFCA_SLP_REQ_1 0x00U

/**
 * Initial register content of CRC_A; the final register is not inverted.
 * Digital 2.3 Req 6.4.1.3.
 */
#define NFCS_DIG_NFCA_CRC_A_PRESET 0x6363U

/**
 * Bytes of CRC_A after a payload. CRC_A1, the least significant byte, goes
 * first. Digital 2.3 Req 6.4.1.3.
 */
#define NFCS_DIG_NFCA_CRC_A_LEN 2U

/**
 * @brief Whether a SEL_RES says the NFCID1 is complete: b3 is 0. Digital 2.3
 *        Table 20.
 *
 * Pure function: any context, does not block.
 *
 * @param sel_res The SEL_RES.
 *
 * @return true if the NFCID1 is complete, false if a cascade level follows.
 */
static inline bool nfcs_dig_nfca_sel_res_complete(uint8_t sel_res)
{
	return (sel_res & NFCS_DIG_NFCA_SEL_RES_CASCADE) == 0U;
}

/**
 * @brief Whether a SEL_RES names the Type 2 Tag platform: NFCID1 complete and
 *        b7 b6 = 00b. Digital 2.3 Req 6.8.2.3.
 *
 * Pure function: any context, does not block.
 *
 * @param sel_res The SEL_RES.
 *
 * @return true for the Type 2 Tag platform, false otherwise.
 */
static inline bool nfcs_dig_nfca_sel_res_t2t(uint8_t sel_res)
{
	return nfcs_dig_nfca_sel_res_complete(sel_res) &&
	       ((sel_res & NFCS_DIG_NFCA_SEL_RES_PLATFORM) == 0U);
}

/**
 * @brief CRC_A over a payload.
 *
 * Digital 2.3 Req 6.4.1.3 gives the preset 6363h and no final inversion and
 * defers to ISO/IEC 13239 for the rest, which is not on hand. The
 * computation is Zephyr's crc16_ccitt() with seed NFCS_DIG_NFCA_CRC_A_PRESET
 * and no XOR on the result. Zephyr documents that routine as the reflected
 * polynomial 0x1021 and lists CRC-16/ISO-HDLC among what it computes
 * (include/zephyr/sys/crc.h lines 192 to 223, ISO-HDLC on line 208; the
 * polynomial is CRC16_CCITT_POLY, line 85; the routine in
 * subsys/crc/crc16_sw.c lines 49 to 61 shifts its register right, least
 * significant bit first).
 *
 * ISO/IEC 13239 is not on hand, so that it is this polynomial, and that
 * "register content 6363h" is the value of this routine's right-shifting
 * register (not the bit-reversed reading, seed C6C6h), is taken from a
 * card: seen on the bench, 2026-11-17, nrf54lm20dk/nrf54lm20b/cpuapp with the
 * reader radio of that board, the bench application read SEL_RES raw at both cascade
 * levels, and crc16_ccitt(6363h, payload) matched the card's two CRC_A bytes
 * in every raw round (25 per run; [04 da 17] and [00 fe 51] on an NTAG213),
 * where seed C6C6h did not.
 *
 * The software routine is required: with CONFIG_CRC_HW_HANDLER and
 * CONFIG_CRC16_CCITT, Zephyr replaces crc16_ccitt() by a call into the CRC
 * driver that logs and returns 0 on failure (subsys/crc/crc_hardware.c), and
 * digital_nfca.c refuses to build.
 *
 * Pure function: any context, does not block.
 *
 * @param data Payload bytes, in the order they go on air.
 * @param len  Number of bytes at @p data.
 *
 * @return The CRC_A. Its low byte is CRC_A1, sent first.
 */
uint16_t nfcs_dig_nfca_crc_a(const uint8_t *data, size_t len);

/**
 * @brief The last bit a frame puts on air before EoF, as Figure 8 of Digital
 *        2.3 counts it for FDT_A,LISTEN.
 *
 * Figure 8 names the last bit before EoF; Table 22 says "last data bit".
 * The bit on air is taken, so for a frame that ends on a whole byte it is
 * that byte's odd parity bit (Digital 2.3 Req 6.3.3.1, and section 6.3.4 for
 * an SDD_REQ split after a whole byte):
 * - tx_bits not a multiple of 8 (a short frame, an SDD frame split inside a
 *   byte): the last data bit sent, bit tx_bits % 8 - 1 of the last byte (no
 *   parity, sections 6.3.2 and 6.3.4); for SENS_REQ and ALL_REQ b7 of
 *   NFCS_DIG_NFCA_SENS_REQ or NFCS_DIG_NFCA_ALL_REQ.
 * - with NFCS_RF_TX_CRC: the parity bit of CRC_A2, the CRC_A the radio adds
 *   (nfcs_dig_nfca_crc_a() of the bytes).
 * - otherwise: the parity bit of the last byte.
 *
 * Pure function: any context, does not block.
 *
 * @param frame The frame, with flags, tx and tx_bits set; tx_bits is not 0.
 *
 * @return 1 or 0.
 */
uint8_t nfcs_dig_nfca_last_bit(const struct nfcs_rf_frame *frame);

/**
 * @brief Send one frame through the radio, with the checks every frame needs.
 *
 * In order:
 * 1. If @p cancel is non-zero, returns -ECANCELED. Nothing is sent.
 * 2. Busy-waits NFCS_DIG_NFCA_FDT_POLL_MIN_US with k_busy_wait(). This keeps
 *    FDT_A,POLL,MIN after the previous listen frame (Digital 2.3
 *    Req 6.10.3.1), measured from the return of the previous frame, which
 *    comes after the end of its answer. After an ALL_REQ, SENS_REQ, SDD_REQ
 *    or SEL_REQ that got no answer it keeps FDT_A,PP,MIN, which is
 *    FDT_A,POLL,MIN counted from the end of that frame (Req 6.10.2.1), since
 *    the frame returns after it ended. After SLP_REQ, FDT_A,PP,MIN is 1.1 ms;
 *    nfcs_dig_nfca_slp_req() waits the rest before it returns. After a
 *    Type 2 or ISO-DEP command that got no answer Digital 2.3 gives no
 *    FDT_A,PP, and the same wait is kept (CHOSEN). GT_A does not apply
 *    between commands (Activity 2.3 Req 7.1.1.2).
 * 3. Clears the out fields and calls nfcs_rf_transceive() once.
 *
 * Thread only. Blocks for at most the busy wait plus the bound rf.h gives
 * for nfcs_rf_transceive(), called B(n, fwt) in these headers: the frame
 * waiting time fwt, the air time of n bytes sent and of the answer, and
 * NFCS_RF_LIMIT_TRANSPORT_MS of the radio.
 *
 * @param rf     The radio, owned by the calling thread, poll NFC-A, field on.
 * @param cancel The backend's cancel flag; read only.
 * @param frame  The frame; as for nfcs_rf_transceive().
 *
 * @retval 0          As nfcs_rf_transceive().
 * @retval -ETIMEDOUT As nfcs_rf_transceive().
 * @retval -EBADMSG   As nfcs_rf_transceive(); rx_status says how.
 * @retval -EMSGSIZE  As nfcs_rf_transceive().
 * @retval -ECANCELED @p cancel was set, nothing was sent; or the radio was
 *                    aborted (rf.h).
 * @retval -EIO       The radio returned -EIO, or refused a frame this layer
 *                    built (-EINVAL, -ENOTSUP, -EBUSY; logged as an error).
 */
int nfcs_dig_nfca_frame(const struct nfcs_rf *rf, const atomic_t *cancel,
			struct nfcs_rf_frame *frame);

/**
 * @brief Send SENS_REQ or ALL_REQ and read the SENS_RES.
 *
 * SENS_REQ (26h, Digital 2.3 Table 8) and ALL_REQ (52h, Table 7) are 7-bit
 * short frames (NFCS_RF_SHORT_FRAME), fwt_fc NFCS_DIG_NFCA_NRT_FC() of
 * nfcs_dig_nfca_last_bit() (0 for SENS_REQ, 1 for ALL_REQ), rx_cap
 * NFCS_DIG_NFCA_SENS_RES_LEN.
 *
 * Checks: two whole bytes; Digital 2.3 Req 6.6.3.9 (byte 1 b5 to b1 = 00000b
 * with byte 2 b4 to b1 other than 1100b is a Syntax Error). Every other
 * value, RFU values included, is accepted (Req 6.6.3.5); RFU bits are
 * ignored (Req 1.9.3.2).
 *
 * @param rf       The radio, as for nfcs_dig_nfca_frame().
 * @param cancel   The backend's cancel flag; read only.
 * @param all_req  true for ALL_REQ, which also wakes devices in SLEEP_A;
 *                 false for SENS_REQ.
 * @param sens_res Out: the SENS_RES, byte 1 first.
 *
 * @retval 0          @p sens_res holds a SENS_RES that passed the checks.
 * @retval -ETIMEDOUT Nothing answered (Timeout Error).
 * @retval -EBADMSG   An answer came but was damaged, a partial last byte
 *                    included (Transmission Error). Several devices answering
 *                    with different SENS_RES give this.
 * @retval -EPROTO    A correct frame of the wrong length (the radio's
 *                    -EMSGSIZE included), or Req 6.6.3.9 failed (a Syntax
 *                    Error, which is a Protocol Error).
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 */
int nfcs_dig_nfca_sens_req(const struct nfcs_rf *rf, const atomic_t *cancel, bool all_req,
			   uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN]);

/**
 * @brief Number of NFCID1 CLn bits known before the first collision.
 *
 * The first collided bit is given as a frame bit: p = 8 x @p collision_bytes
 * + @p collision_bits, counted from the first bit of the SDD_REQ sent
 * (SEL_CMD, SEL_PAR and the @p sent data bits come first), so the bits of
 * NFCID1 CLn before it number p - NFCS_DIG_NFCA_SDD_HDR_BITS.
 * nfcs_dig_nfca_sdd_res() turns the radio's coll_bit (rf.h, counted in the
 * answer) into p.
 *
 * Pure function, but it logs at debug level: thread only, does not block.
 *
 * @param sent            NFCID1 CLn data bits the SDD_REQ carried, 0 to 32.
 * @param collision_bytes Byte index of the first collided frame bit.
 * @param collision_bits  Bit index of it in that byte, 0 to 7.
 * @param known           Out: CLn bits known, @p sent to 32. Below 32, bit
 *                        @p known is the first collided one. 32: the first
 *                        collided bit lies in the BCC (CLn bits 32 to 39), so
 *                        every CLn bit came before it and the CLn is known.
 *                        The BCC is then not checked: Digital 2.3 Reqs
 *                        6.7.2.10 and 6.7.2.14 verify it only for an answer
 *                        without collision (activity_nfca.h, step 1: a
 *                        CHOSEN departure from Figure 8).
 *
 * @retval 0        @p known is set.
 * @retval -EBADMSG The answer was damaged (Transmission Error): the position
 *                  does not fit the frame, inside the bits the poller sent or
 *                  past the end of the 56-bit SDD frame (Digital 2.3 section
 *                  6.3.4). A radio need not promise a valid position, and
 *                  damage can come reported as a collision.
 * @retval -EIO     @p collision_bits above 7.
 * @retval -EINVAL  @p sent above 32.
 */
int nfcs_dig_nfca_sdd_collision(uint8_t sent, uint8_t collision_bytes, uint8_t collision_bits,
				uint8_t *known);

/**
 * @brief Take the bits of an SDD_RES out of the radio's answer.
 *
 * The answer is laid out as rf.h lays out the answer to an SDD frame: its
 * first bit received is bit 0 of rx[0], also after an SDD_REQ that splits a
 * byte, so rx bit i is CLn bit @p sent + i. A complete answer has 40 -
 * @p sent bits (Digital 2.3 Req 6.7.2.13).
 *
 * Without a collision the answer must be complete, and every bit of
 * @p sdd_res from @p sent onwards is taken from it. With a collision, bits
 * @p sent up to the first collided one are taken (its position from
 * nfcs_dig_nfca_sdd_collision(), of the frame bit NFCS_DIG_NFCA_SDD_HDR_BITS
 * + @p sent + coll_bit), and the bits from the collided one to bit 39 are
 * cleared. For a collision in the BCC (@p known 32) the four CLn bytes are
 * taken and the BCC byte cleared. Bits before @p sent are left as they are.
 * The BCC is not checked here.
 *
 * Pure function, but it logs at debug level: thread only, does not block.
 *
 * @param sdd_res   In: bits 0 to @p sent - 1 are the bits the poller sent.
 *                  Out: the merged NFCID1 CLn and BCC.
 * @param sent      NFCID1 CLn data bits the SDD_REQ carried, 0 to 32.
 * @param frame     The frame after nfcs_rf_transceive(): rx and rx_bits, and
 *                  coll_bit with @p collision.
 * @param collision The radio reported a collision (-EBADMSG with
 *                  NFCS_RF_RX_COLLISION alone) and gives its position
 *                  (NFCS_RF_FEAT_COLLISION_POS).
 * @param known     Out: bits of @p sdd_res now known: 40 without a collision,
 *                  else the value from nfcs_dig_nfca_sdd_collision() (32 for
 *                  a collision in the BCC).
 *
 * @retval 0       @p sdd_res and @p known are set.
 * @retval -EPROTO The answer has not the number of bits the request allows:
 *                 none at all, with or without a collision, or, without a
 *                 collision, other than 40 - @p sent bits (Digital 2.3
 *                 Req 6.7.2.12; a Syntax Error, a Protocol Error).
 * @retval -EBADMSG As nfcs_dig_nfca_sdd_collision(), or a collision whose
 *                 bits before it are not all in the answer (Transmission
 *                 Error).
 * @retval -EIO    As nfcs_dig_nfca_sdd_collision().
 * @retval -EINVAL @p sent above 32.
 */
int nfcs_dig_nfca_sdd_res(uint8_t sdd_res[NFCS_DIG_NFCA_SDD_RES_LEN], uint8_t sent,
			  const struct nfcs_rf_frame *frame, bool collision, uint8_t *known);

/**
 * @brief Send one SDD_REQ and read the SDD_RES.
 *
 * Frame: NFCS_RF_SDD_FRAME, tx = SEL_CMD of @p level,
 * NFCS_DIG_NFCA_SEL_PAR(16 + *@p bits), then the first *@p bits bits of
 * @p cln, tx_bits 16 + *@p bits; fwt_fc as for SENS_REQ; rx_cap
 * NFCS_DIG_NFCA_SDD_RES_LEN. No CRC (Digital 2.3 Table 5). The answer goes
 * through nfcs_dig_nfca_sdd_res(). A collision the radio reports without a
 * position (no NFCS_RF_FEAT_COLLISION_POS) cannot be resolved and is
 * -EBADMSG.
 *
 * Without a collision the BCC is checked: the exclusive-OR of the four CLn
 * bytes (Digital 2.3 Reqs 6.7.2.10 and 6.7.2.14). With a collision in the
 * BCC, *@p bits is 32 and the BCC is not checked (the same Reqs); the
 * caller's SEL_REQ is the check.
 *
 * @param rf     The radio, as for nfcs_dig_nfca_frame().
 * @param cancel The backend's cancel flag; read only.
 * @param level  Cascade level, 1 to 3.
 * @param cln    In: its first *@p bits bits are sent. Out: NFCID1 CLn, its
 *               first *@p bits bits valid and the rest cleared.
 * @param bits   In: CLn bits to send, 0 to 32. Out: CLn bits now known,
 *               32 when every CLn bit is known (no collision, or a collision
 *               in the BCC), else the position of the first collision (at
 *               least the value passed in).
 *
 * @retval 0          @p cln and @p bits are set. *@p bits below 32 means a
 *                    collision in the CLn.
 * @retval -ETIMEDOUT Nothing answered (Timeout Error).
 * @retval -EBADMSG   Damaged: the radio's -EBADMSG other than a collision, a
 *                    wrong BCC, a collision position that does not fit the
 *                    frame or the answer (Transmission Error).
 * @retval -EPROTO    An answer with no bit, a complete answer of the wrong
 *                    length, or the radio's -EMSGSIZE (Protocol Error).
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 * @retval -EINVAL    @p level or *@p bits out of range; nothing was sent.
 */
int nfcs_dig_nfca_sdd_req(const struct nfcs_rf *rf, const atomic_t *cancel, uint8_t level,
			  uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *bits);

/**
 * @brief Send one SEL_REQ and read the SEL_RES.
 *
 * Frame: NFCS_RF_TX_CRC and NFCS_RF_RX_CRC (the radio adds and checks CRC_A;
 * SEL_REQ and SEL_RES carry it, Digital 2.3 Table 5), tx = SEL_CMD of
 * @p level, NFCS_DIG_NFCA_SEL_REQ_PAR, the four bytes of @p cln, BCC
 * (Table 18); fwt_fc as for SENS_REQ; rx_cap 1. An answer of other than 8
 * bits (rf.h returns one of fewer than 8 bits whole, with no CRC_A) is
 * damage.
 *
 * The SEL_RES content is not checked here; the caller reads b3 and b7 b6.
 *
 * @param rf      The radio, as for nfcs_dig_nfca_frame().
 * @param cancel  The backend's cancel flag; read only.
 * @param level   Cascade level, 1 to 3.
 * @param cln     NFCID1 CLn.
 * @param sel_res Out: the SEL_RES.
 *
 * @retval 0          @p sel_res is set.
 * @retval -ETIMEDOUT Nothing answered (Timeout Error).
 * @retval -EBADMSG   Damaged, a wrong CRC_A or an answer of other than one
 *                    byte besides it included (Transmission Error).
 * @retval -EPROTO    An answer longer than one byte, the radio's -EMSGSIZE
 *                    (Protocol Error).
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 * @retval -EINVAL    @p level out of range; nothing was sent.
 */
int nfcs_dig_nfca_sel_req(const struct nfcs_rf *rf, const atomic_t *cancel, uint8_t level,
			  const uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *sel_res);

/**
 * @brief Send SLP_REQ, and keep FDT_A,PP,SLP_REQ,MIN after it.
 *
 * Frame: NFCS_RF_TX_CRC, tx = NFCS_DIG_NFCA_SLP_REQ_0,
 * NFCS_DIG_NFCA_SLP_REQ_1 (Digital 2.3 Table 21); fwt_fc as for SENS_REQ
 * (CHOSEN: no document gives a receive window, as no answer comes), a
 * one-byte rx buffer of its own. The device does not answer and the poller
 * takes the command as acknowledged (Req 6.9.2.1), so the radio's
 * -ETIMEDOUT, -EBADMSG, -EMSGSIZE and 0 all count as sent.
 *
 * Once sent, it busy-waits NFCS_DIG_NFCA_FDT_PP_SLP_REQ_MIN_US less
 * NFCS_DIG_NFCA_FDT_POLL_MIN_US (600 us) before it returns. With the wait
 * nfcs_dig_nfca_frame() makes before every frame, the next command then
 * starts at least FDT_A,PP,SLP_REQ,MIN = 1.1 ms after the end of the
 * SLP_REQ (Digital 2.3 Req 6.10.2.1, Table 109), since the radio returns
 * after the end of the frame. Every SLP_REQ of the stack goes through this
 * function, so this is the one place the wait is made.
 *
 * Blocks for the bound of nfcs_dig_nfca_frame() plus 600 us.
 *
 * @param rf     The radio, as for nfcs_dig_nfca_frame().
 * @param cancel The backend's cancel flag; read only.
 *
 * @retval 0          Sent.
 * @retval -EIO       The radio misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 */
int nfcs_dig_nfca_slp_req(const struct nfcs_rf *rf, const atomic_t *cancel);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_DIGITAL_NFCA_H_ */
