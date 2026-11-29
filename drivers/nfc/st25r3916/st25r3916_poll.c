/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2.12, 2.2.13, 4.2.7 (B 4.2.6), 4.2.13,
 *          4.3.1, 4.4.4, 4.5.3 to 4.5.11, Tables 22 to 37 (DS13541 Tables 23 to 38), 48 to 51,
 *          66, 67, 70, 71;
 *          NFC Forum Digital Protocol 2.3 (2021-08-03) sections 7.1, 7.9.1, 8.1, 8.4, 9.1 to 9.4,
 *          9.7.1 and Appendices B.3 (Table 110), B.5 (Table 112); ISO/IEC 15693-2:2019 clauses 7
 * and 8; ISO/IEC 13239 (CRC_V, through Digital 2.3 9.4.1.3)
 */

/*
 * Reader frames of NFC-B, NFC-F and NFC-V on the ST25R3916 and ST25R3916B.
 *
 * NFC-B: the chip frames, codes and adds and checks CRC_B. NFC-F: the chip
 * sends the preamble and the Sync bytes and, with Transmit without CRC, "the
 * raw FIFO content" after them (DS13541 section 4.4.4), so the frame goes
 * out as Transmit without CRC with LEN as the caller gave it and CRC_F
 * added here, and CRC_F is checked here; that leaves out the chip's own
 * LEN and CRC_F handling, which the datasheets do not describe further.
 * The sequence of a
 * frame is the one of st25r3916_rf.c (section 4.2.13): Stop all activities,
 * interrupt status cleared, Reset RX gain, the timers, Clear FIFO, the
 * length, the FIFO, a transmit command, then I_txe and I_rxe or I_nre.
 *
 * NFC-V: Sub-carrier stream mode. What the datasheets fix: in stream mode
 * "the FIFO data directly defines the modulation data sent to the
 * transmitter" and "the digitized subcarrier signal is directly stored in
 * the FIFO" (section 2.2.12, 2.2.13); stx gives the time period of one
 * modulator step (Table 35, DS13541 Table 36), scf the sub-carrier and scp
 * the number of sub-carrier pulses in one report period (Tables 33, 34;
 * DS13541 Tables 34, 35); the modulation pulse width in stream mode is
 * p_len's column "fc" of DS13541 Table 29, 128/fc at p_len 0000b, for stx 0
 * and om 14 only.
 *
 * What they leave open, CHOSEN here and waiting for the stream-mode probe
 * on the bench:
 * - TX: one FIFO bit per modulator step of 128/fc (stx 000b), sent from
 *   bit 0 of the first FIFO byte on, a 1 being one pulse ("pause") of
 *   p_len's width, a 0 no modulation; OOK (tr_am 0) for ASK 100% (Digital
 *   2.3 section 9.1.1, Req 9.1.1.3).
 * - RX: one FIFO bit per report period of 8 pulses of fc/32 (scf 01b,
 *   scp 11b), 256/fc, half a bit of the answer (bd = 512/fc, Digital 2.3
 *   Req 9.5.1.1), bit 0 of the first FIFO byte first, a 1 being a period in
 *   which the sub-carrier was seen. The stream may start with periods
 *   before the SoF's loaded part; they are skipped.
 * - The chip ends the reception (I_rxe) once the sub-carrier stops; the
 *   EoF is found in the stream, not from the chip.
 * - When the chip counts an answer as started, which stops the No-response
 *   timer, is not stated for stream mode. The timer is given the whole SoF
 *   of the answer on top of the frame wait (ST_V_RX_START_DETECT_FC).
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
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* om values as initiator. DS12484 Table 23; DS13541 Table 24. */
#define ST_OM_ISO14443B 2U
#define ST_OM_FELICA    3U
#define ST_OM_SUBC_STRM 14U

/* tx_rate and rx_rate: fc/64 and fc/32. DS12484 Tables 25, 26; DS13541 Tables 26, 27. */
#define ST_RATE_FC_64 1U
#define ST_RATE_FC_32 2U

/*
 * Stream mode definition for NFC-V: scf 01b (fc/32, the sub-carrier of
 * Digital 2.3 section 9.1.2), scp 11b (8 pulses per report period), stx
 * 000b (fc/128). DS12484 Tables 33 to 35; DS13541 Tables 34 to 36.
 */
#define ST_V_SCF 1U
#define ST_V_SCP 3U
#define ST_V_STX 0U

/* Every flag a frame may carry. */
#define POLL_FLAGS_ALL                                                                             \
	(ST25R3916_POLL_TX_CRC | ST25R3916_POLL_RX_CRC | ST25R3916_POLL_V_EOF_ONLY |               \
	 ST25R3916_POLL_NO_RX)

/* EoD length of NFC-B, NFC-F and NFC-V: two bytes. Digital 2.3 sections 7.4, 8.4, 9.4. */
#define POLL_CRC_LEN 2U

/*
 * CRC_V: ISO/IEC 13239, preset FFFFh, transmitted least significant byte
 * first (Digital 2.3 Reqs 9.4.1.3, 9.4.1.4); with the reflected polynomial
 * 8408h and the result complemented, which is ISO/IEC 15693-3:2019 Annex C's
 * procedure.
 */
#define ST_CRC_V_PRESET 0xFFFFU
#define ST_CRC_V_POLY   0x8408U

/*
 * CRC_F: as ISO/IEC 18092 defines it (Digital 2.3 Req 8.4.1.7), over LEN
 * and the payload, CRC_F1 (the most significant byte) first (Req 8.4.1.7).
 * CHOSEN: ISO/IEC 18092 is not among the documents on hand, so the
 * polynomial 1021h shifted from the most significant bit and the preset
 * 0000h are not checked against it; the emulated chip's cards use Zephyr's
 * crc16_itu_t(), an independent routine of the same reading, and no NFC-F
 * card exists on the bench.
 */
#define ST_CRC_F_PRESET 0x0000U
#define ST_CRC_F_POLY   0x1021U

/*
 * NFC-V coding in modulator steps of 128/fc, a quarter of bd = 512/fc
 * (Digital 2.3 Req 9.5.1.1). A couple of bits is a pattern of 2 bd, eight
 * steps, with its pause in step 2v + 1 for the couple's value v (patterns A
 * to D: pause after 1/4, 3/4, 5/4, 7/4 bd, Req 9.1.1.7, Req 9.2.1.1). The SoF
 * is eight steps with pauses in steps 0 and 5 (Req 9.1.1.9: a pause, 1 bd
 * without, a pause, the rest of 2 bd without), the EoF four steps with its
 * pause in step 2 (Req 9.1.1.11: 1/2 bd without, a pause, the rest of 1 bd).
 */
#define ST_V_SOF_STEPS    8U
#define ST_V_SOF_PAUSE_A  0U
#define ST_V_SOF_PAUSE_B  5U
#define ST_V_COUPLE_STEPS 8U
#define ST_V_EOF_STEPS    4U
#define ST_V_EOF_PAUSE    2U
#define ST_V_BYTE_STEPS   (4U * ST_V_COUPLE_STEPS)

/* Stream bits of an NFC-V frame of n bytes. */
#define ST_V_TX_BITS(n) (ST_V_SOF_STEPS + (n) * ST_V_BYTE_STEPS + ST_V_EOF_STEPS)

/*
 * The longest NFC-V frame either way, EoD included. TX: the coded frame
 * fits the frame image, at most the 512-byte FIFO (section 4.3.1): 4 image
 * bytes per byte, 12 bits of SoF and EoF, so (4096 - 12) / 32 = 127 with the
 * whole FIFO. RX: 2 report periods per bit, 16 per byte, plus 5 for the SoF's
 * loaded part and its last bit and 8 for the EoF (Digital 2.3 Reqs 9.1.2.7,
 * 9.1.2.9): (4096 - 13) / 16 = 255 with the whole FIFO, and the image holds
 * the stream as received, so the TX limit is the smaller one and holds both
 * ways.
 */
#define ST_V_FRAME_MAX                                                                             \
	((ST25R3916_FRAME_IMAGE_SIZE * 8U - ST_V_SOF_STEPS - ST_V_EOF_STEPS) / ST_V_BYTE_STEPS)
BUILD_ASSERT(ST_V_FRAME_MAX == ST25R3916_POLL_V_FRAME_MAX);
BUILD_ASSERT(DIV_ROUND_UP(ST_V_TX_BITS(ST_V_FRAME_MAX), 8U) <= ST25R3916_FRAME_IMAGE_SIZE);
/* The EoD of a frame must fit with at least one byte of data. */
BUILD_ASSERT(ST_V_FRAME_MAX > 2U);

/*
 * The SoF of an answer in report periods of 256/fc: 3/2 bd unloaded, 3/2 bd
 * loaded, then pattern G, 1/2 bd unloaded and 1/2 bd loaded (Digital 2.3
 * Req 9.1.2.7). The unloaded start is not looked for. The EoF: pattern H
 * (loaded, unloaded), 3/2 bd loaded, 3/2 bd unloaded (Req 9.1.2.9).
 */
#define ST_V_RX_SOF_LOADED 3U
#define ST_V_RX_EOF_LEN    8U
static const uint8_t v_rx_eof[ST_V_RX_EOF_LEN] = {1, 0, 1, 1, 1, 0, 0, 0};

/*
 * CHOSEN (header): what is added to the frame wait for the chip to detect an
 * NFC-V answer: its whole SoF, 3/2 bd unloaded, 3/2 bd loaded and pattern G,
 * 4 bd = 2048/fc (Digital 2.3 Req 9.1.2.7, bd = 512/fc Req 9.5.1.1). The
 * first loaded period comes 768/fc after the frame wait at the latest,
 * which leaves no room for a detection that needs whole report periods of
 * 256/fc. With FDTV,LISTEN,MAX1 as the wait the sum is FDTV,INVENT_NORES
 * (Table 112), the time a poller lets pass anyway before it takes an
 * INVENTORY_REQ or Isolated EoF as unanswered (section 9.7.2), so the longer
 * wait costs no time there.
 */
#define ST_V_RX_START_DETECT_FC (4U * 512U)

/*
 * NFC-B: what is added to the frame wait for the chip to count an answer as
 * started, the longest SoS of the answer, tB,LISTEN,S,1 + tB,LISTEN,S,2 at
 * their poll maxima, 1424 + 400 = 1824/fc (Digital 2.3 Table 110). The frame
 * wait runs to the start of the SoS (Req 7.9.1.5). READING, not stated: the
 * datasheets put "start of reception" "after SOF" for the General purpose
 * timer (DS13541 section 4.2.6 p34, DS12484 section 4.2.7 p36), and this
 * takes I_rxs and the stop of the No-response timer to come there as well.
 * Seen on the bench, nrf54lm20dk with an ST25R3916B and a PN7160 card: with
 * 512/fc added, the No-response timer ran out before every SENSB_RES.
 */
#define ST_B_RX_START_DETECT_FC (1424U + 400U)

/*
 * CHOSEN, a bench value: the start detection of NFC-F, as long as NFC-A's
 * four bit durations at fc/128 (st25r3916_rf.c,
 * ST25R3916_NFCA_RX_START_DETECT_FC); the datasheets give none for it.
 */
#define ST_F_RX_START_DETECT_FC ST25R3916_NFCA_RX_START_DETECT_FC

/*
 * Mask receive time. NFC-V: 4096/fc, below FDTV,LISTEN,MIN 4310/fc (Digital
 * 2.3 Appendix B.5, Table 112), the earliest an answer starts. NFC-B and
 * NFC-F: CHOSEN, the shortest the chip takes (Tables 48, 51), until the
 * bench says otherwise.
 */
#define ST_V_MASK_RX_FC  4096U
#define ST_BF_MASK_RX_FC ST25R3916_NFCA_MASK_RX_FC_MIN

/* No-response timer: 16 bits (Tables 49, 50) in the 64/fc or 4096/fc step (Table 51). */
#define NRT_COUNT_MAX ((uint32_t)UINT16_MAX)

/*
 * Software bounds: as st25r3916_rf.c, 2048/fc per FIFO byte, which is above
 * one byte of NFC-B (10 etu of 128/fc, Digital 2.3 section 7.1), NFC-F and
 * one stream byte of NFC-V (8 steps of 128/fc), and 4096/fc per FIFO byte of
 * an NFC-V answer (8 report periods of 256/fc, 2048/fc, doubled); 10 ms for
 * SPI and scheduling.
 */
#define POLL_BYTE_BOUND_FC  2048U
#define POLL_V_RX_BYTE_FC   4096U
#define POLL_WAIT_MARGIN_US 10000U

/* What the chip may report about an answer (st25r3916_rf.c, NFCA_RX_REPORTS). */
#define POLL_RX_REPORTS                                                                            \
	(ST25R3916_IRQ_COL | ST25R3916_IRQ_CRC | ST25R3916_IRQ_PAR | ST25R3916_IRQ_ERR2 |          \
	 ST25R3916_IRQ_ERR1)
/*
 * With the debug log, I_rxs is unmasked too, so that the frame log shows
 * whether the chip saw an answer start; no wait ends on it.
 */
#define POLL_IRQS                                                                                  \
	(ST25R3916_IRQ_TXE | ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE | POLL_RX_REPORTS |             \
	 (IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL_DBG) ? ST25R3916_IRQ_RXS : 0U))

/* ntx bits in Number of transmitted bytes register 2 (Tables 70, 71). */
#define NTX_REG2_SPAN ((ST25R3916_FIELD_NTX >> 3) + 1U)

BUILD_ASSERT(ST25R3916_REG_BIT_RATE_DEFINITION == ST25R3916_REG_MODE_DEFINITION + 1);
BUILD_ASSERT(ST25R3916_REG_FIFO_STATUS_2 == ST25R3916_REG_FIFO_STATUS_1 + 1);

/* The technology a set of Mode and Bit rate definition values stands for. */
enum poll_kind {
	POLL_KIND_NONE,
	POLL_KIND_B,
	POLL_KIND_F,
	POLL_KIND_V,
};

struct poll_timers {
	uint16_t nrt;
	bool long_step;
	uint8_t mrt;
	uint64_t nrt_fc;
};

/*
 * NFC-B and NFC-V observation for the bench, debug log only; reads, never
 * writes. Space A 00h to 12h (IO configuration 1 to Timer and EMV control),
 * the TX driver register (A 28h), and in space B the Subcarrier start timer
 * (06h), the correlator configuration registers (0Ch, 0Dh), the Auxiliary
 * modulation setting (28h), Resistive AM modulation (2Ah), the Regulator
 * display (2Ch) and, on the ST25R3916B only, AWS config 1 and 2 (2Eh, 2Fh;
 * DS13541 Tables 96, 97), as read back.
 */
#define SETUP_LOG_REG_FIRST ST25R3916_REG_IO_CONFIGURATION_1
#define SETUP_LOG_REG_LAST  ST25R3916_REG_TIMER_AND_EMV_CONTROL

static void setup_log(const struct device *dev, const char *tech)
{
	const struct st25r3916_config *cfg = dev->config;
	uint8_t a[SETUP_LOG_REG_LAST - SETUP_LOG_REG_FIRST + 1U];
	static const uint16_t b_regs[] = {
		ST25R3916_REG_TX_DRIVER,
		ST25R3916_REG_SUBCARRIER_START_TIMER,
		ST25R3916_REG_CORRELATOR_CONFIGURATION_1,
		ST25R3916_REG_CORRELATOR_CONFIGURATION_2,
		ST25R3916_REG_AUXILIARY_MODULATION_SETTING,
		ST25R3916_REG_RESISTIVE_AM_MODULATION,
		ST25R3916_REG_REGULATOR_DISPLAY,
		ST25R3916_REG_AWS_CONFIG_1,
		ST25R3916_REG_AWS_CONFIG_2,
	};
	uint8_t b[ARRAY_SIZE(b_regs)] = {0U};
	size_t nb = ARRAY_SIZE(b_regs);

	if (!IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL_DBG)) {
		return;
	}
	if (cfg->ic_type != ST25R3916_IC_TYPE_ST25R3916B) {
		/* No AWS registers on the ST25R3916 (DS12484 Table 18). */
		nb -= 2U;
	}
	if (st25r3916_reg_read_burst(dev, SETUP_LOG_REG_FIRST, a, sizeof(a)) != 0) {
		LOG_DBG("NFC-%s setup: read back failed", tech);
		return;
	}
	for (size_t i = 0; i < nb; i++) {
		if (st25r3916_reg_read(dev, b_regs[i], &b[i]) != 0) {
			LOG_DBG("NFC-%s setup: read back failed", tech);
			return;
		}
	}
	LOG_DBG("NFC-%s setup: A00-A09 %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x", tech,
		a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9]);
	LOG_DBG("NFC-%s setup: A0A-A12 %02x %02x %02x %02x %02x %02x %02x %02x %02x", tech, a[10],
		a[11], a[12], a[13], a[14], a[15], a[16], a[17], a[18]);
	LOG_DBG("NFC-%s setup: A28 %02x B06 %02x B0C %02x B0D %02x B28 %02x B2A %02x B2C %02x "
		"B2E %02x B2F %02x",
		tech, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8]);
}

/*
 * After an NFC-B or NFC-V frame: the outcome, the interrupts still collected
 * (I_rxs among them: the frame waits for I_rxe or I_nre only), the RSSI
 * display (peak hold while rx_on is high, DS13541 section 4.2.2, "RSSI"),
 * the gain reduction state and the FIFO status. Named values only.
 */
static void frame_log(const struct device *dev, const char *tech, int result)
{
	uint8_t rssi = 0U;
	uint8_t gain = 0U;
	uint8_t st[2] = {0U, 0U};
	uint32_t left = 0U;

	if (!IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL_DBG)) {
		return;
	}
	(void)st25r3916_irq_poll(dev, UINT32_MAX, &left);
	(void)st25r3916_reg_read(dev, ST25R3916_REG_RSSI_DISPLAY, &rssi);
	(void)st25r3916_reg_read(dev, ST25R3916_REG_GAIN_REDUCTION_STATE, &gain);
	(void)st25r3916_reg_read_burst(dev, ST25R3916_REG_FIFO_STATUS_1, st, sizeof(st));
	LOG_DBG("NFC-%s frame: result %d, irq left 0x%08x, rssi am %u pm %u, gain 0x%02x, "
		"fifo1 0x%02x fifo2 0x%02x",
		tech, result, (unsigned int)left,
		(unsigned int)FIELD_GET(ST25R3916_FIELD_RSSI_AM, rssi),
		(unsigned int)FIELD_GET(ST25R3916_FIELD_RSSI_PM, rssi), gain, st[0], st[1]);
	if ((result != 0) && (st[0] != 0U)) {
		/* What a damaged or unfinished answer left in the FIFO, at most 16 bytes. */
		uint8_t fifo[16];
		size_t n = MIN((size_t)st[0], sizeof(fifo));

		if (st25r3916_fifo_read(dev, fifo, n) == 0) {
			LOG_HEXDUMP_DBG(fifo, n, "FIFO left");
		}
	}
}

static uint8_t poll_mode_value(uint8_t om, bool am)
{
	return FIELD_PREP(ST25R3916_FIELD_OM, om) | (am ? ST25R3916_BIT_TR_AM : 0U);
}

/*
 * Mode definition and Bit rate definition, then the technology's settings:
 * - NFC-B: ISO14443B, AM (the 10 % ASK of Digital 2.3 section 7.1), fc/128
 *   both ways; ISO14443B settings 1 at its reset value (SoF 10 etu low and
 *   2 etu high, EoF 10 etu, no EGT: Table 29/30; 10 etu of 128/fc is the
 *   1280/fc lower end of tB,POLL,S,1 and tB,POLL,E, Digital 2.3 Reqs
 *   7.1.3.1, Table 110), ISO14443B and FeliCa settings at 0 (SoF and EoF
 *   expected from the card, Table 30/31).
 * - NFC-F: FeliCa, AM (Digital 2.3 section 8.1), fc/64 or fc/32 both ways;
 *   preamble 48 bits (f_p 00b, the chip's shortest, Table 30/31; CHOSEN,
 *   not checked against a document: Digital 2.3 Req 8.3.1.2 fixes the SoF
 *   B24Dh, which the chip sends as its Sync bytes).
 * - NFC-V: Sub-carrier stream, OOK (Req 9.1.1.3), the stream mode
 *   definition above; modulation pulse 128/fc (p_len 0000b, DS13541
 *   Table 29 column fc), the correlator (dis_corr 0, Table 37/38, the row
 *   for scf 01b and scp 11b), corr_s8 set for the 424 kHz sub-carrier
 *   (Table 47); cleared for NFC-B and NFC-F.
 * The Mode definition register takes a write only while the oscillator is
 * stable (Table 22/23 note 1); the device is resumed.
 */
int st25r3916_poll_setup(const struct device *dev, enum st25r3916_poll_tech tech)
{
	uint8_t regs[2];
	uint8_t rate;
	int ret;

	switch (tech) {
	case ST25R3916_POLL_B:
		regs[0] = poll_mode_value(ST_OM_ISO14443B, true);
		rate = ST25R3916_RATE_FC_128;
		break;
	case ST25R3916_POLL_F212:
		regs[0] = poll_mode_value(ST_OM_FELICA, true);
		rate = ST_RATE_FC_64;
		break;
	case ST25R3916_POLL_F424:
		regs[0] = poll_mode_value(ST_OM_FELICA, true);
		rate = ST_RATE_FC_32;
		break;
	case ST25R3916_POLL_V:
		regs[0] = poll_mode_value(ST_OM_SUBC_STRM, false);
		rate = ST25R3916_RATE_FC_128;
		break;
	default:
		return -EINVAL;
	}
	regs[1] = FIELD_PREP(ST25R3916_FIELD_TX_RATE, rate) |
		  FIELD_PREP(ST25R3916_FIELD_RX_RATE, rate);

	ret = st25r3916_reg_write_burst(dev, ST25R3916_REG_MODE_DEFINITION, regs, sizeof(regs));
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_reg_write(dev, ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS, 0U);
	if (ret < 0) {
		return ret;
	}

	/*
	 * corr_s8: "must be set to 1 for 424 kHz subcarrier stream mode", 0
	 * for all other standards (DS12484 and DS13541 Table 47); corr_s9 at
	 * its reset value 0.
	 */
	ret = st25r3916_reg_write(dev, ST25R3916_REG_CORRELATOR_CONFIGURATION_2,
				  (tech == ST25R3916_POLL_V) ? ST25R3916_BIT_CORR_S8 : 0U);
	if (ret < 0) {
		return ret;
	}

	if (tech == ST25R3916_POLL_B) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_ISO14443B_SETTINGS_1, 0U);
		if (ret == 0) {
			ret = st25r3916_reg_write(dev, ST25R3916_REG_ISO14443B_AND_FELICA_SETTINGS,
						  0U);
		}
	} else if (tech == ST25R3916_POLL_V) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_STREAM_MODE_DEFINITION,
					  FIELD_PREP(ST25R3916_FIELD_SCF, ST_V_SCF) |
						  FIELD_PREP(ST25R3916_FIELD_SCP, ST_V_SCP) |
						  FIELD_PREP(ST25R3916_FIELD_STX, ST_V_STX));
	} else {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_ISO14443B_AND_FELICA_SETTINGS, 0U);
	}
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_irq_set_enabled(dev, POLL_IRQS);
	if ((ret == 0) && (tech == ST25R3916_POLL_V)) {
		setup_log(dev, "V");
	}

	return ret;
}

/* The technology the chip is set up for, from Mode and Bit rate definition. */
static int poll_kind_read(const struct device *dev, enum poll_kind *kind)
{
	uint8_t regs[2];
	unsigned int om;
	int ret;

	ret = st25r3916_reg_read_burst(dev, ST25R3916_REG_MODE_DEFINITION, regs, sizeof(regs));
	if (ret < 0) {
		return ret;
	}

	om = FIELD_GET(ST25R3916_FIELD_OM, regs[0]);
	if ((regs[0] & ST25R3916_BIT_TARG) != 0U) {
		*kind = POLL_KIND_NONE;
	} else if (om == ST_OM_ISO14443B) {
		*kind = POLL_KIND_B;
	} else if (om == ST_OM_FELICA) {
		*kind = POLL_KIND_F;
	} else if (om == ST_OM_SUBC_STRM) {
		*kind = POLL_KIND_V;
	} else {
		*kind = POLL_KIND_NONE;
	}

	return 0;
}

/* CRC_V over @p len bytes (Digital 2.3 Req 9.4.1.3; ISO/IEC 15693-3:2019 Annex C). */
static uint16_t crc_v(const uint8_t *buf, size_t len)
{
	uint16_t crc = ST_CRC_V_PRESET;

	for (size_t i = 0; i < len; i++) {
		crc ^= buf[i];
		for (unsigned int b = 0; b < 8U; b++) {
			crc = ((crc & 1U) != 0U) ? (uint16_t)((crc >> 1) ^ ST_CRC_V_POLY)
						 : (uint16_t)(crc >> 1);
		}
	}

	return (uint16_t)~crc;
}

/* CRC_F over @p len bytes. */
static uint16_t crc_f(const uint8_t *buf, size_t len)
{
	uint16_t crc = ST_CRC_F_PRESET;

	for (size_t i = 0; i < len; i++) {
		crc ^= (uint16_t)((uint16_t)buf[i] << 8);
		for (unsigned int b = 0; b < 8U; b++) {
			crc = ((crc & 0x8000U) != 0U) ? (uint16_t)((crc << 1) ^ ST_CRC_F_POLY)
						      : (uint16_t)(crc << 1);
		}
	}

	return crc;
}

static void stream_set(uint8_t *fifo, size_t bit)
{
	fifo[bit / 8U] |= (uint8_t)BIT(bit % 8U);
}

/*
 * Code @p len bytes (with their EoD, if any) as an NFC-V Standard Frame, or
 * an Isolated EoF Frame with @p len 0, into @p fifo; returns the stream bits.
 */
static size_t v_code(const uint8_t *data, size_t len, bool eof_only, uint8_t *fifo)
{
	size_t bit = 0;

	if (!eof_only) {
		stream_set(fifo, ST_V_SOF_PAUSE_A);
		stream_set(fifo, ST_V_SOF_PAUSE_B);
		bit = ST_V_SOF_STEPS;
		for (size_t i = 0; i < len; i++) {
			for (unsigned int c = 0; c < 4U; c++) {
				unsigned int v = (data[i] >> (2U * c)) & 3U;

				stream_set(fifo, bit + 2U * v + 1U);
				bit += ST_V_COUPLE_STEPS;
			}
		}
	}
	stream_set(fifo, bit + ST_V_EOF_PAUSE);

	return bit + ST_V_EOF_STEPS;
}

static bool stream_get(const uint8_t *fifo, size_t bit)
{
	return (fifo[bit / 8U] & BIT(bit % 8U)) != 0U;
}

/*
 * Decode an NFC-V answer from @p bits report periods at @p fifo (header
 * comment for the reading). Writes the bytes to @p out, at most @p cap.
 * Returns the byte count, -EBADMSG with @p damage and @p coll_bit set, or
 * -EMSGSIZE.
 */
static int v_decode(const uint8_t *fifo, size_t bits, uint8_t *out, size_t cap, uint8_t *damage,
		    uint16_t *coll_bit)
{
	size_t pos = 0;
	size_t nbits = 0;
	bool collided = false;

	while ((pos < bits) && !stream_get(fifo, pos)) {
		pos++;
	}
	for (unsigned int i = 0; i < ST_V_RX_SOF_LOADED; i++) {
		if ((pos >= bits) || !stream_get(fifo, pos)) {
			*damage = ST25R3916_NFCA_DAMAGE_FRAMING;
			return -EBADMSG;
		}
		pos++;
	}
	/* The SoF's pattern G. */
	if ((pos + 2U > bits) || stream_get(fifo, pos) || !stream_get(fifo, pos + 1U)) {
		*damage = ST25R3916_NFCA_DAMAGE_FRAMING;
		return -EBADMSG;
	}
	pos += 2U;

	for (;;) {
		bool first;
		bool second;

		if ((nbits % 8U) == 0U) {
			bool eof = pos + ST_V_RX_EOF_LEN <= bits;

			for (unsigned int i = 0; eof && (i < ST_V_RX_EOF_LEN); i++) {
				eof = stream_get(fifo, pos + i) == (v_rx_eof[i] != 0U);
			}
			if (eof) {
				break;
			}
		}
		if (pos + 2U > bits) {
			/* No EoF before the end of the stream. */
			*damage = ST25R3916_NFCA_DAMAGE_FRAMING;
			return -EBADMSG;
		}
		first = stream_get(fifo, pos);
		second = stream_get(fifo, pos + 1U);
		pos += 2U;
		if (first == second) {
			if (!collided) {
				*coll_bit = (uint16_t)nbits;
			}
			collided = true;
		}
		if ((nbits / 8U) >= cap) {
			return -EMSGSIZE;
		}
		if ((nbits % 8U) == 0U) {
			out[nbits / 8U] = 0U;
		}
		/* Pattern G, unloaded then loaded, is a 1 (Req 9.1.2.5); bit 0 first (Req 9.3.1.6).
		 */
		if (second && !first) {
			out[nbits / 8U] |= (uint8_t)BIT(nbits % 8U);
		}
		nbits++;
	}

	if (collided) {
		*damage = ST25R3916_NFCA_DAMAGE_COLLISION;
		return -EBADMSG;
	}
	if (nbits == 0U) {
		*damage = ST25R3916_NFCA_DAMAGE_FRAMING;
		return -EBADMSG;
	}

	return (int)nbits / 8;
}

static int timers_choose(uint32_t fc, uint32_t detect_fc, uint32_t mask_fc, struct poll_timers *t)
{
	uint32_t timer_fc;
	uint32_t count;

	if ((fc == 0U) || (fc > ST25R3916_NFCA_NO_RESPONSE_FC_MAX)) {
		return -EINVAL;
	}
	timer_fc = (uint32_t)MIN((uint64_t)fc + detect_fc, (uint64_t)UINT32_MAX);

	count = DIV_ROUND_UP(timer_fc, ST25R3916_NRT_STEP_FC);
	if (count <= NRT_COUNT_MAX) {
		t->nrt = (uint16_t)count;
		t->long_step = false;
	} else {
		count = DIV_ROUND_UP(timer_fc, ST25R3916_NRT_STEP_LONG_FC);
		t->nrt = (uint16_t)MIN(count, NRT_COUNT_MAX);
		t->long_step = true;
	}
	t->nrt_fc = (uint64_t)t->nrt *
		    (t->long_step ? ST25R3916_NRT_STEP_LONG_FC : ST25R3916_NRT_STEP_FC);
	t->mrt = (uint8_t)(mask_fc / ST25R3916_NFCA_MASK_RX_STEP_FC);

	return 0;
}

static k_timeout_t poll_bound(uint64_t fc)
{
	uint64_t us = DIV_ROUND_UP(fc * USEC_PER_SEC, (uint64_t)ST25R3916_FC_HZ);

	return K_USEC((int64_t)(us + POLL_WAIT_MARGIN_US));
}

static int frame_check(const struct st25r3916_poll_frame *frame, enum poll_kind kind)
{
	bool eof_only = (frame->flags & ST25R3916_POLL_V_EOF_ONLY) != 0U;
	bool no_rx = (frame->flags & ST25R3916_POLL_NO_RX) != 0U;

	if ((kind == POLL_KIND_NONE) || ((frame->flags & ~POLL_FLAGS_ALL) != 0U)) {
		return -EINVAL;
	}
	if (eof_only) {
		if ((kind != POLL_KIND_V) || ((frame->flags & ST25R3916_POLL_TX_CRC) != 0U)) {
			return -EINVAL;
		}
	} else if ((frame->tx == NULL) || (frame->tx_len == 0U)) {
		return -EINVAL;
	} else {
		/* A frame with data: checked below. */
	}
	if (!no_rx && ((frame->rx == NULL) || (frame->rx_cap == 0U))) {
		return -EINVAL;
	}
	if (!no_rx && ((frame->no_response_fc == 0U) ||
		       (frame->no_response_fc > ST25R3916_NFCA_NO_RESPONSE_FC_MAX))) {
		return -EINVAL;
	}
	if (kind == POLL_KIND_V) {
		size_t len = frame->tx_len +
			     (((frame->flags & ST25R3916_POLL_TX_CRC) != 0U) ? POLL_CRC_LEN : 0U);

		if (!eof_only && (len > ST_V_FRAME_MAX)) {
			return -EMSGSIZE;
		}
	} else if (kind == POLL_KIND_F) {
		/* NFC-F goes through the frame image, CRC_F included. */
		if (frame->tx_len + POLL_CRC_LEN > ST25R3916_FRAME_IMAGE_SIZE) {
			return -EMSGSIZE;
		}
	} else if (frame->tx_len > ST25R3916_FIFO_SIZE) {
		/* NFC-B is loaded from the caller's buffer. */
		return -EMSGSIZE;
	} else {
		/* NFC-B within the FIFO. */
	}

	return 0;
}

static int tx_length_write(const struct device *dev, size_t bits)
{
	uint8_t regs[2];
	size_t bytes = bits / 8U;

	regs[0] = (uint8_t)(bytes / NTX_REG2_SPAN);
	regs[1] = FIELD_PREP(ST25R3916_FIELD_NTX, bytes % NTX_REG2_SPAN) |
		  FIELD_PREP(ST25R3916_FIELD_NBTX, bits % 8U);

	return st25r3916_reg_write_burst(dev, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1, regs,
					 sizeof(regs));
}

/*
 * Stop all activities (and the interrupt service's record), Reset RX gain,
 * the Mask receive timer, the No-response timer and its control (no EMV
 * mode, the step chosen), and the Auxiliary definition: no_crc_rx unless
 * the chip checks the EoD (NFC-B with RX_CRC; never for NFC-F and NFC-V),
 * the correlator (DS12484 Tables 36, 37; DS13541 Tables 37, 38).
 */
static int frame_prepare(const struct device *dev, const struct st25r3916_poll_frame *frame,
			 enum poll_kind kind, const struct poll_timers *t)
{
	uint8_t regs[4];
	bool chip_crc = (kind == POLL_KIND_B) && ((frame->flags & ST25R3916_POLL_RX_CRC) != 0U);
	int ret;

	ret = st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	if (ret == 0) {
		ret = st25r3916_irq_clear(dev);
	}
	if (ret == 0) {
		ret = st25r3916_cmd(dev, ST25R3916_CMD_RESET_RX_GAIN);
	}
	if (ret < 0) {
		return ret;
	}

	regs[0] = t->mrt;
	sys_put_be16(t->nrt, &regs[1]);
	regs[3] = t->long_step ? ST25R3916_BIT_NRT_STEP : 0U;
	ret = st25r3916_reg_write_burst(dev, ST25R3916_REG_MASK_RECEIVE_TIMER, regs, sizeof(regs));
	if (ret < 0) {
		return ret;
	}

	return st25r3916_reg_write(dev, ST25R3916_REG_AUXILIARY_DEFINITION,
				   chip_crc ? 0U : ST25R3916_BIT_NO_CRC_RX);
}

/* The FIFO image of a frame and its bit count. */
static int frame_load(const struct device *dev, const struct st25r3916_poll_frame *frame,
		      enum poll_kind kind, uint8_t *img, size_t *bits, uint8_t *cmd)
{
	bool tx_crc = (frame->flags & ST25R3916_POLL_TX_CRC) != 0U;
	const uint8_t *src = frame->tx;
	size_t len = frame->tx_len;
	int ret;

	if (kind == POLL_KIND_V) {
		uint8_t data[ST_V_FRAME_MAX];
		bool eof_only = (frame->flags & ST25R3916_POLL_V_EOF_ONLY) != 0U;

		if (eof_only) {
			len = 0U;
		} else {
			(void)memcpy(data, frame->tx, len);
		}
		if (tx_crc) {
			sys_put_le16(crc_v(data, len), &data[len]);
			len += POLL_CRC_LEN;
		}
		(void)memset(img, 0, ST25R3916_FRAME_IMAGE_SIZE);
		*bits = v_code(data, len, eof_only, img);
		src = img;
		len = DIV_ROUND_UP(*bits, 8U);
		/* For the stream-mode probe on the bench: the steps as coded. */
		LOG_HEXDUMP_DBG(img, len, "NFC-V stream sent");
		*cmd = ST25R3916_CMD_TRANSMIT_WITHOUT_CRC;
	} else if (kind == POLL_KIND_F) {
		(void)memcpy(img, frame->tx, len);
		if (tx_crc) {
			sys_put_be16(crc_f(img, len), &img[len]);
			len += POLL_CRC_LEN;
		}
		src = img;
		*bits = len * 8U;
		*cmd = ST25R3916_CMD_TRANSMIT_WITHOUT_CRC;
	} else {
		*bits = len * 8U;
		*cmd = tx_crc ? ST25R3916_CMD_TRANSMIT_WITH_CRC
			      : ST25R3916_CMD_TRANSMIT_WITHOUT_CRC;
	}

	ret = st25r3916_cmd(dev, ST25R3916_CMD_CLEAR_FIFO);
	if (ret == 0) {
		ret = tx_length_write(dev, *bits);
	}
	if (ret == 0) {
		ret = st25r3916_fifo_load(dev, src, len);
	}

	return ret;
}

static int frame_cancel(const struct device *dev)
{
	(void)st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);

	return -ECANCELED;
}

/* As st25r3916_rf.c rx_wait(): I_rxe or I_nre, then the reports. */
static int rx_wait(const struct device *dev, enum poll_kind kind, const struct poll_timers *t,
		   uint32_t *reports)
{
	uint64_t per_byte = (kind == POLL_KIND_V) ? POLL_V_RX_BYTE_FC : POLL_BYTE_BOUND_FC;
	uint64_t bound_fc = t->nrt_fc + (uint64_t)ST25R3916_FIFO_SIZE * per_byte;
	uint32_t seen;
	int ret;

	ret = st25r3916_irq_wait_abortable(dev, ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE,
					   poll_bound(bound_fc), &seen);
	if (ret == -EAGAIN) {
		ret = st25r3916_irq_poll(dev,
					 ST25R3916_IRQ_RXS | ST25R3916_IRQ_RXE | ST25R3916_IRQ_NRE |
						 POLL_RX_REPORTS,
					 &seen);
		if (ret < 0) {
			return ret;
		}
		LOG_DBG("%s: no end of reception in its bound, irq 0x%08x", dev->name,
			(unsigned int)seen);
		if ((seen & ST25R3916_IRQ_NRE) != 0U) {
			return -ETIMEDOUT;
		}
		if (seen != 0U) {
			return -EBADMSG;
		}
		LOG_ERR("%s: no end of reception in time", dev->name);
		return -EIO;
	}
	if (ret < 0) {
		return ret;
	}
	if ((seen & ST25R3916_IRQ_NRE) != 0U) {
		return -ETIMEDOUT;
	}

	ret = st25r3916_irq_wait(dev, POLL_RX_REPORTS, K_NO_WAIT, reports);
	if (ret == -EAGAIN) {
		*reports = 0U;
		return 0;
	}

	return ret;
}

/* The answer from the FIFO, checked (B, F: the chip's reports; V: the decoder). */
static int answer_read(const struct device *dev, struct st25r3916_poll_frame *frame,
		       enum poll_kind kind, uint32_t reports, uint8_t *img, uint8_t *dec)
{
	bool rx_crc = (frame->flags & ST25R3916_POLL_RX_CRC) != 0U;
	uint8_t st[2];
	size_t count;
	size_t len;
	int ret;

	ret = st25r3916_reg_read_burst(dev, ST25R3916_REG_FIFO_STATUS_1, st, sizeof(st));
	if (ret < 0) {
		return ret;
	}
	if ((st[1] & ST25R3916_BIT_FIFO_OVR) != 0U) {
		return -EMSGSIZE;
	}
	if ((st[1] & ST25R3916_BIT_FIFO_UNF) != 0U) {
		LOG_ERR("%s: FIFO underflow (status 2 0x%02x)", dev->name, st[1]);
		return -EIO;
	}
	count = ((size_t)FIELD_GET(ST25R3916_FIELD_FIFO_B_9_8, st[1]) << 8) | st[0];
	if (count > ST25R3916_FIFO_SIZE) {
		return -EIO;
	}

	if (kind == POLL_KIND_V) {
		size_t bits = count * 8U;
		uint8_t lb = FIELD_GET(ST25R3916_FIELD_FIFO_LB, st[1]);
		int n;

		if (count == 0U) {
			frame->damage = ST25R3916_NFCA_DAMAGE_FRAMING;
			return -EBADMSG;
		}
		if (lb != 0U) {
			bits = (count - 1U) * 8U + lb;
		}
		if (count > ST25R3916_FRAME_IMAGE_SIZE) {
			/* More stream than the frame image holds: no frame of this chip layer. */
			return -EMSGSIZE;
		}
		ret = st25r3916_fifo_read(dev, img, count);
		if (ret < 0) {
			return ret;
		}
		/* For the stream-mode probe on the bench: the periods as received. */
		LOG_DBG("NFC-V stream received: %u bytes, last %u bits", (unsigned int)count, lb);
		LOG_HEXDUMP_DBG(img, count, "NFC-V stream received");
		n = v_decode(img, bits, dec, ST_V_FRAME_MAX, &frame->damage, &frame->coll_bit);
		if (n < 0) {
			return n;
		}
		len = (size_t)n;
		if (rx_crc) {
			if ((len <= POLL_CRC_LEN) || (crc_v(dec, len - POLL_CRC_LEN) !=
						      sys_get_le16(&dec[len - POLL_CRC_LEN]))) {
				frame->damage = ST25R3916_NFCA_DAMAGE_CRC;
				return -EBADMSG;
			}
			len -= POLL_CRC_LEN;
		}
		if (len > frame->rx_cap) {
			return -EMSGSIZE;
		}
		(void)memcpy(frame->rx, dec, len);
		frame->rx_len = len;
		return 0;
	}

	{
		uint8_t bad = 0U;

		if ((reports & ST25R3916_IRQ_ERR1) != 0U) {
			bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
		}
		if ((reports & ST25R3916_IRQ_COL) != 0U) {
			bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_COLLISION;
		}
		if (rx_crc && ((reports & ST25R3916_IRQ_CRC) != 0U)) {
			bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_CRC;
		}
		if ((count == 0U) || (FIELD_GET(ST25R3916_FIELD_FIFO_LB, st[1]) != 0U) ||
		    (rx_crc && (count <= POLL_CRC_LEN))) {
			bad |= (uint8_t)ST25R3916_NFCA_DAMAGE_FRAMING;
		}
		if (bad != 0U) {
			frame->damage = bad;
			return -EBADMSG;
		}
	}

	/*
	 * CHOSEN: the chip leaves the received EoD in the FIFO after the data,
	 * as for NFC-A (st25r3916_rf.c), and for NFC-F every byte after the
	 * Sync bytes: LEN, the payload, CRC_F. NFC-F: LEN must be the length
	 * of LEN and the payload (Digital 2.3 Reqs 8.4.1.2, 8.4.1.3), else a
	 * framing error (rf.h, NFCS_RF_RX_FRAMING_ERR).
	 */
	len = rx_crc ? (count - POLL_CRC_LEN) : count;
	if (kind == POLL_KIND_F) {
		if (count > ST25R3916_FRAME_IMAGE_SIZE) {
			return -EMSGSIZE;
		}
		ret = st25r3916_fifo_read(dev, img, count);
		if (ret < 0) {
			return ret;
		}
		if (rx_crc && (crc_f(img, len) != sys_get_be16(&img[len]))) {
			frame->damage = ST25R3916_NFCA_DAMAGE_CRC;
			return -EBADMSG;
		}
		if (rx_crc && (img[0] != len)) {
			frame->damage = ST25R3916_NFCA_DAMAGE_FRAMING;
			return -EBADMSG;
		}
		if (len > frame->rx_cap) {
			return -EMSGSIZE;
		}
		(void)memcpy(frame->rx, img, len);
		frame->rx_len = len;
		return 0;
	}
	if (len > frame->rx_cap) {
		return -EMSGSIZE;
	}
	ret = st25r3916_fifo_read(dev, frame->rx, len);
	if (ret == 0) {
		frame->rx_len = len;
	}

	return ret;
}

int st25r3916_poll_transceive(const struct device *dev, struct st25r3916_poll_frame *frame)
{
	struct st25r3916_data *data = dev->data;
	uint8_t *img = data->image;
	struct poll_timers t;
	enum poll_kind kind;
	uint32_t reports = 0U;
	size_t bits = 0U;
	uint8_t cmd = 0U;
	uint32_t seen;
	bool no_rx;
	int ret;

	if (frame == NULL) {
		return -EINVAL;
	}
	no_rx = (frame->flags & ST25R3916_POLL_NO_RX) != 0U;

	ret = poll_kind_read(dev, &kind);
	if (ret < 0) {
		return ret;
	}
	ret = frame_check(frame, kind);
	if (ret < 0) {
		return ret;
	}
	ret = timers_choose(no_rx ? 1U : frame->no_response_fc,
			    (kind == POLL_KIND_V)   ? ST_V_RX_START_DETECT_FC
			    : (kind == POLL_KIND_B) ? ST_B_RX_START_DETECT_FC
						    : ST_F_RX_START_DETECT_FC,
			    (kind == POLL_KIND_V) ? ST_V_MASK_RX_FC : ST_BF_MASK_RX_FC, &t);
	if (ret < 0) {
		return ret;
	}

	ret = frame_prepare(dev, frame, kind, &t);
	if (ret == 0) {
		ret = frame_load(dev, frame, kind, img, &bits, &cmd);
	}
	if ((ret == 0) && (kind == POLL_KIND_B)) {
		/* For the NFC-B reading on the bench: the registers as the frame goes out. */
		setup_log(dev, "B");
	}
	if (ret == 0) {
		ret = st25r3916_cmd(dev, cmd);
	}
	if (ret < 0) {
		return ret;
	}

	ret = st25r3916_irq_wait_abortable(
		dev, ST25R3916_IRQ_TXE,
		poll_bound((uint64_t)(DIV_ROUND_UP(bits, 8U) + POLL_CRC_LEN) * POLL_BYTE_BOUND_FC),
		&seen);
	if (ret == -ECANCELED) {
		return frame_cancel(dev);
	}
	if (ret == -EAGAIN) {
		LOG_ERR("%s: no end of transmission in time", dev->name);
		return -EIO;
	}
	if (ret < 0) {
		return ret;
	}
	if (no_rx) {
		frame->rx_len = 0U;
		return 0;
	}

	ret = rx_wait(dev, kind, &t, &reports);
	if (ret == 0) {
		ret = answer_read(dev, frame, kind, reports, img, data->poll_dec);
	} else if (ret == -EBADMSG) {
		frame->damage = ST25R3916_NFCA_DAMAGE_FRAMING;
	} else {
		/* Any other error leaves the damage as it is. */
	}
	if (ret == -ECANCELED) {
		return frame_cancel(dev);
	}
	if (kind == POLL_KIND_V) {
		frame_log(dev, "V", ret);
	} else if (kind == POLL_KIND_B) {
		LOG_DBG("NFC-B frame: reports 0x%08x", (unsigned int)reports);
		frame_log(dev, "B", ret);
	} else {
		/* NFC-F frames are not logged here. */
	}

	return ret;
}
