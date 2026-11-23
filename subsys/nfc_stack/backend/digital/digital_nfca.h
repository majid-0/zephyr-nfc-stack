/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9 to 1.11, 3.1, 6.3 to 6.10,
 *          B.2; NFC Forum Activity 2.3 (2023-02-03) Reqs 7.1.1.2, 9.3.4.7;
 *          Zephyr 4.5 include/zephyr/sys/crc.h and subsys/crc/crc16_sw.c (CRC routine);
 *          ST DS12484 Rev 8 section 4.2.7, DS13541 Rev 11 section 4.2.6 and Table 48 (timer start),
 *          DS12484 and DS13541 Table 68 (collision position)
 */

/**
 * @file
 * @brief NFC-A poll commands at 106 kbit/s, one function per command.
 *
 * Each function builds one command of Digital 2.3 section 6, sends it with
 * st25r3916_nfca_transceive() and checks the answer as section 6 asks. This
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
 * The chip misbehaving, including -EINVAL from st25r3916_nfca_transceive()
 * for a frame this layer built, is -EIO. A pending cancel is -ECANCELED.
 *
 * Rules for every function here that sends a frame:
 * - Thread only, never from an interrupt. It blocks. The chip must be
 *   resumed, set up with st25r3916_nfca_setup() and have its field on. The
 *   caller guarantees that no other thread is in the chip layer.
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

#include <zephyr/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>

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
 * last bit of 1. Documentation of the requirement that
 * NFCS_DIG_NFCA_MASK_RX_FC departs from, and used by its build-time checks.
 */
#define NFCS_DIG_NFCA_IGNORE_0_FC (NFCS_DIG_NFCA_FDT_LISTEN_0_FC - NFCS_DIG_NFCA_BD_FC)
#define NFCS_DIG_NFCA_IGNORE_1_FC (NFCS_DIG_NFCA_FDT_LISTEN_1_FC - NFCS_DIG_NFCA_BD_FC)

/**
 * Where an on-time answer can begin at the earliest, counted from the start
 * of the chip's timers, without the pause: 916 fc. See
 * NFCS_DIG_NFCA_MASK_RX_FC; digital_nfca.c checks the mask against it.
 */
#define NFCS_DIG_NFCA_ANSWER_EARLIEST_FC (NFCS_DIG_NFCA_IGNORE_0_FC - NFCS_DIG_NFCA_BD_FC)

/**
 * TUNED ON THE BENCH, not from a document: the mask receive time
 * handed to the chip for every frame of this layer, of digital_t2t.h (Digital
 * 2.3 Table 23, "All other Commands", and Req 6.10.1.5 apply to every NFC-A
 * poll frame, a Type 2 command included) and of
 * digital_isodep.h, whatever the last bit: 768 fc, 12 whole steps of
 * ST25R3916_NFCA_MASK_RX_STEP_FC, the register's reset value 0Ch on the
 * ST25R3916B (DS13541 Table 48).
 *
 * Seen on the bench, 2026-11-17, nrf54lm20dk/nrf54lm20b/cpuapp with an
 * ST25R3916B: with a mask of 960 fc or less the answers to REQA, SDD_REQ and
 * SEL_REQ were clean, 20 of 20 each; from 1024 fc on the answers to REQA and
 * SDD_REQ came back damaged, not lost, and no SEL_REQ was sent. Inferred,
 * not seen: reading 1 below (1044 + p fc) is excluded, since 1024 fc would
 * then be clean; reading 2 (916 + p fc, below 960 fc) fits if a mask that
 * ends a few carrier periods into the answer's first bit still lets it be
 * received. 768 fc is kept, 192 fc below the last clean value.
 *
 * Why not the window of Req 6.10.1.5. Digital 2.3 counts FDT_A,LISTEN from
 * the end of the poller's last pause (Figure 8); the chip starts its Mask
 * receive and No-response timers at the end of the EoF (DS12484 section
 * 4.2.7, DS13541 section 4.2.6), and the datasheets do not say where that
 * lies relative to the pause. The poller's EoF is a logic 0 followed by
 * pattern Y (Digital 2.3 Req 6.3.1.2). With p the pause length (about 27 to
 * 41 fc):
 * - Reading 1, the EoF ends with its logic 0 bit. After a last bit of 0 the
 *   EoF bit carries the last pause at its start, so the timers start
 *   128 - p fc after it, and an answer at FDT_A,LISTEN,MIN = 1172 fc starts
 *   1172 - 128 + p = 1044 + p fc after the timers' start. After a last bit
 *   of 1 the last pause ends 64 + p fc into that bit, the timers start
 *   256 - 64 - p fc after it, and an answer at 1236 fc starts 1236 - 192 + p
 *   = 1044 + p fc after the timers' start.
 * - Reading 2, the EoF ends with its pattern Y, one bit duration later, as
 *   Req 6.3.1.2 defines the EoF: the same less 128 fc, 916 + p fc
 *   (NFCS_DIG_NFCA_ANSWER_EARLIEST_FC + p), whatever the last bit. The
 *   datasheets' "end of EoF" is their own term, so this stays a reading;
 *   it is the one the bench run above leaves.
 * Masking the receiver past either point hides the start of a valid answer,
 * which breaks every exchange (a first bench report shows collisions with a
 * single card in every anticollision frame); accepting an early answer does
 * not. So the mask ends before 916 fc.
 *
 * KNOWN DEPARTURE from Digital 2.3 Req 6.10.1.5. The antenna is ignored for
 * 768 fc after the timers' start. Counted from the last pause that is, under
 * reading 1, 768 + 128 - p = 896 - p fc after a last bit of 0 and
 * 768 + 192 - p = 960 - p fc after a last bit of 1: short of 1044 and
 * 1108 fc by 148 + p, about 175 to 190 fc, either way. Under reading 2 it
 * is 128 fc more and short by 20 + p, about 47 to 61 fc. An answer that
 * starts up to that much too early is taken where the requirement has it
 * ignored. The bench excludes reading 1 (see above).
 */
#define NFCS_DIG_NFCA_MASK_RX_FC (12U * ST25R3916_NFCA_MASK_RX_STEP_FC)

/**
 * CHOSEN, not from a document: margin added to FDT_A,LISTEN,MIN before the
 * chip declares no answer, 256 fc (two bit durations). The chip's timer has a
 * 64 fc step and the datasheets do not say when the chip counts an answer as
 * started. To be tuned on a chip.
 *
 * Margins. The chip's No-response timer starts where its Mask receive timer
 * does, at the end of the EoF (DS13541 section 4.2.6, DS12484 section
 * 4.2.7), so an answer at FDT_A,LISTEN,MIN starts 1044 + p fc after it under
 * reading 1 and 916 + p fc under reading 2 (NFCS_DIG_NFCA_MASK_RX_FC; p the
 * pause length, about 27 to 41 fc; the bench run named at
 * NFCS_DIG_NFCA_MASK_RX_FC excludes reading 1). The chip layer loads the timer with the
 * no-response time of NFCS_DIG_NFCA_NRT_FC(), 1428 fc or 1492 fc, plus the
 * chip's detection delay ST25R3916_NFCA_RX_START_DETECT_FC (512 fc, four bit
 * durations), rounded up to the timer's 64 fc step: 1984 fc or 2048 fc. The
 * delay is needed: seen on the bench, 2026-11-17, nrf54lm20dk with an
 * ST25R3916B, with the timer loaded with 1472 fc (the wait alone, rounded)
 * no REQA was answered, 20 of 20, in each of three runs with a Type 2 tag
 * and rx_start_emv 0 or 1, so SEL_REQ's 1536 fc was never tried; with
 * 1984 fc and 2048 fc 20 of 20 of each command were received. The run does
 * not tell four bits from five. The
 * chip sees a start that delay after the answer's first edge at the
 * earliest, assuming the start bit is one of the four bits DS12484 and
 * DS13541 Table 38 name (the datasheets do not say). Then the first edge
 * may come up to 1984 - 512 or 2048 - 512 fc after the timer starts, and an
 * on-time answer has 428 - p fc (last bit 0) or 492 - p fc (last bit 1) to
 * spare under reading 1, about 387 to 465 fc, and 556 - p or 620 - p fc
 * under reading 2, about 515 to 593 fc; 44 fc of each is the rounding to the
 * step. If the start bit is not one of the four, detection comes 640 fc
 * after the first edge and each spare falls by 128 fc: 300 - p or 364 - p fc
 * under reading 1, about 259 to 337 fc, and 428 - p or 492 - p fc under
 * reading 2, about 387 to 465 fc.
 *
 * KNOWN DEPARTURE from Digital 2.3 Req 6.10.1.3, which makes an answer to
 * ALL_REQ, SENS_REQ, SDD_REQ or SEL_REQ later than FDT_A,LISTEN,MIN a Timeout
 * Error: for the same reason an answer up to those margins late is accepted,
 * about 3 to 4.6 bit durations (about 2 to 3.6 if the start bit does not
 * count), not only the two of this constant. The
 * poller's tolerance is FDT_A,DELTA + 1 fc late (Req 6.10.1.1), FDT_A,DELTA
 * = 400 ns (Table 109), about 5.4 fc, so about 6.4 fc in all: the margins
 * above exceed it by about 381 to 587 fc (253 to 459 fc).
 */
#define NFCS_DIG_NFCA_NRT_MARGIN_FC (2U * NFCS_DIG_NFCA_BD_FC)

/**
 * No-response time handed to the chip for SENS_REQ, ALL_REQ, SDD_REQ, SEL_REQ
 * and SLP_REQ after a frame whose last bit before EoF is @p last:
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
 * card: seen on the bench, 2026-11-17, nrf54lm20dk/nrf54lm20b/cpuapp with an
 * ST25R3916B, the bench application read SEL_RES raw at both cascade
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
 * - ST25R3916_NFCA_TX_REQA and ST25R3916_NFCA_TX_WUPA: b7 of
 *   NFCS_DIG_NFCA_SENS_REQ or NFCS_DIG_NFCA_ALL_REQ (no parity, section
 *   6.3.2).
 * - ST25R3916_NFCA_TX_DATA with tx_last_bits not 0: the last data bit sent,
 *   bit tx_last_bits - 1 of the last byte (no parity after a split inside a
 *   byte, section 6.3.4).
 * - ST25R3916_NFCA_TX_DATA with ST25R3916_NFCA_TX_CRC: the parity bit of
 *   CRC_A2, the CRC_A the chip adds (nfcs_dig_nfca_crc_a() of the bytes).
 * - ST25R3916_NFCA_TX_DATA otherwise: the parity bit of the last byte.
 *
 * Pure function: any context, does not block.
 *
 * @param frame The frame, with kind, flags, tx, tx_len and tx_last_bits set;
 *              tx_len is not 0 for a data frame.
 *
 * @return 1 or 0.
 */
uint8_t nfcs_dig_nfca_last_bit(const struct st25r3916_nfca_frame *frame);

/**
 * @brief Send one frame through the chip, with the checks every frame needs.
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
 * 3. Calls st25r3916_nfca_transceive() once.
 *
 * Thread only. Blocks for at most the busy wait plus the bound the chip
 * header gives for st25r3916_nfca_transceive(), called B(n, nrt) in these
 * headers: Btx + Brx + 6 system ticks + the call's SPI transfers, for n
 * bytes sent and a no-response time nrt.
 *
 * @param chip   Chip device: resumed, set up, field on.
 * @param cancel The backend's cancel flag; read only.
 * @param frame  The frame; as for st25r3916_nfca_transceive().
 *
 * @retval 0          As st25r3916_nfca_transceive().
 * @retval -ETIMEDOUT As st25r3916_nfca_transceive().
 * @retval -EBADMSG   As st25r3916_nfca_transceive().
 * @retval -EMSGSIZE  As st25r3916_nfca_transceive().
 * @retval -EIO       The chip returned -EIO, or -EINVAL (a frame this layer
 *                    built wrongly; logged as an error). The chip documents
 *                    no other code; any code it returns besides -EINVAL is
 *                    passed on as it is.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 */
int nfcs_dig_nfca_frame(const struct device *chip, const atomic_t *cancel,
			struct st25r3916_nfca_frame *frame);

/**
 * @brief Send SENS_REQ or ALL_REQ and read the SENS_RES.
 *
 * SENS_REQ (26h, Digital 2.3 Table 8) is the chip's REQA short frame and
 * ALL_REQ (52h, Table 7) its WUPA short frame: kind ST25R3916_NFCA_TX_REQA or
 * ST25R3916_NFCA_TX_WUPA, no flags, no_response_fc NFCS_DIG_NFCA_NRT_FC() of
 * nfcs_dig_nfca_last_bit() (0 for SENS_REQ, 1 for ALL_REQ), mask_rx_fc
 * NFCS_DIG_NFCA_MASK_RX_FC, rx_cap
 * NFCS_DIG_NFCA_SENS_RES_LEN.
 *
 * Checks: two whole bytes; Digital 2.3 Req 6.6.3.9 (byte 1 b5 to b1 = 00000b
 * with byte 2 b4 to b1 other than 1100b is a Syntax Error). Every other
 * value, RFU values included, is accepted (Req 6.6.3.5); RFU bits are
 * ignored (Req 1.9.3.2).
 *
 * @param chip     Chip device: resumed, set up, field on.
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
 * @retval -EPROTO    A correct frame of the wrong length (the chip's
 *                    -EMSGSIZE included), or Req 6.6.3.9 failed (a Syntax
 *                    Error, which is a Protocol Error).
 * @retval -EIO       The chip misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 */
int nfcs_dig_nfca_sens_req(const struct device *chip, const atomic_t *cancel, bool all_req,
			   uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN]);

/**
 * @brief Number of NFCID1 CLn bits known before the first collision.
 *
 * The one place where the chip's collision position is interpreted.
 *
 * The chip counts collision_bytes and collision_bits from the first bit of
 * the frame sent, the bits sent included, and the counts point at the first
 * collided bit: seen on the bench, 2026-11-17, nrf54lm20dk with an
 * ST25R3916B and two Type 2 tags stacked, SDD_REQ 93 20 gave byte 3, bit 1
 * in most rounds (rows col16, 13 of 20, and sdd16, 15 of 20), the first bit in which the two CL1
 * answers differ (88 04 .. against 88 02 ..), with the two bytes sent as bytes 0 and 1, and later
 * bits in which they differ in the rest (5.3, 5.6, 6.6), which only a count
 * from the SDD_REQ allows (the chip header on collision_bytes). So that bit is frame bit p = 8 x
 * collision_bytes + collision_bits (SEL_CMD, SEL_PAR and the @p sent data bits come first), and the
 * bits of NFCID1 CLn before it number p - NFCS_DIG_NFCA_SDD_HDR_BITS. Not run on a chip: an SDD_REQ
 * with @p sent above 0, the next one after a collision.
 *
 * Pure function, but it logs at debug level: thread only, does not block.
 *
 * @param sent            NFCID1 CLn data bits the SDD_REQ carried, 0 to 32.
 * @param collision_bytes The chip's collision_bytes.
 * @param collision_bits  The chip's collision_bits.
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
 *                  6.3.4). The chip promises no valid position and can report
 *                  a framing error as a collision (DS12484 and DS13541
 *                  Table 68).
 *
 * Seen on the bench, 2026-11-17, nrf54lm20dk with an ST25R3916B: a damaged
 * answer from one tag was reported by the chip with a collision position
 * that fits the frame (byte 2, bit 1), which this function takes as a
 * collision between two tags (CLn bit 1, return 0) and the stack tries to
 * resolve. It was seen only with a mask that ended too late (1024/fc to
 * 1152/fc) and once in a row with the first-stage gain at 7 (rg1x7).
 * @retval -EIO     @p collision_bits above 7, which the chip's 3-bit field
 *                  cannot hold.
 * @retval -EINVAL  @p sent above 32.
 */
int nfcs_dig_nfca_sdd_collision(uint8_t sent, uint8_t collision_bytes, uint8_t collision_bits,
				uint8_t *known);

/**
 * @brief Take the bits of an SDD_RES out of the chip's answer.
 *
 * The one place where the layout of the chip's answer to an anticollision
 * frame is interpreted.
 *
 * ASSUMPTION, for the hardware backlog. It rests on the chip header's
 * sentence on ST25R3916_NFCA_ANTICOLLISION with a partial last byte sent:
 * "assumed, not confirmed on a chip: the answer's bits of that byte are in
 * rx[0] at bit positions tx_last_bits to 7, the lower bits are undefined,
 * and the parity bit after them is not checked". So when the SDD_REQ ends
 * inside a byte (@p sent % 8 = s, not 0), bits s to 7 of rx[0] are CLn bits
 * of that byte and bits 0 to s - 1 are ignored; rx[1] onwards are the
 * following bytes, whole. When s is 0, rx[0] is the first whole byte
 * received. A complete answer (40 - @p sent bits, Digital 2.3 Req 6.7.2.13)
 * is then 5 - @p sent / 8 bytes with rx_last_bits 0. If a chip shows
 * otherwise, only this function changes.
 *
 * Without a collision the answer must be complete, and every bit of
 * @p sdd_res from @p sent onwards is taken from it. With a collision, bits
 * @p sent up to the first collided one are taken (its position from
 * nfcs_dig_nfca_sdd_collision()), and the bits from the collided one to bit
 * 39 are cleared. For a collision in the BCC (@p known 32) the four CLn bytes
 * are taken and the BCC byte cleared. Bits before @p sent are left as they
 * are. The BCC is not checked here.
 *
 * Pure function, but it logs at debug level: thread only, does not block.
 *
 * @param sdd_res In: bits 0 to @p sent - 1 are the bits the poller sent.
 *                Out: the merged NFCID1 CLn and BCC.
 * @param sent    NFCID1 CLn data bits the SDD_REQ carried, 0 to 32.
 * @param frame   The frame after st25r3916_nfca_transceive() returned 0.
 * @param known   Out: bits of @p sdd_res now known: 40 without a collision,
 *                else the value from nfcs_dig_nfca_sdd_collision() (32 for a
 *                collision in the BCC).
 *
 * @retval 0       @p sdd_res and @p known are set.
 * @retval -EPROTO The answer has not the number of bits the request allows:
 *                 none at all (rx_len 0), with or without a collision, or,
 *                 without a collision, other than 40 - @p sent bits (Digital
 *                 2.3 Req 6.7.2.12; a Syntax Error, a Protocol Error).
 * @retval -EBADMSG As nfcs_dig_nfca_sdd_collision(), or a collision whose
 *                 bits before it are not all in the answer the chip returned
 *                 (Transmission Error).
 * @retval -EIO    As nfcs_dig_nfca_sdd_collision().
 * @retval -EINVAL @p sent above 32.
 */
int nfcs_dig_nfca_sdd_res(uint8_t sdd_res[NFCS_DIG_NFCA_SDD_RES_LEN], uint8_t sent,
			  const struct st25r3916_nfca_frame *frame, uint8_t *known);

/**
 * @brief Send one SDD_REQ and read the SDD_RES.
 *
 * Frame: kind ST25R3916_NFCA_TX_DATA, flag ST25R3916_NFCA_ANTICOLLISION,
 * tx = SEL_CMD of @p level, NFCS_DIG_NFCA_SEL_PAR(16 + *@p bits), then the
 * first *@p bits bits of @p cln; tx_len counts a partial last byte and
 * tx_last_bits = *@p bits % 8; no_response_fc and mask_rx_fc as for
 * SENS_REQ; rx_cap NFCS_DIG_NFCA_SDD_RES_LEN. No CRC (Digital 2.3 Table 5).
 * The answer goes through nfcs_dig_nfca_sdd_res().
 *
 * Without a collision the BCC is checked: the exclusive-OR of the four CLn
 * bytes (Digital 2.3 Reqs 6.7.2.10 and 6.7.2.14). With a collision in the
 * BCC, *@p bits is 32 and the BCC is not checked (the same Reqs); the
 * caller's SEL_REQ is the check.
 *
 * @param chip   Chip device: resumed, set up, field on.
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
 * @retval -EBADMSG   Damaged: the chip's -EBADMSG, a wrong BCC, a collision
 *                    position that does not fit the frame or the answer
 *                    (Transmission Error).
 * @retval -EPROTO    An answer with no bit, a complete answer of the wrong
 *                    length, or the chip's -EMSGSIZE (Protocol Error).
 * @retval -EIO       The chip misbehaved, or reported a collision bit count
 *                    above 7.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 * @retval -EINVAL    @p level or *@p bits out of range; nothing was sent.
 */
int nfcs_dig_nfca_sdd_req(const struct device *chip, const atomic_t *cancel, uint8_t level,
			  uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *bits);

/**
 * @brief Send one SEL_REQ and read the SEL_RES.
 *
 * Frame: kind ST25R3916_NFCA_TX_DATA, flags ST25R3916_NFCA_TX_CRC and
 * ST25R3916_NFCA_RX_CRC (the chip adds and checks CRC_A; SEL_REQ and SEL_RES
 * carry it, Digital 2.3 Table 5), tx = SEL_CMD of @p level,
 * NFCS_DIG_NFCA_SEL_REQ_PAR, the four bytes of @p cln, BCC (Table 18);
 * no_response_fc and mask_rx_fc as for SENS_REQ; rx_cap 1.
 *
 * The SEL_RES content is not checked here; the caller reads b3 and b7 b6.
 *
 * @param chip    Chip device: resumed, set up, field on.
 * @param cancel  The backend's cancel flag; read only.
 * @param level   Cascade level, 1 to 3.
 * @param cln     NFCID1 CLn.
 * @param sel_res Out: the SEL_RES.
 *
 * @retval 0          @p sel_res is set.
 * @retval -ETIMEDOUT Nothing answered (Timeout Error).
 * @retval -EBADMSG   Damaged, a wrong CRC_A or an answer with no byte besides
 *                    it included (Transmission Error).
 * @retval -EPROTO    An answer longer than one byte, the chip's -EMSGSIZE
 *                    (Protocol Error).
 * @retval -EIO       The chip misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 * @retval -EINVAL    @p level out of range; nothing was sent.
 */
int nfcs_dig_nfca_sel_req(const struct device *chip, const atomic_t *cancel, uint8_t level,
			  const uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *sel_res);

/**
 * @brief Send SLP_REQ, and keep FDT_A,PP,SLP_REQ,MIN after it.
 *
 * Frame: kind ST25R3916_NFCA_TX_DATA, flag ST25R3916_NFCA_TX_CRC, tx =
 * NFCS_DIG_NFCA_SLP_REQ_0, NFCS_DIG_NFCA_SLP_REQ_1 (Digital 2.3 Table 21);
 * no_response_fc and mask_rx_fc as for SENS_REQ (CHOSEN: no document gives
 * a receive window, as no answer comes), a one-byte rx buffer of its own.
 * The device does not answer and the poller takes the command as
 * acknowledged (Req 6.9.2.1), so the chip's -ETIMEDOUT, -EBADMSG, -EMSGSIZE
 * and 0 all count as sent.
 *
 * Once sent, it busy-waits NFCS_DIG_NFCA_FDT_PP_SLP_REQ_MIN_US less
 * NFCS_DIG_NFCA_FDT_POLL_MIN_US (600 us) before it returns. With the wait
 * nfcs_dig_nfca_frame() makes before every frame, the next command then
 * starts at least FDT_A,PP,SLP_REQ,MIN = 1.1 ms after the end of the
 * SLP_REQ (Digital 2.3 Req 6.10.2.1, Table 109), since the chip returns
 * after the end of the frame. Every SLP_REQ of the stack goes through this
 * function, so this is the one place the wait is made.
 *
 * Blocks for the bound of nfcs_dig_nfca_frame() plus 600 us.
 *
 * @param chip   Chip device: resumed, set up, field on.
 * @param cancel The backend's cancel flag; read only.
 *
 * @retval 0          Sent.
 * @retval -EIO       The chip misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent.
 */
int nfcs_dig_nfca_slp_req(const struct device *chip, const atomic_t *cancel);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_DIGITAL_NFCA_H_ */
