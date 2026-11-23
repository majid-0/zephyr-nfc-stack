/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (2011-05-31) sections 2.1, 2.1.2, 2.2.2 (memory,
 *          static and dynamic lock bits), 5.1 to 5.4 (READ, WRITE, SECTOR SELECT, ACK and NACK),
 *          6.1 (CC) and Appendix D (listen states of a Type 2 tag);
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.8.2 (Req 6.8.2.3, SEL_RES of a
 *          Type 2 tag), 6.9 (SLP_REQ), 12.3, 12.4 and 12.6 (Req 12.6.1.2 and its NOTE);
 *          NFC Forum Digital Protocol 1.0 (2010-11-17) Tables 53 and 55 (NACK and ACK values);
 *          NFC Forum Activity 2.3 sections 6.6 and 6.7 (ACTIVE_A, SLEEP_A)
 */

/**
 * @file
 * @brief Card emulation: the stack answers a reader as an NFC-A card.
 *
 * A profile says which card to be. It is defined by a macro below, at file
 * scope, and its fields are private to the stack. It is given to
 * nfcs_start() in @c listen of struct nfcs_discovery_cfg instead of
 * @c poll_techs, and is borrowed from nfcs_start() until nfcs_stop().
 *
 * Two kinds exist:
 * - NFCS_CE_T2T_DEFINE(): a Type 2 tag. The stack answers READ, WRITE and
 *   SECTOR SELECT itself from a memory image the application owns, with the
 *   lock rules below. No application code runs between a command and its
 *   answer.
 * - NFCS_CE_FRAME_A_DEFINE(): the application's handler gets the payload of
 *   each frame after activation and returns what to do.
 *
 * Radio. A stack emulates on a radio of rf.h that answers NFC-A collision
 * resolution itself (@ref NFCS_RF_FEAT_LISTEN_AUTO_SDD), listens at
 * @ref NFCS_BITRATE_106 and can be claimed (@ref NFCS_RF_FEAT_DIRECT_CLAIM):
 * a stack defined with NFCS_STACK_DT_DEFINE() on a node whose only provider
 * is such a radio. A Type 2 tag also needs @ref NFCS_TIER_RF in listen NFC-A,
 * since its ACK and NACK are 4-bit frames. nfcs_start() returns
 * @c -ENOTSUP otherwise, and on a stack that runs on a backend.
 *
 * Run context. Emulation runs in the thread that calls nfcs_start() and
 * then nfcs_process(), the pump. nfcs_process() waits for the reader,
 * answers every frame inside the call, and returns only for an event:
 * @ref NFCS_EVT_FIELD, @ref NFCS_EVT_CE_ACTIVATED or
 * @ref NFCS_EVT_CE_DEACTIVATED. A frame that arrives while the pump is not
 * inside nfcs_process() waits in the radio, and the time until the pump calls
 * again counts against the radio's reply time
 * (@ref NFCS_RF_LIMIT_REPLY_US): call nfcs_process() again at once. An
 * answer the stack cannot start within that time is not sent. A frame
 * handler runs in the pump, inside nfcs_process(); it must not call the
 * stack, and its time counts against the reply time too. A thread of the
 * stack's own for emulation is a possible later addition; there is none.
 *
 * Listen states (Activity 2.3 sections 6.6 and 6.7; Type 2 Tag Operation
 * 1.1 Appendix D). After activation, for both kinds, the stack itself:
 * - goes to the sleep state on SLP_REQ (50h 00h, Digital 2.3 section 6.9)
 *   and reports @ref NFCS_EVT_CE_DEACTIVATED; the handler never sees it;
 * - leaves a frame of fewer than 8 bits, or of whole bytes that is no
 *   command of the kind, unanswered and goes to the idle state, or to the
 *   sleep state when the reader woke the card from sleep, and reports
 *   @ref NFCS_EVT_CE_DEACTIVATED. Whether an activation came from sleep is
 *   not reported by the radio: the stack counts it so when the card went to
 *   sleep and the field has not gone since. On a radio without
 *   @ref NFCS_RF_FEAT_FIELD_INFO a field that went while the card slept is
 *   not seen, so the next activation counts as from sleep and OTHER sends
 *   the card to sleep instead of idle. For the frame kind this applies
 *   to frames of fewer than 8 bits only; the handler decides on whole bytes.
 * A frame the radio received damaged never reaches the stack: the radio
 * drops it and goes on waiting (rf.h, nfcs_rf_listen_wait()). The listen
 * state rule for a damaged frame (a transmission error in ACTIVE_A sends the
 * card to idle, Activity 2.3 section 6.6.1) is therefore not applied yet:
 * the card stays active.
 *
 * Type 2 tag (Type 2 Tag Operation 1.1). The image is the tag's memory from
 * byte 0 of block 0, 64 to 1024 bytes, a multiple of 4 (one sector, so
 * SECTOR SELECT Command Packet 1 is answered with NACK, RQ_T2T_CSE_015). The
 * stack does not fill blocks 0 to 2 from the identity: the image holds them.
 * - READ BNo: 16 bytes from block BNo; bytes past the end of the image are
 *   taken from its start (chosen). BNo past the last block: NACK.
 * - WRITE BNo: blocks 0 and 1 (identifier and internal bytes,
 *   RQ_T2T_MEM_001) and any block past the last: NACK (chosen). Block 2:
 *   bytes 0 and 1 are left as they are (chosen) and the static lock bytes are
 *   OR-ed with the data (section 2.1.2: a lock bit once set stays set). Block
 *   3, the CC: OR-ed with the data (section 6.1). While any static lock bit
 *   is set, blocks 3 to 15 are read only: NACK (section 2.1.2 defines only
 *   all bits clear and all bits set; a value with some bits set is taken as
 *   all set, chosen). In an image of more than 64 bytes whose CC0 is E1h,
 *   the dynamic lock bytes sit at their default place, after the data area of
 *   CC2 x 8 bytes, and dynamic lock bit n locks the 8 bytes from byte address
 *   64 + 8n (section 2.2.2; chosen reading of its formula); a WRITE that
 *   touches a locked byte is NACK, and the lock bytes are OR-ed. Lock Control
 *   and Memory Control TLVs in the image are not read: an image that places
 *   its dynamic lock bits elsewhere is not protected as it says.
 * - With @p _read_only of NFCS_CE_T2T_DEFINE() true every WRITE is NACK.
 * - ACK is Ah (Digital 1.0 Table 55); every NACK is 0h, one of the values of
 *   Digital 1.0 Table 53 (chosen). After a NACK the card goes to the idle
 *   state, or to sleep when woken from it, and @ref NFCS_EVT_CE_DEACTIVATED
 *   is reported (chosen: the NOTE of Digital 2.3 Req 12.6.1.2 has a tag move
 *   so after an error, citing a Type 2 Tag specification later than Type 2
 *   Tag Operation 1.1, whose Appendix D, Requirements 2, keeps the tag in
 *   its state after an answered READ or WRITE and names no move for a NACK).
 * - The image is written by the pump inside nfcs_process(). Read it from the
 *   pump between calls, or after nfcs_stop().
 *
 * Usage, a Type 2 tag on the radio of node @c nfc_card:
 *
 * @code{.c}
 * #include <nfc_stack/ce.h>
 * #include <nfc_stack/stack.h>
 *
 * NFCS_STACK_DT_DEFINE(card, DT_NODELABEL(nfc_card));
 *
 * static const struct nfcs_listen_a id = {
 *         .sens_res = {0x44, 0x00},       // double-size NFCID1
 *         .sel_res = 0x00,                // Type 2 tag (Digital 2.3 Req 6.8.2.3)
 *         .nfcid1_len = 7,
 *         .nfcid1 = {0x04, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
 * };
 *
 * static uint8_t mem[64] = {
 *         [12] = 0xE1, 0x10, 0x06, 0x00,  // CC: mapping 1.0, 48 bytes, read and write
 *         [16] = 0x03, 0x00, 0xFE,        // an empty NDEF Message TLV, Terminator TLV
 * };
 *
 * NFCS_CE_T2T_DEFINE(tag, &id, mem, sizeof(mem), false);
 *
 * void emulate(void)
 * {
 *         const struct nfcs_discovery_cfg cfg = {.listen = &tag};
 *         struct nfcs_event evt;
 *         int ret = nfcs_start(&card, &cfg);
 *
 *         while (ret == 0) {
 *                 ret = nfcs_process(&card, &evt, K_FOREVER);
 *                 if ((ret == 0) && (evt.type == NFCS_EVT_CE_DEACTIVATED)) {
 *                         // mem holds what the reader wrote
 *                 }
 *         }
 *         // -ECANCELED: another thread called nfcs_stop(&card)
 * }
 * @endcode
 */

#ifndef NFC_STACK_CE_H_
#define NFC_STACK_CE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/toolchain.h>

#include <nfc_stack/rf.h>
#include <nfc_stack/stack.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Kinds of profile. */
enum nfcs_ce_kind {
	/** A Type 2 tag memory image (NFC-A); the stack answers every command. */
	NFCS_CE_T2T,
	/** Each frame payload after activation goes to an application handler (NFC-A). */
	NFCS_CE_FRAME,
};

/** What a frame handler tells the stack to do. */
enum nfcs_ce_action {
	/** Send what the handler wrote; stay activated. */
	NFCS_CE_SEND,
	/** Send nothing; stay activated. */
	NFCS_CE_SILENT,
	/** Send nothing; go to the idle state. @ref NFCS_EVT_CE_DEACTIVATED follows. */
	NFCS_CE_GO_IDLE,
	/** Send nothing; go to the sleep state. @ref NFCS_EVT_CE_DEACTIVATED follows. */
	NFCS_CE_GO_SLEEP,
};

/**
 * @brief A frame handler.
 *
 * Called in the pump thread, inside nfcs_process(), once per frame of whole
 * bytes the reader sends after activation, SLP_REQ excepted. Must not call
 * the stack. Its time counts against the radio's reply time
 * (@ref NFCS_RF_LIMIT_REPLY_US); an answer ready later is not sent.
 *
 * @param user     The pointer given to NFCS_CE_FRAME_A_DEFINE().
 * @param cmd      The frame's payload, CRC_A checked and removed. Valid
 *                 during the call.
 * @param cmd_len  Bytes at @p cmd, at least 1.
 * @param rsp      Where to write the answer; the stack's buffer.
 * @param rsp_cap  Bytes at @p rsp: CONFIG_NFC_STACK_CE_FRAME_MAX.
 * @param rsp_bits Out, with @ref NFCS_CE_SEND: bits of the answer at @p rsp.
 *                 8 or more, a multiple of 8: whole bytes, sent with CRC_A
 *                 added. 1 to 7: a short frame without CRC_A (a 4-bit ACK
 *                 or NACK), bit 0 of rsp[0] first; it needs
 *                 @ref NFCS_TIER_RF in listen NFC-A. Any other count, or
 *                 more than @p rsp_cap bytes, sends nothing, as
 *                 @ref NFCS_CE_SILENT does.
 *
 * @return What to do. A value outside enum nfcs_ce_action is taken as
 *         @ref NFCS_CE_SILENT.
 */
typedef enum nfcs_ce_action (*nfcs_ce_frame_fn)(void *user, const uint8_t *cmd, size_t cmd_len,
						uint8_t *rsp, size_t rsp_cap, size_t *rsp_bits);

/**
 * @brief A card to emulate. Define with NFCS_CE_T2T_DEFINE() or NFCS_CE_FRAME_A_DEFINE().
 *
 * The fields are private to the stack.
 */
struct nfcs_ce_profile {
	/** @cond INTERNAL_HIDDEN */
	enum nfcs_ce_kind kind;
	const struct nfcs_listen_a *listen_a;
	uint8_t *mem;
	size_t mem_len;
	bool read_only;
	nfcs_ce_frame_fn fn;
	void *user;
	/** @endcond */
};

/** @cond INTERNAL_HIDDEN */

/* Smallest and largest Type 2 image: 16 blocks (T2TOP 2.1), one sector (T2TOP 2). */
#define NFCS_CE_T2T_MEM_MIN 64U
#define NFCS_CE_T2T_MEM_MAX 1024U

/** @endcond */

/**
 * @brief Define a Type 2 tag profile.
 *
 * Defines `const struct nfcs_ce_profile _name`, not static; use it once, at
 * file scope. The image size is checked at build time.
 *
 * @param _name      Name of the profile.
 * @param _listen_a  Pointer to the NFC-A identity, a `const struct
 *                   nfcs_listen_a` (rf.h) that outlives the profile. Its
 *                   SEL_RES must have b7 and b6 clear (Digital 2.3 Req
 *                   6.8.2.3); nfcs_start() returns @c -EINVAL otherwise.
 * @param _mem       The memory image, a `uint8_t` array the stack reads and
 *                   writes; it outlives the profile.
 * @param _mem_len   Its size in bytes: 64 to 1024, a multiple of 4.
 * @param _read_only true: every WRITE is answered with NACK.
 */
#define NFCS_CE_T2T_DEFINE(_name, _listen_a, _mem, _mem_len, _read_only)                           \
	BUILD_ASSERT(((_mem_len) >= NFCS_CE_T2T_MEM_MIN) && ((_mem_len) <= NFCS_CE_T2T_MEM_MAX) && \
			     (((_mem_len) % 4U) == 0U),                                            \
		     "NFCS_CE_T2T_DEFINE: the image is 64 to 1024 bytes, a multiple of 4");        \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_T2T,                                                               \
		.listen_a = (_listen_a),                                                           \
		.mem = (_mem),                                                                     \
		.mem_len = (_mem_len),                                                             \
		.read_only = (_read_only),                                                         \
	}

/**
 * @brief Define a frame-level NFC-A card profile.
 *
 * Defines `const struct nfcs_ce_profile _name`, not static; use it once, at
 * file scope.
 *
 * @param _name     Name of the profile.
 * @param _listen_a Pointer to the NFC-A identity, a `const struct
 *                  nfcs_listen_a` (rf.h) that outlives the profile.
 * @param _fn       The frame handler; not NULL, or nfcs_start() returns
 *                  @c -EINVAL.
 * @param _user     Passed to @p _fn as is.
 */
#define NFCS_CE_FRAME_A_DEFINE(_name, _listen_a, _fn, _user)                                       \
	const struct nfcs_ce_profile _name = {                                                     \
		.kind = NFCS_CE_FRAME,                                                             \
		.listen_a = (_listen_a),                                                           \
		.fn = (_fn),                                                                       \
		.user = (_user),                                                                   \
	}

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_CE_H_ */
