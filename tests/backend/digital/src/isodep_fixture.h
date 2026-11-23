/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3, 6.10, 14.6, 14.8, 16.1,
 *          16.2 and B.7, B.9 (Figure 8; Tables 20, 22, 23, 54 to 56, 60, 75 to 77, 114, 116)
 */

/**
 * @file
 * @brief Fixture of the ISO-DEP suites: Type 4A card models
 *        (isodep_card_emul.h) on the emulated antenna, the numbers of the
 *        documents written out, and readers of the cards' logs and the air log.
 *
 * Built in every scenario; the suites that call digital_isodep.h are built
 * only with CONFIG_NFC_STACK_DIGITAL_ISODEP.
 */

#ifndef NFC_STACK_TEST_DIGITAL_ISODEP_FIXTURE_H_
#define NFC_STACK_TEST_DIGITAL_ISODEP_FIXTURE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common.h"
#include "isodep_card.h"
#include "isodep_card_emul.h"

/** Type 4A cards the tests can put in the field. */
#define ISO_CARDS 2

extern struct isodep_emul_card iso_cards[ISO_CARDS];
extern struct nfca_card_config iso_ncfg[ISO_CARDS];
extern struct isodep_card_config iso_cfg[ISO_CARDS];

/** SEL_RES of a Type 4A device and of an NFC-DEP and Type 4A device. Digital 2.3 Table 20. */
#define DOC_SEL_RES_T4A     0x20U
#define DOC_SEL_RES_T4A_DEP 0x60U

/*
 * Numbers of the documents, written out so that a wrong constant in the
 * header fails a test. Digital 2.3 Tables 114 and 116, Poll Mode column, and
 * sections 14.8.1, 14.8.2, 16.2.2.
 */
/** FWT = 4096 x 2^FWI fc, FWI 0 to 14. Section 14.8.1. */
#define DOC_FWT_FC(fwi)       (4096U << (fwi))
/** SFGT + Delta SFGT_T4AT = (4096 + 384) x 2^SFGI fc. Section 14.8.2, Req 14.8.2.1. */
#define DOC_SFGT_FC(sfgi)     ((4096U + 384U) << (sfgi))
/** Delta FWT_T4AT, 49152 fc; Delta T_T4AT,POLL, 16.4 ms = 222384 fc. Table 114. */
#define DOC_DFWT_FC           49152U
#define DOC_DTPOLL_FC         (164U * 13560U / 10U)
/** FWT_T4AT,ACTIVATION and FWT_ISODEP,DEACTIVATION, Poll Mode, 71680 fc. Tables 114 and 116. */
#define DOC_FWT_ACT_FC        71680U
#define DOC_FWT_DEACT_FC      71680U
/** The same two, Listen Mode: the card's limit, 65536 fc. Tables 114 and 116. */
#define DOC_FWT_ACT_LISTEN_FC 65536U
/** FWI_T4AT,MAX, Poll Mode: 14. Table 114. */
#define DOC_FWI_MAX           14U
/**
 * FSD and FSC by code, Tables 56 and 60: 0h to Ch; Dh to Fh are RFU, here 0
 * (a reader reads them as Ch, Req 14.6.2.14).
 */
extern const uint16_t doc_frame_size[16];
/** tISODEP,RETRANSMISSION, its maximum 4096 x 2^12 fc. Table 116. */
#define DOC_TRETRANS_MAX_FC (4096U << 12)

/** CHOSEN in digital_isodep.h: margin inside Delta T_T4AT,POLL, 13560 fc. */
#define TEST_ISO_MARGIN_FC        13560U
/** CHOSEN in digital_isodep.h: the reader holds FSC to 256 (NFCS_DIG_ISODEP_FSCI_MAX). */
#define TEST_ISO_FSC_CAP          256U
/** The protocol wait after a block for an FWT (or FWT_TEMP), as digital_isodep.h computes it. */
#define TEST_ISO_WAIT_FC(fwt)     ((uint32_t)(fwt) + DOC_DFWT_FC + DOC_DTPOLL_FC - TEST_ISO_MARGIN_FC)
/**
 * After RATS: FWT_T4AT,ACTIVATION + Delta FWT_T4AT + Delta T_T4AT,POLL -
 * margin = 71680 + 49152 + 222384 - 13560 = 329656 fc (Req 14.8.1.1).
 */
#define TEST_ISO_RATS_WAIT_FC     (DOC_FWT_ACT_FC + DOC_DFWT_FC + DOC_DTPOLL_FC - TEST_ISO_MARGIN_FC)
/**
 * After S(DESELECT): FWT_ISODEP,DEACTIVATION = 71680 fc, no margin. The
 * reader waits at least that long (Req 16.2.7.3) and has a Timeout Error
 * when no response came within it (Req 16.2.7.7): the two points are one.
 */
#define TEST_ISO_DESELECT_WAIT_FC DOC_FWT_DEACT_FC

/**
 * @brief FSC the reader uses for an FSCI: Table 60, RFU Dh to Fh read as Ch
 *        (Req 14.6.2.14), then held to TEST_ISO_FSC_CAP (CHOSEN).
 */
uint16_t iso_reader_fsc(uint8_t fsci);

/** The default answer: echo of the command. */
#define ISO_APP_ECHO SIZE_MAX

/** What the test application of each card answers. */
struct iso_app {
	/** Bytes of the answer; ISO_APP_ECHO for an echo. */
	size_t len;
	/** Commands it saw. */
	uint32_t calls;
	/** The last command. */
	uint8_t cmd[ISODEP_CARD_MSG_MAX];
	size_t cmd_len;
};

extern struct iso_app iso_apps[ISO_CARDS];

/** @brief Byte @p i of an answer of the test application: a pattern of the card. */
uint8_t iso_pattern(size_t card, size_t i);

/**
 * @brief Put Type 4A card @p i in the field: this NFCID1 and SEL_RES, the
 *        default ATS (isodep_card_ats_default()), the test application with
 *        an echo. The configs stay changeable until the first frame.
 */
void iso_card_add(size_t i, const uint8_t *nfcid1, uint8_t len, uint8_t sel_res);

/** @brief The same with a random single-size NFCID1. */
void iso_card_add_random(size_t i, uint32_t seed);

/** @brief Arm a fault on card @p i (slot 0, slot 1 cleared), and a second one (slot 1). */
void iso_fault(size_t i, const struct isodep_card_fault *fault);
void iso_fault2(size_t i, const struct isodep_card_fault *fault);

/** @brief Card @p i enters or leaves the field. */
void iso_present(size_t i, bool present);

/** @brief Clear card @p i's stats and log. */
void iso_clear(size_t i);

/** @brief Card @p i's ISO-DEP stats. */
const struct isodep_card_stats *iso_stats(size_t i);

/** @brief Frames in card @p i's log since the last clear. */
uint32_t iso_log_count(size_t i);

/** @brief Entry @p k of card @p i's log, 0 the oldest kept; asserts it exists. */
const struct isodep_card_log_entry *iso_log_at(size_t i, uint32_t k);

/** One frame expected in a card's log: who sent it and its bytes without CRC_A. */
struct iso_frame {
	/** The card sent it; false for the reader. */
	bool card;
	uint8_t len;
	uint8_t bytes[16];
};

/** A reader frame and a card frame, for iso_expect_log(). */
#define ISO_R(...)                                                                                 \
	{                                                                                          \
		.card = false, .len = sizeof((const uint8_t[]){__VA_ARGS__}), .bytes = {           \
			__VA_ARGS__                                                                \
		}                                                                                  \
	}
#define ISO_C(...)                                                                                 \
	{                                                                                          \
		.card = true, .len = sizeof((const uint8_t[]){__VA_ARGS__}), .bytes = {            \
			__VA_ARGS__                                                                \
		}                                                                                  \
	}

/**
 * @brief Assert that card @p i's log from entry @p from on is exactly these
 *        frames, each with a right CRC_A after the bytes given.
 */
void iso_expect_log(size_t i, uint32_t from, const struct iso_frame *frames, size_t n);

/**
 * @brief Assert that the session of the active target has ended
 *        (digital_isodep.h, Session): an exchange returns -EPROTO
 *        at once and puts nothing on air, twice, a one-byte and a chained
 *        command; card @p i receives nothing.
 */
void iso_expect_dead(size_t i);

/**
 * @brief S(DESELECT) frames (C2h, Digital 2.3 Table 77) in the air log from
 *        index @p from on.
 */
uint32_t iso_deselects_on_air(uint32_t from);

/** @brief Wait for ACTIVATED and check an ISO-DEP target with this NFCID1. */
void iso_expect_activated(const struct nfcs_backend_event *evt, const uint8_t *nfcid1, uint8_t len);

/** @brief Start discovery and wait for card 0's activation. */
void iso_activate_be(const uint8_t *nfcid1, uint8_t len);

/** @brief One exchange through the backend; @p rx_len gets rx_len on 0. */
int iso_xchg(const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_cap, size_t *rx_len,
	     k_timeout_t timeout);

/**
 * @brief RATS frames (E0h 80h with CRC_A, Digital 2.3 Tables 54, 55) in the
 *        air log from index @p from on; with @p nre only those that got no
 *        answer.
 */
uint32_t iso_rats_on_air(uint32_t from, bool nre);

/**
 * @brief The first candidate (index into the backend's devs, which keeps the
 *        candidates first: digital_backend.h) whose SEL_RES is ISO-DEP
 *        (@p isodep) or Type 2; asserts there is one.
 */
uint8_t iso_candidate(bool isodep);

/** The no-response time the chip is set to for a wait, as test_chip_nrt(). */
uint32_t iso_chip_nrt(uint32_t fc);

/** @brief Index of the @p k-th frame event at or after air log index @p from; asserts it exists. */
uint32_t iso_air_frame(uint32_t from, uint32_t k);

/** @brief Frame events at or after air log index @p from. */
uint32_t iso_air_frames(uint32_t from);

/**
 * @brief The last bit before EoF of a frame sent with CRC_A, from its bytes:
 *        the odd parity bit of CRC_A2 (Digital 2.3 Req 6.3.3.1, Figure 8).
 */
uint8_t iso_last_bit(const uint8_t *payload, size_t len);

/** @brief Assert the mask time of a frame by its last bit, as test_expect_mask(). */
void iso_expect_mask(const struct st25r3916_emul_air_event *ev, uint8_t last_bit);

/** Microseconds of @p fc carrier periods, rounded down / up. */
int64_t iso_fc_us_floor(uint64_t fc);
int64_t iso_fc_us_ceil(uint64_t fc);

/** Air time of a standard frame of @p bytes bytes (9 bit periods each), in fc. */
#define ISO_AIR_FC(bytes) ((uint64_t)(bytes) * 9U * 128U)

/**
 * Suite hooks: test_before() (skips in a short poll period) or
 * test_before_any(), and the ISO-DEP cards cleared; test_after().
 */
void iso_before(void *fixture);
void iso_before_any(void *fixture);
void iso_after(void *fixture);

#endif /* NFC_STACK_TEST_DIGITAL_ISODEP_FIXTURE_H_ */
