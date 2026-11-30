/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.14 (listen), 4.3.1 (FIFO), 4.4.2,
 *          4.4.6, Tables 24 (B 25), 27 (B 28), 32 (B 33), 36 (B 37), 48 to 51, 69;
 *          DS12484 section 4.2.5, DS13541 section 4.2.4 (Wake-up mode), DS12484 Table 68;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3.2 (Short Frame), 6.3.4 (Bit
 *          Oriented SDD Frame), 6.3.3 (Standard Frame), 6.4 (CRC_A), Tables 7 and 8 (ALL_REQ,
 *          SENS_REQ), Tables 22 and 23 (FDT_A,LISTEN,MIN); DS12484 Table 27 and DS13541 Table 28
 *          (no_tx_par, no_rx_par, reader modes only); DS12484 and DS13541 section 4.4.5 (NFC
 *          field ON commands), Tables 14 (B 15) and 83
 */

/*
 * The radio provider (rf_provider.h) for the ST25R3916 and ST25R3916B: one
 * radio per enabled chip node, NFC-A poll at 106 kbit/s both ways, over the
 * chip layer's own calls (<nfc_stack/drivers/st25r3916.h>). This is the only
 * file of the radio layer that knows the chip.
 *
 * What it advertises: the RF tier for poll NFC-A, and for poll NFC-B
 * (106 kbit/s), NFC-F (212 and 424 kbit/s) and NFC-V through the chip
 * layer's st25r3916_poll_setup() and st25r3916_poll_transceive();
 * collision positions after an SDD frame and in an NFC-V answer; caller
 * parity in poll NFC-A; direct claim; low-power card detection (the chip's
 * Wake-up mode, st25r3916_wake_up_wait(): amplitude and phase measurement
 * every 100 ms against an auto-averaged reference); listen NFC-A at the RF
 * tier (the listen section below), with no caller parity in listen, which
 * the chip has in reader modes only (DS12484 section 4.5.6 Table 27,
 * DS13541 section 4.5.6 Table 28, footnote 1). No session handle.
 *
 * Without NFC_STACK_ST25R3916_LISTEN the listen operations are NULL and the
 * table has no listen tier, bit rate, identity size or feature; without
 * NFC_STACK_ST25R3916_WAKE_UP lpcd_wait is NULL and the table has no
 * low-power card detection (rf_provider.h: a NULL operation matches a zero
 * capability).
 *
 * NFC-B, NFC-F, NFC-V: the frame goes to the chip layer as it is, the CRC
 * flags becoming its EoD flags (for NFC-F tx starts with LEN, as rf.h has
 * it, sent as given with CRC_F made by the chip layer); NFCS_RF_ISOLATED_EOF
 * is the chip layer's Isolated EoF Frame; NFCS_RF_SPECIAL_FRAME is not
 * carried (rf.c refuses it before the provider). The wait is fwt_fc as given. NFC-V runs on the
 * chip's stream mode, which has not been run on a chip (the chip layer's header says what that
 * rests on).
 *
 * Mapping of struct nfcs_rf_frame onto struct st25r3916_nfca_frame:
 * - NFCS_RF_SHORT_FRAME: only the 7-bit SENS_REQ (26h) and ALL_REQ (52h) of
 *   Digital 2.3 Tables 8 and 7, which the chip makes itself (REQA, WUPA);
 *   any other short frame is -ENOTSUP before anything reaches the chip.
 * - NFCS_RF_SDD_FRAME: the chip's anticollision frame, the last byte partial
 *   where tx_bits is not a multiple of 8. The chip puts the answer's bits of
 *   the split byte at its upper bit positions; they are moved down so that
 *   the first bit received is bit 0 of rx[0]. A collision is -EBADMSG with
 *   NFCS_RF_RX_COLLISION, and its position, counted by the chip from the
 *   first bit sent, becomes an index into rx by taking tx_bits off.
 * - Standard frames: NFCS_RF_TX_CRC is Transmit with CRC. NFCS_RF_RX_CRC with
 *   it has the chip check and remove CRC_A, an answer of fewer than 8 bits
 *   coming back whole (ST25R3916_NFCA_RX_SHORT). NFCS_RF_RX_CRC alone has
 *   CRC_A checked and removed here: the chip layer takes a CRC check only
 *   with Transmit with CRC, so the answer is received whole and its last two
 *   bytes compared with the CRC_A of the rest (Digital 2.3 section 6.4).
 *   Then rx_cap must hold the two CRC_A bytes as well: a departure from
 *   rf.h, which says an EoD the radio removes needs no room.
 * - NFCS_RF_CALLER_PARITY: the chip layer's ST25R3916_NFCA_CALLER_PARITY,
 *   tx_par and rx_par passed as they are (both lay the parity bit of byte i
 *   at bit i % 8 of byte i / 8). rf.h's other rules for it (NFC-A, 106 kbit/s
 *   both ways, no CRC flag, whole bytes) are the dispatch layer's checks. The
 *   answer comes back with its bit count, a 4-bit answer as 4 bits with no
 *   parity bit; a collision is -EBADMSG with NFCS_RF_RX_COLLISION and no
 *   position. Such a frame carries at most
 *   ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES, 455 bytes, either way (the FIFO
 *   holds 9 bits per byte), below NFCS_RF_LIMIT_MAX_FRAME: that is
 *   NFCS_RF_LIMIT_MAX_FRAME_CALLER_PARITY. A longer one to send is
 *   -EMSGSIZE and is not sent, also with NFCS_RF_NO_RX.
 * - fwt_fc is the chip layer's no_response_fc, which adds the chip's own
 *   detection delay (ST25R3916_NFCA_RX_START_DETECT_FC, 512/fc) and rounds up
 *   to the timer's step: 64/fc up to 65535 steps, else 4096/fc (DS12484 and
 *   DS13541 Tables 49 to 51), so a wait is lengthened by less than 4096/fc
 *   besides the delay. Seen on the bench, nrf54lm20dk with an
 *   ST25R3916B: without the delay no REQA was answered, 20 of 20; with it
 *   every command was. A wait below
 *   RF_ST_FWT_FLOOR_FC is raised to it: the receiver is blind for the mask
 *   receive time, and no listener may answer earlier (FDT_A,LISTEN,MIN), so
 *   a shorter wait could only ever end in -ETIMEDOUT.
 * - NFCS_RF_NO_RX: the chip layer always listens, so the frame is sent with
 *   the shortest wait the chip takes and whatever comes back, or does not,
 *   is dropped; only -EIO and -ECANCELED are passed on.
 * - -EBADMSG: the chip layer's damage causes become NFCS_RF_RX_ bits; a
 *   first collision in a parity bit is a parity error, as the chip layer
 *   takes it (rf.h would report it as a collision at 8 x (i + 1)).
 *
 * Known departures from rf.h, besides the two above: the field goes on with
 * no initial RF collision avoidance (Activity 2.3 section 3.3), as the chip
 * layer does none; nfcs_rf_field(true) never returns -EAGAIN. The chip has
 * the means: the direct command NFC initial field ON with the external field
 * detector at its collision avoidance threshold (en_fd_c 01b), which waits
 * TIDT + n x TRFW (n from nfc_n), then raises I_cac and leaves the field off
 * if RFI1 sees another field, else sets tx_en and raises I_apon, then I_cat
 * after the guard time (DS12484 and DS13541 section 4.4.5, Tables 14 (B 15)
 * and 21 (B 22)). Not used yet: the threshold (Table 83 rfe_t) has not been
 * set or measured on a bench antenna, and a wrong one would refuse every
 * field on.
 *
 * Power: claim takes a runtime PM reference, release gives it back; without
 * runtime PM the chip stays in Ready mode with the field off between claims,
 * as the digital backend leaves it. chip_reset ends the listener, finishes a
 * Wake-up mode and switches the field off, best effort, then always takes the
 * chip through Power-down and back to Ready mode, regulators adjusted again (a
 * suspend and resume of the device with runtime PM, else
 * st25r3916_power_cycle()), and reads the identity.
 *
 * Bounds (rf_provider.h asks for them): claim takes at most one resume of the
 * chip layer (its oscillator, Adjust regulators and RC calibration timeouts,
 * 120 ms together) and two SPI transfers; chip_reset at most two (one owed by
 * an aborted Wake-up mode, one of the power cycle) and a few SPI transfers; release,
 * set_mode and reset a few SPI transfers, and after an aborted lpcd_wait
 * the bring-up of a resume as claim (the first of them to run does it).
 * lpcd_wait returns after its timeout
 * once the oscillator is back, normally within NFCS_RF_LIMIT_TRANSPORT_MS;
 * the chip layer's bound for the oscillator is 100 ms (a KNOWN DEPARTURE from
 * rf.h's bound should the oscillator be that slow).
 *
 * One user at a time: claim takes the chip in the chip layer
 * (st25r3916_take()). The digital backend reaches the chip through this
 * radio only; while a stack is started on it the radio refuses direct claims
 * (nfcs_rf_attach(), rf_provider.h). The abort mark of the chip layer is the
 * provider's wake object, for frames and for the Wake-up mode wait.
 * Transceive clears the mark before the frame and then reads the abort
 * flag; a mark that stops a frame while no abort is pending makes the frame
 * -ETIMEDOUT (chosen: the chip layer has stopped it, there is no time left
 * to wait, and the answer is lost as on air).
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>
#include <nfc_stack/rf.h>

#include "power.h"
#include "rf_provider.h"

LOG_MODULE_REGISTER(nfcs_l1_st25r3916, CONFIG_NFC_STACK_RF_ST25R3916_LOG_LEVEL);

/* SENS_REQ and ALL_REQ, 7-bit short frames. Digital 2.3 Tables 8 and 7. */
#define RF_ST_SENS_REQ   0x26U
#define RF_ST_ALL_REQ    0x52U
#define RF_ST_SHORT_BITS 7U
#define RF_ST_SHORT_MASK 0x7FU

/* CRC_A: two bytes, preset 6363h, low byte first. Digital 2.3 section 6.4 (Req 6.4.1.3). */
#define RF_ST_CRC_LEN    2U
#define RF_ST_CRC_PRESET 0x6363U

/*
 * Largest frame either way, NFC-A and NFC-B: NFC_STACK_RF_FRAME_MAX, at most
 * the 512-byte FIFO (DS12484 and DS13541 section 4.3.1). A frame sent with
 * CRC_A uses the FIFO for its data only; an answer received whole (no
 * NFCS_RF_RX_CRC) fills it to the last byte. KNOWN DEPARTURE from rf.h at the
 * limit of 512: the FIFO also holds the CRC_A of an answer checked with
 * NFCS_RF_RX_CRC, so such an answer is at most 510 bytes, and one of 511 or
 * 512 is -EMSGSIZE although the limit says 512.
 *
 * The radio keeps no frame buffer of its own: a frame received while
 * listening is read into the chip layer's frame image (st25r3916_frame_image(),
 * ST25R3916_FRAME_IMAGE_SIZE, this limit plus the CRC_A) and copied out in
 * the same call. The chip layer builds poll frames of NFC-V and NFC-F in the
 * same image; the two uses never overlap, because a poll mode set ends the
 * listen mode first (listen_end()) and the chip has one holder at a time.
 */
#define RF_ST_MAX_FRAME ((uint32_t)CONFIG_NFC_STACK_RF_FRAME_MAX)
BUILD_ASSERT(RF_ST_MAX_FRAME <= ST25R3916_FIFO_SIZE);

/* The caller-parity limit (the FIFO holds 9 bits per byte), below the frame limit. */
#define RF_ST_MAX_PARITY_BYTES                                                                     \
	((ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES < RF_ST_MAX_FRAME)                                \
		 ? ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES                                          \
		 : RF_ST_MAX_FRAME)

/*
 * TUNED ON THE BENCH, not from a document: the mask receive time, 768/fc,
 * 12 steps of ST25R3916_NFCA_MASK_RX_STEP_FC (DS12484 and DS13541 Table 48).
 * The value the digital backend gives every NFC-A frame; with it answers
 * were received clean on the bench, nrf54lm20dk with an
 * ST25R3916B, and damaged with a mask ending at 1024/fc. rf.h has no mask,
 * so one value serves every frame.
 *
 * Where the chip's Mask receive and No-response timers start ("end of EoF",
 * DS12484 section 4.2.7, DS13541 section 4.2.6) against Digital 2.3 Figure 8
 * (FDT_A,LISTEN from the end of the poller's last pause) the datasheets do
 * not say. Read as the end of the EoF's logic 0, an answer at
 * FDT_A,LISTEN,MIN starts 1044 + p fc after the timers start (p the pause,
 * about 27 to 41 fc); read as the end of its pattern Y, 916 + p fc. The
 * bench run above excludes the first reading. The mask ends before 916 fc
 * so that no on-time answer is hidden: a KNOWN DEPARTURE from Digital 2.3
 * Req 6.10.1.5, which ignores answers until FDT_A,LISTEN,MIN - 128 fc,
 * short by 20 + p fc under the second reading.
 */
#define RF_ST_MASK_RX_FC (12U * ST25R3916_NFCA_MASK_RX_STEP_FC)

/*
 * The shortest wait loaded: FDT_A,LISTEN,MIN after a last bit 1, 9 x 128/fc
 * + 84/fc (Digital 2.3 Tables 22 and 23, n = 9), the earliest a listener
 * answers after any frame. Above the mask, so an answer that starts then is
 * seen.
 */
#define RF_ST_FWT_FLOOR_FC (9U * 128U + 84U)
BUILD_ASSERT(RF_ST_FWT_FLOOR_FC > RF_ST_MASK_RX_FC);

/*
 * NFCS_RF_NO_RX: the shortest no-response time the chip layer takes (it
 * refuses 0), so that the call returns soon after the frame.
 */
#define RF_ST_NO_RX_WAIT_FC 1U

/*
 * CHOSEN, not from a document: NFCS_RF_LIMIT_TRANSPORT_MS. The chip layer
 * gives each wait 10 ms beyond the air time for SPI traffic and scheduling,
 * plus up to three system ticks (st25r3916_nfca_transceive(): the bound
 * rounded up to a tick, one tick added, and the deadline counted from the
 * last tick). 17 ms and three ticks: 20 ms at a 1 kHz tick or faster, as
 * before, and the ticks' share at a slower one.
 */
#define RF_ST_TICK_MS      DIV_ROUND_UP(MSEC_PER_SEC, CONFIG_SYS_CLOCK_TICKS_PER_SEC)
#define RF_ST_TRANSPORT_MS (17U + (3U * RF_ST_TICK_MS))

/* Constant configuration of one radio. */
struct rf_st_config {
	const struct device *chip;
};

/* Mutable state of one radio. */
struct rf_st_data {
	/* A runtime PM reference is held. */
	bool pm_held;
	/* A poll mode is set up: set_mode succeeded since the last claim, reset or failure. */
	bool mode_set;
	/*
	 * The field may be on: set by every field-on and by a field-off that
	 * failed, cleared by a field-off that succeeded. Clear from boot: the
	 * chip layer's init and resume leave the transmitter off (they write
	 * Operation control without tx_en). A field-off that would change
	 * nothing is not written, so a stack that claims and releases the radio
	 * around each poll sends the chip no more than the poll itself needs.
	 */
	bool field_maybe_on;
	/* The technology of that mode. */
	enum nfcs_tech tech;
	/* Its chip layer set-up when not NFC-A, for the poll mode set again after LPCD. */
	enum st25r3916_poll_tech poll;
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
	/* Listen (rf_st25r3916.c, listen section): the mode set is listen NFC-A. */
	bool listen_mode;
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	/* Its technology, NFC-A or NFC-F (listen section). */
	enum nfcs_tech listen_tech;
	/* NFC-F: at 424 kbit/s, else 212. */
	bool listen_424;
#endif
	/* An identity is presented. */
	bool listening;
	/* The remote field as last reported, and the activation. */
	bool field_present;
	bool activated;
	/* Chip layer events (ST25R3916_LISTEN_) read and not yet reported. */
	uint32_t pending;
#endif
};

static const struct device *chip_of(const struct nfcs_rf *rf)
{
	return ((const struct rf_st_config *)rf->config)->chip;
}

static struct rf_st_data *data_of(const struct nfcs_rf *rf)
{
	return rf->data;
}

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
static int listen_end(const struct nfcs_rf *rf);
static int listen_mode_set(const struct nfcs_rf *rf, enum nfcs_tech tech, enum nfcs_bitrate rate);
#else
/* No passive target mode: nothing to end, and the dispatch layer refuses a listen mode. */
static int listen_end(const struct nfcs_rf *rf)
{
	ARG_UNUSED(rf);
	return 0;
}

static int listen_mode_set(const struct nfcs_rf *rf, enum nfcs_tech tech, enum nfcs_bitrate rate)
{
	ARG_UNUSED(rf);
	ARG_UNUSED(tech);
	ARG_UNUSED(rate);
	return -ENOTSUP;
}
#endif

/* The bring-up that an aborted Wake-up mode wait owes; none is owed without that mode. */
static int wake_up_finish(const struct device *chip)
{
#ifdef CONFIG_NFC_STACK_ST25R3916_WAKE_UP
	return st25r3916_wake_up_finish(chip);
#else
	ARG_UNUSED(chip);
	return 0;
#endif
}

static int pm_get(const struct nfcs_rf *rf)
{
	struct rf_st_data *data = data_of(rf);
	int ret;

	if (data->pm_held) {
		return 0;
	}
	ret = nfcs_power_get(chip_of(rf));
	if (ret != 0) {
		LOG_DBG("power get: %d", ret);
		return -EIO;
	}
	data->pm_held = true;
	return 0;
}

/*
 * The record after a put that returned @p ret: given back on 0; on -EALREADY someone else gave
 * the reference back, so none is counted for the radio now; on another failure the reference
 * stays counted and is kept, for the next release. 0 or -EIO.
 */
static int pm_put_result(struct rf_st_data *data, int ret)
{
	if ((ret == 0) || (ret == -EALREADY)) {
		data->pm_held = false;
	}
	if (ret != 0) {
		LOG_DBG("power put: %d", ret);
		return -EIO;
	}
	return 0;
}

/* Give the reference back between two uses; the suspend may be delayed (power.h). */
static int pm_put(const struct nfcs_rf *rf)
{
	struct rf_st_data *data = data_of(rf);
	int ret;

	if (!data->pm_held) {
		return 0;
	}
	ret = nfcs_power_put(chip_of(rf));
	return pm_put_result(data, ret);
}

/* The same, with the suspend done before the call returns. */
static int pm_put_now(const struct nfcs_rf *rf)
{
	struct rf_st_data *data = data_of(rf);
	int ret;

	if (!data->pm_held) {
		return 0;
	}
	ret = nfcs_power_put_now(chip_of(rf));
	return pm_put_result(data, ret);
}

/* Switch the field off, unless it is known to be off. 0 or the chip layer's code. */
static int field_off(const struct nfcs_rf *rf)
{
	struct rf_st_data *data = data_of(rf);
	int ret;

	if (!data->field_maybe_on) {
		return 0;
	}
	ret = st25r3916_field_off(chip_of(rf));
	data->field_maybe_on = (ret != 0);
	return ret;
}

static int rf_st_claim(const struct nfcs_rf *rf)
{
	const struct device *chip = chip_of(rf);
	int ret;

	if (!device_is_ready(chip)) {
		LOG_DBG("claim: %s not ready", chip->name);
		return -ENODEV;
	}
	if (st25r3916_take(chip, rf->data) != 0) {
		LOG_DBG("claim: %s is in use by a stack", chip->name);
		return -EBUSY;
	}
	st25r3916_abort_clear(chip, rf->data);
	data_of(rf)->mode_set = false;

	ret = pm_get(rf);
	if (ret == 0) {
		ret = wake_up_finish(chip);
		if (ret == 0) {
			/* The chip answers (its identity, one read), and its field is off. */
			ret = st25r3916_check_id(chip);
		}
		if (ret == 0) {
			ret = field_off(rf);
		}
		if (ret != 0) {
			/* No release follows a failed claim: the reference goes back now. */
			LOG_DBG("claim: bring-up, identity or field off %d", ret);
			(void)pm_put_now(rf);
			ret = -EIO;
		}
	}
	if (ret != 0) {
		st25r3916_give(chip, rf->data);
		return ret;
	}
	LOG_DBG("claim: %s", chip->name);
	return 0;
}

static int rf_st_release(const struct nfcs_rf *rf)
{
	const struct device *chip = chip_of(rf);
	/*
	 * The suspend may be delayed: an attached stack's claim ends between two polls. A
	 * delayed suspend is finished by detach (rf_st_detach()), which nfcs_rf_detach() calls at
	 * a stop, and nfcs_rf_release() after any other claim.
	 */
	int ret = 0;

	data_of(rf)->mode_set = false;
	if (listen_end(rf) != 0) {
		ret = -EIO;
	}
	if ((wake_up_finish(chip) != 0) || (field_off(rf) != 0)) {
		LOG_DBG("release: bring-up or field off failed");
		ret = -EIO;
	}
	if (pm_put(rf) != 0) {
		ret = -EIO;
	}
	st25r3916_give(chip, rf->data);
	LOG_DBG("release: %s (%d)", chip->name, ret);
	return ret;
}

static int rf_st_set_mode(const struct nfcs_rf *rf, enum nfcs_rf_role role, enum nfcs_tech tech,
			  enum nfcs_bitrate tx_rate, enum nfcs_bitrate rx_rate)
{
	const struct device *chip = chip_of(rf);
	enum st25r3916_poll_tech poll = ST25R3916_POLL_B;
	int ret;

	/* The table admits the rates of each technology, in poll and in listen. */
	if (role == NFCS_RF_ROLE_LISTEN) {
		/* NFC-F: FeliCa passive target mode has one rate both ways (Table 26). */
		if ((tech == NFCS_TECH_F) && (tx_rate != rx_rate)) {
			LOG_DBG("set_mode: listen NFC-F at two rates");
			return -ENOTSUP;
		}
		return listen_mode_set(rf, tech, tx_rate);
	}
	if (listen_end(rf) != 0) {
		return -EIO;
	}

	/* NFC-F: the chip layer sets both directions alike. */
	if ((tech == NFCS_TECH_F) && (tx_rate != rx_rate)) {
		LOG_DBG("set_mode: NFC-F at two rates");
		return -ENOTSUP;
	}
	if (tech == NFCS_TECH_F) {
		poll = (tx_rate == NFCS_BITRATE_212) ? ST25R3916_POLL_F212 : ST25R3916_POLL_F424;
	} else if (tech == NFCS_TECH_V) {
		poll = ST25R3916_POLL_V;
	} else {
		/* NFC-A and NFC-B: the mode set above. */
	}

	/*
	 * Set again with the same technology, the mode leaves the field as it
	 * is (the chip layer's set-up does not touch the field); with no mode
	 * set before, or another technology, the field goes off first
	 * (rf_provider.h).
	 */
	if (wake_up_finish(chip) != 0) {
		return -EIO;
	}
	if (!data_of(rf)->mode_set || (data_of(rf)->tech != tech)) {
		ret = field_off(rf);
		if (ret != 0) {
			LOG_DBG("set_mode: field off %d", ret);
			return -EIO;
		}
	}
	data_of(rf)->mode_set = false;
	ret = (tech == NFCS_TECH_A) ? st25r3916_nfca_setup(chip) : st25r3916_poll_setup(chip, poll);
	if (ret != 0) {
		LOG_DBG("set_mode: setup %d", ret);
		return -EIO;
	}
	data_of(rf)->mode_set = true;
	data_of(rf)->tech = tech;
	data_of(rf)->poll = poll;
	st25r3916_abort_clear(chip, rf->data);
	LOG_DBG("set_mode: poll, technology %d", (int)tech);
	return 0;
}

static int rf_st_reset(const struct nfcs_rf *rf)
{
	const struct device *chip = chip_of(rf);
	int ret = listen_end(rf);

	if (ret == 0) {
		ret = wake_up_finish(chip);
	}
	if (ret == 0) {
		ret = field_off(rf);
	}

	st25r3916_abort_clear(chip, rf->data);
	data_of(rf)->mode_set = false;
	if (ret != 0) {
		LOG_DBG("reset: field off %d", ret);
		return -EIO;
	}
	return 0;
}

/*
 * The reset steps. Ending the listener, the bring-up owed by Wake-up mode and
 * the field off come first, best effort: a chip that does not answer them is
 * what this call is for (rf.h). Then, always, the one step that resets the
 * chip: the device suspended and resumed with runtime PM, else the chip layer's
 * power cycle with the chip held, both through Power-down and back to Ready
 * mode. Last the identity, as a claim reads it: the chip answers again.
 */
static int rf_st_chip_reset(const struct nfcs_rf *rf)
{
	const struct device *chip = chip_of(rf);
	int ret;

	data_of(rf)->mode_set = false;
	data_of(rf)->field_maybe_on = true;
	ret = listen_end(rf);
	if (wake_up_finish(chip) != 0) {
		ret = -EIO;
	}
	if (field_off(rf) != 0) {
		ret = -EIO;
	}
	if (ret != 0) {
		LOG_DBG("chip_reset: listen end, bring-up or field off failed; power cycle next");
	}
	if (IS_ENABLED(CONFIG_PM_DEVICE) && pm_device_runtime_is_enabled(chip)) {
		/* The suspend must happen now, whatever delay a release has. */
		ret = pm_put_now(rf);
		if (ret == 0) {
			ret = pm_get(rf);
		}
	} else {
		/* Power-down and Ready mode again, the chip held throughout. */
		ret = st25r3916_power_cycle(chip, rf->data);
	}
	if (ret == 0) {
		ret = st25r3916_check_id(chip);
	}
	if (ret != 0) {
		LOG_DBG("chip_reset: power cycle or identity %d", ret);
		return -EIO;
	}
	/* Power-down cleared tx_en, and the bring-up writes en alone (Table 21; B Table 22). */
	data_of(rf)->field_maybe_on = false;
	LOG_DBG("chip_reset: %s through Power-down", chip->name);
	return 0;
}

static int rf_st_field(const struct nfcs_rf *rf, bool on)
{
	int ret;

	if (on) {
		data_of(rf)->field_maybe_on = true;
		ret = st25r3916_field_on(chip_of(rf));
	} else {
		ret = field_off(rf);
	}
	if (ret != 0) {
		LOG_DBG("field %s: %d", on ? "on" : "off", ret);
		return -EIO;
	}
	LOG_DBG("field %s", on ? "on" : "off");
	return 0;
}

/* Move @p len bytes down by @p shift bits, in place: bit shift of rx[0] becomes bit 0. */
static void shift_down(uint8_t *buf, size_t len, uint8_t shift)
{
	for (size_t i = 0; i < len; i++) {
		uint8_t next = (i + 1U < len) ? buf[i + 1U] : 0U;

		buf[i] = (uint8_t)((buf[i] >> shift) | (next << (8U - shift)));
	}
}

static uint32_t status_of(uint8_t damage)
{
	uint32_t st = 0U;

	if ((damage & ST25R3916_NFCA_DAMAGE_CRC) != 0U) {
		st |= NFCS_RF_RX_CRC_ERR;
	}
	if ((damage & ST25R3916_NFCA_DAMAGE_PARITY) != 0U) {
		st |= NFCS_RF_RX_PARITY_ERR;
	}
	if ((damage & ST25R3916_NFCA_DAMAGE_FRAMING) != 0U) {
		st |= NFCS_RF_RX_FRAMING_ERR;
	}
	if ((damage & ST25R3916_NFCA_DAMAGE_COLLISION) != 0U) {
		st |= NFCS_RF_RX_COLLISION;
	}
	/* rf.h: a status bit with every -EBADMSG. */
	return (st != 0U) ? st : NFCS_RF_RX_FRAMING_ERR;
}

/* Build the chip layer's frame. -ENOTSUP for a short frame the chip cannot send. */
static int frame_map(const struct nfcs_rf_frame *in, struct st25r3916_nfca_frame *out,
		     uint8_t *scratch, uint8_t *scratch_par)
{
	bool no_rx = (in->flags & NFCS_RF_NO_RX) != 0U;

	*out = (struct st25r3916_nfca_frame){
		.kind = ST25R3916_NFCA_TX_DATA,
		.no_response_fc = no_rx ? RF_ST_NO_RX_WAIT_FC : MAX(in->fwt_fc, RF_ST_FWT_FLOOR_FC),
		.mask_rx_fc = RF_ST_MASK_RX_FC,
		.rx = no_rx ? scratch : in->rx,
		.rx_cap = no_rx ? 1U : in->rx_cap,
	};

	if ((in->flags & NFCS_RF_SHORT_FRAME) != 0U) {
		uint8_t v = in->tx[0] & RF_ST_SHORT_MASK;

		if (in->tx_bits == RF_ST_SHORT_BITS && v == RF_ST_SENS_REQ) {
			out->kind = ST25R3916_NFCA_TX_REQA;
		} else if (in->tx_bits == RF_ST_SHORT_BITS && v == RF_ST_ALL_REQ) {
			out->kind = ST25R3916_NFCA_TX_WUPA;
		} else {
			LOG_DBG("transceive: short frame %02xh of %u bits, only REQA and WUPA", v,
				(unsigned int)in->tx_bits);
			return -ENOTSUP;
		}
		return 0;
	}

	out->tx = in->tx;
	out->tx_len = DIV_ROUND_UP(in->tx_bits, 8U);
	if ((in->flags & NFCS_RF_CALLER_PARITY) != 0U) {
		if (out->tx_len > RF_ST_MAX_PARITY_BYTES) {
			LOG_DBG("transceive: caller parity frame of %u bytes",
				(unsigned int)out->tx_len);
			return -EMSGSIZE;
		}
		out->flags = ST25R3916_NFCA_CALLER_PARITY;
		out->tx_par = in->tx_par;
		out->rx_par = no_rx ? scratch_par : in->rx_par;
		return 0;
	}
	if ((in->flags & NFCS_RF_SDD_FRAME) != 0U) {
		out->flags = ST25R3916_NFCA_ANTICOLLISION;
		out->tx_last_bits = (uint8_t)(in->tx_bits % 8U);
		return 0;
	}
	if ((in->flags & NFCS_RF_TX_CRC) != 0U) {
		out->flags = ST25R3916_NFCA_TX_CRC;
		if (!no_rx && (in->flags & NFCS_RF_RX_CRC) != 0U) {
			out->flags |= ST25R3916_NFCA_RX_CRC | ST25R3916_NFCA_RX_SHORT;
		}
	}
	return 0;
}

/* Bits of an answer of @p len bytes whose last has @p last_bits valid bits (0: whole). */
static size_t answer_bits(size_t len, uint8_t last_bits)
{
	return (len - 1U) * 8U + ((last_bits != 0U) ? last_bits : 8U);
}

/* NFCS_RF_RX_CRC without NFCS_RF_TX_CRC: check and remove CRC_A here. */
static int crc_strip(struct nfcs_rf_frame *frame, size_t *len)
{
	uint16_t crc;

	if (frame->rx_bits < 8U) {
		/* No EoD below 8 bits (rf.h, rx_bits). */
		return 0;
	}
	if ((frame->rx_bits % 8U) != 0U || *len <= RF_ST_CRC_LEN) {
		LOG_DBG("transceive: %u bits cannot end in CRC_A", (unsigned int)frame->rx_bits);
		frame->rx_bits = 0U;
		frame->rx_status = NFCS_RF_RX_CRC_ERR;
		return -EBADMSG;
	}
	crc = crc16_ccitt(RF_ST_CRC_PRESET, frame->rx, *len - RF_ST_CRC_LEN);
	*len -= RF_ST_CRC_LEN;
	frame->rx_bits -= 8U * RF_ST_CRC_LEN;
	if (crc != sys_get_le16(&frame->rx[*len])) {
		/* rf.h: the answer stays at rx, rx_bits long, its EoD not counted. */
		LOG_DBG("transceive: CRC_A %04xh, received %04xh", crc,
			sys_get_le16(&frame->rx[*len]));
		frame->rx_status = NFCS_RF_RX_CRC_ERR;
		return -EBADMSG;
	}
	return 0;
}

/*
 * -ECANCELED from the chip layer with no abort pending: a mark that such an
 * abort left landed during the frame. The chip layer has stopped the frame
 * (Stop all activities), so there is no time left to wait; the answer is
 * lost, as on air.
 */
static int stale_mark(const struct nfcs_rf *rf, int ret)
{
	if ((ret == -ECANCELED) && !nfcs_rf_abort_pending(rf)) {
		st25r3916_abort_clear(chip_of(rf), rf->data);
		LOG_DBG("transceive: frame stopped by a mark with no abort pending");
		return -ETIMEDOUT;
	}
	return ret;
}

/* A frame of NFC-B, NFC-F or NFC-V, through the chip layer's poll frames. */
static int rf_st_transceive_bfv(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame)
{
	bool no_rx = (frame->flags & NFCS_RF_NO_RX) != 0U;
	struct st25r3916_poll_frame f = {
		.tx = frame->tx,
		.tx_len = frame->tx_bits / 8U,
		.no_response_fc = no_rx ? RF_ST_NO_RX_WAIT_FC : frame->fwt_fc,
		.rx = frame->rx,
		.rx_cap = frame->rx_cap,
	};
	int ret;

	if ((frame->flags & NFCS_RF_ISOLATED_EOF) != 0U) {
		f.flags |= ST25R3916_POLL_V_EOF_ONLY;
		f.tx = NULL;
		f.tx_len = 0U;
	}
	if ((frame->flags & NFCS_RF_TX_CRC) != 0U) {
		f.flags |= ST25R3916_POLL_TX_CRC;
	}
	if (no_rx) {
		f.flags |= ST25R3916_POLL_NO_RX;
	} else if ((frame->flags & NFCS_RF_RX_CRC) != 0U) {
		f.flags |= ST25R3916_POLL_RX_CRC;
	} else {
		/* No CRC check on the answer. */
	}

	ret = stale_mark(rf, st25r3916_poll_transceive(chip_of(rf), &f));
	switch (ret) {
	case 0:
		if ((data_of(rf)->tech == NFCS_TECH_B) && (f.rx_len > RF_ST_MAX_FRAME)) {
			/* NFC-B answers go straight to the caller; the advertised limit is kept. */
			LOG_DBG("transceive: answer of %u bytes", (unsigned int)f.rx_len);
			return -EMSGSIZE;
		}
		frame->rx_bits = f.rx_len * 8U;
		return 0;
	case -EBADMSG:
		frame->rx_status = status_of(f.damage);
		if (((f.damage & ST25R3916_NFCA_DAMAGE_COLLISION) != 0U) &&
		    (data_of(rf)->tech == NFCS_TECH_V)) {
			frame->coll_bit = f.coll_bit;
		}
		LOG_DBG("transceive: damaged answer, damage 0x%02x", f.damage);
		return ret;
	case -EINVAL:
	case -ETIMEDOUT:
	case -EMSGSIZE:
	case -ECANCELED:
	case -EIO:
		LOG_DBG("transceive: %d", ret);
		return ret;
	default:
		LOG_ERR("transceive: chip layer %d", ret);
		return -EIO;
	}
}

static int rf_st_transceive(const struct nfcs_rf *rf, struct nfcs_rf_frame *frame)
{
	const struct device *chip = chip_of(rf);
	bool sdd = (frame->flags & NFCS_RF_SDD_FRAME) != 0U;
	struct st25r3916_nfca_frame f;
	uint8_t scratch[1];
	uint8_t scratch_par[1];
	size_t len;
	int ret;

	/*
	 * A mark that an abort already cleared in the dispatch layer left
	 * behind (its flag cleared by set_mode, reset or claim before its
	 * abort() reached the chip layer) is dropped here; the flag is read
	 * after that, so a real abort in between is not lost (rf_provider.h,
	 * Abort).
	 */
	st25r3916_abort_clear(chip, rf->data);
	if (nfcs_rf_abort_pending(rf)) {
		return -ECANCELED;
	}

	if (data_of(rf)->tech != NFCS_TECH_A) {
		return rf_st_transceive_bfv(rf, frame);
	}

	ret = frame_map(frame, &f, scratch, scratch_par);
	if (ret != 0) {
		return ret;
	}

	ret = stale_mark(rf, st25r3916_nfca_transceive(chip, &f));
	/* The frame is dumped after the transmit, not before it
	 * (doc/architecture/run-context.md, timing rules).
	 */
	if (f.kind == ST25R3916_NFCA_TX_DATA) {
		LOG_HEXDUMP_DBG(frame->tx, f.tx_len, "tx");
	}

	if ((frame->flags & NFCS_RF_NO_RX) != 0U) {
		if (ret == -EIO || ret == -ECANCELED) {
			LOG_DBG("transceive: no answer due, %d", ret);
			return ret;
		}
		return 0;
	}

	switch (ret) {
	case 0:
		break;
	case -ETIMEDOUT:
		LOG_DBG("transceive: no answer");
		return ret;
	case -EBADMSG:
		frame->rx_status = status_of(f.damage);
		LOG_DBG("transceive: damaged answer, damage 0x%02x", f.damage);
		return ret;
	case -EMSGSIZE:
	case -ECANCELED:
	case -EIO:
		LOG_DBG("transceive: %d", ret);
		return ret;
	default:
		/* Every frame passed the chip layer's checks before; anything else is the chip's.
		 */
		LOG_ERR("transceive: chip layer %d", ret);
		return -EIO;
	}

	len = f.rx_len;
	frame->rx_bits = answer_bits(len, f.rx_last_bits);
	if (sdd && f.tx_last_bits != 0U) {
		/* The split byte's bits sit at its upper positions; the lower are not the answer's.
		 */
		frame->rx_bits -= f.tx_last_bits;
		shift_down(frame->rx, len, f.tx_last_bits);
		len = DIV_ROUND_UP(frame->rx_bits, 8U);
	}
	if ((frame->flags & (NFCS_RF_RX_CRC | NFCS_RF_TX_CRC)) == NFCS_RF_RX_CRC) {
		ret = crc_strip(frame, &len);
		if (ret != 0) {
			return ret;
		}
	}
	if (len > RF_ST_MAX_FRAME) {
		LOG_DBG("transceive: answer of %u bytes", (unsigned int)len);
		frame->rx_bits = 0U;
		return -EMSGSIZE;
	}
	LOG_HEXDUMP_DBG(frame->rx, len, "rx");

	if (sdd && f.collision) {
		uint32_t at = 8U * f.collision_bytes + f.collision_bits;

		if (f.collision_bits > 7U) {
			/* Not a bit position (DS12484 Table 68): the chip misbehaved. */
			LOG_ERR("transceive: collision bit count %u", f.collision_bits);
			return -EIO;
		}
		if (at < frame->tx_bits) {
			/*
			 * A position inside the bits sent is no collision of the
			 * answer: the datasheets do not promise a valid position
			 * and a framing error can be reported as a collision
			 * (DS12484 Table 68). Damage, without a position.
			 */
			LOG_DBG("transceive: collision at frame bit %u, inside the %u bits sent",
				at, (unsigned int)frame->tx_bits);
			frame->rx_status = NFCS_RF_RX_FRAMING_ERR;
			return -EBADMSG;
		}
		frame->rx_status = NFCS_RF_RX_COLLISION;
		frame->coll_bit = (uint16_t)(at - frame->tx_bits);
		LOG_DBG("transceive: collision at bit %u", frame->coll_bit);
		return -EBADMSG;
	}
	return 0;
}

#ifdef CONFIG_NFC_STACK_ST25R3916_WAKE_UP

/*
 * Low-power card detection: the chip layer's Wake-up mode (DS12484 section
 * 4.2.5, st25r3916_wake_up_wait()), then the poll mode that was set, set up
 * again (rf.h: the radio returns in it), since leaving Wake-up mode leaves the
 * frame interrupts masked. The field is off before and after (rf.h, the
 * dispatch layer checks it).
 */
static int rf_st_lpcd_wait(const struct nfcs_rf *rf, k_timeout_t timeout)
{
	const struct device *chip = chip_of(rf);
	int ret = st25r3916_wake_up_wait(chip, timeout);
	int err;

	/* Wake-up mode switched the transmitter off with everything else (Table 21). */
	data_of(rf)->field_maybe_on = false;
	if (ret == -ECANCELED) {
		/*
		 * The chip is in Power-down, quiet; the call that clears the
		 * abort (claim, release, set_mode, reset) brings it back
		 * (st25r3916_wake_up_finish()), so the abort's bound holds
		 * however long the oscillator takes.
		 */
		return ret;
	}
	err = (data_of(rf)->tech == NFCS_TECH_A) ? st25r3916_nfca_setup(chip)
						 : st25r3916_poll_setup(chip, data_of(rf)->poll);
	if (err != 0) {
		LOG_DBG("lpcd_wait: poll mode again: %d", err);
		return -EIO;
	}

	switch (ret) {
	case 0:
		LOG_DBG("lpcd_wait: a change near the antenna");
		return 0;
	case -EAGAIN:
	case -ECANCELED:
		return ret;
	default:
		LOG_DBG("lpcd_wait: %d", ret);
		return -EIO;
	}
}

#endif /* CONFIG_NFC_STACK_ST25R3916_WAKE_UP */

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN

/*
 * Listen, NFC-A at 106 kbit/s, over the chip layer's listen calls
 * (<nfc_stack/drivers/st25r3916.h>, "Listen"):
 * - set_mode(listen): field off, then st25r3916_listen_setup_a(); the same
 *   mode and rate again while listening changes nothing. A poll
 *   set_mode, release, reset and chip_reset after it stop the listener and
 *   set the chip up as a reader again (st25r3916_nfca_setup()), so that the
 *   passive target mode never outlives the listen mode.
 * - listen_start_a: st25r3916_listen_start_a(); a field already present
 *   (efd_o) is the first NFCS_RF_LISTEN_FIELD, since I_eon comes only on a
 *   change. SENS_RES and SEL_RES go to the chip as given:
 *   NFCS_RF_FEAT_LISTEN_EXACT_A (the chip sends its passive target memory,
 *   DS12484 section 4.2.14; ASSUMED to send it unchanged).
 *   NFCS_RF_LIMIT_NFCID1_MAX is 7 (nfc_id, DS12484 Table 36, DS13541 Table 37).
 * - Events, in this order when several came in one status read: the field
 *   coming, activation (I_wu_a, I_wu_a*), a frame, the field going. The
 *   field going while activated is NFCS_RF_LISTEN_DEACTIVATED first, then
 *   NFCS_RF_LISTEN_FIELD (rf.h). When the field went and came back in one
 *   read, efd_o says which came last.
 * - A frame: delivered only once activated (the chip answers collision
 *   resolution itself; DS12484 Table 69: in ACTIVE the host handles every
 *   command). Its CRC_A, checked by the chip, is taken off; a frame of fewer
 *   than 8 bits has none. A damaged frame, one too short for its CRC_A and a
 *   frame longer than rx_cap are dropped and the receiver armed again
 *   (Unmask receive data, DS12484 section 4.4.6); the last is -EMSGSIZE.
 * - No NFCS_RF_FEAT_LISTEN_AUTO_SLEEP: SLP_REQ arrives as data (Table 69:
 *   the MCU handles SLEEP/HALT); NFCS_RF_THEN_SLEEP and NFCS_RF_LISTEN_GO_SLEEP
 *   are Go to sleep, NFCS_RF_THEN_IDLE and NFCS_RF_LISTEN_GO_IDLE Go to
 *   sense, NFCS_RF_LISTEN_KEEP Unmask receive data.
 * - NFCS_RF_LIMIT_REPLY_US for NFC-A is the chip layer's reply window,
 *   CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US: the chip places an answer on
 *   the FDT grid itself ("Nominal FDT time is produced in logic", DS12484
 *   Table 32, DS13541 Table 33) but states no latest time for loading it, so
 *   st25r3916_listen_send() keeps one. Its -ETIMEDOUT (late, the field gone,
 *   a newer frame pending, or the field lost on air) is the provider's:
 *   nothing sent, the listener does not move, the session goes on (rf.h).
 *   NFC-F has none (0).
 * - No caller parity in listen: no_tx_par and no_rx_par are for reader modes
 *   only (DS12484 Table 27 note 1, DS13541 Table 28 note 1). No NFC-B listen
 *   (DS12484 Table 24 has none). NFC-F listen: rf_st_listen_start_f().
 */

#define RF_ST_LISTEN_FEATURES                                                                      \
	(BIT(NFCS_RF_FEAT_LISTEN_AUTO_SDD) | BIT(NFCS_RF_FEAT_LISTEN_EXACT_A) |                    \
	 BIT(NFCS_RF_FEAT_FIELD_INFO))

/* Stop listening and leave the chip a reader, if a listen mode was set. */
static int listen_end(const struct nfcs_rf *rf)
{
	struct rf_st_data *data = data_of(rf);
	int ret = 0;

	if (!data->listen_mode) {
		return 0;
	}
	data->listen_mode = false;
	data->listening = false;
	data->pending = 0U;
	if ((st25r3916_listen_off(chip_of(rf)) != 0) || (st25r3916_nfca_setup(chip_of(rf)) != 0)) {
		LOG_DBG("listen end failed");
		ret = -EIO;
	}
	return ret;
}

static int listen_mode_set(const struct nfcs_rf *rf, enum nfcs_tech tech, enum nfcs_bitrate rate)
{
	struct rf_st_data *data = data_of(rf);
	const struct device *chip = chip_of(rf);
	bool changed = !data->listen_mode;
	bool same_rate = true;
	int ret;

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	changed = changed || (data->listen_tech != tech);
	same_rate = (tech != NFCS_TECH_F) || (data->listen_424 == (rate == NFCS_BITRATE_424));
#else
	/* Only NFC-A is offered: the dispatch layer refuses another technology. */
	ARG_UNUSED(rate);
#endif
	if (!changed && same_rate && data->listening) {
		/*
		 * The mode as it is: the listener is left alone, as rf.h has it for
		 * anything but a change of role or technology, and as the dispatch
		 * layer records it. A rate change of NFC-F while listening still
		 * sets the chip up again, which stops the listener (KNOWN DEPARTURE).
		 */
		st25r3916_abort_clear(chip, rf->data);
		LOG_DBG("set_mode: listen, technology %d, as it is", (int)tech);
		return 0;
	}
	data->mode_set = false;
	data->listening = false;
	data->pending = 0U;
	if (changed && (field_off(rf) != 0)) {
		return -EIO;
	}
	data->listen_mode = true;
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	data->listen_tech = tech;
	data->listen_424 = (rate == NFCS_BITRATE_424);
	ret = (tech == NFCS_TECH_F) ? st25r3916_listen_setup_f(chip, rate == NFCS_BITRATE_424)
				    : st25r3916_listen_setup_a(chip);
#else
	ret = st25r3916_listen_setup_a(chip);
#endif
	if (ret != 0) {
		LOG_DBG("set_mode: listen setup failed");
		return -EIO;
	}
	st25r3916_abort_clear(chip, rf->data);
	LOG_DBG("set_mode: listen, technology %d", (int)tech);
	return 0;
}

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F

/*
 * NFC-F (FeliCa passive target mode, DS12484 Table 24 om 0100b): the chip
 * answers SENSF_REQ itself from the passive target memory (section 4.2.14:
 * "For NFC-F only the SENSF_REQ is handled by sending SENSF_RES"), when its
 * System Code is the one presented or FFFFh (Table 7 note 1): narrower than
 * rf.h's match, where FFh in one byte matches too (a departure). RD is the
 * System Code. NFCS_RF_LISTEN_ACTIVATED is the chip's SENSF_RES (I_wu_f);
 * each frame after it is LEN, the payload and CRC_F in the FIFO, CRC_F
 * checked here and taken off (as the reader side, st25r3916_poll.c, reads
 * the FIFO). The answer gets CRC_F here with NFCS_RF_TX_CRC. There is no
 * sleep state; NFCS_RF_THEN_IDLE and NFCS_RF_LISTEN_GO_IDLE end the
 * activation, and the chip answers the next SENSF_REQ again.
 */
static int rf_st_listen_start_f(const struct nfcs_rf *rf, const struct nfcs_listen_f *id)
{
	struct rf_st_data *data = data_of(rf);
	struct st25r3916_listen_f sid;
	bool present = false;

	(void)memcpy(sid.system_code, id->system_code, sizeof(sid.system_code));
	(void)memcpy(sid.nfcid2, id->nfcid2, sizeof(sid.nfcid2));
	(void)memcpy(sid.pad, id->pad, sizeof(sid.pad));
	if ((st25r3916_listen_start_f(chip_of(rf), &sid) != 0) ||
	    (st25r3916_listen_field(chip_of(rf), &present) != 0)) {
		LOG_DBG("listen start F failed");
		(void)st25r3916_listen_off(chip_of(rf));
		return -EIO;
	}
	data->listening = true;
	data->activated = false;
	data->field_present = false;
	data->pending = present ? ST25R3916_LISTEN_FIELD_ON : 0U;
	return 0;
}

#endif /* CONFIG_NFC_STACK_ST25R3916_LISTEN_F */

static int rf_st_listen_start_a(const struct nfcs_rf *rf, const struct nfcs_listen_a *id,
				uint32_t flags)
{
	struct rf_st_data *data = data_of(rf);
	struct st25r3916_listen_a sid = {
		.sens_res = {id->sens_res[0], id->sens_res[1]},
		.sel_res = id->sel_res,
		.nfcid1_len = id->nfcid1_len,
	};
	bool present = false;

	/* No caller parity is advertised, so the dispatch passes none. */
	ARG_UNUSED(flags);
	(void)memcpy(sid.nfcid1, id->nfcid1, id->nfcid1_len);
	if ((st25r3916_listen_start_a(chip_of(rf), &sid) != 0) ||
	    (st25r3916_listen_field(chip_of(rf), &present) != 0)) {
		LOG_DBG("listen start failed");
		(void)st25r3916_listen_off(chip_of(rf));
		return -EIO;
	}
	data->listening = true;
	data->activated = false;
	data->field_present = false;
	data->pending = present ? ST25R3916_LISTEN_FIELD_ON : 0U;
	return 0;
}

/* Take a frame from the FIFO into @p evt. 0: delivered; -EAGAIN: dropped; else an error. */
static int listen_frame(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt, bool damaged)
{
	struct rf_st_data *data = data_of(rf);
	const struct device *chip = chip_of(rf);
	size_t cap = 0U;
	uint8_t *img = st25r3916_frame_image(chip, &cap);
	size_t len = 0U;
	uint8_t last = 0U;
	size_t bits;
	int ret;

	if (!data->activated) {
		/* Not the caller's: before activation the chip handles every frame. */
		return -EAGAIN;
	}
	/* The frame as the FIFO held it, CRC_A or CRC_F included, in the chip layer's frame image.
	 */
	ret = damaged ? -EBADMSG : st25r3916_listen_read(chip, img, cap, &len, &last);
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	if (data->listen_tech == NFCS_TECH_F) {
		/*
		 * LEN, payload, CRC_F1 CRC_F2 (Digital 2.3 Req 8.4.1.6 to 8.4.1.8). LEN
		 * of a frame must be the number of its bytes, LEN counted, CRC_F not; else it is
		 * damaged like a frame whose CRC_F fails, dropped, the receiver armed again: the
		 * reader side does the same (st25r3916_poll.c); the listen cases of the conformance
		 * suite send frames of the right LEN.
		 */
		if (ret == 0 &&
		    ((last != 0U) || (len <= RF_ST_CRC_LEN) || (img[0] != (len - RF_ST_CRC_LEN)) ||
		     (st25r3916_listen_crc_f(img, len - RF_ST_CRC_LEN) !=
		      sys_get_be16(&img[len - RF_ST_CRC_LEN])))) {
			ret = -EBADMSG;
		}
		last = 0U;
	}
#endif
	if (ret == 0 && (last != 0U) && (len == 1U)) {
		/* Fewer than 8 bits: no CRC_A (Digital 2.3 section 6.4). */
		bits = last;
	} else if (ret == 0 && (last == 0U) && (len > RF_ST_CRC_LEN)) {
		bits = 8U * (len - RF_ST_CRC_LEN);
	} else if (ret == 0 || ret == -EBADMSG) {
		LOG_DBG("listen: damaged frame dropped (%u bytes, %u bits)", (unsigned int)len,
			last);
		return (st25r3916_listen_go(chip, ST25R3916_LISTEN_RX_AGAIN) == 0) ? -EAGAIN : -EIO;
	} else if (ret == -EMSGSIZE) {
		bits = SIZE_MAX;
	} else {
		return -EIO;
	}
	if ((bits == SIZE_MAX) || (DIV_ROUND_UP(bits, 8U) > evt->rx_cap)) {
		LOG_DBG("listen: frame longer than rx_cap dropped");
		return (st25r3916_listen_go(chip, ST25R3916_LISTEN_RX_AGAIN) == 0) ? -EMSGSIZE
										   : -EIO;
	}
	(void)memcpy(evt->rx, img, DIV_ROUND_UP(bits, 8U));
	evt->type = NFCS_RF_LISTEN_DATA;
	evt->rx_bits = bits;
	LOG_HEXDUMP_DBG(evt->rx, DIV_ROUND_UP(bits, 8U), "listen rx");
	return 0;
}

/* Report one pending event, if any. 0: reported; -EAGAIN: none left; else an error. */
static int listen_next(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt)
{
	struct rf_st_data *data = data_of(rf);
	uint32_t both = ST25R3916_LISTEN_FIELD_ON | ST25R3916_LISTEN_FIELD_OFF;
	bool off_first = false;
	int ret;

	if ((data->pending & both) == both) {
		bool present = false;

		if (st25r3916_listen_field(chip_of(rf), &present) != 0) {
			return -EIO;
		}
		off_first = present;
	}
	while (data->pending != 0U) {
		if (((data->pending & ST25R3916_LISTEN_FIELD_ON) != 0U) && !off_first) {
			data->pending &= ~ST25R3916_LISTEN_FIELD_ON;
			if (!data->field_present) {
				data->field_present = true;
				evt->type = NFCS_RF_LISTEN_FIELD;
				evt->field_present = true;
				return 0;
			}
			continue;
		}
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
		if ((data->pending & ST25R3916_LISTEN_SLOTS_LOW) != 0U) {
			data->pending &= ~ST25R3916_LISTEN_SLOTS_LOW;
			if (st25r3916_listen_tsn_refill(chip_of(rf)) != 0) {
				return -EIO;
			}
			continue;
		}
		if ((data->pending & ST25R3916_LISTEN_ACTIVE_F) != 0U) {
			data->pending &= ~ST25R3916_LISTEN_ACTIVE_F;
			if (data->activated) {
				/* SENSF_REQ again while activated: one activation. */
				continue;
			}
			data->activated = true;
			evt->type = NFCS_RF_LISTEN_ACTIVATED;
			return 0;
		}
#endif
		if ((data->pending & (ST25R3916_LISTEN_ACTIVE | ST25R3916_LISTEN_ACTIVE_STAR)) !=
		    0U) {
			data->pending &= ~(ST25R3916_LISTEN_ACTIVE | ST25R3916_LISTEN_ACTIVE_STAR);
			data->activated = true;
			evt->type = NFCS_RF_LISTEN_ACTIVATED;
			return 0;
		}
		if ((data->pending & ST25R3916_LISTEN_FRAME) != 0U) {
			bool damaged = (data->pending & ST25R3916_LISTEN_DAMAGED) != 0U;

			data->pending &= ~(ST25R3916_LISTEN_FRAME | ST25R3916_LISTEN_DAMAGED);
			ret = listen_frame(rf, evt, damaged);
			if (ret != -EAGAIN) {
				return ret;
			}
			continue;
		}
		data->pending &= ~ST25R3916_LISTEN_DAMAGED;
		if ((data->pending & ST25R3916_LISTEN_FIELD_OFF) != 0U) {
			if (data->activated) {
				/* The field went: deactivated first, the field event after. */
				data->activated = false;
				evt->type = NFCS_RF_LISTEN_DEACTIVATED;
				evt->to_sleep = false;
				return 0;
			}
			data->pending &= ~ST25R3916_LISTEN_FIELD_OFF;
			off_first = false;
			if (data->field_present) {
				data->field_present = false;
				evt->type = NFCS_RF_LISTEN_FIELD;
				evt->field_present = false;
				return 0;
			}
			continue;
		}
		/* Only FIELD_ON was left, held back behind a field-off. */
		off_first = false;
	}
	return -EAGAIN;
}

static int rf_st_listen_wait(const struct nfcs_rf *rf, struct nfcs_rf_listen_evt *evt,
			     k_timeout_t timeout)
{
	struct rf_st_data *data = data_of(rf);
	k_timepoint_t end = sys_timepoint_calc(timeout);
	uint32_t ev;
	int ret;

	for (;;) {
		ret = listen_next(rf, evt);
		if (ret != -EAGAIN) {
			return ret;
		}
		ret = st25r3916_listen_wait(chip_of(rf), sys_timepoint_timeout(end), &ev);
		if (ret != 0) {
			if (ret != -EAGAIN && ret != -ECANCELED) {
				LOG_DBG("listen wait: %d", ret);
				ret = -EIO;
			}
			return ret;
		}
		data->pending |= ev;
	}
}

static int listen_moved(const struct nfcs_rf *rf, enum st25r3916_listen_next next)
{
	if (next != ST25R3916_LISTEN_RX_AGAIN) {
		data_of(rf)->activated = false;
	}
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	if (data_of(rf)->listen_tech == NFCS_TECH_F) {
		/* No NFC-A states in FeliCa mode: the receiver is armed again (4.4.6). */
		next = ST25R3916_LISTEN_RX_AGAIN;
	}
#endif
	return (st25r3916_listen_go(chip_of(rf), next) == 0) ? 0 : -EIO;
}

/* The answer on air: the chip layer's NFC-F frame in listen NFC-F, else its NFC-A frame. */
static int listen_air(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	bool short_frame = (frame->flags & NFCS_RF_SHORT_FRAME) != 0U;

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	if (data_of(rf)->listen_tech == NFCS_TECH_F) {
		return st25r3916_listen_send_f(chip_of(rf), frame->tx, frame->tx_bits / 8U,
					       (frame->flags & NFCS_RF_TX_CRC) != 0U);
	}
#endif
	return st25r3916_listen_send(chip_of(rf), frame->tx, DIV_ROUND_UP(frame->tx_bits, 8U),
				     (uint8_t)(frame->tx_bits % 8U),
				     !short_frame && ((frame->flags & NFCS_RF_TX_CRC) != 0U));
}

static int rf_st_listen_send(const struct nfcs_rf *rf, const struct nfcs_rf_frame *frame)
{
	int ret;

	ret = listen_air(rf, frame);
	/* The frame is dumped after the answer is out
	 * (doc/architecture/run-context.md, timing rules).
	 */
	LOG_HEXDUMP_DBG(frame->tx, DIV_ROUND_UP(frame->tx_bits, 8U), "listen tx");
	if ((ret == -ECANCELED) || (ret == -ENOTSUP) || (ret == -ETIMEDOUT)) {
		/*
		 * -ENOTSUP: a short frame the provider refuses; -ETIMEDOUT: a stale answer the
		 * chip layer did not send (listen section). Nothing went out, no THEN_ move.
		 */
		return ret;
	}
	if (ret != 0) {
		LOG_DBG("listen send: %d", ret);
		return -EIO;
	}
	if ((frame->flags & NFCS_RF_THEN_SLEEP) != 0U) {
		return listen_moved(rf, ST25R3916_LISTEN_SLEEP);
	}
	if ((frame->flags & NFCS_RF_THEN_IDLE) != 0U) {
		return listen_moved(rf, ST25R3916_LISTEN_SENSE);
	}
	return 0;
}

static int rf_st_listen_skip(const struct nfcs_rf *rf, enum nfcs_rf_listen_next next)
{
	static const enum st25r3916_listen_next map[(size_t)NFCS_RF_LISTEN_GO_SLEEP + 1U] = {
		[NFCS_RF_LISTEN_KEEP] = ST25R3916_LISTEN_RX_AGAIN,
		[NFCS_RF_LISTEN_GO_IDLE] = ST25R3916_LISTEN_SENSE,
		[NFCS_RF_LISTEN_GO_SLEEP] = ST25R3916_LISTEN_SLEEP,
	};

	return listen_moved(rf, map[next]);
}

static int rf_st_listen_stop(const struct nfcs_rf *rf)
{
	struct rf_st_data *data = data_of(rf);

	data->listening = false;
	data->activated = false;
	data->pending = 0U;
	return (st25r3916_listen_off(chip_of(rf)) == 0) ? 0 : -EIO;
}

#endif /* CONFIG_NFC_STACK_ST25R3916_LISTEN */

/* Any thread or interrupt: no logging, no bus access. */
static void rf_st_abort(const struct nfcs_rf *rf)
{
	const struct device *chip = chip_of(rf);

	if (device_is_ready(chip)) {
		st25r3916_abort(chip, rf->data);
	}
}

/* Any thread: no bus access. */
static bool rf_st_ready(const struct nfcs_rf *rf)
{
	return device_is_ready(chip_of(rf));
}

/* A stop between two claims: finish a suspend that a delayed release left pending. */
static int rf_st_detach(const struct nfcs_rf *rf)
{
	int ret = nfcs_power_settle(chip_of(rf));

	if (ret != 0) {
		LOG_DBG("detach: settle %d", ret);
		return -EIO;
	}
	return 0;
}

static const struct nfcs_rf_api rf_st_api = {
	.ready = rf_st_ready,
	.detach = rf_st_detach,
	.claim = rf_st_claim,
	.release = rf_st_release,
	.set_mode = rf_st_set_mode,
	.reset = rf_st_reset,
	.chip_reset = rf_st_chip_reset,
	.field = rf_st_field,
	.transceive = rf_st_transceive,
#ifdef CONFIG_NFC_STACK_ST25R3916_WAKE_UP
	.lpcd_wait = rf_st_lpcd_wait,
#endif
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
	.listen_start_a = rf_st_listen_start_a,
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	.listen_start_f = rf_st_listen_start_f,
#endif
	.listen_wait = rf_st_listen_wait,
	.listen_send = rf_st_listen_send,
	.listen_skip = rf_st_listen_skip,
	.listen_stop = rf_st_listen_stop,
#endif
	.abort = rf_st_abort,
};

/*
 * Largest frames: NFC-B as NFC-A; NFC-F 255 bytes, the largest LEN (Digital
 * 2.3 Req 8.4.1.3), LEN counted, or what the frame image holds of it with
 * the CRC_F; NFC-V the chip layer's limit less the EoD.
 */
#define RF_ST_MAX_FRAME_F                                                                          \
	(((ST25R3916_FRAME_IMAGE_SIZE - RF_ST_CRC_LEN) < 255U)                                     \
		 ? (ST25R3916_FRAME_IMAGE_SIZE - RF_ST_CRC_LEN)                                    \
		 : 255U)
#define RF_ST_MAX_FRAME_V (ST25R3916_POLL_V_FRAME_MAX - RF_ST_CRC_LEN)

/*
 * What the two options leave out of the table (rf_provider.h: a NULL operation
 * matches a zero capability): the listen tier and its bit rate and identity
 * size, the listen features, and low-power card detection.
 */
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
#define RF_ST_LISTEN_TIER_A  NFCS_TIER_RF
#define RF_ST_LISTEN_RATES_A BIT((uint32_t)NFCS_BITRATE_106)
#define RF_ST_LISTEN_NFCID1  ST25R3916_LISTEN_NFCID1_MAX
#define RF_ST_LISTEN_FEAT    RF_ST_LISTEN_FEATURES
#else
#define RF_ST_LISTEN_TIER_A  0U
#define RF_ST_LISTEN_RATES_A 0U
#define RF_ST_LISTEN_NFCID1  0U
#define RF_ST_LISTEN_FEAT    0U
#endif
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN
#define RF_ST_REPLY_US_A ((uint32_t)CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US)
#else
#define RF_ST_REPLY_US_A 0U
#endif
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
#define RF_ST_LISTEN_TIER_F  NFCS_TIER_RF
#define RF_ST_LISTEN_RATES_F (BIT((uint32_t)NFCS_BITRATE_212) | BIT((uint32_t)NFCS_BITRATE_424))
#else
#define RF_ST_LISTEN_TIER_F  0U
#define RF_ST_LISTEN_RATES_F 0U
#endif
#ifdef CONFIG_NFC_STACK_ST25R3916_WAKE_UP
#define RF_ST_LPCD_FEATURE BIT(NFCS_RF_FEAT_LPCD)
#else
#define RF_ST_LPCD_FEATURE 0U
#endif

static const struct nfcs_rf_caps rf_st_caps = {
	.tiers = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_A] = NFCS_TIER_RF,
					 [NFCS_TECH_B] = NFCS_TIER_RF,
					 [NFCS_TECH_F] = NFCS_TIER_RF,
					 [NFCS_TECH_V] = NFCS_TIER_RF},
		  [NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = RF_ST_LISTEN_TIER_A,
					   [NFCS_TECH_F] = RF_ST_LISTEN_TIER_F}},
	.features = BIT(NFCS_RF_FEAT_DIRECT_CLAIM) | BIT(NFCS_RF_FEAT_COLLISION_POS) |
		    BIT(NFCS_RF_FEAT_POLL_CALLER_PARITY) | RF_ST_LPCD_FEATURE | RF_ST_LISTEN_FEAT,
	.max_frame = {[NFCS_TECH_A] = RF_ST_MAX_FRAME,
		      [NFCS_TECH_B] = RF_ST_MAX_FRAME,
		      [NFCS_TECH_F] = RF_ST_MAX_FRAME_F,
		      [NFCS_TECH_V] = RF_ST_MAX_FRAME_V},
	.nfcid1_max = RF_ST_LISTEN_NFCID1,
	.reply_us = {[NFCS_TECH_A] = RF_ST_REPLY_US_A},
	.transport_ms = RF_ST_TRANSPORT_MS,
	.fwt_fc_max = ST25R3916_NFCA_NO_RESPONSE_FC_MAX,
	.bitrates = {[NFCS_RF_ROLE_POLL] = {[NFCS_TECH_A] = BIT(NFCS_BITRATE_106),
					    [NFCS_TECH_B] = BIT(NFCS_BITRATE_106),
					    [NFCS_TECH_F] =
						    BIT(NFCS_BITRATE_212) | BIT(NFCS_BITRATE_424),
					    [NFCS_TECH_V] = BIT(NFCS_BITRATE_V_26)},
		     [NFCS_RF_ROLE_LISTEN] = {[NFCS_TECH_A] = RF_ST_LISTEN_RATES_A,
					      [NFCS_TECH_F] = RF_ST_LISTEN_RATES_F}},
	.max_frame_caller_parity = {[NFCS_TECH_A] = RF_ST_MAX_PARITY_BYTES},
};

/* One radio per enabled chip node, named for NFCS_RF_DT_GET(). */
#define RF_ST_DEFINE_NAMED(_name, _node_id)                                                        \
	static const struct rf_st_config _name##_config = {.chip = DEVICE_DT_GET(_node_id)};       \
	static struct rf_st_data _name##_data;                                                     \
	static struct nfcs_rf_state _name##_state;                                                 \
	const struct nfcs_rf _name = {                                                             \
		.api = &rf_st_api,                                                                 \
		.caps = &rf_st_caps,                                                               \
		.config = &_name##_config,                                                         \
		.data = &_name##_data,                                                             \
		.state = &_name##_state,                                                           \
		.session = false,                                                                  \
		.radio = NULL,                                                                     \
	};
#define RF_ST_DEFINE_EXPANDED(_name, _node_id) RF_ST_DEFINE_NAMED(_name, _node_id)
#define RF_ST_DEFINE(_node_id) RF_ST_DEFINE_EXPANDED(NFCS_RF_DT_NAME(_node_id), _node_id)

DT_FOREACH_STATUS_OKAY(st_st25r3916, RF_ST_DEFINE)
DT_FOREACH_STATUS_OKAY(st_st25r3916b, RF_ST_DEFINE)
