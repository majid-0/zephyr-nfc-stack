/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 3.1, 6.1, 6.3 and 6.6 to 6.10,
 *          B.2 (Table 109); NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.9.1.3 and Table 118
 *          (Type 2 waits); NFC Forum Activity 2.3 (2023-02-03) sections 7.1 and 9, Appendix C
 *          (Table 26); ST DS12484 Rev 8 Tables 38, 48 to 51; DS13541 Rev 11 Tables 38, 49 to 51
 */

/**
 * @file
 * @brief Fixture of the digital backend suites: the backend on the emulated
 *        chip, NFC-A card models in its field, and readers of the air log.
 *
 * Every test starts with the backend stopped (IDLE), no card, no injected
 * fault, an empty air log, and at least tFIELD_OFF since the field went off.
 */

#ifndef NFC_STACK_TEST_DIGITAL_COMMON_H_
#define NFC_STACK_TEST_DIGITAL_COMMON_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/drivers/emul.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include "cand_proto.h"
#include "digital_backend.h"
#include "digital_nfca.h"
#include "digital_t2t.h"
#include "nfca_card.h"
#include "nfca_card_emul.h"
#include "st25r3916_emul.h"

#include <nfc_stack/drivers/st25r3916.h>

/**
 * The backend under test: the instance digital_backend.c defines for the
 * chip node "nfc" (digital_backend.h, "Instances"; stack.h,
 * NFCS_BACKEND_DT_NAME()).
 */
#define test_be NFCS_BACKEND_DT_NAME(DT_NODELABEL(nfc))
extern const struct nfcs_backend test_be;
/** The instance for the second chip, node "nfc2", an st,st25r3916 (digital_backend.h, "Instances").
 */
#define test_be2 NFCS_BACKEND_DT_NAME(DT_NODELABEL(nfc2))
extern const struct nfcs_backend test_be2;
extern const struct device *const test_chip2;
extern const struct emul *const test_emul2;

/** The instance for the chip node "nfc_unready", whose device init never ran. */
#define test_be_unready NFCS_BACKEND_DT_NAME(DT_NODELABEL(nfc_unready))
extern const struct nfcs_backend test_be_unready;

extern const struct device *const test_chip;
extern const struct emul *const test_emul;

/** The radio of node "nfc" (rf.h), the one test_be polls over; test_rf2 that of "nfc2". */
extern const struct nfcs_rf *const test_rf;
extern const struct nfcs_rf *const test_rf2;

/**
 * The mask receive time the radio provider loads for every NFC-A frame,
 * 768/fc (TUNED ON THE BENCH in subsys/nfc_stack/rf/rf_st25r3916.c, which
 * the digital backend's frames now go through).
 */
#define TEST_MASK_RX_FC 768U

/** The provider's wait for a frame sent with NFCS_RF_NO_RX: 1/fc, its shortest. */
#define TEST_NO_RX_FC 1U

/**
 * @brief nfcs_dig_nfca_last_bit() of a frame given as the chip layer's
 *        struct st25r3916_nfca_frame (kind, flags, tx, tx_len, tx_last_bits),
 *        turned into the struct nfcs_rf_frame the radio provider is given.
 */
uint8_t test_last_bit_chip(const struct st25r3916_nfca_frame *c);

/**
 * @brief nfcs_dig_nfca_sdd_res() of an answer given as the chip layer
 *        returns it (rx, rx_len, rx_last_bits, collision, collision_bytes,
 *        collision_bits), turned into the struct nfcs_rf_frame the radio
 *        provider hands on (subsys/nfc_stack/rf/rf_st25r3916.c): the split
 *        byte's bits moved down to bit 0, the collision counted in the
 *        answer; a collision inside the bits sent is -EBADMSG there.
 */
int test_sdd_res_chip(uint8_t sdd[NFCS_DIG_NFCA_SDD_RES_LEN], uint8_t sent,
		      const struct st25r3916_nfca_frame *c, uint8_t *known);

/** Cards the tests can put in the field: one more than the device limit. */
#define TEST_CARDS 5

/** Type 2 memory of each card: 2 KiB, so that SECTOR SELECT is accepted. */
#define TEST_MEMORY_SIZE 2048

extern struct nfca_card test_cards[TEST_CARDS];
extern struct nfca_card_config test_cfgs[TEST_CARDS];
extern uint8_t test_memory[TEST_CARDS][TEST_MEMORY_SIZE];

/** Shorthands for the backend's ops. */
#define BE_API (test_be.api)

/** The poll period of the build. */
#define TEST_PERIOD_MS CONFIG_NFC_STACK_DIGITAL_POLL_PERIOD_MS

/** Long enough for any poll of up to five cards, at any tick rate. */
#define TEST_EVENT_TIMEOUT K_SECONDS(10)

/**
 * NFCID1 sizes. The SENS_RES of each, Digital 2.3 Table 10: b8 b7 the size,
 * b5 to b1 a bit frame SDD code with one bit set (b1 here).
 */
#define TEST_SENS_RES_4  0x01
#define TEST_SENS_RES_7  0x41
#define TEST_SENS_RES_10 0x81

/*
 * Numbers from the documents, written out so that a wrong constant in a
 * header fails a test.
 */
/** GT_A, Poll Mode, 5.1 ms. Activity 2.3 Appendix C, Table 26. */
#define DOC_GT_A_US           5100
/** tFIELD_OFF, Poll Mode, 5.1 ms. Activity 2.3 Appendix C, Table 26. */
#define DOC_FIELD_OFF_US      5100
/** FDT_A,POLL,MIN, Poll Mode, 6780/fc = 500 us. Digital 2.3 Table 109. */
#define DOC_FDT_POLL_US       500
/** FDT_A,PP,SLP_REQ,MIN, Poll Mode, 1.1 ms. Digital 2.3 Req 6.10.2.1, Table 109. */
#define DOC_FDT_PP_SLP_REQ_US 1100
/** One bit duration at 106 kbit/s, 128/fc. Digital 2.3 section 3.1 (bd). */
#define DOC_BD_FC             128
/**
 * FDT_A,LISTEN,MIN, n = n_A,MIN = 9: 9 bd + 20/fc after a last bit 0, + 84/fc
 * after a 1. Digital 2.3 Tables 22, 23 and 109.
 */
#define DOC_FDT_LISTEN_0      (9 * 128 + 20)
#define DOC_FDT_LISTEN_1      (9 * 128 + 84)
#define DOC_FDT_LISTEN(b)     ((b) ? DOC_FDT_LISTEN_1 : DOC_FDT_LISTEN_0)
/**
 * FDT_T2T,x,MAX and Delta T_POLL, Poll Mode, in fc: 5, 10, 1 and 20 ms.
 * Digital 1.0 Table 118: later versions of Digital Protocol moved the Type 2
 * Tag platform to the Type 2 Tag specification, whose version after 1.1 is
 * not on hand.
 */
#define DOC_T2T_READ_FC       (5 * 13560)
#define DOC_T2T_WRITE_FC      (10 * 13560)
#define DOC_T2T_SL_FC         (1 * 13560)
#define DOC_DELTA_POLL_FC     (20 * 13560)

/**
 * The wait for a READ, WRITE or SECTOR SELECT packet 1 whose FDT_T2T,x,MAX
 * is @p fdt: FDT_T2T,x,MAX + Delta T_POLL (Digital 1.0 Req 9.9.1.3, Table
 * 118), less the margin CHOSEN in digital_t2t.h (NFCS_DIG_T2T_NRT_MARGIN_FC).
 */
#define TEST_T2T_WAIT_FC(fdt) ((fdt) + DOC_DELTA_POLL_FC - NFCS_DIG_T2T_NRT_MARGIN_FC)

/**
 * The chip's delay in detecting the start of an answer, 512/fc: with
 * rx_start_emv at its reset value 0 a reception starts only once the first
 * four bits of the frame are free of errors (ST DS12484 and DS13541 Table 38,
 * ISO-A 106k), four bit durations of 128/fc (Digital 2.3 section 3.1). Its
 * No-response timer stops there, not at the answer's first edge (DS12484
 * section 4.2.7, DS13541 4.2.6).
 */
#define TEST_RX_START_DETECT_FC (4 * DOC_BD_FC)

/** The No-response timer's steps, 64/fc and 4096/fc, and its 16-bit count. DS12484 Tables 49-51. */
#define TEST_NRT_STEP_FC      64U
#define TEST_NRT_STEP_LONG_FC 4096U
#define TEST_NRT_COUNT_MAX    0xFFFFU

/**
 * @brief The No-response time the chip must be loaded with for a wait of
 *        @p wait_fc to the first edge of the answer: the wait plus
 *        TEST_RX_START_DETECT_FC, so that an answer whose first edge comes
 *        within the wait is still detected before the timer runs out,
 *        rounded up to the 64/fc step if the count fits 16 bits, else to
 *        the 4096/fc step (DS12484 Tables 49 to 51), and never above the
 *        timer's longest, 65535 x 4096/fc.
 */
uint32_t test_chip_nrt(uint64_t wait_fc);

/**
 * The latest first edge of an answer, after the chip's timers start, that
 * the chip still detects in time with the load test_chip_nrt() gives for a
 * wait of @p wait_fc: the load less TEST_RX_START_DETECT_FC.
 */
#define TEST_CHIP_LAST_EDGE_FC(wait_fc) (test_chip_nrt(wait_fc) - TEST_RX_START_DETECT_FC)

/** The least whole number of system ticks not shorter than @p fc carrier periods (fc 13.56 MHz). */
#define TEST_FC_TICKS_CEIL(fc)                                                                     \
	((uint32_t)DIV_ROUND_UP((uint64_t)(fc) * CONFIG_SYS_CLOCK_TICKS_PER_SEC, 13560000U))

/**
 * CHOSEN in digital_nfca.h, not from a document: the margin over
 * FDT_A,LISTEN,MIN in the no-response time of the NFC-A commands, 256 fc.
 */
#define TEST_NRT_MARGIN_FC 256

/**
 * @brief The last bit an air-log frame put on air before EoF (Digital 2.3
 *        Figure 8): b7 of SENS_REQ or ALL_REQ (short frames, no parity,
 *        section 6.3.2); the last data bit of a frame ending inside a byte;
 *        else the odd parity bit (Req 6.3.3.1) of the last byte, CRC_A2 for a
 *        frame the chip sent with CRC_A.
 */
uint8_t test_last_bit(const struct st25r3916_emul_air_event *ev);

/** The chip's Mask receive timer step, 64/fc (st25r3916.h; ST DS12484 Rev 8 Table 48). */
#define TEST_MASK_STEP_FC 64
/** Its range with mrt_step 0: 4 to 255 steps. ST DS12484 Rev 8 Table 48. */
#define TEST_MASK_MIN_FC  (4 * TEST_MASK_STEP_FC)
#define TEST_MASK_MAX_FC  (255 * TEST_MASK_STEP_FC)

/**
 * The poller's pause length, the ends of a range CHOSEN for the tests (27
 * to 41/fc). Not from a document on hand: Digital 2.3 section 6.1.1 leaves
 * the pause to [ANALOG].
 */
#define TEST_PAUSE_MIN_FC 27
#define TEST_PAUSE_MAX_FC 41

/**
 * Carrier periods from the end of the poller's last pause (where Digital 2.3
 * Figure 8 counts FDT_A,LISTEN) to the end of the chip's EoF (where its
 * timers start, DS12484 section 4.2.7), after a last bit @p last, for
 * @p reading 1 or 2 and pause @p p: 128 - p after a 0, 192 - p after a 1
 * (patterns Z and X, Req 6.1.1.1; reading 1 ends the EoF with its logic 0),
 * one bit duration more under reading 2 (the pattern Y that ends the EoF,
 * Req 6.3.1.2).
 */
#define TEST_EOF_OFFSET_FC(last, reading, p)                                                       \
	(((last) ? 192 : 128) - (p) + ((reading) == 2 ? 128 : 0))

/**
 * The earliest an on-time answer (FDT_A,LISTEN,MIN, Tables 22, 23) starts
 * after the chip's timers, under either reading and any pause in range:
 * reading 2, the shortest pause, 916 + 27 = 943/fc, whatever the last bit.
 */
#define TEST_ON_TIME_EARLIEST_FC (DOC_FDT_LISTEN_0 - TEST_EOF_OFFSET_FC(0, 2, TEST_PAUSE_MIN_FC))

/**
 * @brief Assert the mask receive time of an air-log frame whose last bit
 *        before EoF is @p last: TEST_MASK_RX_FC whatever the last
 *        bit (TUNED in rf_st25r3916.c; no document gives it, a KNOWN
 *        DEPARTURE from Digital 2.3 Req 6.10.1.5), and from the documents a
 *        whole number of the chip's steps, within the chip's range, and
 *        before the start of an on-time answer under both readings
 *        (TEST_ON_TIME_EARLIEST_FC).
 */
void test_expect_mask(const struct st25r3916_emul_air_event *ev, uint8_t last);

/**
 * @brief Assert the timers of an NFC-A command frame: the no-response time
 *        FDT_A,LISTEN,MIN of its last bit plus the chosen margin, as the chip
 *        is loaded with it (test_chip_nrt()); the mask as test_expect_mask().
 */
void test_expect_nfca_timers(const struct st25r3916_emul_air_event *ev);

/**
 * @brief Put card @p i in the field with this NFCID1 and SEL_RES.
 *
 * SENS_RES from the size; memory test_memory[i], filled with a pattern of
 * the card's own.
 */
void test_card_add(size_t i, const uint8_t *nfcid1, uint8_t len, uint8_t sel_res);

/** @brief Put card @p i in the field with a random single-size NFCID1. */
void test_card_add_random(size_t i, uint32_t seed);

/** @brief Arm a one-shot fault on card @p i. */
void test_card_fault(size_t i, const struct nfca_card_fault *fault);

/** @brief Card @p i enters or leaves the field. */
void test_card_present(size_t i, bool present);

/** @brief Start discovery for NFC-A; asserts 0. */
void test_start(void);

/** @brief wait_event() that must return @p expect; returns the event. */
struct nfcs_backend_event test_wait(k_timeout_t timeout, int expect);

/**
 * @brief Wait for ACTIVATED and check the target: NFC-A, Type 2, max_xfer,
 *        and the NFCID1 of @p nfcid1.
 */
void test_expect_activated(const struct nfcs_backend_event *evt, const uint8_t *nfcid1,
			   uint8_t len);

/** @brief One READ through exchange(); returns its code, the 16 bytes in @p out. */
int test_read(uint8_t block, uint8_t *out, k_timeout_t timeout);

/** @brief Stop the backend; asserts 0. */
void test_stop(void);

/** The kind of command an air log frame carries, from its bytes. */
enum test_cmd {
	TEST_CMD_SENS_REQ,
	TEST_CMD_ALL_REQ,
	TEST_CMD_SDD_REQ,
	TEST_CMD_SEL_REQ,
	TEST_CMD_SLP_REQ,
	TEST_CMD_OTHER,
};

enum test_cmd test_cmd_of(const struct st25r3916_emul_air_event *ev);

/** Number of air log events. */
uint32_t test_air_count(void);

/** Air log event @p i; asserts it exists. */
struct st25r3916_emul_air_event test_air(uint32_t i);

/** Number of frames of kind @p cmd in air log events @p from to the end. */
uint32_t test_air_frames(uint32_t from, enum test_cmd cmd);

/** Number of air log events of @p kind from @p from to the end. */
uint32_t test_air_events(uint32_t from, uint8_t kind);

/**
 * @brief Check the timing of every event from @p from on: GT_A from field-on
 *        to the first frame, FDT_A,POLL,MIN from the end of a frame to the next,
 *        FDT_A,PP,SLP_REQ,MIN from the end of a SLP_REQ to the next frame,
 *        tFIELD_OFF from field-off to field-on.
 */
void test_check_timing(uint32_t from);

/**
 * @brief Assert that each SLP_REQ from air log event @p from on that a frame
 *        follows with the field on is followed by it no earlier than
 *        FDT_A,PP,SLP_REQ,MIN (Digital 2.3 Req 6.10.2.1, Table 109).
 *
 * The SLP_REQ gets no answer, so its frame ends in the air log (end_us) when
 * the chip's no-response time runs out, at or after the end of the poll
 * frame on air: the gap measured is never longer than the one the
 * requirement counts.
 *
 * @return The number of such SLP_REQ, each followed by a frame.
 */
uint32_t test_check_slp_req_gaps(uint32_t from);

/**
 * @brief Assert the kinds of the frames from air log event @p from on, in
 *        order, field events left out: exactly the @p n of @p seq.
 */
void test_expect_frames(uint32_t from, const enum test_cmd *seq, size_t n);

/** @brief Whether the emulated chip is in Power-down (en clear in Operation control). */
bool test_chip_power_down(void);

/**
 * @brief Assert the state between polls and after stop(): field off, no
 *        runtime PM reference, and with runtime PM the chip in Power-down,
 *        without it in Ready mode. digital_backend.h, "Power".
 */
void test_expect_idle_power(void);

/** Microseconds of uptime, from the cycle counter like the air log. */
int64_t test_now_us(void);

/** One system tick in microseconds, rounded up. */
int64_t test_tick_us(void);

/**
 * @brief Sleep until no earlier poll can delay the next one: the poll period
 *        and tFIELD_OFF since any poll or field-off.
 */
void test_settle(void);

/**
 * @brief The backend's data. Its fields are documented in digital_backend.h
 *        (count, index, state, pm_held, slept_count, slept); tests read them
 *        where no op shows what the header promises about them.
 */
struct nfcs_digital_data *test_data(void);

/**
 * @brief Busy-wait until late in the current system tick, so that a time
 *        taken next lies just before a tick boundary: a wait computed in
 *        whole ticks from it, without the extra tick, ends early.
 */
void test_late_in_tick(void);

/**
 * @brief The chip as the functions of digital_nfca.h, activity_nfca.h and
 *        digital_t2t.h need it: resumed (a runtime PM reference), set up,
 *        field on, GT_A kept. The backend must be IDLE.
 */
void test_chip_up(void);

/** @brief Undo test_chip_up(): field off, the reference given back. Safe to repeat. */
void test_chip_down(void);

/** Suite predicates: the poll period of the build is the default one, or a short one. */
bool test_period_normal(const void *state);
bool test_period_short(const void *state);

/** Suite hooks. test_before() skips the test when the poll period is not the default one. */
void test_before(void *fixture);
void test_before_any(void *fixture);
/**
 * Whether the backend waits in low-power card detection between polls in this
 * build: CONFIG_NFC_STACK_POLL_LPCD and a chip layer with Wake-up mode. Every
 * hook but test_before_lpcd() skips the test then (the radio is held between
 * polls, which the other suites do not expect); test_before_lpcd() skips it
 * when not.
 */
bool test_lpcd_active(void);
void test_before_lpcd(void *fixture);
void test_after(void *fixture);

/** Asserts that the emulated chip counted no violation since the test started. */
void test_check_violations(void);

/** A ztest case that ends by checking the emulator's violation count. */
#define DTEST(suite, name)                                                                         \
	static void name##_body(void);                                                             \
	ZTEST(suite, name)                                                                         \
	{                                                                                          \
		name##_body();                                                                     \
		test_check_violations();                                                           \
	}                                                                                          \
	static void name##_body(void)

/*
 * Suites are registered with ZTEST_SUITE() written out at the start of a
 * line: Twister finds suite names by scanning the sources for that, and a
 * suite hidden behind a macro makes it report "Testsuite mismatch".
 */

#endif /* NFC_STACK_TEST_DIGITAL_COMMON_H_ */
