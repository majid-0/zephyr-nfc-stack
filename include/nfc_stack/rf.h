/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3, sections 3.1 and 3.2 (bit duration), 6.3 and 6.4
 *          (NFC-A frames, EoD), 6.5, 7.5 and 8.5 (activation divisor), 7.6.2 (Table 31), 8.6.2
 *          (Table 48) and 14.6.2 (Table 61) (other divisors), 6.6.3, 6.7.2 and 6.8.2 (SENS_RES,
 *          NFCID1, SEL_RES), 6.10.1 (NFC-A reply grid), 7.3 and 7.4 (NFC-B frames, EoD), 7.6.2
 *          (SENSB_RES, Table 30), 8.3 and 8.4 (NFC-F frames, SoD and EoD), 8.6.2 (SENSF_RES),
 *          9.3 and 9.4 (NFC-V frames, EoD), 9.5.2 and 9.6.2 (UID, INVENTORY_RES), 9.7.1 and
 *          9.7.6 (NFC-V timing, reply grid);
 *          NFC Forum Activity 2.3, sections 3.3 (initial RF collision avoidance), 6.2.1.13
 *          (System Code match), 6.6.1, 6.10.1 and 6.14.1 (listen states);
 *          NFC Forum NCI 2.0, sections 5.3 (Tables 21, 22), 6.1.8 (Tables 33, 34), 6.1.9
 *          (Table 35), 6.1.11 (Table 40), 7.3.1, 7.3.2 (Table 80), 8.2.1 and 8.2.4.2
 */

/**
 * @file
 * @brief Frame-level access to one radio.
 *
 * One interface on every radio. What a radio can carry is advertised per
 * role and technology as tiers, features and limits; a call it cannot carry
 * returns @c -ENOTSUP before anything reaches the chip, and the capability
 * queries say so in advance, except for the few things only the chip can
 * judge (Checks, below); in particular, which values of a short frame a
 * radio sends (@ref NFCS_RF_SHORT_FRAME) no query tells.
 *
 * Handles. A radio has one handle, NFCS_RF_DT_GET(). A thread takes it with
 * nfcs_rf_claim() and is then its owner. A stack attaches to the radio by
 * opening a session on it: a target the stack has activated is reached
 * through the session handle the stack hands out (stack.h), on which only the
 * capability queries, nfcs_rf_transceive() and nfcs_rf_abort() are allowed;
 * every other call returns @c -EBUSY. A radio has at most one session open at
 * a time. While it is open, every call on the radio's own handle returns
 * @c -EBUSY from any thread, the stack's pump thread included; only the
 * capability queries and nfcs_rf_abort() still work on it.
 *
 * Run context. Every call must come from the owner thread, except the
 * capability queries and nfcs_rf_abort(), which may come from any thread and
 * from an interrupt, and nfcs_rf_release() and nfcs_rf_listen_stop(), which
 * may also come from another thread while no call is in progress on the
 * radio. That thread then takes the claim from the owner in one atomic step
 * and runs the call as the new owner: after nfcs_rf_release() nobody owns the
 * radio, after nfcs_rf_listen_stop() the calling thread does, and the former
 * owner's next call returns @c -EBUSY. While a call is in progress on the
 * radio, either of them from another thread returns @c -EBUSY and does
 * nothing; so does a call of the owner that starts while another thread is
 * taking the claim. This is how a thread stops a radio whose owner is idle
 * (stack.h, nfcs_stop()); a blocked owner is stopped with nfcs_rf_abort()
 * instead. Any other call from another thread, or on a handle nobody has
 * claimed, returns @c -EBUSY and does nothing (nfcs_rf_claim() and, on an
 * unclaimed handle, nfcs_rf_release() excepted). No other call may come from
 * an interrupt.
 *
 * Checks. A call checks, in this order, and returns the first failure:
 * a NULL handle or pointer parameter (@c -EINVAL); on a session handle, a call
 * not allowed there, and on the radio's own handle, an open session
 * (@c -EBUSY); an operation the radio has none of (@c -ENOTSUP); the calling
 * thread (@c -EBUSY); the state (@c -EBUSY, or @c -EALREADY where a call says
 * so); the arguments, the members of a structure passed included
 * (@c -EINVAL); what the radio advertises for them (@c -ENOTSUP, or
 * @c -EMSGSIZE for a frame longer than NFCS_RF_LIMIT_MAX_FRAME, or with
 * @ref NFCS_RF_CALLER_PARITY than NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY); a pending
 * abort (@c -ECANCELED). Nothing is sent and nothing changes when a check
 * fails. What only the chip can judge (a listen identity it cannot present, a
 * short frame value it cannot send, a pair of bit rates it cannot pair, the
 * reply time) is judged after these checks. (Order chosen.)
 *
 * After -EIO. The radio's own record of its state is: after nfcs_rf_release(),
 * released; after nfcs_rf_set_mode(), no mode set; after nfcs_rf_reset() and
 * nfcs_rf_chip_reset(), as right after nfcs_rf_claim(); after
 * nfcs_rf_listen_stop(), not listening; after any other call, as before the
 * call. The chip may differ from that record until nfcs_rf_chip_reset()
 * succeeds. nfcs_rf_release(), nfcs_rf_reset() and nfcs_rf_chip_reset() end
 * with that record whatever they return, and nfcs_rf_set_mode() on every
 * return but 0 and @c -ENOTSUP. (Chosen.)
 *
 * Errors keep the meanings of the table in stack.h. Here in particular:
 * @c -EBUSY also means "not the owner" and "not in a state for that call";
 * @c -ECANCELED means nfcs_rf_abort() (on a session handle also nfcs_abort()
 * or nfcs_stop()); @c -ETIMEDOUT from nfcs_rf_listen_send() means the reply
 * time had passed; @c -EIO leaves recovery to the caller: nothing is retried
 * or reset at this level, nfcs_rf_chip_reset() is the way out.
 *
 * Memory. Every buffer is the caller's and is borrowed for the call, except
 * the receive buffers of a listen event (struct nfcs_rf_listen_evt), which
 * are borrowed until the next call on the radio. A radio keeps no frame of
 * its own beyond the chip's FIFO or queue.
 *
 * Abort. nfcs_rf_abort() is sticky: from the moment it is called, and until
 * a call clears it, a call blocked in the chip returns @c -ECANCELED within
 * 30 ms (bound chosen) and every later call returns @c -ECANCELED, except the
 * capability queries, the four calls that clear it, and
 * nfcs_rf_listen_stop(). nfcs_rf_claim(), nfcs_rf_reset() and
 * nfcs_rf_release() clear it once their checks have passed, before anything
 * else they do; nfcs_rf_set_mode() clears it only when it succeeds; on a
 * session handle only the next session open clears it. An abort called before
 * any claim only sets the flag, which the claim then clears. An abort before
 * the call it is meant for is not lost.
 *
 * Five calls are never cut short by an abort: nfcs_rf_claim(),
 * nfcs_rf_release(), nfcs_rf_set_mode(), nfcs_rf_reset() and
 * nfcs_rf_chip_reset() run to their end, within the bound the provider
 * states, and never return @c -ECANCELED for an abort that arrives during
 * them; that abort stays pending, and the next call that checks it returns
 * @c -ECANCELED. The radio's record and the chip therefore never disagree
 * because of an abort.
 *
 * Power. One rule for every radio and every backend: a radio is powered only
 * while the stack state needs it (or while it is claimed with
 * nfcs_rf_claim()), and suspended otherwise, in the chip's lowest-power
 * state. The holder takes the device's runtime PM reference through the
 * stack's one power helper (CONFIG_NFC_STACK_PM): a radio provider from
 * claim to release (the digital backend claims the radio for each poll and
 * while a target is active, and with CONFIG_NFC_STACK_POLL_LPCD on a radio
 * with @ref NFCS_RF_FEAT_LPCD also for the wait between two polls, which it
 * spends in nfcs_rf_lpcd_wait()), the NCI backend from nfcs_start() to
 * nfcs_stop(). A release between two polls may delay the suspend
 * (CONFIG_NFC_STACK_PM_DWELL_MS); when nfcs_stop() returns the radio is
 * suspended. The device's suspend is the power-down: the ST25R3916 and
 * ST25R3916B in Power-down mode, the PN7160 with VEN low (Hard Power Down),
 * the NFCT disabled with its crystal oscillator request given back; a
 * suspend while the radio is held is refused with -EBUSY. The rule needs
 * runtime PM on the device (CONFIG_PM_DEVICE_RUNTIME, and
 * zephyr,pm-device-runtime-auto on the node or
 * CONFIG_PM_DEVICE_RUNTIME_DEFAULT_ENABLE): without it, nothing is
 * suspended and each chip stays in the state its driver documents
 * (doc/porting.md, "Power").
 */

#ifndef NFC_STACK_RF_H_
#define NFC_STACK_RF_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @defgroup nfc_stack_rf Radio interface
 * @ingroup nfc_stack
 * @brief What a radio provider offers the stack: poll and listen, frame by frame.
 * @{
 */

/**
 * @name Tiers
 * What a radio carries for one role and technology; nfcs_rf_tiers() returns a
 * mask of these.
 * @{
 */

/**
 * Any frame, also below collision resolution: short frame, bit oriented SDD
 * frame, CRC chosen per frame, caller parity where a feature says so.
 */
#define NFCS_TIER_RF      BIT(0)
/**
 * Whole-byte payloads to an activated device; the radio adds and checks the
 * EoD and, for NFC-A, the parity bits (NCI 2.0 section 8.2.1.1, 8.2.1.2).
 */
#define NFCS_TIER_FRAME   BIT(1)
/**
 * One APDU per exchange. Served by the stack above this interface, not by a
 * call in this header; listed so that one mask describes a radio.
 */
#define NFCS_TIER_ISO_DEP BIT(2)

/** @} */

/** Features, asked one at a time with nfcs_rf_has(). */
enum nfcs_rf_feature {
	/** nfcs_rf_claim() works. Without it, frames go through a stack session only. */
	NFCS_RF_FEAT_DIRECT_CLAIM,
	/** @c coll_bit is valid after a collision in an answer to an SDD frame. */
	NFCS_RF_FEAT_COLLISION_POS,
	/** @ref NFCS_RF_CALLER_PARITY in poll, NFC-A at 106 kbit/s both ways. */
	NFCS_RF_FEAT_POLL_CALLER_PARITY,
	/** @ref NFCS_RF_CALLER_PARITY in listen, NFC-A at 106 kbit/s both ways. */
	NFCS_RF_FEAT_LISTEN_CALLER_PARITY,
	/**
	 * In NFC-A listen the radio itself answers the commands of collision
	 * resolution (ALL_REQ, SENS_REQ, SDD_REQ, SEL_REQ) from the identity
	 * given to nfcs_rf_listen_start_a(). Without it
	 * nfcs_rf_listen_start_a() returns @c -ENOTSUP.
	 */
	NFCS_RF_FEAT_LISTEN_AUTO_SDD,
	/**
	 * SENS_RES and SEL_RES are presented byte for byte as given. Without
	 * it a SENS_RES or SEL_RES may have set only these bits: the NFCID1
	 * size (b8-b7 of SENS_RES byte 1, Digital 2.3 Table 10, which must
	 * match @c nfcid1_len in any case) and the bits a host sets through
	 * NCI 2.0 Table 33: the bit frame SDD value (5 low bits of SENS_RES
	 * byte 1), the platform configuration (4 low bits of SENS_RES byte 2)
	 * and the protocol bits of SEL_RES (NFC-DEP and ISO-DEP, Table 34).
	 * Any other bit set is @c -ENOTSUP from nfcs_rf_listen_start_a().
	 */
	NFCS_RF_FEAT_LISTEN_EXACT_A,
	/**
	 * In listen, a remote field going on or off is reported as
	 * @ref NFCS_RF_LISTEN_FIELD (NCI 2.0 section 5.3, Table 22).
	 */
	NFCS_RF_FEAT_FIELD_INFO,
	/** nfcs_rf_lpcd_wait() works: low-power card detection. */
	NFCS_RF_FEAT_LPCD,
	/**
	 * In listen, after @ref NFCS_RF_LISTEN_ACTIVATED, the radio itself
	 * handles SLP_REQ (NFC-A) and SLPB_REQ (NFC-B): it goes to the sleep
	 * state and reports @ref NFCS_RF_LISTEN_DEACTIVATED with @c to_sleep
	 * true instead of delivering the frame. Without it the frame is
	 * delivered as @ref NFCS_RF_LISTEN_DATA like any other.
	 */
	NFCS_RF_FEAT_LISTEN_AUTO_SLEEP,
};

/** Limits, asked one at a time with nfcs_rf_limit(). */
enum nfcs_rf_limit {
	/**
	 * Per technology (chosen): largest frame, in bytes, either way,
	 * counted as the bytes at @c tx or @c rx are: for NFC-F the LEN byte
	 * counted; an EoD counted when the caller carries it in @c tx (no
	 * @ref NFCS_RF_TX_CRC), not counted when the radio adds or removes
	 * it; parity bits never counted. A longer frame to send is
	 * @c -EMSGSIZE and is not sent; a longer answer is @c -EMSGSIZE even
	 * where @c rx_cap would hold it.
	 */
	NFCS_RF_LIMIT_MAX_FRAME,
	/**
	 * NFC-A listen: largest NFCID1 the radio presents, 4, 7 or 10 bytes;
	 * every smaller size of these is presented too. 0 without NFC-A
	 * listen. The technology argument is not read.
	 */
	NFCS_RF_LIMIT_NFCID1_MAX,
	/**
	 * Listen, per technology: the latest time, in microseconds, after
	 * the end of a received frame at which nfcs_rf_listen_send() may be
	 * entered and still send its answer. It bounds only that latest
	 * entry: the radio itself places every answer on the technology's
	 * reply grid (NFC-A, Digital 2.3 section 6.10.1.2; the answer to an
	 * NFC-V Write-Alike Command, section 9.7.6.2), which software cannot
	 * do. 0: the radio enforces no latest entry time.
	 */
	NFCS_RF_LIMIT_REPLY_US,
	/**
	 * Longest time, in milliseconds, between the end of a wait on air
	 * (the frame waiting time of a frame, the arrival of a listen event)
	 * and the call returning. The technology argument is not read.
	 */
	NFCS_RF_LIMIT_TRANSPORT_MS,
	/**
	 * Largest @c fwt_fc nfcs_rf_transceive() accepts, in carrier periods
	 * (1/fc). 0 without a poll tier. The technology argument is not read.
	 * (Chosen: added.)
	 */
	NFCS_RF_LIMIT_FWT_FC_MAX,
	/**
	 * Per technology: the bit rates nfcs_rf_set_mode() accepts in poll, a
	 * mask of BIT(enum nfcs_bitrate), the same for both directions. A
	 * radio may refuse a pair of two different rates of the mask with
	 * @c -ENOTSUP from nfcs_rf_set_mode(); a pair of equal rates of the
	 * mask it accepts. (Chosen: added.)
	 */
	NFCS_RF_LIMIT_POLL_BITRATES,
	/** Per technology: as @ref NFCS_RF_LIMIT_POLL_BITRATES, for listen. (Chosen: added.) */
	NFCS_RF_LIMIT_LISTEN_BITRATES,
	/**
	 * Per technology: as @ref NFCS_RF_LIMIT_MAX_FRAME, for a frame with
	 * @ref NFCS_RF_CALLER_PARITY, in poll and in listen, counted the same
	 * way (parity bits not counted). A radio that carries each parity
	 * bit as one more bit of its frame buffer has a smaller limit here
	 * than for a frame with standard parity; it is never larger than
	 * @ref NFCS_RF_LIMIT_MAX_FRAME. 0 for a technology the radio has no
	 * caller parity for (@ref NFCS_RF_FEAT_POLL_CALLER_PARITY,
	 * @ref NFCS_RF_FEAT_LISTEN_CALLER_PARITY: NFC-A only). A longer frame
	 * to send with @ref NFCS_RF_CALLER_PARITY is @c -EMSGSIZE and is not
	 * sent, also with @ref NFCS_RF_NO_RX; a longer answer or received
	 * frame is @c -EMSGSIZE. (Chosen: added.)
	 */
	NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY,
};

/** Role of the radio. */
enum nfcs_rf_role {
	/** The radio makes the field and sends commands (Poller). */
	NFCS_RF_ROLE_POLL,
	/** The radio answers a remote field (Listener). */
	NFCS_RF_ROLE_LISTEN,
};

/**
 * Bit rates. One bit duration is 128 / (fc x D) for NFC-A, NFC-B and NFC-F
 * (Digital 2.3 section 3.1), and 512 / fc for NFC-V (section 3.2). D is 1
 * during activation of NFC-A and NFC-B and 2 or 4 for NFC-F (sections 6.5,
 * 7.5 and 8.5); the divisors 2, 4 and 8 a listener may announce for other
 * rates are those of Table 61 (NFC-A, TA(1), section 14.6.2), Table 31 (NFC-B,
 * section 7.6.2) and Table 48 (NFC-F, section 8.6.2).
 */
enum nfcs_bitrate {
	/** D = 1, fc/128, about 106 kbit/s. */
	NFCS_BITRATE_106,
	/** D = 2, fc/64, about 212 kbit/s. */
	NFCS_BITRATE_212,
	/** D = 4, fc/32, about 424 kbit/s. */
	NFCS_BITRATE_424,
	/** D = 8, fc/16, about 848 kbit/s. */
	NFCS_BITRATE_848,
	/** NFC-V, fc/512, about 26 kbit/s. */
	NFCS_BITRATE_V_26,
};

/**
 * @name Frame options
 * Flags of struct nfcs_rf_frame.
 * @{
 */

/**
 * The radio appends the technology's EoD: CRC_A, CRC_B, CRC_F or CRC_V
 * (Digital 2.3 sections 6.4, 7.4, 8.4, 9.4).
 */
#define NFCS_RF_TX_CRC        BIT(0)
/** The radio checks the EoD of the answer and removes it. */
#define NFCS_RF_RX_CRC        BIT(1)
/**
 * NFC-A Short Frame: 1 to 7 data bits from tx[0], any value (chosen: any count
 * below 8, as section 6.3.2.1 allows), no parity, no EoD (Digital 2.3
 * sections 6.3.2, 6.4). A radio that can send only the 7-bit SENS_REQ and
 * ALL_REQ (sections 6.6.1, 6.6.2) returns @c -ENOTSUP from
 * nfcs_rf_transceive() for any other short frame. It is also the one way to
 * send a frame of fewer than 8 bits where the caller gives the parity bits
 * (a 4-bit ACK or NACK, which has no parity bit), in poll and in a listener
 * started with @ref NFCS_RF_CALLER_PARITY.
 */
#define NFCS_RF_SHORT_FRAME   BIT(2)
/**
 * NFC-A Bit Oriented SDD Frame, part 1, of 16 to 48 data bits; the answer is
 * part 2 (Digital 2.3 section 6.3.4). A collision in the answer is
 * @ref NFCS_RF_RX_COLLISION, with its position in @c coll_bit where the
 * radio has @ref NFCS_RF_FEAT_COLLISION_POS.
 */
#define NFCS_RF_SDD_FRAME     BIT(3)
/**
 * NFC-A Standard Frame (Digital 2.3 section 6.3.3) whose parity bits are
 * given by the caller in @c tx_par and returned unchecked in @c rx_par. No
 * EoD is added or checked. Whole bytes only: a frame of fewer than 8 bits is
 * sent as @ref NFCS_RF_SHORT_FRAME, without a parity bit.
 */
#define NFCS_RF_CALLER_PARITY BIT(4)
/** Send only: do not wait for an answer. */
#define NFCS_RF_NO_RX         BIT(5)
/**
 * NFC-V Special Frame: the frame at @c tx, then an Isolated EoF Frame after
 * FDTV,EOF; the answer follows that EoF (Digital 2.3 sections 9.3.3, 9.7.4),
 * and @c fwt_fc is counted from the end of the Isolated EoF Frame (section
 * 9.7.1.2). No radio in this tree sends it yet: nfcs_rf_transceive() returns
 * @c -ENOTSUP for a frame with it. A radio with only @ref NFCS_TIER_FRAME
 * for NFC-V may choose the Special Frame itself from the Option_flag of the
 * request, as an NCI controller does (NCI 2.0 section 8.2.1.1); a frame
 * without this option is then sent as one, and @c fwt_fc counts as above.
 */
#define NFCS_RF_SPECIAL_FRAME BIT(6)
/**
 * NFC-V Isolated EoF Frame: an EoF alone, no data, as for the next time slot
 * of an INVENTORY_REQ (Digital 2.3 section 9.3.2). @c tx and @c tx_bits are
 * not read. Carried at @ref NFCS_TIER_RF for poll NFC-V; at
 * @ref NFCS_TIER_FRAME alone nfcs_rf_transceive() returns @c -ENOTSUP.
 */
#define NFCS_RF_ISOLATED_EOF  BIT(7)
/**
 * nfcs_rf_listen_send() only: after this answer the listener goes to the
 * sleep state of NFC-A or NFC-B, as after the answer to S(DESELECT)
 * (Activity 2.3 sections 6.10.1.2, 6.14.1.1). Not for NFC-F or NFC-V.
 */
#define NFCS_RF_THEN_SLEEP    BIT(8)
/** nfcs_rf_listen_send() only: after this answer the listener goes to the idle state. */
#define NFCS_RF_THEN_IDLE     BIT(9)

/** Every defined frame option. (Chosen: added, as in xfer.h.) */
#define NFCS_RF_FRAME_FLAGS_MASK                                                                   \
	(NFCS_RF_TX_CRC | NFCS_RF_RX_CRC | NFCS_RF_SHORT_FRAME | NFCS_RF_SDD_FRAME |               \
	 NFCS_RF_CALLER_PARITY | NFCS_RF_NO_RX | NFCS_RF_SPECIAL_FRAME | NFCS_RF_ISOLATED_EOF |    \
	 NFCS_RF_THEN_SLEEP | NFCS_RF_THEN_IDLE)

/** @} */

/**
 * @name Receive status
 * Bits of @c rx_status. They are set only together with @c -EBADMSG; after a
 * call that returns 0, @c rx_status is 0, also with
 * @ref NFCS_RF_CALLER_PARITY, where the radio judges no parity bit.
 * @{
 */

/** A parity bit was wrong. Never set with @ref NFCS_RF_CALLER_PARITY. */
#define NFCS_RF_RX_PARITY_ERR  BIT(0)
/** The EoD did not match. Only with @ref NFCS_RF_RX_CRC. */
#define NFCS_RF_RX_CRC_ERR     BIT(1)
/**
 * The frame broke its format: a missing or misplaced start, stop or end, a
 * count of bits the technology does not allow (for NFC-V, not a multiple of
 * 8, Digital 2.3 section 9.3.1.5), or an NFC-F LEN that does not fit
 * (section 8.4.1.2).
 */
#define NFCS_RF_RX_FRAMING_ERR BIT(2)
/**
 * Two or more devices answered at once. May be set in the answer to any
 * NFC-A frame; its position is in @c coll_bit only as that member says.
 */
#define NFCS_RF_RX_COLLISION   BIT(3)

/** @} */

/**
 * @brief One frame and, in poll, its answer.
 *
 * Data. @c tx and @c rx hold the Data of the technology's frame without its
 * SoF and EoF: for NFC-F the LEN byte first, as Digital 2.3 section 8.4 and
 * NCI 2.0 section 8.2.1.1 place it; the EoD only where the CRC flags leave it
 * to the caller. Bits are numbered from bit 0 of byte 0; a count of bits that
 * is not a multiple of 8 occurs only in NFC-A short and SDD frames and in
 * NFC-A answers, whose bits go on air least significant first (sections
 * 6.3.2.1, 6.3.3.1). The first bit received is bit 0 of rx[0], also in the
 * answer to an SDD frame that splits a byte (chosen); the caller shifts it
 * into place.
 *
 * Parity. With @ref NFCS_RF_CALLER_PARITY the parity bit after data byte i
 * is bit (i % 8) of byte (i / 8) of the parity array, as it is on air; a
 * partial last byte has no parity bit. @c tx_par therefore holds
 * (@c tx_bits / 8 + 7) / 8 bytes.
 *
 * EoD. With @ref NFCS_RF_RX_CRC the EoD of the answer is never placed at
 * @c rx and never counted in @c rx_bits, also on @c -EBADMSG with
 * @ref NFCS_RF_RX_CRC_ERR; @c rx_cap needs no room for it.
 *
 * Which options a frame may carry (chosen):
 * - no bit outside @ref NFCS_RF_FRAME_FLAGS_MASK;
 * - none of @ref NFCS_RF_SHORT_FRAME, @ref NFCS_RF_SDD_FRAME,
 *   @ref NFCS_RF_CALLER_PARITY and @ref NFCS_RF_ISOLATED_EOF: @c tx set,
 *   @c tx_bits a multiple of 8, at least 8; CRC flags in any combination;
 * - @ref NFCS_RF_SHORT_FRAME: NFC-A, @c tx set, @c tx_bits 1 to 7, no CRC
 *   flag;
 * - @ref NFCS_RF_SDD_FRAME: NFC-A, @c tx set, @c tx_bits 16 to 48 (Digital
 *   2.3 section 6.3.4.2), no CRC flag, not with @ref NFCS_RF_NO_RX;
 * - @ref NFCS_RF_CALLER_PARITY: NFC-A, @c tx set, @c tx_bits a multiple of
 *   8, at least 8, @c tx_par set, @c rx_par set unless @ref NFCS_RF_NO_RX,
 *   no CRC flag;
 * - @ref NFCS_RF_SPECIAL_FRAME: NFC-V, as a frame with none of these
 *   options, not with @ref NFCS_RF_NO_RX;
 * - @ref NFCS_RF_ISOLATED_EOF: NFC-V, no @ref NFCS_RF_TX_CRC;
 * - at most one of these five; @ref NFCS_RF_RX_CRC is ignored with
 *   @ref NFCS_RF_NO_RX;
 * - neither @ref NFCS_RF_THEN_SLEEP nor @ref NFCS_RF_THEN_IDLE, which
 *   belong to nfcs_rf_listen_send();
 * - unless @ref NFCS_RF_NO_RX: @c rx set, @c rx_cap at least 1, @c fwt_fc
 *   1 to @ref NFCS_RF_LIMIT_FWT_FC_MAX.
 * Anything else is @c -EINVAL. A frame that is well formed but needs
 * @ref NFCS_TIER_RF on a radio that has only @ref NFCS_TIER_FRAME for the
 * role and technology (at that tier: whole bytes, @ref NFCS_RF_TX_CRC, and
 * @ref NFCS_RF_RX_CRC unless @ref NFCS_RF_NO_RX), or a feature it lacks
 * (@ref NFCS_RF_CALLER_PARITY: @ref NFCS_RF_FEAT_POLL_CALLER_PARITY and the
 * mode set at 106 kbit/s both ways), is @c -ENOTSUP, and so is every frame
 * with @ref NFCS_RF_SPECIAL_FRAME or @ref NFCS_RF_ISOLATED_EOF.
 *
 * On a session handle, what depends on the technology of the session's
 * target (which technology an option belongs to, the tier, the feature,
 * @ref NFCS_RF_LIMIT_MAX_FRAME) is judged after the pending abort, with the
 * same codes (chosen).
 */
struct nfcs_rf_frame {
	/** NFCS_RF_* frame options. */
	uint32_t flags;
	/** Bits to send. */
	const uint8_t *tx;
	/** Number of bits at @c tx. */
	size_t tx_bits;
	/**
	 * Parity bits to send, (@c tx_bits / 8 + 7) / 8 bytes;
	 * @ref NFCS_RF_CALLER_PARITY only, otherwise not read.
	 */
	const uint8_t *tx_par;
	/**
	 * Poll: longest wait from the end of the frame sent to the start of
	 * the answer, in carrier periods (1/fc), 1 to
	 * @ref NFCS_RF_LIMIT_FWT_FC_MAX. An answer that has started in time is
	 * received to its end. Not read with @ref NFCS_RF_NO_RX or by
	 * nfcs_rf_listen_send().
	 */
	uint32_t fwt_fc;
	/** Answer buffer; may be NULL only with @ref NFCS_RF_NO_RX. */
	uint8_t *rx;
	/**
	 * Bytes at @c rx, at least 1 unless @ref NFCS_RF_NO_RX; an EoD the
	 * radio removes needs no room.
	 */
	size_t rx_cap;
	/**
	 * Parity bits received; @ref NFCS_RF_CALLER_PARITY only. Room for
	 * (@c rx_cap + 7) / 8 bytes.
	 */
	uint8_t *rx_par;
	/**
	 * Out: bits received, the EoD removed by @ref NFCS_RF_RX_CRC not
	 * counted. 0 with @ref NFCS_RF_NO_RX and after @c -ETIMEDOUT. An
	 * NFC-A answer of fewer than 8 bits (a 4-bit ACK) is returned with
	 * this count and no EoD, also with @ref NFCS_RF_RX_CRC (Digital 2.3
	 * section 6.4; NCI 2.0 section 8.2.1.2, STATUS_OK_n_BIT).
	 */
	size_t rx_bits;
	/** Out: NFCS_RF_RX_* bits, set together with @c -EBADMSG. */
	uint32_t rx_status;
	/**
	 * Out: index of the first collided bit, counted as the bits at
	 * @c rx are (bit 0 of rx[0] is 0). Valid only with
	 * @ref NFCS_RF_RX_COLLISION and @ref NFCS_RF_FEAT_COLLISION_POS, and
	 * with @ref NFCS_RF_SDD_FRAME or in NFC-V, where a collision is a
	 * Manchester bit loaded or unloaded in both halves (Digital 2.3
	 * section 9.1.2; Activity 2.3 section 9.3.7); then the bits before it are valid
	 * and the bits from it on are undefined. A collision in the parity
	 * bit after data byte i is reported at 8 x (i + 1), the first data
	 * bit after it (chosen). In the answer to an SDD frame that splits a
	 * byte the first parity bit is undefined (Digital 2.3 section
	 * 6.3.4.5) and is not checked.
	 */
	uint16_t coll_bit;
};

/**
 * NFC-A listen identity. Digital 2.3 sections 6.6.3, 6.7.2, 6.8.2; NCI 2.0 Table 33.
 *
 * nfcs_rf_listen_start_a() refuses, with @c -EINVAL, only what makes the
 * radio's own collision resolution impossible: SENS_RES size bits that do not
 * match @c nfcid1_len; a bit frame SDD value (b5-b1 of SENS_RES byte 1) with
 * more than one bit set, which Table 10 marks RFU (00000b and the values with
 * one bit set are accepted); the
 * cascade tag 88h as nfcid10 of a single-size or nfcid13 of a double-size
 * NFCID1 (section 6.7.2.5); the cascade bit (b3) set in @c sel_res (Table
 * 20). Every other value is accepted, also outside what Digital 2.3 allows
 * a listener (RFU and Undefined Values): a faithful copy of a real card is a
 * purpose of this interface, and keeping to the NFC Forum profile is the
 * caller's responsibility.
 */
struct nfcs_listen_a {
	/**
	 * SENS_RES, byte 1 first, as on air. Its NFCID1 size bits must match
	 * @c nfcid1_len (Digital 2.3 section 6.6.3).
	 */
	uint8_t sens_res[2];
	/** SEL_RES of the last cascade level (Digital 2.3 section 6.8.2). */
	uint8_t sel_res;
	/** 4, 7 or 10 (Digital 2.3 section 6.7.2), at most @ref NFCS_RF_LIMIT_NFCID1_MAX. */
	uint8_t nfcid1_len;
	/** NFCID1, nfcid10 first; bytes after @c nfcid1_len are not read. */
	uint8_t nfcid1[10];
};

/**
 * NFC-B listen identity: the parts of SENSB_RES the caller gives (Digital 2.3
 * section 7.6.2, Table 28). NFCID0 and Application Data are presented as
 * given. The Protocol Info (Table 30: bit rate capability, FSCI,
 * Protocol_Type, FWI, ADC, FO, SFGI) may be stated too: a radio presents a
 * stated one as given, or refuses the start with @c -ENOTSUP when it cannot;
 * one not stated (@c protocol_info_len 0, as in an identity written before
 * the member existed) the radio chooses itself. A controller of the NCI
 * backend takes only some of its fields (include/nfc_stack/ce.h,
 * "Controller"). The fourth byte, the extended SENSB_RES byte, goes on air
 * only to a poller that asks for it (Digital 2.3 Req 7.6.2.2). No value is
 * checked against the profile of Digital 2.3; the Platform Type bit of an
 * ISO-DEP card is (ce.h, NFCS_CE_APDU_B_DEFINE()).
 */
struct nfcs_listen_b {
	/** NFCID0, bytes 2 to 5 of SENSB_RES. */
	uint8_t nfcid0[4];
	/** Application Data, bytes 6 to 9 of SENSB_RES. */
	uint8_t application_data[4];
	/**
	 * Protocol Info, bytes 10 to 12 or 13 of SENSB_RES, as on air (Digital
	 * 2.3 Table 30): Bit_Rate_Capability; FSCI and Protocol_Type; FWI, ADC
	 * and FO; and, when @c protocol_info_len is 4, SFGI and RFU. Bytes after
	 * @c protocol_info_len are not read.
	 */
	uint8_t protocol_info[4];
	/**
	 * Bytes at @c protocol_info: 0, not stated; 3; or 4 with the extended
	 * SENSB_RES byte (Table 28). Any other value is @c -EINVAL.
	 */
	uint8_t protocol_info_len;
};

/**
 * NFC-F listen identity, for the Type 3 Tag Platform: the 18 octets of one
 * LF_T3T_IDENTIFIERS entry (NCI 2.0 section 6.1.11, Table 40), from which the
 * radio answers SENSF_REQ (Digital 2.3 section 8.6.2, Table 45). Every value
 * is presented as given, an NFCID2 that Digital 2.3 Table 46 reserves for
 * NFC-DEP included; keeping to the profile is the caller's responsibility.
 */
struct nfcs_listen_f {
	/** System Code, most significant byte first; also the RD of SENSF_RES (8.6.2.17). */
	uint8_t system_code[2];
	/** NFCID2, bytes 2 to 9 of SENSF_RES. */
	uint8_t nfcid2[8];
	/** Bytes 10 to 17 of SENSF_RES: PAD0, PAD1, MRTI_check, MRTI_update, PAD2. */
	uint8_t pad[8];
};

/**
 * NFC-V listen identity. Digital 2.3 sections 9.5.2, 9.6.2 (Table 52). Every
 * value is presented as given, a UID whose last byte is not E0h included
 * (section 9.5.2); keeping to the profile is the caller's responsibility.
 */
struct nfcs_listen_v {
	/** DSFID, byte 2 of INVENTORY_RES. */
	uint8_t dsfid;
	/** UID as sent in INVENTORY_RES, least significant byte first (Figure 34). */
	uint8_t uid[8];
};

/**
 * Listen event kinds, named after the NCI notifications that carry the same
 * facts (NCI 2.0 sections 5.3, 7.3.1, 7.3.2).
 */
enum nfcs_rf_listen_evt_type {
	/**
	 * The remote field went on or off; @c field_present says which. Only
	 * on a radio with @ref NFCS_RF_FEAT_FIELD_INFO.
	 */
	NFCS_RF_LISTEN_FIELD,
	/**
	 * The radio finished its part of activation and every frame from now
	 * on is the caller's: NFC-A after SEL_RES, NFC-B after SENSB_RES,
	 * NFC-F after SENSF_RES, NFC-V after INVENTORY_RES, each sent by the
	 * radio from the identity. A radio may report it only when the first
	 * frame for the caller has arrived, as an NCI controller activates its
	 * interface on the first command it does not handle itself (NCI 2.0
	 * section 8.2.4.2, Table 94); that frame is then the next
	 * @ref NFCS_RF_LISTEN_DATA. Until it is reported the radio handles
	 * every frame itself and delivers none.
	 */
	NFCS_RF_LISTEN_ACTIVATED,
	/** A frame is at @c rx; it waits for nfcs_rf_listen_send() or nfcs_rf_listen_skip(). */
	NFCS_RF_LISTEN_DATA,
	/**
	 * The reader let go: @c to_sleep true after an SLP_REQ (NFC-A) or
	 * SLPB_REQ (NFC-B) the radio handled itself, which only a radio with
	 * @ref NFCS_RF_FEAT_LISTEN_AUTO_SLEEP does; false otherwise, also when
	 * the field went away (reported before the @ref NFCS_RF_LISTEN_FIELD
	 * that follows it; order chosen). The identity is still presented.
	 */
	NFCS_RF_LISTEN_DEACTIVATED,
};

/**
 * @brief One listen event.
 *
 * @c rx, @c rx_cap and @c rx_par are in; the buffers are borrowed until the
 * next call on this radio. The other fields are out.
 *
 * After @ref NFCS_RF_LISTEN_ACTIVATED every frame the reader sends is
 * delivered, SLP_REQ and SLPB_REQ included (except on a radio with
 * @ref NFCS_RF_FEAT_LISTEN_AUTO_SLEEP); the caller applies the listen state
 * rules of Activity 2.3 section 6 (for example sections 6.6.1, 6.10.1 and
 * 6.14.1) with nfcs_rf_listen_send(), its options @ref NFCS_RF_THEN_SLEEP and
 * @ref NFCS_RF_THEN_IDLE, and nfcs_rf_listen_skip(). A frame is delivered
 * with its EoD checked and removed, except a frame of fewer than 8 bits,
 * which has none, and except when listening with @ref NFCS_RF_CALLER_PARITY,
 * where data and parity bits come as received and nothing is checked.
 */
struct nfcs_rf_listen_evt {
	/** In: buffer for a received frame. */
	uint8_t *rx;
	/** In: bytes at @c rx, at least 1. */
	size_t rx_cap;
	/**
	 * In: room for (@c rx_cap + 7) / 8 parity bytes, laid out as in
	 * struct nfcs_rf_frame. Needed only when listening with
	 * @ref NFCS_RF_CALLER_PARITY; not read otherwise.
	 */
	uint8_t *rx_par;
	/** Out: what happened. */
	enum nfcs_rf_listen_evt_type type;
	/** Out: bits at @c rx; @ref NFCS_RF_LISTEN_DATA only. */
	size_t rx_bits;
	/** Out: a remote field is present; @ref NFCS_RF_LISTEN_FIELD only. */
	bool field_present;
	/** Out: the listener is in its sleep state; @ref NFCS_RF_LISTEN_DEACTIVATED only. */
	bool to_sleep;
};

/**
 * Where the listener goes after a frame it leaves unanswered, after the
 * deactivation types of NCI 2.0 Table 80.
 */
enum nfcs_rf_listen_next {
	/** Stay where it is and wait for the next frame. */
	NFCS_RF_LISTEN_KEEP,
	/** Back to the idle state (Idle Mode). */
	NFCS_RF_LISTEN_GO_IDLE,
	/** To the sleep state of NFC-A or NFC-B (Sleep Mode); not for NFC-F or NFC-V. */
	NFCS_RF_LISTEN_GO_SLEEP,
};

/** A radio. Opaque; get it with NFCS_RF_DT_GET(). */
struct nfcs_rf;

/** @cond INTERNAL_HIDDEN */

/*
 * Internal: declares the radio of one node. Each provider adds here, under
 * its own Kconfig symbol, one DT_FOREACH_STATUS_OKAY() line per compatible it
 * serves.
 */
#define NFCS_RF_DT_EXTERN(_node_id) extern const struct nfcs_rf NFCS_RF_DT_NAME(_node_id);

#if defined(CONFIG_NFC_STACK_RF_ST25R3916)
DT_FOREACH_STATUS_OKAY(st_st25r3916, NFCS_RF_DT_EXTERN)
DT_FOREACH_STATUS_OKAY(st_st25r3916b, NFCS_RF_DT_EXTERN)
#endif
#if defined(CONFIG_NFC_STACK_NFCT)
DT_FOREACH_STATUS_OKAY(nordic_nrf_nfct, NFCS_RF_DT_EXTERN)
DT_FOREACH_STATUS_OKAY(nordic_nrf_nfct_v2, NFCS_RF_DT_EXTERN)
#endif
#if defined(CONFIG_NFC_STACK_RF_SKELFE)
DT_FOREACH_STATUS_OKAY(vnd_skelfe, NFCS_RF_DT_EXTERN)
#endif

/** @endcond */

/**
 * @brief The radio of devicetree node @p node_id.
 *
 * An expression of type `const struct nfcs_rf *`, usable in a static
 * initialiser. For a node no provider in the build serves it is a build
 * error naming `nfcs_rf_dt_<N>`, N the node's dependency ordinal (chosen).
 *
 * @param node_id Devicetree node identifier, for example `DT_NODELABEL(nfc)`.
 */
#define NFCS_RF_DT_GET(node_id) (&NFCS_RF_DT_NAME(node_id))

/**
 * @brief Tiers for @p role and @p tech.
 *
 * Any thread or interrupt; does not block or touch the chip; the answer
 * never changes. On a session handle: what nfcs_rf_transceive() carries in
 * the session.
 *
 * @param rf   The radio.
 * @param role The role.
 * @param tech The technology.
 *
 * @return A mask of NFCS_TIER_* bits; 0 when the radio cannot take that role
 *         on that technology, and for a NULL @p rf or an unknown role or
 *         technology.
 */
uint8_t nfcs_rf_tiers(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech);

/**
 * @brief Whether the radio has @p feature.
 *
 * Any thread or interrupt; does not block or touch the chip; the answer
 * never changes.
 *
 * @param rf      The radio.
 * @param feature The feature.
 *
 * @return true if it has; false otherwise, also for a NULL @p rf or an
 *         unknown feature.
 */
bool nfcs_rf_has(const struct nfcs_rf *rf, enum nfcs_rf_feature feature);

/**
 * @brief Value of @p limit.
 *
 * Any thread or interrupt; does not block or touch the chip; the answer
 * never changes.
 *
 * @param rf    The radio.
 * @param limit The limit.
 * @param tech  The technology, for the limits that are per technology; not
 *              read otherwise.
 *
 * @return The value, in the unit of the limit; 0 for a NULL @p rf, an
 *         unknown limit or an unknown technology.
 */
uint32_t nfcs_rf_limit(const struct nfcs_rf *rf, enum nfcs_rf_limit limit, enum nfcs_tech tech);

/**
 * @brief Take the radio for the calling thread and wake the chip.
 *
 * Thread only; blocks for the chip's wake-up, bounded by the provider, and is
 * not cut short by an abort (header comment). On success the caller is the
 * owner, no mode is set, the field is off and an abort pending at entry is
 * cleared; one that arrives during the call stays pending. On failure the
 * abort pending at entry is cleared all the same.
 *
 * @param rf The radio.
 *
 * @retval 0         The calling thread owns the radio.
 * @retval -EINVAL   @p rf is NULL.
 * @retval -EBUSY    A thread owns it already (the caller too), a session on
 *                   it is open (a stack attaches to a radio by opening one),
 *                   a stack is started on it (one that polls over the radio
 *                   holds it from its start to its stop), or @p rf is a
 *                   session handle.
 * @retval -ENOTSUP  No @ref NFCS_RF_FEAT_DIRECT_CLAIM: start a stack on the
 *                   radio instead.
 * @retval -ENODEV   The chip device is not ready.
 * @retval -EIO      The chip did not behave; the radio is not claimed.
 */
int nfcs_rf_claim(const struct nfcs_rf *rf);

/**
 * @brief Give the radio back.
 *
 * Owner thread, or another thread while no call is in progress on the radio
 * (header comment, Run context): the claim is then taken from the owner,
 * whose next call returns @c -EBUSY. Blocks for the chip, bounded by the
 * provider, and is not cut short by an abort. Works with an abort pending.
 * Field off, listener stopped, chip in its lowest-power state, the abort
 * pending at entry cleared, no owner; an abort that arrives during the call
 * stays pending.
 *
 * @param rf The radio.
 *
 * @retval 0          Released.
 * @retval -EINVAL    @p rf is NULL.
 * @retval -EBUSY     Another thread owns it and a call on the radio is in
 *                    progress, the call comes from an interrupt, @p rf is a
 *                    session handle, or a session on the radio is open.
 * @retval -ENOTSUP   No @ref NFCS_RF_FEAT_DIRECT_CLAIM.
 * @retval -EALREADY  Nobody owns it. (Chosen.)
 * @retval -EIO       The chip did not behave. The radio is released all the
 *                    same, but the chip may not be idle.
 */
int nfcs_rf_release(const struct nfcs_rf *rf);

/**
 * @brief Choose role, technology and bit rates.
 *
 * Owner thread; blocks for the chip, bounded by the provider. A change of
 * role or technology first switches the field off and stops a listener; a
 * change of bit rates alone leaves both as they are, so that rates can be
 * changed inside a session (chosen). Not cut short by an abort. Clears an
 * abort pending at entry only when it returns 0; on any other return that
 * abort is still pending. An abort that arrives during the call stays
 * pending. The chip stays up.
 *
 * @param rf      The radio.
 * @param role    The role.
 * @param tech    The technology.
 * @param tx_rate Bit rate of the frames the radio sends.
 * @param rx_rate Bit rate of the frames it receives.
 *
 * @retval 0         The mode is set.
 * @retval -EINVAL   @p rf is NULL, or an enum value is unknown.
 * @retval -EBUSY    Not the owner, @p rf is a session handle, or a session
 *                   on the radio is open.
 * @retval -ENOTSUP  No @ref NFCS_RF_FEAT_DIRECT_CLAIM; neither
 *                   @ref NFCS_TIER_RF nor @ref NFCS_TIER_FRAME for @p role
 *                   and @p tech; a rate outside
 *                   @ref NFCS_RF_LIMIT_POLL_BITRATES or
 *                   @ref NFCS_RF_LIMIT_LISTEN_BITRATES for @p tech; or two
 *                   different rates the radio cannot pair; or, while
 *                   listening with @ref NFCS_RF_CALLER_PARITY, a rate other
 *                   than @ref NFCS_BITRATE_106 for the same role and
 *                   technology. The mode is as before.
 * @retval -EIO      The chip did not behave; no mode is set.
 */
int nfcs_rf_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
		     enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate);

/**
 * @brief Back to the state right after nfcs_rf_claim().
 *
 * Owner thread; blocks for the chip, bounded by the provider, and is not cut
 * short by an abort. Field off, listener stopped, no mode set, the abort
 * pending at entry cleared; an abort that arrives during the call stays
 * pending. The chip stays up and nothing in it is reset.
 *
 * @param rf The radio.
 *
 * @retval 0        Done.
 * @retval -EINVAL  @p rf is NULL.
 * @retval -EBUSY   Not the owner, @p rf is a session handle, or a session on
 *                  the radio is open.
 * @retval -ENOTSUP No @ref NFCS_RF_FEAT_DIRECT_CLAIM.
 * @retval -EIO     The chip did not behave; the state is as after
 *                  nfcs_rf_claim() all the same, but the chip may differ.
 */
int nfcs_rf_reset(const struct nfcs_rf *rf);

/**
 * @brief Reset the chip itself, then as nfcs_rf_reset().
 *
 * Owner thread; blocks, bounded by the provider. The provider tries its
 * reset steps in turn, from the mildest, until one brings the chip back; its
 * documentation names the steps. The way out after @c -EIO at this level.
 * It never clears an abort (chosen): with one pending at entry it returns
 * @c -ECANCELED and does nothing. One that arrives during it does not cut it
 * short: the reset steps run to their end, the call returns as they end, and
 * the abort stays pending after it.
 *
 * @param rf The radio.
 *
 * @retval 0           The chip answers again; state as after nfcs_rf_claim(),
 *                     except a pending abort.
 * @retval -EINVAL     @p rf is NULL.
 * @retval -EBUSY      Not the owner, @p rf is a session handle, or a session
 *                     on the radio is open.
 * @retval -ENOTSUP    No @ref NFCS_RF_FEAT_DIRECT_CLAIM.
 * @retval -ECANCELED  An abort is pending.
 * @retval -EIO        No step brought the chip back; no mode is set.
 */
int nfcs_rf_chip_reset(const struct nfcs_rf *rf);

/**
 * @brief Poll: switch the field on or off.
 *
 * Owner thread; blocks for the chip, bounded by the provider plus, on, the
 * collision avoidance time. On: the radio switches the field on only after
 * it has found no other field, at the time of this call, during
 * TID + n x TRFW with n random, as initial RF collision avoidance asks
 * (Activity 2.3 section 3.3.1.1; the values are in its Appendix C); the radio,
 * not the caller, applies that time and draws n. The check is optional per
 * radio (chosen): a radio that does not make it switches the field on at
 * once and never returns @c -EAGAIN, and its provider states that departure
 * in its header (no capability bit reports it). The caller waits the guard
 * time before the first frame. Switching to the state the field is in
 * already returns 0 (chosen). With an abort pending the field cannot be
 * switched, off included: nfcs_rf_reset() or nfcs_rf_set_mode() switches it
 * off then.
 *
 * @param rf The radio.
 * @param on true for on.
 *
 * @retval 0           The field is as asked.
 * @retval -EINVAL     @p rf is NULL.
 * @retval -EBUSY      Not the owner, no poll mode set, @p rf is a session
 *                     handle, or a session on the radio is open.
 * @retval -ENOTSUP    No poll tier on any technology.
 * @retval -EAGAIN     On: another device's field is present (Activity 2.3
 *                     section 3.3); the field stays off. Calling again at
 *                     once only asks the detector again: wait first.
 * @retval -ECANCELED  An abort is pending.
 * @retval -EIO        The chip did not behave.
 */
int nfcs_rf_field(const struct nfcs_rf *rf, bool on);

/**
 * @brief Poll: send one frame and receive the answer.
 *
 * Owner thread (on a session handle: the stack's pump thread); blocks. The
 * call returns within @c fwt_fc, the air time of the frame and its answer,
 * and @ref NFCS_RF_LIMIT_TRANSPORT_MS. Before every frame the receiver is
 * cleared, so an answer that came too late is never taken for the answer to
 * this one. With the frame options of struct nfcs_rf_frame.
 *
 * @param rf    The radio, or a session handle.
 * @param frame The frame. Its out fields are written on 0, @c -ETIMEDOUT and
 *              @c -EBADMSG, undefined otherwise.
 *
 * @retval 0           Sent; unless @ref NFCS_RF_NO_RX, an answer is at @c rx,
 *                     @c rx_bits long (and its parity bits at @c rx_par).
 * @retval -EINVAL     @p rf or @p frame is NULL, or the frame is malformed.
 * @retval -EBUSY      Not the owner, no poll mode set, the field is off, or a
 *                     session on the radio is open; on a session handle, the
 *                     session is not open (closed or never opened), from any
 *                     thread.
 * @retval -ENOTSUP    The frame needs a tier or a feature the radio lacks for
 *                     the mode set, or is a short frame the radio cannot
 *                     send.
 * @retval -EMSGSIZE   The frame is longer than @ref NFCS_RF_LIMIT_MAX_FRAME,
 *                     with @ref NFCS_RF_CALLER_PARITY than
 *                     @ref NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY (nothing
 *                     sent), or the answer does not fit @c rx_cap or is
 *                     longer than that limit.
 * @retval -ETIMEDOUT  No answer started within @c fwt_fc.
 * @retval -EBADMSG    The answer was damaged: @c rx_status says how,
 *                     @c rx_bits how much of it is at @c rx.
 * @retval -ENOTCONN   Session handle: the radio found the target no longer
 *                     active.
 * @retval -ECANCELED  Aborted, before or during the call.
 * @retval -EIO        The chip did not behave.
 */
int nfcs_rf_transceive(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame);

/**
 * @brief Poll, field off: wait for something to change near the antenna.
 *
 * Owner thread; blocks for up to @p timeout plus
 * @ref NFCS_RF_LIMIT_TRANSPORT_MS. Low-power card detection: the chip
 * measures in its low-power state. On return the radio is in the poll mode
 * set before, field off.
 *
 * @param rf      The radio.
 * @param timeout How long to wait. K_FOREVER is allowed; nfcs_rf_abort()
 *                ends the wait. K_NO_WAIT returns @c -EAGAIN at once
 *                (chosen).
 *
 * @retval 0           A change was seen: poll now.
 * @retval -EINVAL     @p rf is NULL.
 * @retval -EBUSY      Not the owner, no poll mode set, the field is on, or
 *                     @p rf is a session handle, or a session on the radio
 *                     is open.
 * @retval -ENOTSUP    No @ref NFCS_RF_FEAT_LPCD.
 * @retval -EAGAIN     Nothing within @p timeout.
 * @retval -ECANCELED  Aborted, before or during the call.
 * @retval -EIO        The chip did not behave.
 */
int nfcs_rf_lpcd_wait(const struct nfcs_rf *rf, k_timeout_t timeout);

/**
 * @brief Listen, NFC-A: start presenting an identity.
 *
 * Owner thread; blocks for the chip, bounded by the provider; does not wait
 * for a reader. The listen mode for NFC-A must be set. The radio answers
 * collision resolution itself from @p id. One call per technology, so a new
 * technology adds a call and changes no structure.
 *
 * @param rf    The radio.
 * @param id    The identity; read during the call only.
 * @param flags 0, or @ref NFCS_RF_CALLER_PARITY: frames after activation are
 *              delivered and sent with their parity bits as data, and no EoD
 *              is checked or added. Only at @ref NFCS_BITRATE_106 both ways
 *              and where the listen tier of NFC-A has @ref NFCS_TIER_RF.
 *
 * @retval 0           Listening.
 * @retval -EINVAL     @p rf or @p id is NULL, @p flags holds another bit,
 *                     @c nfcid1_len is not 4, 7 or 10, the SENS_RES size bits
 *                     do not match it, or @p id breaks collision resolution
 *                     (struct nfcs_listen_a: bit frame SDD, cascade tag,
 *                     cascade bit).
 * @retval -EBUSY      Not the owner, the mode set is not listen NFC-A, or
 *                     @p rf is a session handle, or a session on the radio
 *                     is open.
 * @retval -EALREADY   Already listening. (Chosen.)
 * @retval -ENOTSUP    No @ref NFCS_RF_FEAT_LISTEN_AUTO_SDD; @c nfcid1_len above
 *                     @ref NFCS_RF_LIMIT_NFCID1_MAX; a SENS_RES or SEL_RES the
 *                     radio cannot present (without
 *                     @ref NFCS_RF_FEAT_LISTEN_EXACT_A); or
 *                     @ref NFCS_RF_CALLER_PARITY without
 *                     @ref NFCS_RF_FEAT_LISTEN_CALLER_PARITY, without
 *                     @ref NFCS_TIER_RF for listen NFC-A, or with a mode set
 *                     at another rate than @ref NFCS_BITRATE_106 either way.
 *                     Nothing listens.
 * @retval -ECANCELED  An abort is pending.
 * @retval -EIO        The chip did not behave; nothing listens.
 */
int nfcs_rf_listen_start_a(const struct nfcs_rf *rf, const struct nfcs_listen_a *id,
			   uint32_t flags);

/**
 * @brief Listen, NFC-B: start presenting an identity.
 *
 * As nfcs_rf_listen_start_a(), for NFC-B: the radio answers ALLB_REQ and
 * SENSB_REQ with a SENSB_RES built from @p id, its Protocol Info as given when
 * @p id states one (struct nfcs_listen_b). There are no flags.
 *
 * @param rf The radio.
 * @param id The identity; read during the call only.
 *
 * @retval 0           Listening.
 * @retval -EINVAL     @p rf or @p id is NULL, or @c protocol_info_len is not
 *                     0, 3 or 4.
 * @retval -EBUSY      Not the owner, the mode set is not listen NFC-B, or
 *                     @p rf is a session handle, or a session on the radio
 *                     is open.
 * @retval -EALREADY   Already listening.
 * @retval -ENOTSUP    The radio cannot listen on NFC-B, or cannot present the
 *                     Protocol Info @p id states.
 * @retval -ECANCELED  An abort is pending.
 * @retval -EIO        The chip did not behave; nothing listens.
 */
int nfcs_rf_listen_start_b(const struct nfcs_rf *rf, const struct nfcs_listen_b *id);

/**
 * @brief Listen, NFC-F: start presenting an identity.
 *
 * As nfcs_rf_listen_start_b(), for NFC-F: the radio answers a SENSF_REQ whose
 * System Code matches @p id, as Activity 2.3 section 6.2.1.13 defines the
 * match (FFFFh, equal, or FFh in one byte and the other byte equal), with the
 * SENSF_RES of Digital 2.3 section 8.6.2.
 *
 * @param rf The radio.
 * @param id The identity; read during the call only.
 *
 * @retval 0           Listening.
 * @retval -EINVAL     @p rf or @p id is NULL.
 * @retval -EBUSY      Not the owner, the mode set is not listen NFC-F, or
 *                     @p rf is a session handle, or a session on the radio
 *                     is open.
 * @retval -EALREADY   Already listening.
 * @retval -ENOTSUP    The radio cannot listen on NFC-F.
 * @retval -ECANCELED  An abort is pending.
 * @retval -EIO        The chip did not behave; nothing listens.
 */
int nfcs_rf_listen_start_f(const struct nfcs_rf *rf, const struct nfcs_listen_f *id);

/**
 * @brief Listen, NFC-V: start presenting an identity.
 *
 * As nfcs_rf_listen_start_b(), for NFC-V: the radio answers INVENTORY_REQ
 * with the INVENTORY_RES of Digital 2.3 section 9.6.2, RES_FLAG 00h.
 *
 * @param rf The radio.
 * @param id The identity; read during the call only.
 *
 * @retval 0           Listening.
 * @retval -EINVAL     @p rf or @p id is NULL.
 * @retval -EBUSY      Not the owner, the mode set is not listen NFC-V, or
 *                     @p rf is a session handle, or a session on the radio
 *                     is open.
 * @retval -EALREADY   Already listening.
 * @retval -ENOTSUP    The radio cannot listen on NFC-V.
 * @retval -ECANCELED  An abort is pending.
 * @retval -EIO        The chip did not behave; nothing listens.
 */
int nfcs_rf_listen_start_v(const struct nfcs_rf *rf, const struct nfcs_listen_v *id);

/**
 * @brief Listen: wait for one event.
 *
 * Owner thread; blocks for up to @p timeout plus
 * @ref NFCS_RF_LIMIT_TRANSPORT_MS. A damaged frame is dropped and the wait
 * goes on. A frame from an earlier @ref NFCS_RF_LISTEN_DATA that is still
 * unanswered is left as nfcs_rf_listen_skip() with @ref NFCS_RF_LISTEN_KEEP
 * leaves it (chosen).
 *
 * @param rf      The radio.
 * @param evt     The event: buffers in, the rest out.
 * @param timeout How long to wait. K_NO_WAIT and K_FOREVER are allowed;
 *                nfcs_rf_abort() ends the wait.
 *
 * @retval 0           @p evt holds one event.
 * @retval -EINVAL     @p rf or @p evt is NULL, @c rx is NULL, @c rx_cap is 0,
 *                     or @c rx_par is NULL when listening with
 *                     @ref NFCS_RF_CALLER_PARITY.
 * @retval -EBUSY      Not the owner, not listening, @p rf is a session
 *                     handle, or a session on the radio is open.
 * @retval -ENOTSUP    The radio has no listen tier.
 * @retval -EAGAIN     Nothing within @p timeout.
 * @retval -EMSGSIZE   A frame did not fit @c rx_cap; it is dropped and
 *                     unanswered, and the session goes on (chosen).
 * @retval -ECANCELED  Aborted, before or during the call.
 * @retval -EIO        The chip did not behave.
 */
int nfcs_rf_listen_wait(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			k_timeout_t timeout);

/**
 * @brief Listen: answer the frame of the last @ref NFCS_RF_LISTEN_DATA.
 *
 * Owner thread; blocks until the answer is sent, bounded by its air time and
 * @ref NFCS_RF_LIMIT_TRANSPORT_MS. Reads @c flags, @c tx, @c tx_bits and
 * @c tx_par of @p frame. The answer is one of:
 * - not listening with @ref NFCS_RF_CALLER_PARITY: whole bytes, with or
 *   without @ref NFCS_RF_TX_CRC; or @ref NFCS_RF_SHORT_FRAME (NFC-A, 1 to 7
 *   bits, no CRC flag, for a 4-bit ACK or NACK);
 * - listening with @ref NFCS_RF_CALLER_PARITY: @ref NFCS_RF_CALLER_PARITY on
 *   whole bytes with @c tx_par; or @ref NFCS_RF_SHORT_FRAME, 1 to 7 bits,
 *   sent without a parity bit (a 4-bit ACK or NACK; @c tx_par not read).
 *
 * Either may add one of @ref NFCS_RF_THEN_SLEEP (NFC-A and NFC-B only) and
 * @ref NFCS_RF_THEN_IDLE: once the answer is sent the listener goes to that
 * state, and no @ref NFCS_RF_LISTEN_DEACTIVATED is reported for it. They do
 * not need @ref NFCS_TIER_RF. After @c -ETIMEDOUT the listener does not move
 * (chosen).
 *
 * @param rf    The radio.
 * @param frame The answer; read during the call only.
 *
 * @retval 0           Sent.
 * @retval -EINVAL     @p rf or @p frame is NULL, the answer is none of the
 *                     above, both @ref NFCS_RF_THEN_SLEEP and
 *                     @ref NFCS_RF_THEN_IDLE are set, or
 *                     @ref NFCS_RF_THEN_SLEEP is set on NFC-F or NFC-V.
 * @retval -EBUSY      Not the owner, not listening, no frame waits for an
 *                     answer, @p rf is a session handle, or a session on
 *                     the radio is open.
 * @retval -ENOTSUP    The answer needs @ref NFCS_TIER_RF (anything but whole
 *                     bytes with @ref NFCS_RF_TX_CRC) and the radio has only
 *                     @ref NFCS_TIER_FRAME for the mode set; or it is a short
 *                     frame the radio cannot send in listen (judged at the
 *                     call): nothing was sent and the frame still waits.
 * @retval -EMSGSIZE   The answer is longer than @ref NFCS_RF_LIMIT_MAX_FRAME,
 *                     with @ref NFCS_RF_CALLER_PARITY than
 *                     @ref NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY.
 * @retval -ETIMEDOUT  The reply time (@ref NFCS_RF_LIMIT_REPLY_US) had passed:
 *                     nothing was sent, the frame no longer waits, and the
 *                     session goes on.
 * @retval -ECANCELED  An abort is pending; the frame still waits, as after
 *                     @c -EIO.
 * @retval -EIO        The chip did not behave; the frame still waits, so
 *                     nfcs_rf_listen_skip(), nfcs_rf_listen_wait() (which
 *                     leaves it) and another nfcs_rf_listen_send() are
 *                     allowed (chosen, below).
 *
 * Chosen: after @c -EIO and @c -ECANCELED the frame still waits, in the
 * radio's record and in the provider. Why: "After -EIO" above keeps the
 * record of every call but the listed ones as before the call, recovery
 * (nfcs_rf_chip_reset() or nfcs_reset()) runs in the owner thread, which must
 * be able to leave the frame or stop, and nfcs_rf_set_mode() of the same mode
 * clears an abort and keeps the record. Cost if wrong: a caller that answers again after @c -EIO
 * may send late; the reply time check turns that into @c -ETIMEDOUT, one
 * wasted attempt.
 */
int nfcs_rf_listen_send(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame);

/**
 * @brief Listen: leave the frame of the last @ref NFCS_RF_LISTEN_DATA unanswered.
 *
 * Owner thread; blocks for the chip, bounded by the provider. Nothing is
 * sent. With @ref NFCS_RF_LISTEN_GO_IDLE or @ref NFCS_RF_LISTEN_GO_SLEEP the
 * listener goes to that state at once, and no
 * @ref NFCS_RF_LISTEN_DEACTIVATED is reported for it (chosen).
 *
 * @param rf   The radio.
 * @param next Where the listener goes.
 *
 * @retval 0           Done.
 * @retval -EINVAL     @p rf is NULL, @p next is unknown, or
 *                     @ref NFCS_RF_LISTEN_GO_SLEEP on NFC-F or NFC-V.
 * @retval -EBUSY      Not the owner, not listening, no frame waits for an
 *                     answer, @p rf is a session handle, or a session on
 *                     the radio is open.
 * @retval -ENOTSUP    The radio has no listen tier.
 * @retval -ECANCELED  An abort is pending.
 * @retval -EIO        The chip did not behave.
 */
int nfcs_rf_listen_skip(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next);

/**
 * @brief Listen: stop presenting the identity.
 *
 * Owner thread, or another thread while no call is in progress on the radio
 * (header comment, Run context): that thread then becomes the owner, on
 * every return below but @c -EINVAL, @c -EBUSY and @c -ENOTSUP, and the
 * former owner's next call returns @c -EBUSY. Blocks for the chip, bounded by
 * the provider. The listen mode stays set; a listen start call may follow.
 * Works also with an abort pending, and does not clear it.
 *
 * @param rf The radio.
 *
 * @retval 0          Stopped.
 * @retval -EINVAL    @p rf is NULL.
 * @retval -EBUSY     Nobody owns it, another thread owns it and a call on the
 *                    radio is in progress, the call comes from an interrupt,
 *                    @p rf is a session handle, or a session on the radio is
 *                    open.
 * @retval -EALREADY  Not listening. (Chosen.)
 * @retval -ENOTSUP   The radio has no listen tier.
 * @retval -EIO       The chip did not behave; the listener is stopped all
 *                    the same, but the chip may not be idle.
 */
int nfcs_rf_listen_stop(const struct nfcs_rf *rf);

/**
 * @brief Make a blocked call return @c -ECANCELED, and every later one until cleared.
 *
 * Any thread or interrupt, at any time from boot, also before any claim;
 * does not block and makes no bus transfer. Sticky until a call clears it
 * (header comment). Calls that only stop or reprogram
 * (nfcs_rf_listen_stop(), nfcs_rf_release(), nfcs_rf_reset(),
 * nfcs_rf_set_mode()) still work with it pending. On the radio's own handle
 * it works also while a session on the radio is open, and then aborts that
 * session too: its blocked call and every later call on it return
 * @c -ECANCELED; this is the stack's cancel path. On a session handle it
 * aborts that session only, and only the next session open clears it. A NULL
 * @p rf is ignored.
 *
 * @param rf The radio.
 */
void nfcs_rf_abort(const struct nfcs_rf *rf);

/** @} */

#ifdef __cplusplus
}
#endif

#endif /* NFC_STACK_RF_H_ */
