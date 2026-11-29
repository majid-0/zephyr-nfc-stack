/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.1.7 and 8.1.10.1 (events, interrupt
 *          clearing), 8.13.1, 8.13.2, 8.13.3, 8.13.4 to 8.13.8, 8.13.12 and 8.13.14 (NFCT),
 *          8.13.14.55 (FIELDPRESENT);
 *          NFC Forum Digital Protocol 2.3, sections 6.3.3 (Standard Frame, odd parity), 6.4
 *          (CRC_A), 6.9.1 (Table 21, SLP_REQ), 6.10.1 (Table 22, FDTA,LISTEN) and Appendix B.2
 *          (Table 109, nA,MIN);
 *          NFC Forum Activity 2.3, section 9.2.3.20 (SLP_REQ in technology detection)
 */

/*
 * The NFCT peripheral as an NFC-A listener; see <nfc_stack/drivers/nfct.h>.
 *
 * Who touches what. The interrupt handler reads the event registers whose
 * interrupt the driver enabled, writes 0 to every one it finds set, records
 * them in data->fired, notes the cycle count of an RXFRAMEEND and gives the
 * semaphore: an event register left at 1 keeps the interrupt line asserted
 * and the handler would be entered again at once (section 8.1.10.1). It makes
 * two more groups of register writes, both because the next frame cannot wait
 * for the owner thread: the next frame may start 86 us after the end of the
 * one before, and the receiver must be enabled by then (section 8.13.6).
 * - At SELECTED it does what selection needs before the reader's first
 *   command: automatic collision resolution off (only with
 *   CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n), the shortcuts of the
 *   selected state, the frame delay timeout of collision resolution cleared
 *   (section 8.13.8), with caller parity the receive frame configuration
 *   (section 8.13.6), and then the receiver armed (PACKETPTR, MAXLEN,
 *   ENABLERXDATA; section 8.13.6). No shortcut or PPI link goes from SELECTED
 *   to ENABLERXDATA (section 8.13.14.47), so the handler is the earliest place.
 * - At the STARTED of a transmission it sets MAXLEN back to the whole buffer
 *   for the receive the TXFRAMEEND_ENABLERXDATA shortcut starts: MAXLEN may
 *   change from STARTED on (section 8.13.4), and a 4-bit answer ends about
 *   50 us later.
 * - With CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON (the default), at AUTOCOLRESSTARTED it
 *   switches the TXFRAMEEND_ENABLERXDATA shortcut off: a damaged frame
 *   restarts collision resolution from ACTIVE_A, during which no unwanted
 *   shortcut may be on (section 8.13.8); with caller parity it also puts
 *   both frame configurations back to their reset values.
 * - With the field shortcut in use (data->act_short, see Field below), at
 *   every FIELDDETECTED and FIELDLOST it arms or clears the
 *   FIELDDETECTED_ACTIVATE shortcut (act_short_regs()), and when it arms it,
 *   it also sets collision resolution on, its frame delay window and, with
 *   caller parity, the frame configurations. That bit of SHORTS is the
 *   handler's: the owner thread keeps it as it is when it writes SHORTS while
 *   listening (go()), and decides it again itself only with the interrupts
 *   locked.
 * - With an activation delay, at a FIELDDETECTED in the sense mode it notes
 *   the cycle count and starts the delay timer.
 * Each is enabled by the owner thread through data->isr or its settings.
 * SELECTED comes only during collision resolution, when the owner thread
 * writes none of those registers, and the STARTED of a transmission only
 * while the owner thread waits for it. Everything else
 * happens in the owner thread, inside nfct_wait(), nfct_send() and the other
 * calls.
 *
 * Collision resolution. The peripheral answers ALL_REQ, SENS_REQ, SDD_REQ and
 * SEL_REQ itself and reports SELECTED (section 8.13.8). By default
 * (CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON) automatic collision resolution
 * stays on while selected (section 8.13.2, Figure 69 has the receive and
 * transmit states with it on): the driver triggers TASKS_GOIDLE or
 * TASKS_GOSLEEP directly, and a frame received with a CRC or parity error
 * restarts collision resolution and ends the selection (section 8.13.8).
 * This is the setting with which a reader found the emulated tag on an
 * nRF54LM20 DK. It holds with caller parity too: there the receive frame
 * configuration has the parity and CRC checks off, and on the bench a frame
 * with a wrong parity bit or a wrong CRC_A did not restart collision
 * resolution, while SLP_REQ took the peripheral to SLEEP_A and the reader's
 * ALL_REQ woke it in the same field (doc/status.md, "NFCT raw NFC-A card under
 * the ST25R3916"). A reader that sleeps each card and wakes it with ALL_REQ
 * before it selects it, as the digital backend does, needs that.
 * The alternative (=n) switches it off at SELECTED, which
 * section 8.13.8 allows in ACTIVE_A, so that a damaged frame is dropped and
 * the listener stays selected; SLP_REQ then reaches the driver as a frame.
 * The way back is through the state tasks: the setting may be made only
 * while the peripheral is not activated (section 8.13.14.71), and with
 * collision resolution off there is no IDLE or SLEEP_A state and no GOIDLE
 * or GOSLEEP (section 8.13.2, Figure 70). So for every way back to idle or
 * sleep (SLP_REQ, an answer with NFCT_SEND_THEN_*, nfct_skip()) the driver
 * triggers TASKS_SENSE, writes the setting Enabled, triggers TASKS_ACTIVATE
 * with the crystal oscillator still running (section 8.13.1) and then
 * TASKS_GOIDLE or TASKS_GOSLEEP (Figure 69), from where the peripheral
 * answers the next SENS_REQ or ALL_REQ itself. TASKS_ACTIVATE only when
 * FIELDPRESENT, read before TASKS_SENSE while still activated (section
 * 8.13.14.55), showed a field; otherwise the way back ends in the sense mode,
 * is reported as a field loss, and activation waits for the next
 * FIELDDETECTED. A field that goes between that read and TASKS_ACTIVATE (register
 * writes and the poll for Disabled, up to 1 ms) still leaves the peripheral in
 * RampUp (doc/status.md). With the alternative, caller parity and the
 * FIELDDETECTED_ACTIVATE shortcut (see Field below) the way back triggers no TASKS_ACTIVATE at all:
 * it is the suspected way into a RampUp that lasted on the bench (doc/status.md, "NFCT without a
 * field"; which activation it was is not read). It ends in the sense mode, reported as a field
 * loss, and the reader's next field activates it; a reader that keeps its field on across the way
 * back, as the digital backend does between its SLP_REQ and the ALL_REQ of the activation, does
 * not see the card until it switches the field off and on. Why no reader found a plain tag with the
 * alternative on an nRF54LM20 DK, through TASKS_SENSE and TASKS_ACTIVATE, is still not known.
 *
 * Field. Listening starts in the sense mode (TASKS_SENSE), and a FIELDDETECTED
 * there activates the peripheral: the peripheral is never activated without a
 * field. With the crystal oscillator held and no activation delay (the default)
 * the FIELDDETECTED_ACTIVATE shortcut does it, which section 8.13.1 allows when
 * the oscillator runs in the sense mode: no thread stands between the field and
 * the activation, so a field that goes before the owner thread wakes cannot
 * leave an activation without a field behind. The shortcut is on only in the
 * sense mode (no unwanted shortcut during collision resolution, 8.13.8): the
 * interrupt handler clears it at the FIELDDETECTED of an activation and arms it
 * again at the FIELDLOST that ends in the sense mode, with the settings activation
 * takes; the owner thread reads NFCTAGSTATE to tell whether the shortcut
 * activated and triggers TASKS_ACTIVATE itself only on the way back of the
 * alternative CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n without caller parity
 * (see Collision resolution above; without the shortcut, "Otherwise" below, with
 * caller parity too). go() keeps the shortcut as the handler left it in its own
 * SHORTS write and makes the handler's decision again at its end, and a
 * field loss that the owner thread sees after a new selection keeps that
 * selection (selected_again()). A field that comes back
 * before the shortcut is armed again (within the handler's microseconds after a
 * FIELDLOST, or between TASKS_SENSE and the arming on a way back without a
 * field) is not seen until it goes and comes again. Otherwise
 * (CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD, or an activation delay) the owner thread triggers
 * TASKS_ACTIVATE at FIELDDETECTED. Activated with none, it stays in RampUp and no task,
 * TASKS_DISABLE included, takes it out until a field comes (doc/status.md, "NFCT without a field"),
 * so it could not be stopped. The cost: the sense mode does not report a field that is present when
 * it starts (section 8.13.2), so a reader whose field is already on is seen once it switches the
 * field off and on again. The FIELDLOST_SENSE shortcut puts the peripheral in its sense mode
 * whenever the field goes. The crystal oscillator must run before activation
 * (section 8.13.1): with CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD it is requested
 * at each FIELDDETECTED and released at each FIELDLOST; without it, it is
 * requested when listening starts and held until it stops, so that activation
 * never waits for its start-up. A FIELDDETECTED that comes again after
 * activation (section 8.13.2) is ignored.
 *
 * Activation delay (bench candidate, CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US,
 * 0 by default, from a behaviour report of a working setup; applied where
 * nfct_hw_activate_delay_us() says so). The handler notes the cycle count of
 * a FIELDDETECTED in the sense mode and starts a k_timer; when it expires it
 * gives the semaphore, and the owner thread triggers TASKS_ACTIVATE once the
 * delay has passed. The same delay after TASKS_ACTIVATE the owner reads
 * FIELDPRESENT (valid in the activated state, section 8.13.14.55); a field
 * that is not present then, or a FIELDLOST that came in between, is handled
 * as a field loss after TASKS_SENSE. Field events between detection and the
 * re-check are not acted on. The k_timer never ends early; it ends up to one
 * system tick late, plus the owner thread's wake-up.
 *
 * Frame delay window. FRAMEDELAYMAX is its reset value, 4096 carrier periods
 * (section 8.13.14.57), whenever the listener is not selected: the peripheral
 * answers collision resolution itself at FRAMEDELAYMIN, and the frame delay
 * timer of a command it does not answer (a SLP_REQ, which Activity 2.3 section
 * 9.2.3.20 has a poller send after the first SENS_RES) then ends in the
 * FRAMEDELAYTIMEOUT error that section 8.13.8 describes, about 0.3 ms later
 * and before the reader's next command. The handler writes the window of the
 * selected state (NFCT_FRAME_DELAY_MAX_FC) at SELECTED, when the peripheral
 * has sent its last answer of collision resolution and before any STARTTX of
 * the driver (section 8.13.7: only before STARTTX). Every way out writes the
 * reset value back: the state tasks, the field loss, and AUTOCOLRESSTARTED
 * when collision resolution restarts by itself after a damaged frame. That
 * last write is made in the handler when the restart is reported; no other
 * event tells of it. Bench finding behind this (doc/status.md):
 * with the largest window from listen start on, no FRAMEDELAYTIMEOUT came
 * after the SLP_REQ, and the answers after it were not taken by the readers.
 *
 * Frames. One buffer serves both directions: PACKETPTR points at it all the
 * time. A frame to send is copied there, MAXLEN set to its size (section
 * 8.13.5) and STARTTX triggered; after STARTED, MAXLEN goes back to the whole
 * buffer for the receive that the TXFRAMEEND_ENABLERXDATA shortcut starts when
 * the frame ends (sections 8.13.4, 8.13.6). The frame timing controller runs
 * in WindowGrid mode, so an answer starts on the NFC-A bit grid between
 * FRAMEDELAYMIN and FRAMEDELAYMAX (section 8.13.7).
 *
 * Caller parity (NFCT_LISTEN_CALLER_PARITY). The peripheral can only switch
 * parity on or off (TXD.FRAMECONFIG, RXD.FRAMECONFIG; sections 8.13.5,
 * 8.13.6), so the caller's parity bits travel as data: with parity and CRC
 * off, each byte and its parity bit are 9 data bits of the frame, least
 * significant data bit first and the parity bit last (Digital 2.3 section
 * 6.3.3; datasheet section 8.13.4 for the bit order in RAM). The driver
 * packs them into the buffer before STARTTX and unpacks a received frame
 * after RXFRAMEEND. Collision resolution keeps its standard frames: the
 * receive configuration changes in the interrupt handler at SELECTED, before
 * it arms the receiver, and both configurations go back to their reset
 * values on every way back: before the state tasks of every move to the idle
 * or sleep state, when the field goes, and at a restart of collision
 * resolution.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/irq.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/nfct.h>

#include "nfct_hw.h"

LOG_MODULE_REGISTER(nfcs_l0_nfct, CONFIG_NFC_STACK_NFCT_LOG_LEVEL);

#if defined(CONFIG_NFC_PLATFORM)
#error "NFC_STACK_NFCT and Nordic's NFC platform library (NFC_PLATFORM) both drive the NFCT"
#endif

/*
 * FRAMEDELAYMIN: nA,MIN = 9 bit durations of 128/fc (Digital 2.3 Table 109
 * and section 6.10.1, Table 22); the peripheral adds the 20/fc or 84/fc of
 * the last bit itself (datasheet section 8.13.7). Also the register's reset
 * value, 0x480 (section 8.13.14.56).
 */
#define NFCT_FRAME_DELAY_MIN_FC (9U * 128U)

/* One bit duration at 106 kbit/s, in carrier periods (Digital 2.3 section 6.10.1, Table 22). */
#define NFCT_BIT_FC 128U

/* SLP_REQ, Digital 2.3 section 6.9.1, Table 21. */
#define SLP_REQ_0     0x50U
#define SLP_REQ_1     0x00U
/* CRC_A of SLP_REQ, 50h 00h, LSByte first (Digital 2.3 section 6.4). */
#define SLP_REQ_CRC_0 0x57U
#define SLP_REQ_CRC_1 0xCDU
/* SLP_REQ with its CRC_A: 4 bytes. */
#define SLP_REQ_LEN   4U

/* A byte and its parity bit with caller parity: 9 bits on air (Digital 2.3 section 6.3.3). */
#define GROUP_BITS 9U
BUILD_ASSERT((GROUP_BITS * NFCT_RAW_MAX_FRAME) <= (8U * NFCT_MAXLEN_MAX),
	     "a frame of NFCT_RAW_MAX_FRAME bytes with caller parity fits MAXLEN");

/* CRC_A bytes the peripheral writes after a received frame (section 8.13.4). */
#define CRC_A_LEN 2U

/*
 * Polls of NFCTAGSTATE after a state task, 10 us apart, 1 ms in all: from Idle and from the
 * sense mode TASKS_DISABLE read Disabled at the first poll (doc/status.md, "NFCT without a
 * field"); from RampUp no wait helped, so a longer one would not either.
 */
#define DISABLE_POLLS   100U
#define DISABLE_POLL_US 10U

/* data->isr: the handler's work at SELECTED, at the STARTED of a transmission, and done. */
#define ISR_SELECT    0
#define ISR_TX        1
#define ISR_SEL_HW    2
/* The handler notes the time of the next FIELDDETECTED and starts the delay timer. */
#define ISR_FIELD_ARM 3
/* It did: data->field_cyc holds that time. */
#define ISR_FIELD_CYC 4
/* FRAMEDELAYMAX holds the window of the selected state (selected_regs()). */
#define ISR_WINDOW    5

#define KEEP_AUTOCOLRES IS_ENABLED(CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON)
#define CLOCK_PER_FIELD IS_ENABLED(CONFIG_NFC_STACK_NFCT_CLOCK_PER_FIELD)

/*
 * Bench trace (CONFIG_NFC_STACK_NFCT_TRACE): info lines from the owner thread
 * only. The handler records each event bitmap it saw in a ring that the owner
 * thread prints, so that no logging runs in the handler.
 */
#define TRACE(...)                                                                                 \
	do {                                                                                       \
		if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_TRACE)) {                                     \
			LOG_INF(__VA_ARGS__);                                                      \
		}                                                                                  \
	} while (false)

/* Entries of the handler's bitmap ring (a power of two, chosen). */
#define TRACE_RING 16U

/*
 * The record of the bench trace: every state task with the path that triggered it, and every
 * field event the owner thread handled, with the cycle count, NFCTAGSTATE and FIELDPRESENT.
 * Kept in RAM by the owner thread and printed only when TASKS_DISABLE does not reach Disabled
 * (quiet()), so that it prints nothing on the way to a failure. Entries: a power of two, chosen.
 */
#define REC_LEN 16U

enum rec_path {
	REC_LISTEN_SENSE,
	REC_FIELD_DETECTED,
	REC_FIELD_ACTIVATE,
	REC_SHORT_ACTIVATE,
	REC_FIELD_LOST,
	REC_DELAY_ACTIVATE,
	REC_RECHECK_SENSE,
	REC_BACK_SENSE,
	REC_BACK_ACTIVATE,
	REC_BACK_GOIDLE,
	REC_BACK_GOSLEEP,
	REC_DISABLE,
};

/* With the bench trace only, to show them in its bitmaps: not acted on (8.13.8). */
#define NFCT_INT_TRACED                                                                            \
	(IS_ENABLED(CONFIG_NFC_STACK_NFCT_TRACE) ? (NFCT_INT_COLLISION | NFCT_INT_RXERROR) : 0U)

/* The interrupts the driver uses; AUTOCOLRESSTARTED only with collision resolution kept on. */
#define NFCT_INT_USED                                                                              \
	(NFCT_INT_FIELDDETECTED | NFCT_INT_FIELDLOST | NFCT_INT_SELECTED | NFCT_INT_RXFRAMEEND |   \
	 NFCT_INT_ERROR | NFCT_INT_STARTED | NFCT_INT_TXFRAMEEND | NFCT_INT_TRACED |               \
	 (KEEP_AUTOCOLRES ? NFCT_INT_AUTOCOLRESSTARTED : 0U))

struct nfct_config {
	struct nfct_hw hw;
	void (*irq_connect)(void);
};

struct nfct_data {
	/* Given by the interrupt handler and by nfct_wake(). */
	struct k_sem wake;
	/* NFCT_INT_* bits of the events the handler found set. */
	atomic_t fired;
	/* k_cycle_get_32() when the handler saw the last RXFRAMEEND. */
	atomic_t rx_end;
	/* The interrupts enabled; read by the handler. */
	atomic_t inten;
	/* ISR_* bits: what the handler may write, and what it did. */
	atomic_t isr;
	/* k_cycle_get_32() at the FIELDDETECTED noted by the handler (ISR_FIELD_CYC). */
	atomic_t field_cyc;
	/* Gives the semaphore when the activation delay or the re-check is due. */
	struct k_timer delay_timer;
	/* Microseconds of the activation delay while listening, 0 for none; read by the handler. */
	uint32_t delay_us;
	nfct_cancel_fn cancel;
	const void *cancel_ctx;
	/*
	 * Listening with caller parity. Written by the owner thread at listen
	 * start, before the interrupts are enabled; read by the handler.
	 */
	bool raw;
	/*
	 * Activated by the FIELDDETECTED_ACTIVATE shortcut: the crystal held and no activation
	 * delay. Written like raw; read by the handler.
	 */
	bool act_short;
	/* Owner thread only from here on. */
	uint32_t todo;
	bool open;
	bool listening;
	/* TASKS_ACTIVATE triggered and no FIELDLOST since. */
	bool activated;
	/* A field was reported and not yet reported gone. */
	bool field;
	bool selected;
	bool rx_armed;
	bool frame_pending;
	bool field_off_due;
	bool clock;
	/* The frame delay timeout of the frame that waits was reported. */
	bool timeout_seen;
	/* A field was detected and TASKS_ACTIVATE waits for the delay. */
	bool act_due;
	/* TASKS_ACTIVATE was triggered after the delay; the field re-check waits. */
	bool check_due;
	/* A FIELDLOST came between detection and the re-check. */
	bool lost_in_window;
	/* k_cycle_get_32() at the field detection, then at TASKS_ACTIVATE. */
	uint32_t t_field;
	uint32_t t_act;
#if defined(CONFIG_NFC_STACK_NFCT_TRACE)
	/* Bitmaps the handler saw: written by the handler at head, read by the owner at tail. */
	atomic_t tr_head;
	uint32_t tr_tail;
	uint32_t tr_seen[TRACE_RING];
	/* k_cycle_get_32() when the handler saw each of those bitmaps. */
	uint32_t tr_cyc[TRACE_RING];
	/* The record (REC_LEN): owner thread only; rec_n counts every entry written. */
	uint32_t rec_n;
	struct {
		uint32_t cyc;
		uint8_t path;
		uint8_t state;
		uint8_t present;
	} rec[REC_LEN];
#endif
	/* nfct_wait_par(): where the parity bits of a frame go. */
	uint8_t *rx_par;
	uint8_t buf[NFCT_MAXLEN_MAX] __aligned(4);
};

/* Event registers and their interrupt bits, for the handler and for clearing. */
static const struct {
	uint32_t reg;
	uint32_t bit;
} events[] = {
	{NFCT_EVENTS_READY, NFCT_INT_READY},
	{NFCT_EVENTS_FIELDDETECTED, NFCT_INT_FIELDDETECTED},
	{NFCT_EVENTS_FIELDLOST, NFCT_INT_FIELDLOST},
	{NFCT_EVENTS_TXFRAMESTART, NFCT_INT_TXFRAMESTART},
	{NFCT_EVENTS_TXFRAMEEND, NFCT_INT_TXFRAMEEND},
	{NFCT_EVENTS_RXFRAMESTART, NFCT_INT_RXFRAMESTART},
	{NFCT_EVENTS_RXFRAMEEND, NFCT_INT_RXFRAMEEND},
	{NFCT_EVENTS_ERROR, NFCT_INT_ERROR},
	{NFCT_EVENTS_RXERROR, NFCT_INT_RXERROR},
	{NFCT_EVENTS_ENDRX, NFCT_INT_ENDRX},
	{NFCT_EVENTS_ENDTX, NFCT_INT_ENDTX},
	{NFCT_EVENTS_AUTOCOLRESSTARTED, NFCT_INT_AUTOCOLRESSTARTED},
	{NFCT_EVENTS_COLLISION, NFCT_INT_COLLISION},
	{NFCT_EVENTS_SELECTED, NFCT_INT_SELECTED},
	{NFCT_EVENTS_STARTED, NFCT_INT_STARTED},
};

static inline const struct nfct_hw *hw_of(const struct device *dev)
{
	return &((const struct nfct_config *)dev->config)->hw;
}

static inline uint32_t rd(const struct device *dev, uint32_t off)
{
	return nfct_hw_read(hw_of(dev), off);
}

/* A register read as unsigned int, for the trace formats. */
static inline unsigned int rdu(const struct device *dev, uint32_t off)
{
	return (unsigned int)rd(dev, off);
}

static inline void wr(const struct device *dev, uint32_t off, uint32_t val)
{
	nfct_hw_write(hw_of(dev), off, val);
}

static void autocolres(const struct device *dev, bool on);
static void frames_for_caller(const struct device *dev);
static void frames_for_colres(const struct device *dev);
static void arm_rx_regs(const struct device *dev);

/*
 * FRAMEDELAYMAX back to its reset value on a way out of the selection, when
 * it holds the window of the selected state. Handler and owner thread.
 */
static void colres_window(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	if (atomic_test_and_clear_bit(&data->isr, ISR_WINDOW)) {
		wr(dev, NFCT_FRAMEDELAYMAX, NFCT_FRAME_DELAY_COLRES_FC);
	}
}

/*
 * Selection: what must be done before the reader's first command (8.13.6, 8.13.8). Collision
 * resolution stays on with CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON, with caller parity too: with
 * the parity and CRC checks off, a frame with a wrong parity bit or CRC_A did not restart it on the
 * bench (doc/status.md, "NFCT raw NFC-A card under the ST25R3916").
 */
static void selected_regs(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	if (!KEEP_AUTOCOLRES) {
		autocolres(dev, false);
	}
	/* Only now: no shortcut may act during collision resolution (8.13.8). */
	wr(dev, NFCT_SHORTS, NFCT_SHORTS_FIELDLOST_SENSE | NFCT_SHORTS_TXFRAMEEND_ENABLERXDATA);
	/* The frame delay timeouts of collision resolution are cleared here (8.13.8). */
	wr(dev, NFCT_ERRORSTATUS, NFCT_ERRORSTATUS_FRAMEDELAYTIMEOUT);
	/* From here software answers: its window, before any STARTTX of its own (8.13.7). */
	wr(dev, NFCT_FRAMEDELAYMAX, NFCT_FRAME_DELAY_MAX_FC);
	atomic_set_bit(&data->isr, ISR_WINDOW);
	/* Caller parity: the receive configuration before ENABLERXDATA takes it (8.13.6). */
	frames_for_caller(dev);
	arm_rx_regs(dev);
}

/*
 * With data->act_short, at every field event: the shortcut where the state needs it. In the
 * sense mode (the field went; NFCTAGSTATE reads Disabled there) the shortcut is armed for the
 * next field, after the settings that activation takes (collision resolution on, 8.13.14.71;
 * standard frames; the window of collision resolution). Activated, only its bit is cleared, the
 * other shortcuts kept: no unwanted shortcut during collision resolution (8.13.8). The handler
 * calls it within microseconds of the event, not after the owner thread wakes; go() calls it with
 * interrupts locked after its own SHORTS write.
 */
static void act_short_regs(const struct device *dev)
{
	if ((rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK) == NFCT_NFCTAGSTATE_DISABLED) {
		autocolres(dev, true);
		colres_window(dev);
		frames_for_colres(dev);
		wr(dev, NFCT_SHORTS,
		   NFCT_SHORTS_FIELDLOST_SENSE | NFCT_SHORTS_FIELDDETECTED_ACTIVATE);
	} else {
		wr(dev, NFCT_SHORTS, rd(dev, NFCT_SHORTS) & ~NFCT_SHORTS_FIELDDETECTED_ACTIVATE);
	}
}

static void nfct_isr(const struct device *dev)
{
	struct nfct_data *data = dev->data;
	uint32_t enabled = (uint32_t)atomic_get(&data->inten);
	uint32_t seen = 0U;

	for (size_t i = 0; i < ARRAY_SIZE(events); i++) {
		if (((enabled & events[i].bit) != 0U) && (rd(dev, events[i].reg) != 0U)) {
			wr(dev, events[i].reg, 0U);
			seen |= events[i].bit;
		}
	}
	if ((seen & NFCT_INT_RXFRAMEEND) != 0U) {
		(void)atomic_set(&data->rx_end, (atomic_val_t)k_cycle_get_32());
	}
	if (((seen & NFCT_INT_FIELDDETECTED) != 0U) &&
	    atomic_test_and_clear_bit(&data->isr, ISR_FIELD_ARM)) {
		(void)atomic_set(&data->field_cyc, (atomic_val_t)k_cycle_get_32());
		atomic_set_bit(&data->isr, ISR_FIELD_CYC);
		k_timer_start(&data->delay_timer, K_USEC(data->delay_us), K_NO_WAIT);
	}
	if (((seen & NFCT_INT_STARTED) != 0U) && atomic_test_and_clear_bit(&data->isr, ISR_TX)) {
		/* For the receive the TXFRAMEEND_ENABLERXDATA shortcut starts (8.13.4). */
		wr(dev, NFCT_MAXLEN, NFCT_MAXLEN_MAX);
		if ((((seen & NFCT_INT_TXFRAMEEND) != 0U) ||
		     (rd(dev, NFCT_EVENTS_TXFRAMEEND) != 0U)) &&
		    (rd(dev, NFCT_EVENTS_RXFRAMESTART) == 0U)) {
			/*
			 * Served after the answer ended: the shortcut has
			 * started the receive with the answer's MAXLEN. No
			 * frame has started yet (8.13.4: no EasyDMA operation
			 * under way), so it is started again with the whole
			 * buffer.
			 */
			arm_rx_regs(dev);
		}
	}
	if (KEEP_AUTOCOLRES && ((seen & NFCT_INT_AUTOCOLRESSTARTED) != 0U)) {
		/* Restarted from ACTIVE_A (8.13.8): no shortcut during collision resolution. */
		wr(dev, NFCT_SHORTS, NFCT_SHORTS_FIELDLOST_SENSE);
		/* The only notice of that restart: see "Frame delay window" above. */
		colres_window(dev);
		/* Caller parity: collision resolution runs with standard frames. */
		frames_for_colres(dev);
	}
	if (((seen & NFCT_INT_SELECTED) != 0U) && atomic_test_bit(&data->isr, ISR_SELECT)) {
		/*
		 * A frame end recorded before the receiver is armed here
		 * belongs to the selection before: dropped.
		 */
		seen &= ~NFCT_INT_RXFRAMEEND;
		(void)atomic_and(&data->fired, ~(atomic_val_t)NFCT_INT_RXFRAMEEND);
		selected_regs(dev);
		atomic_set_bit(&data->isr, ISR_SEL_HW);
	}
	if (data->act_short && ((seen & (NFCT_INT_FIELDDETECTED | NFCT_INT_FIELDLOST)) != 0U)) {
		/* Last: the branches above write SHORTS, and may share this entry. */
		act_short_regs(dev);
	}
	(void)atomic_or(&data->fired, (atomic_val_t)seen);
#if defined(CONFIG_NFC_STACK_NFCT_TRACE)
	{
		uint32_t i = (uint32_t)atomic_inc(&data->tr_head) & (TRACE_RING - 1U);

		data->tr_seen[i] = seen;
		data->tr_cyc[i] = k_cycle_get_32();
	}
#endif
	k_sem_give(&data->wake);
}

#if defined(CONFIG_NFC_STACK_NFCT_TRACE)
/* Print the bitmaps the handler recorded since the last call. */
static void trace_ring(struct nfct_data *data)
{
	uint32_t head = (uint32_t)atomic_get(&data->tr_head);

	if ((head - data->tr_tail) > TRACE_RING) {
		LOG_INF("trace: %u handler entries lost",
			(unsigned int)(head - data->tr_tail - TRACE_RING));
		data->tr_tail = head - TRACE_RING;
	}
	while (data->tr_tail != head) {
		LOG_INF("trace: irq events 0x%05x",
			(unsigned int)data->tr_seen[data->tr_tail & (TRACE_RING - 1U)]);
		data->tr_tail++;
	}
}

static const char *const rec_names[] = {
	[REC_LISTEN_SENSE] = "TASKS_SENSE at listen start",
	[REC_FIELD_DETECTED] = "FIELDDETECTED handled",
	[REC_FIELD_ACTIVATE] = "TASKS_ACTIVATE at field",
	[REC_SHORT_ACTIVATE] = "activated by the shortcut",
	[REC_FIELD_LOST] = "FIELDLOST handled",
	[REC_DELAY_ACTIVATE] = "TASKS_ACTIVATE after the delay",
	[REC_RECHECK_SENSE] = "TASKS_SENSE at the re-check",
	[REC_BACK_SENSE] = "TASKS_SENSE (way back)",
	[REC_BACK_ACTIVATE] = "TASKS_ACTIVATE (way back)",
	[REC_BACK_GOIDLE] = "TASKS_GOIDLE (way back)",
	[REC_BACK_GOSLEEP] = "TASKS_GOSLEEP (way back)",
	[REC_DISABLE] = "TASKS_DISABLE",
};

/* An entry of the record, after the task or at the event of @p path. Owner thread only. */
static void note(const struct device *dev, enum rec_path path)
{
	struct nfct_data *data = dev->data;
	uint32_t i = data->rec_n & (REC_LEN - 1U);

	data->rec[i].cyc = k_cycle_get_32();
	data->rec[i].path = (uint8_t)path;
	data->rec[i].state = (uint8_t)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK);
	data->rec[i].present = (uint8_t)rd(dev, NFCT_FIELDPRESENT);
	data->rec_n++;
}

/*
 * Print the record and the handler's last bitmaps, oldest first, with the time of each before
 * now. At warning level: a build with the module's level at WRN prints this and no trace line.
 */
static void rec_dump(const struct device *dev, uint32_t state)
{
	struct nfct_data *data = dev->data;
	uint32_t now = k_cycle_get_32();
	uint32_t n = MIN(data->rec_n, REC_LEN);
	uint32_t head = (uint32_t)atomic_get(&data->tr_head);
	uint32_t m = MIN(head, TRACE_RING);

	LOG_WRN("rec: TASKS_DISABLE left NFCTAGSTATE %u; %u entries, oldest first",
		(unsigned int)state, (unsigned int)n);
	for (uint32_t k = data->rec_n - n; k != data->rec_n; k++) {
		uint32_t i = k & (REC_LEN - 1U);

		LOG_WRN("rec: %s, %u us before: NFCTAGSTATE %u FIELDPRESENT 0x%x",
			rec_names[data->rec[i].path],
			(unsigned int)k_cyc_to_us_floor32(now - data->rec[i].cyc),
			(unsigned int)data->rec[i].state, (unsigned int)data->rec[i].present);
	}
	for (uint32_t k = head - m; k != head; k++) {
		uint32_t i = k & (TRACE_RING - 1U);

		LOG_WRN("rec: irq events 0x%05x, %u us before", (unsigned int)data->tr_seen[i],
			(unsigned int)k_cyc_to_us_floor32(now - data->tr_cyc[i]));
	}
}
#else
static inline void note(const struct device *dev, enum rec_path path)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(path);
}
#endif

/* Move what the handler recorded into the owner's list. */
static void pull(struct nfct_data *data)
{
#if defined(CONFIG_NFC_STACK_NFCT_TRACE)
	trace_ring(data);
#endif
	data->todo |= (uint32_t)atomic_clear(&data->fired);
}

static void ints(const struct device *dev, uint32_t mask)
{
	struct nfct_data *data = dev->data;

	(void)atomic_set(&data->inten, (atomic_val_t)mask);
	wr(dev, NFCT_INTENCLR, NFCT_INT_ALL & ~mask);
	if (mask != 0U) {
		wr(dev, NFCT_INTENSET, mask);
	}
}

static void autocolres(const struct device *dev, bool on)
{
	/* Bit 1 is written as 1 with every write (section 8.13.14.71). */
	wr(dev, NFCT_AUTOCOLRESCONFIG,
	   NFCT_AUTOCOLRESCONFIG_BIT1 | (on ? 0U : NFCT_AUTOCOLRESCONFIG_DISABLED));
}

/*
 * Caller parity, at SELECTED: the frame disassembler without parity and CRC,
 * SoF expected (section 8.13.6). The assembler is set for each frame.
 */
static void frames_for_caller(const struct device *dev)
{
	const struct nfct_data *data = dev->data;

	if (data->raw) {
		wr(dev, NFCT_RXD_FRAMECONFIG, NFCT_RXD_FRAMECONFIG_SOF);
	}
}

/*
 * Caller parity, before collision resolution answers again: both frame
 * configurations back to their reset values (sections 8.13.14.61,
 * 8.13.14.63), the ones collision resolution runs with.
 */
static void frames_for_colres(const struct device *dev)
{
	const struct nfct_data *data = dev->data;

	if (data->raw) {
		wr(dev, NFCT_TXD_FRAMECONFIG, NFCT_TXD_FRAMECONFIG_RESET);
		wr(dev, NFCT_RXD_FRAMECONFIG, NFCT_RXD_FRAMECONFIG_RESET);
	}
}

static void clock_off(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	if (data->clock) {
		nfct_hw_clock_off(hw_of(dev));
		data->clock = false;
		LOG_DBG("crystal oscillator released");
	}
}

static int clock_on(const struct device *dev)
{
	struct nfct_data *data = dev->data;
	uint32_t t0 = k_cycle_get_32();
	int ret;

	TRACE("trace: crystal request");
	ret = nfct_hw_clock_on(hw_of(dev), K_MSEC(NFCT_TRANSPORT_MS));
	TRACE("trace: crystal result %d after %u us", ret,
	      (unsigned int)k_cyc_to_us_floor32(k_cycle_get_32() - t0));
	if (ret != 0) {
		LOG_DBG("crystal oscillator did not start: %d", ret);
		return -EIO;
	}
	data->clock = true;
	return 0;
}

/*
 * Interrupts off, shortcuts off, TASKS_DISABLE, every event and status
 * cleared, the oscillator released and every state flag cleared. -EIO when
 * NFCTAGSTATE does not read Disabled within 1 ms (DISABLE_POLLS); everything
 * else is done all the same, and the next call tries in full again.
 */
static int quiet(const struct device *dev)
{
	struct nfct_data *data = dev->data;
	uint32_t state = NFCT_NFCTAGSTATE_DISABLED;
	int ret = -EIO;

	ints(dev, 0U);
	(void)atomic_clear(&data->isr);
	k_timer_stop(&data->delay_timer);
	wr(dev, NFCT_SHORTS, 0U);
	TRACE("trace: before TASKS_DISABLE: NFCTAGSTATE %u READY %u FIELDDETECTED %u "
	      "FIELDLOST %u FIELDPRESENT 0x%x, activated %d field %d raw %d crystal %d",
	      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK),
	      rdu(dev, NFCT_EVENTS_READY), rdu(dev, NFCT_EVENTS_FIELDDETECTED),
	      rdu(dev, NFCT_EVENTS_FIELDLOST), rdu(dev, NFCT_FIELDPRESENT), (int)data->activated,
	      (int)data->field, (int)data->raw, (int)data->clock);
	wr(dev, NFCT_TASKS_DISABLE, NFCT_TRIGGER);
	note(dev, REC_DISABLE);
	wr(dev, NFCT_FRAMEDELAYMAX, NFCT_FRAME_DELAY_COLRES_FC);
	for (unsigned int i = 0U; i < DISABLE_POLLS; i++) {
		state = rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK;
		if (state == NFCT_NFCTAGSTATE_DISABLED) {
			ret = 0;
			break;
		}
		k_busy_wait(DISABLE_POLL_US);
	}
	TRACE("trace: after TASKS_DISABLE: NFCTAGSTATE %u READY %u", (unsigned int)state,
	      rdu(dev, NFCT_EVENTS_READY));
	for (size_t i = 0; i < ARRAY_SIZE(events); i++) {
		wr(dev, events[i].reg, 0U);
	}
	wr(dev, NFCT_ERRORSTATUS, NFCT_ERRORSTATUS_FRAMEDELAYTIMEOUT);
	wr(dev, NFCT_FRAMESTATUS_RX, NFCT_FRAMESTATUS_RX_ALL);
	clock_off(dev);
	(void)atomic_clear(&data->fired);
	data->todo = 0U;
	data->listening = false;
	data->activated = false;
	data->field = false;
	data->selected = false;
	data->rx_armed = false;
	data->frame_pending = false;
	data->field_off_due = false;
	data->timeout_seen = false;
	data->act_due = false;
	data->check_due = false;
	data->lost_in_window = false;
	data->delay_us = 0U;
	data->act_short = false;
	if (ret != 0) {
		LOG_DBG("NFCTAGSTATE %u after TASKS_DISABLE", state);
#if defined(CONFIG_NFC_STACK_NFCT_TRACE)
		rec_dump(dev, state);
#endif
	}
	return ret;
}

/* The registers of a receive into the buffer (sections 8.13.4, 8.13.6). */
static void arm_rx_regs(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	wr(dev, NFCT_FRAMESTATUS_RX, NFCT_FRAMESTATUS_RX_ALL);
	wr(dev, NFCT_PACKETPTR, (uint32_t)(uintptr_t)data->buf);
	wr(dev, NFCT_MAXLEN, NFCT_MAXLEN_MAX);
	wr(dev, NFCT_TASKS_ENABLERXDATA, NFCT_TRIGGER);
}

/* Receive the next frame into the buffer. */
static void arm_rx(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	arm_rx_regs(dev);
	data->rx_armed = true;
}

/* Poll NFCTAGSTATE (section 8.13.14.53) until it reads @p want; false after 1 ms. */
static bool tag_state_is(const struct device *dev, uint32_t want)
{
	for (unsigned int i = 0U; i < DISABLE_POLLS; i++) {
		if ((rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK) == want) {
			return true;
		}
		k_busy_wait(DISABLE_POLL_US);
	}
	return false;
}

/*
 * To the idle or the sleep state; collision resolution answers again from
 * there. With collision resolution off since SELECTED, through TASKS_SENSE
 * and TASKS_ACTIVATE: the setting is made only while not activated
 * (section 8.13.14.71), and GOIDLE and GOSLEEP exist only with it on
 * (section 8.13.2, Figures 69 and 70).
 */
static void go(const struct device *dev, uint32_t task)
{
	struct nfct_data *data = dev->data;
	bool present = true;
	unsigned int key;

	(void)atomic_clear_bit(&data->isr, ISR_SELECT);
	/*
	 * No shortcut during collision resolution (8.13.8); FIELDLOST_SENSE stays. The field
	 * shortcut is the handler's (act_short_regs()): kept as it set it, with its interrupt held
	 * off between the read and the write. Armed, the field went before this way back and the
	 * peripheral is in the sense mode, where the shortcut belongs: a field that comes back
	 * while the way back runs is activated by it.
	 */
	key = irq_lock();
	wr(dev, NFCT_SHORTS,
	   NFCT_SHORTS_FIELDLOST_SENSE |
		   (rd(dev, NFCT_SHORTS) & NFCT_SHORTS_FIELDDETECTED_ACTIVATE));
	irq_unlock(key);
	/* No transmission runs here: the window of collision resolution (8.13.7). */
	colres_window(dev);
	/* Standard frames again before collision resolution can run (both branches). */
	frames_for_colres(dev);
	if (!KEEP_AUTOCOLRES) {
		/*
		 * Only with CONFIG_NFC_STACK_NFCT_AUTOCOLRES_ALWAYS_ON=n. With caller
		 * parity and the shortcut, no TASKS_ACTIVATE here: right after
		 * TASKS_SENSE it is the suspected way into a RampUp that lasted on the
		 * bench (doc/status.md, "NFCT without a field"; not read which activation
		 * it was). The way back ends in the sense mode and the next field
		 * activates it. Otherwise the field, read while still activated
		 * (FIELDPRESENT is valid only then, 8.13.14.55): an activation without
		 * a field stays in RampUp too.
		 */
		present = !(data->raw && data->act_short) &&
			  ((rd(dev, NFCT_FIELDPRESENT) & NFCT_FIELDPRESENT_FIELDPRESENT) != 0U);
		/*
		 * The sense mode, not disabled: section 8.13.2 says what the field
		 * events do there (no FIELDLOST, no FIELDDETECTED for a field
		 * present). NFCTAGSTATE reads Disabled for "disabled or sense".
		 */
		wr(dev, NFCT_TASKS_SENSE, NFCT_TRIGGER);
		note(dev, REC_BACK_SENSE);
		TRACE("trace: TASKS_SENSE (way back), field %d", (int)present);
		if (!tag_state_is(dev, NFCT_NFCTAGSTATE_DISABLED)) {
			LOG_DBG("NFCTAGSTATE not Disabled after TASKS_SENSE");
		}
		autocolres(dev, true);
		if (present) {
			/* The oscillator still runs (8.13.1); FIELDDETECTED comes again (8.13.2).
			 */
			wr(dev, NFCT_TASKS_ACTIVATE, NFCT_TRIGGER);
			note(dev, REC_BACK_ACTIVATE);
			if (!tag_state_is(dev, NFCT_NFCTAGSTATE_IDLE)) {
				LOG_DBG("NFCTAGSTATE not Idle after TASKS_ACTIVATE");
			}
			TRACE("trace: TASKS_ACTIVATE (way back), NFCTAGSTATE %u",
			      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK));
		} else {
			/* Gone: activated at the next FIELDDETECTED, reported as a field loss. */
			data->activated = false;
			data->field = false;
			data->field_off_due = true;
			if (data->delay_us != 0U) {
				atomic_set_bit(&data->isr, ISR_FIELD_ARM);
			}
			if (CLOCK_PER_FIELD) {
				/* Allowed off in the sense mode (8.13.1). */
				clock_off(dev);
			}
			LOG_DBG("way back: to the sense mode, %s",
				(data->raw && data->act_short) ? "activated at the next field"
							       : "no field");
		}
	}
	/* A SELECTED from before the task is not this listener's: it is dropped. */
	(void)atomic_and(&data->fired, ~(atomic_val_t)NFCT_INT_SELECTED);
	data->todo &= ~NFCT_INT_SELECTED;
	(void)atomic_clear_bit(&data->isr, ISR_SEL_HW);
	atomic_set_bit(&data->isr, ISR_SELECT);
	if (present) {
		/* GOIDLE and GOSLEEP act only in the activated state (Figure 69). */
		wr(dev, task, NFCT_TRIGGER);
		note(dev, (task == NFCT_TASKS_GOSLEEP) ? REC_BACK_GOSLEEP : REC_BACK_GOIDLE);
	}
	/* Nor is a frame received before the task: the receiver is closed now. */
	(void)atomic_and(&data->fired, ~(atomic_val_t)NFCT_INT_RXFRAMEEND);
	data->todo &= ~NFCT_INT_RXFRAMEEND;
	data->selected = false;
	data->rx_armed = false;
	data->frame_pending = false;
	if (data->act_short) {
		/*
		 * The way back without a field ends in the sense mode (TASKS_SENSE above): the
		 * handler's decision again, with its interrupt held off so that no field event
		 * comes between the read and the write.
		 */
		key = irq_lock();
		act_short_regs(dev);
		irq_unlock(key);
	}
	LOG_DBG("listener to %s", (task == NFCT_TASKS_GOSLEEP) ? "sleep" : "idle");
	TRACE("trace: way back to %s, NFCTAGSTATE %u SLEEPSTATE %u",
	      (task == NFCT_TASKS_GOSLEEP) ? "sleep" : "idle",
	      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK),
	      rdu(dev, NFCT_SLEEPSTATE));
}

static void handle_error(const struct device *dev)
{
	struct nfct_data *data = dev->data;
	uint32_t status;

	data->todo &= ~NFCT_INT_ERROR;
	status = rd(dev, NFCT_ERRORSTATUS);
	wr(dev, NFCT_ERRORSTATUS, status);
	/* Before SELECTED it comes from collision resolution and means nothing (8.13.8). */
	if (data->selected && ((status & NFCT_ERRORSTATUS_FRAMEDELAYTIMEOUT) != 0U)) {
		data->timeout_seen = true;
		LOG_DBG("frame delay timeout");
	}
}

/*
 * With the shortcut, a field can go, come back and select the listener again before the owner
 * thread sees the loss: then the handler's SELECTED is still to be handled (ISR_SEL_HW) and
 * NFCTAGSTATE reads a state of ACTIVE_A (Receive, FrameDelay or Transmit, section 8.13.14.53).
 * That selection is the new field's and is kept; a SELECTED of the field that went cannot read
 * so, since the field loss took the peripheral to the sense mode. A frame received in it before
 * the owner thread woke is not kept: its end cannot be told from one of the field before. Nothing
 * arms the receiver again then, so the listener stays selected without hearing the reader until
 * the next field (doc/status.md, "NFCT without a field", the limits).
 */
static bool selected_again(const struct device *dev)
{
	const struct nfct_data *data = dev->data;
	uint32_t state;

	if (!data->act_short || !atomic_test_bit(&data->isr, ISR_SEL_HW)) {
		return false;
	}
	state = rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK;
	return (state == NFCT_NFCTAGSTATE_RECEIVE) || (state == NFCT_NFCTAGSTATE_FRAMEDELAY) ||
	       (state == NFCT_NFCTAGSTATE_TRANSMIT);
}

/* Returns 1 when the field loss is nothing to report. */
static int on_field_lost(const struct device *dev, struct nfct_evt *evt)
{
	struct nfct_data *data = dev->data;
	bool was_field = data->field;
	bool was_selected = data->selected;

	note(dev, REC_FIELD_LOST);
	TRACE("trace: FIELDLOST, FIELDPRESENT 0x%x NFCTAGSTATE %u, selected %d; sense by shortcut",
	      rdu(dev, NFCT_FIELDPRESENT),
	      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK), (int)was_selected);

	/* The FIELDLOST_SENSE shortcut has put the peripheral in its sense mode. */
	data->activated = false;
	data->field = false;
	data->selected = false;
	data->rx_armed = false;
	data->frame_pending = false;
	data->act_due = false;
	data->check_due = false;
	data->lost_in_window = false;
	data->todo &=
		~(NFCT_INT_RXFRAMEEND | NFCT_INT_ERROR | NFCT_INT_STARTED | NFCT_INT_TXFRAMEEND);
	if (!selected_again(dev)) {
		data->todo &= ~NFCT_INT_SELECTED;
		(void)atomic_clear_bit(&data->isr, ISR_SEL_HW);
	}
	if (data->delay_us != 0U) {
		/* The next FIELDDETECTED comes in the sense mode: the handler times it. */
		k_timer_stop(&data->delay_timer);
		(void)atomic_clear_bit(&data->isr, ISR_FIELD_CYC);
		atomic_set_bit(&data->isr, ISR_FIELD_ARM);
	}
	if (!data->act_short) {
		/* In the sense mode now: not activated, so the setting may be made (8.13.14.71). */
		autocolres(dev, true);
		colres_window(dev);
		frames_for_colres(dev);
		wr(dev, NFCT_SHORTS, NFCT_SHORTS_FIELDLOST_SENSE);
	}
	/*
	 * Otherwise the handler made them at the event (act_short_regs()): a field that came back
	 * since may have activated the peripheral through the shortcut, and then none is allowed.
	 */
	if (CLOCK_PER_FIELD) {
		/* Allowed off in the sense mode (8.13.1). */
		clock_off(dev);
	} else {
		TRACE("trace: crystal held over the field loss");
	}
	LOG_DBG("field lost%s", was_selected ? " while selected" : "");
	if (was_selected) {
		data->field_off_due = true;
		evt->type = NFCT_EVT_DESELECTED;
		return 0;
	}
	if (was_field) {
		evt->type = NFCT_EVT_FIELD_OFF;
		return 0;
	}
	return 1;
}

static int on_field_detected(const struct device *dev, struct nfct_evt *evt)
{
	struct nfct_data *data = dev->data;
	int ret;

	note(dev, REC_FIELD_DETECTED);
	TRACE("trace: FIELDDETECTED, FIELDPRESENT 0x%x NFCTAGSTATE %u, activated %d field %d",
	      rdu(dev, NFCT_FIELDPRESENT),
	      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK),
	      (int)data->activated, (int)data->field);
	if (data->field) {
		/* Shows up again after TASKS_ACTIVATE (section 8.13.2). */
		return 1;
	}
	if (data->act_short) {
		/*
		 * The shortcut activated the peripheral at the field (8.13.1), unless it reads
		 * Disabled (the sense mode): the field went again, or came within the handler's
		 * microseconds before the shortcut was armed. Never activated from here, where the
		 * field may have gone since: activated without one, no task stops it.
		 */
		if ((rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK) ==
		    NFCT_NFCTAGSTATE_DISABLED) {
			LOG_DBG("field detected, not activated: gone again, or before the "
				"shortcut");
			return 1;
		}
		note(dev, REC_SHORT_ACTIVATE);
		data->activated = true;
	} else if (!data->activated && !data->clock) {
		ret = clock_on(dev);
		if (ret != 0) {
			/*
			 * Kept for the next wait: in the sense mode no new event
			 * comes for a field already present (8.13.2).
			 */
			data->todo |= NFCT_INT_FIELDDETECTED;
			return ret;
		}
	}
	if (!data->activated && (data->delay_us != 0U)) {
		/* Bench candidate: TASKS_ACTIVATE once the delay has passed (act_step()). */
		if (atomic_test_and_clear_bit(&data->isr, ISR_FIELD_CYC)) {
			data->t_field = (uint32_t)atomic_get(&data->field_cyc);
		} else {
			/* Seen before the handler was told to time it: from now. */
			data->t_field = k_cycle_get_32();
			k_timer_start(&data->delay_timer, K_USEC(data->delay_us), K_NO_WAIT);
		}
		(void)atomic_clear_bit(&data->isr, ISR_FIELD_ARM);
		data->act_due = true;
		data->lost_in_window = false;
		TRACE("trace: delay armed, TASKS_ACTIVATE %u us after field detection",
		      (unsigned int)data->delay_us);
	} else if (!data->activated) {
		autocolres(dev, true);
		wr(dev, NFCT_TASKS_ACTIVATE, NFCT_TRIGGER);
		note(dev, REC_FIELD_ACTIVATE);
		data->activated = true;
		TRACE("trace: TASKS_ACTIVATE at field, crystal %d, NFCTAGSTATE %u",
		      (int)data->clock,
		      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK));
	} else {
		/* Activated already. */
	}
	data->field = true;
	LOG_DBG("field detected");
	evt->type = NFCT_EVT_FIELD_ON;
	return 0;
}

/* The interrupt handler has done the registers (selected_regs()); the owner's part. */
static void on_selected(const struct device *dev, struct nfct_evt *evt)
{
	struct nfct_data *data = dev->data;

	data->selected = true;
	data->rx_armed = true;
	/*
	 * The handler cleared ERRORSTATUS at SELECTED; an ERROR recorded with it
	 * then reads 0 in handle_error(), one that came later is kept.
	 */
	data->timeout_seen = false;
	LOG_DBG("selected");
	TRACE("trace: selected, NFCTAGSTATE %u FIELDPRESENT 0x%x",
	      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK),
	      rdu(dev, NFCT_FIELDPRESENT));
	evt->type = NFCT_EVT_SELECTED;
}

static bool air_bit(const uint8_t *air, size_t i)
{
	return ((air[i / 8U] >> (i % 8U)) & 1U) != 0U;
}

/* Odd parity of @p b: the bit that makes the count of ones odd (Digital 2.3 section 6.3.3). */
static uint8_t odd_parity(uint8_t b)
{
	uint8_t x = b;

	x ^= x >> 4;
	x ^= x >> 2;
	x ^= x >> 1;
	return (uint8_t)((x & 1U) ^ 1U);
}

/* Data bits of a frame of @p n bits on air with caller parity (nfct_wait_par()). */
static size_t data_bits_of(size_t n)
{
	return (n < GROUP_BITS) ? n : ((8U * (n / GROUP_BITS)) + (n % GROUP_BITS));
}

/*
 * Unpack @p n bits on air (the buffer, @p cap bytes) into data bytes and
 * parity bits as nfct_wait_par() lays them out. @p data and @p par hold
 * data_bits_of(n) bits and one bit per whole byte.
 */
static void unpack(const uint8_t *air, size_t cap, size_t n, uint8_t *data, uint8_t *par)
{
	size_t groups = (n < GROUP_BITS) ? 0U : (n / GROUP_BITS);
	size_t bytes = DIV_ROUND_UP(data_bits_of(n), 8U);
	size_t rest = n - (GROUP_BITS * groups);

	(void)memset(par, 0, DIV_ROUND_UP(bytes, 8U));
	for (size_t i = 0; i < groups; i++) {
		size_t s = GROUP_BITS * i;
		size_t o = s % 8U;
		uint32_t w = air[s / 8U];

		if (((s / 8U) + 1U) < cap) {
			w |= (uint32_t)air[(s / 8U) + 1U] << 8;
		}
		data[i] = (uint8_t)(w >> o);
		par[i / 8U] |= (uint8_t)((uint32_t)((w >> (o + 8U)) & 1U) << (i % 8U));
	}
	if (rest != 0U) {
		uint8_t last = 0U;

		for (size_t b = 0; b < rest; b++) {
			last |= (uint8_t)((air_bit(air, (GROUP_BITS * groups) + b) ? 1U : 0U) << b);
		}
		data[groups] = last;
	}
}

/*
 * Pack @p bytes data bytes and their parity bits into 9 bits each on air
 * (Digital 2.3 section 6.3.3) at @p air. Returns the bits written.
 */
static size_t pack(const uint8_t *data, const uint8_t *par, size_t bytes, uint8_t *air)
{
	size_t n = GROUP_BITS * bytes;

	(void)memset(air, 0, DIV_ROUND_UP(n, 8U));
	for (size_t i = 0; i < bytes; i++) {
		size_t s = GROUP_BITS * i;
		size_t o = s % 8U;
		uint32_t p = ((uint32_t)par[i / 8U] >> (i % 8U)) & 1U;
		uint32_t w = ((uint32_t)data[i] | (p << 8)) << o;

		air[s / 8U] |= (uint8_t)w;
		air[(s / 8U) + 1U] |= (uint8_t)(w >> 8);
	}
	return n;
}

/* SLP_REQ with its CRC_A and valid parity, in @p n bits on air at the buffer. */
static bool is_raw_slp_req(const struct nfct_data *data, size_t n)
{
	static const uint8_t slp[SLP_REQ_LEN] = {SLP_REQ_0, SLP_REQ_1, SLP_REQ_CRC_0,
						 SLP_REQ_CRC_1};
	uint8_t got[SLP_REQ_LEN];
	uint8_t par = 0U;

	if (n != (GROUP_BITS * SLP_REQ_LEN)) {
		return false;
	}
	unpack(data->buf, sizeof(data->buf), n, got, &par);
	for (size_t i = 0; i < SLP_REQ_LEN; i++) {
		if ((got[i] != slp[i]) || (((par >> i) & 1U) != odd_parity(got[i]))) {
			return false;
		}
	}
	return true;
}

/*
 * A frame ended while listening with caller parity: delivered as received,
 * nothing checked (nfct_wait_par()). @p amount is RXD.AMOUNT. Returns 1 when
 * it is dropped and the wait goes on.
 */
static int on_caller_frame(const struct device *dev, struct nfct_evt *evt, uint8_t *rx,
			   size_t rx_cap, uint32_t amount)
{
	struct nfct_data *data = dev->data;
	size_t n = (8U * ((amount & NFCT_AMOUNT_DATABYTES_MASK) >> NFCT_AMOUNT_DATABYTES_SHIFT)) +
		   (amount & NFCT_AMOUNT_DATABITS_MASK);
	size_t bits = data_bits_of(n);

	if (n == 0U) {
		arm_rx(dev);
		return 1;
	}
	LOG_HEXDUMP_DBG(data->buf, DIV_ROUND_UP(n, 8U), "rx on air");
	if (is_raw_slp_req(data, n)) {
		go(dev, NFCT_TASKS_GOSLEEP);
		evt->type = NFCT_EVT_SLEEP;
		return 0;
	}
	if (DIV_ROUND_UP(bits, 8U) > rx_cap) {
		LOG_DBG("frame of %u bits, room for %u bytes", (unsigned int)bits,
			(unsigned int)rx_cap);
		arm_rx(dev);
		return -EMSGSIZE;
	}
	unpack(data->buf, sizeof(data->buf), n, rx, data->rx_par);
	evt->type = NFCT_EVT_FRAME;
	evt->rx_bits = bits;
	data->frame_pending = true;
	data->timeout_seen = false;
	return 0;
}

/* A frame ended. Returns 1 when it is dropped and the wait goes on. */
static int on_frame(const struct device *dev, struct nfct_evt *evt, uint8_t *rx, size_t rx_cap)
{
	struct nfct_data *data = dev->data;
	uint32_t amount = rd(dev, NFCT_RXD_AMOUNT);
	uint32_t status = rd(dev, NFCT_FRAMESTATUS_RX);
	size_t bytes = (amount & NFCT_AMOUNT_DATABYTES_MASK) >> NFCT_AMOUNT_DATABYTES_SHIFT;
	size_t bits = amount & NFCT_AMOUNT_DATABITS_MASK;
	size_t len;

	wr(dev, NFCT_FRAMESTATUS_RX, status);
	data->rx_armed = false;
	if ((status & NFCT_FRAMESTATUS_RX_OVERRUN) != 0U) {
		LOG_DBG("frame longer than the buffer");
		arm_rx(dev);
		return -EMSGSIZE;
	}
	if (data->raw) {
		return on_caller_frame(dev, evt, rx, rx_cap, amount);
	}
	if ((bytes == 0U) && (bits != 0U) && ((status & NFCT_FRAMESTATUS_RX_PARITYSTATUS) == 0U)) {
		/* A short frame has no CRC_A (Digital 2.3 section 6.4): CRCERROR means nothing. */
		rx[0] = data->buf[0] & (uint8_t)BIT_MASK(bits);
		evt->type = NFCT_EVT_FRAME;
		evt->rx_bits = bits;
		data->frame_pending = true;
		data->timeout_seen = false;
		LOG_DBG("short frame of %u bits: 0x%02x", (unsigned int)bits, rx[0]);
		return 0;
	}
	if (((status & (NFCT_FRAMESTATUS_RX_CRCERROR | NFCT_FRAMESTATUS_RX_PARITYSTATUS)) != 0U) ||
	    (bits != 0U) || (bytes <= CRC_A_LEN)) {
		LOG_DBG("frame dropped: status 0x%x, %u bytes and %u bits", status,
			(unsigned int)bytes, (unsigned int)bits);
		/* What arrived, to tell a frame sent without CRC_A from a damaged one. */
		LOG_DBG("dropped frame: ERRORSTATUS 0x%x, NFCTAGSTATE %u",
			rd(dev, NFCT_ERRORSTATUS),
			(unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK));
		/* One line, not a dump; only the first `bytes` octets were received. */
		LOG_DBG("dropped frame, first octets %02x %02x %02x %02x", data->buf[0],
			data->buf[1], data->buf[2], data->buf[3]);
		TRACE("trace: frame dropped, FRAMESTATUS 0x%x, %u bytes %u bits",
		      (unsigned int)status, (unsigned int)bytes, (unsigned int)bits);
		arm_rx(dev);
		return 1;
	}
	len = bytes - CRC_A_LEN;
	LOG_HEXDUMP_DBG(data->buf, len, "rx");
	if ((len == 2U) && (data->buf[0] == SLP_REQ_0) && (data->buf[1] == SLP_REQ_1)) {
		TRACE("trace: SLP_REQ received");
		go(dev, NFCT_TASKS_GOSLEEP);
		evt->type = NFCT_EVT_SLEEP;
		return 0;
	}
	if (len > rx_cap) {
		LOG_DBG("frame of %u bytes, room for %u", (unsigned int)len, (unsigned int)rx_cap);
		arm_rx(dev);
		return -EMSGSIZE;
	}
	(void)memcpy(rx, data->buf, len);
	evt->type = NFCT_EVT_FRAME;
	evt->rx_bits = len * 8U;
	data->frame_pending = true;
	data->timeout_seen = false;
	return 0;
}

static uint32_t us_since(uint32_t cyc)
{
	return k_cyc_to_us_floor32(k_cycle_get_32() - cyc);
}

/*
 * The activation delay and the field re-check (bench candidate, see the top
 * of the file). Returns 1 when there is nothing to report, as handle().
 */
static int act_step(const struct device *dev, struct nfct_evt *evt)
{
	struct nfct_data *data = dev->data;
	uint32_t present;
	uint32_t since;
	bool kept;

	/* Field events in the window are not acted on; a loss counts at the re-check. */
	if ((data->todo & NFCT_INT_FIELDLOST) != 0U) {
		data->lost_in_window = true;
	}
	data->todo &= ~(NFCT_INT_FIELDLOST | NFCT_INT_FIELDDETECTED);
	if (data->act_due) {
		since = us_since(data->t_field);
		if (since < data->delay_us) {
			return 1;
		}
		data->act_due = false;
		autocolres(dev, true);
		wr(dev, NFCT_TASKS_ACTIVATE, NFCT_TRIGGER);
		note(dev, REC_DELAY_ACTIVATE);
		data->t_act = k_cycle_get_32();
		data->activated = true;
		data->check_due = true;
		k_timer_start(&data->delay_timer, K_USEC(data->delay_us), K_NO_WAIT);
		TRACE("trace: TASKS_ACTIVATE issued %u us after field detection, crystal %d, "
		      "NFCTAGSTATE %u",
		      (unsigned int)since, (int)data->clock,
		      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK));
		return 1;
	}
	since = us_since(data->t_act);
	if (since < data->delay_us) {
		return 1;
	}
	data->check_due = false;
	present = rd(dev, NFCT_FIELDPRESENT);
	kept = ((present & NFCT_FIELDPRESENT_FIELDPRESENT) != 0U) && !data->lost_in_window;
	TRACE("trace: field re-check %u us after TASKS_ACTIVATE: FIELDPRESENT 0x%x NFCTAGSTATE %u, "
	      "FIELDLOST in window %d: %s",
	      (unsigned int)since, (unsigned int)present,
	      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK),
	      (int)data->lost_in_window, kept ? "kept" : "lost");
	if (kept) {
		return 1;
	}
	/* Gone: to the sense mode (no FIELDLOST comes there, 8.13.2), then a field loss. */
	wr(dev, NFCT_TASKS_SENSE, NFCT_TRIGGER);
	note(dev, REC_RECHECK_SENSE);
	return on_field_lost(dev, evt);
}

/* Handle what was recorded, in order. 1: nothing to report. */
static int handle(const struct device *dev, struct nfct_evt *evt, uint8_t *rx, size_t rx_cap)
{
	struct nfct_data *data = dev->data;
	int ret;

	if (data->field_off_due) {
		data->field_off_due = false;
		evt->type = NFCT_EVT_FIELD_OFF;
		return 0;
	}
	if (data->act_due || data->check_due) {
		ret = act_step(dev, evt);
		if (ret != 1) {
			return ret;
		}
	}
	if ((data->todo & NFCT_INT_FIELDLOST) != 0U) {
		data->todo &= ~NFCT_INT_FIELDLOST;
		ret = on_field_lost(dev, evt);
		if (ret != 1) {
			return ret;
		}
	}
	if ((data->todo & NFCT_INT_FIELDDETECTED) != 0U) {
		data->todo &= ~NFCT_INT_FIELDDETECTED;
		ret = on_field_detected(dev, evt);
		if (ret != 1) {
			return ret;
		}
	}
	if ((data->todo & NFCT_INT_SELECTED) != 0U) {
		if (data->selected) {
			/*
			 * Selected again without the driver seeing the way out:
			 * collision resolution restarted (only when it stays on,
			 * section 8.13.8). The way out first, SELECTED next.
			 */
			data->selected = false;
			data->rx_armed = false;
			data->frame_pending = false;
			LOG_DBG("selected again");
			evt->type = NFCT_EVT_SLEEP;
			return 0;
		}
		data->todo &= ~NFCT_INT_SELECTED;
		if (data->field && atomic_test_and_clear_bit(&data->isr, ISR_SEL_HW)) {
			on_selected(dev, evt);
			return 0;
		}
	}
	/* Before a frame: a timeout recorded with it belongs to the frame before. */
	if ((data->todo & NFCT_INT_ERROR) != 0U) {
		handle_error(dev);
	}
	if ((data->todo & NFCT_INT_RXFRAMEEND) != 0U) {
		data->todo &= ~NFCT_INT_RXFRAMEEND;
		if (data->selected && data->rx_armed) {
			ret = on_frame(dev, evt, rx, rx_cap);
			if (ret != 1) {
				return ret;
			}
		}
	}
	/* Left over from a transmission, a receive armed or collision resolution. */
	data->todo &= ~(NFCT_INT_STARTED | NFCT_INT_TXFRAMEEND | NFCT_INT_AUTOCOLRESSTARTED |
			NFCT_INT_TRACED);
	return 1;
}

/*
 * Wait for the semaphore until @p end. -ECANCELED when the cancel function
 * says so after the wake-up, -EAGAIN at the end, 0 otherwise.
 */
static int sleep_until(const struct device *dev, k_timepoint_t end)
{
	struct nfct_data *data = dev->data;
	int ret = k_sem_take(&data->wake, sys_timepoint_timeout(end));

	if ((data->cancel != NULL) && data->cancel(data->cancel_ctx)) {
		return -ECANCELED;
	}
	return (ret == 0) ? 0 : -EAGAIN;
}

/*
 * SEL_RES bits the listener presents: PROTOCOL (section 8.13.14.73), and with
 * CONFIG_NFC_STACK_NFCT_SELRES_RFU also the RFU bits of NFCT_SELRES_RFU_BENCH_MASK,
 * which the section says shall be 0 (a departure, Kconfig help).
 */
static uint32_t selres_allowed(void)
{
	return NFCT_SELRES_PROTOCOL_MASK |
	       (IS_ENABLED(CONFIG_NFC_STACK_NFCT_SELRES_RFU) ? NFCT_SELRES_RFU_BENCH_MASK : 0U);
}

int nfct_check_id(const struct nfct_id *id)
{
	static const uint8_t len_of_size[] = {4U, 7U, 10U};
	uint32_t size;
	uint32_t sdd;

	if (id == NULL) {
		return -EINVAL;
	}
	size = FIELD_GET(NFCT_SENSRES_NFCIDSIZE_MASK, id->sens_res[0]);
	sdd = id->sens_res[0] & NFCT_SENSRES_BITFRAMESDD_MASK;
	if ((size >= ARRAY_SIZE(len_of_size)) || (len_of_size[size] != id->nfcid1_len) ||
	    ((sdd & (sdd - 1U)) != 0U)) {
		return -EINVAL;
	}
	if (((id->sens_res[0] & NFCT_SENSRES_RFU5) != 0U) ||
	    ((((uint32_t)id->sens_res[1] << 8) & NFCT_SENSRES_RFU74_MASK) != 0U) ||
	    ((id->sel_res & ~selres_allowed()) != 0U)) {
		return -ENOTSUP;
	}
	return 0;
}

/* NFCID1 byte allocation, datasheet section 8.13.8, Table 43: the last byte in bits 7:0. */
static uint32_t id_word(const uint8_t *b, size_t n)
{
	uint32_t w = 0U;

	for (size_t i = 0; i < n; i++) {
		w = (w << 8) | b[i];
	}
	return w;
}

static void program_id(const struct device *dev, const struct nfct_id *id)
{
	const uint8_t *n = id->nfcid1;
	size_t len = id->nfcid1_len;

	wr(dev, NFCT_SENSRES, (uint32_t)id->sens_res[0] | ((uint32_t)id->sens_res[1] << 8));
	wr(dev, NFCT_SELRES, id->sel_res);
	wr(dev, NFCT_NFCID1_THIRDLAST, (len == 10U) ? id_word(n, 3U) : 0U);
	wr(dev, NFCT_NFCID1_SECONDLAST,
	   (len == 10U) ? id_word(&n[3], 3U) : ((len == 7U) ? id_word(n, 3U) : 0U));
	wr(dev, NFCT_NFCID1_LAST, id_word(&n[len - 4U], 4U));
}

int nfct_open(const struct device *dev, nfct_cancel_fn cancel, const void *ctx)
{
	struct nfct_data *data;
	int ret;

	if (dev == NULL) {
		LOG_DBG("%s: invalid argument", __func__);
		return -EINVAL;
	}
	data = dev->data;
	if (data->open) {
		LOG_DBG("%s: already in that state", __func__);
		return -EALREADY;
	}
	if (!device_is_ready(dev) || !nfct_hw_clock_ready(hw_of(dev))) {
		LOG_DBG("open: device or clock controller not ready");
		return -ENODEV;
	}
	k_sem_reset(&data->wake);
	TRACE("trace: open");
	ret = quiet(dev);
	if (ret != 0) {
		return ret;
	}
	data->cancel = cancel;
	data->cancel_ctx = ctx;
	data->open = true;
	LOG_DBG("open");
	return 0;
}

int nfct_close(const struct device *dev)
{
	struct nfct_data *data = dev->data;
	int ret;

	if (!data->open) {
		LOG_DBG("%s: already in that state", __func__);
		return -EALREADY;
	}
	TRACE("trace: close");
	ret = quiet(dev);
	k_sem_reset(&data->wake);
	data->open = false;
	data->cancel = NULL;
	data->cancel_ctx = NULL;
	LOG_DBG("closed: %d", ret);
	return ret;
}

int nfct_reset(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	if (!data->open) {
		LOG_DBG("reset: not open");
		return -EBUSY;
	}
	LOG_DBG("reset");
	TRACE("trace: reset");
	return quiet(dev);
}

int nfct_listen_start(const struct device *dev, const struct nfct_id *id)
{
	return nfct_listen_start_opts(dev, id, 0U);
}

int nfct_listen_start_opts(const struct device *dev, const struct nfct_id *id, uint32_t opts)
{
	struct nfct_data *data = dev->data;
	int ret;

	if ((opts & ~(uint32_t)NFCT_LISTEN_CALLER_PARITY) != 0U) {
		LOG_DBG("%s: invalid argument", __func__);
		return -EINVAL;
	}
	if (!data->open) {
		LOG_DBG("%s: not open, not listening, or no frame in that state", __func__);
		return -EBUSY;
	}
	if (data->listening) {
		LOG_DBG("%s: already in that state", __func__);
		return -EALREADY;
	}
	ret = nfct_check_id(id);
	if (ret != 0) {
		return ret;
	}
	TRACE("trace: listen start%s",
	      ((opts & NFCT_LISTEN_CALLER_PARITY) != 0U) ? ", caller parity" : "");
	ret = quiet(dev);
	if (ret != 0) {
		return ret;
	}
	program_id(dev, id);
	data->raw = (opts & NFCT_LISTEN_CALLER_PARITY) != 0U;
	wr(dev, NFCT_FRAMEDELAYMODE, NFCT_FRAMEDELAYMODE_WINDOWGRID);
	wr(dev, NFCT_FRAMEDELAYMIN, NFCT_FRAME_DELAY_MIN_FC);
	wr(dev, NFCT_FRAMEDELAYMAX, NFCT_FRAME_DELAY_COLRES_FC);
	wr(dev, NFCT_RXD_FRAMECONFIG,
	   NFCT_RXD_FRAMECONFIG_PARITY | NFCT_RXD_FRAMECONFIG_SOF | NFCT_RXD_FRAMECONFIG_CRC16RX);
	/* Also after a session with caller parity that was stopped while selected. */
	wr(dev, NFCT_TXD_FRAMECONFIG, NFCT_TXD_FRAMECONFIG_RESET);
	wr(dev, NFCT_PACKETPTR, (uint32_t)(uintptr_t)data->buf);
	wr(dev, NFCT_MAXLEN, NFCT_MAXLEN_MAX);
	wr(dev, NFCT_SHORTS, NFCT_SHORTS_FIELDLOST_SENSE);
	autocolres(dev, true);
	if (!CLOCK_PER_FIELD) {
		ret = clock_on(dev);
		if (ret != 0) {
			(void)quiet(dev);
			return ret;
		}
		TRACE("trace: crystal held from listen start to listen stop");
	}
	data->delay_us = nfct_hw_activate_delay_us(hw_of(dev));
	TRACE("trace: activation delay %u us (Kconfig %u)", (unsigned int)data->delay_us,
	      (unsigned int)CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US);
	if (data->delay_us != 0U) {
		/* The first FIELDDETECTED comes in the sense mode: the handler times it. */
		atomic_set_bit(&data->isr, ISR_FIELD_ARM);
	}
	/* The crystal runs from here to the stop: the shortcut may activate (8.13.1). */
	data->act_short = !CLOCK_PER_FIELD && (data->delay_us == 0U);
	if (data->act_short) {
		wr(dev, NFCT_SHORTS,
		   NFCT_SHORTS_FIELDLOST_SENSE | NFCT_SHORTS_FIELDDETECTED_ACTIVATE);
	}
	atomic_set_bit(&data->isr, ISR_SELECT);
	ints(dev, NFCT_INT_USED);
	/* The sense mode: activated at the first FIELDDETECTED, never without a field. */
	wr(dev, NFCT_TASKS_SENSE, NFCT_TRIGGER);
	note(dev, REC_LISTEN_SENSE);
	data->activated = false;
	data->listening = true;
	TRACE("trace: listen start, SENSRES 0x%04x SELRES 0x%02x, NFCID1 of %u bytes, "
	      "FRAMEDELAYMIN %u MAX %u, INTEN 0x%05x, PADCONFIG 0x%x",
	      rdu(dev, NFCT_SENSRES), rdu(dev, NFCT_SELRES), id->nfcid1_len,
	      rdu(dev, NFCT_FRAMEDELAYMIN), rdu(dev, NFCT_FRAMEDELAYMAX), rdu(dev, NFCT_INTEN),
	      rdu(dev, NFCT_PADCONFIG));
	TRACE("trace: TASKS_SENSE at listen start; NFCTAGSTATE %u",
	      (unsigned int)(rd(dev, NFCT_NFCTAGSTATE) & NFCT_NFCTAGSTATE_MASK));
	LOG_DBG("listening: SENS_RES %02x %02x, SEL_RES %02x, NFCID1 of %u bytes%s",
		id->sens_res[0], id->sens_res[1], id->sel_res, id->nfcid1_len,
		data->raw ? ", caller parity" : "");
	return 0;
}

int nfct_listen_stop(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	if (!data->open) {
		LOG_DBG("%s: not open, not listening, or no frame in that state", __func__);
		return -EBUSY;
	}
	if (!data->listening) {
		LOG_DBG("%s: already in that state", __func__);
		return -EALREADY;
	}
	LOG_DBG("listen stop");
	TRACE("trace: listen stop");
	return quiet(dev);
}

int nfct_wait(const struct device *dev, struct nfct_evt *evt, uint8_t *rx, size_t rx_cap,
	      k_timeout_t timeout)
{
	return nfct_wait_par(dev, evt, rx, NULL, rx_cap, timeout);
}

int nfct_wait_par(const struct device *dev, struct nfct_evt *evt, uint8_t *rx, uint8_t *rx_par,
		  size_t rx_cap, k_timeout_t timeout)
{
	struct nfct_data *data = dev->data;
	k_timepoint_t end = sys_timepoint_calc(timeout);
	int ret;

	if ((evt == NULL) || (rx == NULL) || (rx_cap == 0U)) {
		LOG_DBG("%s: invalid argument", __func__);
		return -EINVAL;
	}
	if (!data->open || !data->listening || data->frame_pending) {
		LOG_DBG("%s: not open, not listening, or no frame in that state", __func__);
		return -EBUSY;
	}
	if (data->raw && (rx_par == NULL)) {
		LOG_DBG("%s: caller parity needs a parity buffer", __func__);
		return -EINVAL;
	}
	data->rx_par = rx_par;
	for (;;) {
		pull(data);
		ret = handle(dev, evt, rx, rx_cap);
		if (ret != 1) {
			return ret;
		}
		if (K_TIMEOUT_EQ(timeout, K_NO_WAIT)) {
			return -EAGAIN;
		}
		ret = sleep_until(dev, end);
		if (ret == -ECANCELED) {
			return ret;
		}
		if (ret == -EAGAIN) {
			pull(data);
			ret = handle(dev, evt, rx, rx_cap);
			return (ret == 1) ? -EAGAIN : ret;
		}
	}
}

/*
 * Wait for the event @p bit of a transmission. -ETIMEDOUT when the field
 * went or the frame delay timed out, -EIO when the event did not come by
 * @p end, -ECANCELED as sleep_until().
 */
static int wait_tx(const struct device *dev, uint32_t bit, k_timepoint_t end)
{
	struct nfct_data *data = dev->data;
	int ret = 0;

	for (;;) {
		pull(data);
		if ((data->todo & bit) != 0U) {
			data->todo &= ~bit;
			return 0;
		}
		if ((data->todo & NFCT_INT_ERROR) != 0U) {
			handle_error(dev);
		}
		if (((data->todo & NFCT_INT_FIELDLOST) != 0U) || data->timeout_seen) {
			LOG_DBG("transmission given up: field lost or frame delay timeout");
			return -ETIMEDOUT;
		}
		if (ret == -EAGAIN) {
			LOG_DBG("no event 0x%x from the peripheral", bit);
			return -EIO;
		}
		ret = sleep_until(dev, end);
		if (ret == -ECANCELED) {
			return ret;
		}
	}
}

/* Air time of a frame of @p air_bits between SoF and EoF, and the wait before it. */
static k_timepoint_t tx_end_by(size_t air_bits)
{
	uint64_t fc = NFCT_FRAME_DELAY_MIN_FC + NFCT_BIT_FC;

	/* SoF, the bits, EoF. */
	fc += (uint64_t)NFCT_BIT_FC * (1U + air_bits + 1U);
	return sys_timepoint_calc(
		K_USEC((uint32_t)((fc * 100U) / 1356U) + 1U + (NFCT_TRANSPORT_MS * 1000U)));
}

static bool send_args_ok(const uint8_t *tx, size_t tx_bits, uint32_t flags)
{
	const uint32_t known = NFCT_SEND_CRC | NFCT_SEND_THEN_SLEEP | NFCT_SEND_THEN_IDLE;
	bool whole = ((tx_bits % 8U) == 0U) && (tx_bits >= 8U) && (tx_bits <= 8U * NFCT_MAX_FRAME);
	bool part = (tx_bits >= 1U) && (tx_bits <= 7U);

	return (tx != NULL) && ((flags & ~known) == 0U) && (whole || part) &&
	       !(part && ((flags & NFCT_SEND_CRC) != 0U)) &&
	       ((flags & (NFCT_SEND_THEN_SLEEP | NFCT_SEND_THEN_IDLE)) !=
		(NFCT_SEND_THEN_SLEEP | NFCT_SEND_THEN_IDLE));
}

/*
 * The frame that waits is answered now: it no longer waits. 0 when the
 * answer can go; -ETIMEDOUT when the field went or the reply time passed.
 */
static int send_begin(const struct device *dev)
{
	struct nfct_data *data = dev->data;
	uint32_t since;

	data->frame_pending = false;
	pull(data);
	if ((data->todo & NFCT_INT_ERROR) != 0U) {
		handle_error(dev);
	}
	if (((data->todo & NFCT_INT_FIELDLOST) != 0U) || !data->selected) {
		LOG_DBG("send: the field went");
		return -ETIMEDOUT;
	}
	since = k_cyc_to_us_floor32(k_cycle_get_32() - (uint32_t)atomic_get(&data->rx_end));
	if (data->timeout_seen || (since > NFCT_REPLY_US)) {
		LOG_DBG("send: %u us after the frame, too late", since);
		arm_rx(dev);
		return -ETIMEDOUT;
	}
	return 0;
}

/*
 * Send the frame in the buffer: @p bits for TXD.AMOUNT, assembled with
 * @p cfg (TXD.FRAMECONFIG), @p air_bits on air between SoF and EoF.
 */
static int send_buf(const struct device *dev, size_t bits, uint32_t cfg, size_t air_bits,
		    uint32_t flags)
{
	struct nfct_data *data = dev->data;
	int ret;

	wr(dev, NFCT_TXD_FRAMECONFIG, cfg);
	wr(dev, NFCT_TXD_AMOUNT, ((bits / 8U) << NFCT_AMOUNT_DATABYTES_SHIFT) | (bits % 8U));
	wr(dev, NFCT_PACKETPTR, (uint32_t)(uintptr_t)data->buf);
	/* A STARTED of the receive armed before is not this transmission's. */
	wr(dev, NFCT_EVENTS_STARTED, 0U);
	/* Nor is a frame start before it (the handler reads it, nfct_isr()). */
	wr(dev, NFCT_EVENTS_RXFRAMESTART, 0U);
	(void)atomic_and(&data->fired, ~(atomic_val_t)(NFCT_INT_STARTED | NFCT_INT_TXFRAMEEND));
	data->todo &= ~(NFCT_INT_STARTED | NFCT_INT_TXFRAMEEND);
	wr(dev, NFCT_MAXLEN, DIV_ROUND_UP(bits, 8U));
	/* From here the handler sets MAXLEN back at STARTED. */
	atomic_set_bit(&data->isr, ISR_TX);
	wr(dev, NFCT_TASKS_STARTTX, NFCT_TRIGGER);
	/* The frame is dumped once the transmit task is started, not before it. */
	LOG_HEXDUMP_DBG(data->buf, DIV_ROUND_UP(bits, 8U), "tx");

	ret = wait_tx(dev, NFCT_INT_STARTED, sys_timepoint_calc(K_MSEC(NFCT_TRANSPORT_MS)));
	if (atomic_test_and_clear_bit(&data->isr, ISR_TX) && (ret == 0)) {
		/* Not done by the handler (cannot happen while it runs): done here. */
		wr(dev, NFCT_MAXLEN, NFCT_MAXLEN_MAX);
	}
	if (ret == 0) {
		ret = wait_tx(dev, NFCT_INT_TXFRAMEEND, tx_end_by(air_bits));
	}
	if (ret == -ETIMEDOUT) {
		if ((data->todo & NFCT_INT_FIELDLOST) == 0U) {
			arm_rx(dev);
		}
		return ret;
	}
	if ((ret == -EIO) || (ret == -ECANCELED)) {
		/*
		 * The frame still waits (rf.h, nfcs_rf_listen_send()): the
		 * transmission is stopped and MAXLEN set back, so that a skip
		 * or a second answer may follow.
		 */
		wr(dev, NFCT_TASKS_STOPTX, NFCT_TRIGGER);
		(void)atomic_clear_bit(&data->isr, ISR_TX);
		wr(dev, NFCT_MAXLEN, NFCT_MAXLEN_MAX);
		data->frame_pending = true;
		return ret;
	}
	if (ret != 0) {
		return ret;
	}
	data->rx_armed = true;
	if ((flags & NFCT_SEND_THEN_SLEEP) != 0U) {
		go(dev, NFCT_TASKS_GOSLEEP);
	} else if ((flags & NFCT_SEND_THEN_IDLE) != 0U) {
		go(dev, NFCT_TASKS_GOIDLE);
	} else {
		/* Stays selected; the receiver is armed. */
	}
	return 0;
}

int nfct_send(const struct device *dev, const uint8_t *tx, size_t tx_bits, uint32_t flags)
{
	struct nfct_data *data = dev->data;
	bool crc = (flags & NFCT_SEND_CRC) != 0U;
	size_t bytes = (tx_bits / 8U) + (crc ? CRC_A_LEN : 0U);
	int ret;

	if (!send_args_ok(tx, tx_bits, flags)) {
		LOG_DBG("%s: invalid argument", __func__);
		return -EINVAL;
	}
	if (!data->open || !data->listening || !data->frame_pending) {
		LOG_DBG("%s: not open, not listening, or no frame in that state", __func__);
		return -EBUSY;
	}
	if (data->raw && (tx_bits >= 8U)) {
		LOG_DBG("%s: whole bytes with caller parity go through nfct_send_par()", __func__);
		return -EINVAL;
	}
	ret = send_begin(dev);
	if (ret != 0) {
		return ret;
	}
	(void)memcpy(data->buf, tx, DIV_ROUND_UP(tx_bits, 8U));
	/* Parity on: none is added after a partial last byte (section 8.13.5). */
	return send_buf(dev, tx_bits,
			NFCT_TXD_FRAMECONFIG_PARITY | NFCT_TXD_FRAMECONFIG_SOF |
				(crc ? NFCT_TXD_FRAMECONFIG_CRC16TX : 0U),
			(GROUP_BITS * bytes) + (tx_bits % 8U), flags);
}

int nfct_send_par(const struct device *dev, const uint8_t *tx, const uint8_t *tx_par,
		  size_t tx_bits, uint32_t flags)
{
	const uint32_t then = NFCT_SEND_THEN_SLEEP | NFCT_SEND_THEN_IDLE;
	struct nfct_data *data = dev->data;
	bool whole = ((tx_bits % 8U) == 0U) && (tx_bits >= 8U);
	bool part = (tx_bits >= 1U) && (tx_bits <= 7U);
	size_t bits;
	int ret;

	if ((tx == NULL) || ((flags & ~then) != 0U) || ((flags & then) == then) ||
	    !(whole || part) || (whole && (tx_par == NULL))) {
		LOG_DBG("%s: invalid argument", __func__);
		return -EINVAL;
	}
	if (!data->open || !data->listening || !data->frame_pending) {
		LOG_DBG("%s: not open, not listening, or no frame in that state", __func__);
		return -EBUSY;
	}
	if (!data->raw) {
		LOG_DBG("%s: not listening with caller parity", __func__);
		return -EINVAL;
	}
	if ((tx_bits / 8U) > NFCT_RAW_MAX_FRAME) {
		LOG_DBG("%s: %u bytes above %u", __func__, (unsigned int)(tx_bits / 8U),
			NFCT_RAW_MAX_FRAME);
		return -EMSGSIZE;
	}
	ret = send_begin(dev);
	if (ret != 0) {
		return ret;
	}
	if (part) {
		/* A frame of fewer than 8 bits has no parity bit (Digital 2.3 section 6.3.2). */
		data->buf[0] = tx[0];
		bits = tx_bits;
	} else {
		bits = pack(tx, tx_par, tx_bits / 8U, data->buf);
	}
	/* Parity and CRC off, unused bits of the last byte discarded at its end (8.13.5). */
	return send_buf(dev, bits, NFCT_TXD_FRAMECONFIG_SOF, bits, flags);
}

int nfct_skip(const struct device *dev, enum nfct_next next)
{
	struct nfct_data *data = dev->data;

	if ((next != NFCT_NEXT_KEEP) && (next != NFCT_NEXT_IDLE) && (next != NFCT_NEXT_SLEEP)) {
		LOG_DBG("%s: invalid argument", __func__);
		return -EINVAL;
	}
	if (!data->open || !data->listening || !data->frame_pending) {
		LOG_DBG("%s: not open, not listening, or no frame in that state", __func__);
		return -EBUSY;
	}
	data->frame_pending = false;
	TRACE("trace: skip, next %d", (int)next);
	switch (next) {
	case NFCT_NEXT_IDLE:
		go(dev, NFCT_TASKS_GOIDLE);
		break;
	case NFCT_NEXT_SLEEP:
		go(dev, NFCT_TASKS_GOSLEEP);
		break;
	default:
		arm_rx(dev);
		break;
	}
	return 0;
}

void nfct_dump(const struct device *dev)
{
	const struct nfct_data *data = dev->data;

	/* Section 8.13.14: state, status, configuration and pad registers. */
	LOG_INF("dump: NFCTAGSTATE %u SLEEPSTATE 0x%x FIELDPRESENT 0x%x ERRORSTATUS 0x%x "
		"FRAMESTATUS 0x%x",
		rdu(dev, NFCT_NFCTAGSTATE), rdu(dev, NFCT_SLEEPSTATE), rdu(dev, NFCT_FIELDPRESENT),
		rdu(dev, NFCT_ERRORSTATUS), rdu(dev, NFCT_FRAMESTATUS_RX));
	LOG_INF("dump: INTEN 0x%05x SHORTS 0x%x AUTOCOLRESCONFIG 0x%x SENSRES 0x%04x SELRES 0x%02x",
		rdu(dev, NFCT_INTEN), rdu(dev, NFCT_SHORTS), rdu(dev, NFCT_AUTOCOLRESCONFIG),
		rdu(dev, NFCT_SENSRES), rdu(dev, NFCT_SELRES));
	LOG_INF("dump: FRAMEDELAYMODE %u MIN %u MAX %u, PADCONFIG 0x%x MODULATIONCTRL 0x%x "
		"MODULATIONPSEL 0x%08x",
		rdu(dev, NFCT_FRAMEDELAYMODE), rdu(dev, NFCT_FRAMEDELAYMIN),
		rdu(dev, NFCT_FRAMEDELAYMAX), rdu(dev, NFCT_PADCONFIG),
		rdu(dev, NFCT_MODULATIONCTRL), rdu(dev, NFCT_MODULATIONPSEL));
	LOG_INF("dump: open %d listening %d activated %d field %d selected %d clock %d",
		(int)data->open, (int)data->listening, (int)data->activated, (int)data->field,
		(int)data->selected, (int)data->clock);
}

void nfct_wake(const struct device *dev)
{
	struct nfct_data *data = dev->data;

	k_sem_give(&data->wake);
}

static int nfct_pm_action(const struct device *dev, enum pm_device_action action)
{
	struct nfct_data *data = dev->data;
	enum pm_device_state state = PM_DEVICE_STATE_ACTIVE;

	switch (action) {
	case PM_DEVICE_ACTION_SUSPEND:
		/*
		 * With runtime PM a counted reference is the holder's claim on the
		 * peripheral (the runtime suspend has dropped its own already),
		 * except during a delayed suspend, whose state is suspending: a get
		 * that arrives then raises the count before it waits for it.
		 * Without runtime PM the open flag is.
		 */
		(void)pm_device_state_get(dev, &state);
		if (pm_device_runtime_is_enabled(dev) ? ((pm_device_runtime_usage(dev) > 0) &&
							 (state != PM_DEVICE_STATE_SUSPENDING))
						      : data->open) {
			LOG_DBG("suspend refused: in use");
			return -EBUSY;
		}
		/*
		 * Disabled is its lowest-power state; it is disabled already when not open.
		 * The two register writes cannot fail, so this suspend never fails, and the
		 * one Zephyr's delayed suspend work runs (it asserts a return of 0) needs no
		 * case of its own. nfct_open() programs everything, so the next RESUME owes
		 * no restore.
		 */
		ints(dev, 0U);
		wr(dev, NFCT_TASKS_DISABLE, NFCT_TRIGGER);
		return 0;
	case PM_DEVICE_ACTION_RESUME:
	case PM_DEVICE_ACTION_TURN_ON:
		/* Nothing to restore: nfct_open() programs everything. */
		return 0;
	default:
		return -ENOTSUP;
	}
}

/* The activation delay or the re-check is due: wake the owner thread. */
static void delay_expired(struct k_timer *timer)
{
	const struct device *dev = k_timer_user_data_get(timer);
	struct nfct_data *data = dev->data;

	k_sem_give(&data->wake);
}

static int nfct_init(const struct device *dev)
{
	const struct nfct_config *config = dev->config;
	struct nfct_data *data = dev->data;

	(void)k_sem_init(&data->wake, 0, 1);
	k_timer_init(&data->delay_timer, delay_expired, NULL);
	k_timer_user_data_set(&data->delay_timer, (void *)dev);
	ints(dev, 0U);
	wr(dev, NFCT_SHORTS, 0U);
	wr(dev, NFCT_TASKS_DISABLE, NFCT_TRIGGER);
	for (size_t i = 0; i < ARRAY_SIZE(events); i++) {
		wr(dev, events[i].reg, 0U);
	}
	config->irq_connect();
	return pm_device_driver_init(dev, nfct_pm_action);
}

#define NFCT_DEFINE(inst, name)                                                                    \
	static void name##_irq_connect_##inst(void)                                                \
	{                                                                                          \
		IRQ_CONNECT(DT_INST_IRQN(inst), DT_INST_IRQ(inst, priority), nfct_isr,             \
			    DEVICE_DT_INST_GET(inst), 0);                                          \
		irq_enable(DT_INST_IRQN(inst));                                                    \
	}                                                                                          \
	static const struct nfct_config name##_config_##inst = {                                   \
		.hw = {.base = DT_INST_REG_ADDR(inst), .irq = DT_INST_IRQN(inst)},                 \
		.irq_connect = name##_irq_connect_##inst,                                          \
	};                                                                                         \
	static struct nfct_data name##_data_##inst;                                                \
	PM_DEVICE_DT_INST_DEFINE(inst, nfct_pm_action);                                            \
	DEVICE_DT_INST_DEFINE(inst, nfct_init, PM_DEVICE_DT_INST_GET(inst), &name##_data_##inst,   \
			      &name##_config_##inst, POST_KERNEL,                                  \
			      CONFIG_NFC_STACK_NFCT_INIT_PRIORITY, NULL);

#define DT_DRV_COMPAT nordic_nrf_nfct
DT_INST_FOREACH_STATUS_OKAY_VARGS(NFCT_DEFINE, nfct)
#undef DT_DRV_COMPAT

#define DT_DRV_COMPAT nordic_nrf_nfct_v2
DT_INST_FOREACH_STATUS_OKAY_VARGS(NFCT_DEFINE, nfct_v2)
#undef DT_DRV_COMPAT
