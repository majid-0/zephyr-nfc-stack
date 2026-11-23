/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.10 and 12.6 (Tables 22, 23 and
 *          109); NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.9.1.3 and Table 118 (Type 2
 *          waits); NFC Forum Activity 2.3 (2023-02-03) section 9.4.4; NFC Forum Type 2 Tag
 *          Operation 1.1 (T2TOP, 2011-05-31) Tables 3 and 4 and Appendix B;
 *          include/nfc_stack/stack.h and rw.h (the contract under test); ST DS12484 Rev 8 and
 *          DS13541 Rev 11 Table 38
 */

/**
 * @file
 * @brief Fixture of the end-to-end suites: an application-style stack on the
 *        emulated chip, Type 2 tags (t2t_card.h) in its field, and checks of
 *        what went on air.
 *
 * Every test starts with the stack stopped, no card in the field, no
 * injected fault, an empty air log, and ends with it stopped by
 * it_stop_idle() or by the after hook.
 */

#ifndef NFC_STACK_TEST_INTEGRATION_ITEST_H_
#define NFC_STACK_TEST_INTEGRATION_ITEST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

/* The Type 2 tag suite's helpers: struct img, oracle_write(), the models `tag` and `replay`. */
#include "common.h"
#include "st25r3916_emul.h"
#include "t2t_card.h"

/** The application's stack, on the chip node "nfc". */
extern struct nfcs_stack it_stack;

extern const struct device *const it_chip;
extern const struct emul *const it_emul;

/** The cards; card 0's memory is the tag suite's `tag`, card 1's is it_tag2. */
extern struct t2t_card it_cards[2];
extern struct t2t_tag it_tag2;

/** NFCID1s of the two cards: single size (not 08h, Digital 2.3 Table 17) and double size. */
extern const uint8_t it_id0[4];
extern const uint8_t it_id1[7];

/*
 * Numbers from the documents, written out here so that a wrong constant
 * below the public API fails a test. The Type 2 waits are those of Digital
 * Protocol 1.0: later versions of Digital Protocol moved the Type 2 Tag
 * platform to the Type 2 Tag specification, whose version after 1.1 is not
 * on hand.
 */
/** READ 30h and WRITE A2h, 2 and 6 bytes before CRC_A. T2TOP Tables 3, 4. */
#define DOC_READ               0x30U
#define DOC_READ_LEN           2U
#define DOC_WRITE              0xA2U
#define DOC_WRITE_LEN          6U
/** Terminator TLV. T2TOP section 2.3 Table 2. */
#define DOC_TERMINATOR         0xFEU
/**
 * The chip's start-detection delay, 4 bit durations of 128/fc (ST DS12484 and
 * DS13541 Table 38, rx_start_emv 0; Digital 2.3 section 3.1): the chip's
 * No-response timer holds the wait to an answer's first edge plus this.
 */
#define DOC_RX_START_DETECT_FC (4U * 128U)
/** FDT_T2T,x,MAX, Poll Mode: 5 and 10 ms; Delta T_POLL 20 ms. Digital 1.0 Table 118, in fc. */
#define DOC_POLL_READ_FC       (5 * 13560)
#define DOC_POLL_WRITE_FC      (10 * 13560)
#define DOC_DELTA_POLL_FC      (20 * 13560)
/** FDT_T2T,x,MAX, Listen Mode: 4.75 and 9.5 ms. Digital 1.0 Req 9.9.1.3, Table 118, in fc. */
#define DOC_LISTEN_READ_FC     64410
#define DOC_LISTEN_WRITE_FC    128820
/**
 * FDT_A,LISTEN,MIN for n = n_A,MIN = 9 after a last bit 0, the earliest
 * answer. Digital 2.3 Tables 22, 23 and 109.
 */
#define DOC_FDT_LISTEN_MIN_FC  (9 * 128 + 20)
/** FDT_A,POLL,MIN, Poll Mode, 500 us. Digital 2.3 Table 109. */
#define DOC_FDT_POLL_US        500

/** Long enough for a poll to find the cards, at any tick rate. */
#define IT_FIND_TIMEOUT K_SECONDS(10)

/** Room for any message the tests read. */
#define IT_MSG_MAX 1024U

/** Start an image (tag suite, img_start()) and append its NDEF Message TLV and a Terminator. */
void it_img_b1(struct img *im, const uint8_t *msg, size_t n);

/**
 * The dynamic layout of T2TOP Appendix B.2: Lock Control TLV E0h 06h 33h
 * (Lock2 at ByteAddr 112, 00h, written by OR), Memory Control TLV E1h 0Fh
 * 03h (ByteAddr 113 to 127), with CC2 @p cc2 (0Ch in the appendix), then the
 * NDEF Message TLV and a Terminator. Loaded into `tag` and `pristine`.
 */
void it_img_b2(struct img *im, uint8_t cc2, const uint8_t *msg, size_t n);

/** Byte @p i of the test message number @p which. */
uint8_t it_msg(unsigned int which, size_t i);

/** Fill @p buf with @p n bytes of message @p which. */
void it_msg_fill(unsigned int which, uint8_t *buf, size_t n);

/** Put card @p i in the field with NFCID1 @p id of @p len bytes and memory @p tg. */
void it_card_add(size_t i, const uint8_t *id, uint8_t len, struct t2t_tag *tg);

/** nfcs_start() for NFC-A; asserts 0. */
void it_start(void);

/**
 * nfcs_process() until TARGET_FOUND; asserts the target (stack.h struct
 * nfcs_target: NFC-A, Type 2, the NFCID1, first byte first) when @p id is
 * not NULL. Returns the target.
 */
const struct nfcs_target *it_find(const uint8_t *id, uint8_t len);

/** Empty the air log, the cards' logs and the models' logs before a call under test. */
void it_air_begin(void);

/**
 * Check every air log event since it_air_begin(), and card @p i's log:
 * - the field stayed on; every frame is a standard frame sent with CRC_A
 *   (Transmit with CRC, whole bytes, no anticollision), but those of a
 *   recovery;
 * - every frame is a READ (T2TOP Table 3), or with @p writes also a WRITE
 *   (Table 4), and there are as many as the card received; a recovery
 *   (digital_backend.h, exchange(); Digital 2.3 Req 12.6.1.2) may follow one
 *   of them: an ALL_REQ, SEL_REQ frames, and the same command once more
 *   (Activity 2.3 Reqs 9.4.4.4 to 9.4.4.11);
 * - at least FDT_A,POLL,MIN from the end of one frame to the next (Digital
 *   2.3 Table 109);
 * - the reader waits for each answer at least FDT_T2T,x,MAX and at most
 *   FDT_T2T,x,MAX + Delta T_POLL, Poll Mode (Req 9.9.1.3, Table 118);
 * - every answer the card sent started between FDT_A,LISTEN,MIN and
 *   FDT_T2T,x,MAX, Listen Mode (Digital 2.3 Tables 22, 23; Digital 1.0
 *   Table 118), and the reader took it.
 * Returns the number of Type 2 frames.
 */
uint32_t it_check_air(size_t i, bool writes);

/** Number of recoveries (ALL_REQ frames) in the air log since it_air_begin(). */
uint32_t it_air_recoveries(void);

/** Number of WRITE frames in the air log since it_air_begin(). */
uint32_t it_air_writes(void);

/** Check the WRITE frames in the air log, in order, against @p x (bytes as sent). */
void it_check_air_writes(const struct exp_writes *x);

/**
 * Index, counting from 0 over every exchange, of WRITE number @p k (from 0)
 * that the tag layer sends for writing @p msg to `pristine`, found by a dry
 * run of the tag layer on a copy (`replay`). Asserts there is one.
 */
uint32_t it_write_exchange_index(const uint8_t *msg, size_t n, uint32_t k);

/** `pristine` with the first @p count WRITEs of @p x carried out, into `replay`. */
void it_replay_prefix(const struct exp_writes *x, size_t count);

/**
 * Assert the state after nfcs_stop(), as stack.h and digital_backend.h
 * "Power" give it: field off, no runtime PM reference, the chip in
 * Power-down with runtime PM and in Ready mode without it.
 */
void it_expect_idle_power(void);

/** nfcs_stop(); asserts 0 and it_expect_idle_power(), and that the emulator saw no violation. */
void it_stop_idle(void);

/** Read the NDEF message and assert 0 and that it equals @p msg. */
void it_read_expect(const uint8_t *msg, size_t n);

/** Suite hooks. */
void it_before(void *fixture);
void it_after(void *fixture);

/*
 * Suites are registered with ZTEST_SUITE() written out at the start of a
 * line: Twister finds suite names by scanning the sources for that.
 */

#endif /* NFC_STACK_TEST_INTEGRATION_ITEST_H_ */
