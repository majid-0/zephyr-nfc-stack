/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2.1, 4.2.10, 4.2.14 (listen mode, PT
 *          memory Table 7, B Table 8), 4.3.1, 4.4.3, 4.4.4, 4.4.6, Tables 13 (B 14), 21 (B 22),
 *          22 to 26 (B 23 to 27), 27 (B 28), 32 (B 33), 36 (B 37), 61 to 71, 80; NFC Forum
 *          Digital Protocol 2.3 (2021-08-03) section 6.8.2 (Table 20, cascade bit)
 */

/*
 * The ST25R3916 and ST25R3916B as an NFC-A passive target at 106 kbit/s.
 *
 * Section numbers are the same in both datasheets unless a DS13541 number is
 * given; table numbers are DS12484 first, then DS13541 ("B").
 *
 * The sequence:
 * - Set-up (st25r3916_listen_setup_a()): Operation control back to en alone,
 *   so the receiver, the field and the detector are off; then Mode definition
 *   targ 1, om 0001b, ISO14443A passive target (Table 24, B 25), no AM, no
 *   automatic response field (Table 22, B 23); Bit rate definition 00h,
 *   fc/128 both ways (Tables 25, 26, B 26, 27); ISO14443A settings 00h
 *   (Table 27, B 28: no_tx_par and no_rx_par are for reader modes only,
 *   antcl 0 "for all other frames and modes"); NFCIP-1 passive target
 *   definition (Table 32, B 33): fdel 2, the setting the table says "is
 *   expected to be a good setting" (CHOSEN from that sentence; the best value
 *   depends on filter and antenna, a bench point), AP2P frame recognition
 *   off (passive only), the automatic SENSF_RES off (NFC-A only), the
 *   automatic NFC-A anticollision on.
 * - The Passive target modulation register is not written: ptm_res and
 *   pt_res must be set before the Mode definition register selects passive
 *   target mode (Table 80), and depend on the antenna; the chip's reset
 *   values stay, as the reader side leaves its antenna registers (the
 *   public header). TUNE ON THE BENCH.
 * - Start (st25r3916_listen_start_a()): the NFC-A area of the passive target
 *   memory, 15 bytes from location 0 (Table 7, B 8): NFCID1 at 0 to 6,
 *   SENS_RES at 10 and 11, SELR_L1 at 12, SELR_L2 at 13, 14 RFU. ASSUMED:
 *   location 10 holds SENS_RES byte 1 (the first on air) and 11 byte 2; the
 *   table names them "SENS_RES2:1", which reads either way. For a 7-byte
 *   NFCID1 SELR_L1 is SEL_RES with the cascade bit (b3, Digital 2.3 Table
 *   20) set, SELR_L2 SEL_RES; for 4 bytes SELR_L1 is SEL_RES (ASSUMED: the
 *   chip sends the stored byte as it is). nfc_id in the Auxiliary
 *   definition register gives the size (Table 36, B 37); no_crc_rx 0, so the
 *   chip checks the CRC of the frames it receives. Then Operation control:
 *   en, rx_en and en_fd_c 11b, and NOT tx_en. en_fd_c 11b "must be used in
 *   ... Passive target modes" (Table 21, B 22). Target communication runs
 *   with en and rx_en (section 4.2.14, Low power field detection: the host
 *   confirms by "setting en and rx_en option bits"). With tx_en set in
 *   passive target mode "the pt_res setting is used to generate the RF
 *   field" (Table 24 note 2, B Table 25): the chip drives a carrier of its
 *   own. Seen on the bench, 2026-11-24, nrf54lm20dk with an ST25R3916B and a
 *   PN7160 on stacked antennas: with tx_en set the PN7160 found neither the
 *   emulated tag nor a real NTAG lying on the stack, and the ST25R3916B saw
 *   no field (no I_eon) in 10 s, two runs. The load modulation needs no
 *   tx_en: the TX driver modulates "when extracted clock is available
 *   (during PT data transmission, including FDT)" (section 2.2.1, DS13541
 *   wording).
 * - Events (Tables 63 to 65): I_eon and I_eof from the field detector, I_wu_a
 *   and I_wu_a* when the chip reaches ACTIVE or ACTIVE*, I_rxe for a frame
 *   after that with I_crc, I_par and I_err1 for damage. I_rxe_pta ("the
 *   device is handling the response", Table 65) and I_rxs are masked:
 *   nothing waits for them.
 * - A frame (st25r3916_listen_read()): FIFO status 1 and 2 (Tables 66, 67),
 *   then the bytes as received; the CRC bytes stay in the FIFO, as they do
 *   in reader mode (ASSUMED in target mode too; section 2.2.13 removes the
 *   parity bits only).
 * - An answer (st25r3916_listen_send()): Clear FIFO, the number of bytes and
 *   bits (Tables 70, 71), the FIFO, then Transmit with or without CRC
 *   (section 4.4.4); a partial last byte, for a 4-bit ACK or NACK, goes out
 *   without CRC and without a parity bit (Table 71 and its note 2: short
 *   frames "only work for ISO-A/B using the command Transmit without CRC").
 *   No Stop all activities before it: in passive target mode the frame
 *   follows a received one and the datasheets name no such step (4.2.13 is
 *   the reader's sequence). The chip places the answer: "Nominal FDT time is
 *   produced in logic" (Table 32, B 33). Where it is placed when the host
 *   loads it late the datasheets do not say: a bench point.
 * - Next state (st25r3916_listen_go()): Unmask receive data, which "prepares
 *   the RX decoders for a new data reception" when no transmission is planned
 *   (section 4.4.6); Go to sense and Go to sleep (Table 13, B 14), with which
 *   "the host influence[s] the passive target states" (section 4.2.14).
 */

#include <errno.h>
#include <string.h>

#include <zephyr/logging/log.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* om of ISO14443A passive target mode. DS12484 Table 24; DS13541 Table 25. */
#define OM_PT_ISO14443A 1U

/* en_fd_c 11b: the field detector switched automatically. DS12484 Table 21; DS13541 Table 22. */
#define FD_AUTO 3U

/* nfc_id: 4 and 7 bytes. DS12484 Table 36; DS13541 Table 37. */
#define NFC_ID_4 0U
#define NFC_ID_7 1U

/* fdel 2: "expected to be a good setting". DS12484 Table 32; DS13541 Table 33. */
#define FDEL_CHOSEN 2U

/* Passive target memory, NFC-A area. DS12484 Table 7; DS13541 Table 8. */
#define PT_SENS    10U
#define PT_SELR_L1 12U
#define PT_SELR_L2 13U

/* Cascade bit b3 of SEL_RES: NFCID1 not complete. Digital 2.3 Table 20. */
#define SEL_RES_CASCADE BIT(2)

/* The ntx bits in register 2. DS12484 and DS13541 Tables 70 and 71. */
#define NTX_REG2_SPAN (FIELD_GET(ST25R3916_FIELD_NTX, ST25R3916_FIELD_NTX) + 1U)

/*
 * Bound on the wait for I_txe: 2048/fc a byte with room for a CRC, and 10 ms
 * for SPI and scheduling. CHOSEN, as the reader side's bound.
 */
#define BYTE_BOUND_FC 2048U
#define MARGIN_US     10000U

#define LISTEN_DAMAGE (ST25R3916_IRQ_CRC | ST25R3916_IRQ_PAR | ST25R3916_IRQ_ERR1)
#define IRQ_EON       ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_EON)
#define IRQ_EOF       ST25R3916_IRQ_TIMER_NFC(ST25R3916_BIT_I_EOF)
#define IRQ_WU_A      ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_A)
#define IRQ_WU_A_STAR ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_A_STAR)

/* What a wait takes; the end of transmission is waited for by st25r3916_listen_send() alone. */
#define LISTEN_EVENTS                                                                              \
	(IRQ_EON | IRQ_EOF | IRQ_WU_A | IRQ_WU_A_STAR | ST25R3916_IRQ_RXE | LISTEN_DAMAGE)
#define LISTEN_IRQS (LISTEN_EVENTS | ST25R3916_IRQ_TXE)

/* CONFIG_NFC_STACK_ST25R3916_LISTEN_TRACE: the registers again after this long without an event. */
#define TRACE_SLICE_MS 1000

/*
 * CONFIG_NFC_STACK_ST25R3916_LISTEN_TRACE: the registers that decide what the
 * passive target does, one line. Reads only registers that do not clear when
 * read (the interrupt status registers are not among them).
 */
static void trace_regs(const struct device *dev, const char *when)
{
	static const uint8_t regs[] = {
		ST25R3916_REG_OPERATION_CONTROL,
		ST25R3916_REG_MODE_DEFINITION,
		ST25R3916_REG_BIT_RATE_DEFINITION,
		ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION,
		ST25R3916_REG_AUXILIARY_DEFINITION,
		ST25R3916_REG_MASK_MAIN_INTERRUPT,
		ST25R3916_REG_MASK_TIMER_AND_NFC_INTERRUPT,
		ST25R3916_REG_MASK_ERROR_AND_WAKE_UP_INTERRUPT,
		ST25R3916_REG_MASK_PASSIVE_TARGET_INTERRUPT,
		ST25R3916_REG_PASSIVE_TARGET_DISPLAY,
		ST25R3916_REG_PASSIVE_TARGET_MODULATION,
		ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_ACTIVATION_THRESHOLD,
		ST25R3916_REG_EXTERNAL_FIELD_DETECTOR_DEACTIVATION_THRESHOLD,
		ST25R3916_REG_AUXILIARY_DISPLAY,
	};
	uint8_t v[ARRAY_SIZE(regs)] = {0};

	if (!IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LISTEN_TRACE)) {
		return;
	}
	for (size_t i = 0; i < ARRAY_SIZE(regs); i++) {
		if (st25r3916_reg_read(dev, regs[i], &v[i]) < 0) {
			LOG_INF("%s: listen trace %s: read of %02xh failed", dev->name, when,
				regs[i]);
			return;
		}
	}
	LOG_INF("%s: listen %s: op %02x mode %02x rate %02x ptdef %02x aux %02x masks "
		"%02x %02x %02x %02x pta %02x ptmod %02x fd %02x/%02x auxdisp %02x (efd_o %u "
		"tx_on %u rx_on %u en_peer %u en_ac %u)",
		dev->name, when, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10],
		v[11], v[12], v[13], (v[13] & ST25R3916_BIT_EFD_O) != 0U,
		(v[13] & ST25R3916_BIT_TX_ON) != 0U, (v[13] & ST25R3916_BIT_RX_ON) != 0U,
		(v[13] & ST25R3916_BIT_EN_PEER) != 0U, (v[13] & ST25R3916_BIT_EN_AC) != 0U);
}

int st25r3916_listen_setup_a(const struct device *dev)
{
	const uint8_t mode[] = {
		ST25R3916_BIT_TARG | FIELD_PREP(ST25R3916_FIELD_OM, OM_PT_ISO14443A),
		FIELD_PREP(ST25R3916_FIELD_TX_RATE, ST25R3916_RATE_FC_128) |
			FIELD_PREP(ST25R3916_FIELD_RX_RATE, ST25R3916_RATE_FC_128),
		0U,
	};
	int ret;

	ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);
	if (ret == 0) {
		ret = st25r3916_reg_write_burst(dev, ST25R3916_REG_MODE_DEFINITION, mode,
						sizeof(mode));
	}
	if (ret == 0) {
		/* corr_s8 0 outside 424 kHz sub-carrier stream mode (DS12484, DS13541 Table 47). */
		ret = st25r3916_reg_write(dev, ST25R3916_REG_CORRELATOR_CONFIGURATION_2, 0U);
	}
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION,
					  FIELD_PREP(ST25R3916_FIELD_FDEL, FDEL_CHOSEN) |
						  ST25R3916_BIT_D_AC_AP2P |
						  ST25R3916_BIT_D_212_424_1R);
	}
	if (ret == 0) {
		ret = st25r3916_irq_set_enabled(dev, LISTEN_IRQS);
	}
	if (ret == 0) {
		trace_regs(dev, "set up");
	}
	return (ret < 0) ? -EIO : 0;
}

int st25r3916_listen_start_a(const struct device *dev, const struct st25r3916_listen_a *id)
{
	uint8_t pt[ST25R3916_PT_MEMORY_A_CONFIG_LEN] = {0};
	bool seven;
	int ret;

	if ((id == NULL) || ((id->nfcid1_len != 4U) && (id->nfcid1_len != 7U))) {
		return -EINVAL;
	}
	seven = id->nfcid1_len == 7U;
	memcpy(pt, id->nfcid1, id->nfcid1_len);
	pt[PT_SENS] = id->sens_res[0];
	pt[PT_SENS + 1U] = id->sens_res[1];
	pt[PT_SELR_L1] = seven ? (uint8_t)(id->sel_res | SEL_RES_CASCADE) : id->sel_res;
	pt[PT_SELR_L2] = seven ? id->sel_res : 0U;

	ret = st25r3916_pt_memory_load(dev, ST25R3916_PT_AREA_A_CONFIG, pt, sizeof(pt));
	if (ret == 0) {
		ret = st25r3916_reg_write(
			dev, ST25R3916_REG_AUXILIARY_DEFINITION,
			FIELD_PREP(ST25R3916_FIELD_NFC_ID, seven ? NFC_ID_7 : NFC_ID_4));
	}
	if (ret == 0) {
		ret = st25r3916_irq_clear(dev);
	}
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL,
					  ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN |
						  FIELD_PREP(ST25R3916_FIELD_EN_FD_C, FD_AUTO));
	}
	if (ret == 0) {
		trace_regs(dev, "started");
	}
	return (ret < 0) ? -EIO : 0;
}

int st25r3916_listen_off(const struct device *dev)
{
	int ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);

	if (ret == 0) {
		ret = st25r3916_irq_clear(dev);
	}
	return (ret < 0) ? -EIO : 0;
}

int st25r3916_listen_field(const struct device *dev, bool *present)
{
	uint8_t aux;
	int ret = st25r3916_reg_read(dev, ST25R3916_REG_AUXILIARY_DISPLAY, &aux);

	if (ret < 0) {
		return -EIO;
	}
	*present = (aux & ST25R3916_BIT_EFD_O) != 0U;
	return 0;
}

/* The events of one set of interrupts; 0 when none (damage without its frame). */
static uint32_t events_of(uint32_t seen)
{
	uint32_t ev = 0U;

	if ((seen & IRQ_EON) != 0U) {
		ev |= ST25R3916_LISTEN_FIELD_ON;
	}
	if ((seen & IRQ_EOF) != 0U) {
		ev |= ST25R3916_LISTEN_FIELD_OFF;
	}
	if ((seen & IRQ_WU_A) != 0U) {
		ev |= ST25R3916_LISTEN_ACTIVE;
	}
	if ((seen & IRQ_WU_A_STAR) != 0U) {
		ev |= ST25R3916_LISTEN_ACTIVE_STAR;
	}
	if ((seen & ST25R3916_IRQ_RXE) != 0U) {
		ev |= ST25R3916_LISTEN_FRAME;
		if ((seen & LISTEN_DAMAGE) != 0U) {
			ev |= ST25R3916_LISTEN_DAMAGED;
		}
	}
	return ev;
}

int st25r3916_listen_wait(const struct device *dev, k_timeout_t timeout, uint32_t *events)
{
	k_timepoint_t end = sys_timepoint_calc(timeout);
	uint32_t damage = 0U;

	for (;;) {
		uint32_t seen = 0U;
		uint32_t ev;
		k_timeout_t left = sys_timepoint_timeout(end);
		bool slice = IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LISTEN_TRACE) &&
			     (K_TIMEOUT_EQ(left, K_FOREVER) ||
			      (k_ticks_to_ms_floor64(left.ticks) > TRACE_SLICE_MS));
		int ret = st25r3916_irq_wait_abortable(
			dev, LISTEN_EVENTS, slice ? K_MSEC(TRACE_SLICE_MS) : left, &seen);

		if (ret == -EAGAIN && slice) {
			trace_regs(dev, "idle");
			continue;
		}
		if (ret == -EAGAIN || ret == -ECANCELED) {
			return ret;
		}
		if (IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_LISTEN_TRACE)) {
			LOG_INF("%s: listen irqs %08x", dev->name, seen);
		}
		if (ret < 0) {
			return -EIO;
		}
		/* Damage read before the end of its frame belongs to that frame. */
		seen |= damage;
		ev = events_of(seen);
		if (ev != 0U) {
			*events = ev;
			return 0;
		}
		damage = seen & LISTEN_DAMAGE;
	}
}

int st25r3916_listen_read(const struct device *dev, uint8_t *rx, size_t rx_cap, size_t *len,
			  uint8_t *last_bits)
{
	uint8_t st[2];
	size_t count;
	int ret = st25r3916_reg_read_burst(dev, ST25R3916_REG_FIFO_STATUS_1, st, sizeof(st));

	if (ret < 0) {
		return -EIO;
	}
	if ((st[1] & (ST25R3916_BIT_FIFO_OVR | ST25R3916_BIT_FIFO_UNF)) != 0U) {
		LOG_DBG("%s: listen FIFO status 2 0x%02x", dev->name, st[1]);
		return ((st[1] & ST25R3916_BIT_FIFO_OVR) != 0U) ? -EMSGSIZE : -EIO;
	}
	count = ((size_t)FIELD_GET(ST25R3916_FIELD_FIFO_B_9_8, st[1]) << 8) | st[0];
	if ((count == 0U) || (count > ST25R3916_FIFO_SIZE)) {
		LOG_DBG("%s: listen FIFO count %u", dev->name, (unsigned int)count);
		return -EIO;
	}
	if (count > rx_cap) {
		return -EMSGSIZE;
	}
	ret = st25r3916_fifo_read(dev, rx, count);
	if (ret < 0) {
		return -EIO;
	}
	*len = count;
	*last_bits = FIELD_GET(ST25R3916_FIELD_FIFO_LB, st[1]);
	return 0;
}

int st25r3916_listen_send(const struct device *dev, const uint8_t *tx, size_t tx_len,
			  uint8_t last_bits, bool crc)
{
	size_t whole = tx_len - ((last_bits != 0U) ? 1U : 0U);
	uint8_t regs[2];
	uint64_t us;
	uint32_t seen;
	int ret;

	if ((tx == NULL) || (tx_len == 0U) || (tx_len > ST25R3916_FIFO_SIZE) || (last_bits > 7U) ||
	    (crc && (last_bits != 0U))) {
		return -EINVAL;
	}
	regs[0] = (uint8_t)(whole / NTX_REG2_SPAN);
	regs[1] = FIELD_PREP(ST25R3916_FIELD_NTX, whole % NTX_REG2_SPAN) |
		  FIELD_PREP(ST25R3916_FIELD_NBTX, last_bits);

	ret = st25r3916_cmd(dev, ST25R3916_CMD_CLEAR_FIFO);
	if (ret == 0) {
		ret = st25r3916_reg_write_burst(dev, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1,
						regs, sizeof(regs));
	}
	if (ret == 0) {
		ret = st25r3916_fifo_load(dev, tx, tx_len);
	}
	if (ret == 0) {
		ret = st25r3916_cmd(dev, crc ? ST25R3916_CMD_TRANSMIT_WITH_CRC
					     : ST25R3916_CMD_TRANSMIT_WITHOUT_CRC);
	}
	if (ret < 0) {
		return -EIO;
	}

	us = DIV_ROUND_UP((uint64_t)(tx_len + 2U) * BYTE_BOUND_FC * USEC_PER_SEC,
			  (uint64_t)ST25R3916_FC_HZ) +
	     MARGIN_US;
	ret = st25r3916_irq_wait_abortable(dev, ST25R3916_IRQ_TXE, K_USEC((int64_t)us), &seen);
	if (ret == -ECANCELED) {
		(void)st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
		return ret;
	}
	if (ret == -EAGAIN) {
		LOG_ERR("%s: listen: no end of transmission in time", dev->name);
		return -EIO;
	}
	return (ret < 0) ? -EIO : 0;
}

int st25r3916_listen_go(const struct device *dev, enum st25r3916_listen_next next)
{
	uint8_t cmd;

	switch (next) {
	case ST25R3916_LISTEN_RX_AGAIN:
		cmd = ST25R3916_CMD_UNMASK_RECEIVE_DATA;
		break;
	case ST25R3916_LISTEN_SENSE:
		cmd = ST25R3916_CMD_GO_TO_SENSE;
		break;
	case ST25R3916_LISTEN_SLEEP:
		cmd = ST25R3916_CMD_GO_TO_SLEEP;
		break;
	default:
		return -EINVAL;
	}
	return (st25r3916_cmd(dev, cmd) < 0) ? -EIO : 0;
}
