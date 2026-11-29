/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9 to 1.11, 3.1, 6.3 to 6.10,
 *          B.2;
 *          Zephyr 4.5 include/zephyr/sys/crc.h and subsys/crc/crc16_sw.c (CRC routine)
 */

/*
 * NFC-A poll commands at 106 kbit/s; the contract of every function is in
 * digital_nfca.h. Each command function builds its frame on its own stack,
 * hands it to nfcs_dig_nfca_frame() and turns the radio's answer into one of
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

#include <nfc_stack/rf.h>

#include "digital_nfca.h"

LOG_MODULE_DECLARE(nfcs_l2_digital, CONFIG_NFC_STACK_DIGITAL_LOG_LEVEL);

/*
 * CRC_A needs Zephyr's software crc16_ccitt(): with the CRC hardware handler
 * and its CCITT routine, crc16_ccitt() calls a driver instead, which can fail
 * and then returns 0 (subsys/crc/crc_hardware.c).
 */
BUILD_ASSERT(!(IS_ENABLED(CONFIG_CRC_HW_HANDLER) && IS_ENABLED(CONFIG_CRC16_CCITT)),
	     "the NFC digital backend computes CRC_A with the software crc16_ccitt(); set "
	     "CONFIG_CRC_HW_HANDLER=n (or CONFIG_CRC16_CCITT=n) for this build");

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

uint8_t nfcs_dig_nfca_last_bit(const struct nfcs_rf_frame *frame)
{
	size_t bytes = DIV_ROUND_UP(frame->tx_bits, 8U);
	uint8_t last_bits = (uint8_t)(frame->tx_bits % 8U);
	uint16_t crc;

	/* A short frame, or an SDD frame split inside a byte: no parity after it. */
	if (last_bits != 0U) {
		return (frame->tx[bytes - 1U] >> (last_bits - 1U)) & 1U;
	}

	if ((frame->flags & NFCS_RF_TX_CRC) != 0U) {
		/* CRC_A2, the high byte, goes last. Digital 2.3 Req 6.4.1.3. */
		crc = nfcs_dig_nfca_crc_a(frame->tx, bytes);
		return odd_parity((uint8_t)(crc >> 8));
	}

	return odd_parity(frame->tx[bytes - 1U]);
}

/*
 * The frame waiting time of an NFC-A command: FDT_A,LISTEN,MIN by its last
 * bit (Digital 2.3 Req 6.10.1.3) and the margin of digital_nfca.h.
 */
static void command_times(struct nfcs_rf_frame *frame)
{
	uint8_t last = nfcs_dig_nfca_last_bit(frame);

	frame->fwt_fc = NFCS_DIG_NFCA_NRT_FC(last);
	LOG_DBG("last bit %u: no answer after %u fc", last, frame->fwt_fc);
}

int nfcs_dig_nfca_frame(const struct nfcs_rf *rf, const atomic_t *cancel,
			struct nfcs_rf_frame *frame)
{
	int ret;

	if (atomic_get(cancel) != 0) {
		LOG_DBG("frame not sent: cancelled");
		return -ECANCELED;
	}

	/* FDT_A,POLL,MIN since the previous frame returned. Digital 2.3 Reqs 6.10.3.1, 6.10.2.1. */
	k_busy_wait(NFCS_DIG_NFCA_FDT_POLL_MIN_US);

	frame->rx_bits = 0U;
	frame->rx_status = 0U;
	frame->coll_bit = 0U;
	ret = nfcs_rf_transceive(rf, frame);
	switch (ret) {
	case 0:
	case -ETIMEDOUT:
	case -EBADMSG:
	case -EMSGSIZE:
	case -ECANCELED:
		break;
	case -EIO:
		LOG_DBG("transceive failed: chip error");
		break;
	default:
		/* -EINVAL, -ENOTSUP, -EBUSY: the radio refused a frame this layer built. */
		LOG_ERR("radio refused a frame this layer built (%d; flags 0x%x, %zu bits)", ret,
			frame->flags, frame->tx_bits);
		ret = -EIO;
		break;
	}

	return ret;
}

int nfcs_dig_nfca_sens_req(const struct nfcs_rf *rf, const atomic_t *cancel, bool all_req,
			   uint8_t sens_res[NFCS_DIG_NFCA_SENS_RES_LEN])
{
	const char *name = all_req ? "ALL_REQ" : "SENS_REQ";
	/* Digital 2.3 Tables 8 and 7: 7-bit short frames. */
	const uint8_t tx[1] = {all_req ? NFCS_DIG_NFCA_ALL_REQ : NFCS_DIG_NFCA_SENS_REQ};
	uint8_t rx[NFCS_DIG_NFCA_SENS_RES_LEN];
	struct nfcs_rf_frame frame = {
		.flags = NFCS_RF_SHORT_FRAME,
		.tx = tx,
		.tx_bits = NFCS_DIG_NFCA_SHORT_FRAME_BITS,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	bool sdd_0;
	bool conf_1100;
	int ret;

	command_times(&frame);
	LOG_DBG("tx %s", name);

	ret = nfcs_dig_nfca_frame(rf, cancel, &frame);
	if (ret == -EMSGSIZE) {
		LOG_DBG("%s: SENS_RES too long (Protocol Error)", name);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("%s: no usable answer (%d)", name, ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(rx, DIV_ROUND_UP(frame.rx_bits, 8U), "rx SENS_RES");

	if ((frame.rx_bits % 8U) != 0U) {
		LOG_DBG("%s: SENS_RES ends in a partial byte, %zu bits (Transmission Error)", name,
			frame.rx_bits);
		return -EBADMSG;
	}

	if (frame.rx_bits != (8U * NFCS_DIG_NFCA_SENS_RES_LEN)) {
		LOG_DBG("%s: SENS_RES of %zu bytes (Protocol Error)", name, frame.rx_bits / 8U);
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

	(void)memcpy(sens_res, rx, NFCS_DIG_NFCA_SENS_RES_LEN);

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
		LOG_DBG("collision bit index %u above 7", collision_bits);
		return -EIO;
	}

	/* The first collided bit, counted from the first bit of the frame sent. */
	pos = (8U * (uint32_t)collision_bytes) + collision_bits;

	/*
	 * A radio need not promise a valid position, and damage can be reported
	 * as a collision: a position that does not fit the frame is damage on
	 * air (Transmission Error). A damaged answer whose position does fit is
	 * taken as a collision between two devices, which collision resolution
	 * then tries to resolve.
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
			  const struct nfcs_rf_frame *frame, bool collision, uint8_t *known)
{
	unsigned int rx_end;
	unsigned int pos;
	uint8_t k;
	int ret;

	if (sent > NFCS_DIG_NFCA_CLN_BITS) {
		LOG_DBG("%u CLn bits sent, above %u", sent, NFCS_DIG_NFCA_CLN_BITS);
		return -EINVAL;
	}

	if (frame->rx_bits == 0U) {
		/* No bit is never what an SDD_REQ allows. Digital 2.3 Req 6.7.2.12. */
		LOG_DBG("SDD_RES with no bit (Protocol Error)");
		return -EPROTO;
	}

	/* CLn bit just after the last one the answer holds; rx bit 0 is CLn bit @p sent. */
	rx_end = sent + frame->rx_bits;

	if (!collision) {
		/* 40 - sent bits: Digital 2.3 Reqs 6.7.2.12, 6.7.2.13. */
		if (frame->rx_bits != (NFCS_DIG_NFCA_SDD_RES_BITS - sent)) {
			LOG_DBG("SDD_RES of %zu bits, %u bits expected (Protocol Error)",
				frame->rx_bits, NFCS_DIG_NFCA_SDD_RES_BITS - sent);
			return -EPROTO;
		}
		k = NFCS_DIG_NFCA_SDD_RES_BITS;
	} else {
		/* The collided bit as a frame bit: SEL_CMD, SEL_PAR and the bits sent first. */
		pos = NFCS_DIG_NFCA_SDD_HDR_BITS + sent + frame->coll_bit;
		if ((pos / 8U) > (uint32_t)UINT8_MAX) {
			LOG_DBG("collision at frame bit %u (Transmission Error)", pos);
			return -EBADMSG;
		}
		ret = nfcs_dig_nfca_sdd_collision(sent, (uint8_t)(pos / 8U), (uint8_t)(pos % 8U),
						  &k);
		if (ret != 0) {
			return ret;
		}
		if (rx_end < k) {
			/* As in nfcs_dig_nfca_sdd_collision(): damage, not a radio fault. */
			LOG_DBG("collision at CLn bit %u, answer holds bits up to %u only "
				"(Transmission Error)",
				k, rx_end);
			return -EBADMSG;
		}
	}

	/* Answer bits from @p sent up to the first collided one; clear the rest. */
	for (unsigned int i = sent; i < NFCS_DIG_NFCA_SDD_RES_BITS; i++) {
		bit_put(sdd_res, i, (i < k) && bit_get(frame->rx, i - sent));
	}

	*known = k;

	return 0;
}

int nfcs_dig_nfca_sdd_req(const struct nfcs_rf *rf, const atomic_t *cancel, uint8_t level,
			  uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *bits)
{
	uint8_t tx[SDD_REQ_MAX_LEN] = {0};
	uint8_t rx[NFCS_DIG_NFCA_SDD_RES_LEN];
	uint8_t res[NFCS_DIG_NFCA_SDD_RES_LEN] = {0};
	struct nfcs_rf_frame frame = {
		/* No CRC on SDD_REQ and SDD_RES: Digital 2.3 Table 5. */
		.flags = NFCS_RF_SDD_FRAME,
		.tx = tx,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};
	bool collision = false;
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
	(void)memcpy(&tx[2], cln, DIV_ROUND_UP(n, 8U));
	if ((n % 8U) != 0U) {
		tx[2U + (n / 8U)] &= (uint8_t)BIT_MASK((uint32_t)n % 8U);
	}
	frame.tx_bits = NFCS_DIG_NFCA_SDD_HDR_BITS + (size_t)n;

	command_times(&frame);
	LOG_HEXDUMP_DBG(tx, DIV_ROUND_UP(frame.tx_bits, 8U), "tx SDD_REQ");

	ret = nfcs_dig_nfca_frame(rf, cancel, &frame);
	if ((ret == -EBADMSG) && (frame.rx_status == NFCS_RF_RX_COLLISION)) {
		if (!nfcs_rf_has(rf, NFCS_RF_FEAT_COLLISION_POS)) {
			/* Without a position the collision cannot be resolved here. */
			LOG_DBG("SDD_REQ CL%u: collision, the radio gives no position", level);
			return -EBADMSG;
		}
		collision = true;
		ret = 0;
	}
	if (ret == -EMSGSIZE) {
		LOG_DBG("SDD_REQ CL%u: SDD_RES too long (Protocol Error)", level);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("SDD_REQ CL%u: no usable answer (%d)", level, ret);
		return ret;
	}

	LOG_HEXDUMP_DBG(rx, DIV_ROUND_UP(frame.rx_bits, 8U), "rx SDD_RES");
	LOG_DBG("SDD_RES: %zu bits, collision %d at answer bit %u", frame.rx_bits, collision,
		frame.coll_bit);

	(void)memcpy(res, cln, NFCS_DIG_NFCA_CLN_LEN);
	ret = nfcs_dig_nfca_sdd_res(res, n, &frame, collision, &known);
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

	(void)memcpy(cln, res, NFCS_DIG_NFCA_CLN_LEN);
	*bits = known;

	LOG_DBG("SDD_REQ CL%u: %u CLn bits known", level, known);

	return 0;
}

int nfcs_dig_nfca_sel_req(const struct nfcs_rf *rf, const atomic_t *cancel, uint8_t level,
			  const uint8_t cln[NFCS_DIG_NFCA_CLN_LEN], uint8_t *sel_res)
{
	uint8_t tx[SEL_REQ_LEN];
	uint8_t rx[SEL_RES_LEN];
	struct nfcs_rf_frame frame = {
		/* SEL_REQ and SEL_RES carry CRC_A: Digital 2.3 Table 5. */
		.flags = NFCS_RF_TX_CRC | NFCS_RF_RX_CRC,
		.tx = tx,
		.tx_bits = 8U * sizeof(tx),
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
	(void)memcpy(&tx[2], cln, NFCS_DIG_NFCA_CLN_LEN);
	tx[2U + NFCS_DIG_NFCA_CLN_LEN] = bcc(cln);

	command_times(&frame);
	LOG_HEXDUMP_DBG(tx, sizeof(tx), "tx SEL_REQ");

	ret = nfcs_dig_nfca_frame(rf, cancel, &frame);
	if (ret == -EMSGSIZE) {
		LOG_DBG("SEL_REQ CL%u: SEL_RES longer than one byte (Protocol Error)", level);
		return -EPROTO;
	}
	if (ret != 0) {
		LOG_DBG("SEL_REQ CL%u: no usable answer (%d)", level, ret);
		return ret;
	}

	/*
	 * rf.h passes an answer of fewer than 8 bits back whole, with no CRC_A;
	 * a SEL_RES is a byte and CRC_A (Digital 2.3 Table 20): Transmission Error.
	 */
	if (frame.rx_bits != (8U * SEL_RES_LEN)) {
		LOG_DBG("SEL_REQ CL%u: answer of %zu bits (Transmission Error)", level,
			frame.rx_bits);
		return -EBADMSG;
	}

	LOG_HEXDUMP_DBG(rx, SEL_RES_LEN, "rx SEL_RES");

	*sel_res = rx[0];

	return 0;
}

int nfcs_dig_nfca_slp_req(const struct nfcs_rf *rf, const atomic_t *cancel)
{
	static const uint8_t tx[] = {NFCS_DIG_NFCA_SLP_REQ_0, NFCS_DIG_NFCA_SLP_REQ_1};
	uint8_t rx[1];
	struct nfcs_rf_frame frame = {
		/* SLP_REQ carries CRC_A: Digital 2.3 Table 5. */
		.flags = NFCS_RF_TX_CRC, .tx = tx, .tx_bits = 8U * sizeof(tx), .rx = rx,
		.rx_cap = sizeof(rx),
	};
	int ret;

	command_times(&frame);
	LOG_HEXDUMP_DBG(tx, sizeof(tx), "tx SLP_REQ");

	ret = nfcs_dig_nfca_frame(rf, cancel, &frame);
	switch (ret) {
	case 0:
		LOG_HEXDUMP_DBG(rx, DIV_ROUND_UP(frame.rx_bits, 8U), "rx after SLP_REQ, ignored");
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
