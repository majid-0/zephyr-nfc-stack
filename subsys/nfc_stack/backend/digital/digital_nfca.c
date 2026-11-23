/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9 to 1.11, 3.1, 6.3 to 6.10,
 *          B.2;
 *          Zephyr 4.5 include/zephyr/sys/crc.h and subsys/crc/crc16_sw.c (CRC routine);
 *          ST DS12484 Rev 8 section 4.2.7, DS13541 Rev 11 section 4.2.6 and Table 48 (timer start),
 *          DS12484 and DS13541 Table 68 (collision position)
 */

/*
 * NFC-A poll commands at 106 kbit/s; the contract of every function is in
 * digital_nfca.h. Each command function builds its frame on its own stack,
 * hands it to nfcs_dig_nfca_frame() and turns the chip's answer into one of
 * the three error kinds of the Digital 2.3 glossary (section 1.11).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <nfc_stack/drivers/st25r3916.h>

#include "digital_nfca.h"

LOG_MODULE_DECLARE(nfc_stack_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

/*
 * CRC_A needs Zephyr's software crc16_ccitt(): with the CRC hardware handler
 * and its CCITT routine, crc16_ccitt() calls a driver instead, which can fail
 * and then returns 0 (subsys/crc/crc_hardware.c).
 */
BUILD_ASSERT(!(IS_ENABLED(CONFIG_CRC_HW_HANDLER) && IS_ENABLED(CONFIG_CRC16_CCITT)),
	     "the NFC digital backend computes CRC_A with the software crc16_ccitt(); set "
	     "CONFIG_CRC_HW_HANDLER=n (or CONFIG_CRC16_CCITT=n) for this build");

/*
 * The mask receive time (digital_nfca.h, a stated departure): whole steps of
 * the chip's timer, within its limits, and ending before the earliest start
 * of an on-time answer under either reading of where the chip's timers
 * start, so that no valid answer is hidden; the value is tuned on the bench
 * (digital_nfca.h). It cannot meet Digital 2.3
 * Req 6.10.1.5 (NFCS_DIG_NFCA_IGNORE_0_FC, NFCS_DIG_NFCA_IGNORE_1_FC) and
 * stays below both.
 */
BUILD_ASSERT((NFCS_DIG_NFCA_MASK_RX_FC % ST25R3916_NFCA_MASK_RX_STEP_FC) == 0U);
BUILD_ASSERT(NFCS_DIG_NFCA_MASK_RX_FC >= ST25R3916_NFCA_MASK_RX_FC_MIN);
BUILD_ASSERT(NFCS_DIG_NFCA_MASK_RX_FC <= ST25R3916_NFCA_MASK_RX_FC_MAX);
BUILD_ASSERT(NFCS_DIG_NFCA_MASK_RX_FC < NFCS_DIG_NFCA_ANSWER_EARLIEST_FC);
BUILD_ASSERT(NFCS_DIG_NFCA_MASK_RX_FC < NFCS_DIG_NFCA_IGNORE_0_FC);
BUILD_ASSERT(NFCS_DIG_NFCA_MASK_RX_FC < NFCS_DIG_NFCA_IGNORE_1_FC);

/*
 * The rest of FDT_A,PP,SLP_REQ,MIN that nfcs_dig_nfca_slp_req() waits, the
 * wait before every frame making up the remainder (digital_nfca.h).
 */
#define SLP_REQ_REST_US (NFCS_DIG_NFCA_FDT_PP_SLP_REQ_MIN_US - NFCS_DIG_NFCA_FDT_POLL_MIN_US)
BUILD_ASSERT(NFCS_DIG_NFCA_FDT_PP_SLP_REQ_MIN_US > NFCS_DIG_NFCA_FDT_POLL_MIN_US);

/* Bits of a whole SDD frame: SEL_CMD, SEL_PAR, NFCID1 CLn, BCC. Digital 2.3 section 6.3.4. */
#define SDD_FRAME_BITS (NFCS_DIG_NFCA_SDD_HDR_BITS + NFCS_DIG_NFCA_SDD_RES_BITS)

/* Bytes of an SDD_REQ at most: SEL_CMD, SEL_PAR and a whole NFCID1 CLn. */
#define SDD_REQ_MAX_LEN (2U + NFCS_DIG_NFCA_CLN_LEN)

/* Bytes of a SEL_REQ before CRC_A: SEL_CMD, SEL_PAR, NFCID1 CLn, BCC. Digital 2.3 Table 18. */
#define SEL_REQ_LEN (2U + NFCS_DIG_NFCA_CLN_LEN + 1U)

/* Bytes of a SEL_RES before CRC_A. Digital 2.3 section 6.8.2, Table 20. */
#define SEL_RES_LEN 1U

static const uint8_t sel_cmd[NFCS_DIG_NFCA_LEVELS_MAX] = {
	NFCS_DIG_NFCA_SEL_CMD_CL1,
	NFCS_DIG_NFCA_SEL_CMD_CL2,
	NFCS_DIG_NFCA_SEL_CMD_CL3,
};

/* BCC: exclusive-OR of the four CLn bytes. Digital 2.3 Reqs 6.7.2.10 and 6.7.2.14. */
static uint8_t bcc(const uint8_t cln[NFCS_DIG_NFCA_CLN_LEN])
{
	return cln[0] ^ cln[1] ^ cln[2] ^ cln[3];
}

static bool bit_get(const uint8_t *s, unsigned int i)
{
	return (s[i / 8U] & BIT(i % 8U)) != 0U;
}

static void bit_put(uint8_t *s, unsigned int i, bool v)
{
	if (v) {
		s[i / 8U] |= (uint8_t)BIT(i % 8U);
	} else {
		s[i / 8U] &= (uint8_t)~BIT(i % 8U);
	}
}

uint16_t nfcs_dig_nfca_crc_a(const uint8_t *data, size_t len)
{
	/* Seed and no final XOR: Digital 2.3 Req 6.4.1.3; see the assumption in the header. */
	return crc16_ccitt(NFCS_DIG_NFCA_CRC_A_PRESET, data, len);
}

/* The odd parity bit of @p byte: 1 when its count of 1s is even. Digital 2.3 Req 6.3.3.1. */
static uint8_t odd_parity(uint8_t byte)
{
	return ((sys_count_bits(&byte, sizeof(byte)) % 2U) == 0U) ? 1U : 0U;
}

uint8_t nfcs_dig_nfca_last_bit(const struct st25r3916_nfca_frame *frame)
{
	const uint8_t last_data = NFCS_DIG_NFCA_SHORT_FRAME_BITS - 1U;
	uint16_t crc;

	switch (frame->kind) {
	case ST25R3916_NFCA_TX_REQA:
		return (NFCS_DIG_NFCA_SENS_REQ >> last_data) & 1U;
	case ST25R3916_NFCA_TX_WUPA:
		return (NFCS_DIG_NFCA_ALL_REQ >> last_data) & 1U;
	default:
		break;
	}

	if (frame->tx_last_bits != 0U) {
		return (frame->tx[frame->tx_len - 1U] >> (frame->tx_last_bits - 1U)) & 1U;
	}

	if ((frame->flags & ST25R3916_NFCA_TX_CRC) != 0U) {
		/* CRC_A2, the high byte, goes last. Digital 2.3 Req 6.4.1.3. */
		crc = nfcs_dig_nfca_crc_a(frame->tx, frame->tx_len);
		return odd_parity((uint8_t)(crc >> 8));
	}

	return odd_parity(frame->tx[frame->tx_len - 1U]);
}

/*
 * The receive times of an NFC-A command: Digital 2.3 Req 6.10.1.3, and the
 * mask that departs from Req 6.10.1.5 (digital_nfca.h).
 */
static void command_times(struct st25r3916_nfca_frame *frame)
{
	uint8_t last = nfcs_dig_nfca_last_bit(frame);

	frame->mask_rx_fc = NFCS_DIG_NFCA_MASK_RX_FC;
	frame->no_response_fc = NFCS_DIG_NFCA_NRT_FC(last);
	LOG_DBG("last bit %u: answers ignored for %u fc, none after %u fc", last, frame->mask_rx_fc,
		frame->no_response_fc);
}

int nfcs_dig_nfca_frame(const struct device *chip, const atomic_t *cancel,
			struct st25r3916_nfca_frame *frame)
{
	int ret;

	if (atomic_get(cancel) != 0) {
		LOG_DBG("frame not sent: cancelled");
		return -ECANCELED;
	}

	/* FDT_A,POLL,MIN since the previous frame returned. Digital 2.3 Reqs 6.10.3.1, 6.10.2.1. */
	k_busy_wait(NFCS_DIG_NFCA_FDT_POLL_MIN_US);

	/* The chip's codes pass on as they are, but for a frame it refused. */
	ret = st25r3916_nfca_transceive(chip, frame);
	if (ret == -EINVAL) {
		LOG_ERR("chip refused a frame this layer built (kind %d, flags 0x%x, %zu bytes)",
			frame->kind, frame->flags, frame->tx_len);
		return -EIO;
	}
	if (ret == -EIO) {
		LOG_DBG("transceive failed: chip error");
	}

	return ret;
}

int nfcs_dig_nfca_sens_req(const struct device *chip, const atomic_t *cancel, bool all_req,
			   uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN])
{
	const char *name = all_req ? "ALL_REQ" : "SENS_REQ";
	uint8_t rx[NFCS_DIG_NFCA_SENS_RES_LEN];
	struct st25r3916_nfca_frame frame = {
		/* REQA is SENS_REQ, WUPA is ALL_REQ: Digital 2.3 Tables 8 and 7. */
		.kind = all_req ? ST25R3916_NFCA_TX_WUPA : ST25R3916_NFCA_TX_REQA,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	bool sdd_0;
	bool conf_1100;
	int ret;

	command_times(&frame);
	LOG_DBG("tx %s", name);

	ret = nfcs_dig_nfca_frame(chip, cancel, &frame);
	if (ret == -EMSGSIZE) {
		LOG_DBG("%s: SENS_RES too long (Protocol Error)", name);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("%s: no usable answer (%d)", name, ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(rx, frame.rx_len, "rx SENS_RES");

	if (frame.rx_last_bits != 0U) {
		LOG_DBG("%s: SENS_RES ends in a partial byte, %u bits (Transmission Error)", name,
			frame.rx_last_bits);
		return -EBADMSG;
	}

	if (frame.rx_len != NFCS_DIG_NFCA_SENS_RES_LEN) {
		LOG_DBG("%s: SENS_RES of %zu bytes (Protocol Error)", name, frame.rx_len);
		return -EPROTO;
	}

	/*
	 * Digital 2.3 Req 6.6.3.9: SDD code 00000b with platform information other
	 * than 1100b is a Syntax Error. Every other value is accepted (Req 6.6.3.5).
	 */
	sdd_0 = (rx[0] & NFCS_DIG_NFCA_SENS_RES_SDD) == 0U;
	conf_1100 = (rx[1] & NFCS_DIG_NFCA_SENS_RES_CONF) == NFCS_DIG_NFCA_SENS_RES_CONF_1100;
	if (sdd_0 && !conf_1100) {
		LOG_DBG("%s: SENS_RES %02x %02x breaks Req 6.6.3.9 (Syntax Error)", name, rx[0],
			rx[1]);
		return -EPROTO;
	}

	memcpy(sens_res, rx, NFCS_DIG_NFCA_SENS_RES_LEN);

	return 0;
}

int nfcs_dig_nfca_sdd_collision(uint8_t sent, uint8_t collision_bytes, uint8_t collision_bits,
				uint8_t *known)
{
	unsigned int pos;
	unsigned int cln_bits;

	if (sent > NFCS_DIG_NFCA_CLN_BITS) {
		LOG_DBG("%u CLn bits sent, above %u", sent, NFCS_DIG_NFCA_CLN_BITS);
		return -EINVAL;
	}

	if (collision_bits > 7U) {
		LOG_DBG("collision bit count %u above 7", collision_bits);
		return -EIO;
	}

	/*
	 * The first collided bit, counted from the first bit of the frame sent:
	 * the origin seen on the bench, 2026-11-17, on an ST25R3916B with two
	 * tags stacked (byte 3, bit 1 in most rounds for SDD_REQ 93 20, later
	 * differing bits in the rest; digital_nfca.h).
	 */
	pos = (8U * collision_bytes) + collision_bits;

	/*
	 * The datasheets do not promise that a position is valid, and a framing
	 * error can be reported as a collision (DS12484 and DS13541 Table 68).
	 * A position that does not fit the frame is therefore damage on air
	 * (Transmission Error). Separately, seen on the bench, 2026-11-17: a
	 * damaged answer from one tag was reported with a collision position that
	 * fits the frame (byte 2, bit 1), which this function takes as a
	 * collision between two tags and the stack tries to resolve; seen only
	 * with a mask that ended too late (1024/fc to 1152/fc) and once in a row
	 * with the first-stage gain at 7 (rg1x7).
	 */
	if (pos >= SDD_FRAME_BITS) {
		LOG_DBG("collision at frame bit %u, past the %u-bit SDD frame (Transmission Error)",
			pos, SDD_FRAME_BITS);
		return -EBADMSG;
	}

	if (pos < (NFCS_DIG_NFCA_SDD_HDR_BITS + sent)) {
		LOG_DBG("collision at frame bit %u, inside the %u bits sent (Transmission Error)",
			pos, NFCS_DIG_NFCA_SDD_HDR_BITS + sent);
		return -EBADMSG;
	}

	cln_bits = pos - NFCS_DIG_NFCA_SDD_HDR_BITS;
	if (cln_bits >= NFCS_DIG_NFCA_CLN_BITS) {
		/*
		 * Every CLn bit came before the collision. The BCC is verified only
		 * for an answer without collision (Digital 2.3 Reqs 6.7.2.10 and
		 * 6.7.2.14); the SEL_REQ that follows is the check (digital_nfca.h).
		 */
		LOG_DBG("collision in the BCC, bit %u of the SDD_RES: all %u CLn bits known",
			cln_bits, NFCS_DIG_NFCA_CLN_BITS);
		cln_bits = NFCS_DIG_NFCA_CLN_BITS;
	}

	*known = (uint8_t)cln_bits;

	return 0;
}

int nfcs_dig_nfca_sdd_res(uint8_t sdd_res[NFCS_DIG_NFCA_SDD_RES_LEN], uint8_t sent,
			  const struct st25r3916_nfca_frame *frame, uint8_t *known)
{
	/* CLn bit at which rx[0] bit 0 sits: the start of the byte the SDD_REQ ended in. */
	unsigned int base;
	unsigned int rx_end;
	uint8_t k;
	int ret;

	if (sent > NFCS_DIG_NFCA_CLN_BITS) {
		LOG_DBG("%u CLn bits sent, above %u", sent, NFCS_DIG_NFCA_CLN_BITS);
		return -EINVAL;
	}

	base = 8U * (sent / 8U);

	if (frame->rx_len == 0U) {
		/* No bit is never what an SDD_REQ allows. Digital 2.3 Req 6.7.2.12. */
		LOG_DBG("SDD_RES with no bit (Protocol Error)");
		return -EPROTO;
	}

	/* CLn bit just after the last one the answer holds. */
	rx_end = base + (8U * frame->rx_len);
	if (frame->rx_last_bits != 0U) {
		rx_end -= 8U - frame->rx_last_bits;
	}

	if (!frame->collision) {
		/* 40 - sent bits, in 5 - sent / 8 bytes: Digital 2.3 Reqs 6.7.2.12, 6.7.2.13. */
		if ((frame->rx_last_bits != 0U) ||
		    (frame->rx_len != (NFCS_DIG_NFCA_SDD_RES_LEN - (sent / 8U)))) {
			LOG_DBG("SDD_RES of %zu bytes and %u bits, %u bits expected (Protocol "
				"Error)",
				frame->rx_len, frame->rx_last_bits,
				NFCS_DIG_NFCA_SDD_RES_BITS - sent);
			return -EPROTO;
		}
		k = NFCS_DIG_NFCA_SDD_RES_BITS;
	} else {
		ret = nfcs_dig_nfca_sdd_collision(sent, frame->collision_bytes,
						  frame->collision_bits, &k);
		if (ret != 0) {
			return ret;
		}
		if (rx_end < k) {
			/* As in nfcs_dig_nfca_sdd_collision(): damage, not a chip fault. */
			LOG_DBG("collision at CLn bit %u, answer holds bits up to %u only "
				"(Transmission Error)",
				k, rx_end);
			return -EBADMSG;
		}
	}

	/* Answer bits from @p sent up to the first collided one; clear the rest. */
	for (unsigned int i = sent; i < NFCS_DIG_NFCA_SDD_RES_BITS; i++) {
		bit_put(sdd_res, i, (i < k) && bit_get(frame->rx, i - base));
	}

	*known = k;

	return 0;
}

int nfcs_dig_nfca_sdd_req(const struct device *chip, const atomic_t *cancel, uint8_t level,
			  uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *bits)
{
	uint8_t tx[SDD_REQ_MAX_LEN] = {0};
	uint8_t rx[NFCS_DIG_NFCA_SDD_RES_LEN];
	uint8_t res[NFCS_DIG_NFCA_SDD_RES_LEN] = {0};
	struct st25r3916_nfca_frame frame = {
		.kind = ST25R3916_NFCA_TX_DATA,
		/* No CRC on SDD_REQ and SDD_RES: Digital 2.3 Table 5. */
		.flags = ST25R3916_NFCA_ANTICOLLISION,
		.tx = tx,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	uint8_t n;
	uint8_t known;
	int ret;

	if ((level < 1U) || (level > NFCS_DIG_NFCA_LEVELS_MAX) ||
	    (*bits > NFCS_DIG_NFCA_CLN_BITS)) {
		LOG_DBG("SDD_REQ: level %u or %u bits out of range", level, *bits);
		return -EINVAL;
	}

	n = *bits;

	/* Digital 2.3 Table 12: SEL_CMD, SEL_PAR, then the first n bits of CLn. */
	tx[0] = sel_cmd[level - 1U];
	tx[1] = NFCS_DIG_NFCA_SEL_PAR(NFCS_DIG_NFCA_SDD_HDR_BITS + n);
	memcpy(&tx[2], cln, DIV_ROUND_UP(n, 8U));
	if ((n % 8U) != 0U) {
		tx[2U + (n / 8U)] &= (uint8_t)BIT_MASK(n % 8U);
	}
	frame.tx_len = 2U + DIV_ROUND_UP(n, 8U);
	frame.tx_last_bits = n % 8U;

	command_times(&frame);
	LOG_HEXDUMP_DBG(tx, frame.tx_len, "tx SDD_REQ");

	ret = nfcs_dig_nfca_frame(chip, cancel, &frame);
	if (ret == -EMSGSIZE) {
		LOG_DBG("SDD_REQ CL%u: SDD_RES too long (Protocol Error)", level);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("SDD_REQ CL%u: no usable answer (%d)", level, ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(rx, frame.rx_len, "rx SDD_RES");
	LOG_DBG("SDD_RES: %u last bits, collision %d at byte %u bit %u", frame.rx_last_bits,
		frame.collision, frame.collision_bytes, frame.collision_bits);

	memcpy(res, cln, NFCS_DIG_NFCA_CLN_LEN);
	ret = nfcs_dig_nfca_sdd_res(res, n, &frame, &known);
	/* Its only -EINVAL is for n, which was checked above. */
	__ASSERT_NO_MSG(ret != -EINVAL);
	if (ret != 0) {
		LOG_DBG("SDD_REQ CL%u: SDD_RES rejected (%d)", level, ret);
		return ret;
	}

	/* Only an answer without collision has its BCC checked: Digital 2.3 Reqs 6.7.2.10, .14. */
	if (known == NFCS_DIG_NFCA_SDD_RES_BITS) {
		if (bcc(res) != res[NFCS_DIG_NFCA_CLN_LEN]) {
			LOG_DBG("SDD_REQ CL%u: BCC %02x, %02x expected (Transmission Error)", level,
				res[NFCS_DIG_NFCA_CLN_LEN], bcc(res));
			return -EBADMSG;
		}
		known = NFCS_DIG_NFCA_CLN_BITS;
	}

	memcpy(cln, res, NFCS_DIG_NFCA_CLN_LEN);
	*bits = known;

	LOG_DBG("SDD_REQ CL%u: %u CLn bits known", level, known);

	return 0;
}

int nfcs_dig_nfca_sel_req(const struct device *chip, const atomic_t *cancel, uint8_t level,
			  const uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *sel_res)
{
	uint8_t tx[SEL_REQ_LEN];
	uint8_t rx[SEL_RES_LEN];
	struct st25r3916_nfca_frame frame = {
		.kind = ST25R3916_NFCA_TX_DATA,
		/* SEL_REQ and SEL_RES carry CRC_A: Digital 2.3 Table 5. */
		.flags = ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC,
		.tx = tx,
		.tx_len = sizeof(tx),
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	int ret;

	if ((level < 1U) || (level > NFCS_DIG_NFCA_LEVELS_MAX)) {
		LOG_DBG("SEL_REQ: level %u out of range", level);
		return -EINVAL;
	}

	/* Digital 2.3 Table 18. */
	tx[0] = sel_cmd[level - 1U];
	tx[1] = NFCS_DIG_NFCA_SEL_REQ_PAR;
	memcpy(&tx[2], cln, NFCS_DIG_NFCA_CLN_LEN);
	tx[2U + NFCS_DIG_NFCA_CLN_LEN] = bcc(cln);

	command_times(&frame);
	LOG_HEXDUMP_DBG(tx, sizeof(tx), "tx SEL_REQ");

	ret = nfcs_dig_nfca_frame(chip, cancel, &frame);
	if (ret == -EMSGSIZE) {
		LOG_DBG("SEL_REQ CL%u: SEL_RES longer than one byte (Protocol Error)", level);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("SEL_REQ CL%u: no usable answer (%d)", level, ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(rx, frame.rx_len, "rx SEL_RES");

	/* With RX_CRC and rx_cap 1 the chip returns 0 only for one whole byte. */
	__ASSERT_NO_MSG((frame.rx_len == SEL_RES_LEN) && (frame.rx_last_bits == 0U));

	*sel_res = rx[0];

	return 0;
}

int nfcs_dig_nfca_slp_req(const struct device *chip, const atomic_t *cancel)
{
	static const uint8_t tx[] = {NFCS_DIG_NFCA_SLP_REQ_0, NFCS_DIG_NFCA_SLP_REQ_1};
	uint8_t rx[1];
	struct st25r3916_nfca_frame frame = {
		.kind = ST25R3916_NFCA_TX_DATA,
		/* SLP_REQ carries CRC_A: Digital 2.3 Table 5. */
		.flags = ST25R3916_NFCA_TX_CRC,
		.tx = tx,
		.tx_len = sizeof(tx),
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	int ret;

	command_times(&frame);
	LOG_HEXDUMP_DBG(tx, sizeof(tx), "tx SLP_REQ");

	ret = nfcs_dig_nfca_frame(chip, cancel, &frame);
	switch (ret) {
	case 0:
		LOG_HEXDUMP_DBG(rx, frame.rx_len, "rx after SLP_REQ, ignored");
		break;
	case -ETIMEDOUT:
	case -EBADMSG:
	case -EMSGSIZE:
		/* No answer is defined; the command counts as acknowledged (Req 6.9.2.1). */
		break;
	default:
		LOG_DBG("SLP_REQ not sent (%d)", ret);
		return ret;
	}

	/* FDT_A,PP,SLP_REQ,MIN with the next frame's wait. Digital 2.3 Req 6.10.2.1. */
	LOG_DBG("SLP_REQ sent, %u us more before the next frame", SLP_REQ_REST_US);
	k_busy_wait(SLP_REQ_REST_US);

	return 0;
}
