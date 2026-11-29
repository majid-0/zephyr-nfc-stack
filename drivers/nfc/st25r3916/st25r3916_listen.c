/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2.1, 4.2.10, 4.2.14 (listen mode, PT
 *          memory Table 7, B Table 8), 4.3.1, 4.4.3, 4.4.4, 4.4.6, Tables 13 (B 14), 21 (B 22),
 *          22 to 26 (B 23 to 27), 27 (B 28), 32 (B 33), 36 (B 37), 61 to 71, 80; DS13541 section
 *          4.2.13 (error interrupts during reception); NFC Forum Digital Protocol 2.3 (2021-08-03)
 *          section 6.8.2 (Table 20, cascade bit)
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
 *   (Table 27, B 28: no_tx_par and no_rx_par "Supported in reader modes only,
 *   not supported in card emulation modes", note 1; antcl 0 "for all other
 *   frames and modes"); NFCIP-1 passive target
 *   definition (Table 32, B 33): fdel 2, the setting the table says "is
 *   expected to be a good setting" (CHOSEN from that sentence; the best value
 *   depends on filter and antenna, a bench point), AP2P frame recognition
 *   off (passive only), the automatic SENSF_RES off (NFC-A only), the
 *   automatic NFC-A anticollision on.
 * - Host mode once selected (st25r3916_listen_wait()): at I_wu_a or I_wu_a*
 *   d_106_ac_a is set, which "disables the automatic responses in passive
 *   target mode, and completely operates via FIFO" (Table 32, B 33); in
 *   ACTIVE and ACTIVE* "the MCU must handle all commands" anyway (Table 69).
 *   It is cleared again before Go to sense and Go to sleep, at I_eof and at
 *   a start again, each followed by Go to sense or Go to sleep: the earlier
 *   library found on the bench that the enable is taken at the command, not
 *   at the register write. So the automaton answers the next poll. Seen
 *   on the bench (finding 3 of doc/status.md): with the automaton left
 *   on, the 4-bit ACK was a damaged frame to the PN7160 and to a phone, and
 *   the PN7160 then mostly missed the card in later rounds; the earlier
 *   library on the same chip set d_106_ac_a at selection and its 4-bit ACKs
 *   were accepted by a phone. That the bit is what decides is INFERRED from
 *   that comparison, not stated by the datasheets: a bench point.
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
 *   own. Seen on the bench, nrf54lm20dk with an ST25R3916B and a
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
 * - An answer (st25r3916_listen_send()): Clear FIFO, the number of bytes
 *   (Tables 70, 71), the FIFO, then Transmit with or without CRC (section
 *   4.4.4). A partial last byte (a 4-bit ACK or NACK) is ntx whole bytes and
 *   nbtx bits, Transmit without CRC ("Transmission of short or incomplete
 *   messages only works for ISO-A/B using the command Transmit without CRC",
 *   Table 71 note 2), parity generation as set: no_tx_par is for reader modes
 *   only (Table 27, B 28, note 1), and with it the bench saw no better ACK.
 *   No Stop all activities before it: in passive target mode the frame
 *   follows a received one and the datasheets name no such step (4.2.13 is
 *   the reader's sequence). The chip places the answer: "Nominal FDT time is
 *   produced in logic" (Table 32, B 33). Where it is placed when the host
 *   loads it late the datasheets do not say: a bench point.
 * - Guards on an answer (st25r3916_listen_send()), CHOSEN, the earlier
 *   library's on the same chip, which its bench runs with phones relied on:
 *   - The reply window: an NFC-A answer more than
 *     CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US after the IRQ pin rose for
 *     its frame is not sent (-ETIMEDOUT), checked before the FIFO is touched
 *     and again right before Transmit; the receiver is armed again (Unmask
 *     receive data) so the reader's retry is heard.
 *   - Before Clear FIFO the status registers are read without consuming
 *     (section 4.3.1 lists Clear FIFO among what clears the interrupt
 *     status, section 4.4.3 says it does not: either way nothing is lost).
 *     I_eof pending (the field went) or a newer I_rxe pending (the reader
 *     sent again, its frame in the FIFO): the answer is for a stale frame
 *     and is not sent (-ETIMEDOUT), the FIFO is not cleared, and the next
 *     wait reports what is pending.
 *   - No I_txe in time: with the field gone (efd_o 0 or I_eof) that is the
 *     field's loss, not a chip fault: Stop all activities, so the answer
 *     does not go out under the next field, -ETIMEDOUT, and the next wait
 *     reports the field off (and with it Go to sense, host_mode()). With the
 *     field present it stays -EIO.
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
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"

LOG_MODULE_DECLARE(nfcs_l0_st25r3916, CONFIG_NFC_STACK_ST25R3916_LOG_LEVEL);

/* om of ISO14443A passive target mode. DS12484 Table 24; DS13541 Table 25. */
#define OM_PT_ISO14443A 1U

/* en_fd_c 11b: the field detector switched automatically. DS12484 Table 21; DS13541 Table 22. */
#define FD_AUTO 3U

/* nfc_id: 4 and 7 bytes. DS12484 Table 36; DS13541 Table 37. */
#define NFC_ID_4 0U
#define NFC_ID_7 1U

/* fdel 2: "expected to be a good setting". DS12484 Table 32; DS13541 Table 33. */
#define FDEL_CHOSEN 2U

/*
 * NFCIP-1 passive target definition in NFC-A listen: fdel, AP2P frames and
 * the automatic SENSF_RES off, the automatic NFC-A anticollision on; and the
 * same with it off (d_106_ac_a), for ACTIVE and ACTIVE*. Table 32, B 33.
 */
#define PT_DEF_A                                                                                   \
	(FIELD_PREP(ST25R3916_FIELD_FDEL, FDEL_CHOSEN) | ST25R3916_BIT_D_AC_AP2P |                 \
	 ST25R3916_BIT_D_212_424_1R)
#define PT_DEF_A_HOST (PT_DEF_A | ST25R3916_BIT_D_106_AC_A)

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
#define IRQ_WU_F      ST25R3916_IRQ_PT(ST25R3916_BIT_I_WU_F)
#define IRQ_SL_WL     ST25R3916_IRQ_PT(ST25R3916_BIT_I_SL_WL)

/* Pending before an answer, each makes it stale: the field went, or a newer frame came. */
#define ANSWER_STALE (IRQ_EOF | ST25R3916_IRQ_RXE)

/*
 * What a wait takes; the end of transmission is waited for by st25r3916_listen_send() alone. The
 * NFC-F interrupts only with the NFC-F option: without it the provider has no branch for them, so
 * they must never reach it.
 */
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
#define LISTEN_EVENTS_F (IRQ_WU_F | IRQ_SL_WL)
#else
#define LISTEN_EVENTS_F 0U
#endif
#define LISTEN_EVENTS                                                                              \
	(IRQ_EON | IRQ_EOF | IRQ_WU_A | IRQ_WU_A_STAR | ST25R3916_IRQ_RXE | LISTEN_DAMAGE |        \
	 LISTEN_EVENTS_F)
/* The interrupts each set-up enables. */
#define LISTEN_IRQS                                                                                \
	(IRQ_EON | IRQ_EOF | IRQ_WU_A | IRQ_WU_A_STAR | ST25R3916_IRQ_RXE | LISTEN_DAMAGE |        \
	 ST25R3916_IRQ_TXE)
#define LISTEN_IRQS_F                                                                              \
	(IRQ_EON | IRQ_EOF | IRQ_WU_F | IRQ_SL_WL | ST25R3916_IRQ_RXE | LISTEN_DAMAGE |            \
	 ST25R3916_IRQ_TXE)

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F

/* om of FeliCa passive target mode. DS12484 Table 24; DS13541 Table 25. */
#define OM_PT_FELICA 4U

/* tx_rate and rx_rate fc/64 (212 kbit/s) and fc/32 (424). DS12484 Table 26; DS13541 Table 27. */
#define RATE_FC_64 1U
#define RATE_FC_32 2U

/*
 * NFC-F area of the passive target memory, 21 bytes from location 15
 * (DS12484 Table 7, DS13541 Table 8): NFCF_SC at 15 and 16, then the
 * SENSF_RES of Table 8 (B Table 9) at 17 to 35: 01h, NFCID2, PAD0, PAD1,
 * MRTI_check, MRTI_update, PAD2, RD. Offsets within the area.
 */
#define PTF_SC         0U
#define PTF_CODE       2U
#define PTF_NFCID2     3U
#define PTF_PAD        11U
#define PTF_RD         19U
/* Byte 1 of that SENSF_RES format, 01h (Table 8; Digital 2.3 Table 45, the response code). */
#define SENSF_RES_CODE 0x01U

/*
 * The time slot numbers, 24 nibbles at 36 to 47 (Table 7 notes 3 and 4),
 * used in turn. CHOSEN, not random: 0 to Fh and 0 to 7h, so that a reader
 * that gives 16 slots sees each slot once before one repeats. Digital 2.3
 * has each listener select its slot "randomly" (section 8.6.1, TSN); a departure,
 * kept deterministic for the tests. Refilled at I_sl_wl.
 */
static const uint8_t tsn_fill[ST25R3916_PT_MEMORY_TSN_LEN] = {0x10, 0x32, 0x54, 0x76, 0x98, 0xBA,
							      0xDC, 0xFE, 0x10, 0x32, 0x54, 0x76};

/*
 * CRC_F: preset 0000h, polynomial 1021h, most significant bit first, CRC_F1
 * first (Digital 2.3 Req 8.4.1.7).
 */
#define CRC_F_PRESET 0x0000U
#define CRC_F_POLY   0x1021U

#endif /* CONFIG_NFC_STACK_ST25R3916_LISTEN_F */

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

/* The automatic NFC-A anticollision back on (d_106_ac_a 0) when the host had it off. */
static int automaton_on(const struct device *dev)
{
	struct st25r3916_data *data = dev->data;
	int ret = 0;

	if (data->pt_host) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION,
					  PT_DEF_A);
		data->pt_host = (ret != 0);
	}
	return ret;
}

/*
 * The automaton after the events of one wait: off at a selection (the host
 * handles every frame, Table 69), on again with Go to sense at the loss of the
 * field (the next field finds the card in IDLE). The loss wins when both come
 * in one wait. 0 or a bus error.
 */
static int host_mode(const struct device *dev, uint32_t ev)
{
	struct st25r3916_data *data = dev->data;
	int ret = 0;

	if ((ev & ST25R3916_LISTEN_FIELD_OFF) != 0U) {
		if (data->pt_host) {
			ret = automaton_on(dev);
			if (ret == 0) {
				ret = st25r3916_cmd(dev, ST25R3916_CMD_GO_TO_SENSE);
			}
		}
	} else if ((ev & (ST25R3916_LISTEN_ACTIVE | ST25R3916_LISTEN_ACTIVE_STAR)) != 0U) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION,
					  PT_DEF_A_HOST);
		data->pt_host = true;
	} else {
		/* nothing to change */
	}
	return ret;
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

	((struct st25r3916_data *)dev->data)->rx_window = false;
	((struct st25r3916_data *)dev->data)->listen_damage = 0U;
	/* No transmission of an earlier session carries over (see st25r3916_listen_off()). */
	ret = st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);
	}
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
					  PT_DEF_A);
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
	struct st25r3916_data *data = dev->data;
	uint8_t pt[ST25R3916_PT_MEMORY_A_CONFIG_LEN] = {0};
	bool seven;
	int ret;

	if ((id == NULL) || ((id->nfcid1_len != 4U) && (id->nfcid1_len != 7U))) {
		return -EINVAL;
	}
	seven = id->nfcid1_len == 7U;
	(void)memcpy(pt, id->nfcid1, id->nfcid1_len);
	pt[PT_SENS] = id->sens_res[0];
	pt[PT_SENS + 1U] = id->sens_res[1];
	pt[PT_SELR_L1] = seven ? (uint8_t)(id->sel_res | SEL_RES_CASCADE) : id->sel_res;
	pt[PT_SELR_L2] = seven ? id->sel_res : 0U;

	ret = st25r3916_pt_memory_load(dev, ST25R3916_PT_AREA_A_CONFIG, pt, sizeof(pt));
	if (ret == 0) {
		/* The automaton on, whatever the last session left (Go to sense below). */
		ret = st25r3916_reg_write(dev, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION,
					  PT_DEF_A);
		data->pt_host = false;
	}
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
		/*
		 * Go to sense last at every start, so that the automaton takes the
		 * enable (taken at the command, not at the register write) and starts
		 * in SENSE whatever state the last session left: a reader's HLTA
		 * answered by the automaton after a NAK left it in SLEEP, where only a
		 * WUPA is answered (bench 2026-11-28: every later start was silent).
		 */
		ret = st25r3916_cmd(dev, ST25R3916_CMD_GO_TO_SENSE);
	}
	if (ret == 0) {
		trace_regs(dev, "started");
	}
	return (ret < 0) ? -EIO : 0;
}

/*
 * Whether the reply window of the frame reported last has closed. Only with
 * a frame reported and not yet answered or left; without one there is no
 * window to judge (the caller's frame, if any, is not this layer's).
 */
static bool reply_late(const struct device *dev)
{
	const struct st25r3916_data *data = dev->data;
	uint32_t us;

	if (!data->rx_window) {
		return false;
	}
	us = k_cyc_to_us_floor32(k_cycle_get_32() - data->rx_stamp);
	if (us <= (uint32_t)CONFIG_NFC_STACK_ST25R3916_LISTEN_REPLY_US) {
		return false;
	}
	LOG_DBG("%s: listen answer %u us after its frame: not sent", dev->name, us);
	return true;
}

/*
 * The answer is not sent, too late: the receiver armed again, so the
 * reader's next frame is heard. -ETIMEDOUT, or -EIO on a bus error.
 */
static int answer_refused(const struct device *dev)
{
	return (st25r3916_cmd(dev, ST25R3916_CMD_UNMASK_RECEIVE_DATA) < 0) ? -EIO : -ETIMEDOUT;
}

/*
 * No I_txe in time: the field's loss, or a chip fault. efd_o is read before
 * the status registers, so an I_eof of the same loss is among them.
 * -ETIMEDOUT for the field (the transmission stopped, I_eof collected for
 * the next wait), -EIO otherwise.
 */
static int answer_lost(const struct device *dev)
{
	uint32_t eof = 0U;
	bool present = true;

	if ((st25r3916_listen_field(dev, &present) != 0) ||
	    (st25r3916_irq_pending(dev, IRQ_EOF, &eof) < 0)) {
		return -EIO;
	}
	if ((eof == 0U) && present) {
		LOG_ERR("%s: listen: no end of transmission in time", dev->name);
		return -EIO;
	}
	LOG_DBG("%s: listen: the field went during the answer", dev->name);
	if (st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES) < 0) {
		return -EIO;
	}
	/* efd_o fell with no I_eof read: the next wait still reports the field off. */
	st25r3916_irq_post(dev, IRQ_EOF);
	return -ETIMEDOUT;
}

/*
 * Clear FIFO, the number of bytes, the FIFO, Transmit, and the wait for
 * I_txe, behind the answer guards (the comment at the top); @p windowed
 * applies the reply window (NFC-A only).
 */
static int listen_tx(const struct device *dev, const uint8_t *tx, size_t tx_len, uint8_t last_bits,
		     bool crc, bool windowed)
{
	struct st25r3916_data *data = dev->data;
	uint8_t regs[2];
	size_t whole;
	uint64_t us;
	uint32_t seen = 0U;
	uint32_t took_us;
	bool timed;
	int ret;

	if ((tx == NULL) || (tx_len == 0U) || (tx_len > ST25R3916_FIFO_SIZE) || (last_bits > 7U) ||
	    (crc && (last_bits != 0U))) {
		return -EINVAL;
	}
	/* ntx the whole bytes, nbtx the bits of a partial last one (Tables 70, 71). */
	whole = tx_len - ((last_bits != 0U) ? 1U : 0U);
	regs[0] = (uint8_t)(whole / NTX_REG2_SPAN);
	regs[1] = FIELD_PREP(ST25R3916_FIELD_NTX, whole % NTX_REG2_SPAN) |
		  FIELD_PREP(ST25R3916_FIELD_NBTX, last_bits);

	if (st25r3916_irq_pending(dev, ANSWER_STALE, &seen) < 0) {
		return -EIO;
	}
	if (seen != 0U) {
		LOG_DBG("%s: listen answer not sent: %s", dev->name,
			((seen & IRQ_EOF) != 0U) ? "the field went" : "a newer frame came");
		data->rx_window = false;
		return -ETIMEDOUT;
	}
	if (windowed && reply_late(dev)) {
		data->rx_window = false;
		return answer_refused(dev);
	}

	ret = st25r3916_cmd(dev, ST25R3916_CMD_CLEAR_FIFO);
	if (ret == 0) {
		ret = st25r3916_reg_write_burst(dev, ST25R3916_REG_NUMBER_OF_TRANSMITTED_BYTES_1,
						regs, sizeof(regs));
	}
	if (ret == 0) {
		ret = st25r3916_fifo_load(dev, tx, tx_len);
	}
	if (ret < 0) {
		return -EIO;
	}
	if (windowed && reply_late(dev)) {
		/* Late while loading: the answer leaves the FIFO unsent. */
		data->rx_window = false;
		return (st25r3916_cmd(dev, ST25R3916_CMD_CLEAR_FIFO) < 0) ? -EIO
									  : answer_refused(dev);
	}
	/* For the bench: how much of the window the host path takes, logged after the Transmit. */
	timed = data->rx_window;
	took_us = k_cyc_to_us_floor32(k_cycle_get_32() - data->rx_stamp);
	data->rx_window = false;
	if (st25r3916_cmd(dev, crc ? ST25R3916_CMD_TRANSMIT_WITH_CRC
				   : ST25R3916_CMD_TRANSMIT_WITHOUT_CRC) < 0) {
		return -EIO;
	}
	if (timed) {
		LOG_DBG("%s: listen answer: Transmit %u us after its frame", dev->name, took_us);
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
		return answer_lost(dev);
	}
	return (ret < 0) ? -EIO : 0;
}

#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F

int st25r3916_listen_setup_f(const struct device *dev, bool rate_424)
{
	uint8_t rate = rate_424 ? RATE_FC_32 : RATE_FC_64;
	const uint8_t mode[] = {
		ST25R3916_BIT_TARG | FIELD_PREP(ST25R3916_FIELD_OM, OM_PT_FELICA),
		FIELD_PREP(ST25R3916_FIELD_TX_RATE, rate) |
			FIELD_PREP(ST25R3916_FIELD_RX_RATE, rate),
		0U,
	};
	int ret;

	((struct st25r3916_data *)dev->data)->pt_host = false;
	((struct st25r3916_data *)dev->data)->rx_window = false;
	((struct st25r3916_data *)dev->data)->listen_damage = 0U;
	ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);
	if (ret == 0) {
		ret = st25r3916_reg_write_burst(dev, ST25R3916_REG_MODE_DEFINITION, mode,
						sizeof(mode));
	}
	/*
	 * The preamble at its reset length, 48 bits (f_p 00b, Table 30; the SoS of
	 * Digital 2.3 section 8.1.2).
	 */
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_ISO14443B_AND_FELICA_SETTINGS, 0U);
	}
	/* Automatic SENSF_RES on, AP2P frames and the NFC-A anticollision off (Table 32). */
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_NFCIP_1_PASSIVE_TARGET_DEFINITION,
					  ST25R3916_BIT_D_AC_AP2P | ST25R3916_BIT_D_106_AC_A);
	}
	if (ret == 0) {
		ret = st25r3916_irq_set_enabled(dev, LISTEN_IRQS_F);
	}
	if (ret == 0) {
		trace_regs(dev, "set up F");
	}
	return (ret < 0) ? -EIO : 0;
}

int st25r3916_listen_tsn_refill(const struct device *dev)
{
	return (st25r3916_pt_memory_load(dev, ST25R3916_PT_AREA_TSN, tsn_fill, sizeof(tsn_fill)) <
		0)
		       ? -EIO
		       : 0;
}

int st25r3916_listen_start_f(const struct device *dev, const struct st25r3916_listen_f *id)
{
	uint8_t pt[ST25R3916_PT_MEMORY_F_CONFIG_LEN];
	int ret;

	if (id == NULL) {
		return -EINVAL;
	}
	(void)memcpy(&pt[PTF_SC], id->system_code, sizeof(id->system_code));
	pt[PTF_CODE] = SENSF_RES_CODE;
	(void)memcpy(&pt[PTF_NFCID2], id->nfcid2, sizeof(id->nfcid2));
	(void)memcpy(&pt[PTF_PAD], id->pad, sizeof(id->pad));
	/* RD: the System Code (Digital 2.3 section 8.6.2.17). */
	(void)memcpy(&pt[PTF_RD], id->system_code, sizeof(id->system_code));

	ret = st25r3916_pt_memory_load(dev, ST25R3916_PT_AREA_F_CONFIG, pt, sizeof(pt));
	if (ret == 0) {
		ret = st25r3916_listen_tsn_refill(dev);
	}
	/* CRC_F is checked here, not by the chip (as on the reader side, st25r3916_poll.c). */
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_AUXILIARY_DEFINITION,
					  ST25R3916_BIT_NO_CRC_RX);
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
		trace_regs(dev, "started F");
	}
	return (ret < 0) ? -EIO : 0;
}

uint16_t st25r3916_listen_crc_f(const uint8_t *buf, size_t len)
{
	uint16_t crc = CRC_F_PRESET;

	for (size_t i = 0; i < len; i++) {
		crc ^= (uint16_t)buf[i] << 8;
		for (int b = 0; b < 8; b++) {
			crc = ((crc & 0x8000U) != 0U) ? (uint16_t)((crc << 1) ^ CRC_F_POLY)
						      : (uint16_t)(crc << 1);
		}
	}
	return crc;
}

int st25r3916_listen_send_f(const struct device *dev, const uint8_t *tx, size_t tx_len, bool crc)
{
	size_t cap = 0U;
	uint8_t *buf = st25r3916_frame_image(dev, &cap);
	uint16_t c;

	if ((tx == NULL) || (tx_len == 0U) || (tx_len + (crc ? 2U : 0U) > cap)) {
		return -EINVAL;
	}
	/*
	 * As on the reader side (st25r3916_poll.c): Transmit without CRC sends
	 * "the raw FIFO content" after the preamble and Sync (section 4.4.4), so
	 * LEN is the caller's and CRC_F is added here, in the frame image, which
	 * holds no received frame by now: the provider has copied it out.
	 */
	(void)memcpy(buf, tx, tx_len);
	if (crc) {
		c = st25r3916_listen_crc_f(buf, tx_len);
		buf[tx_len] = (uint8_t)(c >> 8);
		buf[tx_len + 1U] = (uint8_t)c;
		tx_len += 2U;
	}
	return listen_tx(dev, buf, tx_len, 0U, false, false);
}

#endif /* CONFIG_NFC_STACK_ST25R3916_LISTEN_F */

int st25r3916_listen_off(const struct device *dev)
{
	int ret;

	((struct st25r3916_data *)dev->data)->rx_window = false;
	((struct st25r3916_data *)dev->data)->listen_damage = 0U;
	/*
	 * Stop all activities first: a transmission still under way (tx_on in the
	 * auxiliary display) would otherwise outlive the session, and the next
	 * listen would neither receive nor see the field (bench 2026-11-28: after
	 * a 4-bit NAK every later start stayed silent with tx_on 1).
	 */
	ret = st25r3916_cmd(dev, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	if (ret == 0) {
		ret = st25r3916_reg_write(dev, ST25R3916_REG_OPERATION_CONTROL, ST25R3916_BIT_EN);
	}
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
#ifdef CONFIG_NFC_STACK_ST25R3916_LISTEN_F
	if ((seen & IRQ_WU_F) != 0U) {
		ev |= ST25R3916_LISTEN_ACTIVE_F;
	}
	if ((seen & IRQ_SL_WL) != 0U) {
		ev |= ST25R3916_LISTEN_SLOTS_LOW;
	}
#endif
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
	struct st25r3916_data *data = dev->data;
	k_timepoint_t end = sys_timepoint_calc(timeout);

	for (;;) {
		uint32_t seen = 0U;
		uint32_t damage;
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
		/*
		 * Damage read before the end of its frame belongs to that frame: an
		 * error interrupt can come during reception, before I_rxe (DS13541
		 * section 4.2.13, Table 64). Damage read in the same status read as
		 * another event may be the next frame's, so it is kept past that
		 * event for the frame; damage read earlier than the event came before
		 * it and is dropped there. The frame is gone with the field.
		 */
		damage = seen & LISTEN_DAMAGE;
		seen |= data->listen_damage;
		ev = events_of(seen);
		if ((ev & (ST25R3916_LISTEN_FRAME | ST25R3916_LISTEN_FIELD_OFF)) != 0U) {
			data->listen_damage = 0U;
		} else if (ev != 0U) {
			data->listen_damage = damage;
		} else {
			data->listen_damage |= damage;
		}
		if ((ev != 0U) && (host_mode(dev, ev) != 0)) {
			return -EIO;
		}
		if (ev != 0U) {
			if ((ev & ST25R3916_LISTEN_FRAME) != 0U) {
				/* The reply window of this frame opens (the answer guards). */
				data->rx_stamp = data->rxe_cyc;
				data->rx_window = true;
			}
			*events = ev;
			return 0;
		}
	}
}

uint8_t *st25r3916_frame_image(const struct device *dev, size_t *size)
{
	struct st25r3916_data *data = dev->data;

	*size = sizeof(data->image);
	return data->image;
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
	return listen_tx(dev, tx, tx_len, last_bits, crc, true);
}

int st25r3916_listen_go(const struct device *dev, enum st25r3916_listen_next next)
{
	uint8_t cmd;

	((struct st25r3916_data *)dev->data)->rx_window = false;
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
	/*
	 * The automaton on before Go to sense or Go to sleep, with which the host
	 * moves the passive target (section 4.2.14), so the command arms it: the
	 * next poll is its.
	 */
	if ((cmd != ST25R3916_CMD_UNMASK_RECEIVE_DATA) && (automaton_on(dev) != 0)) {
		return -EIO;
	}
	return (st25r3916_cmd(dev, cmd) < 0) ? -EIO : 0;
}
