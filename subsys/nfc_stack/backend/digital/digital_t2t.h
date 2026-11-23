/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.11, 6.3, 6.4, 6.10.1, 12.3,
 *          12.4, 12.6 and B.6 (Table 113); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31)
 *          sections 5.1 to 5.3 (Tables 3 to 5); NFC Forum Digital Protocol 1.0 (2010-11-17)
 *          sections 9.6 to 9.9 and A.5 (Tables 53, 55, 118: waits, ACK and NACK);
 *          NFC Forum Activity 2.3 (2023-02-03) section 9.5.6;
 *          ST DS12484 Rev 8 section 4.2.7, DS13541 Rev 11 section 4.2.6 and Table 48 (timer start)
 */

/**
 * @file
 * @brief One exchange with an active Type 2 Tag platform device.
 *
 * The command bytes come from the caller (the tag layer, through the stack)
 * and are sent as one standard frame with CRC_A. This layer recognises three
 * commands of Type 2 Tag Operation 1.1 section 5 (nfcs_dig_t2t_command()) to
 * choose how long to wait for their answer and whether to send a READ or
 * WRITE again. Of an answer's content it judges a 4-bit answer (ACK is
 * passed up, except to a READ; NACK is a Protocol Error, Digital 1.0 Reqs
 * 9.6.2.3, 9.7.2.1, 9.8.3.1, and so is any other 4-bit value) and the
 * length of a READ Response. Any other command, proprietary ones included
 * (Activity 2.3 Req 9.5.6.1), is sent as it is. What follows a Protocol or
 * Timeout Error, the recovery of Digital 2.3 Req 12.6.1.2, is the backend's
 * (digital_backend.h, exchange()); nfcs_dig_t2t_exchange() tells it, in
 * @p cut, which Timeout Errors are the caller's.
 *
 * Which documents. Digital Protocol 2.3 keeps of the Type 2 Tag platform only
 * its frames, its error handling and n_T2T,RETRY,ERROR (section 12, Table
 * 113) and sends its commands and timing to the Type 2 Tag specification
 * (section 12.5); later versions of Digital Protocol moved the Type 2 Tag
 * platform to that specification, whose version after 1.1 is not on hand.
 * Type 2 Tag Operation 1.1 gives the command codes but refers back to
 * Digital Protocol for the waits and the ACK and NACK codings. So the waits
 * (FDT_T2T,READ/WRITE/SL,MAX, Delta T_POLL, PAT_T2T,SL,MAX), the ACK and NACK
 * values and the NACK's meaning keep their citation of Digital Protocol 1.0
 * section 9 and Table 118.
 *
 * Timing. Digital 2.3 Table 23 ("All other Commands") and Req 6.10.1.5 apply
 * to every NFC-A poll frame: the mask receive time of digital_nfca.h,
 * NFCS_DIG_NFCA_MASK_RX_FC, and its stated departure from Req 6.10.1.5 apply
 * as for every NFC-A frame.
 */

#ifndef NFC_STACK_BACKEND_DIGITAL_T2T_H_
#define NFC_STACK_BACKEND_DIGITAL_T2T_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/xfer.h>

#include "digital_nfca.h"

#ifdef __cplusplus
extern "C" {
#endif

/** READ: 30h, then BNo; 2 bytes before CRC_A. Type 2 Tag Operation 1.1 Table 3. */
#define NFCS_DIG_T2T_READ     0x30U
#define NFCS_DIG_T2T_READ_LEN 2U

/** WRITE: A2h, BNo, 4 data bytes; 6 bytes before CRC_A. Type 2 Tag Operation 1.1 Table 4. */
#define NFCS_DIG_T2T_WRITE     0xA2U
#define NFCS_DIG_T2T_WRITE_LEN 6U

/** READ Response: 16 bytes before CRC_A. Type 2 Tag Operation 1.1 Table 3. */
#define NFCS_DIG_T2T_READ_RESP_LEN 16U

/** SECTOR SELECT packet 1: C2h FFh; 2 bytes before CRC_A. Type 2 Tag Operation 1.1 Table 5. */
#define NFCS_DIG_T2T_SECTOR_SELECT     0xC2U
#define NFCS_DIG_T2T_SECTOR_SELECT_2   0xFFU
#define NFCS_DIG_T2T_SECTOR_SELECT_LEN 2U

/**
 * SECTOR SELECT packet 2: SecNo and 3 RFU bytes, 4 bytes before CRC_A. Type 2
 * Tag Operation 1.1 Table 5, RQ_T2T_CSE_017.
 */
#define NFCS_DIG_T2T_SECTOR_SELECT_P2_LEN 4U

/**
 * SecNo FFh is RFU (Type 2 Tag Operation 1.1 Table 5, RQ_T2T_CSE_018), so no
 * tag is ever in that sector; the backend uses the value for "sector not
 * known" (digital_backend.h, @c t2t_sector).
 */
#define NFCS_DIG_T2T_SECNO_RFU 0xFFU

/**
 * FDT_T2T,READ,MAX, Poll Mode: 5 ms = 67800 fc. Digital 1.0 Req 9.9.1.3, Table 118: later
 * versions of Digital Protocol moved the Type 2 Tag platform to the Type 2 Tag
 * specification, whose version after 1.1 is not on hand (file comment).
 */
#define NFCS_DIG_T2T_FDT_READ_FC 67800U

/** FDT_T2T,WRITE,MAX, Poll Mode: 10 ms = 135600 fc. Digital 1.0 Req 9.9.1.3, Table 118. */
#define NFCS_DIG_T2T_FDT_WRITE_FC 135600U

/** FDT_T2T,SL,MAX, Poll Mode: 1 ms = 13560 fc. Digital 1.0 Req 9.9.1.3, Table 118. */
#define NFCS_DIG_T2T_FDT_SL_FC 13560U

/**
 * Delta T_POLL: time after FDT_T2T,x,MAX in which the poller may still take
 * an answer, 20 ms = 271200 fc. Digital 1.0 Req 9.9.1.3, Table 118. This
 * layer takes it.
 */
#define NFCS_DIG_T2T_DELTA_POLL_FC 271200U

/**
 * CHOSEN, not from a document: margin kept inside Delta T_POLL for the chip,
 * 13560 fc (1 ms). The wait handed to the chip is FDT_T2T,x,MAX + Delta T_POLL
 * minus this margin, so that, with the chip's rounding up to its timer step
 * and its unknown point of counting an answer as started, no answer is taken
 * later than Req 9.9.1.3 allows. To be checked on the bench.
 */
#define NFCS_DIG_T2T_NRT_MARGIN_FC 13560U

/** The wait for a recognised command whose FDT_T2T,x,MAX is @p fdt, in fc. */
#define NFCS_DIG_T2T_WAIT_FC(fdt) ((fdt) + NFCS_DIG_T2T_DELTA_POLL_FC - NFCS_DIG_T2T_NRT_MARGIN_FC)

/**
 * CHOSEN, a KNOWN DEPARTURE from Digital 1.0 Req 9.8.3.3: the window in
 * which the backend looks for an answer to a SECTOR SELECT packet 2 that it
 * sends itself, to select a sector again before it resends a READ or WRITE
 * (digital_backend.h, exchange()); silence through it is the passive ACK.
 * Req 9.8.3.3 counts packet 2 as successful when nothing answers within
 * PAT_T2T,SL,MAX, 1.00 ms in Poll Mode (0.95 ms in Listen Mode, Digital 1.0
 * Appendix A.5 Table 118). This window is at least the wait for an answer to
 * packet 1, NFCS_DIG_T2T_WAIT_FC(NFCS_DIG_T2T_FDT_SL_FC), 271200 fc (20 ms):
 * the backend gives it as a timeout, which K_USEC() rounds up to whole system
 * ticks (20 ms exactly at 100 Hz, 1 kHz and 10 kHz), and step 1 below
 * measures the time left at up to one tick above it, so at a 100 Hz tick the
 * window is 20 to 30 ms. An answer
 * after PAT_T2T,SL,MAX and within it is taken as a refusal (a Protocol
 * Error) where the document would already have counted success, so that a
 * late refusal is never taken for a change of sector. A tag that keeps the
 * Listen Mode value never answers there. A packet 2 the caller sends waits
 * as long as its timeout says (step 1 below).
 */
#define NFCS_DIG_T2T_SEL2_WAIT_FC NFCS_DIG_T2T_WAIT_FC(NFCS_DIG_T2T_FDT_SL_FC)

/**
 * CHOSEN, not from a document: no-response time handed to the chip for an
 * exchange with NFCS_XFER_NO_RX, 1 fc, which the chip rounds up to its
 * timer step. The chip always waits for an answer; this makes that wait as
 * short as it can be.
 */
#define NFCS_DIG_T2T_NO_RX_FC 1U

/**
 * Data bits of ACK and NACK, a T2T Short Frame. Digital 2.3 Reqs 12.3.1.1 and
 * 12.4.1.1; the values in Digital 1.0 Tables 53 and 55 (file comment).
 */
#define NFCS_DIG_T2T_ACK_NACK_BITS 4U

/** ACK: Ah. Digital 1.0 Table 55 (file comment). */
#define NFCS_DIG_T2T_ACK 0x0AU

/** NACK: b4 and b2 are 0 (0h, 1h, 4h or 5h). Digital 1.0 Table 53 (file comment). */
#define NFCS_DIG_T2T_NACK_ZERO_BITS (BIT(3) | BIT(1))

/**
 * n_T2T,RETRY,ERROR: how many times a READ or WRITE whose answer has a
 * Transmission Error is sent again. Digital 2.3 Req 12.6.1.1, Table 113 (1 to
 * 2, Poll Mode). CHOSEN: 1, the least the range allows.
 */
#define NFCS_DIG_T2T_RETRY_ERROR 1U

/** The commands this layer recognises, by nfcs_dig_t2t_command(). */
enum nfcs_dig_t2t_cmd {
	/** Any other command, SECTOR SELECT packet 2 included. */
	NFCS_DIG_T2T_CMD_OTHER,
	/** READ: NFCS_DIG_T2T_READ, NFCS_DIG_T2T_READ_LEN bytes. */
	NFCS_DIG_T2T_CMD_READ,
	/** WRITE: NFCS_DIG_T2T_WRITE, NFCS_DIG_T2T_WRITE_LEN bytes. */
	NFCS_DIG_T2T_CMD_WRITE,
	/**
	 * SECTOR SELECT packet 1: NFCS_DIG_T2T_SECTOR_SELECT,
	 * NFCS_DIG_T2T_SECTOR_SELECT_2, NFCS_DIG_T2T_SECTOR_SELECT_LEN bytes.
	 */
	NFCS_DIG_T2T_CMD_SECTOR_SELECT_1,
};

/**
 * @brief Which command an exchange carries, by its first bytes and its length.
 *
 * READ, WRITE and SECTOR SELECT packet 1 as enum nfcs_dig_t2t_cmd lists them
 * (Type 2 Tag Operation 1.1 Tables 3 to 5); anything else is
 * NFCS_DIG_T2T_CMD_OTHER. SECTOR SELECT packet 2 has no first byte of its
 * own (its first byte is the sector number) and four bytes, so it is never
 * taken for one of the three; only the backend, which knows that packet 1
 * was acknowledged just before, can tell it (digital_backend.h, exchange()).
 * The flags of @p xfer are not read.
 *
 * Pure function: any context, does not block.
 *
 * @param xfer The exchange, already checked by nfcs_xfer_check() (tx_len at
 *             least 1).
 *
 * @return The command.
 */
enum nfcs_dig_t2t_cmd nfcs_dig_t2t_command(const struct nfcs_xfer *xfer);

/**
 * @brief Send one command to the active Type 2 device and return its answer.
 *
 * In order:
 * 1. The no-response time. Let T be the time left of @c xfer->timeout,
 *    measured once at the start of the call in whole system ticks, never
 *    below it and at most one tick above it, in carrier periods rounded up,
 *    at least NFCS_DIG_T2T_NO_RX_FC (the chip refuses 0) and at most
 *    ST25R3916_NFCA_NO_RESPONSE_FC_MAX. With NFCS_XFER_NO_RX it is
 *    NFCS_DIG_T2T_NO_RX_FC. Otherwise, by nfcs_dig_t2t_command():
 *    - READ: NFCS_DIG_T2T_WAIT_FC(FDT_READ);
 *    - WRITE: NFCS_DIG_T2T_WAIT_FC(FDT_WRITE);
 *    - SECTOR SELECT packet 1: NFCS_DIG_T2T_WAIT_FC(FDT_SL);
 *    the shorter of that and T. For any other command, T. Each wait,
 *    rounded up to the chip's 64 fc step (the chip's timer runs
 *    ST25R3916_NFCA_RX_START_DETECT_FC longer, to the start it detects 512 fc
 *    after the answer's first edge at the earliest, so the first edge may
 *    come no later) and counted from the end of the
 *    chip's EoF, at most 320 fc after the poller's last pause (digital_nfca.h,
 *    NFCS_DIG_NFCA_MASK_RX_FC), stays within FDT_T2T,x,MAX + Delta T_POLL,
 *    beyond which Digital 1.0 Req 9.9.1.3 makes silence a Timeout Error.
 *    KNOWN DEPARTURE from Req 9.9.1.3: when T is shorter than FDT_T2T,x,MAX,
 *    the wait is cut to T, below the least wait that requirement asks of the
 *    poller; the caller's bound wins, up to the chip's start-detection
 *    delay: the chip's timer is loaded with T plus
 *    ST25R3916_NFCA_RX_START_DETECT_FC, so a silence after a cut wait is
 *    reported up to 575 fc (42 us) after T: the delay of 512 fc and up to
 *    63 fc of rounding to the chip's 64 fc step. *@p cut is set true exactly when the
 *    command is one of the three, NFCS_XFER_NO_RX is clear and T is shorter
 *    than the wait above, so that the wait handed to the chip is T; false
 *    in every other case. This is the decision of this step, made once: the
 *    retry of step 4 waits as long, and the backend takes an -ETIMEDOUT
 *    with @p cut true as the caller's, not as a Timeout Error of the
 *    document. With an absolute timeout too, the decision is the one made
 *    here when the wait was chosen, however close the deadline is when the
 *    call returns.
 * 2. One frame through nfcs_dig_nfca_frame(): kind ST25R3916_NFCA_TX_DATA,
 *    flag ST25R3916_NFCA_TX_CRC only (the chip adds CRC_A and is told not to
 *    check the answer's), tx = @c xfer->tx, @c xfer->tx_len; mask_rx_fc
 *    NFCS_DIG_NFCA_MASK_RX_FC; rx = @p buf, rx_cap = @p buf_size.
 * 3. The answer:
 *    - With NFCS_XFER_NO_RX, every outcome but -EIO and -ECANCELED is 0, and
 *      @c rx_len and @c rx_last_bits are 0.
 *    - One byte with 4 valid bits (no CRC_A, Digital 2.3 Req 12.4.1.3): an
 *      ACK (NFCS_DIG_T2T_ACK) is copied to @c xfer->rx[0] in its low 4 bits,
 *      upper bits 0; @c rx_len 1, @c rx_last_bits 4. A NACK is -EPROTO
 *      (Digital 1.0 Reqs 9.6.2.3, 9.7.2.1, 9.8.3.1). Any other 4-bit value
 *      is a correct frame whose content no document on hand defines, a
 *      Syntax Error and so a Protocol Error (Digital 2.3 section 1.11):
 *      -EPROTO. To a READ every 4-bit answer, an ACK included, is -EPROTO:
 *      a READ is answered by a READ Response or a NACK (Type 2 Tag
 *      Operation 1.1 Table 3), so an ACK is a Syntax Error too.
 *    - Any other answer with a partial last byte: -EBADMSG (a standard frame
 *      ends on a whole byte, Digital 2.3 section 6.3.3).
 *    - Whole bytes: fewer than 3 is -EBADMSG (no payload besides CRC_A).
 *      CRC_A over all but the last two bytes, by nfcs_dig_nfca_crc_a(),
 *      must equal the last two (CRC_A1 first), else -EBADMSG (Digital 2.3
 *      Reqs 6.4.1.4 and 12.4.1.4). For a READ, the payload, CRC_A removed,
 *      must be NFCS_DIG_T2T_READ_RESP_LEN bytes (Table 3), else -EPROTO (a
 *      Syntax Error). Then the payload must fit
 *      @c xfer->rx_cap, else -EMSGSIZE: the tag broke no rule, the caller's
 *      buffer is too small, and the backend starts no recovery for it. The
 *      payload is copied, @c rx_len is its length, @c rx_last_bits 0.
 * 4. A READ or WRITE whose answer was -EBADMSG (a Transmission Error) is sent
 *    again, steps 2 and 3 with the same no-response time, up to
 *    NFCS_DIG_T2T_RETRY_ERROR times (Digital 2.3 Req 12.6.1.1). The last
 *    answer is the result: -EBADMSG after the last retry is the
 *    Unrecoverable Transmission Exception of that requirement. No other
 *    command and no other code is sent again here; what follows a Protocol
 *    or Timeout Error is the backend's (digital_backend.h, exchange()).
 *
 * The length of an answer to a WRITE, a SECTOR SELECT packet 1 or any other
 * command is not checked: only the caller knows what it expects.
 *
 * @c xfer->timeout is how long to wait for each answer (xfer.h): it bounds
 * the no-response time, measured at the start of the call in whole system
 * ticks, at most one system tick above it. Each frame lasts longer by the
 * busy wait of nfcs_dig_nfca_frame(), the time the command and the answer
 * are on air and the chip layer's own bounds. With n = @c xfer->tx_len, one
 * frame returns within @c xfer->timeout + 500 us + (n + 2) x 2048 fc +
 * ST25R3916_NFCA_RX_START_DETECT_FC (512 fc, the chip's start-detection
 * delay, which the chip layer adds to every no-response time) + 64 fc +
 * 1048576 fc (77.4 ms) + 20 ms + 7 system ticks (the one of the
 * measure and the 6 of the chip layer) + the SPI transfers of one
 * st25r3916_nfca_transceive(): that is nfcs_dig_nfca_frame()'s bound with
 * the no-response time above. The fixed part is the chip layer's software
 * bound for a longest answer, not a time on air. The call sends at most
 * 1 + NFCS_DIG_T2T_RETRY_ERROR frames, so it returns within that many times
 * this bound.
 *
 * Thread only, never from an interrupt. Blocks as stated above. The chip
 * must be resumed, set up and have its field on, with the device active.
 * Logs the cause of every error return and of every retry at debug level,
 * and dumps the command and the answer at debug level.
 *
 * @param chip     Chip device.
 * @param cancel   The backend's cancel flag; read only.
 * @param xfer     The exchange, already checked by nfcs_xfer_check(). Its
 *                 buffers are the caller's, borrowed for the call; the out
 *                 fields are written only on 0.
 * @param buf      Room for the chip's answer, CRC_A included. Borrowed.
 * @param buf_size Bytes at @p buf, at least 3.
 * @param cut      Out: whether the caller's timeout cut the wait (step 1).
 *                 Written on every return.
 *
 * @retval 0          The answer is in @p xfer.
 * @retval -ETIMEDOUT No answer within the no-response time.
 * @retval -EBADMSG   The answer was damaged: the chip's -EBADMSG, a wrong
 *                    CRC_A, a partial byte other than a 4-bit answer, or no
 *                    payload; for a READ or WRITE, also after the retry.
 * @retval -EPROTO    A 4-bit answer other than ACK: a NACK (the tag refused)
 *                    or an undefined value. For a READ, also an ACK, or an
 *                    answer that is not NFCS_DIG_T2T_READ_RESP_LEN bytes.
 * @retval -EMSGSIZE  The answer does not fit @c xfer->rx_cap (for a READ, a
 *                    READ Response of the right length), or the chip's
 *                    -EMSGSIZE (the command or the answer does not fit its
 *                    FIFO or @p buf).
 * @retval -EIO       The chip misbehaved.
 * @retval -ECANCELED @p cancel was set; nothing was sent, or the retry was
 *                    not sent.
 */
int nfcs_dig_t2t_exchange(const struct device *chip, const atomic_t *cancel, struct nfcs_xfer *xfer,
			  uint8_t *buf, size_t buf_size, bool *cut);

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_BACKEND_DIGITAL_T2T_H_ */
