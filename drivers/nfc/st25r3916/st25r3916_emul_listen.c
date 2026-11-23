/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 2.2.1, 4.2.10, 4.2.14 (listen mode, PT
 *          memory, Table 7, B Table 8), 4.4.6, Tables 21 (B 22), 24 (B 25), 36 (B 37), 63, 65,
 *          69, 71, 80; NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.3, 6.4 (CRC_A),
 *          6.6 to 6.9 (SENS_REQ, ALL_REQ, SDD_REQ, SEL_REQ), Tables 7, 8, 15 to 20
 */

/*
 * The chip as an NFC-A passive target at 106 kbit/s, with a reader model on
 * the other side of the field (st25r3916_emul_listen.h).
 *
 * Modelled, and what is assumed where the datasheets are silent (each line
 * is a question for the bench; sections as in DS12484, DS13541 numbers the
 * same unless given):
 *
 * - Listening (section 4.2.14, Tables 21 and 24): Mode definition targ 1 with
 *   om 0001b, Bit rate definition 00h, and in Operation control en, rx_en and
 *   en_fd_c 11b ("must be used in ... Passive target modes", Table 21). Any
 *   other setting and the reader's frames are not heard.
 * - tx_en in a target mode with the passive target modulation register's
 *   pt_res not High Z: "the pt_res setting is used to generate the RF field
 *   (high ohmic setting of pt_res can prevent RF field generation)" (Table
 *   24 note 2). The chip then drives a field of its own: a violation, and
 *   while it lasts the reader's field is not detected and its frames are not
 *   heard (ASSUMED: the two fields jam each other, as seen on the bench,
 *   2026-11-24, where a PN7160 found no tag at all while an ST25R3916B
 *   listened with tx_en set). Target communication is set up with en and
 *   rx_en (section 4.2.14, Low power field detection: "setting en and rx_en
 *   option bits").
 * - The chip's answers need no tx_en: in passive target mode the TX driver
 *   load-modulates "when the extracted clock is available (during PT data
 *   transmission, including FDT)" (section 2.2.1, DS13541 wording).
 * - The external field detector (section 4.2.10, Table 63): with en and
 *   en_fd_c not 00b, a reader field going on raises I_eon and sets efd_o in
 *   the Auxiliary display register; going off raises I_eof and clears it.
 *   Enabling the detector while a field is present raises I_eon (ASSUMED:
 *   the output rises); disabling it clears efd_o without an interrupt.
 * - States (Table 69): POWER OFF without a field or while not listening,
 *   IDLE when the field is on and listening starts. Automatic collision
 *   resolution from the passive target memory (Table 7): SENS_REQ in IDLE,
 *   ALL_REQ in IDLE or HALT answered with SENS_RES; SDD_REQ (NVB 20h)
 *   answered with the cascade level's four bytes and BCC; SEL_REQ (NVB 70h)
 *   with a matching identifier and CRC_A answered with SELR_L1 or SELR_L2
 *   and CRC_A. NFCID1 size from nfc_id of the Auxiliary definition register
 *   (Table 36: 4 or 7 bytes; 1x RFU, then no answer and a violation), not
 *   from the memory. Any other frame in a READY state sends the chip back
 *   to IDLE (HALT from a starred state). The bit-oriented SDD with another
 *   NVB is not modelled.
 * - ASSUMED, not stated: SENS_RES byte 1 (first on air) at location 10 and
 *   byte 2 at 11 ("SENS_RES2:1", Table 7); NFCID1 nfcid10 first at location
 *   0; the chip adds the cascade tag and BCC itself and sends SELR_L1 and
 *   SELR_L2 as stored (the cascade bit included).
 * - A frame the chip answers itself raises I_rxe_pta only ("IRQ due to end
 *   of receive, the device is handling the response", Table 65), with no
 *   I_rxe and nothing in the FIFO (ASSUMED). The SEL_REQ that selects raises
 *   I_wu_a, or I_wu_a* from a starred state (Table 65).
 * - In ACTIVE and ACTIVE* every frame is the host's (Table 69: "the MCU
 *   must handle all commands, including SENSE/IDLE and SLEEP/HALT"): I_rxs,
 *   the FIFO emptied and loaded with the frame as received, CRC_A included
 *   (ASSUMED, as in reader mode the CRC bytes stay in the FIFO), fifo_lb for
 *   a partial last byte, then I_rxe; I_crc when the CRC is checked (no_crc_rx
 *   0) and a frame of 8 bits or more does not end in a correct CRC_A, I_par
 *   for a wrong parity bit, both with I_rxe.
 * - The receiver (ASSUMED from section 4.4.6, which has Unmask receive data
 *   prepare it "if no further transmission ... is planned"): armed at
 *   selection, after the end of every transmission of the host and by
 *   Unmask receive data; a frame for the host disarms it. A frame that comes
 *   while it is not armed is lost and counted.
 * - The host's transmissions in target mode: Transmit with or without CRC
 *   as in reader mode, nbtx bits after the whole bytes without a parity bit
 *   (Table 71 and its note 2). Only in ACTIVE or ACTIVE*; elsewhere a
 *   violation. The reader receives the frame at I_txe.
 * - Go to sense puts the chip in IDLE, Go to sleep in HALT (Table 13); Set
 *   default ends listening (targ 0).
 * - Writing the Passive target modulation register while targ is 1 is a
 *   violation: ptm_res and pt_res "must be set before the Mode definition
 *   register is set to passive target mode" (Table 80).
 */

#include <errno.h>
#include <string.h>

#include "st25r3916_emul_listen.h"
#include "st25r3916_reg.h"

/* om value of ISO14443A passive target mode. DS12484 Table 24; DS13541 Table 25. */
#define LT_OM_PT_A 1U

/* en_fd_c 11b, the detector switched on automatically. DS12484 Table 21; DS13541 Table 22. */
#define LT_FD_AUTO 3U

/* nfc_id values: 4 and 7 bytes. DS12484 Table 36; DS13541 Table 37. */
#define LT_NFC_ID_4 0U
#define LT_NFC_ID_7 1U

/* Passive target memory locations. DS12484 Table 7; DS13541 Table 8. */
#define PT_NFCID1  0U
#define PT_SENS    10U
#define PT_SELR_L1 12U
#define PT_SELR_L2 13U

/* SENS_REQ, ALL_REQ (7 bits). Digital 2.3 Tables 8 and 7. */
#define SENS_REQ   0x26U
#define ALL_REQ    0x52U
#define SHORT_BITS 7U

/* SEL_CMD of cascade levels 1 and 2, NVB of SDD_REQ and SEL_REQ. Digital 2.3 Tables 15 to 18. */
#define SEL_CL1 0x93U
#define SEL_CL2 0x95U
#define NVB_SDD 0x20U
#define NVB_SEL 0x70U
/* The cascade tag. Digital 2.3 section 6.7.2. */
#define CT      0x88U
/* SEL_REQ: SEL_CMD, NVB, four bytes, BCC. */
#define SEL_LEN 7U
#define CRC_LEN 2U
/* SDD_RES: four bytes and BCC. */
#define SDD_RES 5U

/* CRC_A: preset 6363h, reflected polynomial 8408h, low byte first. Digital 2.3 section 6.4. */
#define CRC_A_PRESET 0x6363U
#define CRC_A_POLY_R 0x8408U

#define LT_INSTANCES 8

struct lt_inst {
	const struct emul *target;
	bool ext_field;
	bool detected;
	bool listening;
	/* The chip drives a field of its own (own_field()). */
	bool own_field;
	enum st25r3916_emul_pta state;
	bool rx_armed;
	/* The host's frame on air, received at I_txe. */
	bool tx_pending;
	struct st25r3916_emul_reader_frame tx;
	struct st25r3916_emul_reader_frame log[ST25R3916_EMUL_READER_LOG_DEPTH];
	uint32_t log_count;
	uint32_t lost;
};

static struct lt_inst lt_insts[LT_INSTANCES];
static struct k_spinlock lt_slot_lock;

static struct lt_inst *inst_get(const struct emul *target)
{
	k_spinlock_key_t key = k_spin_lock(&lt_slot_lock);
	struct lt_inst *found = NULL;

	for (size_t i = 0; i < LT_INSTANCES && found == NULL; i++) {
		if (lt_insts[i].target == target) {
			found = &lt_insts[i];
		}
	}
	for (size_t i = 0; i < LT_INSTANCES && found == NULL; i++) {
		if (lt_insts[i].target == NULL) {
			memset(&lt_insts[i], 0, sizeof(lt_insts[i]));
			lt_insts[i].target = target;
			found = &lt_insts[i];
		}
	}
	k_spin_unlock(&lt_slot_lock, key);
	__ASSERT(found != NULL, "more emulators than LT_INSTANCES");
	return found;
}

static uint16_t crc_a(const uint8_t *buf, size_t len)
{
	uint16_t crc = CRC_A_PRESET;

	for (size_t i = 0; i < len; i++) {
		crc ^= buf[i];
		for (int b = 0; b < 8; b++) {
			crc = (crc & 1U) != 0U ? (uint16_t)((crc >> 1) ^ CRC_A_POLY_R)
					       : (uint16_t)(crc >> 1);
		}
	}
	return crc;
}

static bool crc_ok(const uint8_t *buf, size_t len)
{
	uint16_t crc;

	if (len <= CRC_LEN) {
		return false;
	}
	crc = crc_a(buf, len - CRC_LEN);
	return buf[len - 2U] == (uint8_t)crc && buf[len - 1U] == (uint8_t)(crc >> 8);
}

static void state_set(struct lt_inst *in, uint8_t *regs, enum st25r3916_emul_pta s)
{
	in->state = s;
	if (s != ST25R3916_EMUL_PTA_ACTIVE && s != ST25R3916_EMUL_PTA_ACTIVE_STAR) {
		in->rx_armed = false;
	}
	regs[ST25R3916_REG_PASSIVE_TARGET_DISPLAY] = FIELD_PREP(ST25R3916_FIELD_PTA_STATE, s);
}

static bool regs_listen(const uint8_t *regs)
{
	uint8_t op = regs[ST25R3916_REG_OPERATION_CONTROL];
	uint8_t mode = regs[ST25R3916_REG_MODE_DEFINITION];

	return (mode & ST25R3916_BIT_TARG) != 0U &&
	       FIELD_GET(ST25R3916_FIELD_OM, mode) == LT_OM_PT_A &&
	       regs[ST25R3916_REG_BIT_RATE_DEFINITION] == 0U && (op & ST25R3916_BIT_EN) != 0U &&
	       (op & ST25R3916_BIT_RX_EN) != 0U &&
	       FIELD_GET(ST25R3916_FIELD_EN_FD_C, op) == LT_FD_AUTO;
}

/* PT res High Z. DS12484 Table 81. */
#define PT_RES_HIGH_Z 15U

/* The chip drives a field of its own in a target mode (Table 24 note 2). */
static bool own_field(const uint8_t *regs)
{
	uint8_t op = regs[ST25R3916_REG_OPERATION_CONTROL];

	return (regs[ST25R3916_REG_MODE_DEFINITION] & ST25R3916_BIT_TARG) != 0U &&
	       (op & ST25R3916_BIT_EN) != 0U && (op & ST25R3916_BIT_TX_EN) != 0U &&
	       FIELD_GET(ST25R3916_FIELD_PT_RES, regs[ST25R3916_REG_PASSIVE_TARGET_MODULATION]) !=
		       PT_RES_HIGH_Z;
}

/* The detector and the listener follow the field and the registers; lock held. */
static void sync(struct lt_inst *in, uint8_t *regs)
{
	uint8_t op = regs[ST25R3916_REG_OPERATION_CONTROL];
	bool det_on = (op & ST25R3916_BIT_EN) != 0U && FIELD_GET(ST25R3916_FIELD_EN_FD_C, op) != 0U;
	bool det = in->ext_field && det_on && !own_field(regs);
	bool own = own_field(regs);
	bool lis = regs_listen(regs) && in->ext_field && !own;

	if (det && !in->detected) {
		regs[ST25R3916_REG_TIMER_AND_NFC_INTERRUPT] |= ST25R3916_BIT_I_EON;
	} else if (!det && in->detected && det_on) {
		/* The field dropped under a working detector. */
		regs[ST25R3916_REG_TIMER_AND_NFC_INTERRUPT] |= ST25R3916_BIT_I_EOF;
	}
	in->detected = det;
	if (det) {
		regs[ST25R3916_REG_AUXILIARY_DISPLAY] |= ST25R3916_BIT_EFD_O;
	} else {
		regs[ST25R3916_REG_AUXILIARY_DISPLAY] &= (uint8_t)~ST25R3916_BIT_EFD_O;
	}

	if (lis && !in->listening) {
		state_set(in, regs, ST25R3916_EMUL_PTA_IDLE);
	} else if (!lis && in->state != ST25R3916_EMUL_PTA_POWER_OFF) {
		state_set(in, regs, ST25R3916_EMUL_PTA_POWER_OFF);
	}
	in->listening = lis;
}

/* NFCID1 size from nfc_id, 0 for RFU. DS12484 Table 36; DS13541 Table 37. */
static size_t nfcid1_len(const uint8_t *regs)
{
	switch (FIELD_GET(ST25R3916_FIELD_NFC_ID, regs[ST25R3916_REG_AUXILIARY_DEFINITION])) {
	case LT_NFC_ID_4:
		return 4U;
	case LT_NFC_ID_7:
		return 7U;
	default:
		return 0U;
	}
}

/* The four bytes of cascade level @p level (0 or 1) and BCC. Digital 2.3 section 6.7.2. */
static void level_bytes(const uint8_t *pt, size_t len, unsigned int level, uint8_t out[SDD_RES])
{
	if (len == 4U) {
		memcpy(out, &pt[PT_NFCID1], 4U);
	} else if (level == 0U) {
		out[0] = CT;
		memcpy(&out[1], &pt[PT_NFCID1], 3U);
	} else {
		memcpy(out, &pt[PT_NFCID1 + 3U], 4U);
	}
	out[4] = out[0] ^ out[1] ^ out[2] ^ out[3];
}

static bool starred(enum st25r3916_emul_pta s)
{
	return s == ST25R3916_EMUL_PTA_READY_L1_STAR || s == ST25R3916_EMUL_PTA_READY_L2_STAR;
}

/* Copy an answer of @p n bytes to the reader, if the chip can modulate. */
static void answer(const uint8_t *regs, const uint8_t *buf, size_t n, uint8_t *resp,
		   size_t resp_cap, size_t *resp_bits)
{
	if (resp != NULL) {
		memcpy(resp, buf, MIN(n, resp_cap));
	}
	*resp_bits = 8U * n;
}

/* Collision resolution in a READY state. Returns -ENOTSUP for an NVB not modelled. */
static int ready_frame(struct lt_inst *in, uint8_t *regs, const uint8_t *f, size_t bits, bool sound,
		       uint8_t *resp, size_t resp_cap, size_t *resp_bits)
{
	const uint8_t *pt = st25r3916_emul_lt_pt_memory(in->target);
	size_t len = nfcid1_len(regs);
	bool star = starred(in->state);
	unsigned int level = (in->state == ST25R3916_EMUL_PTA_READY_L1 ||
			      in->state == ST25R3916_EMUL_PTA_READY_L1_STAR)
				     ? 0U
				     : 1U;
	uint8_t sel = (level == 0U) ? SEL_CL1 : SEL_CL2;
	uint8_t cl[SDD_RES];
	uint8_t res[1];

	if (len == 0U) {
		st25r3916_emul_lt_violation(in->target, "nfc_id RFU in passive target mode");
		return 0;
	}
	level_bytes(pt, len, level, cl);
	regs[ST25R3916_REG_PASSIVE_TARGET_INTERRUPT] |= ST25R3916_BIT_I_RXE_PTA;

	if (sound && bits == 16U && f[0] == sel && f[1] == NVB_SDD) {
		answer(regs, cl, SDD_RES, resp, resp_cap, resp_bits);
		return 0;
	}
	if (sound && bits == 8U * (SEL_LEN + CRC_LEN) && f[0] == sel && f[1] == NVB_SEL &&
	    memcmp(&f[2], cl, SDD_RES) == 0 && crc_ok(f, SEL_LEN + CRC_LEN)) {
		bool last = (len == 4U) || level == 1U;

		/* SEL_RES goes with CRC_A (Digital 2.3 section 6.8.2); the reader gets SEL_RES. */
		res[0] = pt[(level == 0U) ? PT_SELR_L1 : PT_SELR_L2];
		answer(regs, res, 1U, resp, resp_cap, resp_bits);
		if (!last) {
			state_set(in, regs,
				  star ? ST25R3916_EMUL_PTA_READY_L2_STAR
				       : ST25R3916_EMUL_PTA_READY_L2);
		} else {
			state_set(in, regs,
				  star ? ST25R3916_EMUL_PTA_ACTIVE_STAR
				       : ST25R3916_EMUL_PTA_ACTIVE);
			in->rx_armed = true;
			regs[ST25R3916_REG_PASSIVE_TARGET_INTERRUPT] |=
				star ? ST25R3916_BIT_I_WU_A_STAR : ST25R3916_BIT_I_WU_A;
		}
		return 0;
	}
	if (sound && bits == 16U && f[0] == sel) {
		return -ENOTSUP;
	}
	state_set(in, regs, star ? ST25R3916_EMUL_PTA_HALT : ST25R3916_EMUL_PTA_IDLE);
	return 0;
}

/* A frame for the host, in ACTIVE or ACTIVE*. */
static int active_frame(struct lt_inst *in, uint8_t *regs, const uint8_t *f, size_t bits,
			uint32_t flags)
{
	size_t len = DIV_ROUND_UP(bits, 8U);
	bool crc_checked =
		(regs[ST25R3916_REG_AUXILIARY_DEFINITION] & ST25R3916_BIT_NO_CRC_RX) == 0U;
	uint8_t err = 0U;

	if (!in->rx_armed) {
		in->lost++;
		return -EBUSY;
	}
	in->rx_armed = false;
	st25r3916_emul_lt_rx(in->target, f, len, (uint8_t)(bits % 8U));
	if (crc_checked && bits >= 8U && ((bits % 8U) != 0U || !crc_ok(f, len))) {
		err |= ST25R3916_BIT_I_CRC;
	}
	if ((flags & ST25R3916_EMUL_READER_BAD_PARITY) != 0U && bits >= 8U) {
		err |= ST25R3916_BIT_I_PAR;
	}
	regs[ST25R3916_REG_ERROR_AND_WAKE_UP_INTERRUPT] |= err;
	regs[ST25R3916_REG_MAIN_INTERRUPT] |= ST25R3916_BIT_I_RXS | ST25R3916_BIT_I_RXE;
	return 0;
}

static int send_locked(struct lt_inst *in, uint8_t *regs, const uint8_t *f, size_t bits,
		       uint32_t flags, uint8_t *resp, size_t resp_cap, size_t *resp_bits)
{
	bool sound =
		(flags & (ST25R3916_EMUL_READER_BAD_CRC | ST25R3916_EMUL_READER_BAD_PARITY)) == 0U;
	uint8_t v = f[0] & 0x7FU;

	if (!in->ext_field || !in->listening) {
		return -ENODEV;
	}
	switch (in->state) {
	case ST25R3916_EMUL_PTA_IDLE:
	case ST25R3916_EMUL_PTA_HALT:
		if (bits == SHORT_BITS &&
		    (v == ALL_REQ || (v == SENS_REQ && in->state == ST25R3916_EMUL_PTA_IDLE))) {
			regs[ST25R3916_REG_PASSIVE_TARGET_INTERRUPT] |= ST25R3916_BIT_I_RXE_PTA;
			answer(regs, st25r3916_emul_lt_pt_memory(in->target) + PT_SENS, 2U, resp,
			       resp_cap, resp_bits);
			state_set(in, regs,
				  (in->state == ST25R3916_EMUL_PTA_HALT)
					  ? ST25R3916_EMUL_PTA_READY_L1_STAR
					  : ST25R3916_EMUL_PTA_READY_L1);
		}
		return 0;
	case ST25R3916_EMUL_PTA_ACTIVE:
	case ST25R3916_EMUL_PTA_ACTIVE_STAR:
		return active_frame(in, regs, f, bits, flags);
	case ST25R3916_EMUL_PTA_POWER_OFF:
		return -ENODEV;
	default:
		return ready_frame(in, regs, f, bits, sound, resp, resp_cap, resp_bits);
	}
}

void st25r3916_emul_reader_field(const struct emul *target, bool on)
{
	struct lt_inst *in = inst_get(target);
	k_spinlock_key_t key = st25r3916_emul_lt_lock(target);
	uint8_t *regs = st25r3916_emul_lt_regs(target);

	in->ext_field = on;
	sync(in, regs);
	st25r3916_emul_lt_unlock(target, key);
}

int st25r3916_emul_reader_send(const struct emul *target, const uint8_t *data, size_t bits,
			       uint32_t flags, uint8_t *resp, size_t resp_cap, size_t *resp_bits)
{
	struct lt_inst *in = inst_get(target);
	uint8_t f[ST25R3916_EMUL_READER_FRAME_MAX + CRC_LEN];
	size_t got = 0U;
	size_t len;
	k_spinlock_key_t key;
	int ret;

	if (data == NULL || bits == 0U || bits > 8U * ST25R3916_EMUL_READER_FRAME_MAX ||
	    ((flags & ST25R3916_EMUL_READER_CRC) != 0U && (bits % 8U) != 0U)) {
		return -EINVAL;
	}
	len = DIV_ROUND_UP(bits, 8U);
	memcpy(f, data, len);
	if ((flags & ST25R3916_EMUL_READER_CRC) != 0U) {
		uint16_t crc = crc_a(f, len);

		if ((flags & ST25R3916_EMUL_READER_BAD_CRC) != 0U) {
			crc ^= 0xFFFFU;
		}
		f[len] = (uint8_t)crc;
		f[len + 1U] = (uint8_t)(crc >> 8);
		bits += 8U * CRC_LEN;
	}

	key = st25r3916_emul_lt_lock(target);
	ret = send_locked(in, st25r3916_emul_lt_regs(target), f, bits, flags, resp, resp_cap, &got);
	st25r3916_emul_lt_unlock(target, key);
	if (resp_bits != NULL) {
		*resp_bits = got;
	}
	return ret;
}

int st25r3916_emul_reader_activate(const struct emul *target, bool wake, uint8_t *sel_res,
				   uint8_t *nfcid1, uint8_t *nfcid1_len)
{
	uint8_t req = wake ? ALL_REQ : SENS_REQ;
	uint8_t sdd[2];
	uint8_t sel[SEL_LEN];
	uint8_t resp[SDD_RES];
	uint8_t id[10];
	size_t id_len = 0U;
	size_t bits = 0U;

	if (st25r3916_emul_reader_send(target, &req, SHORT_BITS, 0U, resp, sizeof(resp), &bits) !=
		    0 ||
	    bits != 16U) {
		return -EIO;
	}
	for (unsigned int level = 0U; level < 3U; level++) {
		sdd[0] = (uint8_t)(SEL_CL1 + 2U * level);
		sdd[1] = NVB_SDD;
		if (st25r3916_emul_reader_send(target, sdd, 16U, 0U, resp, sizeof(resp), &bits) !=
			    0 ||
		    bits != 8U * SDD_RES || (resp[0] ^ resp[1] ^ resp[2] ^ resp[3]) != resp[4]) {
			return -EIO;
		}
		sel[0] = sdd[0];
		sel[1] = NVB_SEL;
		memcpy(&sel[2], resp, SDD_RES);
		if (resp[0] == CT) {
			memcpy(&id[id_len], &resp[1], 3U);
			id_len += 3U;
		} else {
			memcpy(&id[id_len], resp, 4U);
			id_len += 4U;
		}
		if (st25r3916_emul_reader_send(target, sel, 8U * SEL_LEN, ST25R3916_EMUL_READER_CRC,
					       resp, sizeof(resp), &bits) != 0 ||
		    bits != 8U) {
			return -EIO;
		}
		/* The cascade bit b3 of SEL_RES: NFCID1 not complete. Digital 2.3 Table 20. */
		if ((resp[0] & BIT(2)) == 0U) {
			if (sel_res != NULL) {
				*sel_res = resp[0];
			}
			if (nfcid1 != NULL) {
				memcpy(nfcid1, id, id_len);
			}
			if (nfcid1_len != NULL) {
				*nfcid1_len = (uint8_t)id_len;
			}
			return 0;
		}
	}
	return -EIO;
}

enum st25r3916_emul_pta st25r3916_emul_pta_state(const struct emul *target)
{
	struct lt_inst *in = inst_get(target);
	k_spinlock_key_t key = st25r3916_emul_lt_lock(target);
	enum st25r3916_emul_pta s = in->state;

	st25r3916_emul_lt_unlock(target, key);
	return s;
}

bool st25r3916_emul_reader_rx_ready(const struct emul *target)
{
	struct lt_inst *in = inst_get(target);
	k_spinlock_key_t key = st25r3916_emul_lt_lock(target);
	bool ready = in->listening && in->rx_armed &&
		     (in->state == ST25R3916_EMUL_PTA_ACTIVE ||
		      in->state == ST25R3916_EMUL_PTA_ACTIVE_STAR);

	st25r3916_emul_lt_unlock(target, key);
	return ready;
}

uint32_t st25r3916_emul_reader_frame_count(const struct emul *target)
{
	struct lt_inst *in = inst_get(target);
	k_spinlock_key_t key = st25r3916_emul_lt_lock(target);
	uint32_t n = in->log_count;

	st25r3916_emul_lt_unlock(target, key);
	return n;
}

int st25r3916_emul_reader_frame_get(const struct emul *target, uint32_t i,
				    struct st25r3916_emul_reader_frame *out)
{
	struct lt_inst *in = inst_get(target);
	k_spinlock_key_t key = st25r3916_emul_lt_lock(target);
	int ret = -ENOENT;

	if (i < in->log_count && in->log_count - i <= ST25R3916_EMUL_READER_LOG_DEPTH) {
		*out = in->log[i % ST25R3916_EMUL_READER_LOG_DEPTH];
		ret = 0;
	}
	st25r3916_emul_lt_unlock(target, key);
	return ret;
}

uint32_t st25r3916_emul_reader_lost(const struct emul *target)
{
	struct lt_inst *in = inst_get(target);
	k_spinlock_key_t key = st25r3916_emul_lt_lock(target);
	uint32_t n = in->lost;

	st25r3916_emul_lt_unlock(target, key);
	return n;
}

const char *st25r3916_emul_lt_mode_check(const uint8_t *regs)
{
	uint8_t mode = regs[ST25R3916_REG_MODE_DEFINITION];

	if (FIELD_GET(ST25R3916_FIELD_OM, mode) != LT_OM_PT_A) {
		return "transmit command in a target mode other than ISO14443A passive target is "
		       "not modelled";
	}
	if (regs[ST25R3916_REG_BIT_RATE_DEFINITION] != 0U) {
		return "passive target at a bit rate other than fc/128 is not modelled";
	}
	return NULL;
}

void st25r3916_emul_lt_sent(const struct emul *target, const struct st25r3916_emul_rf_frame *rec)
{
	struct lt_inst *in = inst_get(target);

	if (in->state != ST25R3916_EMUL_PTA_ACTIVE && in->state != ST25R3916_EMUL_PTA_ACTIVE_STAR) {
		st25r3916_emul_lt_violation(target,
					    "transmission in target mode while not selected");
	}
	memset(&in->tx, 0, sizeof(in->tx));
	in->tx.len = rec->len;
	in->tx.bits = (size_t)rec->ntx * 8U + rec->last_bits;
	in->tx.crc = rec->tx_crc;
	memcpy(in->tx.data, rec->bytes, MIN((size_t)rec->len, sizeof(in->tx.data)));
	in->tx_pending = true;
	in->rx_armed = false;
}

void st25r3916_emul_lt_tx_end(const struct emul *target)
{
	struct lt_inst *in = inst_get(target);

	if (!in->tx_pending) {
		return;
	}
	in->tx_pending = false;
	if (in->listening && in->ext_field) {
		in->log[in->log_count % ST25R3916_EMUL_READER_LOG_DEPTH] = in->tx;
		in->log_count++;
		in->rx_armed = in->state == ST25R3916_EMUL_PTA_ACTIVE ||
			       in->state == ST25R3916_EMUL_PTA_ACTIVE_STAR;
	}
}

void st25r3916_emul_lt_cmd(const struct emul *target, uint8_t cmd)
{
	struct lt_inst *in = inst_get(target);
	uint8_t *regs = st25r3916_emul_lt_regs(target);

	switch (cmd) {
	case ST25R3916_CMD_GO_TO_SENSE:
		if (in->listening) {
			state_set(in, regs, ST25R3916_EMUL_PTA_IDLE);
		}
		break;
	case ST25R3916_CMD_GO_TO_SLEEP:
		if (in->listening) {
			state_set(in, regs, ST25R3916_EMUL_PTA_HALT);
		}
		break;
	case ST25R3916_CMD_UNMASK_RECEIVE_DATA:
		in->rx_armed = in->state == ST25R3916_EMUL_PTA_ACTIVE ||
			       in->state == ST25R3916_EMUL_PTA_ACTIVE_STAR;
		break;
	case ST25R3916_CMD_SET_DEFAULT:
	case ST25R3916_CMD_SET_DEFAULT + 1:
		in->tx_pending = false;
		sync(in, regs);
		break;
	default:
		break;
	}
}

void st25r3916_emul_lt_reg_write(const struct emul *target, unsigned int addr, uint8_t val)
{
	const uint8_t *regs = st25r3916_emul_lt_regs(target);

	ARG_UNUSED(val);
	if (addr == ST25R3916_REG_PASSIVE_TARGET_MODULATION &&
	    (regs[ST25R3916_REG_MODE_DEFINITION] & ST25R3916_BIT_TARG) != 0U) {
		st25r3916_emul_lt_violation(target,
					    "Passive target modulation written in a target mode");
	}
}

void st25r3916_emul_lt_regs_changed(const struct emul *target)
{
	struct lt_inst *in = inst_get(target);
	const uint8_t *regs = st25r3916_emul_lt_regs(target);
	bool own = own_field(regs);

	if (own && !in->own_field) {
		st25r3916_emul_lt_violation(target,
					    "tx_en in a target mode: the chip drives a field "
					    "of its own (Table 24 note 2)");
	}
	in->own_field = own;
	sync(in, st25r3916_emul_lt_regs(target));
}

void st25r3916_emul_lt_reset(const struct emul *target)
{
	struct lt_inst *in = inst_get(target);
	k_spinlock_key_t key = st25r3916_emul_lt_lock(target);

	memset(in, 0, sizeof(*in));
	in->target = target;
	st25r3916_emul_lt_unlock(target, key);
}
