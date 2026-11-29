/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.1, 4.2.5 (B 4.2.4), 4.2.7 (B 4.2.6),
 *          4.2.13, 4.4, 4.5,
 *          Tables 38 and 72, DS13541 Tables 21 and 79; DS12484 Table 27 and DS13541 Table 28
 *          (no_tx_par, no_rx_par and their footnote 1), Tables 67 and 71; NFC Forum Digital
 *          Protocol 2.3 sections 3.1, 6.3.2 and 6.3.3; NFC Forum Activity 2.3 Req 7.1.1.4
 */

/**
 * @file
 * @brief Chip layer of the ST25R3916 and ST25R3916B: the RF side as a reader
 *        and as a passive target.
 *
 * The RF side of the ST25R3916 and ST25R3916B as a reader: the field, and one
 * frame out and one frame back, for NFC-A at 106 kbit/s.
 *
 * This layer knows the chip, not the protocol. It sends the bytes it is given
 * and returns the bytes that came back, with what the chip said about them.
 * What a command means, how long a card may take and how long the field must
 * be on before the first command belong to the caller, which has the
 * standard.
 *
 * Public header of the chip layer, for a backend or a radio provider. The
 * device must be resumed (the chip in Ready mode) for every call, and calls
 * block and must come from a thread; only one thread may be inside the chip
 * layer at a time. The four user and abort calls at the end need no resumed
 * device and do not block; st25r3916_abort() may also come from an
 * interrupt and from another thread while a frame runs.
 *
 * The receiver and the antenna driver run on what the chip holds after Set
 * default; this layer writes none of their registers. Those settings depend
 * on the antenna. Seen on the bench, 2026-11-17, nrf54lm20dk/nrf54lm20b/cpuapp
 * with an ST25R3916B (revision 1) on ST's MB1749-B antenna board: with these
 * values both of two Type 2 tags, each flat on the antenna, were received
 * without error.
 *
 * What the chip cannot do, by its datasheets:
 * - Frames with the caller's own parity bits (no_tx_par, no_rx_par) only as a
 *   reader: footnote 1 of the ISO14443A and NFC 106kb/s settings register,
 *   DS12484 section 4.5.6 Table 27 and DS13541 section 4.5.6 Table 28, says
 *   both bits are supported in reader modes only, not in card emulation
 *   modes; no_rx_par only at 106 kbit/s (same tables). A card emulator on
 *   this chip cannot send or receive the parity bits as data.
 *
 * Known departures; the first two still wait for a bench run:
 * - The field is switched on without first checking for another device's
 *   field: the RF collision avoidance of NFC Forum Activity 2.3 Req 7.1.1.4
 *   is not done.
 * - On the ST25R3916B the regulator and AM settings stay the chip's reset
 *   pair, dis_reg_am 0 with act_amsink 0 (DS13541 Tables 79 and 21). That is
 *   neither pair the datasheet documents: dis_reg_am 0 goes with act_amsink
 *   1 and a 2.2 uF capacitor on VDD_AM, dis_reg_am 1 with act_amsink 0 and
 *   10 to 50 nF. Which one fits depends on the board's VDD_AM capacitor.
 * - Receiver configuration registers 1 to 3, Correlator configuration
 *   register 1 and the EMD suppression configuration register are not
 *   written: the receiver runs on what the chip holds after Set default
 *   (DS12484 and DS13541 Tables 40 to 42, 46 and 38 print those values).
 *   On the ST25R3916B of the bench run above, Receiver configuration 1
 *   read 08h (z600k 1) after Set default, where DS13541 Table 40 prints 00h.
 *   For ISO14443A the datasheets recommend squelch ratio 1 (pulz_61 0) and
 *   the AGC algorithm with preset (agc_alg 0) in Table 41, and summation mode
 *   (corr_s4 1) in Table 46, all reset values; they recommend nothing else
 *   for the receiver. The hardware check application in
 *   tests/hw/st25r3916_check sweeps the rest.
 *   The correlator's collision level among them stays at the chip's reset
 *   value, corr_s<1:0> 11 (DS13541 Table 46). Seen on the bench run above,
 *   with two Type 2 tags stacked: at that level no collision was reported,
 *   the NTAG213's NFCID1 came back clean in 50 of 50 selections, and the
 *   ST25TN01K never answered on its own in that run. No setting is changed
 *   for it.
 */

#ifndef NFC_STACK_DRIVERS_ST25R3916_H_
#define NFC_STACK_DRIVERS_ST25R3916_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/sys/clock.h>
#include <zephyr/sys/util.h>

/**
 * @defgroup nfc_stack_drivers_st25r3916 ST25R3916 and ST25R3916B
 * @ingroup nfc_stack_drivers
 * @brief Chip layer of the ST25R3916 and ST25R3916B.
 *
 * Run context, as the file comment says: a call that talks to the chip is
 * thread only and blocks; the abort calls need no resumed device.
 * @{
 */

/** FIFO depth in bytes. DS12484 section 4.3.1; DS13541 section 4.3.1. */
#define ST25R3916_FIFO_SIZE 512U

/**
 * Size of the chip layer's frame image, in bytes: the one buffer that holds
 * what is read from or written to the FIFO in a different form than the
 * caller's (the coded NFC-V stream, an NFC-F frame, a frame received while
 * listening, with its CRC_A). Two uses, never at the same time: a poll frame
 * is built and read back inside st25r3916_poll_transceive(), a listen frame is
 * read and copied out inside one call of the radio provider, and a poll mode
 * set ends the listen mode first. The radio layer's largest frame plus the
 * two bytes of its CRC (NFC_STACK_RF_FRAME_MAX), at most the FIFO. Without the
 * radio layer the whole FIFO.
 */
#ifdef CONFIG_NFC_STACK_RF_FRAME_MAX
#define ST25R3916_FRAME_IMAGE_SIZE                                                                 \
	((((uint32_t)CONFIG_NFC_STACK_RF_FRAME_MAX + 2U) < ST25R3916_FIFO_SIZE)                    \
		 ? ((uint32_t)CONFIG_NFC_STACK_RF_FRAME_MAX + 2U)                                  \
		 : ST25R3916_FIFO_SIZE)
#else
#define ST25R3916_FRAME_IMAGE_SIZE ST25R3916_FIFO_SIZE
#endif

/**
 * Longest no-response time, in carrier periods: 65535 steps of 4096 periods.
 * DS12484 and DS13541 Tables 49 and 50.
 */
#define ST25R3916_NFCA_NO_RESPONSE_FC_MAX (65535U * 4096U)

/**
 * Fine step of the No-response timer, in carrier periods (nrt_step = 0). A
 * no-response time up to 65535 of these steps is rounded up to this step;
 * a longer one to 4096 periods. DS12484 and DS13541 Tables 49 to 51.
 */
#define ST25R3916_NFCA_NO_RESPONSE_STEP_FC 64U

/**
 * Step of the Mask receive timer, in carrier periods (mrt_step = 0). A mask
 * receive time is rounded down to this step, so a caller that needs the
 * receiver masked for at least some time passes a whole number of steps.
 * DS12484 and DS13541 Tables 48 and 51.
 */
#define ST25R3916_NFCA_MASK_RX_STEP_FC 64U

/**
 * Shortest and longest mask receive time, in carrier periods: the range the
 * Mask receive timer register gives with mrt_step = 0, 4 to 255 steps of
 * ST25R3916_NFCA_MASK_RX_STEP_FC. Register values 0 to 3 lie below that
 * documented range. DS12484 and DS13541 Table 48, section 4.2.7 (DS13541
 * 4.2.6).
 */
#define ST25R3916_NFCA_MASK_RX_FC_MIN (4U * ST25R3916_NFCA_MASK_RX_STEP_FC)
/** Longest mask receive time, in carrier periods; see ST25R3916_NFCA_MASK_RX_FC_MIN. */
#define ST25R3916_NFCA_MASK_RX_FC_MAX (255U * ST25R3916_NFCA_MASK_RX_STEP_FC)

/**
 * The chip's delay in detecting the start of an answer, in carrier periods,
 * which st25r3916_nfca_transceive() adds to a frame's no_response_fc: four
 * bit durations at 106 kbit/s, 4 x 128/fc (NFC Forum Digital Protocol 2.3
 * section 3.1). With rx_start_emv at its reset value 0 a reception starts
 * only once the first four bits are free of errors (DS12484 and DS13541
 * Table 38), so the start is detected four bit durations after the first
 * edge at the earliest. Assumed: the start bit is one of the four. The
 * datasheets do not say; if it is not, detection comes 640/fc after the
 * first edge, and an answer whose first edge comes in up to the last
 * 128/fc of no_response_fc is taken for no answer (less after the rounding
 * to the timer's 64/fc step: the last 84/fc for a wait of 1428/fc, the last
 * 128/fc for one of 1472/fc).
 *
 * The delay is needed: seen on the bench, 2026-11-17, on
 * nrf54lm20dk/nrf54lm20b/cpuapp with an ST25R3916B, with the No-response
 * timer loaded with 1472/fc (the digital backend's wait alone, rounded) no
 * REQA was answered, 20 of 20, in each of three runs with a Type 2 tag, with
 * rx_start_emv 0 and with 1; SDD_REQ and SEL_REQ were then never sent, so
 * SEL_REQ's 1536/fc was not tried. Loaded with 1984/fc (REQA, SDD_REQ) and
 * 2048/fc (SEL_REQ), the delay added, 20 of 20 of each were received. That run does not tell four
 * bits from five, so "at the earliest" and the assumption above stand; 512/fc was enough there.
 *
 * Not known yet: an error in the first four bits means no start is
 * signalled at all (Table 38). The datasheets do not say whether a bit
 * collision counts as such an error. If it does, two cards whose
 * identifiers differ in their first bits answer an anticollision frame that
 * reads as no answer (-ETIMEDOUT). A bench run with two cards decides.
 */
#define ST25R3916_NFCA_RX_START_DETECT_FC (4U * 128U)

/**
 * Largest frame, in data bytes, either way with ST25R3916_NFCA_CALLER_PARITY:
 * each byte takes 9 bits of the FIFO (8 data bits and its parity bit), and the
 * FIFO holds 512 bytes, 4096 bits (DS12484 and DS13541 section 4.3.1), so 455
 * bytes, 4095 bits.
 */
#define ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES ((ST25R3916_FIFO_SIZE * 8U) / 9U)

/** What a frame sends. */
enum st25r3916_nfca_tx {
	/** The bytes in the frame, with a parity bit after each byte. */
	ST25R3916_NFCA_TX_DATA,
	/** The 7-bit REQA short frame; the chip makes it. */
	ST25R3916_NFCA_TX_REQA,
	/** The 7-bit WUPA short frame; the chip makes it. */
	ST25R3916_NFCA_TX_WUPA,
};

/** The chip appends the CRC to the bytes it sends. */
#define ST25R3916_NFCA_TX_CRC        BIT(0)
/**
 * The chip checks the CRC of the answer. The two CRC bytes are then taken off
 * the end of the answer before it is returned. Only together with
 * ST25R3916_NFCA_TX_CRC.
 */
#define ST25R3916_NFCA_RX_CRC        BIT(1)
/**
 * Bit-oriented anticollision frame: the bytes sent may end in a partial byte,
 * the answer may too, and a bit collision in the answer is reported instead
 * of being an error. Not together with the two CRC flags, and not with REQA
 * or WUPA.
 *
 * Assumed, not confirmed on a chip: when the last byte sent is partial, the
 * answer's bits of that byte are in rx[0] at bit positions tx_last_bits to
 * 7, the lower bits are undefined, and the parity bit after them is not
 * checked. rx_last_bits, when it is not 0, counts valid bits from bit 0 of
 * the last byte, also when the last byte is rx[0].
 */
#define ST25R3916_NFCA_ANTICOLLISION BIT(2)

/**
 * Only together with ST25R3916_NFCA_RX_CRC: an answer of fewer than 8 bits is
 * returned as it came, in rx[0] with rx_len 1 and rx_last_bits its bit count,
 * instead of being damage. Such an answer carries no CRC (NFC Forum Digital
 * Protocol 2.3 section 6.4: CRC_A follows the data bytes of a standard frame;
 * a 4-bit answer is not one), so the CRC error the chip reports for it is
 * not taken. Every answer of 8 bits or more is checked as with
 * ST25R3916_NFCA_RX_CRC alone.
 */
#define ST25R3916_NFCA_RX_SHORT BIT(3)

/**
 * Caller parity, NFC-A at 106 kbit/s, reader only (DS12484 Table 27, DS13541
 * Table 28, footnote 1). The chip neither makes nor checks a parity bit or a
 * CRC: with no_tx_par it sends the FIFO as a bit stream, and with no_rx_par it
 * puts the received bit stream, parity bits included, in the FIFO (same
 * tables). This layer builds that stream from @p tx and @p tx_par and takes the
 * answer's stream apart into @p rx and @p rx_par; nothing is judged.
 *
 * The stream, as NFC Forum Digital 2.3 section 6.3.3 puts a Standard Frame on
 * air: each whole byte as its 8 data bits, least significant first, then its
 * parity bit, the bit after byte i being bit (i % 8) of @p tx_par[i / 8]; a
 * partial last byte (@p tx_last_bits) as its bits alone, without a parity bit,
 * so that a frame of fewer than 8 bits (tx_len 1, tx_last_bits 1 to 7) is a
 * Short Frame of section 6.3.2. The stream goes into the FIFO bit 0 of byte 0
 * first, as the chip sends it (Number of transmitted bytes register 2, DS12484
 * and DS13541 Table 71: "Bit transmission starts from LSB"; nbtx applies to a
 * frame sent without parity bit generation), with Transmit without CRC.
 *
 * The answer is taken apart the same way: every 9 bits are a byte and its
 * parity bit, at @p rx and @p rx_par; fewer than 8 bits left over are a partial
 * last byte, in @p rx_last_bits (a 4-bit answer comes back as rx_len 1,
 * rx_last_bits 4). Eight bits left over are a byte whose parity bit never came:
 * -EBADMSG with ST25R3916_NFCA_DAMAGE_FRAMING (chosen). The chip's parity and
 * CRC reports and np_lb mean nothing in this mode and are not read; a bit
 * collision (I_col) is ST25R3916_NFCA_DAMAGE_COLLISION, with no position, as
 * the Collision display register covers only anticollision frames (DS12484
 * and DS13541 Table 68). Whether the chip raises I_col with no_rx_par set the
 * datasheets do not say (assumed: as in any other frame).
 *
 * Not with any other flag. At most ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES each
 * way, a partial last byte counted. The ISO14443A settings register is set
 * back to the standard frame of every other frame when the call returns.
 */
#define ST25R3916_NFCA_CALLER_PARITY BIT(4)

/**
 * @name Why an answer was damaged
 * Bits of st25r3916_nfca_frame.damage, written when st25r3916_nfca_transceive()
 * returns -EBADMSG. Every cause the chip reported is set, not only the first.
 * @{
 */
/** The chip found a CRC error, with ST25R3916_NFCA_RX_CRC. */
#define ST25R3916_NFCA_DAMAGE_CRC       BIT(0)
/**
 * A parity bit was wrong, or the first collision the chip found in an
 * anticollision frame was in a parity bit.
 */
#define ST25R3916_NFCA_DAMAGE_PARITY    BIT(1)
/**
 * The frame broke its format: a framing error that damaged the data, a last
 * byte without its parity bit, an answer of no bytes, an answer too short or
 * partial for its CRC, or an answer whose end the chip never reported.
 */
#define ST25R3916_NFCA_DAMAGE_FRAMING   BIT(2)
/** A bit collision in a frame without ST25R3916_NFCA_ANTICOLLISION. */
#define ST25R3916_NFCA_DAMAGE_COLLISION BIT(3)
/** @} */

/** One frame to a card and its answer. Buffers are borrowed for the call. */
struct st25r3916_nfca_frame {
	/** What to send. */
	enum st25r3916_nfca_tx kind;
	/** ST25R3916_NFCA_ flags. */
	uint32_t flags;
	/** Bytes to send; unused for REQA and WUPA. */
	const uint8_t *tx;
	/** Number of bytes at @p tx, counting a partial last byte. */
	size_t tx_len;
	/**
	 * Valid bits in the last byte sent, 1 to 7, in its low bits; 0 if the
	 * last byte is whole. Only with ST25R3916_NFCA_ANTICOLLISION or
	 * ST25R3916_NFCA_CALLER_PARITY.
	 */
	uint8_t tx_last_bits;
	/**
	 * ST25R3916_NFCA_CALLER_PARITY only: the parity bit sent after each
	 * whole byte at @p tx, bit (i % 8) of byte (i / 8) for byte i. May be
	 * NULL when @p tx has no whole byte; not read without the flag.
	 */
	const uint8_t *tx_par;
	/**
	 * How long to wait for the answer to start, in carrier periods
	 * (1/13.56 MHz): from the end of the transmission to the first edge of
	 * the answer. The chip detects a start four bit durations after that
	 * edge at the earliest, so its No-response timer is loaded with this
	 * wait plus ST25R3916_NFCA_RX_START_DETECT_FC, rounded up to the
	 * timer's step (see there for the assumption it rests on).
	 */
	uint32_t no_response_fc;
	/**
	 * How long after the frame is sent the receiver ignores the antenna, in
	 * carrier periods, rounded down to ST25R3916_NFCA_MASK_RX_STEP_FC; pass
	 * whole steps for a time that is not to be shortened. From
	 * ST25R3916_NFCA_MASK_RX_FC_MIN to ST25R3916_NFCA_MASK_RX_FC_MAX.
	 */
	uint32_t mask_rx_fc;
	/** Where the answer goes. */
	uint8_t *rx;
	/** Bytes available at @p rx. CRC bytes taken off the answer need no room. */
	size_t rx_cap;
	/**
	 * ST25R3916_NFCA_CALLER_PARITY only: where the parity bit received
	 * after each whole byte of the answer goes, laid out as @p tx_par; room
	 * for (@p rx_cap + 7) / 8 bytes. Bits for bytes the answer does not
	 * have are left as they were. Not read without the flag.
	 */
	uint8_t *rx_par;

	/** Out: bytes of the answer at @p rx, counting a partial last byte. */
	size_t rx_len;
	/** Out: valid bits in the last byte, 1 to 7, in its low bits; 0 if whole. */
	uint8_t rx_last_bits;
	/** Out: the chip saw a bit collision. Only with ST25R3916_NFCA_ANTICOLLISION. */
	bool collision;
	/**
	 * Out: whole bytes the chip counted before the collision, counted from
	 * the first bit of the frame sent, the bits sent included. Seen on the
	 * bench, 2026-11-17, on nrf54lm20dk/nrf54lm20b/cpuapp with an
	 * ST25R3916B: with two Type 2 tags stacked and the correlator's
	 * collision level lowered, the Collision display read byte 3, bit 1
	 * for SDD_REQ 93 20 in most rounds (rows col16, 13 of 20, and sdd16,
	 * 15 of 20; also sdd28, one of its two collision rounds, and the gain
	 * row rg1pm0, all 15 of its collision rounds), the first bit in which the two
	 * CL1 answers differ (88 04 .. against 88 02 .., least significant bit
	 * first), with the two bytes sent as bytes 0 and 1, and in the rest
	 * bytes 5 and 6 (5.3, 5.6, 6.6), later bits in which they differ, which
	 * no count from the answer's first bit could give. Not run on a chip:
	 * the next SDD_REQ after a collision (the split byte and its answer).
	 * The chip reports a position only for the answer to an anticollision
	 * command; after a collision in a longer answer the two counts are not
	 * valid; DS12484 and DS13541 Table 68 promise no valid position. Seen
	 * on the same bench: a damaged answer from one tag was reported by the
	 * chip with a collision position that fits the frame (byte 2, bit 1),
	 * which the stack takes as a collision between two tags and tries to
	 * resolve. It was seen only with a mask that ended too late (1024/fc
	 * to 1152/fc) and once in a row with the first-stage gain at 7 (rg1x7).
	 */
	uint8_t collision_bytes;
	/** Out: bits the chip counted before the collision in the byte after those. */
	uint8_t collision_bits;
	/**
	 * Out: ST25R3916_NFCA_DAMAGE_ bits, written on -EBADMSG only (the other
	 * out fields are not written then).
	 */
	uint8_t damage;
};

/**
 * @brief Set the chip up as an NFC-A reader at 106 kbit/s in both directions.
 *
 * Writes the mode, the bit rate and the NFC-A frame settings, and enables the
 * interrupts a frame needs. Does not touch the field. Call it after every
 * resume and before the first frame; a suspend masks the interrupts again.
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_nfca_setup(const struct device *dev);

/**
 * @brief Switch the field and the receiver on.
 *
 * Returns as soon as the chip has been told. The caller waits the time its
 * standard asks for before the first frame. The chip is not asked to look
 * for another reader's field first.
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_field_on(const struct device *dev);

/**
 * @brief Switch the field and the receiver off. The chip stays in Ready mode.
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_field_off(const struct device *dev);

/**
 * @brief Send one frame and receive the answer.
 *
 * The field must be on. Blocks until the answer is complete, the card stayed
 * silent for @p no_response_fc, or the chip reported an error. The call
 * waits twice, each wait bounded in software (bounds chosen, not chip
 * values):
 * - for the end of the transmission, at most Btx = (n + 2) x 2048 carrier
 *   periods + 10 ms, n the bytes sent (1 for REQA and WUPA);
 * - for the end of the answer or of the no-response time, at most Brx =
 *   (@p no_response_fc + ST25R3916_NFCA_RX_START_DETECT_FC) rounded up to
 *   the timer's step, at most 65535 x 4096 carrier periods, + 512 x 2048
 *   carrier periods (77.4 ms, the longest answer the FIFO holds) + 10 ms.
 * Each wait ends at most its bound rounded up to whole system ticks, plus two
 * ticks, after it starts. So the call returns within Btx + Brx + 6 system
 * ticks, plus the time of its own SPI transfers, at any tick rate.
 *
 * @param dev   Chip device.
 * @param frame The frame; its out fields are written on success only.
 *
 * @retval 0 if an answer of at least one byte was received. With
 *         ST25R3916_NFCA_ANTICOLLISION it may hold a collision; see the
 *         frame's out fields.
 * @retval -EINVAL if the frame is malformed: an unknown kind or flag; bytes,
 *         a partial last byte or any flag given with REQA or WUPA; no bytes
 *         for a data frame; a partial last byte without
 *         ST25R3916_NFCA_ANTICOLLISION, or that flag with a CRC flag;
 *         ST25R3916_NFCA_RX_CRC without ST25R3916_NFCA_TX_CRC;
 *         ST25R3916_NFCA_RX_SHORT without ST25R3916_NFCA_RX_CRC;
 *         ST25R3916_NFCA_CALLER_PARITY with another flag, without @p rx_par,
 *         or without @p tx_par for a frame with a whole byte;
 *         @p tx_last_bits above 7; @p no_response_fc of 0 or above
 *         ST25R3916_NFCA_NO_RESPONSE_FC_MAX; @p mask_rx_fc below
 *         ST25R3916_NFCA_MASK_RX_FC_MIN or above ST25R3916_NFCA_MASK_RX_FC_MAX;
 *         no room for an answer. Nothing was sent to the chip.
 * @retval -EMSGSIZE if the bytes to send do not fit the chip's FIFO (nothing
 *         was sent to the chip), or the answer does not fit the chip's FIFO
 *         or @p rx_cap. With ST25R3916_NFCA_CALLER_PARITY the limit each way
 *         is ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES.
 * @retval -ETIMEDOUT if no answer started within @p no_response_fc (the
 *         chip's timer ran out before it detected a start). Within
 *         ST25R3916_NFCA_RX_START_DETECT_FC of
 *         ST25R3916_NFCA_NO_RESPONSE_FC_MAX the timer is loaded with its
 *         longest count, 65535 x 4096 carrier periods, less than the wait
 *         plus the delay: an answer whose first edge comes in the last
 *         512 carrier periods of such a wait can then be -ETIMEDOUT.
 * @retval -EBADMSG if the answer was damaged: a CRC or parity error, a
 *         missing parity bit, a framing error that damaged the data, a
 *         collision without ST25R3916_NFCA_ANTICOLLISION, a collision the
 *         chip found first in a parity bit, an answer with no byte besides
 *         its CRC; or an answer whose end the chip never reported, which is
 *         when, at the end of Brx, the status registers show the start or
 *         the end of a reception or an error, or the No-response timer has
 *         stopped without running out.
 * @retval -ECANCELED if st25r3916_abort() was called by the holder of the
 *         chip (st25r3916_take()) and not cleared, before or during the
 *         waits. The call then sends Stop all activities, which ends the
 *         transmission or reception and stops both timers, and returns; the
 *         field stays as it was. A frame may have gone on air.
 * @retval -EIO on a bus error, or if the chip did not report the end of the
 *         transmission in time, or if at the end of Brx it shows no answer
 *         and its No-response timer is still running.
 *
 * What the call does with the chip, so that the frame on air is defined:
 *
 * - The chip adds a parity bit to every whole byte it sends and checks and
 *   removes the parity bits of the answer, except with
 *   ST25R3916_NFCA_CALLER_PARITY (see there), after which it does so again.
 * - Without ST25R3916_NFCA_RX_CRC the chip is told not to check a CRC, and
 *   the answer is returned as received. A partial last byte is then allowed
 *   in any frame and reported in @p rx_last_bits. With the flag, a partial
 *   last byte is -EBADMSG.
 * - The chip's anticollision frame setting is on for a frame with
 *   ST25R3916_NFCA_ANTICOLLISION and off for every other frame.
 * - The no-response time plus ST25R3916_NFCA_RX_START_DETECT_FC goes into
 *   the chip's No-response timer with the finer of its two steps that can
 *   hold it, not in its EMV mode. Within that much of
 *   ST25R3916_NFCA_NO_RESPONSE_FC_MAX the timer gets its longest count. The mask
 *   receive time goes into the chip's Mask receive timer in its
 *   ST25R3916_NFCA_MASK_RX_STEP_FC step, rounded down, so callers pass whole
 *   steps; it starts at the end of the transmission.
 * - An answer of no bytes at all is -EBADMSG.
 * - A framing error that, by the chip's report, left the data intact is not
 *   an error: the answer is returned.
 * - The chip is not asked to report the start of a reception, so that no
 *   interrupt has to be served while a short answer comes in.
 * - When several things went wrong the order is: bus error, then no answer,
 *   then an answer longer than the FIFO, then a damaged answer.
 * - The chip's FIFO limits a frame: at most ST25R3916_FIFO_SIZE bytes each
 *   way, counting the CRC bytes of the answer.
 */
int st25r3916_nfca_transceive(const struct device *dev, struct st25r3916_nfca_frame *frame);

/**
 * @brief Check that the chip on the bus is the one devicetree describes.
 *
 * Reads the IC identity register and compares its type code with the one of
 * the node's compatible. The revision code is not checked. Called first by
 * the power-on action; works in every operation mode of the chip, so a user
 * may call it to see that the chip answers. Thread only; one SPI transfer.
 *
 * @param dev Chip device.
 *
 * @retval 0 if the type code matches.
 * @retval -ENODEV if the chip reports another type code.
 * @retval -EIO on a bus error.
 */
int st25r3916_check_id(const struct device *dev);

/**
 * @brief Low-power card detection: wait in Wake-up mode for a change near the antenna.
 *
 * DS12484 section 4.2.5 (DS13541 section 4.2.4). Configures the Wake-up timer
 * control register for a measurement every 100 ms (wur 0, wut 000, Table 104,
 * the default; the ST25R3916B has the same registers, DS13541 Tables 103,
 * 105 and 115) with the amplitude and the phase measurement (wam, wph; Table
 * 103), each against an auto-averaged reference (am_ae, pm_ae; weight 4,
 * am_aew and pm_aew 00; the measurement that raises the interrupt left out
 * of the average, am_aam and pm_aam 0; Tables 105 and 109) and a difference
 * ST25R3916_WAKE_UP_DELTA that raises I_wam or I_wph (Table 64). Then enables
 * those two interrupts only, forgets older ones, and writes
 * Operation control with wu alone (Table 21; DS13541 Table 22): the chip leaves Ready mode, its
 * oscillator and field off, and measures on its RC oscillator. It waits for
 * I_wam or I_wph, @p timeout or the holder's abort mark (st25r3916_abort()),
 * whichever comes first, and leaves Wake-up mode through Power-down
 * (Operation control 0) and, unless the abort mark ended the wait, the
 * bring-up of a resume (reg_s toggled, the oscillator, Adjust regulators, on
 * the ST25R3916B the RC calibration):
 * the regulators were off, and the datasheet does not say that the
 * adjustment outlives that (DS12484 sections 4.2.11, 4.4.10). The wake-up registers are
 * written before Wake-up mode is entered and not during it (section 4.2.5).
 *
 * Before: the caller holds the chip, which is in Ready mode with its field
 * off. After: Ready mode as a resume leaves it (field off, the oscillator and
 * command interrupts the only ones enabled), so st25r3916_nfca_setup() must
 * run before the next frame. The auto-averaged
 * references: on the ST25R3916 they start from the first measurement after
 * power-up or Set default and are kept from one call to the next (DS12484
 * section 4.2.5); on the ST25R3916B they are measured anew at every entry, so
 * no wake-up comes before the second measurement of a call, and a card that
 * lies on the antenna when the call begins is not seen (DS13541 section
 * 4.2.4, "Auto-averaging and initialization of reference value").
 *
 * After -ECANCELED the chip is left in Power-down, quiet, and the bring-up is
 * owed: st25r3916_wake_up_finish() (or a resume of the device) must run
 * before the chip is used again (chosen: an abort ends the call within its
 * bound however long the oscillator takes to start).
 *
 * Thread only, never from an interrupt. Blocks for up to @p timeout, then,
 * unless aborted, for the bring-up of a resume (its oscillator, Adjust
 * regulators and RC calibration timeouts, 120 ms together), and a few SPI
 * transfers.
 *
 * @param dev     Chip device, ready.
 * @param timeout How long to wait in Wake-up mode; K_FOREVER allowed.
 *
 * @retval 0          A measurement differed from its reference: poll now.
 * @retval -EAGAIN    Nothing within @p timeout.
 * @retval -ECANCELED The abort mark was set, before or during the wait.
 * @retval -EIO       A bus error, a stuck IRQ line, or the bring-up failed
 *                    (the chip is then in Power-down); the chip may still be
 *                    in Wake-up mode if the write that leaves it failed.
 */
int st25r3916_wake_up_wait(const struct device *dev, k_timeout_t timeout);

/**
 * @brief The bring-up that st25r3916_wake_up_wait() owes after -ECANCELED.
 *
 * Brings the chip from Power-down back to Ready mode as a resume does, if a
 * Wake-up mode wait was aborted since the last bring-up; does nothing
 * otherwise. The abort mark is not looked at. Thread only; the caller holds
 * the chip. Blocks for the bring-up (120 ms at most, as above).
 *
 * @param dev Chip device, ready.
 *
 * @retval 0    Ready mode, or nothing was owed.
 * @retval -EIO The bring-up failed; the chip is in Power-down.
 */
int st25r3916_wake_up_finish(const struct device *dev);

/**
 * CHOSEN, not from a document, to be tuned on the bench: the difference of a
 * wake-up measurement from its reference that raises its interrupt, the
 * 4-bit am_d and pm_d (DS12484 Tables 105 and 109, which give no unit).
 */
#define ST25R3916_WAKE_UP_DELTA 2U

/*
 * One user at a time, and a way to cut a frame short.
 *
 * Two layers above may drive the chip: a backend of a stack, and a provider
 * of the frame-level radio interface. They must not use it at once. Each
 * takes the chip with st25r3916_take() before its first call and gives it
 * back with st25r3916_give(); the token is any address unique to the user,
 * such as its own mutable state. The holder and the abort mark are two
 * atomic words of the device's data; no lock is taken and nothing is sent to
 * the chip.
 *
 * The holder may also have a blocked st25r3916_nfca_transceive() return
 * early: st25r3916_abort() sets an abort mark and wakes the
 * thread waiting for the chip's interrupt. The mark belongs to the holder
 * that set it: a call naming a token that does not hold the chip changes
 * nothing, and taking or giving the chip clears the mark, so an abort meant
 * for one user can never cut short a frame of the next. The mark stays until
 * st25r3916_abort_clear(), st25r3916_give() or a new st25r3916_take().
 *
 * The reasoning, from how the chip is driven rather than from the chip: the
 * waits for the end of a transmission and of a reception are the only waits
 * of this layer that can last long (up to the No-response time a caller
 * gives), and both sleep on the semaphore the IRQ pin's callback gives. A
 * second giver of that semaphore wakes them without any bus access; the
 * waiting thread then sees the mark, sends Stop all activities itself and
 * returns. The other waits (oscillator, Adjust regulators, RC calibration)
 * are bounded by a few milliseconds and are never cut short.
 */

/**
 * @brief Take the chip for one user.
 *
 * Thread only; does not block, sends nothing.
 *
 * @param dev Chip device.
 * @param who The user's token; not NULL.
 *
 * @retval 0 if @p who holds the chip now, also if it held it already (the
 *         abort mark is then left as it is).
 * @retval -EBUSY if another user holds it.
 * @retval -EINVAL if @p who is NULL.
 */
int st25r3916_take(const struct device *dev, void *who);

/**
 * @brief Give the chip back.
 *
 * Thread only; does not block, sends nothing. Clears the abort
 * mark. Does nothing if @p who does not hold the chip.
 *
 * @param dev Chip device.
 * @param who The token given to st25r3916_take().
 */
void st25r3916_give(const struct device *dev, void *who);

/**
 * @brief Make a blocked or later st25r3916_nfca_transceive() or
 *        st25r3916_wake_up_wait() return -ECANCELED.
 *
 * Any thread or interrupt, once the device is initialised (device_is_ready());
 * does not block and makes no bus transfer. Sets the abort mark if @p who
 * holds the chip, then wakes a thread waiting for the chip's interrupt; with
 * another holder or none it does nothing but that wake-up, which the waiting
 * thread takes as spurious. The mark is sticky: every frame from then on
 * returns -ECANCELED once it waits, until st25r3916_abort_clear().
 *
 * @param dev Chip device.
 * @param who The holder's token.
 */
void st25r3916_abort(const struct device *dev, void *who);

/**
 * @brief Clear the abort mark.
 *
 * Thread only; does not block, sends nothing. Does nothing if
 * @p who does not hold the chip.
 *
 * @param dev Chip device.
 * @param who The holder's token.
 */
void st25r3916_abort_clear(const struct device *dev, void *who);

/**
 * @brief Take the chip through Power-down and back to Ready mode, held all along.
 *
 * The same steps as the device's suspend and resume actions (DS12484 section 4.2, Power-down and
 * Ready modes; DS13541 the same): interrupts masked and cleared, Operation control written to 0,
 * then the bring-up of a resume: en set, the oscillator waited for, Adjust regulators and, on the
 * ST25R3916B, Trigger RC calibration. The set-up the device's TURN_ON made is kept, as a suspend
 * and resume keeps it; the field is off after it. The holder keeps the chip the whole time, so that
 * no other user can take it in between, which a give, a suspend and a take cannot promise. It does
 * not change the device's power state as runtime PM counts it; the caller holds its own reference,
 * or runs without runtime PM.
 *
 * Thread only; blocks for the bring-up, 120 ms at most (the oscillator, Adjust regulators and RC
 * calibration timeouts together), and a few SPI frames.
 *
 * @param dev Chip device, ready.
 * @param who The token the caller gave to st25r3916_take().
 *
 * @retval 0       Ready mode again.
 * @retval -EINVAL if @p who is NULL.
 * @retval -EBUSY  if @p who does not hold the chip (another user does, or nobody); nothing is
 *                 sent.
 * @retval -EIO    A bus error, or the oscillator or a command did not report in time: the chip
 *                 is in Power-down with every interrupt masked, or in Ready mode if the
 *                 power-down failed, and the holder still holds it.
 */
int st25r3916_power_cycle(const struct device *dev, void *who);

/*
 * Reader frames of NFC-B, NFC-F and NFC-V (st25r3916_poll.c).
 *
 * NFC-B and NFC-F use the chip's own framing (DS12484 section 2.2.12 and
 * 2.2.13, DS13541 the same): SoF, EoF, the start and stop bits and CRC_B of
 * NFC-B, the preamble and Sync bytes of NFC-F are made and checked by the
 * chip; CRC_F is made and checked by this layer. NFC-V uses the Sub-carrier stream mode (DS12484
 * Table 23, om 1110b; DS13541 Table 24): the chip sends the FIFO's bits as modulation and stores
 * the sub-carrier it receives, and this layer codes and decodes the frame
 * itself (Digital 2.3 sections 9.1 to 9.4; ISO/IEC 15693-2:2019 clauses 7
 * and 8), the CRC_V included.
 *
 * NOT RUN ON A CHIP. The stream mode is used as this layer reads DS12484
 * section 4.5.10, Tables 29 (DS13541), 33 to 35 and 37; the points the
 * datasheets leave open are marked CHOSEN in st25r3916_poll.c and wait for
 * the stream-mode probe on the bench. The emulated chip shares that reading,
 * so its tests do not prove it.
 */

/** Poll technologies of st25r3916_poll_setup(). */
enum st25r3916_poll_tech {
	/** NFC-B, fc/128 both ways (106 kbit/s). */
	ST25R3916_POLL_B,
	/** NFC-F, fc/64 both ways (212 kbit/s). */
	ST25R3916_POLL_F212,
	/** NFC-F, fc/32 both ways (424 kbit/s). */
	ST25R3916_POLL_F424,
	/** NFC-V, 1 out of 4 coding, one sub-carrier, high data rate (26 kbit/s). */
	ST25R3916_POLL_V,
};

/**
 * @name Flags of struct st25r3916_poll_frame
 * @{
 */
/**
 * Send the EoD: CRC_B (the chip), CRC_F or CRC_V (this layer). For NFC-F
 * @c tx starts with the LEN byte (Digital 2.3 Figure 23), sent as given.
 */
#define ST25R3916_POLL_TX_CRC     BIT(0)
/** Check the answer's EoD and take it off. */
#define ST25R3916_POLL_RX_CRC     BIT(1)
/** NFC-V only: send an Isolated EoF Frame (Digital 2.3 section 9.3.2); @c tx is not read. */
#define ST25R3916_POLL_V_EOF_ONLY BIT(2)
/** Send only; whatever comes back is dropped. */
#define ST25R3916_POLL_NO_RX      BIT(3)
/** @} */

/**
 * Longest NFC-V frame, in bytes, the EoD included, either way: what the
 * coded frame leaves of the frame image, 4 bytes per byte and 12 bits of SoF
 * and EoF (st25r3916_poll.c, ST_V_FRAME_MAX): 127 with the whole FIFO.
 */
#define ST25R3916_POLL_V_FRAME_MAX ((ST25R3916_FRAME_IMAGE_SIZE * 8U - 12U) / 32U)

/*
 * Why an answer was damaged, st25r3916_poll_frame.damage: the NFC-A bits
 * ST25R3916_NFCA_DAMAGE_CRC, _FRAMING and _COLLISION keep their meaning; for
 * NFC-V a collision is a bit whose two sub-carrier halves were both loaded
 * or both unloaded (Digital 2.3 section 9.1.2; Activity 2.3 section 9.3.7,
 * Symbol 2).
 */

/** One reader frame of NFC-B, NFC-F or NFC-V and its answer. */
struct st25r3916_poll_frame {
	/** ST25R3916_POLL_ flags. */
	uint32_t flags;
	/** Bytes to send, without the EoD unless ST25R3916_POLL_TX_CRC is clear. */
	const uint8_t *tx;
	/** Number of bytes at @p tx, at least 1 unless ST25R3916_POLL_V_EOF_ONLY. */
	size_t tx_len;
	/**
	 * How long to wait for the answer to start, in carrier periods, from
	 * the end of the frame sent (for NFC-V the rising edge of its EoF,
	 * Digital 2.3 section 9.7.1.1). 1 to ST25R3916_NFCA_NO_RESPONSE_FC_MAX.
	 */
	uint32_t no_response_fc;
	/** Where the answer goes; NULL only with ST25R3916_POLL_NO_RX. */
	uint8_t *rx;
	/** Bytes available at @p rx; the EoD taken off needs no room. */
	size_t rx_cap;

	/** Out: bytes at @p rx. */
	size_t rx_len;
	/**
	 * Out, NFC-V only, with ST25R3916_NFCA_DAMAGE_COLLISION: the index of
	 * the first data bit that collided, bit 0 of byte 0 being 0.
	 */
	uint16_t coll_bit;
	/** Out: ST25R3916_NFCA_DAMAGE_ bits, written on -EBADMSG only. */
	uint8_t damage;
};

/**
 * @brief Set the chip up as a reader of one technology other than NFC-A.
 *
 * As st25r3916_nfca_setup(), for @p tech: mode, bit rates, the technology's
 * frame settings and the frame interrupts. The field is left as it is.
 *
 * @param dev  Chip device, resumed.
 * @param tech The technology and bit rate.
 *
 * @retval 0 on success.
 * @retval -EINVAL for an unknown @p tech.
 * @retval -EIO on a bus error.
 */
int st25r3916_poll_setup(const struct device *dev, enum st25r3916_poll_tech tech);

/**
 * @brief Send one frame of the technology set up last and receive the answer.
 *
 * As st25r3916_nfca_transceive(): same use of the abort mark, same returns.
 * Valid only after st25r3916_poll_setup() and with the field on.
 *
 * @param dev   Chip device.
 * @param frame The frame and, on return, its answer (its rx, rx_len and damage).
 *
 * @retval 0 on success; the answer is at @p rx.
 * @retval -EINVAL for a frame the flags or lengths rule out, or when no
 *         technology was set up with st25r3916_poll_setup() since the last
 *         st25r3916_nfca_setup().
 * @retval -EMSGSIZE when the frame does not fit the FIFO or the answer does
 *         not fit @p rx_cap.
 * @retval -ETIMEDOUT when no answer started in time.
 * @retval -EBADMSG for a damaged answer (@p damage says why).
 * @retval -ECANCELED after st25r3916_abort().
 * @retval -EIO on a bus error or a chip that stopped reporting.
 */
int st25r3916_poll_transceive(const struct device *dev, struct st25r3916_poll_frame *frame);

/*
 * Listen: the chip as an NFC-A passive target at 106 kbit/s (card
 * emulation), DS12484 and DS13541 section 4.2.14 (DS13541 numbers the same
 * unless given; tables DS12484 first). The chip answers collision resolution
 * itself from its passive target memory, up to SEL_RES (section 4.2.14:
 * "the complete anti-collision including SAK"); every frame after that is
 * the caller's. The calls block for SPI transfers and, where they wait for
 * the chip, are ended by st25r3916_abort() as a frame is.
 *
 * Questions for the bench, where the datasheets do not say (st25r3916_listen.c
 * gives the reasoning): which SENS_RES byte location 10 of the memory holds
 * ("SENS_RES2:1", Table 7, B Table 8); whether the chip sets the cascade bit of
 * SELR_L1 itself; where the chip places an answer the host is late with;
 * whether a frame the chip answered itself raises I_rxe as well as I_rxe_pta
 * (if it does, the SEL_REQ arrives as a frame and activation fails); the
 * passive target modulation resistances. tx_en stays off while listening:
 * with it the chip drives a field of its own (st25r3916_listen.c).
 *
 * CONFIG_NFC_STACK_ST25R3916_LISTEN_TRACE logs, at info level, the listen
 * registers after set-up and start, every interrupt word a wait takes, and
 * the registers again each second a wait goes without an event.
 */

/** Largest NFCID1 the chip presents: 7 bytes (nfc_id, DS12484 Table 36; DS13541 Table 37). */
#define ST25R3916_LISTEN_NFCID1_MAX 7

/** An NFC-A identity. */
struct st25r3916_listen_a {
	/** SENS_RES, byte 1 first as on air. */
	uint8_t sens_res[2];
	/** SEL_RES of the last cascade level, cascade bit clear. */
	uint8_t sel_res;
	/** 4 or 7. */
	uint8_t nfcid1_len;
	/** NFCID1, nfcid10 first. */
	uint8_t nfcid1[ST25R3916_LISTEN_NFCID1_MAX];
};

/**
 * @name What st25r3916_listen_wait() saw
 * @{
 */
/** The external field detector saw a field come (I_eon). */
#define ST25R3916_LISTEN_FIELD_ON    BIT(0)
/** It saw the field go (I_eof). */
#define ST25R3916_LISTEN_FIELD_OFF   BIT(1)
/** Selected from IDLE: the ACTIVE state (I_wu_a, Table 65). */
#define ST25R3916_LISTEN_ACTIVE      BIT(2)
/** Selected from HALT: the ACTIVE* state (I_wu_a*, Table 65). */
#define ST25R3916_LISTEN_ACTIVE_STAR BIT(3)
/** A frame was received (I_rxe); st25r3916_listen_read() takes it. */
#define ST25R3916_LISTEN_FRAME       BIT(4)
/** With it, a CRC, parity or hard framing error (I_crc, I_par, I_err1), also one read earlier. */
#define ST25R3916_LISTEN_DAMAGED     BIT(5)
/** NFC-F: the chip sent SENSF_RES by itself (I_wu_f, Table 65). */
#define ST25R3916_LISTEN_ACTIVE_F    BIT(6)
/** NFC-F: four unused time slot numbers left (I_sl_wl); st25r3916_listen_tsn_refill(). */
#define ST25R3916_LISTEN_SLOTS_LOW   BIT(7)
/** @} */

/** Where the passive target goes after a frame (st25r3916_listen_go()). */
enum st25r3916_listen_next {
	/** Stay, and arm the receiver for the next frame: Unmask receive data (4.4.6). */
	ST25R3916_LISTEN_RX_AGAIN,
	/** To IDLE: Go to sense (Table 13, B Table 14). */
	ST25R3916_LISTEN_SENSE,
	/** To HALT: Go to sleep (Table 13, B Table 14). */
	ST25R3916_LISTEN_SLEEP,
};

/**
 * @brief Set the chip up as an NFC-A passive target, not yet listening.
 *
 * Field and receiver off; Mode definition targ with ISO14443A passive
 * target mode, 106 kbit/s both ways; the passive target definition; the
 * listen interrupts enabled, all others masked. The Passive target
 * modulation register keeps the value it has (see st25r3916_listen.c).
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_setup_a(const struct device *dev);

/**
 * @brief Start presenting @p id. After st25r3916_listen_setup_a().
 *
 * @param dev Chip device.
 * @param id  The NFC-A identity.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p id is NULL or its NFCID1 is not 4 or 7 bytes.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_start_a(const struct device *dev, const struct st25r3916_listen_a *id);

/** An NFC-F identity: the 18 octets of struct nfcs_listen_f (rf.h). */
struct st25r3916_listen_f {
	/** System Code, most significant byte first; also RD. */
	uint8_t system_code[2];
	/** NFCID2. */
	uint8_t nfcid2[8];
	/** PAD0, PAD1, MRTI_check, MRTI_update, PAD2. */
	uint8_t pad[8];
};

/**
 * @brief Set the chip up as an NFC-F (FeliCa) passive target, not yet listening.
 *
 * As st25r3916_listen_setup_a(), with FeliCa passive target mode (Table 24,
 * om 0100b) at 212 or 424 kbit/s both ways and the automatic SENSF_RES on
 * (Table 32). The chip answers a SENSF_REQ whose System Code equals the one
 * presented or is FFFFh (Table 7 note 1), narrower than the match of rf.h.
 *
 * @param dev      Chip device.
 * @param rate_424 424 kbit/s (fc/32) instead of 212 (fc/64).
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_setup_f(const struct device *dev, bool rate_424);

/**
 * @brief Start presenting @p id. After st25r3916_listen_setup_f().
 *
 * @param dev Chip device.
 * @param id  The NFC-F identity.
 *
 * @retval 0 on success.
 * @retval -EINVAL if @p id is NULL.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_start_f(const struct device *dev, const struct st25r3916_listen_f *id);

/**
 * @brief Load the time slot numbers again, after ST25R3916_LISTEN_SLOTS_LOW.
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_tsn_refill(const struct device *dev);

/**
 * @brief Answer an NFC-F frame: @p tx is LEN and the payload; CRC_F added with @p crc.
 *
 * The guards of st25r3916_listen_send() but the reply window, which is NFC-A's.
 *
 * @param dev    Chip device.
 * @param tx     LEN and the payload.
 * @param tx_len Bytes at @p tx.
 * @param crc    CRC_F is added.
 *
 * @retval 0 once sent; otherwise as st25r3916_listen_send().
 */
int st25r3916_listen_send_f(const struct device *dev, const uint8_t *tx, size_t tx_len, bool crc);

/**
 * @brief CRC_F of @p len bytes (Digital 2.3 Req 8.4.1.7).
 *
 * @param buf The bytes.
 * @param len Bytes at @p buf.
 *
 * @return The CRC_F, most significant byte first on air.
 */
uint16_t st25r3916_listen_crc_f(const uint8_t *buf, size_t len);

/**
 * @brief Stop presenting: receiver, transmitter and field detector off.
 * The passive target mode stays set.
 *
 * @param dev Chip device.
 *
 * @retval 0 on success.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_off(const struct device *dev);

/**
 * @brief Whether the external field detector sees a field now (efd_o, Auxiliary display).
 *
 * @param dev     Chip device.
 * @param present Out: a field is seen.
 *
 * @retval 0 on success, @p present written.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_field(const struct device *dev, bool *present);

/**
 * @brief Wait for the next listen interrupts.
 *
 * @param dev     Chip device.
 * @param timeout How long to wait.
 * @param events  Out: ST25R3916_LISTEN_ bits, several at once possible; not 0 on success.
 *
 * @retval 0 on success.
 * @retval -EAGAIN if nothing came within @p timeout.
 * @retval -ECANCELED for the holder's abort mark.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_wait(const struct device *dev, k_timeout_t timeout, uint32_t *events);

/**
 * @brief Lend the chip layer's frame image for st25r3916_listen_read().
 *
 * The image is the buffer the chip layer builds poll frames in
 * (ST25R3916_FRAME_IMAGE_SIZE). It holds a listen frame only between
 * st25r3916_listen_read() and the end of the caller's copy of it, in the same
 * call: a call that sets up or runs a poll frame, reads another listen frame
 * or sends an NFC-F listen answer (st25r3916_listen_send_f(), which builds
 * the answer with its CRC_F in the image) overwrites it. Only the holder of
 * the chip may use it.
 *
 * @param dev  Chip device.
 * @param size Out: ST25R3916_FRAME_IMAGE_SIZE.
 *
 * @return The image.
 */
uint8_t *st25r3916_frame_image(const struct device *dev, size_t *size);

/**
 * @brief Take the frame of ST25R3916_LISTEN_FRAME from the FIFO, as received.
 *
 * A frame that ended with CRC_A still holds it (its last two bytes).
 *
 * @param dev       Chip device.
 * @param rx        Where it goes.
 * @param rx_cap    Bytes at @p rx.
 * @param len       Out: bytes, counting a partial last byte.
 * @param last_bits Out: valid bits of a partial last byte, or 0.
 *
 * @retval 0 on success.
 * @retval -EMSGSIZE if it does not fit @p rx_cap; nothing is read.
 * @retval -EIO on a bus error or an impossible FIFO status.
 */
int st25r3916_listen_read(const struct device *dev, uint8_t *rx, size_t rx_cap, size_t *len,
			  uint8_t *last_bits);

/**
 * @brief Answer the frame received: Transmit with or without CRC, and wait for its end.
 *
 * @param dev       Chip device.
 * @param tx        The bytes, a partial last one included.
 * @param tx_len    Bytes at @p tx, 1 to ST25R3916_FIFO_SIZE.
 * @param last_bits Valid bits of a partial last byte (a 4-bit ACK or NACK), or 0; not with
 *                  @p crc. Sent as ntx and nbtx with Transmit without CRC (DS13541 Table 71).
 * @param crc       The chip appends CRC_A.
 *
 * Not sent when stale (st25r3916_listen.c, the answer guards): later than
 * CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US after the IRQ pin rose for the
 * frame of the last ST25R3916_LISTEN_FRAME (the receiver is then armed
 * again), or with the field gone or a newer frame pending, which the next
 * st25r3916_listen_wait() reports. Without a frame reported since the last
 * answer, st25r3916_listen_go() or set-up, no reply window applies.
 *
 * @retval 0 once sent.
 * @retval -EINVAL for an answer outside these rules.
 * @retval -ETIMEDOUT not sent, stale as above; or the field went while it was on air (no end of
 *         transmission, efd_o 0 or I_eof): Stop all activities sent, and the next wait reports
 *         ST25R3916_LISTEN_FIELD_OFF.
 * @retval -ECANCELED for the holder's abort mark (Stop all activities sent).
 * @retval -EIO on a bus error, or no end of transmission in time with the field present.
 */
int st25r3916_listen_send(const struct device *dev, const uint8_t *tx, size_t tx_len,
			  uint8_t last_bits, bool crc);

/**
 * @brief Move the passive target, or arm its receiver again.
 *
 * @param dev  Chip device.
 * @param next Where it goes.
 *
 * @retval 0 on success.
 * @retval -EINVAL for an unknown @p next.
 * @retval -EIO on a bus error.
 */
int st25r3916_listen_go(const struct device *dev, enum st25r3916_listen_next next);

/** @} */

#endif /* NFC_STACK_DRIVERS_ST25R3916_H_ */
