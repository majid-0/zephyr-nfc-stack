/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2.7 (B 4.2.6), 4.2.13, 4.3.1, 4.4, 4.5,
 *          Tables 38 and 72; DS12484 Table 27 and DS13541 Table 28 (no_tx_par, no_rx_par),
 *          Tables 67, 68 and 71; NFC Forum Digital Protocol 2.3 sections 3.1 (bit duration),
 *          6.3.2 and 6.3.3 (Short and Standard Frame)
 */

/*
 * The RF side of the ST25R3916 and ST25R3916B as an NFC-A reader at
 * 106 kbit/s: the field, and one frame out and one frame back.
 *
 * Section numbers below are the same in both datasheets unless a DS13541
 * number is given as well. Table numbers are DS12484 first, then DS13541.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* Every flag a frame may carry. */
#define NFCA_FLAGS_ALL                                                                             \
	(ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC | ST25R3916_NFCA_ANTICOLLISION |            \
	 ST25R3916_NFCA_RX_SHORT | ST25R3916_NFCA_CALLER_PARITY)

/*
 * Caller parity: a byte and its parity bit are 9 bits of the stream the FIFO
 * holds with no_tx_par and no_rx_par (DS12484 Table 27; DS13541 Table 28;
 * NFC Forum Digital 2.3 section 6.3.3). The FIFO holds 4096 bits (4.3.1).
 */
#define PAR_BYTE_BITS   9U
#define PAR_STREAM_BITS (ST25R3916_FIFO_SIZE * 8U)

BUILD_ASSERT((ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES * PAR_BYTE_BITS) <= PAR_STREAM_BITS);
BUILD_ASSERT((ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES + 1U) * PAR_BYTE_BITS > PAR_STREAM_BITS);

/* Stream bytes moved over the bus at a time: no FIFO-sized buffer on the stack. */
#define PAR_CHUNK 32U

/* CRC bytes at the end of an answer checked with ST25R3916_NFCA_RX_CRC (the public header). */
#define NFCA_CRC_LEN 2U

/* Highest valid-bit count of a partial last byte (the public header, tx_last_bits). */
#define NFCA_LAST_BITS_MAX 7U

/* The No-response timer holds 16 bits, nrt15 to nrt0. DS12484 and DS13541 Tables 49 and 50. */
#define NRT_COUNT_MAX ((uint32_t)UINT16_MAX)

/* The public limit on a no-response time is that count in the 4096/fc step. */
BUILD_ASSERT(ST25R3916_NFCA_NO_RESPONSE_FC_MAX == NRT_COUNT_MAX * ST25R3916_NRT_STEP_LONG_FC);

/*
 * The chip's own delay in detecting the start of an answer, added to the wait
 * a frame gives before the No-response timer is loaded.
 *
 * The two sides count different things. The wait a frame gives,
 * no_response_fc, runs from the end of the transmission (where both timers
 * start, section 4.2.7, B 4.2.6) to the first edge of the answer, as the
 * caller's standard counts it. The chip's timer runs from the end of the
 * transmission to the start of reception the chip detects: it stops there,
 * and if it runs out first it raises I_nre and switches the receiver off
 * (section 4.2.7, B 4.2.6; nrt_emv = 0, Table 51). With rx_start_emv at its
 * reset value 0, which this layer leaves alone, a reception starts only once
 * the first four bits of the frame are free of errors (Table 38, ISO-A 106k
 * only). So the chip sees the start four bit durations after the first edge
 * at the earliest, and is given that much more: 4 x 128/fc, the bit duration
 * at fc/128, 106 kbit/s (Digital 2.3 section 3.1; rx_rate, DS12484 Table 26,
 * DS13541 Table 27), the only bit rate this layer sets. The value is the
 * public header's ST25R3916_NFCA_RX_START_DETECT_FC.
 *
 * Seen on the bench, on nrf54lm20dk/nrf54lm20b/cpuapp with an
 * ST25R3916B: without the delay (the timer loaded with 1472/fc) no REQA was
 * answered, 20 of 20, in each of three runs with a Type 2 tag, with
 * rx_start_emv 0 or 1, so SDD_REQ and SEL_REQ (1536/fc) were never sent;
 * with it (1984/fc for REQA and SDD_REQ, 2048/fc for SEL_REQ) 20 of 20 of
 * each were received. The run does not tell four bits from five; 512/fc was
 * enough there.
 */
#define NRT_RX_START_DETECT_FC ST25R3916_NFCA_RX_START_DETECT_FC

/* The longest wait plus the delay still fits the 32 bits it is computed in. */
BUILD_ASSERT(NRT_RX_START_DETECT_FC <= (UINT32_MAX - ST25R3916_NFCA_NO_RESPONSE_FC_MAX));

/*
 * Carrier periods per step of the Mask receive timer with mrt_step = 0 (the
 * step in the public header), and the counts of its documented range, 256/fc
 * to 16320/fc. DS12484 and DS13541 Tables 48 and 51.
 */
#define MRT_STEP_FC   ST25R3916_NFCA_MASK_RX_STEP_FC
#define MRT_COUNT_MIN 4U
#define MRT_COUNT_MAX 255U

/* The public limits on a mask receive time are that range. */
BUILD_ASSERT(ST25R3916_NFCA_MASK_RX_FC_MIN == MRT_COUNT_MIN * MRT_STEP_FC);
BUILD_ASSERT(ST25R3916_NFCA_MASK_RX_FC_MAX == MRT_COUNT_MAX * MRT_STEP_FC);

/*
 * Values the ntx bits in Number of transmitted bytes register 2 can hold;
 * the higher ntx bits go to register 1. DS12484 and DS13541 Tables 70 and 71.
 */
#define NTX_REG2_SPAN ((ST25R3916_FIELD_NTX >> 3) + 1U)

/*
 * Software bounds on the waits for the end of transmission and the end of
 * reception. Both are chosen values, not chip values: a byte is allowed
 * 2048 carrier periods (151 us), well above one byte with its parity bit at
 * fc/128 (DS12484 Table 26; DS13541 Table 27), and every wait gets 10 ms
 * more for SPI traffic and thread scheduling.
 */
#define RF_BYTE_BOUND_FC  2048U
#define RF_WAIT_MARGIN_US 10000U

/*
 * What the chip may say about an answer besides its end. I_err2 is in the
 * set although it does not make an answer bad: it shows that an answer was
 * coming in when the end of reception never arrives.
 */
#define NFCA_RX_REPORTS                                                                            \
	(ST25R3916_IRQ_COL | ST25R3916_IRQ_CRC | ST25R3916_IRQ_PAR | ST25R3916_IRQ_ERR2 |          \
	 ST25R3916_IRQ_ERR1)

/*
 * The interrupts a frame uses, which st25r3916_nfca_setup() enables. The
 * start of reception is not among them: nothing waits for it, and serving it
 * would put an SPI frame in the middle of a short answer.
 */
#define NFCA_IRQS (ST25R3916_IRQ_TXE | ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE | NFCA_RX_REPORTS)

/* Bursts below rely on these registers being neighbours (DS12484 Table 17; DS13541 Table 18). */
BUILD_ASSERT(ST25R3916_REG_BIT_RATE_DEFINITION == ST25R3916_REG_MODE_DEFINITION + 1);
BUILD_ASSERT(ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS == ST25R3916_REG_MODE_DEFINITION + 2);
BUILD_ASSERT(ST25R3916_REG_NO_RESPONSE_TIMER_1 == ST25R3916_REG_MASK_RECEIVE_TIMER + 1);
BUILD_ASSERT(ST25R3916_REG_NO_RESPONSE_TIMER_2 == ST25R3916_REG_NO_RESPONSE_TIMER_1 + 1);
BUILD_ASSERT(ST25R3916_REG_TIMER_AND_EMV_CONTROL == ST25R3916_REG_NO_RESPONSE_TIMER_1 + 2);
BUILD_ASSERT(ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_2 ==
	     ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1 + 1);
BUILD_ASSERT(ST25R3916_REG_FIFO_STATUS_2 == ST25R3916_REG_FIFO_STATUS_1 + 1);

/*
 * The timers of one frame: the No-response timer count and which of its two
 * steps it is in, and the Mask receive timer count in its 64/fc step.
 */
struct nrt_setting {
	uint16_t count;
	bool long_step;
	uint8_t mrt_count;
};

/*
 * Mode definition, Bit rate definition and ISO14443A settings, 03h to 05h:
 * initiator, ISO14443A, OOK, no automatic field-on (DS12484 Tables 22 and 23;
 * DS13541 Tables 23 and 24); fc/128 both ways (DS12484 Tables 25 and 26;
 * DS13541 Tables 26 and 27); parity generated and checked, standard frames,
 * the reset pulse width (DS12484 Table 27; DS13541 Table 28).
 */
static const uint8_t nfca_mode_regs[] = {
	FIELD_PREP(ST25R3916_FIELD_OM, ST25R3916_OM_ISO14443A),
	FIELD_PREP(ST25R3916_FIELD_TX_RATE, ST25R3916_RATE_FC_128) |
		FIELD_PREP(ST25R3916_FIELD_RX_RATE, ST25R3916_RATE_FC_128),
	0U,
};

int st25r3916_nfca_setup(const struct device *dev)
{
	int ret;

	/*
	 * The Mode definition register takes a write only while the
	 * oscillator is stable (DS12484 Table 22 note 1; DS13541 Table 23
	 * note 1). The device is resumed, so the chip is in Ready mode.
	 */
	ret = st25r3916_reg_write_burst(dev, ST25R3916_REG_MODE_DEFINITION, nfca_mode_regs,
					ARRAY_SIZE(nfca_mode_regs));
	if (ret < 0) {
		return ret;
	}

	/*
	 * corr_s8 0, for all standards but 424 kHz sub-carrier stream mode,
	 * which NFC-V sets (DS12484 and DS13541 Table 47); corr_s9 at its
	 * reset value 0.
	 */
	ret = st25r3916_reg_write(dev, ST25R3916_REG_CORRELATOR_CONFIGURATION_2, 0U);
	if (ret < 0) {
		return ret;
	}

	/*
	 * The frame's interrupts replace those of the resume. Older ones are
	 * dropped at the start of each frame, and each frame writes the
	 * Auxiliary definition register for itself.
	 */
	return st25r3916_irq_set_enabled(dev, NFCA_IRQS);
}

/*
 * Operation control, written whole: en keeps Ready mode; rx_en and tx_en
 * switch the receiver and the field. Channel selection, wake-up and the
 * external field detector stay off (DS12484 Table 21; DS13541 Table 22).
 */
static int operation_control_write(const struct device *dev, uint8_t val)
{
	return st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN | val);
}

int st25r3916_field_on(const struct device *dev)
{
	/* Both have to be set before a command goes to a card (4.2.13). */
	return operation_control_write(dev, ST25R3916_BIT_RX_EN | ST25R3916_BIT_TX_EN);
}

int st25r3916_field_off(const struct device *dev)
{
	return operation_control_write(dev, 0U);
}

/*
 * The No-response timer setting for a wait of @p fc carrier periods: the wait
 * plus NRT_RX_START_DETECT_FC, rounded up, in the 64/fc step if the count
 * fits, else in the 4096/fc step (section 4.2.7, B 4.2.6; DS12484 and DS13541
 * Tables 49 to 51). A wait of 0 is refused, as is a wait beyond the timer,
 * before anything is added. A wait so close to the longest that the delay
 * does not fit as well gets the longest count, which still covers the wait.
 */
static int nrt_choose(uint32_t fc, struct nrt_setting *nrt)
{
	uint32_t timer_fc;
	uint32_t count;

	if ((fc == 0U) || (fc > ST25R3916_NFCA_NO_RESPONSE_FC_MAX)) {
		return -EINVAL;
	}

	timer_fc = fc + NRT_RX_START_DETECT_FC;

	count = DIV_ROUND_UP(timer_fc, ST25R3916_NRT_STEP_FC);
	if (count <= NRT_COUNT_MAX) {
		nrt->count = (uint16_t)count;
		nrt->long_step = false;
		return 0;
	}

	count = DIV_ROUND_UP(timer_fc, ST25R3916_NRT_STEP_LONG_FC);
	nrt->count = (uint16_t)MIN(count, NRT_COUNT_MAX);
	nrt->long_step = true;

	return 0;
}

/* Carrier periods the timer runs with @p nrt. */
static uint64_t nrt_fc(const struct nrt_setting *nrt)
{
	return (uint64_t)nrt->count *
	       (nrt->long_step ? ST25R3916_NRT_STEP_LONG_FC : ST25R3916_NRT_STEP_FC);
}

/* Whole bytes at frame->tx: a partial last byte is not one. */
static size_t whole_bytes_of(const struct st25r3916_nfca_frame *frame)
{
	if (frame->tx_len == 0U) {
		return 0U;
	}

	return frame->tx_len - ((frame->tx_last_bits != 0U) ? 1U : 0U);
}

/*
 * Bits of the caller-parity stream of @p frame: 9 per whole byte, the bits of
 * a partial last byte alone (the public header, ST25R3916_NFCA_CALLER_PARITY).
 */
static size_t stream_bits_of(const struct st25r3916_nfca_frame *frame)
{
	return (whole_bytes_of(frame) * PAR_BYTE_BITS) + frame->tx_last_bits;
}

/*
 * Check the whole frame before anything goes to the chip: the -EINVAL and
 * the transmit side of the -EMSGSIZE cases of st25r3916_nfca_transceive().
 * The chip makes REQA and WUPA itself, without a CRC, and checks no CRC in
 * the answer (section 4.4.4; DS12484 Table 36 note 1; DS13541 Table 37
 * note 1), so neither CRC flag can be honoured with them. After REQA or WUPA
 * the chip checks a CRC again only once Transmit with CRC, Mask receive data
 * or the end of the No-response timer has come (section 4.4.4), so a CRC
 * check is taken only with a frame that goes out with Transmit with CRC.
 * antcl has to be 0 for every frame that is not a bit-oriented anticollision
 * frame (DS12484 Table 27; DS13541 Table 28), which REQA and WUPA are not.
 */
static int frame_check(const struct st25r3916_nfca_frame *frame, struct nrt_setting *nrt)
{
	bool anticoll = (frame->flags & ST25R3916_NFCA_ANTICOLLISION) != 0U;
	bool parity = (frame->flags & ST25R3916_NFCA_CALLER_PARITY) != 0U;

	if ((frame->flags & ~NFCA_FLAGS_ALL) != 0U) {
		return -EINVAL;
	}

	/* Caller parity stands alone and needs both parity arrays (the public header). */
	if (parity && ((frame->flags != ST25R3916_NFCA_CALLER_PARITY) ||
		       (frame->kind != ST25R3916_NFCA_TX_DATA) || (frame->rx_par == NULL) ||
		       ((frame->tx_par == NULL) && (whole_bytes_of(frame) != 0U)))) {
		return -EINVAL;
	}

	switch (frame->kind) {
	case ST25R3916_NFCA_TX_DATA:
		if ((frame->tx == NULL) || (frame->tx_len == 0U)) {
			return -EINVAL;
		}
		break;
	case ST25R3916_NFCA_TX_REQA:
	case ST25R3916_NFCA_TX_WUPA:
		if ((frame->tx_len != 0U) || (frame->tx_last_bits != 0U) || (frame->flags != 0U)) {
			return -EINVAL;
		}
		break;
	default:
		return -EINVAL;
	}

	if (frame->tx_last_bits > NFCA_LAST_BITS_MAX) {
		return -EINVAL;
	}

	if ((frame->tx_last_bits != 0U) && !anticoll && !parity) {
		return -EINVAL;
	}

	if (anticoll && ((frame->flags & (ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC)) != 0U)) {
		return -EINVAL;
	}

	if (((frame->flags & ST25R3916_NFCA_RX_CRC) != 0U) &&
	    ((frame->flags & ST25R3916_NFCA_TX_CRC) == 0U)) {
		return -EINVAL;
	}

	if (((frame->flags & ST25R3916_NFCA_RX_SHORT) != 0U) &&
	    ((frame->flags & ST25R3916_NFCA_RX_CRC) == 0U)) {
		return -EINVAL;
	}

	if ((frame->rx == NULL) || (frame->rx_cap == 0U)) {
		return -EINVAL;
	}

	if (nrt_choose(frame->no_response_fc, nrt) < 0) {
		return -EINVAL;
	}

	if ((frame->mask_rx_fc < ST25R3916_NFCA_MASK_RX_FC_MIN) ||
	    (frame->mask_rx_fc > ST25R3916_NFCA_MASK_RX_FC_MAX)) {
		return -EINVAL;
	}
	/* Rounded down: the receiver never stays masked longer than asked. */
	nrt->mrt_count = (uint8_t)(frame->mask_rx_fc / MRT_STEP_FC);

	/* No water-level handling: the frame must fit the FIFO (4.3.1). */
	if (frame->tx_len > ST25R3916_FIFO_SIZE) {
		return -EMSGSIZE;
	}
	if (parity && ((frame->tx_len > ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES) ||
		       (stream_bits_of(frame) > PAR_STREAM_BITS))) {
		return -EMSGSIZE;
	}

	return 0;
}

/* A software bound for a wait of @p fc carrier periods, with the chosen margin. */
static k_timeout_t fc_bound(uint64_t fc)
{
	uint64_t us = DIV_ROUND_UP(fc * USEC_PER_SEC, (uint64_t)ST25R3916_FC_HZ);

	return K_USEC((int64_t)(us + RF_WAIT_MARGIN_US));
}

/*
 * The Mask receive timer, the No-response timer and their control bits, 0Fh
 * to 12h in one burst. Called after Stop all activities, which stops the
 * timers; the No-response timer's registers may only be written while it is
 * stopped (section 4.2.7, B 4.2.6). Both timers start at the end of the
 * transmission (section 4.2.7, B 4.2.6). The control register is written
 * whole: no general purpose timer trigger, mrt_step = 0 (the 64/fc step),
 * the No-response timer started at the end of the transmission and not in
 * EMV mode, and the step chosen for this frame (DS12484 and DS13541 Tables 48
 * to 52).
 */
static int nrt_program(const struct device *dev, const struct nrt_setting *nrt)
{
	uint8_t regs[4];

	regs[0] = nrt->mrt_count;
	sys_put_be16(nrt->count, &regs[1]);
	regs[3] = nrt->long_step ? ST25R3916_BIT_NRT_STEP : 0U;

	return st25r3916_reg_write_burst(dev, ST25R3916_REG_MASK_RECEIVE_TIMER, regs, sizeof(regs));
}

/*
 * The bits that change from frame to frame. ISO14443A settings, written
 * whole: antcl on for an anticollision frame and off for any other, parity
 * on both ways (DS12484 Table 27; DS13541 Table 28). Auxiliary definition,
 * written whole: no_crc_rx unless the answer's CRC is to be checked, the
 * correlator receiver, nothing for card emulation or the field-on commands
 * (DS12484 Table 36; DS13541 Table 37).
 */
static int frame_bits_program(const struct device *dev, const struct st25r3916_nfca_frame *frame)
{
	uint8_t iso_a = 0U;
	uint8_t aux = 0U;
	int ret;

	if ((frame->flags & ST25R3916_NFCA_ANTICOLLISION) != 0U) {
		iso_a |= (uint8_t)ST25R3916_BIT_ANTCL;
	}

	/*
	 * Caller parity: no parity bit made on transmit, the received stream put
	 * in the FIFO parity bits and all, nothing checked (DS12484 Table 27;
	 * DS13541 Table 28). no_crc_rx is set below as well, since no CRC is
	 * checked either.
	 */
	if ((frame->flags & ST25R3916_NFCA_CALLER_PARITY) != 0U) {
		iso_a |= (uint8_t)(ST25R3916_BIT_NO_TX_PAR | ST25R3916_BIT_NO_RX_PAR);
	}

	if ((frame->flags & ST25R3916_NFCA_RX_CRC) == 0U) {
		aux |= (uint8_t)ST25R3916_BIT_NO_CRC_RX;
	}

	ret = st25r3916_reg_write(dev, ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS, iso_a);
	if (ret < 0) {
		return ret;
	}

	return st25r3916_reg_write(dev, ST25R3916_REG_AUXILIARY_DEFINITION, aux);
}

/*
 * Steps of the transceive sequence before the data (section 4.2.13): Stop
 * all activities, which also clears the interrupt status (4.4.2), and the
 * interrupt service forgets what it had at the same point; Reset RX gain
 * (4.4.9); the timer; the per-frame bits.
 */
static int frame_prepare(const struct device *dev, const struct st25r3916_nfca_frame *frame,
			 const struct nrt_setting *nrt)
{
	int ret;

	ret = st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_irq_clear(dev);
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_cmd(dev, ST25R3916_CMD_RESET_RX_GAIN);
	if (ret < 0) {
		return ret;
	}

	ret = nrt_program(dev, nrt);
	if (ret < 0) {
		return ret;
	}

	return frame_bits_program(dev, frame);
}

/*
 * Number of transmitted bytes registers, 22h and 23h in one burst: whole
 * bytes in ntx, bits of a partial last byte in nbtx (DS12484 and DS13541
 * Tables 70 and 71).
 */
static int tx_length_write(const struct device *dev, size_t bytes, uint8_t last_bits)
{
	uint8_t regs[2];

	regs[0] = (uint8_t)(bytes / NTX_REG2_SPAN);
	regs[1] = FIELD_PREP(ST25R3916_FIELD_NTX, bytes % NTX_REG2_SPAN) |
		  FIELD_PREP(ST25R3916_FIELD_NBTX, last_bits);

	return st25r3916_reg_write_burst(dev, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1, regs,
					 sizeof(regs));
}

/*
 * A bit stream built PAR_CHUNK bytes at a time, bit 0 of byte 0 first, each
 * full chunk loaded into the FIFO (section 4.3.1; FIFO loads add to what the
 * FIFO holds).
 */
struct stream_out {
	const struct device *dev;
	uint8_t buf[PAR_CHUNK];
	size_t bits;
};

static int stream_put(struct stream_out *s, uint8_t bit)
{
	size_t at = s->bits % (PAR_CHUNK * 8U);

	if (at == 0U) {
		(void)memset(s->buf, 0, sizeof(s->buf));
	}
	if (bit != 0U) {
		s->buf[at / 8U] |= (uint8_t)BIT(at % 8U);
	}
	s->bits++;
	if ((s->bits % (PAR_CHUNK * 8U)) == 0U) {
		return st25r3916_fifo_load(s->dev, s->buf, sizeof(s->buf));
	}

	return 0;
}

static int stream_flush(struct stream_out *s)
{
	size_t left = s->bits % (PAR_CHUNK * 8U);

	if (left == 0U) {
		return 0;
	}

	return st25r3916_fifo_load(s->dev, s->buf, DIV_ROUND_UP(left, 8U));
}

/*
 * Caller parity, after Clear FIFO: the stream's length in whole FIFO bytes
 * and the bits after them (nbtx, which applies to a frame sent without parity
 * bit generation, DS12484 and DS13541 Table 71), the stream itself, then
 * Transmit without CRC, the command no_tx_par names (DS12484 Table 27; DS13541
 * Table 28; section 4.4.4). The stream is each whole byte least significant
 * bit first followed by its parity bit from tx_par, then a partial last byte's
 * bits alone (NFC Forum Digital 2.3 sections 6.3.3 and 6.3.2).
 */
static int stream_send(const struct device *dev, const struct st25r3916_nfca_frame *frame)
{
	size_t whole = whole_bytes_of(frame);
	size_t bits = stream_bits_of(frame);
	struct stream_out s = {.dev = dev};
	int ret;

	ret = tx_length_write(dev, bits / 8U, (uint8_t)(bits % 8U));
	if (ret < 0) {
		return ret;
	}

	for (size_t i = 0; (ret == 0) && (i < frame->tx_len); i++) {
		uint8_t n = (i < whole) ? 8U : frame->tx_last_bits;

		for (uint8_t b = 0; (ret == 0) && (b < n); b++) {
			ret = stream_put(&s, (frame->tx[i] >> b) & 1U);
		}
		if ((ret == 0) && (i < whole)) {
			ret = stream_put(&s, (frame->tx_par[i / 8U] >> (i % 8U)) & 1U);
		}
	}
	if (ret == 0) {
		ret = stream_flush(&s);
	}
	if (ret < 0) {
		return ret;
	}

	return st25r3916_cmd(dev, ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
}

/*
 * The rest of the sequence up to the transmit command (sections 4.2.13 and
 * 4.4.4). A data frame: Clear FIFO, its length, the FIFO, then Transmit with
 * or without CRC. A partial last byte goes out without CRC, which the frame
 * check guarantees (DS12484 and DS13541 Table 71 note 2). REQA and WUPA: the
 * command alone. The chip needs nbtx at 000 for them only while antcl is set
 * (section 4.4.4; Table 71 note 1), and antcl was just written to 0.
 */
static int frame_send(const struct device *dev, const struct st25r3916_nfca_frame *frame)
{
	size_t bytes;
	uint8_t cmd;
	int ret;

	if (frame->kind != ST25R3916_NFCA_TX_DATA) {
		cmd = (frame->kind == ST25R3916_NFCA_TX_REQA) ? ST25R3916_CMD_TRANSMIT_REQA
							      : ST25R3916_CMD_TRANSMIT_WUPA;
		return st25r3916_cmd(dev, cmd);
	}

	ret = st25r3916_cmd(dev, ST25R3916_CMD_CLEAR_FIFO);
	if (ret < 0) {
		return ret;
	}

	if ((frame->flags & ST25R3916_NFCA_CALLER_PARITY) != 0U) {
		return stream_send(dev, frame);
	}

	bytes = frame->tx_len - ((frame->tx_last_bits != 0U) ? 1U : 0U);
	ret = tx_length_write(dev, bytes, frame->tx_last_bits);
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_fifo_load(dev, frame->tx, frame->tx_len);
	if (ret < 0) {
		return ret;
	}

	cmd = ((frame->flags & ST25R3916_NFCA_TX_CRC) != 0U) ? ST25R3916_CMD_TRANSMIT_WITH_CRC
							     : ST25R3916_CMD_TRANSMIT_WITHOUT_CRC;
	return st25r3916_cmd(dev, cmd);
}

/*
 * Wait for the end of the transmission (I_txe, section 4.2.13). The bound
 * counts the bytes sent and room for a CRC; REQA and WUPA count as one byte.
 * A wait that runs out means the chip stopped reporting: -EIO.
 */
static int tx_wait(const struct device *dev, const struct st25r3916_nfca_frame *frame)
{
	size_t bytes = (frame->kind == ST25R3916_NFCA_TX_DATA) ? frame->tx_len : 1U;
	uint32_t seen;

	if ((frame->flags & ST25R3916_NFCA_CALLER_PARITY) != 0U) {
		/* The FIFO bytes of the stream, the bits of the parity bits included. */
		bytes = DIV_ROUND_UP(stream_bits_of(frame), 8U);
	}
	int ret;

	ret = st25r3916_irq_wait_abortable(
		dev, ST25R3916_IRQ_TXE,
		fc_bound(((uint64_t)bytes + NFCA_CRC_LEN) * RF_BYTE_BOUND_FC), &seen);
	if (ret == -EAGAIN) {
		LOG_ERR("%s: no end of transmission in time", dev->name);
		return -EIO;
	}

	return ret;
}

/*
 * No end of reception and no I_nre within the bound: what the chip shows
 * once read (rx_wait() gives the reasons). The next frame's Stop all
 * activities ends whatever is still going.
 */
static int rx_lost_end(const struct device *dev)
{
	uint32_t shown;
	uint8_t display;
	int ret;

	ret = st25r3916_irq_poll(
		dev, ST25R3916_IRQ_RXS | ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE | NFCA_RX_REPORTS,
		&shown);
	if (ret < 0) {
		return ret;
	}

	if ((shown & (ST25R3916_IRQ_RXS | ST25R3916_IRQ_RXE | NFCA_RX_REPORTS)) != 0U) {
		LOG_DBG("%s: answer without an end (0x%08x)", dev->name, shown);
		return -EBADMSG;
	}

	if ((shown & ST25R3916_IRQ_NRE) != 0U) {
		LOG_DBG("%s: no answer, I_nre read late", dev->name);
		return -ETIMEDOUT;
	}

	ret = st25r3916_reg_read(dev, ST25R3916_REG_BIT_RATE_DETECTION_DISPLAY, &display);
	if (ret < 0) {
		return ret;
	}

	if ((display & ST25R3916_BIT_NRT_ON) == 0U) {
		LOG_DBG("%s: timer stopped without I_nre: an answer started, no end (display "
			"0x%02x)",
			dev->name, display);
		return -EBADMSG;
	}

	LOG_ERR("%s: no end of reception in time, timer still running (display 0x%02x)", dev->name,
		display);
	return -EIO;
}

/*
 * Wait for the end of the reception or for the No-response timer, then take
 * what the chip reported about the answer. The answer may start until the
 * timer runs out and may be as long as the FIFO, which bounds the wait.
 *
 * The chip raises errors and a collision while the answer comes in, and the
 * end of reception last (section 4.2.13). The interrupt service keeps every
 * bit it read on the way, including those read in the same status read as
 * I_rxe, so the reports are taken from there after I_rxe, with one more
 * status read if the IRQ pin is still high.
 *
 * If neither interrupt comes within the bound, the status registers are
 * read once whatever the IRQ pin shows, since they hold masked interrupts
 * too (section 4.3.1), and the reports tell what happened. The host is
 * expected to time the end of reception out, because a corrupted frame may
 * never raise I_rxe (DS13541 section 4.3.1; DS12484 has no such note), so a
 * lost end is damage on air when the chip shows that an answer came in:
 * - I_rxs, I_rxe or one of the reports: an answer was coming in. An I_rxe
 *   read only here came after a bound with 77.4 ms + 10 ms of slack; that
 *   answer is given up as damaged, a case left in theory;
 * - I_nre: the timer ran out, no answer started;
 * - the No-response timer no longer running (nrt_on 0, Table 72) without
 *   I_nre: with nrt_emv = 0 it stops only when a start is detected (section
 *   4.2.7, B 4.2.6), so an answer started;
 * - the timer still running long after it should have run out: the chip
 *   stopped working.
 *
 * Two notes only the ST25R3916B datasheet has, neither of which this code
 * can do more about; both are for the bench. A late read of the status
 * registers may show I_crc (DS13541 Table 64): the read follows the IRQ pin
 * as soon as this thread runs. The status registers should not be read
 * between a transmission and the start of the answer by a host that polls
 * them (DS13541 section 4.3.1, which does not say what goes wrong): the
 * reads here follow the IRQ pin, with two exceptions. One is the read that
 * clears the status before the frame is sent. The other is the read at the
 * bound, made whatever the pin shows, possibly before I_rxs with the FIFO
 * empty, which is the case the note covers. It is accepted because the frame
 * is given up there whatever the read shows, and the next frame starts with
 * Stop all activities.
 *
 * @p reports gets the error and collision interrupts. Returns 0 at the end
 * of reception, -ETIMEDOUT if the timer ran out first, -EBADMSG for an
 * answer without an end, -ECANCELED for the holder's abort mark, -EIO for a
 * timer still running at the bound or a bus error.
 */
static int rx_wait(const struct device *dev, const struct st25r3916_nfca_frame *frame,
		   const struct nrt_setting *nrt, uint32_t *reports)
{
	uint64_t bound_fc = nrt_fc(nrt) + (uint64_t)ST25R3916_FIFO_SIZE * RF_BYTE_BOUND_FC;
	uint32_t seen;
	int ret;

	ret = st25r3916_irq_wait_abortable(dev, ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE,
					   fc_bound(bound_fc), &seen);
	if (ret == -EAGAIN) {
		return rx_lost_end(dev);
	}
	if (ret < 0) {
		return ret;
	}

	/*
	 * Without EMV mode the timer stops when an answer starts, so I_nre
	 * means no answer started in time (section 4.2.7, B 4.2.6).
	 */
	if ((seen & ST25R3916_IRQ_NRE) != 0U) {
		LOG_DBG("%s: no answer within %u fc", dev->name, frame->no_response_fc);
		return -ETIMEDOUT;
	}

	ret = st25r3916_irq_wait(dev, NFCA_RX_REPORTS, K_NO_WAIT, reports);
	if (ret == -EAGAIN) {
		*reports = 0U;
		return 0;
	}

	return ret;
}

/*
 * Decide from the interrupts and FIFO status register 2 whether the answer
 * is usable (section 4.2.13; DS12484 and DS13541 Tables 62, 64 and 67).
 *
 * - I_err1: the data are corrupted, and fifo_lb, np_lb and the Collision
 *   display register are not valid.
 * - I_col: an error unless the frame is an anticollision frame. In an
 *   anticollision frame that saw a collision, I_par and np_lb are taken as
 *   effects of the collision, not as damage.
 * - I_crc: an error when the chip was asked to check the CRC.
 * - I_par, np_lb: damage on air.
 * - I_err2 alone: not an error, because the chip reports the data as intact.
 * - No bytes at all; with the CRC checked, a partial last byte or no byte
 *   besides the CRC, except a single partial byte with ST25R3916_NFCA_RX_SHORT.
 *
 * Every cause found goes into @p damage (ST25R3916_NFCA_DAMAGE_ bits).
 */
/* Bits of the received stream: whole FIFO bytes and the fifo_lb bits of a partial last one. */
static size_t rx_stream_bits(uint8_t fifo_st2, size_t count)
{
	uint8_t lb = FIELD_GET(ST25R3916_FIELD_FIFO_LB, fifo_st2);

	if (count == 0U) {
		return 0U;
	}

	return (lb != 0U) ? (((count - 1U) * 8U) + lb) : (count * 8U);
}

/*
 * answer_check() with caller parity. The chip checks neither parity nor CRC
 * in this mode (DS12484 Table 27; DS13541 Table 28), so I_par, I_crc and np_lb
 * are not read. I_err1 means the data are corrupted (Table 64); I_col is a bit
 * collision, whose position the Collision display register does not give
 * outside anticollision frames (Table 68). No bytes at all, or a stream that
 * ends in 8 bits without the parity bit after them, break the frame (the
 * public header, ST25R3916_NFCA_CALLER_PARITY).
 */
static int parity_answer_check(const struct device *dev, uint32_t reports, uint8_t fifo_st2,
			       size_t count, uint8_t *damage)
{
	uint8_t bad = 0U;

	if ((reports & ST25R3916_IRQ_ERR1) != 0U) {
		LOG_DBG("%s: hard framing error", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	}
	if ((reports & ST25R3916_IRQ_COL) != 0U) {
		LOG_DBG("%s: collision in a caller-parity frame", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_COLLISION;
	}
	if (count == 0U) {
		LOG_DBG("%s: empty answer", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	} else if ((rx_stream_bits(fifo_st2, count) % PAR_BYTE_BITS) == 8U) {
		LOG_DBG("%s: last byte without its parity bit", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	} else {
		/* A whole answer with its parity bits. */
	}

	*damage = bad;

	return (bad != 0U) ? -EBADMSG : 0;
}

/*
 * Caller parity: the stream of @p count FIFO bytes taken apart into bytes at
 * rx and their parity bits at rx_par, PAR_CHUNK FIFO bytes at a time: every 9
 * bits a byte, least significant bit first, and its parity bit; the bits left
 * over, fewer than 8 after parity_answer_check(), a partial last byte (NFC
 * Forum Digital 2.3 sections 6.3.3 and 6.3.2).
 */
static int parity_answer_take(const struct device *dev, struct st25r3916_nfca_frame *frame,
			      uint8_t fifo_st2, size_t count)
{
	size_t bits = rx_stream_bits(fifo_st2, count);
	size_t whole = bits / PAR_BYTE_BITS;
	uint8_t last = (uint8_t)(bits % PAR_BYTE_BITS);
	size_t len = whole + ((last != 0U) ? 1U : 0U);
	uint8_t buf[PAR_CHUNK];
	size_t byte = 0U;
	uint8_t pos = 0U;
	int ret;

	if ((len > frame->rx_cap) || (len > ST25R3916_NFCA_CALLER_PARITY_MAX_BYTES)) {
		LOG_DBG("%s: answer of %u bytes, room for %u", dev->name, (unsigned int)len,
			(unsigned int)frame->rx_cap);
		return -EMSGSIZE;
	}

	for (size_t done = 0U; done < count; done += PAR_CHUNK) {
		size_t n = MIN(PAR_CHUNK, count - done);

		ret = st25r3916_fifo_read(dev, buf, n);
		if (ret < 0) {
			return ret;
		}
		for (size_t j = 0U; j < (n * 8U); j++) {
			size_t at = (done * 8U) + j;
			uint8_t bit = (buf[j / 8U] >> (j % 8U)) & 1U;

			if (at >= bits) {
				break;
			}
			if (pos == 0U) {
				frame->rx[byte] = 0U;
			}
			if (pos < 8U) {
				frame->rx[byte] |= (uint8_t)(bit << pos);
				pos++;
				continue;
			}
			/* The parity bit after byte @c byte. */
			WRITE_BIT(frame->rx_par[byte / 8U], byte % 8U, bit != 0U);
			byte++;
			pos = 0U;
		}
	}

	frame->rx_len = len;
	frame->rx_last_bits = last;
	frame->collision = false;
	frame->collision_bytes = 0U;
	frame->collision_bits = 0U;

	return 0;
}

static int answer_check(const struct device *dev, const struct st25r3916_nfca_frame *frame,
			uint32_t reports, uint8_t fifo_st2, size_t count, uint8_t *damage)
{
	bool anticoll = (frame->flags & ST25R3916_NFCA_ANTICOLLISION) != 0U;
	bool collided = anticoll && ((reports & ST25R3916_IRQ_COL) != 0U);
	bool rx_crc = (frame->flags & ST25R3916_NFCA_RX_CRC) != 0U;
	uint8_t bad = 0U;

	if ((frame->flags & ST25R3916_NFCA_CALLER_PARITY) != 0U) {
		return parity_answer_check(dev, reports, fifo_st2, count, damage);
	}

	/*
	 * ST25R3916_NFCA_RX_SHORT: an answer of fewer than 8 bits, one partial
	 * byte, has no CRC (Digital 2.3 section 6.4), so neither the chip's CRC
	 * error nor the CRC length rule apply to it.
	 */
	if (rx_crc && ((frame->flags & ST25R3916_NFCA_RX_SHORT) != 0U) && (count == 1U) &&
	    (FIELD_GET(ST25R3916_FIELD_FIFO_LB, fifo_st2) != 0U)) {
		rx_crc = false;
	}

	if ((reports & ST25R3916_IRQ_ERR1) != 0U) {
		LOG_DBG("%s: hard framing error", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	}

	if (((reports & ST25R3916_IRQ_COL) != 0U) && !anticoll) {
		LOG_DBG("%s: collision in a standard frame", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_COLLISION;
	}

	if (rx_crc && ((reports & ST25R3916_IRQ_CRC) != 0U)) {
		LOG_DBG("%s: CRC error", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_CRC;
	}

	if (!collided && ((reports & ST25R3916_IRQ_PAR) != 0U)) {
		LOG_DBG("%s: parity error", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_PARITY;
	}

	if (count == 0U) {
		LOG_DBG("%s: empty answer", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	}

	if (!collided && ((fifo_st2 & ST25R3916_BIT_NP_LB) != 0U)) {
		LOG_DBG("%s: parity bit missing in the last byte", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	}

	if (rx_crc &&
	    ((FIELD_GET(ST25R3916_FIELD_FIFO_LB, fifo_st2) != 0U) || (count <= NFCA_CRC_LEN))) {
		LOG_DBG("%s: answer too short or partial for its CRC", dev->name);
		bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	}

	*damage = bad;

	return (bad != 0U) ? -EBADMSG : 0;
}

/*
 * After the end of reception: the two FIFO status registers in one burst,
 * the checks, the Collision display register if the chip reported a
 * collision in an anticollision frame, then the data from the FIFO
 * (sections 4.2.13 and 4.3.1; DS12484 and DS13541 Tables 66 to 68). The
 * received CRC stays in the FIFO, after the data; the next frame's Stop all
 * activities clears it.
 */
static int answer_read(const struct device *dev, struct st25r3916_nfca_frame *frame,
		       uint32_t reports, uint8_t *damage)
{
	bool collided = ((frame->flags & ST25R3916_NFCA_ANTICOLLISION) != 0U) &&
			((reports & ST25R3916_IRQ_COL) != 0U) &&
			((reports & ST25R3916_IRQ_ERR1) == 0U);
	uint8_t st[2];
	uint8_t col = 0U;
	size_t count;
	size_t len;
	int ret;

	ret = st25r3916_reg_read_burst(dev, ST25R3916_REG_FIFO_STATUS_1, st, sizeof(st));
	if (ret < 0) {
		return ret;
	}

	/*
	 * Nothing is read from the FIFO during a reception, so an overflow
	 * means the answer was longer than the FIFO. An underflow cannot
	 * come from a card.
	 */
	if ((st[1] & ST25R3916_BIT_FIFO_OVR) != 0U) {
		LOG_DBG("%s: answer longer than the FIFO", dev->name);
		return -EMSGSIZE;
	}

	if ((st[1] & ST25R3916_BIT_FIFO_UNF) != 0U) {
		LOG_ERR("%s: FIFO underflow (status 2 0x%02x)", dev->name, st[1]);
		return -EIO;
	}

	count = ((size_t)FIELD_GET(ST25R3916_FIELD_FIFO_B_9_8, st[1]) << 8) | st[0];
	if (count > ST25R3916_FIFO_SIZE) {
		LOG_ERR("%s: FIFO count %u out of range", dev->name, (unsigned int)count);
		return -EIO;
	}

	if (collided) {
		ret = st25r3916_reg_read(dev, ST25R3916_REG_COLLISION_DISPLAY, &col);
		if (ret < 0) {
			return ret;
		}
		LOG_DBG("%s: collision, display 0x%02x", dev->name, col);
	}

	ret = answer_check(dev, frame, reports, st[1], count, damage);
	if (ret < 0) {
		return ret;
	}

	if ((frame->flags & ST25R3916_NFCA_CALLER_PARITY) != 0U) {
		return parity_answer_take(dev, frame, st[1], count);
	}

	/*
	 * A first collision in a parity bit has no bit position to report
	 * (DS12484 and DS13541 Table 68), and two cards that sent the same
	 * eight bits sent the same parity: taken as damage.
	 */
	if ((col & ST25R3916_BIT_C_PB) != 0U) {
		LOG_DBG("%s: collision in a parity bit", dev->name);
		*damage = ST25R3916_NFCA_DAMAGE_PARITY;
		return -EBADMSG;
	}

	/* A short answer with ST25R3916_NFCA_RX_SHORT came through answer_check() with no CRC. */
	len = (((frame->flags & ST25R3916_NFCA_RX_CRC) != 0U) && (count > NFCA_CRC_LEN))
		      ? (count - NFCA_CRC_LEN)
		      : count;
	if (len > frame->rx_cap) {
		LOG_DBG("%s: answer of %u bytes, room for %u", dev->name, (unsigned int)len,
			(unsigned int)frame->rx_cap);
		return -EMSGSIZE;
	}

	if (len > 0U) {
		ret = st25r3916_fifo_read(dev, frame->rx, len);
		if (ret < 0) {
			return ret;
		}
	}

	frame->rx_len = len;
	frame->rx_last_bits = FIELD_GET(ST25R3916_FIELD_FIFO_LB, st[1]);
	frame->collision = collided;
	frame->collision_bytes = FIELD_GET(ST25R3916_FIELD_C_BYTE, col);
	frame->collision_bits = FIELD_GET(ST25R3916_FIELD_C_BIT, col);

	return 0;
}

/*
 * After the holder's abort ended a wait: Stop all activities ends the
 * transmission or the reception and stops both timers (section 4.4.2); the
 * field stays as it is.
 */
static int frame_cancel(const struct device *dev)
{
	LOG_DBG("%s: frame aborted", dev->name);
	(void)st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);

	return -ECANCELED;
}

/*
 * After a caller-parity frame, whatever it returned: Stop all activities ends
 * what may still run, so that the register may be written (section 4.4.2,
 * 4.2.13), then the ISO14443A settings back to the standard frame of every
 * other frame, parity made and checked (DS12484 Table 27; DS13541 Table 28).
 * A bus error here turns a success into -EIO; every other return stands.
 */
static int parity_restore(const struct device *dev, int ret)
{
	int err = st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);

	if (err == 0) {
		err = st25r3916_reg_write(dev, ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS,
					  0U);
	}
	if ((err < 0) && (ret == 0)) {
		LOG_DBG("%s: ISO14443A settings not restored", dev->name);
		return err;
	}

	return ret;
}

static int frame_run(const struct device *dev, struct st25r3916_nfca_frame *frame,
		     const struct nrt_setting *nrt);

int st25r3916_nfca_transceive(const struct device *dev, struct st25r3916_nfca_frame *frame)
{
	struct nrt_setting nrt;
	int ret;

	ret = frame_check(frame, &nrt);
	if (ret < 0) {
		return ret;
	}

	ret = frame_run(dev, frame, &nrt);
	if ((frame->flags & ST25R3916_NFCA_CALLER_PARITY) != 0U) {
		ret = parity_restore(dev, ret);
	}

	return ret;
}

/* The frame after its checks: everything st25r3916_nfca_transceive() sends and waits for. */
static int frame_run(const struct device *dev, struct st25r3916_nfca_frame *frame,
		     const struct nrt_setting *nrt)
{
	uint32_t reports;
	uint8_t damage = (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
	int ret;

	ret = frame_prepare(dev, frame, nrt);
	if (ret < 0) {
		return ret;
	}

	ret = frame_send(dev, frame);
	if (ret < 0) {
		return ret;
	}

	/*
	 * From here on every return leaves the chip as it is: the next frame
	 * starts with Stop all activities, which ends whatever is still going.
	 */
	ret = tx_wait(dev, frame);
	if (ret == -ECANCELED) {
		return frame_cancel(dev);
	}
	if (ret < 0) {
		return ret;
	}

	/* An answer without an end (-EBADMSG here) is a framing fault. */
	ret = rx_wait(dev, frame, nrt, &reports);
	if (ret == 0) {
		ret = answer_read(dev, frame, reports, &damage);
	}
	if (ret == -ECANCELED) {
		return frame_cancel(dev);
	}
	if (ret == -EBADMSG) {
		frame->damage = damage;
	}

	return ret;
}
