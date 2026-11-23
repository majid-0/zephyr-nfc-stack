/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.7 (B 4.2.6), 4.2.13, 4.3.1, 4.4, 4.5,
 *          Tables 38, 49 to 51, 59 and 72; NFC Forum Digital Protocol 2.3 section 3.1 (bit
 * duration)
 */

/*
 * The reader side of the chip layer, from the chip header: set-up as an NFC-A
 * reader, the field, and one frame out and one back at 106 kbit/s, on both
 * chips.
 *
 * The emulated card answers what each test scripts, and the emulator records
 * what the chip was told to send. Test data is arbitrary: no byte here is a
 * command of any standard, and a scripted answer says itself whether its CRC
 * is good. What the documents require of the order of the frames on the bus
 * is checked by the emulator as violations (see its assumptions); the tests
 * add what the contract requires and what the emulator cannot see.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/drivers/st25r3916.h>
#include "test_common.h"

/*
 * Interrupts a frame needs: end of transmission, end of reception, bit
 * collision, no response, and the four errors of the answer. DS12484 section
 * 4.2.13 and Tables 62-64; DS13541 the same. Contract of
 * st25r3916_nfca_setup(): "enables the interrupts a frame needs"; and of
 * st25r3916_nfca_transceive(): "the chip is not asked to report the start of
 * a reception", so I_rxs stays masked.
 */
#define RF_IRQS                                                                                    \
	(ST25R3916_IRQ_TXE | ST25R3916_IRQ_RXE | ST25R3916_IRQ_COL | ST25R3916_IRQ_NRE |           \
	 ST25R3916_IRQ_CRC | ST25R3916_IRQ_PAR | ST25R3916_IRQ_ERR2 | ST25R3916_IRQ_ERR1)

/* The start of reception, which no longer has a name in st25r3916_irq.h. DS12484 Table 62. */
#define IRQ_RXS ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXS)

/*
 * When the scripted card starts to answer, in carrier periods after the end
 * of the transmission: after MASK_FC. Chosen, not a value of any standard.
 */
#define ANSWER_DELAY_FC 2000

/* A No-response time well after ANSWER_DELAY_FC: 1 ms. Chosen. */
#define NRT_FC 13560

/* Largest No-response time with each step: 16-bit nrt. DS12484 Tables 49-51; DS13541 49-51. */
#define NRT_FINE_MAX_FC (0xFFFFU * ST25R3916_NRT_STEP_FC)
#define NRT_MAX_FC      (0xFFFFU * ST25R3916_NRT_STEP_LONG_FC)

/*
 * Where the chip detects the start of an answer, after its first edge: with
 * rx_start_emv at its reset value 0 a reception starts only once the first
 * four bits of the frame are free of errors (DS12484 and DS13541 Table 38,
 * ISO-A 106k), four bit durations of 128/fc at 106 kbit/s (Digital 2.3
 * section 3.1). The No-response timer stops there, not at the first edge
 * (DS12484 section 4.2.7, DS13541 4.2.6), so the chip must be given a wait to
 * the first edge plus this.
 */
#define RX_START_DETECT_FC (4 * 128)

/*
 * Waits to the first edge of an answer, as NFC Forum Digital 2.3 gives them
 * for an ISO14443A frame at 106 kbit/s: FDT_A,LISTEN,MIN 1172/fc and 1236/fc
 * (Table 22, n = 9) plus a margin of two bit durations; the digital layer's
 * values, used here only as typical waits.
 */
#define WAIT_LAST_0_FC (1172 + 256)
#define WAIT_LAST_1_FC (1236 + 256)

/* Operation control in Ready mode, and with the field and receiver on. DS12484 Table 21. */
#define OP_READY    ST25R3916_BIT_EN
#define OP_FIELD_ON (ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN | ST25R3916_BIT_TX_EN)

/*
 * The mask receive time these tests ask for: 8 steps of 64/fc, inside the
 * documented range of 4 to 255 steps (DS12484 Table 48; DS13541 Table 48).
 * Chosen, below ANSWER_DELAY_FC.
 */
#define MASK_FC 512

/* The documented range of the Mask receive timer with mrt_step 0. DS12484 Table 48. */
#define MASK_MIN_FC (4 * 64)
#define MASK_MAX_FC (255 * 64)

/*
 * The contract only says "in time" for a missing interrupt. Far above any
 * frame these tests send; the times observed are printed.
 */
#define HANG_LIMIT_MS 2000

/* Time comfortably above what a frame takes beyond its No-response time. */
#define SLACK_MS 100

/* A value the out fields keep when a call fails: "written on success only". */
#define UNTOUCHED_LEN 0xA5A5

#define FRAME_LOG ST25R3916_EMUL_FRAME_LOG_DEPTH

static struct st25r3916_emul_rf_frame rec;
static uint8_t rx[ST25R3916_FIFO_SIZE + 8];
static uint8_t big[ST25R3916_FIFO_SIZE + 8];

/* SPI frames of one call, oldest first. */
static struct {
	int len;
	uint8_t bytes[4];
} spi[FRAME_LOG];

static int64_t slack_ms(void)
{
	return SLACK_MS + 3 * test_tick_ms();
}

/* Power-up state (the before-hook) to Ready mode, quickly. */
static void power_up(const struct test_chip *chip)
{
	st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
	st25r3916_emul_set_adjust_regulators(chip->emul, K_NO_WAIT, 0x90);
	st25r3916_emul_set_rc_calibration(chip->emul, K_NO_WAIT, 0x03);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON), "%s", chip->name);
	zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s", chip->name);
}

/* Ready, set up as a reader, field on: what a frame needs. */
static void reader(const struct test_chip *chip)
{
	power_up(chip);
	zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);
	zassert_ok(st25r3916_field_on(chip->dev), "%s", chip->name);
}

static void script_answer(const struct test_chip *chip, const struct st25r3916_emul_answer *a)
{
	zassert_ok(st25r3916_emul_answer_push(chip->emul, a), "%s", chip->name);
}

/* The card answers @p len bytes after ANSWER_DELAY_FC. */
static void script(const struct test_chip *chip, const uint8_t *data, size_t len, uint8_t last_bits,
		   uint32_t flags)
{
	const struct st25r3916_emul_answer a = {
		.delay_fc = ANSWER_DELAY_FC,
		.data = data,
		.len = len,
		.last_bits = last_bits,
		.flags = flags,
	};

	script_answer(chip, &a);
}

/* A data frame with its answer buffer. */
static struct st25r3916_nfca_frame data_frame(const uint8_t *tx, size_t tx_len, uint32_t flags)
{
	struct st25r3916_nfca_frame f = {
		.kind = ST25R3916_NFCA_TX_DATA,
		.flags = flags,
		.tx = tx,
		.tx_len = tx_len,
		.no_response_fc = NRT_FC,
		.mask_rx_fc = MASK_FC,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.rx_len = UNTOUCHED_LEN,
	};

	return f;
}

static struct st25r3916_nfca_frame short_frame(enum st25r3916_nfca_tx kind)
{
	struct st25r3916_nfca_frame f = {
		.kind = kind,
		.no_response_fc = NRT_FC,
		.mask_rx_fc = MASK_FC,
		.rx = rx,
		.rx_cap = sizeof(rx),
		.rx_len = UNTOUCHED_LEN,
	};

	return f;
}

static uint32_t rf_count(const struct test_chip *chip)
{
	return st25r3916_emul_rf_frame_count(chip->emul);
}

/* The one frame the chip transmitted since @p base. */
static const struct st25r3916_emul_rf_frame *sent(const struct test_chip *chip, uint32_t base)
{
	zassert_equal(rf_count(chip), base + 1, "%s: %u frames transmitted, want 1", chip->name,
		      rf_count(chip) - base);
	zassert_ok(st25r3916_emul_rf_frame_get(chip->emul, 0, &rec));

	return &rec;
}

static void expect_nothing_sent(const struct test_chip *chip, uint32_t base, const char *what)
{
	zassert_equal(rf_count(chip), base, "%s: %s: a frame was transmitted", chip->name, what);
}

/*
 * What every frame has, from the contract's list in the chip header: parity
 * generated and checked (off only with ST25R3916_NFCA_CALLER_PARITY, whose
 * cases are in test_rf_parity.c), not in EMV mode, the receiver on
 * (st25r3916_field_on()), and a Stop all activities before it (DS12484 and
 * DS13541 section 4.2.13).
 */
static void expect_common(const struct test_chip *chip, const struct st25r3916_emul_rf_frame *r)
{
	zassert_false(r->no_tx_par, "%s: no_tx_par set", chip->name);
	zassert_false(r->no_rx_par, "%s: no_rx_par set", chip->name);
	zassert_false(r->nrt_emv, "%s: No-response timer in EMV mode", chip->name);
	zassert_true(r->rx_en, "%s: receiver off", chip->name);
	zassert_true(r->stop_before, "%s: no Stop all activities before the frame", chip->name);
	/* mask_rx_fc in the Mask receive timer, 64/fc steps (the chip header). */
	zassert_equal(r->mrt, MASK_FC / 64, "%s: Mask receive timer %02x", chip->name, r->mrt);
	zassert_equal(r->mrt_fc, MASK_FC, "%s: mrt_step set", chip->name);
}

/* An ordinary frame: as expect_common(), and the anticollision setting off. */
static void expect_ordinary(const struct test_chip *chip, const struct st25r3916_emul_rf_frame *r)
{
	expect_common(chip, r);
	zassert_false(r->antcl, "%s: antcl set for an ordinary frame", chip->name);
}

/*
 * The No-response time the chip must get for a wait of @p want_fc to the
 * first edge of the answer: the wait plus RX_START_DETECT_FC, rounded up to
 * the step, with the finer step whenever its 16-bit count can hold it, and
 * at most the longest the timer holds (DS12484 Tables 49-51, DS13541 Tables
 * 49-51). Contract of st25r3916_nfca_frame and st25r3916_nfca_transceive().
 */
static uint32_t nrt_load_fc(uint32_t want_fc, bool *coarse)
{
	uint64_t fc = (uint64_t)want_fc + RX_START_DETECT_FC;

	*coarse = fc > NRT_FINE_MAX_FC;
	if (!*coarse) {
		return ROUND_UP(fc, ST25R3916_NRT_STEP_FC);
	}

	return MIN(ROUND_UP(fc, ST25R3916_NRT_STEP_LONG_FC), NRT_MAX_FC);
}

static void expect_nrt(const struct test_chip *chip, const struct st25r3916_emul_rf_frame *r,
		       uint32_t want_fc)
{
	bool coarse;
	uint32_t load = nrt_load_fc(want_fc, &coarse);

	zassert_false(r->nrt_emv, "%s", chip->name);
	zassert_equal(r->nrt_step, coarse, "%s: nrt_step %d for %u fc", chip->name, r->nrt_step,
		      want_fc);
	zassert_equal(r->nrt_fc, load, "%s: No-response time %u fc for a wait of %u fc, want %u",
		      chip->name, r->nrt_fc, want_fc, load);
}

static void expect_answer(const struct test_chip *chip, const struct st25r3916_nfca_frame *f,
			  const uint8_t *want, size_t len, uint8_t last_bits)
{
	zassert_equal(f->rx_len, len, "%s: answer of %zu bytes, want %zu", chip->name, f->rx_len,
		      len);
	zassert_equal(f->rx_last_bits, last_bits, "%s: rx_last_bits %u, want %u", chip->name,
		      f->rx_last_bits, last_bits);
	zassert_mem_equal(f->rx, want, len, "%s: answer %s, want %s", chip->name,
			  test_hex(f->rx, len), test_hex(want, len));
	zassert_false(f->collision, "%s: collision reported", chip->name);
}

static void expect_second_frame_works(const struct test_chip *chip, const char *after);

/* SPI frames since @p base, oldest first. */
static size_t collect(const struct test_chip *chip, uint32_t base)
{
	uint32_t n = st25r3916_emul_frame_count(chip->emul) - base;

	zassert_true(n <= FRAME_LOG, "%s: %u frames, more than the log keeps", chip->name, n);
	for (uint32_t k = 0; k < n; k++) {
		memset(spi[k].bytes, 0, sizeof(spi[k].bytes));
		spi[k].len = st25r3916_emul_frame_get(chip->emul, n - 1 - k, spi[k].bytes,
						      sizeof(spi[k].bytes));
	}

	return n;
}

static bool spi_is_cmd(size_t k, uint8_t cmd)
{
	return spi[k].len == 1 && spi[k].bytes[0] == cmd;
}

/* A space-A register write whose burst covers @p addr. DS12484 Table 11; DS13541 Table 12. */
static bool spi_writes(size_t k, unsigned int addr)
{
	unsigned int start = spi[k].bytes[0] & ST25R3916_SPI_ADDR_MASK;

	return spi[k].len >= 2 && (spi[k].bytes[0] & GENMASK(7, 6)) == ST25R3916_SPI_REG_WRITE &&
	       addr >= start && addr < start + (unsigned int)spi[k].len - 1;
}

static bool spi_is_fifo_load(size_t k)
{
	return spi[k].len >= 2 && spi[k].bytes[0] == ST25R3916_SPI_FIFO_LOAD;
}

static bool spi_is_transmit(size_t k)
{
	return spi_is_cmd(k, ST25R3916_CMD_TRANSMIT_WITH_CRC) ||
	       spi_is_cmd(k, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC) ||
	       spi_is_cmd(k, ST25R3916_CMD_TRANSMIT_REQA) ||
	       spi_is_cmd(k, ST25R3916_CMD_TRANSMIT_WUPA);
}

static void rf_after(void *fixture)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		st25r3916_emul_rf_faults(test_chips[i]->emul, 0);
	}
	test_after(fixture);
}

/* Set-up. */

TEST_BUS(st25r3916_rf, test_setup_makes_an_nfc_a_reader_at_106_kbit_s)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t mode;
		uint8_t iso;
		uint8_t aux;

		power_up(chip);
		zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);

		/*
		 * Initiator (targ 0), om ISO14443A, OOK (tr_am 0). DS12484 Tables
		 * 22, 23 and section 4.2.1; DS13541 Tables 23, 24 and 4.2.1. The
		 * nfc_ar bits are not checked: the contract does not name them and
		 * Stop all activities sets them (section 4.4.2).
		 */
		mode = test_emul_reg(chip, ST25R3916_REG_MODE_DEFINITION);
		zassert_equal(
			mode & (ST25R3916_BIT_TARG | ST25R3916_FIELD_OM | ST25R3916_BIT_TR_AM),
			FIELD_PREP(ST25R3916_FIELD_OM, ST25R3916_OM_ISO14443A),
			"%s: mode definition %02x", chip->name, mode);
		/* fc/128 both ways, RFU bits 0. DS12484 Tables 25, 26; DS13541 Tables 26, 27. */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_BIT_RATE_DEFINITION),
			      FIELD_PREP(ST25R3916_FIELD_TX_RATE, ST25R3916_RATE_FC_128) |
				      FIELD_PREP(ST25R3916_FIELD_RX_RATE, ST25R3916_RATE_FC_128),
			      "%s", chip->name);
		/*
		 * Parity on both ways, no NFCIP-1 framing, standard frames, and
		 * the reset pulse width: "the antenna driver runs with the chip's
		 * reset settings" (the chip header). DS12484 Table 27; DS13541
		 * Table 28.
		 */
		iso = test_emul_reg(chip, ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS);
		zassert_equal(iso, 0x00, "%s: ISO14443A settings %02x", chip->name, iso);
		/*
		 * Correlator reception (dis_corr 0, the only one for ISO-A,
		 * DS12484 Table 37; DS13541 Table 37 has 1 as RFU) and the other
		 * receiver bits at reset: "the receiver runs with the chip's reset
		 * settings" (the chip header). Setup does not write this register;
		 * no_crc_rx is set per frame.
		 */
		aux = test_emul_reg(chip, ST25R3916_REG_AUXILIARY_DEFINITION);
		zassert_equal(aux & ~ST25R3916_BIT_NO_CRC_RX, 0x00, "%s: auxiliary definition %02x",
			      chip->name, aux);
		/* "Does not touch the field." */
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL), OP_READY, "%s",
			      chip->name);
		test_expect_enabled_irqs(chip, RF_IRQS);
		/* M_rxs set: I_rxs masked. DS12484 Table 58; DS13541 Table 58. */
		zassert_true((test_emul_reg(chip, ST25R3916_REG_MASK_MAIN_INTERRUPT) &
			      ST25R3916_BIT_M_RXS) != 0,
			     "%s: I_rxs not masked", chip->name);
	}
}

TEST_BUS(st25r3916_rf, test_setup_reports_a_bus_error_at_each_frame)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint32_t base;
		uint32_t n;

		power_up(chip);
		base = st25r3916_emul_frame_count(chip->emul);
		zassert_ok(st25r3916_nfca_setup(chip->dev));
		n = st25r3916_emul_frame_count(chip->emul) - base;
		zassert_true(n > 0);

		for (uint32_t k = 0; k < n; k++) {
			st25r3916_emul_fail(chip->emul, k, 1, -EIO);
			zassert_equal(st25r3916_nfca_setup(chip->dev), -EIO,
				      "%s: bus error at frame %u of %u", chip->name, k, n);
			st25r3916_emul_fail(chip->emul, 0, 0, 0);
		}
		zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);
	}
}

/* Field. */

TEST_BUS(st25r3916_rf, test_field_on_and_off)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint8_t op;

		power_up(chip);
		zassert_ok(st25r3916_nfca_setup(chip->dev));

		/*
		 * tx_en and rx_en with en (DS12484 section 4.2.13, Table 21;
		 * DS13541 4.2.13, Table 22). Everything else at reset: the
		 * receiver runs with reset settings (rx_chn, rx_man), no wake-up,
		 * and no field detector, since the chip "is not asked to look
		 * for another reader's field".
		 */
		zassert_ok(st25r3916_field_on(chip->dev), "%s", chip->name);
		op = test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL);
		zassert_equal(op, OP_FIELD_ON, "%s: operation control %02x", chip->name, op);

		/* "The chip stays in Ready mode." */
		zassert_ok(st25r3916_field_off(chip->dev), "%s", chip->name);
		op = test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL);
		zassert_equal(op, OP_READY, "%s: operation control %02x", chip->name, op);
		test_expect_ready_mode(chip);

		/* Twice in a row is harmless. */
		zassert_ok(st25r3916_field_on(chip->dev));
		zassert_ok(st25r3916_field_on(chip->dev));
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL), OP_FIELD_ON);
		zassert_ok(st25r3916_field_off(chip->dev));
		zassert_ok(st25r3916_field_off(chip->dev));
		zassert_equal(test_emul_reg(chip, ST25R3916_REG_OPERATION_CONTROL), OP_READY);
	}
}

/*
 * Each frame of a field call fails in turn, every time from Operation
 * control @p from, so that the call has its frames to send.
 */
static void expect_field_call_eio(const struct test_chip *chip, int (*call)(const struct device *),
				  uint8_t from, const char *what)
{
	uint32_t base;
	uint32_t n;

	zassert_ok(st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_OPERATION_CONTROL, from));
	base = st25r3916_emul_frame_count(chip->emul);
	zassert_ok(call(chip->dev));
	n = st25r3916_emul_frame_count(chip->emul) - base;
	zassert_true(n > 0, "%s: %s sent nothing", chip->name, what);

	for (uint32_t k = 0; k < n; k++) {
		zassert_ok(
			st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_OPERATION_CONTROL, from));
		st25r3916_emul_fail(chip->emul, k, 1, -EIO);
		zassert_equal(call(chip->dev), -EIO, "%s: %s, bus error at frame %u of %u",
			      chip->name, what, k, n);
		st25r3916_emul_fail(chip->emul, 0, 0, 0);
	}
}

TEST_BUS(st25r3916_rf, test_field_calls_report_a_bus_error)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		power_up(chip);
		zassert_ok(st25r3916_nfca_setup(chip->dev));
		expect_field_call_eio(chip, st25r3916_field_on, OP_READY, "field on");
		expect_field_call_eio(chip, st25r3916_field_off, OP_FIELD_ON, "field off");
	}
}

/* REQA and WUPA. */

TEST_BUS(st25r3916_rf, test_reqa_and_wupa_use_their_commands_and_no_fifo)
{
	static const uint8_t answer[] = {0x5A, 0xC3};
	static const struct {
		enum st25r3916_nfca_tx kind;
		uint8_t cmd;
	} cases[] = {
		/* DS12484 Table 13; DS13541 Table 14. */
		{ST25R3916_NFCA_TX_REQA, ST25R3916_CMD_TRANSMIT_REQA},
		{ST25R3916_NFCA_TX_WUPA, ST25R3916_CMD_TRANSMIT_WUPA},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			struct st25r3916_nfca_frame f = short_frame(cases[c].kind);
			uint32_t base = rf_count(chip);
			uint32_t spi_base = st25r3916_emul_frame_count(chip->emul);
			const struct st25r3916_emul_rf_frame *r;
			size_t n;

			script(chip, answer, sizeof(answer), 0, 0);
			zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
			r = sent(chip, base);
			zassert_equal(r->cmd, cases[c].cmd, "%s: command %02x", chip->name, r->cmd);
			expect_ordinary(chip, r);
			expect_nrt(chip, r, NRT_FC);
			expect_answer(chip, &f, answer, sizeof(answer), 0);

			/* No FIFO load for these two. DS12484 4.2.13, 4.4.4; DS13541 the same. */
			n = collect(chip, spi_base);
			for (size_t k = 0; k < n; k++) {
				zassert_false(spi_is_fifo_load(k), "%s: FIFO load before %02x",
					      chip->name, cases[c].cmd);
			}
		}
	}
}

/* Data frames and their CRC. */

TEST_BUS(st25r3916_rf, test_data_frames_with_and_without_crc)
{
	static const uint8_t tx[] = {0x31, 0x42, 0x53, 0x64, 0x75};
	/* Four bytes of answer, then two CRC bytes the card adds. */
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
	static const struct {
		uint32_t flags;
		uint8_t cmd;
		/* The CRC of the answer is checked and taken off. */
		bool rx_crc;
	} cases[] = {
		{0, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, false},
		{ST25R3916_NFCA_TX_CRC, ST25R3916_CMD_TRANSMIT_WITH_CRC, false},
		{ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC, ST25R3916_CMD_TRANSMIT_WITH_CRC,
		 true},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), cases[c].flags);
			uint32_t base = rf_count(chip);
			const struct st25r3916_emul_rf_frame *r;
			bool rx_crc = cases[c].rx_crc;

			/*
			 * Without RX CRC the answer is scripted with a bad CRC: a
			 * chip told not to check reports nothing, and the answer
			 * comes back whole (contract: "returned as received").
			 */
			script(chip, answer, sizeof(answer), 0,
			       rx_crc ? 0 : ST25R3916_EMUL_ANSWER_CRC_ERROR);
			zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s: flags %x",
				   chip->name, cases[c].flags);

			r = sent(chip, base);
			zassert_equal(r->cmd, cases[c].cmd, "%s: flags %x: command %02x",
				      chip->name, cases[c].flags, r->cmd);
			zassert_equal(r->len, sizeof(tx), "%s", chip->name);
			zassert_equal(r->ntx, sizeof(tx), "%s", chip->name);
			zassert_equal(r->last_bits, 0, "%s", chip->name);
			zassert_mem_equal(r->bytes, tx, sizeof(tx), "%s: sent %s", chip->name,
					  test_hex(r->bytes, r->len));
			/* "Without ST25R3916_NFCA_RX_CRC the chip is told not to check a CRC." */
			zassert_equal(r->no_crc_rx, !rx_crc, "%s: flags %x: no_crc_rx %d",
				      chip->name, cases[c].flags, r->no_crc_rx);
			zassert_equal(r->crc_check, rx_crc, "%s: flags %x", chip->name,
				      cases[c].flags);
			expect_ordinary(chip, r);
			expect_nrt(chip, r, NRT_FC);
			expect_answer(chip, &f, answer,
				      rx_crc ? sizeof(answer) - 2 : sizeof(answer), 0);
		}
	}
}

TEST_BUS(st25r3916_rf, test_rx_crc_after_reqa_is_checked)
{
	/*
	 * Transmit REQA and WUPA switch the CRC check off (DS12484 and DS13541
	 * section 4.4.4); of the events that switch it on again, the contract
	 * uses Transmit with CRC, which it requires for RX CRC. A bad CRC after
	 * an answered REQA is still found.
	 */
	static const uint8_t atq[] = {0x5A, 0xC3};
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame reqa = short_frame(ST25R3916_NFCA_TX_REQA);
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		const struct st25r3916_emul_rf_frame *r;
		uint32_t base;
		int ret;

		reader(chip);
		script(chip, atq, sizeof(atq), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &reqa), "%s", chip->name);

		base = rf_count(chip);
		script(chip, answer, sizeof(answer), 0, ST25R3916_EMUL_ANSWER_CRC_ERROR);
		ret = st25r3916_nfca_transceive(chip->dev, &f);
		r = sent(chip, base);
		zassert_equal(r->cmd, ST25R3916_CMD_TRANSMIT_WITH_CRC, "%s", chip->name);
		zassert_true(r->crc_check, "%s: CRC not checked: no_crc_rx %d; returned %d",
			     chip->name, r->no_crc_rx, ret);
		zassert_equal(ret, -EBADMSG, "%s: %d", chip->name, ret);
	}
}

/* Anticollision frames. */

static void expect_anticollision(const struct test_chip *chip,
				 const struct st25r3916_emul_rf_frame *r)
{
	expect_common(chip, r);
	/* antcl on; and no CRC: "Not together with the two CRC flags". */
	zassert_true(r->antcl, "%s: antcl clear for an anticollision frame", chip->name);
	zassert_equal(r->cmd, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, "%s: command %02x", chip->name,
		      r->cmd);
	zassert_false(r->crc_check, "%s", chip->name);
}

TEST_BUS(st25r3916_rf, test_anticollision_frame_of_whole_bytes)
{
	static const uint8_t tx[] = {0x11, 0x22};
	static const uint8_t answer[] = {0x0A, 0x1B, 0x2C, 0x3D, 0x4E};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);
		uint32_t base;
		const struct st25r3916_emul_rf_frame *r;

		reader(chip);
		base = rf_count(chip);
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		r = sent(chip, base);
		expect_anticollision(chip, r);
		zassert_equal(r->ntx, 2, "%s", chip->name);
		zassert_equal(r->last_bits, 0, "%s", chip->name);
		zassert_equal(r->len, 2, "%s", chip->name);
		zassert_mem_equal(r->bytes, tx, sizeof(tx));
		expect_answer(chip, &f, answer, sizeof(answer), 0);
	}
}

TEST_BUS(st25r3916_rf, test_anticollision_frame_with_a_partial_last_byte)
{
	static const uint8_t tx[] = {0x11, 0x22, 0xB6};
	static const uint8_t answer[] = {0x0A, 0x1B, 0x2C};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (uint8_t bits = 1; bits <= 7; bits++) {
			struct st25r3916_nfca_frame f =
				data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);
			uint32_t base = rf_count(chip);
			const struct st25r3916_emul_rf_frame *r;
			uint8_t mask = BIT_MASK(bits);

			f.tx_last_bits = bits;
			script(chip, answer, sizeof(answer), 0, 0);
			zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s: %u bits",
				   chip->name, bits);
			r = sent(chip, base);
			expect_anticollision(chip, r);
			/*
			 * ntx whole bytes and nbtx bits after them, LSB first; the
			 * FIFO holds the partial byte after the whole ones. DS12484
			 * Tables 70, 71; DS13541 Tables 70, 71.
			 */
			zassert_equal(r->ntx, 2, "%s: %u bits: ntx %u", chip->name, bits, r->ntx);
			zassert_equal(r->last_bits, bits, "%s: nbtx %u, want %u", chip->name,
				      r->last_bits, bits);
			zassert_equal(r->len, 3, "%s: %u bits: %u bytes in the FIFO", chip->name,
				      bits, r->len);
			zassert_mem_equal(r->bytes, tx, 2);
			zassert_equal(r->bytes[2] & mask, tx[2] & mask,
				      "%s: %u bits: last byte %02x, want %02x in the low bits",
				      chip->name, bits, r->bytes[2], tx[2]);
			expect_answer(chip, &f, answer, sizeof(answer), 0);
		}
	}
}

TEST_BUS(st25r3916_rf, test_anticollision_setting_is_off_again_for_the_next_frames)
{
	static const uint8_t tx[] = {0x11, 0x22, 0x05};
	static const uint8_t answer[] = {0x0A, 0x1B};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame ac =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);
		struct st25r3916_nfca_frame plain = data_frame(tx, 2, 0);
		struct st25r3916_nfca_frame reqa = short_frame(ST25R3916_NFCA_TX_REQA);
		uint32_t base;

		reader(chip);
		ac.tx_last_bits = 3;
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &ac), "%s", chip->name);

		/* "Off for every other frame." */
		base = rf_count(chip);
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &plain), "%s", chip->name);
		expect_ordinary(chip, sent(chip, base));
		zassert_equal(rec.last_bits, 0, "%s: nbtx %u", chip->name, rec.last_bits);

		/*
		 * And for REQA after another partial frame: with antcl set, nbtx
		 * would have to be 0 first (DS12484 and DS13541 section 4.4.4),
		 * which the emulator checks.
		 */
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &ac), "%s", chip->name);
		base = rf_count(chip);
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &reqa), "%s", chip->name);
		expect_ordinary(chip, sent(chip, base));
	}
}

TEST_BUS(st25r3916_rf, test_anticollision_answer_ending_in_a_partial_byte)
{
	static const uint8_t tx[] = {0x11, 0x22};
	static const uint8_t answer[] = {0x0A, 0x1B, 0x15};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);

		reader(chip);
		/* fifo_lb = 5: five bits in the low part of the last byte. DS12484 Table 67. */
		script(chip, answer, sizeof(answer), 5, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, answer, sizeof(answer), 5);
	}
}

/* Collision display value: c_byte 2, c_bit 3, no parity collision. DS12484 Table 68. */
#define COLLISION_BYTES 2
#define COLLISION_BITS  3
#define COLLISION_DISPLAY                                                                          \
	(FIELD_PREP(ST25R3916_FIELD_C_BYTE, COLLISION_BYTES) |                                     \
	 FIELD_PREP(ST25R3916_FIELD_C_BIT, COLLISION_BITS))

static const uint8_t collided[] = {0x0A, 0x1B, 0x05};

static void script_collision(const struct test_chip *chip)
{
	const struct st25r3916_emul_answer a = {
		.delay_fc = ANSWER_DELAY_FC,
		.data = collided,
		.len = sizeof(collided),
		.last_bits = COLLISION_BITS,
		.flags = ST25R3916_EMUL_ANSWER_COLLISION,
		.collision_display = COLLISION_DISPLAY,
	};

	script_answer(chip, &a);
}

TEST_BUS(st25r3916_rf, test_anticollision_collision_is_reported)
{
	static const uint8_t tx[] = {0x11, 0x22};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);

		reader(chip);
		script_collision(chip);
		/* "With ST25R3916_NFCA_ANTICOLLISION it may hold a collision." */
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_true(f.collision, "%s: no collision reported", chip->name);
		zassert_equal(f.collision_bytes, COLLISION_BYTES, "%s: collision_bytes %u",
			      chip->name, f.collision_bytes);
		zassert_equal(f.collision_bits, COLLISION_BITS, "%s: collision_bits %u", chip->name,
			      f.collision_bits);
		zassert_equal(f.rx_len, sizeof(collided), "%s", chip->name);
		zassert_equal(f.rx_last_bits, COLLISION_BITS, "%s", chip->name);
		zassert_mem_equal(f.rx, collided, sizeof(collided));
	}
}

TEST_BUS(st25r3916_rf, test_parity_effects_of_a_collision_are_not_errors)
{
	/*
	 * In an anticollision frame that reported a collision, a parity error
	 * (I_par) and a missing last parity bit (np_lb, DS12484 Table 67) are
	 * effects of the collision: the collision "is reported instead of being
	 * an error" (the chip header), and the call returns 0.
	 */
	static const uint8_t tx[] = {0x11, 0x22};
	static const uint32_t extra[] = {
		ST25R3916_EMUL_ANSWER_NO_PARITY_LAST,
		ST25R3916_EMUL_ANSWER_PARITY_ERROR,
		ST25R3916_EMUL_ANSWER_PARITY_ERROR | ST25R3916_EMUL_ANSWER_NO_PARITY_LAST,
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t e = 0; e < ARRAY_SIZE(extra); e++) {
			struct st25r3916_nfca_frame f =
				data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);
			const struct st25r3916_emul_answer a = {
				.delay_fc = ANSWER_DELAY_FC,
				.data = collided,
				.len = sizeof(collided),
				.last_bits = COLLISION_BITS,
				.flags = ST25R3916_EMUL_ANSWER_COLLISION | extra[e],
				.collision_display = COLLISION_DISPLAY,
			};
			int ret;

			script_answer(chip, &a);
			ret = st25r3916_nfca_transceive(chip->dev, &f);
			zassert_ok(ret, "%s: collision with flags %x: %d", chip->name, extra[e],
				   ret);
			zassert_true(f.collision, "%s", chip->name);
			zassert_equal(f.collision_bytes, COLLISION_BYTES, "%s", chip->name);
			zassert_equal(f.collision_bits, COLLISION_BITS, "%s", chip->name);
		}
	}
}

TEST_BUS(st25r3916_rf, test_collision_first_in_a_parity_bit_is_damage)
{
	/* c_pb = 1: "a collision the chip found first in a parity bit". DS12484 Table 68. */
	static const uint8_t tx[] = {0x11, 0x22};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);
		const struct st25r3916_emul_answer a = {
			.delay_fc = ANSWER_DELAY_FC,
			.data = collided,
			.len = sizeof(collided),
			.last_bits = COLLISION_BITS,
			.flags = ST25R3916_EMUL_ANSWER_COLLISION,
			.collision_display = COLLISION_DISPLAY | ST25R3916_BIT_C_PB,
		};

		reader(chip);
		script_answer(chip, &a);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_rf, test_collision_without_anticollision_is_damage)
{
	static const uint8_t tx[] = {0x11, 0x22};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);

		reader(chip);
		script_collision(chip);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s: out fields written on failure",
			      chip->name);
	}
}

/* A partial last byte in the answer of an ordinary frame. */

TEST_BUS(st25r3916_rf, test_partial_answer_without_rx_crc_is_returned)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0x0A};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC);

		reader(chip);
		/* "A partial last byte is then allowed in any frame": four bits. */
		script(chip, answer, sizeof(answer), 4, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, answer, sizeof(answer), 4);
	}
}

TEST_BUS(st25r3916_rf, test_partial_answer_with_rx_crc_is_damage)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0x0A, 0x1B, 0x2C, 0x0D};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);

		reader(chip);
		script(chip, answer, sizeof(answer), 4, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
	}
}

/* No answer. */

TEST_BUS(st25r3916_rf, test_no_answer_times_out_after_the_no_response_time)
{
	/* 20 ms: long enough to measure at any tick rate. */
	const uint32_t nrt_fc = 271200;
	const int64_t nrt_ms = 20;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = short_frame(ST25R3916_NFCA_TX_REQA);
		uint32_t base;
		int64_t start;
		int64_t took;

		reader(chip);
		f.no_response_fc = nrt_fc;
		base = rf_count(chip);
		start = k_uptime_get();
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
			      chip->name);
		took = k_uptime_get() - start;
		zassert_true(took >= nrt_ms - test_tick_ms(), "%s: gave up after %lld ms",
			     chip->name, took);
		zassert_true(took <= nrt_ms + slack_ms(), "%s: took %lld ms", chip->name, took);
		expect_nrt(chip, sent(chip, base), nrt_fc);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
	}
}

TEST_BUS(st25r3916_rf, test_no_response_time_takes_the_finer_step_that_holds_it)
{
	static const uint32_t times[] = {
		1,
		ST25R3916_NRT_STEP_FC,
		ST25R3916_NRT_STEP_FC + 1,
		NRT_FC,
		/* The boundary: the largest wait whose load the fine step holds, and one more. */
		NRT_FINE_MAX_FC - RX_START_DETECT_FC,
		NRT_FINE_MAX_FC - RX_START_DETECT_FC + 1,
		NRT_FINE_MAX_FC - 1,
		NRT_FINE_MAX_FC,
		NRT_FINE_MAX_FC + 1,
		NRT_FINE_MAX_FC + ST25R3916_NRT_STEP_LONG_FC,
		/* The longest the timer holds, reached with less than the delay to spare. */
		NRT_MAX_FC - ST25R3916_NRT_STEP_LONG_FC - RX_START_DETECT_FC,
		NRT_MAX_FC - ST25R3916_NRT_STEP_LONG_FC - RX_START_DETECT_FC + 1,
		NRT_MAX_FC - RX_START_DETECT_FC,
		NRT_MAX_FC - 1,
		NRT_MAX_FC,
	};
	static const uint8_t answer[] = {0x0A, 0x1B};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t t = 0; t < ARRAY_SIZE(times); t++) {
			struct st25r3916_nfca_frame f = short_frame(ST25R3916_NFCA_TX_WUPA);
			uint32_t base = rf_count(chip);
			const struct st25r3916_emul_rf_frame *r;
			int ret;

			/* The answer comes before the long times, so no test waits for them. */
			st25r3916_emul_answer_clear(chip->emul);
			script(chip, answer, sizeof(answer), 0, 0);
			f.no_response_fc = times[t];
			ret = st25r3916_nfca_transceive(chip->dev, &f);
			r = sent(chip, base);
			expect_nrt(chip, r, times[t]);
			if (times[t] >
			    NRT_MAX_FC - ST25R3916_NRT_STEP_LONG_FC - RX_START_DETECT_FC) {
				/* nrt FFh FFh with the long step. DS12484 Tables 49-51. */
				zassert_equal(r->nrt, 0xFFFF, "%s: nrt %04x", chip->name, r->nrt);
				zassert_true(r->nrt_step, "%s", chip->name);
			}
			/* An answer whose first edge comes within the wait is received. */
			zassert_equal(ret, times[t] >= ANSWER_DELAY_FC ? 0 : -ETIMEDOUT,
				      "%s: %u fc: %d", chip->name, times[t], ret);
		}
	}
}

/*
 * The detection delay the public header names is four bit durations at
 * 106 kbit/s (DS12484 and DS13541 Table 38; Digital 2.3 section 3.1).
 */
ZTEST(st25r3916_rf, test_rx_start_detect_delay_is_four_bit_durations)
{
	zassert_equal(ST25R3916_NFCA_RX_START_DETECT_FC, RX_START_DETECT_FC);
}

/* A frame whose answer's first edge comes @p edge_fc after the end of the transmission. */
static int frame_answered_at(const struct test_chip *chip, uint32_t wait_fc, uint32_t edge_fc)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3};
	struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
	const struct st25r3916_emul_answer a = {
		.delay_fc = edge_fc,
		.data = answer,
		.len = sizeof(answer),
	};
	int ret;

	st25r3916_emul_answer_clear(chip->emul);
	script_answer(chip, &a);
	f.no_response_fc = wait_fc;
	ret = st25r3916_nfca_transceive(chip->dev, &f);
	if (ret == 0) {
		expect_answer(chip, &f, answer, sizeof(answer), 0);
	}

	return ret;
}

/*
 * An answer on time is received although the chip detects its start only
 * four bit durations after its first edge (Table 38): the first edge at the
 * wait, or a little before it, puts the detected start past the wait rounded
 * up to the timer's step. A chip loaded with the wait alone runs out first
 * and reports I_nre (section 4.2.7, B 4.2.6), so these frames end in
 * -ETIMEDOUT there.
 */
TEST_BUS(st25r3916_rf, test_answer_on_time_is_received_though_detected_four_bits_later)
{
	static const uint32_t waits[] = {WAIT_LAST_0_FC, WAIT_LAST_1_FC};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t w = 0; w < ARRAY_SIZE(waits); w++) {
			uint32_t wait = waits[w];
			uint32_t edges[] = {wait, wait - 128,
					    ROUND_UP(wait, 64) - RX_START_DETECT_FC};

			for (size_t e = 0; e < ARRAY_SIZE(edges); e++) {
				/* What this test is for: detected after the wait's own rounding. */
				zassert_true(edges[e] + RX_START_DETECT_FC >= ROUND_UP(wait, 64));
				zassert_ok(frame_answered_at(chip, wait, edges[e]),
					   "%s: wait %u fc, first edge at %u fc", chip->name, wait,
					   edges[e]);
				expect_nrt(chip, sent(chip, rf_count(chip) - 1), wait);
			}
		}
	}
}

/*
 * An answer that starts too late is not received, with times worked out by
 * hand from the datasheet. A wait of 1428/fc plus the 512/fc detection delay
 * (Table 38) is 1940/fc, 31 steps of 64/fc rounded up (Tables 49 to 51):
 * 1984/fc. Each edge sits inside one timer step, so a load one step off
 * either way changes the outcome. First edge at 1440/fc: start 1952/fc, before
 * 1984 (received) and after a load one step shorter, 1920. First edge at
 * 1500/fc: start 2012/fc, past 1984, so the timer raises I_nre first
 * (section 4.2.7, B 4.2.6), -ETIMEDOUT; a load one step longer, 2048, would
 * take it. 2112/fc starts after the timer. For 1492/fc: 2004/fc, 32 steps,
 * 2048/fc; first edges 1500/fc (start 2012, between 1984 and 2048), 1560/fc
 * (start 2072, between 2048 and 2112) and 2176/fc.
 */
TEST_BUS(st25r3916_rf, test_answer_detected_after_the_timer_times_out)
{
	static const struct {
		uint32_t wait;
		uint32_t taken;
		uint32_t late;
		uint32_t after;
	} cases[] = {
		{WAIT_LAST_0_FC, 1440, 1500, 2112},
		{WAIT_LAST_1_FC, 1500, 1560, 2176},
	};

	zassert_equal(WAIT_LAST_0_FC, 1428);
	zassert_equal(WAIT_LAST_1_FC, 1492);
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			uint32_t wait = cases[c].wait;

			zassert_ok(frame_answered_at(chip, wait, cases[c].taken), "%s: wait %u fc",
				   chip->name, wait);
			zassert_equal(frame_answered_at(chip, wait, cases[c].late), -ETIMEDOUT,
				      "%s: wait %u fc, first edge at %u fc", chip->name, wait,
				      cases[c].late);
			zassert_equal(frame_answered_at(chip, wait, cases[c].after), -ETIMEDOUT,
				      "%s: wait %u fc, first edge after the timer", chip->name,
				      wait);
			expect_second_frame_works(chip, "an answer too late");
		}
	}
}

/*
 * mask_rx_fc goes into the Mask receive timer in its 64/fc step, rounded
 * down, mrt_step 0 (the chip header; DS12484 and DS13541 Table 48, Table 51).
 */
TEST_BUS(st25r3916_rf, test_mask_receive_time_written)
{
	static const struct {
		uint32_t fc;
		uint8_t reg;
	} cases[] = {
		{MASK_MIN_FC, 4},   {MASK_MIN_FC + 63, 4},  {300, 4}, {1044, 16}, {1108, 17},
		{MASK_MAX_FC, 255}, {MASK_MAX_FC - 1, 254},
	};
	static const uint8_t tx[] = {0x31, 0x42};

	zassert_equal(ST25R3916_NFCA_MASK_RX_FC_MIN, MASK_MIN_FC);
	zassert_equal(ST25R3916_NFCA_MASK_RX_FC_MAX, MASK_MAX_FC);
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
			const struct st25r3916_emul_rf_frame *r;

			f.mask_rx_fc = cases[c].fc;
			zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
				      chip->name);
			r = sent(chip, rf_count(chip) - 1);
			zassert_equal(r->mrt, cases[c].reg, "%s: %u fc gave %u", chip->name,
				      cases[c].fc, r->mrt);
			zassert_equal(r->mrt_fc, cases[c].reg * 64, "%s: mrt_step set", chip->name);
			zassert_equal(test_emul_reg(chip, ST25R3916_REG_TIMER_AND_EMV_CONTROL) &
					      ST25R3916_BIT_MRT_STEP,
				      0);
		}
	}
}

/*
 * The mask receive time starts at the end of the transmission: an answer
 * that starts inside it is not taken, one that starts after it is (DS12484
 * section 4.2.7, Table 48).
 */
TEST_BUS(st25r3916_rf, test_mask_receive_time_hides_answer)
{
	static const uint8_t answer[] = {0x0A, 0x1B};
	static const uint8_t tx[] = {0x31, 0x42};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);

		reader(chip);
		f.mask_rx_fc = ANSWER_DELAY_FC + 64;
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
			      chip->name);
		f = data_frame(tx, sizeof(tx), 0);
		f.mask_rx_fc = ANSWER_DELAY_FC - 64;
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
	}
}

/*
 * The timers are written only while stopped (DS12484 section 4.2.7): a frame
 * whose No-response time ends while its long mask still runs, then another
 * frame at once. The emulator counts a timer write while it runs as a
 * violation, which TEST_BUS checks.
 */
TEST_BUS(st25r3916_rf, test_timers_written_while_stopped)
{
	static const uint8_t tx[] = {0x31, 0x42};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (int k = 0; k < 3; k++) {
			struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);

			f.mask_rx_fc = MASK_MAX_FC;
			f.no_response_fc = 640;
			zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
				      chip->name);
		}
	}
}

/* Damaged answers. */

TEST_BUS(st25r3916_rf, test_damaged_answers)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4};
	static const struct {
		uint32_t frame_flags;
		uint32_t answer_flags;
		const char *what;
	} cases[] = {
		{ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC, ST25R3916_EMUL_ANSWER_CRC_ERROR,
		 "CRC error"},
		{ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC,
		 ST25R3916_EMUL_ANSWER_CRC_ERROR | ST25R3916_EMUL_ANSWER_ERRORS_FIRST,
		 "CRC error before the end"},
		{0, ST25R3916_EMUL_ANSWER_PARITY_ERROR, "parity error"},
		{ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC, ST25R3916_EMUL_ANSWER_PARITY_ERROR,
		 "parity error, CRC"},
		{0, ST25R3916_EMUL_ANSWER_NO_PARITY_LAST, "missing parity bit"},
		{ST25R3916_NFCA_ANTICOLLISION, ST25R3916_EMUL_ANSWER_PARITY_ERROR,
		 "parity error, anticollision without collision"},
		/* With I_err1 the Collision display is not valid (Tables 67, 68). */
		{ST25R3916_NFCA_ANTICOLLISION,
		 ST25R3916_EMUL_ANSWER_HARD_ERROR | ST25R3916_EMUL_ANSWER_COLLISION,
		 "hard framing error and collision, anticollision"},
		{ST25R3916_NFCA_ANTICOLLISION, ST25R3916_EMUL_ANSWER_NO_PARITY_LAST,
		 "missing parity bit, anticollision without collision"},
		{0, ST25R3916_EMUL_ANSWER_HARD_ERROR, "hard framing error"},
		{ST25R3916_NFCA_ANTICOLLISION, ST25R3916_EMUL_ANSWER_HARD_ERROR,
		 "hard framing error, anticollision"},
		{0, ST25R3916_EMUL_ANSWER_PARITY_ERROR | ST25R3916_EMUL_ANSWER_ERRORS_FIRST,
		 "parity error before the end"},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			struct st25r3916_nfca_frame f =
				data_frame(tx, sizeof(tx), cases[c].frame_flags);

			script(chip, answer, sizeof(answer), 0, cases[c].answer_flags);
			zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s: %s",
				      chip->name, cases[c].what);
			zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s: %s", chip->name, cases[c].what);
		}
	}
}

TEST_BUS(st25r3916_rf, test_soft_framing_error_alone_is_not_damage)
{
	/*
	 * I_err2 is a "framing error that does not result in corrupted Rx data"
	 * (DS12484 Table 64; DS13541 Table 64), and the contract: "A framing
	 * error that, by the chip's report, left the data intact is not an
	 * error: the answer is returned".
	 */
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		int ret;

		reader(chip);
		script(chip, answer, sizeof(answer), 0, ST25R3916_EMUL_ANSWER_SOFT_ERROR);
		ret = st25r3916_nfca_transceive(chip->dev, &f);
		zassert_ok(ret, "%s: soft framing error alone: %d", chip->name, ret);
		expect_answer(chip, &f, answer, sizeof(answer) - 2, 0);
	}
}

TEST_BUS(st25r3916_rf, test_empty_and_too_short_answers_are_damage)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t one[] = {0xA1};
	static const uint8_t two[] = {0xA1, 0xB2};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);

		/* "An answer of no bytes at all is -EBADMSG", with or without CRC. */
		f = data_frame(tx, sizeof(tx), 0);
		script(chip, NULL, 0, 0, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		f = data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		script(chip, NULL, 0, 0, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);

		/* "An answer shorter than its CRC." */
		f = data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		script(chip, one, sizeof(one), 0, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);

		/* "An answer with no byte besides its CRC": success means rx_len >= 1. */
		f = data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		script(chip, two, sizeof(two), 0, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
	}
}

/* Sizes. */

TEST_BUS(st25r3916_rf, test_frame_sizes_to_send)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		static const uint8_t answer[] = {0x0A, 0x1B};
		struct st25r3916_nfca_frame f;
		uint32_t base;
		uint32_t spi_base;
		const struct st25r3916_emul_rf_frame *r;

		reader(chip);
		for (size_t k = 0; k < sizeof(big); k++) {
			big[k] = (uint8_t)(k * 7 + 1);
		}

		/* "At most ST25R3916_FIFO_SIZE bytes each way." */
		f = data_frame(big, ST25R3916_FIFO_SIZE + 1, 0);
		base = rf_count(chip);
		spi_base = st25r3916_emul_frame_count(chip->emul);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);
		expect_nothing_sent(chip, base, "FIFO size + 1");
		/* "Nothing was sent to the chip." */
		test_expect_frames(chip, spi_base);

		f = data_frame(big, ST25R3916_FIFO_SIZE, ST25R3916_NFCA_TX_CRC);
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		r = sent(chip, base);
		zassert_equal(r->len, ST25R3916_FIFO_SIZE, "%s", chip->name);
		zassert_equal(r->ntx, ST25R3916_FIFO_SIZE, "%s", chip->name);
		zassert_mem_equal(r->bytes, big, ST25R3916_FIFO_SIZE, "%s", chip->name);
		expect_answer(chip, &f, answer, sizeof(answer), 0);
	}
}

TEST_BUS(st25r3916_rf, test_answer_sizes)
{
	static const uint8_t tx[] = {0x31};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f;

		reader(chip);
		for (size_t k = 0; k < sizeof(big); k++) {
			big[k] = (uint8_t)(k * 13 + 5);
		}

		/* "The answer does not fit rx_cap." */
		f = data_frame(tx, sizeof(tx), 0);
		f.rx_cap = 4;
		script(chip, big, 5, 0, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);

		f = data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		f.rx_cap = 4;
		script(chip, big, 5 + 2, 0, 0);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EMSGSIZE, "%s",
			      chip->name);

		/* Exactly rx_cap, counted after the CRC bytes are taken off. */
		f = data_frame(tx, sizeof(tx), 0);
		f.rx_cap = 4;
		script(chip, big, 4, 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, big, 4, 0);

		f = data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		f.rx_cap = 4;
		script(chip, big, 4 + 2, 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, big, 4, 0);

		/* A full FIFO, CRC bytes counted. */
		f = data_frame(tx, sizeof(tx), 0);
		f.rx_cap = ST25R3916_FIFO_SIZE;
		script(chip, big, ST25R3916_FIFO_SIZE, 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, big, ST25R3916_FIFO_SIZE, 0);

		f = data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
		f.rx_cap = ST25R3916_FIFO_SIZE - 2;
		script(chip, big, ST25R3916_FIFO_SIZE, 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, big, ST25R3916_FIFO_SIZE - 2, 0);
	}
}

TEST_BUS(st25r3916_rf, test_answer_longer_than_the_fifo)
{
	/*
	 * More than 512 bytes overflow the FIFO, "including received CRC bytes"
	 * (DS12484 4.3.1; DS13541 4.3.1): the answer does not fit the FIFO.
	 */
	static const uint8_t tx[] = {0x31};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
		int ret;

		reader(chip);
		script(chip, big, ST25R3916_FIFO_SIZE + 1, 0, 0);
		ret = st25r3916_nfca_transceive(chip->dev, &f);
		/* "The answer does not fit the chip's FIFO." */
		zassert_equal(ret, -EMSGSIZE, "%s: %d", chip->name, ret);

		/* "Then an answer longer than the FIFO, then a damaged answer." */
		f = data_frame(tx, sizeof(tx), 0);
		script(chip, big, ST25R3916_FIFO_SIZE + 1, 0, ST25R3916_EMUL_ANSWER_PARITY_ERROR);
		ret = st25r3916_nfca_transceive(chip->dev, &f);
		zassert_equal(ret, -EMSGSIZE, "%s: longer and damaged: %d", chip->name, ret);
	}
}

TEST_BUS(st25r3916_rf, test_no_answer_comes_before_a_damaged_answer)
{
	/*
	 * I_nre and I_rxe both reported for one frame, with or without an error:
	 * "bus error, then no answer, then ... a damaged answer", so -ETIMEDOUT.
	 */
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4};
	static const uint32_t extra[] = {
		0,
		ST25R3916_EMUL_ANSWER_PARITY_ERROR,
		ST25R3916_EMUL_ANSWER_HARD_ERROR,
		ST25R3916_EMUL_ANSWER_CRC_ERROR,
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t e = 0; e < ARRAY_SIZE(extra); e++) {
			struct st25r3916_nfca_frame f = data_frame(
				tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);
			int ret;

			script(chip, answer, sizeof(answer), 0,
			       extra[e] | ST25R3916_EMUL_ANSWER_WITH_NRE);
			ret = st25r3916_nfca_transceive(chip->dev, &f);
			zassert_equal(ret, -ETIMEDOUT, "%s: I_nre and I_rxe, flags %x: %d",
				      chip->name, extra[e], ret);
			zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
		}
	}
}

/* Malformed frames. */

TEST_BUS(st25r3916_rf, test_malformed_frames_are_refused_and_not_sent)
{
	static const uint8_t tx[] = {0x31, 0x42};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct {
			struct st25r3916_nfca_frame f;
			const char *what;
		} cases[] = {
			{data_frame(tx, sizeof(tx), 0), "unknown kind"},
			{data_frame(tx, sizeof(tx), BIT(3)), "unknown flag"},
			{short_frame(ST25R3916_NFCA_TX_REQA), "bytes with REQA"},
			{short_frame(ST25R3916_NFCA_TX_WUPA), "bytes with WUPA"},
			{data_frame(tx, 0, 0), "no bytes for a data frame"},
			{data_frame(tx, sizeof(tx), 0), "partial last byte without anticollision"},
			{data_frame(tx, sizeof(tx),
				    ST25R3916_NFCA_ANTICOLLISION | ST25R3916_NFCA_TX_CRC),
			 "anticollision with TX CRC"},
			{data_frame(tx, sizeof(tx),
				    ST25R3916_NFCA_ANTICOLLISION | ST25R3916_NFCA_RX_CRC),
			 "anticollision with RX CRC"},
			{data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION),
			 "tx_last_bits above 7"},
			{data_frame(tx, sizeof(tx), 0), "no_response_fc of 0"},
			{data_frame(tx, sizeof(tx), 0), "no_response_fc beyond the timer"},
			{data_frame(tx, sizeof(tx), 0), "rx_cap of 0"},
			{data_frame(tx, sizeof(tx), 0), "no rx buffer"},
			{data_frame(tx, sizeof(tx), ST25R3916_NFCA_RX_CRC),
			 "RX CRC without TX CRC"},
			{short_frame(ST25R3916_NFCA_TX_REQA), "partial last byte with REQA"},
			{short_frame(ST25R3916_NFCA_TX_REQA), "TX CRC with REQA"},
			{short_frame(ST25R3916_NFCA_TX_WUPA), "RX CRC with WUPA"},
			{short_frame(ST25R3916_NFCA_TX_REQA), "anticollision with REQA"},
			{short_frame(ST25R3916_NFCA_TX_WUPA), "anticollision with WUPA"},
			{data_frame(tx, sizeof(tx), 0), "no_response_fc of FFFFFFC0h"},
			{short_frame(ST25R3916_NFCA_TX_REQA), "no_response_fc of UINT32_MAX"},
			{data_frame(tx, sizeof(tx), 0), "mask_rx_fc below the minimum"},
			{short_frame(ST25R3916_NFCA_TX_REQA), "mask_rx_fc above the maximum"},
			{data_frame(tx, sizeof(tx), 0), "mask_rx_fc of 0"},
		};

		cases[0].f.kind = (enum st25r3916_nfca_tx)(ST25R3916_NFCA_TX_WUPA + 1);
		cases[2].f.tx = tx;
		cases[2].f.tx_len = sizeof(tx);
		cases[3].f.tx = tx;
		cases[3].f.tx_len = 1;
		cases[5].f.tx_last_bits = 4;
		cases[6].f.tx_last_bits = 0;
		cases[8].f.tx_last_bits = 8;
		cases[9].f.no_response_fc = 0;
		/* The largest time is 0xFFFF x 4096/fc. DS12484 Tables 49-51. */
		cases[10].f.no_response_fc = NRT_MAX_FC + 1;
		cases[11].f.rx_cap = 0;
		cases[12].f.rx = NULL;
		cases[14].f.tx_last_bits = 3;
		cases[15].f.flags = ST25R3916_NFCA_TX_CRC;
		cases[16].f.flags = ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC;
		/* "Any flag given with REQA or WUPA"; antcl only for those frames (Table 27). */
		cases[17].f.flags = ST25R3916_NFCA_ANTICOLLISION;
		cases[18].f.flags = ST25R3916_NFCA_ANTICOLLISION;
		/* Far beyond the timer: no rounding may bring them back into range. */
		cases[19].f.no_response_fc = 0xFFFFFFC0U;
		cases[20].f.no_response_fc = UINT32_MAX;
		/* The range of Table 48 with mrt_step 0: 4 to 255 steps of 64/fc. */
		cases[21].f.mask_rx_fc = MASK_MIN_FC - 1;
		cases[22].f.mask_rx_fc = MASK_MAX_FC + 1;
		cases[23].f.mask_rx_fc = 0;

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			uint32_t base = rf_count(chip);
			uint32_t spi_base = st25r3916_emul_frame_count(chip->emul);

			cases[c].f.rx_len = UNTOUCHED_LEN;
			zassert_equal(st25r3916_nfca_transceive(chip->dev, &cases[c].f), -EINVAL,
				      "%s: %s", chip->name, cases[c].what);
			expect_nothing_sent(chip, base, cases[c].what);
			/* "Nothing was sent to the chip." */
			test_expect_frames(chip, spi_base);
			zassert_equal(cases[c].f.rx_len, UNTOUCHED_LEN, "%s: %s", chip->name,
				      cases[c].what);
		}

		/* And the chip still works. */
		{
			struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);

			script(chip, tx, sizeof(tx), 0, 0);
			zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		}
	}
}

/* Chip misbehaviour. */

TEST_BUS(st25r3916_rf, test_missing_end_of_transmission_is_eio_in_bounded_time)
{
	static const uint8_t tx[] = {0x31, 0x42};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
		int64_t start;
		int64_t took;

		reader(chip);
		script(chip, tx, sizeof(tx), 0, 0);
		st25r3916_emul_rf_faults(chip->emul, ST25R3916_EMUL_RF_NO_TXE);
		start = k_uptime_get();
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EIO, "%s", chip->name);
		took = k_uptime_get() - start;
		TC_PRINT("%s: no I_txe: -EIO after %lld ms\n", chip->name, took);
		zassert_true(took < HANG_LIMIT_MS, "%s: took %lld ms", chip->name, took);
		zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
	}
}

/*
 * No end of reception and no I_nre within the bound. The status registers
 * hold masked interrupts too and a corrupted frame may never raise I_rxe
 * (section 4.3.1); without EMV mode the No-response timer stops only at a
 * detected start (section 4.2.7, B 4.2.6), and nrt_on shows whether it runs
 * (Table 72). So what the chip shows at the bound decides, each case alone:
 * - a start, I_rxs (masked for the frame, the chip header): damage, -EBADMSG;
 * - an error flag, nothing else: -EBADMSG;
 * - the timer stopped without I_nre, nothing else: an answer started, -EBADMSG;
 * - none of these and the timer still running: the chip misbehaves, -EIO.
 * Each ends within the bound, and the next frame works.
 */
TEST_BUS(st25r3916_rf, test_missing_end_of_reception_by_what_the_chip_shows)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
	static const struct {
		uint32_t faults;
		bool answer;
		uint32_t answer_flags;
		int ret;
		const char *what;
	} cases[] = {
		{ST25R3916_EMUL_RF_NO_RXE | ST25R3916_EMUL_RF_NRT_HANGS, true, 0, -EBADMSG,
		 "I_rxs alone, timer running"},
		{ST25R3916_EMUL_RF_NO_RXE | ST25R3916_EMUL_RF_NO_RXS | ST25R3916_EMUL_RF_NRT_HANGS,
		 true, ST25R3916_EMUL_ANSWER_HARD_ERROR | ST25R3916_EMUL_ANSWER_ERRORS_FIRST,
		 -EBADMSG, "I_err1 alone, no I_rxs, timer running"},
		{ST25R3916_EMUL_RF_NO_RXE | ST25R3916_EMUL_RF_NO_RXS, true, 0, -EBADMSG,
		 "timer stopped without I_nre, no I_rxs"},
		{ST25R3916_EMUL_RF_NRT_HANGS, false, 0, -EIO, "no answer, timer running"},
		{ST25R3916_EMUL_RF_NO_RXE | ST25R3916_EMUL_RF_NO_RXS | ST25R3916_EMUL_RF_NRT_HANGS,
		 true, 0, -EIO, "an answer the chip shows nothing of, timer running"},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
			int64_t start;
			int64_t took;

			st25r3916_emul_answer_clear(chip->emul);
			if (cases[c].answer) {
				script(chip, answer, sizeof(answer), 0, cases[c].answer_flags);
			}
			st25r3916_emul_rf_faults(chip->emul, cases[c].faults);
			start = k_uptime_get();
			zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), cases[c].ret,
				      "%s: %s", chip->name, cases[c].what);
			took = k_uptime_get() - start;
			TC_PRINT("%s: %s: %d after %lld ms\n", chip->name, cases[c].what,
				 cases[c].ret, took);
			zassert_true(took < HANG_LIMIT_MS, "%s: took %lld ms", chip->name, took);
			zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
			st25r3916_emul_rf_faults(chip->emul, 0);
			expect_second_frame_works(chip, cases[c].what);
		}
	}
}

/* A space-A register read that starts at @p addr. DS12484 Table 11; DS13541 Table 12. */
static bool spi_reads_from(size_t k, unsigned int addr)
{
	return spi[k].len >= 2 && spi[k].bytes[0] == (ST25R3916_SPI_REG_READ | addr);
}

/*
 * A bus error on either read at the bound, of the status registers or of
 * the Bit rate detection display register (Table 72), is -EIO, whatever the
 * chip would have shown: here a timer that stopped without I_nre, -EBADMSG
 * when both reads work.
 */
TEST_BUS(st25r3916_rf, test_bus_error_on_the_reads_at_the_bound)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3};
	const uint32_t faults = ST25R3916_EMUL_RF_NO_RXE | ST25R3916_EMUL_RF_NO_RXS;

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
		uint32_t base;
		size_t reads[2] = {SIZE_MAX, SIZE_MAX};
		size_t n;

		reader(chip);
		base = st25r3916_emul_frame_count(chip->emul);
		script(chip, answer, sizeof(answer), 0, 0);
		st25r3916_emul_rf_faults(chip->emul, faults);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		st25r3916_emul_rf_faults(chip->emul, 0);

		/* The last status read and the display read after it. */
		n = collect(chip, base);
		for (size_t k = 0; k < n; k++) {
			if (spi_reads_from(k, ST25R3916_REG_BIT_RATE_DETECTION_DISPLAY)) {
				reads[1] = k;
			}
		}
		zassert_not_equal(reads[1], SIZE_MAX, "%s: nrt_on not read", chip->name);
		for (size_t k = 0; k < reads[1]; k++) {
			if (spi_reads_from(k, ST25R3916_REG_MAIN_INTERRUPT)) {
				reads[0] = k;
			}
		}
		zassert_not_equal(reads[0], SIZE_MAX, "%s: no status read", chip->name);

		for (size_t r = 0; r < ARRAY_SIZE(reads); r++) {
			f = data_frame(tx, sizeof(tx), 0);
			st25r3916_emul_answer_clear(chip->emul);
			script(chip, answer, sizeof(answer), 0, 0);
			st25r3916_emul_rf_faults(chip->emul, faults);
			st25r3916_emul_fail(chip->emul, reads[r], 1, -EIO);
			base = st25r3916_emul_frame_count(chip->emul);
			zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EIO,
				      "%s: bus error at frame %zu", chip->name, reads[r]);
			/*
			 * The failed transfer is not counted and the call returns at
			 * once: only then did the fault hit the read at the bound.
			 */
			zassert_equal(st25r3916_emul_frame_count(chip->emul) - base, reads[r],
				      "%s: the fault missed the read at frame %zu", chip->name,
				      reads[r]);
			st25r3916_emul_fail(chip->emul, 0, 0, 0);
			st25r3916_emul_rf_faults(chip->emul, 0);
			expect_second_frame_works(chip, "a bus error at the bound");
		}
	}
}

/*
 * I_nre that never reached the IRQ pin, because it is masked (Mask timer and
 * NFC interrupt register, Table 59), is still in the status register
 * (section 4.3.1): found by the read at the bound, it means no answer
 * started, -ETIMEDOUT.
 */
TEST_BUS(st25r3916_rf, test_no_response_found_late_is_a_timeout)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = short_frame(ST25R3916_NFCA_TX_REQA);
		uint8_t mask;
		int64_t start;

		reader(chip);
		mask = test_emul_reg(chip, ST25R3916_REG_MASK_TIMER_AND_NFC_INTERRUPT);
		zassert_ok(st25r3916_emul_reg_set(chip->emul,
						  ST25R3916_REG_MASK_TIMER_AND_NFC_INTERRUPT,
						  mask | ST25R3916_BIT_M_NRE));
		start = k_uptime_get();
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
			      chip->name);
		zassert_true(k_uptime_get() - start < HANG_LIMIT_MS, "%s", chip->name);
		zassert_ok(st25r3916_emul_reg_set(
			chip->emul, ST25R3916_REG_MASK_TIMER_AND_NFC_INTERRUPT, mask));
		expect_second_frame_works(chip, "a late I_nre");
	}
}

TEST_BUS(st25r3916_rf, test_fifo_flags_after_a_reception)
{
	/*
	 * fifo_ovr after a reception: more was received than the FIFO holds
	 * (DS12484 4.3.1), "the answer does not fit the chip's FIFO", -EMSGSIZE.
	 * fifo_unf: the chip claims the host read too much; it misbehaves, -EIO.
	 */
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3};
	static const struct {
		uint32_t flag;
		int ret;
	} cases[] = {
		{ST25R3916_EMUL_ANSWER_FIFO_OVERFLOW, -EMSGSIZE},
		{ST25R3916_EMUL_ANSWER_FIFO_UNDERFLOW, -EIO},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
			int ret;

			script(chip, answer, sizeof(answer), 0, cases[c].flag);
			ret = st25r3916_nfca_transceive(chip->dev, &f);
			zassert_equal(ret, cases[c].ret, "%s: flag %x: %d", chip->name,
				      cases[c].flag, ret);
		}
	}
}

TEST_BUS(st25r3916_rf, test_error_then_no_end_of_reception_is_damage)
{
	/*
	 * "An answer the chip reported an error in and never reported the end
	 * of" is -EBADMSG; -EIO is only for no answer, no error and no end.
	 */
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
	static const struct {
		uint32_t frame_flags;
		uint32_t answer_flags;
		const char *what;
	} cases[] = {
		{0, ST25R3916_EMUL_ANSWER_HARD_ERROR, "I_err1"},
		{0, ST25R3916_EMUL_ANSWER_SOFT_ERROR, "I_err2"},
		{0, ST25R3916_EMUL_ANSWER_PARITY_ERROR, "I_par"},
		{ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC, ST25R3916_EMUL_ANSWER_CRC_ERROR,
		 "I_crc"},
		{0, ST25R3916_EMUL_ANSWER_COLLISION, "I_col"},
		{ST25R3916_NFCA_ANTICOLLISION, ST25R3916_EMUL_ANSWER_COLLISION,
		 "I_col, anticollision"},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		st25r3916_emul_rf_faults(chip->emul, ST25R3916_EMUL_RF_NO_RXE);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			struct st25r3916_nfca_frame f =
				data_frame(tx, sizeof(tx), cases[c].frame_flags);
			int64_t start = k_uptime_get();
			int ret;

			script(chip, answer, sizeof(answer), 0,
			       cases[c].answer_flags | ST25R3916_EMUL_ANSWER_ERRORS_FIRST);
			ret = st25r3916_nfca_transceive(chip->dev, &f);
			zassert_equal(ret, -EBADMSG, "%s: %s, then no I_rxe: %d", chip->name,
				      cases[c].what, ret);
			zassert_true(k_uptime_get() - start < HANG_LIMIT_MS, "%s", chip->name);
			zassert_equal(f.rx_len, UNTOUCHED_LEN, "%s", chip->name);
		}
	}
}

static int frame_with_answer(const struct test_chip *chip, enum st25r3916_nfca_tx kind,
			     uint32_t flags)
{
	static const uint8_t tx[] = {0x31, 0x42, 0x53};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4};
	struct st25r3916_nfca_frame f = kind == ST25R3916_NFCA_TX_DATA
						? data_frame(tx, sizeof(tx), flags)
						: short_frame(kind);
	int ret;

	st25r3916_emul_answer_clear(chip->emul);
	script(chip, answer, sizeof(answer), 0, 0);
	ret = st25r3916_nfca_transceive(chip->dev, &f);
	if (ret == 0) {
		zassert_equal(f.rx_len,
			      (flags & ST25R3916_NFCA_RX_CRC) != 0 ? sizeof(answer) - 2
								   : sizeof(answer),
			      "%s", chip->name);
		zassert_mem_equal(f.rx, answer, f.rx_len, "%s", chip->name);
	}

	return ret;
}

TEST_BUS(st25r3916_rf, test_bus_error_at_each_frame_of_a_transceive)
{
	static const struct {
		enum st25r3916_nfca_tx kind;
		uint32_t flags;
	} cases[] = {
		{ST25R3916_NFCA_TX_REQA, 0},
		{ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC},
		{ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_ANTICOLLISION},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(cases); c++) {
			uint32_t base = st25r3916_emul_frame_count(chip->emul);
			uint32_t n;

			zassert_ok(frame_with_answer(chip, cases[c].kind, cases[c].flags), "%s",
				   chip->name);
			n = st25r3916_emul_frame_count(chip->emul) - base;
			zassert_true(n > 0);

			for (uint32_t k = 0; k < n; k++) {
				st25r3916_emul_fail(chip->emul, k, 1, -EIO);
				zassert_equal(
					frame_with_answer(chip, cases[c].kind, cases[c].flags),
					-EIO, "%s: case %zu: bus error at frame %u of %u",
					chip->name, c, k, n);
				st25r3916_emul_fail(chip->emul, 0, 0, 0);
			}
			zassert_ok(frame_with_answer(chip, cases[c].kind, cases[c].flags),
				   "%s: case %zu after the bus errors", chip->name, c);
		}
	}
}

/* Sequence rules of the documents. */

/*
 * The frames of one call, in the order DS12484 and DS13541 section 4.2.13
 * give for a transceive: Stop all activities, Reset RX gain, the timers, the
 * number of transmitted bytes, the FIFO load (not for REQA and WUPA), then
 * the transmit command. Before Transmit with or without CRC, Clear FIFO comes
 * first, "followed by the definition of the number of transmitted bytes and
 * writing data" (section 4.4.4; 4.4.3 says to send it before writing the
 * FIFO). Section 4.4.2 says Stop all activities performs Clear FIFO, which the
 * emulator accepts; the driver is held to the sequence as listed.
 */
static void expect_sequence(const struct test_chip *chip, enum st25r3916_nfca_tx kind,
			    uint32_t flags, uint8_t want_cmd)
{
	static const uint8_t tx[] = {0x31, 0x42, 0x53};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4};
	struct st25r3916_nfca_frame f = kind == ST25R3916_NFCA_TX_DATA
						? data_frame(tx, sizeof(tx), flags)
						: short_frame(kind);
	bool fifo_cmd = kind == ST25R3916_NFCA_TX_DATA;
	uint32_t base;
	size_t n;
	size_t cmd_at = SIZE_MAX;
	size_t stop_at = SIZE_MAX;
	size_t gain_at = SIZE_MAX;
	size_t clear_at = SIZE_MAX;
	size_t length_at = SIZE_MAX;
	size_t load_at = SIZE_MAX;

	script(chip, answer, sizeof(answer), 0, 0);
	base = st25r3916_emul_frame_count(chip->emul);
	zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
	n = collect(chip, base);

	for (size_t k = 0; k < n; k++) {
		if (spi_is_transmit(k)) {
			zassert_equal(cmd_at, SIZE_MAX, "%s: two transmit commands", chip->name);
			cmd_at = k;
		}
	}
	zassert_not_equal(cmd_at, SIZE_MAX, "%s: no transmit command", chip->name);
	zassert_true(spi_is_cmd(cmd_at, want_cmd), "%s: transmit command %02x, want %02x",
		     chip->name, spi[cmd_at].bytes[0], want_cmd);

	/* The last Stop all activities before the command, and what follows it. */
	for (size_t k = 0; k < cmd_at; k++) {
		if (spi_is_cmd(k, ST25R3916_CMD_STOP_ALL_ACTIVITIES) ||
		    spi_is_cmd(k, ST25R3916_CMD_STOP_ALL_ACTIVITIES + 1)) {
			stop_at = k;
		}
	}
	zassert_not_equal(stop_at, SIZE_MAX, "%s: %02x: no Stop all activities", chip->name,
			  want_cmd);
	for (size_t k = stop_at + 1; k < cmd_at; k++) {
		if (spi_is_cmd(k, ST25R3916_CMD_RESET_RX_GAIN)) {
			gain_at = MIN(gain_at, k);
		}
		if (spi_is_cmd(k, ST25R3916_CMD_CLEAR_FIFO)) {
			clear_at = MIN(clear_at, k);
		}
		if (spi_writes(k, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1) ||
		    spi_writes(k, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2)) {
			length_at = MIN(length_at, k);
		}
		if (spi_is_fifo_load(k)) {
			zassert_equal(load_at, SIZE_MAX, "%s: two FIFO loads", chip->name);
			load_at = k;
		}
	}
	/* "Execute the direct command Reset RX gain" after Stop all activities. */
	zassert_not_equal(gain_at, SIZE_MAX,
			  "%s: %02x: no Reset RX gain between Stop all activities and the command",
			  chip->name, want_cmd);

	if (fifo_cmd) {
		zassert_not_equal(clear_at, SIZE_MAX,
				  "%s: %02x: no Clear FIFO after Stop all activities", chip->name,
				  want_cmd);
		zassert_not_equal(length_at, SIZE_MAX, "%s: length not written", chip->name);
		zassert_not_equal(load_at, SIZE_MAX, "%s: no FIFO load", chip->name);
		zassert_true(clear_at < length_at && length_at < load_at,
			     "%s: %02x: Clear FIFO at %zu, length at %zu, FIFO load at %zu",
			     chip->name, want_cmd, clear_at, length_at, load_at);
	} else {
		zassert_equal(load_at, SIZE_MAX, "%s: FIFO load before %02x", chip->name, want_cmd);
	}

	/* The timers are set before the transmission starts them. DS12484 4.2.7. */
	for (size_t k = cmd_at + 1; k < n; k++) {
		zassert_false(spi_writes(k, ST25R3916_REG_NO_RESPONSE_TIMER_1) ||
				      spi_writes(k, ST25R3916_REG_NO_RESPONSE_TIMER_2) ||
				      spi_writes(k, ST25R3916_REG_TIMER_AND_EMV_CONTROL),
			      "%s: timer written after the transmit command", chip->name);
	}
}

TEST_BUS(st25r3916_rf, test_frame_sequence_on_the_bus)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		expect_sequence(chip, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_TX_CRC,
				ST25R3916_CMD_TRANSMIT_WITH_CRC);
		expect_sequence(chip, ST25R3916_NFCA_TX_DATA, 0,
				ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
		expect_sequence(chip, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_ANTICOLLISION,
				ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
		expect_sequence(chip, ST25R3916_NFCA_TX_REQA, 0, ST25R3916_CMD_TRANSMIT_REQA);
		expect_sequence(chip, ST25R3916_NFCA_TX_WUPA, 0, ST25R3916_CMD_TRANSMIT_WUPA);
	}
}

/* The index of the transmit command among the frames of one call. */
static size_t transmit_index(const struct test_chip *chip)
{
	uint32_t base = st25r3916_emul_frame_count(chip->emul);
	size_t n;

	zassert_ok(frame_with_answer(chip, ST25R3916_NFCA_TX_REQA, 0), "%s", chip->name);
	n = collect(chip, base);
	for (size_t k = 0; k < n; k++) {
		if (spi_is_transmit(k)) {
			return k;
		}
	}
	zassert_unreachable("%s: no transmit command", chip->name);

	return 0;
}

TEST_BUS(st25r3916_rf, test_timers_are_written_while_they_are_stopped)
{
	/*
	 * A call that fails just after its transmit command leaves the
	 * No-response timer running. Timer registers "have to be set while the
	 * corresponding timer is not running" (DS12484 4.2.7; DS13541 4.2.6),
	 * which the emulator checks: the next call must stop it first.
	 */
	static const uint8_t answer[] = {0xA1, 0xB2};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = short_frame(ST25R3916_NFCA_TX_REQA);
		size_t at;

		reader(chip);
		at = transmit_index(chip);

		/* One second of No-response time, and no answer. */
		f.no_response_fc = ST25R3916_FC_HZ;
		st25r3916_emul_answer_clear(chip->emul);
		st25r3916_emul_fail(chip->emul, at + 1, 1, -EIO);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EIO, "%s", chip->name);
		st25r3916_emul_fail(chip->emul, 0, 0, 0);
		/*
		 * A REQA lasts well under a millisecond: the timer runs now,
		 * unless the failed call stopped it on its way out.
		 */
		k_sleep(K_MSEC(2));
		TC_PRINT("%s: No-response timer %s running before the next call\n", chip->name,
			 st25r3916_emul_rf_busy(chip->emul) ? "is" : "is not");

		f = short_frame(ST25R3916_NFCA_TX_REQA);
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, answer, sizeof(answer), 0);
	}
}

/* Two frames in a row, the first one failing. */

static void expect_second_frame_works(const struct test_chip *chip, const char *after)
{
	uint32_t base = rf_count(chip);

	zassert_ok(frame_with_answer(chip, ST25R3916_NFCA_TX_DATA,
				     ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC),
		   "%s: after %s", chip->name, after);
	expect_ordinary(chip, sent(chip, base));
	zassert_true(rec.crc_check, "%s: after %s", chip->name, after);
}

TEST_BUS(st25r3916_rf, test_frame_after_a_timeout)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = short_frame(ST25R3916_NFCA_TX_REQA);

		reader(chip);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -ETIMEDOUT, "%s",
			      chip->name);
		expect_second_frame_works(chip, "a timeout");
	}
}

TEST_BUS(st25r3916_rf, test_frame_after_a_damaged_answer)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC);

		reader(chip);
		/* The error comes before I_rxe: an I_rxe may be left over. */
		script(chip, answer, sizeof(answer), 0,
		       ST25R3916_EMUL_ANSWER_CRC_ERROR | ST25R3916_EMUL_ANSWER_ERRORS_FIRST);
		zassert_equal(st25r3916_nfca_transceive(chip->dev, &f), -EBADMSG, "%s", chip->name);
		expect_second_frame_works(chip, "a damaged answer");
	}
}

TEST_BUS(st25r3916_rf, test_frame_after_a_collision)
{
	static const uint8_t tx[] = {0x11, 0x22};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);
		struct st25r3916_nfca_frame g =
			data_frame(tx, sizeof(tx), ST25R3916_NFCA_ANTICOLLISION);
		static const uint8_t answer[] = {0x0A, 0x1B, 0x2C, 0x3D, 0x4E};

		reader(chip);
		script_collision(chip);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		zassert_true(f.collision, "%s", chip->name);
		expect_second_frame_works(chip, "a collision");

		/* An anticollision frame without one reports none. */
		script(chip, answer, sizeof(answer), 0, 0);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &g), "%s", chip->name);
		expect_answer(chip, &g, answer, sizeof(answer), 0);
	}
}

TEST_BUS(st25r3916_rf, test_frame_after_a_missing_interrupt)
{
	/*
	 * No I_txe is the chip misbehaving, -EIO. No I_rxe after a start the
	 * chip shows (I_rxs, the timer stopped) is damage, -EBADMSG (section
	 * 4.3.1; test_missing_end_of_reception_by_what_the_chip_shows).
	 */
	static const struct {
		uint32_t fault;
		int ret;
	} faults[] = {
		{ST25R3916_EMUL_RF_NO_TXE, -EIO},
		{ST25R3916_EMUL_RF_NO_RXE, -EBADMSG},
		{ST25R3916_EMUL_RF_NRT_HANGS | ST25R3916_EMUL_RF_NO_RXE | ST25R3916_EMUL_RF_NO_RXS,
		 -EIO},
	};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		for (size_t c = 0; c < ARRAY_SIZE(faults); c++) {
			st25r3916_emul_rf_faults(chip->emul, faults[c].fault);
			zassert_equal(frame_with_answer(chip, ST25R3916_NFCA_TX_DATA, 0),
				      faults[c].ret, "%s: fault %x", chip->name, faults[c].fault);
			st25r3916_emul_rf_faults(chip->emul, 0);
			expect_second_frame_works(chip, "a missing interrupt");
		}
	}
}

/* Interrupts from before the frame. */

TEST_BUS(st25r3916_rf, test_stale_interrupts_in_the_chip_are_not_taken)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
		/* A late answer: taking an old I_rxe for it would find the FIFO empty. */
		const struct st25r3916_emul_answer a = {
			.delay_fc = 40000,
			.data = answer,
			.len = sizeof(answer),
		};

		reader(chip);
		f.no_response_fc = 2 * a.delay_fc;
		script_answer(chip, &a);
		/* Pending in the chip, unmasked: the IRQ pin is high when the call starts. */
		st25r3916_emul_irq_raise(chip->emul, ST25R3916_IRQ_TXE | IRQ_RXS |
							     ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, answer, sizeof(answer), 0);
	}
}

TEST_BUS(st25r3916_rf, test_stale_interrupts_collected_by_the_driver_are_not_taken)
{
	static const uint8_t tx[] = {0x31, 0x42};
	static const uint8_t answer[] = {0xA1, 0xB2, 0xC3};

	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		struct st25r3916_nfca_frame f = data_frame(tx, sizeof(tx), 0);
		const struct st25r3916_emul_answer a = {
			.delay_fc = 40000,
			.data = answer,
			.len = sizeof(answer),
		};
		uint32_t seen = 0;

		reader(chip);
		/*
		 * The interrupt service reads all four registers and keeps what
		 * it was not asked for (st25r3916_irq.h): after this wait it holds
		 * I_txe, I_rxs, I_rxe and I_nre from before the frame.
		 */
		st25r3916_emul_irq_raise(chip->emul, ST25R3916_IRQ_TXE | IRQ_RXS |
							     ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE |
							     ST25R3916_IRQ_PAR);
		zassert_ok(st25r3916_irq_wait(chip->dev, ST25R3916_IRQ_PAR, K_MSEC(100), &seen));

		f.no_response_fc = 2 * a.delay_fc;
		script_answer(chip, &a);
		zassert_ok(st25r3916_nfca_transceive(chip->dev, &f), "%s", chip->name);
		expect_answer(chip, &f, answer, sizeof(answer), 0);
	}
}

/* Power management. */

TEST_BUS(st25r3916_rf, test_suspend_with_the_field_on_and_resume)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		reader(chip);
		zassert_ok(frame_with_answer(chip, ST25R3916_NFCA_TX_REQA, 0), "%s", chip->name);

		/* SUSPEND writes Operation control to 0: Power-down, field off. */
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_SUSPEND), "%s",
			   chip->name);
		test_expect_power_down(chip);
		zassert_false(st25r3916_emul_rf_busy(chip->emul), "%s", chip->name);

		/* "Call it after every resume and before the first frame." */
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);
		test_expect_enabled_irqs(chip, RF_IRQS);
		zassert_ok(st25r3916_field_on(chip->dev), "%s", chip->name);
		zassert_ok(frame_with_answer(chip, ST25R3916_NFCA_TX_DATA,
					     ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC),
			   "%s", chip->name);
	}
}

#if defined(CONFIG_PM_DEVICE) && !defined(CONFIG_PM_DEVICE_RUNTIME)

TEST_BUS(st25r3916_rf, test_framework_suspend_and_resume_around_frames)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		/* The device is ACTIVE in the framework; the reset powered the chip up again. */
		reader(chip);
		zassert_ok(frame_with_answer(chip, ST25R3916_NFCA_TX_WUPA, 0), "%s", chip->name);

		zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_SUSPEND), "%s",
			   chip->name);
		test_expect_power_down(chip);

		zassert_ok(pm_device_action_run(chip->dev, PM_DEVICE_ACTION_RESUME), "%s",
			   chip->name);
		zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);
		zassert_ok(st25r3916_field_on(chip->dev), "%s", chip->name);
		zassert_ok(frame_with_answer(chip, ST25R3916_NFCA_TX_WUPA, 0), "%s", chip->name);
	}
}

#endif

#if defined(CONFIG_PM_DEVICE_RUNTIME)

TEST_BUS(st25r3916_rf, test_runtime_references_around_frames)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];

		/* SUSPENDED in the framework; the reset powered the chip up again. */
		st25r3916_emul_set_osc_delay(chip->emul, K_NO_WAIT);
		zassert_ok(st25r3916_pm_action(chip->dev, PM_DEVICE_ACTION_TURN_ON), "%s",
			   chip->name);

		for (int round = 0; round < 2; round++) {
			zassert_ok(pm_device_runtime_get(chip->dev), "%s", chip->name);
			zassert_ok(st25r3916_nfca_setup(chip->dev), "%s", chip->name);
			zassert_ok(st25r3916_field_on(chip->dev), "%s", chip->name);
			zassert_ok(frame_with_answer(chip, ST25R3916_NFCA_TX_DATA,
						     ST25R3916_NFCA_TX_CRC),
				   "%s: round %d", chip->name, round);
			/* The last reference goes with the field on. */
			zassert_ok(pm_device_runtime_put(chip->dev), "%s", chip->name);
			test_expect_power_down(chip);
		}
		zassert_equal(pm_device_runtime_usage(chip->dev), 0, "%s", chip->name);
	}
}

#endif

ZTEST_SUITE(st25r3916_rf, NULL, test_setup, test_before, rf_after, NULL);
