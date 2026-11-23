/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.10, 14.8, 16.1 and 16.2
 *          (Tables 10, 17, 20, 75 to 80, 109 and 114); NFC Forum Type 4 Tag Operation 3.0
 *          (T4TOP, 2014-01-23) sections 4.2.1, 5.1.2, 5.1.2.1, 5.5.5 to 5.5.7, Tables 4, 8, 16,
 *          17, 24, 25 and 29, Appendix C;
 *          include/nfc_stack/stack.h and rw.h (the contract under test); ST DS12484 Rev 8 and
 *          DS13541 Rev 11 Table 38
 */

/**
 * @file
 * @brief Fixture of the Type 4 end-to-end suites: an application-style stack
 *        on the emulated chip, one Type 4A card in its field (the NFC-A card
 *        model, the ISO-DEP model above it and the Type 4 tag model as its
 *        application), and checks of what went on air and to the tag.
 *
 * Every test starts with the stack stopped, no card in the field, no
 * injected fault, an empty air log, and ends with it stopped by
 * it_stop_idle() or by the after hook.
 */

#ifndef NFC_STACK_TEST_INTEGRATION_T4T_ITEST_H_
#define NFC_STACK_TEST_INTEGRATION_T4T_ITEST_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

#include "isodep_card.h"
#include "isodep_card_emul.h"
#include "st25r3916_emul.h"
#include "t4t_isodep_app.h"
#include "t4t_tag.h"

/** The application's stack, on the chip node "nfc". */
extern struct nfcs_stack it_stack;

extern const struct device *const it_chip;
extern const struct emul *const it_emul;

/** The card: its NFC-A and ISO-DEP configs, the join, the tag model and its copy before a call. */
extern struct isodep_emul_card it_card;
extern struct nfca_card_config it_ncfg;
extern struct isodep_card_config it_icfg;
extern struct t4t_isodep_app it_app;
extern struct t4t_tag it_tag;
extern struct t4t_tag it_pristine;

/** NFCID1 of the card: single size, not 08h (Digital 2.3 Table 17). */
extern const uint8_t it_id[4];

/*
 * Numbers from the documents, written out here so that a wrong constant
 * below the public API fails a test.
 */
/** SENS_RES of a single-size NFCID1 with bit frame SDD b1. Digital 2.3 Table 10. */
#define DOC_SENS_RES_1         0x01U
/** SEL_RES of a Type 4A device. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T4A        0x20U
/** FDT_A,POLL,MIN, Poll Mode, 500 us. Digital 2.3 Table 109. */
#define DOC_FDT_POLL_US        500
/**
 * The chip's start-detection delay, 4 bit durations of 128/fc (ST DS12484 and
 * DS13541 Table 38, rx_start_emv 0; Digital 2.3 section 3.1): the chip's
 * No-response timer holds the wait to an answer's first edge plus this.
 */
#define DOC_RX_START_DETECT_FC (4U * 128U)
/** FWT = 4096 x 2^FWI fc. Digital 2.3 section 14.8.1. */
#define DOC_FWT_FC(fwi)        (4096U << (fwi))
/** FWI of the ATS isodep_card_ats_default() builds (TB(1) FWI 4; isodep_card.h). */
#define IT_ATS_FWI             4U
/** PCB block type b8 b7, chaining b5, block number b1. Digital 2.3 Tables 74 to 77. */
#define DOC_PCB_TYPE           0xC0U
#define DOC_PCB_I              0x00U
#define DOC_PCB_CHAIN          0x10U
/** S(WTX) without DID, request and response: F2h, one INF byte. Digital 2.3 Table 77. */
#define DOC_S_WTX              0xF2U
/** WTXM, INF b6 to b1. Digital 2.3 Table 80. */
#define DOC_WTXM_MASK          0x3FU
/** NLEN: 2 bytes at offset 0 of the NDEF file; the message at offset 2. T4TOP Table 8. */
#define DOC_NLEN_LEN           2U
/** Most data bytes of one ReadBinary or UpdateBinary: a short Le or Lc (T4TOP 4.2.1), as t4t.h. */
#define DOC_PIECE_MAX          255U
/** Longest command the Type 4 layer sends: UpdateBinary, 5 + 255. T4TOP Tables 24, 25; rw.h. */
#define DOC_T4T_CMD_MAX        260U
/** NDEF file write access: FFh, no write access (read-only). T4TOP section 5.1.2.1. */
#define DOC_ACCESS_NONE        0xFFU

/** Long enough for a poll to find the card, at any tick rate. */
#define IT_FIND_TIMEOUT K_SECONDS(10)

/** Room for any message the tests read. */
#define IT_MSG_MAX 2048U

/**
 * The CC of T4TOP Appendix C (Table 29: MLe 59, MLc 52, NDEF file E104h, free
 * access) with a maximum NDEF file size of @p size bytes.
 */
struct t4t_cc_spec it_spec_b_size(uint16_t size);

/** Byte @p i of the test message number @p which. */
uint8_t it_msg(unsigned int which, size_t i);

/** Fill @p buf with @p n bytes of message @p which. */
void it_msg_fill(unsigned int which, uint8_t *buf, size_t n);

/**
 * Load the tag model from @p spec (NDEF file of the size the CC states),
 * holding @p msg of @p n bytes (NLEN 0000h for n = 0), and copy it to
 * it_pristine.
 */
void it_tag_setup(const struct t4t_cc_spec *spec, const uint8_t *msg, size_t n);

/**
 * Put the card in the field: NFCID1 it_id, SEL_RES Type 4A, the default ATS
 * (isodep_card_ats_default()), the tag model as its application. it_icfg may
 * be changed before the call (FSCI, delays, S(WTX) values); it_app's S(WTX)
 * counts after it.
 */
void it_card_add(void);

/** nfcs_start() for NFC-A; asserts 0. */
void it_start(void);

/**
 * nfcs_process() until TARGET_FOUND; asserts the target (stack.h struct
 * nfcs_target: NFC-A, ISO-DEP, the NFCID1, first byte first; rw.h: a
 * max_xfer of at least 260 bytes, or the NDEF calls would refuse it).
 */
const struct nfcs_target *it_find(void);

/** Empty the air log, the card's stats and log, and the tag model's log before a call. */
void it_air_begin(void);

/**
 * Check every air log event since it_air_begin() and the card's stats:
 * - the field stayed on; every frame is a standard frame with CRC_A (Transmit
 *   with CRC, whole bytes, no anticollision; Digital 2.3 Req 16.1.4.1);
 * - at least FDT_A,POLL,MIN from the end of one frame to the next (Table 109);
 * - every frame was answered and the reader took the answer;
 * - the card saw no Transmission Error and no Protocol Error, no block longer
 *   than its FSC (Req 14.6.2.9), no chaining block shorter than FSC (Req
 *   16.2.3.2), no DID or NAD (the reader negotiated DID 0 and sends neither,
 *   Reqs 16.1.2.11, 16.1.2.17).
 * Returns the number of frames.
 */
uint32_t it_check_air(void);

/** Frame events in the air log since it_air_begin(). */
uint32_t it_air_frames(void);

/** Logged exchange @p k of the tag model since its log was cleared; asserts it was logged. */
const struct t4t_log_entry *it_tag_entry(unsigned int k);

/**
 * Check the ReadBinary commands of a read of an @p n byte message on a tag
 * of MLe @p mle (T4TOP section 5.5.6): after the NLEN read at offset 0, the
 * reads of the NDEF file cover offsets 2 to n + 1 in ascending order, each
 * once, each of at most MIN(MLe, 255) bytes (Table 4, Tables 16 and 17),
 * and every one was answered 9000h. Returns the number of message reads.
 */
unsigned int it_check_reads(size_t n, uint16_t mle);

/**
 * Check the UpdateBinary commands of a write of @p msg (@p n bytes) on a
 * tag of MLc @p mlc (rw.h nfcs_rw_write_ndef(), T4TOP section 5.5.7): the
 * first sets NLEN to 0000h, the last sets NLEN to @p n, and those between
 * write @p msg at offsets 2 to n + 1 in ascending order, each byte once,
 * each command of at most MIN(MLc, 255) bytes (Tables 4, 24, 25); every one
 * was answered 9000h. Returns the number of UpdateBinary commands.
 */
unsigned int it_check_updates(const uint8_t *msg, size_t n, uint16_t mlc);

/**
 * Assert that the tag holds @p msg (@p n bytes) with NLEN @p n, and that
 * every other byte of its NDEF file is as in it_pristine (rw.h: the bytes
 * after the message keep their old content).
 */
void it_expect_file(const uint8_t *msg, size_t n);

/** Assert that the tag's NDEF and CC files are as in it_pristine. */
void it_expect_unchanged(void);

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

#endif /* NFC_STACK_TEST_INTEGRATION_T4T_ITEST_H_ */
