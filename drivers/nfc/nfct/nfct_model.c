/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: Nordic nRF54LM20A/B Datasheet v1.0, sections 8.1.7, 8.1.9, 8.1.10 (events, shortcuts,
 *          interrupts), 8.13.1, 8.13.2 (Figure 69), 8.13.4 to 8.13.8 (Table 43) and 8.13.14;
 *          NFC Forum Digital Protocol 2.3, sections 6.3, 6.4 (CRC_A), 6.6.1, 6.6.2, 6.6.3,
 *          6.7.1, 6.7.2, 6.8.1, 6.8.2 (Tables 18 to 20), 6.9.1 (Table 21), 6.10.1 (Table 22);
 *          Zephyr 4.5 include/zephyr/sys/crc.h (crc16_ccitt)
 */

/*
 * A model of the NFCT peripheral behind nfct_hw.h; see nfct_model.h.
 *
 * Time. Nothing on air takes time except a transmission, which ends on a
 * timer after its air time so that the driver sees STARTED before
 * TXFRAMEEND, as on the peripheral. The frame delay timer counts only what
 * nfct_model_advance_fc() hands it.
 *
 * Air. A frame goes between the reader and the model as its bits on air
 * (nfct_model.h); assemble() and disassemble() play the frame assembler and
 * disassembler on them.
 */

#include <errno.h>
#include <string.h>

#include <cmsis_core.h>
#include <zephyr/kernel.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include "nfct_hw.h"
#include "nfct_model.h"

/* CRC_A preset, Digital 2.3 section 6.4 (Requirements 6.4.1.3). */
#define CRC_A_PRESET 0x6363U

/* Commands, Digital 2.3 sections 6.6.1 (SENS_REQ), 6.6.2 (ALL_REQ), 6.7.1, 6.8.1 and 6.9.1. */
#define SENS_REQ        0x26U
#define ALL_REQ         0x52U
#define SEL_CL1         0x93U
#define SEL_STEP        0x02U
#define NVB_SEL         0x70U
#define CASCADE_TAG     0x88U
#define SEL_RES_CASCADE 0x04U
#define SLP_REQ_0       0x50U
#define SLP_REQ_1       0x00U
#define SHORT_BITS      7U

/* One bit duration in carrier periods; FDTA,LISTEN of Digital 2.3 Table 22. */
#define BIT_FC    128U
#define FDT_ADJ_0 20U
#define FDT_ADJ_1 84U

/* A byte and its parity bit on air (Digital 2.3 section 6.3.3). */
#define GROUP_BITS 9U

/* Register file: offsets 0 to PADCONFIG. */
#define REG_COUNT ((NFCT_PADCONFIG / 4U) + 1U)

/* SELRES bits the model refuses: the RFU fields, less those the departure option allows. */
static uint32_t selres_refused(void)
{
	uint32_t m = NFCT_SELRES_RFU_MASK;

	if (IS_ENABLED(CONFIG_NFC_STACK_NFCT_SELRES_RFU)) {
		m &= ~NFCT_SELRES_RFU_BENCH_MASK;
	}
	return m;
}

static const struct {
	uint32_t reg;
	uint32_t bit;
} model_events[] = {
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

static struct model {
	struct k_spinlock lock;
	uint32_t regs[REG_COUNT];
	unsigned int irq;
	bool irq_known;
	enum nfct_model_state state;
	bool field;
	/* Collision resolution as taken at ACTIVATE (8.13.14.71), off from ACTIVE_A (8.13.8). */
	bool autocol;
	void (*tx_started_hook)(void);
	void (*shorts_hook)(uint32_t val);
	unsigned int clock_refs;
	bool stuck;
	uint8_t level;
	bool rx_armed;
	uintptr_t rx_ptr;
	uint32_t rx_max;
	uint32_t rx_cfg;
	bool tx_busy;
	struct nfct_model_frame tx;
	bool fdt_running;
	bool fdt_expired;
	uint32_t fdt_fc;
	uint8_t last_bit;
	struct nfct_model_frame log[NFCT_MODEL_LOG_LEN];
	size_t sent_total;
	unsigned int frames_lost;
	unsigned int violations;
	const char *reason;
	unsigned int accesses;
	uint32_t faults;
	/* nfct_model_activate_delay(): least microseconds from field on to ACTIVATE, 0 for none. */
	uint32_t act_delay_us;
	/* k_cycle_get_32() when the field came on. */
	uint32_t field_on_cyc;
	unsigned int act_ignored;
} m;

static void tx_done(struct k_timer *timer);

static bool bit_of(const uint8_t *b, size_t i)
{
	return ((b[i / 8U] >> (i % 8U)) & 1U) != 0U;
}

static void put_bit(uint8_t *b, size_t i, bool v)
{
	if (v) {
		b[i / 8U] |= (uint8_t)BIT(i % 8U);
	} else {
		b[i / 8U] &= (uint8_t)~BIT(i % 8U);
	}
}

/* Append the @p bits low bits of @p v, least significant first, at bit *@p n of @p air. */
static void air_put(uint8_t *air, size_t *n, uint32_t v, size_t bits)
{
	for (size_t i = 0; i < bits; i++) {
		put_bit(air, *n, ((v >> i) & 1U) != 0U);
		(*n)++;
	}
}

/* The odd parity bit of @p b (Digital 2.3 section 6.3.3). */
static uint32_t odd_par(uint8_t b)
{
	uint32_t ones = 0U;

	for (unsigned int i = 0U; i < 8U; i++) {
		ones += (b >> i) & 1U;
	}
	return (ones & 1U) ^ 1U;
}

/* One byte as a Standard Frame carries it: 8 data bits and, when @p par, its odd parity bit. */
static void air_byte(uint8_t *air, size_t *n, uint8_t b, bool par)
{
	air_put(air, n, b, 8U);
	if (par) {
		air_put(air, n, odd_par(b), 1U);
	}
}

K_TIMER_DEFINE(model_tx_timer, tx_done, NULL);

static void violation(const char *why)
{
	m.violations++;
	m.reason = why;
}

static bool take_fault(enum nfct_model_fault f)
{
	if ((m.faults & BIT(f)) != 0U) {
		m.faults &= ~BIT(f);
		return true;
	}
	return false;
}

static uint32_t *reg(uint32_t off)
{
	return &m.regs[off / 4U];
}

static bool activated(void)
{
	return m.state >= NFCT_MODEL_IDLE;
}

/* Pend the interrupt while an enabled event is set: the line stays asserted (8.1.10.1). */
static void update_irq(void)
{
	uint32_t inten = *reg(NFCT_INTEN);

	if (!m.irq_known) {
		return;
	}
	for (size_t i = 0; i < ARRAY_SIZE(model_events); i++) {
		if ((*reg(model_events[i].reg) != 0U) && ((inten & model_events[i].bit) != 0U)) {
			NVIC_SetPendingIRQ((IRQn_Type)m.irq);
			return;
		}
	}
}

static void raise_event(uint32_t event)
{
	*reg(event) = 1U;
	update_irq();
}

static void reset_regs(void)
{
	(void)memset(m.regs, 0, sizeof(m.regs));
	/* Reset values, section 8.13.14. */
	*reg(NFCT_FRAMEDELAYMIN) = 0x480U;
	*reg(NFCT_FRAMEDELAYMAX) = 0x1000U;
	*reg(NFCT_FRAMEDELAYMODE) = NFCT_FRAMEDELAYMODE_WINDOW;
	*reg(NFCT_TXD_FRAMECONFIG) = 0x17U;
	*reg(NFCT_RXD_FRAMECONFIG) = 0x15U;
	*reg(NFCT_NFCID1_LAST) = 0x6363U;
	*reg(NFCT_AUTOCOLRESCONFIG) = NFCT_AUTOCOLRESCONFIG_BIT1;
	*reg(NFCT_SENSRES) = 0x1U;
	*reg(NFCT_PADCONFIG) = NFCT_PADCONFIG_ENABLE;
}

static void stop_tx(void)
{
	if (m.tx_busy) {
		(void)k_timer_stop(&model_tx_timer);
		m.tx_busy = false;
	}
}

static void enable_rx(void)
{
	if (m.state != NFCT_MODEL_ACTIVE) {
		/* Outside ACTIVE_A the task has no meaning (Figure 69); the model ignores it. */
		return;
	}
	if (m.tx_busy) {
		violation("ENABLERXDATA while EasyDMA reads a transmission (8.13.4)");
	}
	m.rx_ptr = *reg(NFCT_PACKETPTR);
	m.rx_max = *reg(NFCT_MAXLEN);
	m.rx_cfg = *reg(NFCT_RXD_FRAMECONFIG);
	m.rx_armed = true;
	raise_event(NFCT_EVENTS_STARTED);
}

static void field_lost(void)
{
	stop_tx();
	m.rx_armed = false;
	m.fdt_running = false;
	m.level = 0U;
	raise_event(NFCT_EVENTS_FIELDLOST);
	m.state = ((*reg(NFCT_SHORTS) & NFCT_SHORTS_FIELDLOST_SENSE) != 0U) ? NFCT_MODEL_SENSE
									    : NFCT_MODEL_IDLE;
}

static void task_activate(void)
{
	if (activated()) {
		violation("ACTIVATE while activated (Figure 69)");
		return;
	}
	if (m.clock_refs == 0U) {
		/* Model choice: refused, the peripheral stays where it is. */
		violation("ACTIVATE without the crystal oscillator (8.13.1)");
		return;
	}
	if ((m.act_delay_us != 0U) && m.field &&
	    (k_cyc_to_us_floor32(k_cycle_get_32() - m.field_on_cyc) < m.act_delay_us)) {
		/* The test option of nfct_model_activate_delay(): too early, ignored. */
		m.act_ignored++;
		return;
	}
	m.level = 0U;
	m.rx_armed = false;
	m.fdt_running = false;
	/* The setting is taken here; it must be made before activation (8.13.14.71). */
	m.autocol = (*reg(NFCT_AUTOCOLRESCONFIG) & NFCT_AUTOCOLRESCONFIG_DISABLED) == 0U;
	if (m.field) {
		m.state = NFCT_MODEL_IDLE;
		raise_event(NFCT_EVENTS_READY);
		/* Section 8.13.2: FIELDDETECTED shows up after ACTIVATE with a field present. */
		raise_event(NFCT_EVENTS_FIELDDETECTED);
	} else {
		/*
		 * No field: IDLERU, no READY, until one comes (doc/status.md, "NFCT without a
		 * field": RampUp and EVENTS_READY 0 for as long as the bench read it).
		 */
		m.state = NFCT_MODEL_RAMPUP;
	}
}

/* IDLERU: the tasks the bench gave there change nothing (doc/status.md, "NFCT without a field"). */
static bool ramping_up(void)
{
	return m.state == NFCT_MODEL_RAMPUP;
}

static uint32_t tx_air_us(const struct nfct_model_frame *f)
{
	/* SoF, the bits, EoF. */
	uint64_t fc = (uint64_t)BIT_FC * (1U + f->air_bits + 1U);

	return (uint32_t)((fc * 100U) / 1356U) + 1U;
}

/* Start of the answer on the frame delay timer (section 8.13.7, Digital 2.3 Table 22). */
static uint32_t tx_start_fc(void)
{
	uint32_t min = *reg(NFCT_FRAMEDELAYMIN);
	uint32_t max = *reg(NFCT_FRAMEDELAYMAX);
	uint32_t adj = (m.last_bit != 0U) ? FDT_ADJ_1 : FDT_ADJ_0;
	uint32_t n;

	switch (*reg(NFCT_FRAMEDELAYMODE)) {
	case NFCT_FRAMEDELAYMODE_FREERUN:
		return m.fdt_fc;
	case NFCT_FRAMEDELAYMODE_WINDOW:
		return MAX(m.fdt_fc, min);
	case NFCT_FRAMEDELAYMODE_EXACTVAL:
		return MAX(m.fdt_fc, max);
	default:
		n = DIV_ROUND_UP(min, BIT_FC);
		if (m.fdt_fc > adj) {
			n = MAX(n, DIV_ROUND_UP(m.fdt_fc - adj, BIT_FC));
		}
		return (n * BIT_FC) + adj;
	}
}

/*
 * The frame assembler (section 8.13.5, Figure 71): the frame read from RAM to
 * its bits on air as TXD.FRAMECONFIG says. A parity bit follows each whole
 * byte and, with DiscardStart, the partial first byte (model choice: the odd
 * parity of the bits sent), never a partial last byte. CRC_A covers the
 * whole bytes read and goes after them, its bytes with parity bits too.
 */
static void assemble(struct nfct_model_frame *f, size_t bytes, size_t bits, uint32_t cfg)
{
	bool par = (cfg & NFCT_TXD_FRAMECONFIG_PARITY) != 0U;
	bool start = ((cfg & NFCT_TXD_FRAMECONFIG_DISCARDSTART) != 0U) && (bits != 0U);
	size_t first = start ? 1U : 0U;
	size_t n = 0U;

	(void)memset(f->air, 0, sizeof(f->air));
	if (start) {
		uint8_t part = (uint8_t)(f->data[0] >> (8U - bits));

		air_put(f->air, &n, part, bits);
		if (par) {
			air_put(f->air, &n, odd_par(part), 1U);
		}
	}
	for (size_t i = 0; i < bytes; i++) {
		air_byte(f->air, &n, f->data[first + i], par);
	}
	if (!start && (bits != 0U)) {
		air_put(f->air, &n, f->data[bytes], bits);
	}
	if (f->crc) {
		uint16_t crc = crc16_ccitt(CRC_A_PRESET, &f->data[first], bytes);

		air_byte(f->air, &n, (uint8_t)crc, par);
		air_byte(f->air, &n, (uint8_t)(crc >> 8), par);
	}
	f->air_bits = n;
}

static void task_starttx(void)
{
	uint32_t amount = *reg(NFCT_TXD_AMOUNT);
	uint32_t cfg = *reg(NFCT_TXD_FRAMECONFIG);
	size_t bytes = (amount & NFCT_AMOUNT_DATABYTES_MASK) >> NFCT_AMOUNT_DATABYTES_SHIFT;
	size_t bits = amount & NFCT_AMOUNT_DATABITS_MASK;
	size_t nread = bytes + ((bits != 0U) ? 1U : 0U);
	uint32_t maxlen = *reg(NFCT_MAXLEN);

	if (m.state != NFCT_MODEL_ACTIVE) {
		violation("STARTTX outside ACTIVE_A (8.13.5)");
		return;
	}
	if (m.tx_busy) {
		violation("STARTTX during a transmission (8.13.4)");
		return;
	}
	if (take_fault(NFCT_MODEL_FAULT_NO_STARTED)) {
		return;
	}
	if (m.fdt_expired) {
		/* Model choice: after FRAMEDELAYMAX the answer is not sent (8.13.7, Figure 73). */
		return;
	}
	if (nread == 0U) {
		violation("TXD.AMOUNT of 0 bytes and 0 bits (8.13.14.62)");
		return;
	}
	if (nread != maxlen) {
		violation("MAXLEN does not match the frame to send (8.13.5)");
	}
	(void)memset(&m.tx, 0, sizeof(m.tx));
	m.rx_armed = false;
	nread = MIN(nread, MIN(maxlen, (uint32_t)NFCT_MODEL_FRAME_MAX));
	(void)memcpy(m.tx.data, (const void *)(uintptr_t)*reg(NFCT_PACKETPTR), nread);
	m.tx.bits = MIN(bytes * 8U + bits, nread * 8U);
	if ((bits != 0U) && ((cfg & NFCT_TXD_FRAMECONFIG_DISCARDSTART) == 0U)) {
		m.tx.data[nread - 1U] &= (uint8_t)BIT_MASK(bits);
	}
	m.tx.crc = (cfg & NFCT_TXD_FRAMECONFIG_CRC16TX) != 0U;
	m.tx.parity = (cfg & NFCT_TXD_FRAMECONFIG_PARITY) != 0U;
	m.tx.sof = (cfg & NFCT_TXD_FRAMECONFIG_SOF) != 0U;
	assemble(&m.tx, MIN(bytes, nread), (bytes < nread) ? bits : 0U, cfg);
	m.tx.start_fc = tx_start_fc();
	m.fdt_running = false;
	m.tx_busy = true;
	raise_event(NFCT_EVENTS_STARTED);
	if (m.tx_started_hook != NULL) {
		m.tx_started_hook();
	}
	if (take_fault(NFCT_MODEL_FAULT_NO_TXEND)) {
		return;
	}
	k_timer_start(&model_tx_timer, K_USEC(tx_air_us(&m.tx)), K_NO_WAIT);
}

static void tx_done(struct k_timer *timer)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	ARG_UNUSED(timer);
	if (m.tx_busy) {
		m.tx_busy = false;
		m.log[m.sent_total % NFCT_MODEL_LOG_LEN] = m.tx;
		m.sent_total++;
		raise_event(NFCT_EVENTS_TXFRAMESTART);
		raise_event(NFCT_EVENTS_ENDTX);
		raise_event(NFCT_EVENTS_TXFRAMEEND);
		if ((*reg(NFCT_SHORTS) & NFCT_SHORTS_TXFRAMEEND_ENABLERXDATA) != 0U) {
			enable_rx();
		}
	}
	k_spin_unlock(&m.lock, key);
}

static void trigger(uint32_t off)
{
	switch (off) {
	case NFCT_TASKS_ACTIVATE:
		if (!ramping_up()) {
			task_activate();
		}
		break;
	case NFCT_TASKS_DISABLE:
		m.stuck = take_fault(NFCT_MODEL_FAULT_STUCK_DISABLE);
		if (ramping_up()) {
			break;
		}
		stop_tx();
		m.state = NFCT_MODEL_DISABLED;
		m.rx_armed = false;
		m.fdt_running = false;
		break;
	case NFCT_TASKS_SENSE:
		if (ramping_up()) {
			break;
		}
		/* No FIELDDETECTED for a field already present (8.13.2). */
		stop_tx();
		m.state = NFCT_MODEL_SENSE;
		m.rx_armed = false;
		break;
	case NFCT_TASKS_STARTTX:
		task_starttx();
		break;
	case NFCT_TASKS_STOPTX:
		stop_tx();
		break;
	case NFCT_TASKS_ENABLERXDATA:
		enable_rx();
		break;
	case NFCT_TASKS_GOIDLE:
	case NFCT_TASKS_GOSLEEP:
		if (activated() && !m.autocol) {
			/* Figure 70: without collision resolution there is no IDLE or SLEEP_A. */
			violation("GOIDLE or GOSLEEP with collision resolution off (Figure 70)");
		} else if (activated()) {
			m.state = (off == NFCT_TASKS_GOIDLE) ? NFCT_MODEL_IDLE : NFCT_MODEL_SLEEP;
			m.level = 0U;
			m.rx_armed = false;
		} else {
			/* Not activated: the task changes nothing. */
		}
		break;
	default:
		violation("1 written to an offset that has no task");
		break;
	}
}

static uint32_t read_locked(uint32_t off)
{
	switch (off) {
	case NFCT_NFCTAGSTATE:
		if (m.stuck || ramping_up()) {
			return NFCT_NFCTAGSTATE_RAMPUP;
		}
		if (!activated()) {
			return NFCT_NFCTAGSTATE_DISABLED;
		}
		if (m.tx_busy) {
			return NFCT_NFCTAGSTATE_TRANSMIT;
		}
		if (m.rx_armed) {
			return NFCT_NFCTAGSTATE_RECEIVE;
		}
		return m.fdt_running ? NFCT_NFCTAGSTATE_FRAMEDELAY : NFCT_NFCTAGSTATE_IDLE;
	case NFCT_SLEEPSTATE:
		return ((m.state == NFCT_MODEL_SLEEP) || (m.state == NFCT_MODEL_READY_SLEEP))
			       ? NFCT_SLEEPSTATE_SLEEPA
			       : 0U;
	case NFCT_FIELDPRESENT:
		/* Valid only when activated (8.13.14.55). */
		return (activated() && m.field)
			       ? (NFCT_FIELDPRESENT_FIELDPRESENT | NFCT_FIELDPRESENT_LOCKDETECT)
			       : 0U;
	default:
		return (off < (REG_COUNT * 4U)) ? *reg(off) : 0U;
	}
}

uint32_t nfct_hw_read(const struct nfct_hw *hw, uint32_t off)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	uint32_t val;

	m.irq = hw->irq;
	m.irq_known = true;
	m.accesses++;
	val = read_locked(off);
	k_spin_unlock(&m.lock, key);
	return val;
}

static void write_locked(uint32_t off, uint32_t val)
{
	if (off <= NFCT_TASKS_GOSLEEP) {
		if (val == NFCT_TRIGGER) {
			trigger(off);
		}
		return;
	}
	if ((off >= NFCT_EVENTS_READY) && (off <= NFCT_EVENTS_STARTED)) {
		/* Writing 0 clears an event (8.1.7). */
		if (val == 0U) {
			*reg(off) = 0U;
		}
		update_irq();
		return;
	}
	switch (off) {
	case NFCT_INTEN:
		*reg(NFCT_INTEN) = val & NFCT_INT_ALL;
		break;
	case NFCT_INTENSET:
		*reg(NFCT_INTEN) |= val & NFCT_INT_ALL;
		break;
	case NFCT_INTENCLR:
		*reg(NFCT_INTEN) &= ~val;
		break;
	case NFCT_ERRORSTATUS:
	case NFCT_FRAMESTATUS_RX:
		*reg(off) &= ~val;
		break;
	case NFCT_NFCTAGSTATE:
	case NFCT_SLEEPSTATE:
	case NFCT_FIELDPRESENT:
	case NFCT_RXD_AMOUNT:
		violation("write to a read-only register");
		break;
	case NFCT_AUTOCOLRESCONFIG: {
		bool enable = (val & NFCT_AUTOCOLRESCONFIG_DISABLED) == 0U;

		if ((val & NFCT_AUTOCOLRESCONFIG_BIT1) == 0U) {
			violation("AUTOCOLRESCONFIG written without bit 1 (8.13.14.71)");
		}
		*reg(off) = val;
		if (activated() && (m.autocol != enable)) {
			if ((m.state == NFCT_MODEL_ACTIVE) && m.autocol) {
				/* Section 8.13.8: it can be disabled while in ACTIVE_A. */
				m.autocol = false;
			} else {
				/* Section 8.13.14.71: set before activation; ignored here. */
				violation("AUTOCOLRESCONFIG changed while activated (8.13.14.71)");
			}
		}
		break;
	}
	case NFCT_SENSRES:
		if ((val & (NFCT_SENSRES_RFU5 | NFCT_SENSRES_RFU74_MASK)) != 0U) {
			violation("SENSRES RFU bits set (8.13.14.72)");
		}
		*reg(off) = val;
		break;
	case NFCT_SELRES:
		/*
		 * With CONFIG_NFC_STACK_NFCT_SELRES_RFU the model takes the RFU bits the
		 * bench run presented, as that silicon did (driver Kconfig help).
		 */
		if ((val & (selres_refused() | NFCT_SELRES_CASCADE)) != 0U) {
			violation("SELRES RFU or CASCADE bits set (8.13.14.73)");
		}
		*reg(off) = val;
		break;
	case NFCT_FRAMEDELAYMIN:
	case NFCT_FRAMEDELAYMAX:
		if (m.tx_busy) {
			violation("FRAMEDELAY changed after STARTTX (8.13.7)");
		}
		*reg(off) = val;
		break;
	case NFCT_TXD_FRAMECONFIG:
	case NFCT_TXD_AMOUNT:
		if (m.tx_busy) {
			violation("TXD changed during a transmission (8.13.4)");
		}
		*reg(off) = val;
		break;
	case NFCT_MAXLEN:
		if (val > NFCT_MAXLEN_MAX) {
			violation("MAXLEN above 257 (8.13.14.60)");
		}
		*reg(off) = val;
		break;
	case NFCT_SHORTS:
		*reg(off) = val;
		break;
	default:
		if (off < (REG_COUNT * 4U)) {
			*reg(off) = val;
		}
		break;
	}
	update_irq();
}

void nfct_hw_write(const struct nfct_hw *hw, uint32_t off, uint32_t val)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	void (*shorts_hook)(uint32_t val);

	m.irq = hw->irq;
	m.irq_known = true;
	m.accesses++;
	write_locked(off, val);
	shorts_hook = (off == NFCT_SHORTS) ? m.shorts_hook : NULL;
	k_spin_unlock(&m.lock, key);
	if (shorts_hook != NULL) {
		shorts_hook(val);
	}
}

bool nfct_hw_clock_ready(const struct nfct_hw *hw)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	bool ready = !take_fault(NFCT_MODEL_FAULT_CLOCK_NOT_READY);

	ARG_UNUSED(hw);
	k_spin_unlock(&m.lock, key);
	return ready;
}

int nfct_hw_clock_on(const struct nfct_hw *hw, k_timeout_t timeout)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	int ret = 0;

	ARG_UNUSED(hw);
	ARG_UNUSED(timeout);
	if (take_fault(NFCT_MODEL_FAULT_CLOCK_FAIL)) {
		ret = -EIO;
	} else {
		if (m.clock_refs != 0U) {
			violation("crystal oscillator requested twice");
		}
		m.clock_refs++;
	}
	k_spin_unlock(&m.lock, key);
	return ret;
}

uint32_t nfct_hw_activate_delay_us(const struct nfct_hw *hw)
{
	ARG_UNUSED(hw);
	/* No erratum query off a Nordic SoC: the configured value as it stands. */
	return (uint32_t)CONFIG_NFC_STACK_NFCT_ACTIVATE_DELAY_US;
}

void nfct_hw_clock_off(const struct nfct_hw *hw)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	ARG_UNUSED(hw);
	if (m.clock_refs == 0U) {
		violation("crystal oscillator released without a request");
	} else {
		m.clock_refs--;
	}
	k_spin_unlock(&m.lock, key);
}

/* The cascade level @p level of the NFCID1 with its BCC (Digital 2.3 sections 6.7.2, Table 18). */
static size_t cascade_bytes(uint8_t level, uint8_t out[5])
{
	uint32_t size = FIELD_GET(NFCT_SENSRES_NFCIDSIZE_MASK, *reg(NFCT_SENSRES));
	uint8_t id[10];
	size_t len = (size == NFCT_SENSRES_NFCIDSIZE_TRIPLE)   ? (size_t)10U
		     : (size == NFCT_SENSRES_NFCIDSIZE_DOUBLE) ? (size_t)7U
							       : (size_t)4U;
	size_t levels = (len == 10U) ? (size_t)3U : ((len == 7U) ? (size_t)2U : (size_t)1U);
	uint32_t w[3] = {*reg(NFCT_NFCID1_THIRDLAST), *reg(NFCT_NFCID1_SECONDLAST),
			 *reg(NFCT_NFCID1_LAST)};
	size_t first;

	/* Table 43: THIRDLAST holds Q R S, SECONDLAST T U V, LAST W X Y Z; Z in bits 7:0. */
	for (size_t i = 0; i < len; i++) {
		size_t pos = (10U - len) + i;
		size_t r = (pos < 3U) ? (size_t)0U : ((pos < 6U) ? (size_t)1U : (size_t)2U);
		size_t nb = (r == 2U) ? 4U : 3U;
		size_t k = (r == 0U) ? pos : ((r == 1U) ? pos - 3U : pos - 6U);

		id[i] = (uint8_t)(w[r] >> (8U * (nb - 1U - k)));
	}
	if (level >= levels) {
		return 0U;
	}
	if (level + 1U < levels) {
		first = 3U * (size_t)level;
		out[0] = CASCADE_TAG;
		(void)memcpy(&out[1], &id[first], 3U);
	} else {
		first = 3U * (size_t)level;
		(void)memcpy(out, &id[first], 4U);
	}
	out[4] = out[0] ^ out[1] ^ out[2] ^ out[3];
	return levels;
}

static void colres_fail(void)
{
	m.state = (m.state == NFCT_MODEL_READY_SLEEP) ? NFCT_MODEL_SLEEP : NFCT_MODEL_IDLE;
	m.level = 0U;
	raise_event(NFCT_EVENTS_COLLISION);
}

static size_t answer_crc(uint8_t *resp, size_t cap, uint8_t byte)
{
	uint16_t crc = crc16_ccitt(CRC_A_PRESET, &byte, 1U);

	if (cap < 3U) {
		return 0U;
	}
	resp[0] = byte;
	resp[1] = (uint8_t)crc;
	resp[2] = (uint8_t)(crc >> 8);
	return 24U;
}

/* Collision resolution, Digital 2.3 sections 6.6 to 6.9. Returns the bits answered. */
static size_t colres(const uint8_t *f, size_t bits, bool crc_ok, bool has_crc, uint8_t *resp,
		     size_t cap)
{
	uint8_t cl[5];
	size_t levels;
	size_t known;
	uint8_t nvb;

	if ((bits == SHORT_BITS) && !has_crc) {
		uint8_t cmd = f[0] & 0x7FU;
		bool asleep = (m.state == NFCT_MODEL_SLEEP) || (m.state == NFCT_MODEL_READY_SLEEP);

		if (((cmd == SENS_REQ) && !asleep) || (cmd == ALL_REQ)) {
			m.state = asleep ? NFCT_MODEL_READY_SLEEP : NFCT_MODEL_READY;
			m.level = 0U;
			raise_event(NFCT_EVENTS_AUTOCOLRESSTARTED);
			if (cap < 2U) {
				return 0U;
			}
			resp[0] = (uint8_t)*reg(NFCT_SENSRES);
			resp[1] = (uint8_t)(*reg(NFCT_SENSRES) >> 8);
			return 16U;
		}
		return 0U;
	}
	if ((m.state != NFCT_MODEL_READY) && (m.state != NFCT_MODEL_READY_SLEEP)) {
		return 0U;
	}
	if (has_crc && crc_ok && (bits == 16U) && (f[0] == SLP_REQ_0) && (f[1] == SLP_REQ_1)) {
		/* The frame delay timer runs on: no answer, a FRAMEDELAYTIMEOUT later (8.13.8). */
		m.state = NFCT_MODEL_SLEEP;
		m.level = 0U;
		return 0U;
	}
	levels = cascade_bytes(m.level, cl);
	if ((bits < 16U) || (f[0] != (uint8_t)(SEL_CL1 + (SEL_STEP * m.level))) || (levels == 0U)) {
		colres_fail();
		return 0U;
	}
	nvb = f[1];
	if (has_crc) {
		if (!crc_ok || (nvb != NVB_SEL) || (bits != 56U) || (memcmp(&f[2], cl, 5U) != 0)) {
			colres_fail();
			return 0U;
		}
		m.fdt_running = false;
		if ((size_t)m.level + 1U < levels) {
			m.level++;
			return answer_crc(resp, cap, SEL_RES_CASCADE);
		}
		m.state = NFCT_MODEL_ACTIVE;
		raise_event(NFCT_EVENTS_SELECTED);
		return answer_crc(resp, cap, (uint8_t)*reg(NFCT_SELRES));
	}
	known = (((size_t)(nvb >> 4) - 2U) * 8U) + (nvb & 0x0FU);
	if (((nvb >> 4) < 2U) || ((nvb >> 4) > 6U) || ((nvb & 0x0FU) > 7U) || (known > 32U) ||
	    (bits != 16U + known)) {
		colres_fail();
		return 0U;
	}
	for (size_t i = 0; i < known; i++) {
		if (bit_of(&f[2], i) != bit_of(cl, i)) {
			/* Another device's NFCID1: this one keeps quiet. */
			return 0U;
		}
	}
	if (cap * 8U < 40U - known) {
		return 0U;
	}
	(void)memset(resp, 0, DIV_ROUND_UP(40U - known, 8U));
	for (size_t i = known; i < 40U; i++) {
		put_bit(resp, i - known, bit_of(cl, i));
	}
	m.fdt_running = false;
	return 40U - known;
}

/*
 * The frame disassembler (section 8.13.6, Figure 72): bits on air to data as
 * RXD.FRAMECONFIG says. With parity, 9 bits per byte, the parity bit
 * checked and removed; bits after the last whole group are a partial last
 * byte (model choice: without a parity bit). Without parity, the bits are
 * the data. Returns the data bits at @p d; sets PARITYSTATUS in @p status.
 */
static size_t disassemble(const uint8_t *air, size_t air_bits, uint8_t *d, uint32_t *status)
{
	size_t groups;
	size_t n = 0U;

	(void)memset(d, 0, DIV_ROUND_UP(air_bits, 8U));
	if (((m.rx_cfg & NFCT_RXD_FRAMECONFIG_PARITY) == 0U) || (air_bits < GROUP_BITS)) {
		(void)memcpy(d, air, DIV_ROUND_UP(air_bits, 8U));
		return air_bits;
	}
	groups = air_bits / GROUP_BITS;
	for (size_t g = 0; g < groups; g++) {
		uint8_t b = 0U;

		for (size_t i = 0; i < 8U; i++) {
			b |= (uint8_t)((bit_of(air, (GROUP_BITS * g) + i) ? 1U : 0U) << i);
		}
		if ((bit_of(air, (GROUP_BITS * g) + 8U) ? 1U : 0U) != odd_par(b)) {
			*status |= NFCT_FRAMESTATUS_RX_PARITYSTATUS;
		}
		air_put(d, &n, b, 8U);
	}
	for (size_t i = GROUP_BITS * groups; i < air_bits; i++) {
		put_bit(d, n, bit_of(air, i));
		n++;
	}
	return n;
}

/* A frame for the driver through EasyDMA (sections 8.13.4, 8.13.6). */
static void dma_in(const uint8_t *air, size_t air_bits)
{
	static uint8_t d[NFCT_MODEL_AIR_MAX];
	uint32_t status = 0U;
	size_t dbits;
	size_t bytes;
	size_t bits;
	size_t n;
	size_t put;

	if (!m.rx_armed) {
		m.frames_lost++;
		return;
	}
	m.rx_armed = false;
	dbits = disassemble(air, air_bits, d, &status);
	/* The frame timing controller takes the last data bit received (section 8.13.7). */
	m.last_bit = bit_of(d, dbits - 1U) ? 1U : 0U;
	bytes = dbits / 8U;
	bits = dbits % 8U;
	n = bytes + ((bits != 0U) ? 1U : 0U);
	put = MIN(n, (size_t)m.rx_max);
	(void)memcpy((void *)m.rx_ptr, d, put);
	if (n > m.rx_max) {
		status |= NFCT_FRAMESTATUS_RX_OVERRUN;
	}
	if ((m.rx_cfg & NFCT_RXD_FRAMECONFIG_CRC16RX) != 0U) {
		/* Model choice: no room for a CRC_A, or a partial byte, is a CRC error. */
		if ((bits != 0U) || (bytes < 3U) ||
		    (crc16_ccitt(CRC_A_PRESET, d, bytes - 2U) !=
		     (uint16_t)(d[bytes - 2U] | ((uint16_t)d[bytes - 1U] << 8)))) {
			status |= NFCT_FRAMESTATUS_RX_CRCERROR;
		}
	}
	*reg(NFCT_RXD_AMOUNT) = (uint32_t)((MIN(bytes, put) << NFCT_AMOUNT_DATABYTES_SHIFT) |
					   ((n > m.rx_max) ? 0U : bits));
	*reg(NFCT_FRAMESTATUS_RX) |= status;
	raise_event(NFCT_EVENTS_RXFRAMESTART);
	if (status != 0U) {
		raise_event(NFCT_EVENTS_RXERROR);
	}
	/* Model choice: RXFRAMEEND also after an error (8.13.14.23: data checked and in RAM). */
	raise_event(NFCT_EVENTS_RXFRAMEEND);
}

/*
 * The reader's Standard Frame on air: @p bits of @p data, each whole byte
 * with its odd parity bit (the first one inverted with @p bad_parity), a
 * partial last byte without one; a frame of fewer than 8 bits is a Short
 * Frame, no parity (Digital 2.3 sections 6.3.2, 6.3.3). Returns the bits.
 */
static size_t reader_air(const uint8_t *data, size_t bits, bool bad_parity, uint8_t *air)
{
	size_t n = 0U;

	(void)memset(air, 0, NFCT_MODEL_AIR_MAX);
	for (size_t i = 0; i < (bits / 8U); i++) {
		air_put(air, &n, data[i], 8U);
		air_put(air, &n, odd_par(data[i]) ^ (((i == 0U) && bad_parity) ? 1U : 0U), 1U);
	}
	air_put(air, &n, data[bits / 8U], bits % 8U);
	return n;
}

/*
 * Whether a frame received in ACTIVE_A can be judged damaged, and so restart collision resolution
 * (section 8.13.8): only when the receive configuration of the armed receive checks parity or
 * CRC_A. With both checks off (caller parity, RXD.FRAMECONFIG SOF only) a frame with a wrong parity
 * bit or a wrong CRC_A did not restart it on the bench, with collision resolution on
 * (doc/status.md, "NFCT raw NFC-A card under the ST25R3916"). Model choice: with one check on, each
 * error counts as its check says in nfct_model_reader_send(); nfct_model_reader_send_air() judges
 * parity and CRC_A together once either check is on (the driver sets both or neither).
 */
static bool rx_damage_checked(void)
{
	return (m.rx_cfg & (NFCT_RXD_FRAMECONFIG_PARITY | NFCT_RXD_FRAMECONFIG_CRC16RX)) != 0U;
}

/* A Standard Frame with valid parity bits and, from 3 bytes on, a valid CRC_A; or a Short Frame. */
static bool standard_frame_ok(const uint8_t *air, size_t air_bits)
{
	static uint8_t d[NFCT_MODEL_AIR_MAX];
	uint32_t status = 0U;
	uint32_t cfg = m.rx_cfg;
	size_t dbits;
	size_t bytes;

	if (air_bits < 8U) {
		return true;
	}
	if ((air_bits % GROUP_BITS) != 0U) {
		return false;
	}
	m.rx_cfg = NFCT_RXD_FRAMECONFIG_PARITY;
	dbits = disassemble(air, air_bits, d, &status);
	m.rx_cfg = cfg;
	bytes = dbits / 8U;
	return (status == 0U) && (bytes >= 3U) &&
	       (crc16_ccitt(CRC_A_PRESET, d, bytes - 2U) ==
		(uint16_t)(d[bytes - 2U] | ((uint16_t)d[bytes - 1U] << 8)));
}

int nfct_model_reader_send(const uint8_t *data, size_t bits, uint32_t flags, uint8_t *resp,
			   size_t resp_cap, size_t *resp_bits)
{
	static uint8_t air[NFCT_MODEL_FRAME_MAX + 3U];
	static uint8_t on_air[NFCT_MODEL_AIR_MAX];
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	bool has_crc = (flags & NFCT_MODEL_CRC) != 0U;
	size_t n = DIV_ROUND_UP(bits, 8U);
	size_t air_bits = bits;
	bool crc_ok = (flags & NFCT_MODEL_BAD_CRC) == 0U;
	bool autocol = m.autocol;
	size_t ans = 0U;

	*resp_bits = 0U;
	if (!m.field || !activated() || (n > NFCT_MODEL_FRAME_MAX)) {
		m.frames_lost++;
		k_spin_unlock(&m.lock, key);
		return -ENODEV;
	}
	(void)memcpy(air, data, n);
	if (has_crc && ((bits % 8U) == 0U)) {
		uint16_t crc = crc16_ccitt(CRC_A_PRESET, data, n);

		if (!crc_ok) {
			crc ^= 0x0001U;
		}
		air[n] = (uint8_t)crc;
		air[n + 1U] = (uint8_t)(crc >> 8);
		air_bits += 16U;
	}
	m.last_bit = bit_of(air, air_bits - 1U) ? 1U : 0U;
	m.fdt_fc = 0U;
	m.fdt_expired = false;
	m.fdt_running = *reg(NFCT_FRAMEDELAYMODE) != NFCT_FRAMEDELAYMODE_FREERUN;

	if (m.state == NFCT_MODEL_ACTIVE) {
		/* Damaged only by a check the receive configuration has on (rx_damage_checked()).
		 */
		bool damaged = (!crc_ok && ((m.rx_cfg & NFCT_RXD_FRAMECONFIG_CRC16RX) != 0U)) ||
			       (((flags & NFCT_MODEL_BAD_PARITY) != 0U) &&
				((m.rx_cfg & NFCT_RXD_FRAMECONFIG_PARITY) != 0U));

		if (autocol && damaged) {
			/*
			 * Section 8.13.8: collision resolution restarts. Model
			 * choice: with AUTOCOLRESSTARTED, the event of its start.
			 */
			m.state = NFCT_MODEL_IDLE;
			m.level = 0U;
			m.rx_armed = false;
			raise_event(NFCT_EVENTS_AUTOCOLRESSTARTED);
		} else {
			if (autocol && has_crc && (bits == 16U) && (data[0] == SLP_REQ_0) &&
			    (data[1] == SLP_REQ_1)) {
				/*
				 * Section 8.13.8: handled by collision resolution. Model
				 * choice: it also goes through EasyDMA when armed.
				 */
				m.state = NFCT_MODEL_SLEEP;
			}
			dma_in(on_air, reader_air(air, air_bits,
						  (flags & NFCT_MODEL_BAD_PARITY) != 0U, on_air));
		}
	} else if (autocol && ((flags & NFCT_MODEL_BAD_PARITY) == 0U)) {
		if ((*reg(NFCT_SHORTS) & NFCT_SHORTS_TXFRAMEEND_ENABLERXDATA) != 0U) {
			violation(
				"TXFRAMEEND_ENABLERXDATA on during collision resolution (8.13.8)");
		}
		ans = colres(data, bits, crc_ok, has_crc, resp, resp_cap);
	} else {
		/* Without collision resolution outside ACTIVE_A nothing takes the frame. */
		m.frames_lost++;
	}
	*resp_bits = ans;
	k_spin_unlock(&m.lock, key);
	return 0;
}

int nfct_model_reader_send_air(const uint8_t *air, size_t air_bits)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	bool autocol = m.autocol;
	int ret = 0;

	if ((air == NULL) || (air_bits == 0U) || (air_bits > (8U * NFCT_MODEL_AIR_MAX))) {
		ret = -EINVAL;
	} else if (!m.field || !activated()) {
		m.frames_lost++;
		ret = -ENODEV;
	} else if (m.state != NFCT_MODEL_ACTIVE) {
		m.frames_lost++;
	} else {
		m.last_bit = bit_of(air, air_bits - 1U) ? 1U : 0U;
		m.fdt_fc = 0U;
		m.fdt_expired = false;
		m.fdt_running = *reg(NFCT_FRAMEDELAYMODE) != NFCT_FRAMEDELAYMODE_FREERUN;
		if (autocol && rx_damage_checked() && !standard_frame_ok(air, air_bits)) {
			/* Section 8.13.8: collision resolution restarts. */
			m.state = NFCT_MODEL_IDLE;
			m.level = 0U;
			m.rx_armed = false;
			raise_event(NFCT_EVENTS_AUTOCOLRESSTARTED);
		} else {
			dma_in(air, air_bits);
		}
	}
	k_spin_unlock(&m.lock, key);
	return ret;
}

int nfct_model_reader_activate(uint8_t *sel_res)
{
	uint8_t req = ALL_REQ;
	uint8_t resp[8];
	uint8_t cmd[7];
	size_t got;

	if ((nfct_model_reader_send(&req, SHORT_BITS, 0U, resp, sizeof(resp), &got) != 0) ||
	    (got != 16U)) {
		return -EIO;
	}
	for (uint8_t level = 0U; level < 3U; level++) {
		cmd[0] = (uint8_t)(SEL_CL1 + (SEL_STEP * level));
		cmd[1] = 0x20U;
		if ((nfct_model_reader_send(cmd, 16U, 0U, resp, sizeof(resp), &got) != 0) ||
		    (got != 40U) || ((resp[0] ^ resp[1] ^ resp[2] ^ resp[3]) != resp[4])) {
			return -EIO;
		}
		cmd[1] = NVB_SEL;
		(void)memcpy(&cmd[2], resp, 5U);
		if ((nfct_model_reader_send(cmd, 56U, NFCT_MODEL_CRC, resp, sizeof(resp), &got) !=
		     0) ||
		    (got != 24U)) {
			return -EIO;
		}
		if ((resp[0] & SEL_RES_CASCADE) == 0U) {
			*sel_res = resp[0];
			return 0;
		}
	}
	return -EIO;
}

void nfct_model_field(bool on)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	if (on && !m.field) {
		m.field = true;
		m.field_on_cyc = k_cycle_get_32();
		if (m.state == NFCT_MODEL_SENSE) {
			raise_event(NFCT_EVENTS_FIELDDETECTED);
			if ((*reg(NFCT_SHORTS) & NFCT_SHORTS_FIELDDETECTED_ACTIVATE) != 0U) {
				task_activate();
			}
		} else if (ramping_up()) {
			/* IDLERU to IDLE with READY once a field comes (Figure 69; the bench). */
			raise_event(NFCT_EVENTS_FIELDDETECTED);
			m.state = NFCT_MODEL_IDLE;
			raise_event(NFCT_EVENTS_READY);
		} else if (activated()) {
			raise_event(NFCT_EVENTS_FIELDDETECTED);
		} else {
			/* Disabled: nothing. */
		}
	} else if (!on && m.field) {
		m.field = false;
		/* No FIELDLOST in the sense mode (8.13.2). */
		if (activated()) {
			field_lost();
		}
	} else {
		/* No change. */
	}
	k_spin_unlock(&m.lock, key);
}

void nfct_model_advance_fc(uint32_t fc)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	m.fdt_fc += fc;
	if (m.fdt_running && !m.fdt_expired && activated() &&
	    (m.fdt_fc > *reg(NFCT_FRAMEDELAYMAX))) {
		m.fdt_expired = true;
		*reg(NFCT_ERRORSTATUS) |= NFCT_ERRORSTATUS_FRAMEDELAYTIMEOUT;
		raise_event(NFCT_EVENTS_ERROR);
	}
	k_spin_unlock(&m.lock, key);
}

void nfct_model_reset(void)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	unsigned int irq = m.irq;
	bool irq_known = m.irq_known;

	stop_tx();
	(void)memset(&m.regs, 0, sizeof(m) - offsetof(struct model, regs));
	m.irq = irq;
	m.irq_known = irq_known;
	m.state = NFCT_MODEL_DISABLED;
	m.reason = "";
	reset_regs();
	k_spin_unlock(&m.lock, key);
}

enum nfct_model_state nfct_model_state(void)
{
	return m.state;
}

bool nfct_model_rx_ready(void)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	bool ready = m.field && (m.state == NFCT_MODEL_ACTIVE) && m.rx_armed;

	k_spin_unlock(&m.lock, key);
	return ready;
}

bool nfct_model_clock_on(void)
{
	return m.clock_refs != 0U;
}

size_t nfct_model_sent_count(void)
{
	return m.sent_total;
}

bool nfct_model_sent(size_t i, struct nfct_model_frame *out)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	bool kept = (i < m.sent_total) && ((m.sent_total - i) <= NFCT_MODEL_LOG_LEN);

	if (kept) {
		*out = m.log[i % NFCT_MODEL_LOG_LEN];
	}
	k_spin_unlock(&m.lock, key);
	return kept;
}

unsigned int nfct_model_frames_lost(void)
{
	return m.frames_lost;
}

void nfct_model_tx_started_hook(void (*hook)(void))
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	m.tx_started_hook = hook;
	k_spin_unlock(&m.lock, key);
}

void nfct_model_shorts_hook(void (*hook)(uint32_t val))
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	m.shorts_hook = hook;
	k_spin_unlock(&m.lock, key);
}

void nfct_model_activate_delay(uint32_t us)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	m.act_delay_us = us;
	k_spin_unlock(&m.lock, key);
}

unsigned int nfct_model_activations_ignored(void)
{
	return m.act_ignored;
}

void nfct_model_fault(enum nfct_model_fault fault)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);

	m.faults |= BIT(fault);
	k_spin_unlock(&m.lock, key);
}

unsigned int nfct_model_violations(void)
{
	return m.violations;
}

const char *nfct_model_violation_reason(void)
{
	return (m.reason != NULL) ? m.reason : "";
}

unsigned int nfct_model_accesses(void)
{
	return m.accesses;
}

uint32_t nfct_model_reg(uint32_t off)
{
	k_spinlock_key_t key = k_spin_lock(&m.lock);
	uint32_t val = read_locked(off);

	k_spin_unlock(&m.lock, key);
	return val;
}
