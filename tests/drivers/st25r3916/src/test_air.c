/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2.13, 4.2.13, 4.4.4, Tables 27, 36,
 *          62, 64, 67, 68 (B 28, 37); NFC Forum Digital Protocol 2.3 (2021-08-03) 6.3, 6.4;
 *          NFC Forum Activity 2.3 (2023-02-03) Req 4.1.1.5
 */

/*
 * The emulator's listener hook on its own, driven with raw SPI frames and no
 * driver: what a listener receives, how answers are superposed and what the
 * chip then reports, and the air log. Where the datasheets are silent the
 * expectations follow the Assumptions block of st25r3916_emul.c, which is
 * quoted in each test.
 */

#include <string.h>

#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <nfc_stack/compat.h>

#include "nfca_card.h"
#include "nfca_card_emul.h"
#include "test_common.h"

#define CHIP_SPI_OP (SPI_OP_MODE_CONTROLLER | SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_MODE_CPHA)

static const struct spi_dt_spec spi_a = SPI_DT_SPEC_GET(DT_NODELABEL(st25r3916), CHIP_SPI_OP);
static const struct spi_dt_spec spi_b = SPI_DT_SPEC_GET(DT_NODELABEL(st25r3916b), CHIP_SPI_OP);

#define WR(addr) (ST25R3916_SPI_REG_WRITE | ((addr) & ST25R3916_SPI_ADDR_MASK))

/* Interrupt word bits. DS12484 Tables 62-64. */
#define I_RXS ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXS)
#define I_RXE ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_RXE)
#define I_COL ST25R3916_IRQ_MAIN(ST25R3916_BIT_I_COL)
#define I_NRE ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_NRE)
#define I_CRC ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_CRC)
#define I_PAR ST25R3916_IRQ_ERROR_WUP(ST25R3916_BIT_I_PAR)

/* FDT_A,LISTEN,MIN, n = 9, last bit 1. Digital 2.3 Table 22. Later than both Mask receive times. */
#define FDT_FC  1236
#define NRT     200
#define WAIT_MS 60

/* CRC_A with the Digital 2.3 Req 6.4.1.3 preset, as tests/support computes it. */
#define CRC(...)                                                                                   \
	nfca_card_crc_a((const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

/* A listener that records what it gets and plays a prepared answer. */
struct stub {
	bool field;
	uint32_t field_calls;
	uint32_t frames;
	uint8_t data[ST25R3916_FIFO_SIZE + 2];
	uint16_t bits;
	bool parity;
	bool answers;
	struct st25r3916_emul_listen_frame reply;
};

static struct stub stubs[2];
static uint8_t fifo[64];

static void stub_field(void *ctx, bool on)
{
	struct stub *s = ctx;

	s->field = on;
	s->field_calls++;
}

static bool stub_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
		       struct st25r3916_emul_listen_frame *answer)
{
	struct stub *s = ctx;

	s->frames++;
	s->bits = frame->bits;
	s->parity = frame->parity;
	memcpy(s->data, frame->data, DIV_ROUND_UP(frame->bits, 8));
	if (s->answers) {
		*answer = s->reply;
	}

	return s->answers;
}

static void stub_add(const struct test_chip *chip, struct stub *s)
{
	const struct st25r3916_emul_listener l = {
		.field = stub_field, .frame = stub_frame, .ctx = s};

	zassert_ok(st25r3916_emul_listener_add(chip->emul, &l));
}

static void slot_put(struct st25r3916_emul_listen_frame *r, bool v)
{
	WRITE_BIT(r->sym[r->slots / 8], r->slots % 8, v);
	r->slots++;
}

/*
 * Answer bits @p first to @p end - 1 of @p bytes, a parity bit after the
 * eighth bit of each byte unless @p short_frame. @p bad_parity inverts the
 * parity bit of that byte (-1 for none); @p no_last_parity drops the last one.
 */
static void stub_answer(struct stub *s, const uint8_t *bytes, unsigned int first, unsigned int end,
			bool short_frame, int bad_parity, bool no_last_parity)
{
	struct st25r3916_emul_listen_frame *r = &s->reply;

	memset(r, 0, sizeof(*r));
	r->delay_fc = FDT_FC;
	s->answers = true;
	for (unsigned int i = first; i < end; i++) {
		slot_put(r, (bytes[i / 8] & BIT(i % 8)) != 0);
		if (!short_frame && (i % 8) == 7 && !(no_last_parity && i == end - 1)) {
			bool p = (POPCOUNT(bytes[i / 8]) & 1) == 0;

			slot_put(r, (int)(i / 8) == bad_parity ? !p : p);
		}
	}
}

static void stub_bytes(struct stub *s, const uint8_t *bytes, size_t len)
{
	stub_answer(s, bytes, 0, len * 8, false, -1, false);
}

static const struct spi_dt_spec *spi_of(const struct test_chip *chip)
{
	return chip == &test_chip_a ? &spi_a : &spi_b;
}

static void xfer(const struct test_chip *chip, const uint8_t *tx, size_t len)
{
	const struct spi_buf buf = {.buf = (void *)tx, .len = len};
	const struct spi_buf_set set = {.buffers = &buf, .count = 1};

	zassert_ok(spi_write_dt(spi_of(chip), &set));
}

#define XFER(chip, ...)                                                                            \
	xfer(chip, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}))

static uint32_t status(const struct test_chip *chip)
{
	uint32_t word = 0;

	for (unsigned int i = 0; i < 4; i++) {
		word |= (uint32_t)test_emul_reg(chip, ST25R3916_REG_MAIN_INTERRUPT + i) << (8 * i);
	}

	return word;
}

static bool wait_irq(const struct test_chip *chip, uint32_t irqs)
{
	int64_t end = k_uptime_get() + WAIT_MS + 2 * test_tick_ms();

	while ((status(chip) & irqs) == 0) {
		if (k_uptime_get() > end) {
			return false;
		}
		k_sleep(K_TICKS(1));
	}

	return true;
}

static void ready(const struct test_chip *chip)
{
	test_enable_oscillator(chip);
	XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL),
	     ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN | ST25R3916_BIT_TX_EN);
	XFER(chip, WR(ST25R3916_REG_NO_RESPONSE_TIMER_1), 0, NRT, 0x00);
}

/* ISO14443A settings and Auxiliary definition. DS12484 Tables 27 and 36. */
static void frame_bits(const struct test_chip *chip, uint8_t iso, uint8_t aux)
{
	/* Only Operation control may be written during a transmission. DS12484 4.2.13. */
	XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	XFER(chip, WR(ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS), iso);
	XFER(chip, WR(ST25R3916_REG_AUXILIARY_DEFINITION), aux);
}

static void send(const struct test_chip *chip, uint8_t cmd, const uint8_t *bytes, size_t len,
		 uint8_t nbtx)
{
	static uint8_t frame[1 + 32];
	size_t whole = nbtx != 0 ? len - 1 : len;

	XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	XFER(chip, ST25R3916_CMD_CLEAR_FIFO);
	XFER(chip, WR(ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1), (whole >> 5) & 0xFF,
	     FIELD_PREP(ST25R3916_FIELD_NTX, whole & 0x1F) |
		     FIELD_PREP(ST25R3916_FIELD_NBTX, nbtx));
	frame[0] = ST25R3916_SPI_FIFO_LOAD;
	memcpy(&frame[1], bytes, len);
	xfer(chip, frame, 1 + len);
	XFER(chip, cmd);
}

#define SEND(chip, cmd, nbtx, ...)                                                                 \
	send(chip, cmd, (const uint8_t[]){__VA_ARGS__}, sizeof((const uint8_t[]){__VA_ARGS__}),    \
	     nbtx)

static void send_short(const struct test_chip *chip, uint8_t cmd)
{
	XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	XFER(chip, cmd);
}

static size_t fifo_count(const struct test_chip *chip)
{
	return st25r3916_emul_fifo_peek(chip->emul, fifo, sizeof(fifo));
}

static uint8_t fifo_lb(const struct test_chip *chip)
{
	return FIELD_GET(ST25R3916_FIELD_FIFO_LB, test_emul_reg(chip, ST25R3916_REG_FIFO_STATUS_2));
}

static bool np_lb(const struct test_chip *chip)
{
	return (test_emul_reg(chip, ST25R3916_REG_FIFO_STATUS_2) & ST25R3916_BIT_NP_LB) != 0;
}

static uint8_t col_display(const struct test_chip *chip)
{
	return test_emul_reg(chip, ST25R3916_REG_COLLISION_DISPLAY);
}

static void last_air(const struct test_chip *chip, struct st25r3916_emul_air_event *ev)
{
	uint32_t n = st25r3916_emul_air_count(chip->emul);

	zassert_true(n > 0);
	zassert_ok(st25r3916_emul_air_get(chip->emul, n - 1, ev));
}

static void air_before(void *f)
{
	memset(stubs, 0, sizeof(stubs));
	test_before(f);
}

ZTEST_SUITE(st25r3916_air, NULL, test_setup, air_before, test_after, NULL);

/* Registration rules of st25r3916_emul_listener_add(). */
TEST_BUS(st25r3916_air, test_listener_limits)
{
	const struct st25r3916_emul_listener none = {.ctx = &stubs[0]};
	const struct st25r3916_emul_listener l = {
		.field = stub_field, .frame = stub_frame, .ctx = &stubs[0]};

	zassert_equal(st25r3916_emul_listener_add(test_chip_b.emul, &none), -EINVAL);
	for (int i = 0; i < ST25R3916_EMUL_LISTENERS_MAX; i++) {
		zassert_ok(st25r3916_emul_listener_add(test_chip_b.emul, &l));
	}
	zassert_equal(st25r3916_emul_listener_add(test_chip_b.emul, &l), -ENOMEM);
	zassert_equal(stubs[0].field_calls, ST25R3916_EMUL_LISTENERS_MAX,
		      "each is told the field at once");
	zassert_false(stubs[0].field);
	st25r3916_emul_listeners_clear(test_chip_b.emul);
	zassert_ok(st25r3916_emul_listener_add(test_chip_b.emul, &l));
}

/* The field is en and tx_en (DS12484 4.2.13, Table 21); every change is told and logged. */
TEST_BUS(st25r3916_air, test_field_events)
{
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_emul_air_event ev[4];

	stub_add(chip, &stubs[0]);
	test_enable_oscillator(chip);
	zassert_false(st25r3916_emul_field_is_on(chip->emul));
	XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN | ST25R3916_BIT_TX_EN);
	zassert_true(stubs[0].field);
	zassert_true(st25r3916_emul_field_is_on(chip->emul));
	XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN);
	zassert_false(stubs[0].field);
	k_sleep(K_MSEC(2));
	XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN | ST25R3916_BIT_TX_EN);
	zassert_true(stubs[0].field);
	/* Power-down with tx_en still set: no field. */
	zassert_ok(st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_OPERATION_CONTROL,
					  ST25R3916_BIT_TX_EN));
	zassert_false(stubs[0].field);
	zassert_equal(stubs[0].field_calls, 5);

	zassert_equal(st25r3916_emul_air_count(chip->emul), 4);
	for (int i = 0; i < 4; i++) {
		zassert_ok(st25r3916_emul_air_get(chip->emul, i, &ev[i]));
		zassert_equal(ev[i].kind, (i % 2) == 0 ? ST25R3916_EMUL_AIR_FIELD_ON
						       : ST25R3916_EMUL_AIR_FIELD_OFF);
	}
	zassert_true(ev[2].start_us - ev[1].start_us >= 2000, "times in microseconds");
	zassert_equal(st25r3916_emul_air_get(chip->emul, 4, &ev[0]), -ENOENT);
	st25r3916_emul_air_clear(chip->emul);
	zassert_equal(st25r3916_emul_air_count(chip->emul), 0);
}

/* What a listener receives for each transmit command (Digital 2.3 Tables 7, 8; Req 6.4.1.3). */
TEST_BUS(st25r3916_air, test_poll_frames)
{
	for (size_t i = 0; i < ARRAY_SIZE(test_chips); i++) {
		const struct test_chip *chip = test_chips[i];
		uint16_t crc = CRC(0x30, 0x04);

		memset(stubs, 0, sizeof(stubs));
		stub_add(chip, &stubs[0]);
		ready(chip);
		zassert_true(stubs[0].field);

		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_equal(stubs[0].bits, 7);
		zassert_equal(stubs[0].data[0], 0x26);
		send_short(chip, ST25R3916_CMD_TRANSMIT_WUPA);
		zassert_equal(stubs[0].data[0], 0x52);

		SEND(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 0x30, 0x04);
		zassert_equal(stubs[0].bits, 32);
		zassert_mem_equal(stubs[0].data, ((uint8_t[]){0x30, 0x04, crc & 0xFF, crc >> 8}),
				  4);
		zassert_true(stubs[0].parity);

		frame_bits(chip, ST25R3916_BIT_ANTCL, ST25R3916_BIT_NO_CRC_RX);
		SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
		zassert_equal(stubs[0].bits, 16);
		SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 5, 0x93, 0x25, 0x12);
		zassert_equal(stubs[0].bits, 21);
		zassert_equal(stubs[0].data[2] & 0x1F, 0x12);

		frame_bits(chip, ST25R3916_BIT_NO_TX_PAR, ST25R3916_BIT_NO_CRC_RX);
		SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x55);
		zassert_false(stubs[0].parity);
		zassert_equal(stubs[0].frames, 6);
	}
}

/* A queued scripted answer takes the frame; the listener does not see it. */
TEST_BUS(st25r3916_air, test_queue_precedence)
{
	const struct test_chip *chip = &test_chip_b;
	static const uint8_t scripted[] = {0xAB, 0xCD};
	const struct st25r3916_emul_answer a = {
		.delay_fc = FDT_FC, .data = scripted, .len = sizeof(scripted)};

	stub_add(chip, &stubs[0]);
	stub_bytes(&stubs[0], (const uint8_t[]){0x44, 0x00}, 2);
	ready(chip);
	zassert_ok(st25r3916_emul_answer_push(chip->emul, &a));
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(stubs[0].frames, 0);
	zassert_equal(fifo_count(chip), 2);
	zassert_mem_equal(fifo, scripted, 2);
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(stubs[0].frames, 1);
	zassert_equal(fifo_count(chip), 2);
	zassert_mem_equal(fifo, ((uint8_t[]){0x44, 0x00}), 2);
}

/* One clean answer, and two equal ones: bytes in the FIFO, no error. DS12484 4.2.13. */
TEST_BUS(st25r3916_air, test_clean_answer)
{
	for (size_t n = 1; n <= 2; n++) {
		const struct test_chip *chip = test_chips[n - 1];
		struct st25r3916_emul_air_event ev;

		for (size_t k = 0; k < n; k++) {
			stub_add(chip, &stubs[k]);
			stub_bytes(&stubs[k], (const uint8_t[]){0x44, 0x00}, 2);
		}
		ready(chip);
		send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
		zassert_true(wait_irq(chip, I_RXE));
		zassert_equal(status(chip) & (I_COL | I_PAR | I_CRC | I_NRE), 0, "%08x",
			      status(chip));
		zassert_equal(fifo_count(chip), 2);
		zassert_mem_equal(fifo, ((uint8_t[]){0x44, 0x00}), 2);
		zassert_equal(fifo_lb(chip), 0);
		zassert_false(np_lb(chip));

		last_air(chip, &ev);
		zassert_equal(ev.kind, ST25R3916_EMUL_AIR_FRAME);
		zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX);
		zassert_equal(ev.answered, BIT_MASK(n));
		zassert_equal(ev.nrt_fc, NRT * 64);
		/* 7 bits sent, the delay, 18 bit periods back; 128/fc each. */
		zassert_true(ev.end_us - ev.start_us >= (7 * 128 + FDT_FC + 18 * 128) / 14,
			     "%lld us", ev.end_us - ev.start_us);
	}
}

/*
 * Two answers that differ, outside an anticollision frame: I_col, every bit
 * in the FIFO with the collided one as 1, the Collision display register left
 * alone (Table 68), no parity error (Assumptions: listeners).
 */
TEST_BUS(st25r3916_air, test_collision_standard_frame)
{
	const struct test_chip *chip = &test_chip_b;

	stub_add(chip, &stubs[0]);
	stub_add(chip, &stubs[1]);
	stub_bytes(&stubs[0], (const uint8_t[]){0x44, 0x00}, 2);
	stub_bytes(&stubs[1], (const uint8_t[]){0x04, 0x00}, 2);
	ready(chip);
	zassert_ok(st25r3916_emul_reg_set(chip->emul, ST25R3916_REG_COLLISION_DISPLAY, 0x5A));
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & (I_COL | I_PAR), I_COL);
	zassert_equal(col_display(chip), 0x5A);
	zassert_equal(fifo_count(chip), 2);
	zassert_mem_equal(fifo, ((uint8_t[]){0x44, 0x00}), 2);
}

/*
 * In an anticollision frame: c_byte and c_bit count the data bits before the
 * collision from the first bit sent, the 16 bits of 93h 20h included (chip
 * header assumption on collision_bytes).
 */
TEST_BUS(st25r3916_air, test_collision_position)
{
	static const uint8_t a[] = {0x12, 0x34, 0x56, 0x78, 0x12 ^ 0x34 ^ 0x56 ^ 0x78};
	static const uint8_t cases[] = {0, 13, 31, 33};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		const struct test_chip *chip = test_chips[i % 2];
		unsigned int k = cases[i];
		uint8_t b[5];
		uint8_t merged[5];

		memcpy(b, a, sizeof(b));
		b[k / 8] ^= BIT(k % 8);
		for (int j = 0; j < 5; j++) {
			merged[j] = a[j] | b[j];
		}
		st25r3916_emul_reset(chip->emul);
		memset(stubs, 0, sizeof(stubs));
		stub_add(chip, &stubs[0]);
		stub_add(chip, &stubs[1]);
		stub_bytes(&stubs[0], a, 5);
		stub_bytes(&stubs[1], b, 5);
		ready(chip);
		frame_bits(chip, ST25R3916_BIT_ANTCL, ST25R3916_BIT_NO_CRC_RX);
		SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
		zassert_true(wait_irq(chip, I_RXE));
		zassert_equal(status(chip) & (I_COL | I_PAR | I_CRC), I_COL, "bit %u", k);
		zassert_equal(col_display(chip),
			      FIELD_PREP(ST25R3916_FIELD_C_BYTE, (16 + k) / 8) |
				      FIELD_PREP(ST25R3916_FIELD_C_BIT, (16 + k) % 8),
			      "bit %u: display %02x", k, col_display(chip));
		zassert_equal(fifo_count(chip), 5);
		zassert_mem_equal(fifo, merged, 5);
	}
}

/*
 * A split SDD frame (93h 25h and 5 bits): the answer's 3 bits of that byte at
 * positions 5 to 7 of the first FIFO byte, the complement of the bits sent
 * below them, the parity bit after them not checked (Assumptions; chip header
 * on ST25R3916_NFCA_ANTICOLLISION); then whole bytes. Digital 2.3 6.3.4.
 */
TEST_BUS(st25r3916_air, test_split_byte)
{
	static const uint8_t cln[] = {0xB2, 0x34, 0x56, 0x78, 0xB2 ^ 0x34 ^ 0x56 ^ 0x78};
	const struct test_chip *chip = &test_chip_a;

	stub_add(chip, &stubs[0]);
	/* The parity bit of the split byte wrong: not checked. */
	stub_answer(&stubs[0], cln, 5, 40, false, 0, false);
	ready(chip);
	frame_bits(chip, ST25R3916_BIT_ANTCL, ST25R3916_BIT_NO_CRC_RX);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 5, 0x93, 0x25, 0xB2 & 0x1F);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & (I_COL | I_PAR), 0, "%08x", status(chip));
	zassert_equal(fifo_count(chip), 5);
	zassert_equal(fifo_lb(chip), 0);
	zassert_equal(fifo[0], (0xB2 & 0xE0) | (~0xB2 & 0x1F));
	zassert_mem_equal(&fifo[1], &cln[1], 4);

	/* A wrong parity bit later is a parity error. */
	stub_answer(&stubs[0], cln, 5, 40, false, 2, false);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 5, 0x93, 0x25, 0xB2 & 0x1F);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & (I_COL | I_PAR), I_PAR);

	/* A collision inside the split byte, at CLn bit 6: 21 + 1 bits before it. */
	stub_add(chip, &stubs[1]);
	stub_answer(&stubs[0], cln, 5, 40, false, -1, false);
	{
		uint8_t other[5];

		memcpy(other, cln, 5);
		other[0] ^= BIT(6);
		stub_answer(&stubs[1], other, 5, 40, false, -1, false);
	}
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 5, 0x93, 0x25, 0xB2 & 0x1F);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, I_COL);
	zassert_equal(col_display(chip),
		      FIELD_PREP(ST25R3916_FIELD_C_BYTE, 2) | FIELD_PREP(ST25R3916_FIELD_C_BIT, 6));
}

/* The first collided bit period a parity bit: c_pb (Table 68). */
TEST_BUS(st25r3916_air, test_collision_in_parity)
{
	static const uint8_t cln[] = {0x12, 0x34, 0x56, 0x78, 0x08};
	const struct test_chip *chip = &test_chip_b;

	stub_add(chip, &stubs[0]);
	stub_add(chip, &stubs[1]);
	stub_answer(&stubs[0], cln, 0, 40, false, -1, false);
	stub_answer(&stubs[1], cln, 0, 40, false, 1, false);
	ready(chip);
	frame_bits(chip, ST25R3916_BIT_ANTCL, ST25R3916_BIT_NO_CRC_RX);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, I_COL);
	zassert_equal(col_display(chip), FIELD_PREP(ST25R3916_FIELD_C_BYTE, 4) |
						 FIELD_PREP(ST25R3916_FIELD_C_BIT, 0) |
						 ST25R3916_BIT_C_PB);
}

/* A wrong parity bit: I_par, and none with no_rx_par (DS12484 Table 27). */
TEST_BUS(st25r3916_air, test_parity_error)
{
	const struct test_chip *chip = &test_chip_a;

	stub_add(chip, &stubs[0]);
	stub_answer(&stubs[0], (const uint8_t[]){0x44, 0x00}, 0, 16, false, 1, false);
	ready(chip);
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & (I_COL | I_PAR), I_PAR);
	zassert_equal(fifo_count(chip), 2);

	frame_bits(chip, ST25R3916_BIT_NO_RX_PAR, ST25R3916_BIT_NO_CRC_RX);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x30, 0x00);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_PAR, 0);
}

/*
 * The CRC check: I_crc for a wrong CRC_A or an answer too short for one, only
 * while the chip checks (DS12484 4.4.4, Table 36); the CRC bytes stay in the
 * FIFO (2.2.13).
 */
TEST_BUS(st25r3916_air, test_crc_check)
{
	const struct test_chip *chip = &test_chip_b;
	uint16_t crc = CRC(0x00);
	uint8_t good[] = {0x00, crc & 0xFF, crc >> 8};
	uint8_t bad[] = {0x00, crc & 0xFF, (crc >> 8) ^ 1};

	stub_add(chip, &stubs[0]);
	ready(chip);
	frame_bits(chip, 0, 0);

	stub_bytes(&stubs[0], good, 3);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 0x93, 0x70, 1, 2, 3, 4, 4);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_CRC, 0);
	zassert_equal(fifo_count(chip), 3);
	zassert_mem_equal(fifo, good, 3);

	stub_bytes(&stubs[0], bad, 3);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 0x93, 0x70, 1, 2, 3, 4, 4);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_CRC, I_CRC);

	stub_bytes(&stubs[0], good, 1);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 0x93, 0x70, 1, 2, 3, 4, 4);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_CRC, I_CRC, "one byte cannot hold a CRC_A");

	frame_bits(chip, 0, ST25R3916_BIT_NO_CRC_RX);
	stub_bytes(&stubs[0], bad, 3);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 0x93, 0x70, 1, 2, 3, 4, 4);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_CRC, 0, "not checked with no_crc_rx");
}

/* A last whole byte without its parity bit: np_lb; a partial last byte: fifo_lb (Table 67). */
TEST_BUS(st25r3916_air, test_last_byte)
{
	const struct test_chip *chip = &test_chip_a;

	stub_add(chip, &stubs[0]);
	ready(chip);
	frame_bits(chip, 0, ST25R3916_BIT_NO_CRC_RX);

	stub_answer(&stubs[0], (const uint8_t[]){0x3C}, 0, 8, false, -1, true);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x30, 0x00);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_true(np_lb(chip));
	zassert_equal(fifo_count(chip), 1);
	zassert_equal(fifo[0], 0x3C);

	stub_answer(&stubs[0], (const uint8_t[]){0x0A}, 0, 4, true, -1, false);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x30, 0x00);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_false(np_lb(chip));
	zassert_equal(fifo_lb(chip), 4);
	zassert_equal(fifo_count(chip), 1);
	zassert_equal(fifo[0] & 0x0F, 0x0A);
}

/* No answer, and an answer after the No-response time: I_nre, logged as such (4.2.7). */
TEST_BUS(st25r3916_air, test_no_answer)
{
	const struct test_chip *chip = &test_chip_b;
	struct st25r3916_emul_air_event ev;

	stub_add(chip, &stubs[0]);
	ready(chip);
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_NRE));
	zassert_equal(status(chip) & I_RXS, 0);
	last_air(chip, &ev);
	zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_equal(ev.answered, 0);

	stub_bytes(&stubs[0], (const uint8_t[]){0x44, 0x00}, 2);
	/*
	 * 1/fc after the No-response time, which starts at the end of EoF; a
	 * listener's delay counts from the last pause, the EoF offset earlier
	 * (Assumptions; REQA's last bit, b7 of 26h, is 0).
	 */
	stubs[0].reply.delay_fc = NRT * 64 + st25r3916_emul_eof_offset_fc(chip->emul, 0) + 1;
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_NRE));
	zassert_equal(status(chip) & (I_RXS | I_RXE), 0);
	last_air(chip, &ev);
	zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_NRE);
	zassert_equal(ev.answered, 1);
}

/* An answer three bit periods later than another is superposed shifted (Assumptions). */
TEST_BUS(st25r3916_air, test_shifted_answer)
{
	const struct test_chip *chip = &test_chip_a;

	stub_add(chip, &stubs[0]);
	stub_add(chip, &stubs[1]);
	stub_bytes(&stubs[0], (const uint8_t[]){0x0F, 0x00}, 2);
	stub_bytes(&stubs[1], (const uint8_t[]){0x0F, 0x00}, 2);
	stubs[1].reply.delay_fc = FDT_FC + 3 * 128 + 50;
	ready(chip);
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, I_COL);
	/* 18 + 3 bit periods: two bytes with parity and three data bits more. */
	zassert_equal(fifo_count(chip), 3);
	zassert_equal(fifo_lb(chip), 3);
}

/* A frame that a stop ends before its answer or I_nre is logged as ended. */
TEST_BUS(st25r3916_air, test_air_log_ended)
{
	const struct test_chip *chip = &test_chip_b;
	struct st25r3916_emul_air_event ev;

	ready(chip);
	XFER(chip, WR(ST25R3916_REG_NO_RESPONSE_TIMER_1), 0, 0, 0x00);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x01, 0x02, 0x03);
	k_sleep(K_MSEC(5));
	last_air(chip, &ev);
	zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_OPEN);
	zassert_equal(ev.len, 3);
	zassert_mem_equal(ev.bytes, ((uint8_t[]){1, 2, 3}), 3);
	zassert_false(ev.tx_crc);
	XFER(chip, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	last_air(chip, &ev);
	zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_ENDED);
	zassert_true(ev.end_us >= ev.start_us + 4000);
}

/* Reset drops the listeners and empties the air log. */
TEST_BUS(st25r3916_air, test_reset_clears)
{
	const struct test_chip *chip = &test_chip_a;

	stub_add(chip, &stubs[0]);
	ready(chip);
	zassert_true(st25r3916_emul_air_count(chip->emul) > 0);
	st25r3916_emul_reset(chip->emul);
	zassert_equal(st25r3916_emul_air_count(chip->emul), 0);
	ready(chip);
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_equal(stubs[0].frames, 0);
}

/*
 * Two card models through the hook: SENS_RES superposes clean, SDD_REQ shows
 * their first differing NFCID1 bit, the prefix with that bit 1 leaves one
 * card, its SEL_REQ selects it; the field off powers both off (Activity 2.3
 * Req 4.1.1.5).
 */
TEST_BUS(st25r3916_air, test_two_cards)
{
	static const struct nfca_card_config c0 = {
		.nfcid1 = {0x12, 0x30, 0x56, 0x78}, .nfcid1_len = 4, .sens_res = {0x04, 0x00}};
	/* Differs from c0 first at CLn bit 10 (byte 1 bit 2), where it has 1. */
	static const struct nfca_card_config c1 = {
		.nfcid1 = {0x12, 0x34, 0x00, 0x00}, .nfcid1_len = 4, .sens_res = {0x04, 0x00}};
	static struct nfca_card cards[2];
	const struct test_chip *chip = &test_chip_b;
	uint8_t bcc1 = 0x12 ^ 0x34 ^ 0x00 ^ 0x00;

	nfca_card_init(&cards[0], &c0);
	nfca_card_init(&cards[1], &c1);
	zassert_ok(nfca_card_emul_attach(chip->emul, &cards[0]));
	zassert_ok(nfca_card_emul_attach(chip->emul, &cards[1]));
	ready(chip);
	zassert_equal(nfca_card_state(&cards[0]), NFCA_CARD_IDLE);

	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, 0);
	zassert_equal(fifo_count(chip), 2);
	zassert_mem_equal(fifo, ((uint8_t[]){0x04, 0x00}), 2);

	frame_bits(chip, ST25R3916_BIT_ANTCL, ST25R3916_BIT_NO_CRC_RX);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, I_COL);
	zassert_equal(col_display(chip),
		      FIELD_PREP(ST25R3916_FIELD_C_BYTE, 3) | FIELD_PREP(ST25R3916_FIELD_C_BIT, 2));

	/* 11 bits: 12h, then 34h's low three bits with bit 2 set. */
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 3, 0x93, 0x33, 0x12, 0x04);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & (I_COL | I_PAR), 0, "%08x", status(chip));
	zassert_equal(fifo_count(chip), 4);
	zassert_equal(fifo[0] & 0xF8, 0x34 & 0xF8);
	zassert_mem_equal(&fifo[1], ((uint8_t[]){0x00, 0x00, bcc1}), 3);

	frame_bits(chip, 0, 0);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 0x93, 0x70, 0x12, 0x34, 0x00, 0x00, bcc1);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & (I_COL | I_CRC | I_PAR), 0);
	zassert_equal(fifo_count(chip), 3, "SEL_RES and its CRC_A");
	zassert_equal(nfca_card_state(&cards[1]), NFCA_CARD_ACTIVE);
	zassert_equal(nfca_card_state(&cards[0]), NFCA_CARD_IDLE);

	XFER(chip, WR(ST25R3916_REG_OPERATION_CONTROL), ST25R3916_BIT_EN);
	zassert_equal(nfca_card_state(&cards[0]), NFCA_CARD_OFF);
	zassert_equal(nfca_card_state(&cards[1]), NFCA_CARD_OFF);
}

/*
 * The mix script (st25r3916_emul_mix_set(); Assumptions, "Capture"): the same
 * two cards, the second made the stronger. A SENS_RES both send alike is not
 * contested and takes no step. Then, for SDD_REQ 93 20, one step each:
 * capture (the stronger CL1 and BCC, no collision); a late report in the BCC
 * (frame byte 6 bit 0, the stronger's four CLn bytes and nothing after, as
 * seen on the bench); a late report in the parity bit after frame byte 4
 * (c_pb, the three bytes before it); capture with frame bit 20 damaged;
 * capture with frame bit 25 damaged, past the parity bit of frame byte 2, so
 * bit 1 of frame byte 3; and, the script used up, every collision shown
 * again. A step of an unknown kind is refused.
 */
TEST_BUS(st25r3916_air, test_mix_script)
{
	static const struct nfca_card_config c0 = {
		.nfcid1 = {0x12, 0x30, 0x56, 0x78}, .nfcid1_len = 4, .sens_res = {0x04, 0x00}};
	static const struct nfca_card_config c1 = {
		.nfcid1 = {0x12, 0x34, 0x00, 0x00}, .nfcid1_len = 4, .sens_res = {0x04, 0x00}};
	static const struct st25r3916_emul_mix steps[] = {
		{.kind = ST25R3916_EMUL_MIX_CAPTURE},
		{.kind = ST25R3916_EMUL_MIX_LATE, .at = 48},
		{.kind = ST25R3916_EMUL_MIX_LATE_PARITY, .at = 40},
		{.kind = ST25R3916_EMUL_MIX_CAPTURE, .flip = 20},
		{.kind = ST25R3916_EMUL_MIX_CAPTURE, .flip = 25},
	};
	static const struct st25r3916_emul_mix bad = {.kind = ST25R3916_EMUL_MIX_LATE_PARITY + 1};
	static struct nfca_card cards[2];
	const struct test_chip *chip = &test_chip_b;
	uint8_t bcc1 = 0x12 ^ 0x34 ^ 0x00 ^ 0x00;

	nfca_card_init(&cards[0], &c0);
	nfca_card_init(&cards[1], &c1);
	zassert_ok(nfca_card_emul_attach(chip->emul, &cards[0]));
	zassert_ok(nfca_card_emul_attach(chip->emul, &cards[1]));
	zassert_ok(nfca_card_emul_strength(chip->emul, &cards[1], 1));
	zassert_equal(st25r3916_emul_listener_strength(chip->emul, &stubs[0], 1), -ENOENT);
	zassert_equal(st25r3916_emul_mix_set(chip->emul, NULL, 1, false), -EINVAL);
	zassert_equal(
		st25r3916_emul_mix_set(chip->emul, steps, ST25R3916_EMUL_MIX_SCRIPT_MAX + 1, false),
		-EINVAL);
	zassert_equal(st25r3916_emul_mix_set(chip->emul, &bad, 1, false), -EINVAL);
	zassert_ok(st25r3916_emul_mix_set(chip->emul, steps, ARRAY_SIZE(steps), false));
	ready(chip);

	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(st25r3916_emul_mix_contested(chip->emul), 0, "a clean SENS_RES took a step");

	frame_bits(chip, ST25R3916_BIT_ANTCL, ST25R3916_BIT_NO_CRC_RX);
	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, 0, "capture: a collision");
	zassert_equal(fifo_count(chip), 5);
	zassert_mem_equal(fifo, ((uint8_t[]){0x12, 0x34, 0x00, 0x00, bcc1}), 5);

	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, I_COL, "late: no collision");
	zassert_equal(col_display(chip),
		      FIELD_PREP(ST25R3916_FIELD_C_BYTE, 6) | FIELD_PREP(ST25R3916_FIELD_C_BIT, 0));
	zassert_equal(fifo_count(chip), 4);
	zassert_equal(fifo_lb(chip), 0);
	zassert_mem_equal(fifo, ((uint8_t[]){0x12, 0x34, 0x00, 0x00}), 4);

	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, I_COL);
	zassert_equal(col_display(chip), FIELD_PREP(ST25R3916_FIELD_C_BYTE, 5) |
						 FIELD_PREP(ST25R3916_FIELD_C_BIT, 0) |
						 ST25R3916_BIT_C_PB);
	zassert_equal(fifo_count(chip), 3);

	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, 0);
	zassert_equal(fifo_count(chip), 5);
	zassert_mem_equal(fifo, ((uint8_t[]){0x12 ^ 0x10, 0x34, 0x00, 0x00, bcc1}), 5);

	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, 0);
	zassert_equal(fifo_count(chip), 5);
	zassert_mem_equal(fifo, ((uint8_t[]){0x12, 0x34 ^ 0x02, 0x00, 0x00, bcc1}), 5);

	SEND(chip, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC, 0, 0x93, 0x20);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, I_COL);
	zassert_equal(col_display(chip),
		      FIELD_PREP(ST25R3916_FIELD_C_BYTE, 3) | FIELD_PREP(ST25R3916_FIELD_C_BIT, 2));
	zassert_equal(st25r3916_emul_mix_contested(chip->emul), 6);

	/* listeners_clear() drops the script and its count. */
	st25r3916_emul_listeners_clear(chip->emul);
	zassert_equal(st25r3916_emul_mix_contested(chip->emul), 0);
}

/*
 * An answer that starts while the Mask receive timer runs is lost whole; one
 * that starts after it is received alone (DS12484 Table 48; Assumptions).
 */
TEST_BUS(st25r3916_air, test_masked_answer)
{
	const struct test_chip *chip = &test_chip_a;
	struct st25r3916_emul_air_event ev;

	stub_add(chip, &stubs[0]);
	stub_add(chip, &stubs[1]);
	stub_bytes(&stubs[0], (const uint8_t[]){0x0F, 0x00}, 2);
	stub_bytes(&stubs[1], (const uint8_t[]){0x44, 0x00}, 2);
	/* The ST25R3916's Mask receive timer at reset: 08h x 64 fc = 512 fc (Table 48). */
	stubs[0].reply.delay_fc = 300;
	ready(chip);
	send_short(chip, ST25R3916_CMD_TRANSMIT_REQA);
	zassert_true(wait_irq(chip, I_RXE));
	zassert_equal(status(chip) & I_COL, 0, "the masked answer was superposed");
	zassert_equal(fifo_count(chip), 2);
	zassert_mem_equal(fifo, ((uint8_t[]){0x44, 0x00}), 2);
	last_air(chip, &ev);
	zassert_equal(ev.answered, BIT(1), "the masked answer was not dropped");
}
