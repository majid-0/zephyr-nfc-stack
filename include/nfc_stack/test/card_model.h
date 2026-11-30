/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3 to 6.10 (NFC-A listen
 *          side: Tables 6 to 22), 14.6 (RATS and ATS: Tables 54 to 63) and 16 (ISO-DEP blocks:
 *          Tables 74 to 77); NFC Forum Activity 2.3 (2023-02-03) section 6 (listen states);
 *          ISO/IEC 14443-3:2018 Annex B (CRC_A); ISO/IEC 14443-4:2018 section 7.6.4 and 7.6.5
 *          (Rules C to E, 9 to 13); NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections
 *          5.1 to 5.4; NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4 and 5;
 *          ISO/IEC 7816-4:2020 section 5.6 (status bytes); NFC Forum Digital Protocol 2.3
 *          sections 7.6 to 7.8 (ALLB_REQ, SENSB_REQ, SLOT_MARKER, SLPB_REQ: Tables 25 to 28,
 *          37 to 40), 9.5 and 9.6 (NFC-V identifiers, INVENTORY_REQ: Tables 50 to 52) and 15.6
 *          (ATTRIB: Tables 65 to 73); NFC Forum Activity 2.3 sections 6.11 to 6.14 (NFC-B
 *          listen states); ISO/IEC 15693-3:2019 clause 8 (anticollision, slots); NFC Forum
 *          Digital Protocol 2.3 sections 8.4, 8.6 and 8.7.1 and Appendix B.4 (NFC-F: LEN,
 *          SENSF_REQ and SENSF_RES, Tables 42 to 46, time slots); NFC Forum Activity 2.3
 *          sections 6.2, 6.15 and 6.18 (NFC-F listen states); NFC Forum NCI 2.0 section
 *          8.2.2.2, Tables 70, 72 and 74 (what a controller reports of NFC-B, NFC-F, NFC-V)
 */

/**
 * @file
 * @brief Test support: a card on the antenna of an emulated reader chip.
 *
 * For an application's tests. A card model is one card, of NFC-A, NFC-B,
 * NFC-F or NFC-V (Technologies below), that the emulated chips present to
 * their reader: the emulated ST25R3916 (its SPI
 * emulator) and the emulated PN7160 (its generic NCI controller). One model
 * serves every chip: the application writes its card once and runs the same
 * test on each reader the image has.
 *
 * What a card is. An NFC-A card: its NFC-A identity (struct
 * nfcs_card_model_a) and one of three kinds (the other technologies below):
 * - NFCS_CARD_MODEL_T2T: a Type 2 tag memory image the model answers from
 *   itself (READ, WRITE; SECTOR SELECT is refused).
 * - NFCS_CARD_MODEL_FRAME: every frame after selection goes to the
 *   application's frame function (CRC_A checked and removed; the answer may
 *   be whole bytes, to which CRC_A is added, or 1 to 7 bits). For a card
 *   family the application emulates at frame level. Its SEL_RES must not
 *   say ISO-DEP (b6 clear, Digital 2.3 Table 20).
 * - NFCS_CARD_MODEL_APDU: an ISO-DEP card (Type 4A). The model answers RATS
 *   and runs the ISO-DEP blocks itself; every command APDU goes to the
 *   application's APDU function. nfcs_card_model_t4t_apdu() is a ready-made
 *   one: a Type 4 tag with one NDEF file. Its SEL_RES must say ISO-DEP (b6
 *   set).
 * Card-family logic stays in the application: the model knows only the
 * detection and selection of the four technologies, Type 2 memory, ISO-DEP
 * and the NDEF Tag Application.
 *
 * Which cards are on the antenna. The reader is named by its device
 * (DEVICE_DT_GET() of the chip node). nfcs_card_model_place() puts one card in
 * its field in place of the cards there; NULL, or nfcs_card_model_remove(),
 * leaves the field empty. nfcs_card_model_add() puts a card beside the ones
 * already there, and nfcs_card_model_remove_card() takes one card away: a
 * test places several cards on one antenna and the reader lists them all in
 * its discovery (the several-targets path of nfcs_targets() and
 * nfcs_select()). At most CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS cards are on
 * an antenna; nfcs_card_model_cards() lists them in the order they came, the
 * oldest first, and nfcs_card_model_on() is the first of them. A card is on
 * one antenna at a time. Placing, adding and removing work at run time, also
 * while the reader polls: a card enters or leaves at once. A card that
 * enters or leaves does not change the state of the others, but on the
 * emulated ST25R3916 the other NFC-B and NFC-V cards power up again. Cards of
 * different technologies may share an antenna; a poll sees the cards of the
 * technologies it polls.
 *
 * Where the chip runs the protocol. The emulated ST25R3916 hands the model
 * every frame as it goes on air: the model does SENS_REQ, ALL_REQ,
 * collision resolution, selection, SLP_REQ, CRC_A, the Type 2 commands, RATS
 * and the ISO-DEP blocks. The emulated NCI controller does collision
 * resolution, selection and, on its ISO-DEP RF Interface, the ISO-DEP blocks
 * itself (NCI 2.0 sections 7 and 8.3), from the identity and ATS the model
 * gives it; the model sees Type 2 frames or whole APDUs. The application's
 * functions see the same commands on both.
 *
 * Technologies. NFC-A, NFC-B, NFC-F and NFC-V. An NFC-B card
 * (struct nfcs_card_model_b) answers ALLB_REQ, SENSB_REQ and SLOT_MARKER with
 * its SENSB_RES, SLPB_REQ with SLPB_RES, and is of one of two kinds: an
 * ISO-DEP card (NFCS_CARD_MODEL_APDU), a Type 4B Tag Platform device that
 * answers ATTRIB itself and runs the ISO-DEP blocks, every command APDU going
 * to the application's APDU function; or a card without ISO-DEP
 * (NFCS_CARD_MODEL_FRAME), whose frames, once it is selected by its SENSB_RES,
 * go to the application's frame function as they are. An NFC-V card
 * (struct nfcs_card_model_v) answers INVENTORY_REQ in 1 slot and 16 slot mode
 * itself, and every other command addressed to it, or not addressed, goes to
 * the application's frame function (NFCS_CARD_MODEL_FRAME). An NFC-F card
 * (struct nfcs_card_model_f, the fields of struct nfcs_listen_f of rf.h and a
 * time slot) answers SENSF_REQ itself in any state of the field, from its
 * identity, and every other frame goes to the application's frame function
 * (NFCS_CARD_MODEL_FRAME), LEN first, its answer LEN first too (Digital 2.3
 * section 8.4). For all three, the frames are without their CRC, which the
 * chip adds and checks, and an answer is whole bytes. Both emulated chips
 * present cards of all four technologies: the emulated ST25R3916 NFC-A,
 * NFC-B, NFC-F and NFC-V cards, and the emulated NCI controller of the
 * PN7160 NFC-A, NFC-B, NFC-F and NFC-V cards. On the controller it is the
 * controller that answers SENSB_REQ and ATTRIB, SENSF_REQ and INVENTORY_REQ,
 * from what nfcs_card_model_poll_res() gives of the card (NCI 2.0 Tables 70,
 * 72 and 74), and runs ISO-DEP on NFC-B; the model sees each later frame, or
 * each APDU of an NFC-B ISO-DEP card, and an RF_T3T_POLLING_CMD of the host
 * reaches the card as a SENSF_REQ (section 8.2.2.2).
 *
 * Interpretations, where the documents leave a choice (chosen):
 * - The card answers SENS_REQ in any state but SLEEP_A and ALL_REQ in any
 *   state, and goes to READY_A: a reader that wakes a card it already holds
 *   gets it back at once, where Activity 2.3 Req 6.6.1.5 makes it OTHER.
 * - Collision resolution takes SDD_REQ with any NVB from 20h to 67h (Digital
 *   2.3 Table 12) so that a reader can resolve several cards on one antenna: a
 *   card whose NFCID1 CLn begins with the bits the reader sent answers with
 *   the rest of CLn and BCC, from the bit after the reader's last one; a card
 *   that differs says nothing and stays in READY_A. NVB 20h gets the whole
 *   of CLn and BCC, as it does for one card. A SEL_REQ for another NFCID1 is
 *   ignored; the card stays in READY_A. A frame whose NVB does not say its
 *   length is ignored.
 * - A frame with a wrong CRC_A where one is due, or of other than whole
 *   bytes after selection, is ignored and the card keeps its state.
 * - Type 2 memory: READ BNo returns 16 bytes from block BNo, rolling over to
 *   block 0 past the end of the image (Type 2 Tag Operation 1.1 section
 *   5.1); a BNo past the end is NACK. WRITE of block 0 or 1, of a block past
 *   the end, or of any block of a read-only image is NACK; block 2 keeps
 *   bytes 0 and 1 and ORs bytes 2 and 3 (lock bits); block 3 (the CC) is
 *   ORed; other blocks are written as they are. Lock bits are not enforced.
 *   SECTOR SELECT is NACK. ACK is Ah and NACK 0h (Digital 1.0 Tables 53 and
 *   55). After a NACK or an unknown command the card goes to IDLE, or SLEEP
 *   when woken from it (Digital 2.3 Req 12.6.1.2, NOTE).
 * - ATS: TL T0 TA(1) TB(1) TC(1) and the historical bytes; TA(1) 00h (106
 *   kbit/s only), TB(1) FWI and SFGI 0, TC(1) 00h (no DID, no NAD). A block
 *   that carries a DID anyway is answered with the same DID. PPS is
 *   answered with its PPSS. S(WTX) is never sent.
 * - NFC-F: a SENSF_REQ is answered when its SC is FFFFh or the card's own
 *   (Digital 2.3 Req 8.6.1.6; a byte FFh of another SC is not a wildcard);
 *   with RC 01h the RD is the system code (Req 8.6.2.17), with RC 02h or an
 *   RFU value there is none (Req 8.6.2.19 leaves it to the card; an RFU RC
 *   is 00h, Req 8.6.1.9). An RFU TSN is masked with 0Fh (Req 8.6.1.14). A
 *   frame whose LEN is not its length is ignored (Req 8.4.1.2). Every other
 *   frame goes to the function in IDLE, READY_F and CARD_EMULATOR_3 alike
 *   (Activity 2.3 Reqs 6.2.1.11, 6.15.1.2, 6.18.1.1), and the first one
 *   after a field-on or a fall back to IDLE counts as the selection.
 *   NFCS_CARD_MODEL_GO_SLEEP is taken as GO_IDLE: the model has no SLEEP_AF.
 *
 * Context. The model's functions, and the application's functions it
 * calls, run inside the emulator, with its spin lock held, in the thread
 * that drives the chip: they must not block, sleep, call the stack, or call
 * this header (but nfcs_card_model_t4t_apdu()). The calls of this header run
 * in any thread.
 *
 * Needs CONFIG_NFC_STACK_TEST_CARD_MODEL, which needs an emulated chip.
 *
 * Usage, a Type 2 tag on the emulated reader of node @c nfc:
 *
 * @code{.c}
 * static const struct nfcs_card_model_a id = {
 *         .sens_res = {0x44, 0x00},
 *         .sel_res = 0x00,
 *         .nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
 *         .nfcid1_len = 7,
 * };
 * static uint8_t mem[64] = {[12] = 0xE1, 0x10, 0x06, 0x00, [16] = 0x03, 0x00, 0xFE};
 * static struct nfcs_card_model card;
 *
 * (void)nfcs_card_model_init_t2t(&card, &id, mem, sizeof(mem), false);
 * (void)nfcs_card_model_place(DEVICE_DT_GET(DT_NODELABEL(nfc)), &card);
 * // ... nfcs_start(), nfcs_process(): the reader finds the tag ...
 * (void)nfcs_card_model_remove(DEVICE_DT_GET(DT_NODELABEL(nfc)));
 * @endcode
 */

#ifndef NFC_STACK_TEST_CARD_MODEL_H_
#define NFC_STACK_TEST_CARD_MODEL_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/spinlock.h>

#ifdef __cplusplus
extern "C" {
#endif

struct device;

/** Longest NFCID1: 10 bytes. Digital 2.3 Table 17. */
#define NFCS_CARD_MODEL_NFCID1_MAX 10U
/** Most historical bytes of an ATS. Digital 2.3 section 14.6.2. */
#define NFCS_CARD_MODEL_HIST_MAX   15U
/** Longest ATS: TL, T0, TA(1), TB(1), TC(1) and the historical bytes. */
#define NFCS_CARD_MODEL_ATS_MAX    (5U + NFCS_CARD_MODEL_HIST_MAX)

/** Technologies; which reader presents which, the file comment. */
enum nfcs_card_model_tech {
	NFCS_CARD_MODEL_TECH_A,
	NFCS_CARD_MODEL_TECH_B,
	NFCS_CARD_MODEL_TECH_F,
	NFCS_CARD_MODEL_TECH_V,
};

/** What answers the reader once the card is selected. */
enum nfcs_card_model_kind {
	/** A Type 2 tag memory image. */
	NFCS_CARD_MODEL_T2T,
	/** The application's frame function. */
	NFCS_CARD_MODEL_FRAME,
	/** ISO-DEP by the model, each command APDU to the application's APDU function. */
	NFCS_CARD_MODEL_APDU,
};

/** What an application function tells the model to do. */
enum nfcs_card_model_action {
	/** Send the answer written; stay selected. */
	NFCS_CARD_MODEL_SEND,
	/** Send nothing; stay selected. */
	NFCS_CARD_MODEL_SILENT,
	/** Send nothing; go to IDLE (SLEEP when woken from it). Frame function only. */
	NFCS_CARD_MODEL_GO_IDLE,
	/** Send nothing; go to SLEEP. Frame function only. */
	NFCS_CARD_MODEL_GO_SLEEP,
	/**
	 * Send the answer written, then go to IDLE (SLEEP when woken from it), as
	 * a Type 2 tag does after a NACK (Digital 2.3 Req 12.6.1.2, NOTE). Frame
	 * function only.
	 */
	NFCS_CARD_MODEL_SEND_GO_IDLE,
};

/**
 * @brief An NFC-B identity. NFC Forum Digital Protocol 2.3 section 7.6.2,
 *        Tables 28 to 36.
 */
struct nfcs_card_model_b {
	/** NFCID0 (PUPI). */
	uint8_t nfcid0[4];
	/** Application Data of the SENSB_RES. */
	uint8_t app[4];
	/** AFI of the card; a request with AFI 00h or this one is answered. */
	uint8_t afi;
	/**
	 * The slot the card takes, 1 to 16, instead of a random one: of N slots
	 * it answers in slot ((slot - 1) mod N) + 1.
	 */
	uint8_t slot;
	/** FSCI of the Protocol Info, 0 to 8; 0 is taken as 8 (Table 32). */
	uint8_t fsci;
	/** FWI of the Protocol Info, 0 to 14 (Table 35). */
	uint8_t fwi;
};

/**
 * @brief An NFC-V identity. NFC Forum Digital Protocol 2.3 section 9.5.2,
 *        Tables 50 to 52.
 */
struct nfcs_card_model_v {
	/** UID, least significant byte first as INVENTORY_RES carries it; byte 8 is E0h. */
	uint8_t uid[8];
	/** DSFID. */
	uint8_t dsfid;
};

/**
 * @brief An NFC-F identity, as struct nfcs_listen_f (rf.h) has it. NFC Forum
 *        Digital Protocol 2.3 section 8.6.2, Tables 45 and 46.
 */
struct nfcs_card_model_f {
	/** System Code, most significant byte first; also the RD of a SENSF_RES to RC 01h. */
	uint8_t system_code[2];
	/** NFCID2, bytes 2 to 9 of SENSF_RES. */
	uint8_t nfcid2[8];
	/** Bytes 10 to 17 of SENSF_RES: PAD0, PAD1, MRTI_check, MRTI_update, PAD2. */
	uint8_t pad[8];
	/**
	 * The time slot the card takes, 0 to 15, instead of a random one: of N
	 * slots it answers in slot (slot mod N). Digital 2.3 Table 44.
	 */
	uint8_t slot;
};

/** What happened to a card, for its event function. */
enum nfcs_card_model_event {
	/** The field came on, or the card was placed in a field that is on: it powers up. */
	NFCS_CARD_MODEL_EV_FIELD_ON,
	/** The field went off, or the card was taken out. */
	NFCS_CARD_MODEL_EV_FIELD_OFF,
	/** Selected (T2T, FRAME), or ISO-DEP active after RATS (APDU): commands follow. */
	NFCS_CARD_MODEL_EV_ACTIVATED,
	/** No longer selected: SLP_REQ, S(DESELECT), an error, or a deactivation. */
	NFCS_CARD_MODEL_EV_DEACTIVATED,
};

/** A fault the card plays on its next commands (nfcs_card_model_fault()). */
enum nfcs_card_model_fault_kind {
	NFCS_CARD_MODEL_FAULT_NONE,
	/** No answer at all, also to the reader's retries of that command. */
	NFCS_CARD_MODEL_FAULT_SILENT,
	/**
	 * The answer is damaged on air: CRC_A wrong (an answer of 1 to 7 bits
	 * inverted). On a controller: RF_FRAME_CORRUPTED on the Frame RF
	 * Interface, RF_TRANSMISSION_EXCEPTION on the ISO-DEP RF Interface. A
	 * reader's ISO-DEP retry gets the answer undamaged.
	 */
	NFCS_CARD_MODEL_FAULT_CORRUPT,
};

/**
 * @brief The application's frame function (NFCS_CARD_MODEL_FRAME).
 *
 * Called once per frame of whole bytes after selection, SLP_REQ excepted. For
 * an NFC-B, NFC-F or NFC-V card the frame is without its CRC_B, CRC_F or CRC_V
 * and the answer is whole bytes (the chip adds the CRC; a short answer is
 * dropped); on NFC-F both are LEN first.
 *
 * @param user     The pointer given to nfcs_card_model_init_frame().
 * @param cmd      The frame, CRC_A checked and removed; at least 1 byte.
 * @param cmd_len  Bytes at @p cmd.
 * @param rsp      Where to write the answer.
 * @param rsp_cap  Bytes at @p rsp: CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX.
 * @param rsp_bits Out, with NFCS_CARD_MODEL_SEND: a multiple of 8 for whole
 *                 bytes, sent with CRC_A added; 1 to 7 for a short answer
 *                 without CRC_A, bit 0 of rsp[0] first (a 4-bit ACK or
 *                 NACK). Any other count sends nothing.
 *
 * @return What to do; a value outside the enum is NFCS_CARD_MODEL_SILENT.
 */
typedef enum nfcs_card_model_action (*nfcs_card_model_frame_fn)(void *user, const uint8_t *cmd,
								size_t cmd_len, uint8_t *rsp,
								size_t rsp_cap, size_t *rsp_bits);

/**
 * @brief The application's APDU function (NFCS_CARD_MODEL_APDU).
 *
 * Called once per command APDU, all its chained blocks joined.
 *
 * @param user    The pointer given to nfcs_card_model_init_apdu().
 * @param cmd     The command APDU; at least 1 byte.
 * @param cmd_len Bytes at @p cmd.
 * @param rsp     Where to write the response APDU, status word included.
 * @param rsp_cap Bytes at @p rsp, at least
 *                CONFIG_NFC_STACK_TEST_CARD_MODEL_APDU_MAX.
 * @param rsp_len Out, with NFCS_CARD_MODEL_SEND: bytes at @p rsp, at most
 *                @p rsp_cap (0 is an empty I-block).
 *
 * @return NFCS_CARD_MODEL_SEND or NFCS_CARD_MODEL_SILENT (no answer: the
 *         reader times out); any other value is SILENT.
 */
typedef enum nfcs_card_model_action (*nfcs_card_model_apdu_fn)(void *user, const uint8_t *cmd,
							       size_t cmd_len, uint8_t *rsp,
							       size_t rsp_cap, size_t *rsp_len);

/** An optional event function; with the same context rules as the others. */
typedef void (*nfcs_card_model_event_fn)(void *user, enum nfcs_card_model_event ev);

/** An NFC-A identity. */
struct nfcs_card_model_a {
	/** SENS_RES, byte 1 first (as on air). Digital 2.3 Tables 10 and 11. */
	uint8_t sens_res[2];
	/** SEL_RES of the last cascade level, b3 clear. Digital 2.3 Table 20. */
	uint8_t sel_res;
	/** NFCID1, nfcid1_0 first. */
	uint8_t nfcid1[NFCS_CARD_MODEL_NFCID1_MAX];
	/** 4, 7 or 10. */
	uint8_t nfcid1_len;
	/** APDU kind: FSCI of the ATS, 0 to 8 (Digital 2.3 Table 60); 0 is taken as 8. */
	uint8_t fsci;
	/** APDU kind: FWI of the ATS, 0 to 14 (Digital 2.3 Table 62). */
	uint8_t fwi;
	/** APDU kind: historical bytes of the ATS. */
	uint8_t hist[NFCS_CARD_MODEL_HIST_MAX];
	/** APDU kind: bytes used of @c hist. */
	uint8_t hist_len;
};

/** What a card counted since its init or nfcs_card_model_stats_clear(). */
struct nfcs_card_model_stats {
	/** Field-on edges seen in the field (a controller powers its targets per poll). */
	uint32_t field_ons;
	/** Entries into the selected state (T2T, FRAME) or ISO-DEP (APDU). */
	uint32_t activations;
	/** Frames the card received over the air, any state (zero on a controller's ISO-DEP RF
	 *  Interface, which hands over APDUs).
	 */
	uint32_t frames;
	/** Commands: Type 2 commands, frame function calls, and APDUs, faulted ones included. */
	uint32_t commands;
	/** Commands a fault was played on. */
	uint32_t faulted;
};

/** @cond INTERNAL_HIDDEN */
#if defined(CONFIG_NFC_STACK_TEST_CARD_MODEL)
#define NFCS_CARD_MODEL_APDU_BUF_  ((size_t)CONFIG_NFC_STACK_TEST_CARD_MODEL_APDU_MAX)
#define NFCS_CARD_MODEL_FRAME_BUF_ ((size_t)CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX)
#else
#define NFCS_CARD_MODEL_APDU_BUF_  1
#define NFCS_CARD_MODEL_FRAME_BUF_ 1
#endif
/** @endcond */

/**
 * @brief One card. Set up with an nfcs_card_model_init_*() call; the fields
 *        are private, and the card is borrowed by the antenna it is on.
 */
struct nfcs_card_model {
	/** @cond INTERNAL_HIDDEN */
	struct k_spinlock lock;
	enum nfcs_card_model_tech tech;
	enum nfcs_card_model_kind kind;
	struct nfcs_card_model_a a;
	struct nfcs_card_model_b b;
	struct nfcs_card_model_v v;
	struct nfcs_card_model_f f;
	/* NFC-V: inside a round of 16 slots, the slot the card answers in, and the one now. */
	bool v_round;
	uint8_t v_slot;
	uint8_t v_my_slot;
	uint8_t *mem;
	size_t mem_len;
	bool read_only;
	nfcs_card_model_frame_fn frame_fn;
	nfcs_card_model_apdu_fn apdu_fn;
	nfcs_card_model_event_fn event_fn;
	void *user;
	void *antenna;
	/* NFC-A listen state. */
	uint8_t state;
	uint8_t level;
	bool from_sleep;
	/* ISO-DEP. */
	bool iso;
	bool pps_open;
	bool muted;
	bool rx_chain;
	bool tx_chain;
	uint8_t bn;
	uint16_t fsd;
	size_t cmd_len;
	size_t rsp_len;
	size_t rsp_off;
	size_t last_len;
	uint8_t cmd[NFCS_CARD_MODEL_APDU_BUF_];
	uint8_t rsp[NFCS_CARD_MODEL_APDU_BUF_];
	uint8_t last[NFCS_CARD_MODEL_FRAME_BUF_ + 2U];
	/* Faults and counts. */
	enum nfcs_card_model_fault_kind fault;
	uint32_t fault_skip;
	uint32_t fault_count;
	bool fault_all;
	struct nfcs_card_model_stats stats;
	/** @endcond */
};

/**
 * @brief Set @p card up as a Type 2 tag holding @p mem.
 *
 * @param card      The card; not on an antenna.
 * @param a         Its identity; copied. SEL_RES b6 must be clear.
 * @param mem       The memory, block 0 first; borrowed. READ and WRITE use it in place.
 * @param mem_len   Bytes, a multiple of 4, 16 to 4096.
 * @param read_only Every WRITE is NACK.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a bad identity or memory.
 */
int nfcs_card_model_init_t2t(struct nfcs_card_model *card, const struct nfcs_card_model_a *a,
			     uint8_t *mem, size_t mem_len, bool read_only);

/**
 * @brief Set @p card up as a frame-level card: @p fn answers after selection.
 *
 * @param card     The card.
 * @param a        The NFC-A identity.
 * @param fn       The function that answers.
 * @param user     The pointer given at the init call, handed back to @p fn.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a bad identity (SEL_RES b6 set) or a NULL @p fn.
 */
int nfcs_card_model_init_frame(struct nfcs_card_model *card, const struct nfcs_card_model_a *a,
			       nfcs_card_model_frame_fn fn, void *user);

/**
 * @brief Set @p card up as an ISO-DEP card: @p fn answers each command APDU.
 *
 * @param card     The card.
 * @param a        The NFC-A identity.
 * @param fn       The function that answers.
 * @param user     The pointer given at the init call, handed back to @p fn.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a bad identity (SEL_RES b6 clear, FSCI or FWI out of
 *                 range, too many historical bytes) or a NULL @p fn.
 */
int nfcs_card_model_init_apdu(struct nfcs_card_model *card, const struct nfcs_card_model_a *a,
			      nfcs_card_model_apdu_fn fn, void *user);

/**
 * @brief Set @p card up as an NFC-B card without ISO-DEP: once selected, @p fn
 *        answers each frame (CRC_B removed, @p rsp_bits a multiple of 8).
 *
 * @param card     The card.
 * @param b        The NFC-B identity.
 * @param fn       The function that answers.
 * @param user     The pointer given at the init call, handed back to @p fn.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a NULL argument, a @c slot outside 1 to 16, an @c fsci
 *                 above 8 or an @c fwi above 14, or a NULL @p fn.
 */
int nfcs_card_model_init_b_frame(struct nfcs_card_model *card, const struct nfcs_card_model_b *b,
				 nfcs_card_model_frame_fn fn, void *user);

/**
 * @brief Set @p card up as an NFC-B ISO-DEP card (Type 4B Tag Platform): the
 *        model answers ATTRIB and runs the ISO-DEP blocks, @p fn answers each
 *        command APDU.
 *
 * @param card     The card.
 * @param b        The NFC-B identity.
 * @param fn       The function that answers.
 * @param user     The pointer given at the init call, handed back to @p fn.
 *
 * @retval 0       on success.
 * @retval -EINVAL as nfcs_card_model_init_b_frame().
 */
int nfcs_card_model_init_b_apdu(struct nfcs_card_model *card, const struct nfcs_card_model_b *b,
				nfcs_card_model_apdu_fn fn, void *user);

/**
 * @brief Set @p card up as an NFC-V card: the model answers INVENTORY_REQ, @p fn
 *        answers every other command (CRC_V removed, @p rsp_bits a multiple of 8).
 *
 * @param card     The card.
 * @param v        The NFC-V identity.
 * @param fn       The function that answers.
 * @param user     The pointer given at the init call, handed back to @p fn.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a NULL argument, a UID whose byte 8 is not E0h, or a NULL @p fn.
 */
int nfcs_card_model_init_v_frame(struct nfcs_card_model *card, const struct nfcs_card_model_v *v,
				 nfcs_card_model_frame_fn fn, void *user);

/**
 * @brief Set @p card up as an NFC-F card: the model answers SENSF_REQ, @p fn
 *        answers every other frame (LEN first, CRC_F removed; the answer LEN
 *        first, @p rsp_bits a multiple of 8).
 *
 * @param card     The card.
 * @param f        The NFC-F identity.
 * @param fn       The function that answers.
 * @param user     The pointer given at the init call, handed back to @p fn.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a NULL argument, a @c slot above 15, or a NULL @p fn.
 */
int nfcs_card_model_init_f_frame(struct nfcs_card_model *card, const struct nfcs_card_model_f *f,
				 nfcs_card_model_frame_fn fn, void *user);

/**
 * @brief Give @p card an event function (NULL for none); its context is the
 *        @c user of the init call. Call before the card is placed.
 *
 * @param card     The card.
 * @param fn       The event function, or NULL for none.
 */
void nfcs_card_model_set_event_fn(struct nfcs_card_model *card, nfcs_card_model_event_fn fn);

/**
 * @brief Put @p card on the antenna of @p reader, in place of the cards there.
 *
 * The card powers up when the field is on (NFCS_CARD_MODEL_EV_FIELD_ON); every
 * card it replaces leaves the field. A card placed again starts from power-up.
 * For a card beside the ones already there, see nfcs_card_model_add().
 *
 * @param reader The reader chip's device; its emulator presents the card.
 * @param card   The card, set up; NULL leaves the antenna empty.
 *
 * @retval 0        on success.
 * @retval -ENODEV  @p reader has no emulated antenna in this image.
 * @retval -ENOTSUP the card's technology is not modelled on that reader.
 * @retval -EBUSY   @p card is on another antenna.
 * @retval -ENOMEM  the emulator has no room for one more listener or target;
 *                  the antenna is left empty.
 */
int nfcs_card_model_place(const struct device *reader, struct nfcs_card_model *card);

/**
 * @brief nfcs_card_model_place() with NULL: the antenna of @p reader empty.
 *
 * @param reader   The reader chip's device; its antenna is left empty.
 *
 * @return What nfcs_card_model_place() returns with NULL.
 */
int nfcs_card_model_remove(const struct device *reader);

/**
 * @brief Put @p card on the antenna of @p reader, beside the cards there.
 *
 * The card powers up when the field is on; the cards already there are not
 * touched. A card already on this antenna stays as it is (0, no power-up). The
 * reader lists all the cards of the technologies it polls: with the emulated
 * ST25R3916 it resolves their collisions, and with the emulated PN7160 the
 * controller does. At most CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS cards are on
 * an antenna.
 *
 * @param reader The reader chip's device; its emulator presents the card.
 * @param card   The card, set up.
 *
 * @retval 0        on success.
 * @retval -EINVAL  @p card is NULL.
 * @retval -ENODEV  @p reader has no emulated antenna in this image.
 * @retval -ENOTSUP the card's technology is not modelled on that reader.
 * @retval -EBUSY   @p card is on another antenna.
 * @retval -ENOMEM  the antenna holds CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS
 *                  cards, or the emulator has no room for one more listener
 *                  or target.
 */
int nfcs_card_model_add(const struct device *reader, struct nfcs_card_model *card);

/**
 * @brief Take @p card off the antenna it is on; the other cards stay.
 *
 * The card leaves the field (NFCS_CARD_MODEL_EV_FIELD_OFF). It may be placed
 * again, on any antenna, and starts from power-up.
 *
 * @param card     The card.
 *
 * @retval 0       on success.
 * @retval -EINVAL @p card is NULL.
 * @retval -ENOENT @p card is on no antenna.
 */
int nfcs_card_model_remove_card(struct nfcs_card_model *card);

/**
 * @brief The first card on the antenna of @p reader, or NULL.
 *
 * @param reader   The reader chip's device.
 *
 * @return The first card on the antenna, or NULL for none.
 */
struct nfcs_card_model *nfcs_card_model_on(const struct device *reader);

/**
 * @brief The cards on the antenna of @p reader, the oldest first.
 *
 * @param reader The reader chip's device.
 * @param out    Where to write up to @p cap cards; may be NULL when @p cap is 0.
 * @param cap    Cards that fit at @p out.
 *
 * @return The number of cards on the antenna, which may be more than @p cap;
 *         0 for a @p reader that has no antenna.
 */
size_t nfcs_card_model_cards(const struct device *reader, struct nfcs_card_model **out, size_t cap);

/**
 * @brief Play @p kind on commands of @p card: the next @p skip commands go
 *        through, then @p count commands get the fault (0: every command
 *        until the next call). NFCS_CARD_MODEL_FAULT_NONE clears it.
 *
 * @param card     The card whose commands get the fault.
 * @param kind     The fault to play.
 * @param skip     Commands that go through first.
 * @param count    Commands that get the fault; 0 for every command.
 */
void nfcs_card_model_fault(struct nfcs_card_model *card, enum nfcs_card_model_fault_kind kind,
			   uint32_t skip, uint32_t count);

/**
 * @brief The counts of @p card.
 *
 * @param card     The card.
 * @param out      Where to write the counts.
 */
void nfcs_card_model_stats_get(struct nfcs_card_model *card, struct nfcs_card_model_stats *out);

/**
 * @brief Counts of @p card back to 0.
 *
 * @param card     The card.
 */
void nfcs_card_model_stats_clear(struct nfcs_card_model *card);

/**
 * @name A ready-made APDU function: a Type 4 tag with one NDEF file
 *
 * Type 4 Tag Operation 3.0, mapping version 2.0, short length fields: the
 * NDEF Tag Application (D2760000850101h), the CC file E103h and the NDEF
 * file E104h, whose first two bytes are NLEN. SELECT by name and by file
 * identifier, ReadBinary, UpdateBinary; MLe and MLc are FFh. Status words
 * (ISO/IEC 7816-4 section 5.6): 9000h, 6A82h no such application or file,
 * 6986h no file selected, 6B00h offset out of the file, 6A84h data past its
 * end, 6982h writing the CC or a read-only file, 6700h wrong length, 6A86h
 * other P1-P2, 6D00h other INS, 6E00h CLA not 00h.
 * @{
 */

/** One Type 4 tag. Set up with nfcs_card_model_t4t_init(); fields private. */
struct nfcs_card_model_t4t {
	/** @cond INTERNAL_HIDDEN */
	uint8_t *file;
	size_t file_len;
	bool read_only;
	bool app;
	uint8_t selected;
	uint32_t updates;
	/** @endcond */
};

/**
 * @brief Set @p t4t up on @p file: NLEN (big endian) then the message.
 *
 * @param t4t       The tag.
 * @param file      The NDEF file; borrowed and written in place by UpdateBinary.
 * @param file_len  Its size, the maximum NDEF file size of the CC: 3 to 32767.
 * @param read_only The CC says write access FFh and UpdateBinary is refused.
 *
 * @retval 0       on success.
 * @retval -EINVAL for a size out of range.
 */
int nfcs_card_model_t4t_init(struct nfcs_card_model_t4t *t4t, uint8_t *file, size_t file_len,
			     bool read_only);

/**
 * @brief The APDU function of a Type 4 tag; @p user is a struct nfcs_card_model_t4t.
 *
 * @param user     A struct nfcs_card_model_t4t.
 * @param cmd      The command APDU.
 * @param cmd_len  Bytes at @p cmd.
 * @param rsp      Where to write the response APDU, status word included.
 * @param rsp_cap  Bytes at @p rsp.
 * @param rsp_len  Out: bytes written at @p rsp.
 *
 * @return What to do with the command: NFCS_CARD_MODEL_SEND or NFCS_CARD_MODEL_SILENT.
 */
enum nfcs_card_model_action nfcs_card_model_t4t_apdu(void *user, const uint8_t *cmd, size_t cmd_len,
						     uint8_t *rsp, size_t rsp_cap, size_t *rsp_len);

/**
 * @brief UpdateBinary commands the tag took since its init.
 *
 * @param t4t      The tag.
 *
 * @return The number of UpdateBinary commands taken.
 */
uint32_t nfcs_card_model_t4t_updates(const struct nfcs_card_model_t4t *t4t);

/** @} */

/**
 * @name For emulated chips: an antenna and the model's entry points
 *
 * An emulated chip that presents cards registers one antenna per instance;
 * the entry points below are what it calls, with its own lock held, from
 * its frame path. Applications do not call them.
 * @{
 */

/** How an emulator puts a card in its field. */
struct nfcs_card_model_antenna_api {
	/** Technologies it models, a bit per enum nfcs_card_model_tech. */
	uint32_t techs;
	/** Put @p card (NULL: none) in the field, in place of the cards there. */
	int (*place)(void *ctx, struct nfcs_card_model *card);
	/**
	 * Put @p card in the field beside the cards there; the model has checked
	 * the technology and that there is room for it among its own
	 * CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS. -ENOMEM if the emulator has none.
	 */
	int (*add)(void *ctx, struct nfcs_card_model *card);
	/** Take @p card, which is in the field, out of it. The other cards stay. */
	void (*remove_card)(void *ctx, struct nfcs_card_model *card);
};

/** @cond INTERNAL_HIDDEN */
#if defined(CONFIG_NFC_STACK_TEST_CARD_MODEL)
#define NFCS_CARD_MODEL_CARDS_ ((size_t)CONFIG_NFC_STACK_TEST_CARD_MODEL_CARDS)
#else
#define NFCS_CARD_MODEL_CARDS_ 1
#endif
/** @endcond */

/** One antenna: a reader device and its emulator. */
struct nfcs_card_model_antenna {
	/** The reader chip's device. */
	const struct device *reader;
	/** The emulator's functions for this antenna. */
	const struct nfcs_card_model_antenna_api *api;
	/** Passed to the functions of @c api. */
	void *ctx;
	/** @cond INTERNAL_HIDDEN */
	struct nfcs_card_model *cards[NFCS_CARD_MODEL_CARDS_];
	size_t count;
	/** @endcond */
};

/**
 * @brief Register @p ant; at boot, before any placement.
 *
 * @param ant      The antenna.
 *
 * @retval 0       on success.
 * @retval -ENOMEM CONFIG_NFC_STACK_TEST_CARD_MODEL_ANTENNAS are registered.
 */
int nfcs_card_model_antenna_register(struct nfcs_card_model_antenna *ant);

/** What the model does with a frame or APDU from a controller. */
enum nfcs_card_model_reply {
	/** No answer. */
	NFCS_CARD_MODEL_REPLY_NONE,
	/** The answer written. */
	NFCS_CARD_MODEL_REPLY_SEND,
	/** An answer damaged on air. */
	NFCS_CARD_MODEL_REPLY_CORRUPT,
};

/**
 * @brief The field went on or off at the card's antenna.
 *
 * @param card     The card.
 * @param on       true for the field on, false for off.
 */
void nfcs_card_model_field(struct nfcs_card_model *card, bool on);

/**
 * @brief One NFC-A frame at 106 kbit/s as it went on air, and the answer.
 *
 * @param card    The card.
 * @param rx      The frame's bits, bit 0 of rx[0] first, CRC_A as sent.
 * @param rx_bits Bits at @p rx; below 8 is a short frame.
 * @param tx      Out: the answer's bits, CRC_A included. The answer to a split
 *                SDD_REQ frame is the bits the reader has not sent, from bit 0
 *                (nfcs_card_model_rf_a_part() keeps the bytes whole, for parity).
 * @param tx_cap  Bytes at @p tx: at least CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX + 2.
 * @param tx_bits Out: bits of the answer, with true.
 *
 * @return true to answer.
 */
bool nfcs_card_model_rf_a(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_bits,
			  uint8_t *tx, size_t tx_cap, size_t *tx_bits);

/**
 * @brief nfcs_card_model_rf_a(), with the place where the answer starts.
 *
 * An answer to a SDD_REQ with an NVB above 20h (a split frame, Digital 2.3
 * section 6.7) is the part of the 5 bytes of NFCID1 CLn and BCC that the
 * reader has not sent, and starts inside them. @p tx then holds the 5 bytes
 * whole, and the answer is the bits @p tx_first to @p tx_end - 1 of them, bit
 * 0 of tx[0] first; with the odd parity bit after the eighth bit of each byte,
 * also after a byte the reader began (Digital 2.3 Req 6.3.4.5). For every
 * other answer @p tx_first is 0 and @p tx_end is what nfcs_card_model_rf_a()
 * gives as @c tx_bits.
 *
 * @param card     The card.
 * @param rx       The frame's bits, bit 0 of rx[0] first, CRC_A as sent.
 * @param rx_bits  Bits at @p rx; below 8 is a short frame.
 * @param tx       Out: the answer's bytes, CRC_A included.
 * @param tx_cap   Bytes at @p tx: at least CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX + 2.
 * @param tx_first Out, with true: index of the answer's first bit.
 * @param tx_end   Out, with true: index after the answer's last bit.
 *
 * @return true to answer.
 */
bool nfcs_card_model_rf_a_part(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_bits,
			       uint8_t *tx, size_t tx_cap, size_t *tx_first, size_t *tx_end);

/**
 * @brief One NFC-B frame at 106 kbit/s as it went on air, CRC_B removed, and the answer.
 *
 * @param card    The card.
 * @param rx      The frame.
 * @param rx_len  Bytes at @p rx.
 * @param tx      Out: the answer, CRC_B not included.
 * @param tx_cap  Bytes at @p tx: at least CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX.
 * @param tx_len  Out: bytes of the answer, with true.
 * @param bad_eod Out, with true: the answer is damaged on air (a wrong CRC_B).
 *
 * @return true to answer.
 */
bool nfcs_card_model_rf_b(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_len,
			  uint8_t *tx, size_t tx_cap, size_t *tx_len, bool *bad_eod);

/**
 * @brief One NFC-V frame as it went on air, CRC_V removed, and the answer.
 *
 * @param card         The card.
 * @param rx           The frame; ignored for an Isolated EoF Frame.
 * @param rx_len       Bytes at @p rx.
 * @param eof_only     The frame is an Isolated EoF Frame (Digital 2.3 section 9.3.2).
 * @param coding_error The frame broke the coding of Digital 2.3 section 9.1.1.
 * @param tx           Out: the answer, CRC_V not included.
 * @param tx_cap       Bytes at @p tx: at least CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX.
 * @param tx_len       Out: bytes of the answer, with true.
 * @param bad_eod      Out, with true: the answer is damaged on air.
 *
 * @return true to answer.
 */
bool nfcs_card_model_rf_v(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_len,
			  bool eof_only, bool coding_error, uint8_t *tx, size_t tx_cap,
			  size_t *tx_len, bool *bad_eod);

/**
 * @brief One NFC-F frame as it went on air, LEN first and CRC_F removed, and the answer.
 *
 * @param card    The card.
 * @param rx      The frame, its LEN byte first (Digital 2.3 section 8.4).
 * @param rx_len  Bytes at @p rx.
 * @param tx      Out: the answer, LEN first, CRC_F not included.
 * @param tx_cap  Bytes at @p tx: at least CONFIG_NFC_STACK_TEST_CARD_MODEL_FRAME_MAX.
 * @param tx_len  Out: bytes of the answer, with true.
 * @param tx_slot Out, with true: the time slot of a SENSF_RES, 0 to 15, which the
 *                emulator sends TDELAY + slot x TTIMESLOT after the request
 *                (Digital 2.3 section 8.7.1, Appendix B.4); 0 for every other answer.
 * @param bad_eod Out, with true: the answer is damaged on air (a wrong CRC_F).
 *
 * @return true to answer.
 */
bool nfcs_card_model_rf_f(struct nfcs_card_model *card, const uint8_t *rx, size_t rx_len,
			  uint8_t *tx, size_t tx_cap, size_t *tx_len, uint8_t *tx_slot,
			  bool *bad_eod);

/**
 * @brief A controller selected the card (it ran collision resolution, and RATS for APDU).
 *
 * @param card     The card.
 */
void nfcs_card_model_activated(struct nfcs_card_model *card);

/**
 * @brief A controller deactivated the card: sleep.
 *
 * @param card     The card.
 */
void nfcs_card_model_deactivated(struct nfcs_card_model *card);

/**
 * @brief One frame after selection from a controller's Frame RF Interface,
 *        CRC_A not included; @p rsp_bits as for nfcs_card_model_frame_fn.
 *
 * @param card     The card.
 * @param cmd      The frame, CRC_A removed.
 * @param cmd_len  Bytes at @p cmd.
 * @param rsp      Where to write the answer.
 * @param rsp_cap  Bytes at @p rsp.
 * @param rsp_bits Out: bits of the answer, as for nfcs_card_model_frame_fn.
 *
 * @return What the model does with the frame.
 */
enum nfcs_card_model_reply nfcs_card_model_frame_a(struct nfcs_card_model *card, const uint8_t *cmd,
						   size_t cmd_len, uint8_t *rsp, size_t rsp_cap,
						   size_t *rsp_bits);

/**
 * @brief One command APDU from a controller's ISO-DEP RF Interface.
 *
 * @param card     The card.
 * @param cmd      The command APDU.
 * @param cmd_len  Bytes at @p cmd.
 * @param rsp      Where to write the response APDU.
 * @param rsp_cap  Bytes at @p rsp.
 * @param rsp_len  Out: bytes written at @p rsp.
 *
 * @return What the model does with the APDU.
 */
enum nfcs_card_model_reply nfcs_card_model_apdu(struct nfcs_card_model *card, const uint8_t *cmd,
						size_t cmd_len, uint8_t *rsp, size_t rsp_cap,
						size_t *rsp_len);

/**
 * @brief The ATS of an APDU card from its byte 2 (T0), for a controller's RATS response.
 *
 * @param card     The card.
 * @param ats      Where to write the ATS.
 * @param cap      Bytes at @p ats.
 *
 * @return Bytes of the ATS written at @p ats (from T0 on); 0 for a NULL argument or a @p cap
 *         too small.
 */
size_t nfcs_card_model_ats(const struct nfcs_card_model *card, uint8_t *ats, size_t cap);

/**
 * @brief What a controller's discovery reports of an NFC-B, NFC-F or NFC-V card
 *        (NCI 2.0 Tables 70, 72 and 74), for its emulator.
 *
 * NFC-B: the SENSB_RES from its byte 2, 11 bytes (NFCID0, Application Data,
 * Protocol Info; Digital 2.3 Table 28). NFC-F: bytes 2 to 17 of the SENSF_RES,
 * 16 bytes (NFCID2 and the 8 pad bytes; Table 45). NFC-V: the INVENTORY_RES,
 * 10 bytes (RES_FLAG 00h, DSFID, UID; Table 52).
 *
 * @param card The card.
 * @param res  Where to write it.
 * @param cap  Bytes at @p res.
 *
 * @return The bytes written; 0 for an NFC-A card or when @p cap is too small.
 */
size_t nfcs_card_model_poll_res(const struct nfcs_card_model *card, uint8_t *res, size_t cap);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_TEST_CARD_MODEL_H_ */
