/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: ST DS12484 Rev 8 and DS13541 Rev 11, sections 4.2, 4.4.2, 4.4.9, 4.5 (Tables 5, 6,
 *          20/21, 38, 40 to 48, 56, 62 to 68, 74 to 79, 93, 95, 98), DS13541 section 4.2.12 and
 *          Tables 7, 96, 97, 107 to 111;
 *          NFC Forum Digital Protocol 2.3, sections 3.1, 6.3 to 6.10, 12.3, 12.4, Appendix B.2;
 *          NFC Forum Digital Protocol 1.0, section 9.3 (Table 53);
 *          NFC Forum Activity 2.3, sections 4.1, 6.1 to 6.7, 7.1, 9.3.4, 9.4.4 and Appendix C
 */

/*
 * Hardware check of the ST25R3916 and ST25R3916B chip layer.
 *
 * Runs once from main() on a board with a real chip, and prints a log that
 * answers questions the datasheets leave open. Every step prints its name,
 * the return code of each call and the raw values it read, and the run goes
 * on after a failed step wherever the next step does not depend on it. The
 * field is switched off and the chip suspended at the end in every case the
 * driver set the chip up. The last line is "st25r3916_check: complete".
 *
 * Runs in the main thread only. Allocates nothing.
 *
 * "DP" below is NFC Forum Digital Protocol 2.3 and "Activity" is NFC Forum
 * Activity 2.3; the one place that still cites Digital Protocol 1.0 says so.
 * The state a card is in before each command comes from the listener state
 * machine of Activity section 6. Register names and addresses
 * come from st25r3916_reg.h, which cites the datasheets.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include "st25r3916_bus.h"
#include "st25r3916_irq.h"
#include "st25r3916_priv.h"
#include "st25r3916_reg.h"
#include <nfc_stack/drivers/st25r3916.h>

#if defined(CONFIG_NFC_STACK_ST25R3916_EMUL)
#include <zephyr/drivers/emul.h>

#include "st25r3916_emul.h"
#endif

LOG_MODULE_REGISTER(st25r3916_check, LOG_LEVEL_INF);

#if DT_HAS_COMPAT_STATUS_OKAY(st_st25r3916b)
#define CHECK_NODE   DT_INST(0, st_st25r3916b)
#define CHECK_COMPAT "st,st25r3916b"
#elif DT_HAS_COMPAT_STATUS_OKAY(st_st25r3916)
#define CHECK_NODE   DT_INST(0, st_st25r3916)
#define CHECK_COMPAT "st,st25r3916"
#else
#error "st25r3916_check needs a devicetree node with status \"okay\" and compatible \"st,st25r3916\" or \"st,st25r3916b\" on an SPI bus; README.md has an example overlay"
#endif

/* Protocol values, all for NFC-A at 106 kbit/s. */

/* One bit duration in carrier periods, with D = 1 for NFC-A. DP section 3.1. */
#define BD_FC 128U

/*
 * FDT_A,LISTEN for ALL_REQ, SENS_REQ, SDD_REQ and SEL_REQ: n = 9 (DP 6.10.1,
 * Table 23, n_A,MIN in Table 109), plus 84/fc, the larger of the two cases in
 * DP Table 22. A card answers exactly at this time (DP 6.10.1.4).
 */
#define FDT_A_LISTEN_FC (9U * BD_FC + 84U)

/*
 * Margin on top of FDT_A,LISTEN for the chip's No-response timer, so that a
 * late detection of the answer's start by the chip does not count as no
 * answer. Chosen, not from a document; it only lengthens the wait when no
 * card answers.
 */
#define NRT_MARGIN_FC 4096U

/* No-response time given to every frame. */
#define NO_RESPONSE_FC (FDT_A_LISTEN_FC + NRT_MARGIN_FC)

/*
 * Mask receive time given to every frame: 768/fc, 12 steps of 64/fc. No
 * document gives it; it is TUNED ON THE BENCH: seen on the bench, 2026-11-17,
 * nrf54lm20dk/nrf54lm20b/cpuapp with an ST25R3916B, step 9b's mask scan gave
 * clean answers to REQA, SDD_REQ and SEL_REQ, 20 of 20 each, with a mask of
 * 960/fc or less; from 1024/fc on the answers to REQA and SDD_REQ came back
 * damaged, not lost, and no SEL_REQ was sent. 768/fc is 192/fc below the
 * last clean value. The arithmetic below gives the two readings.
 *
 * DP measures FDT_A,LISTEN from the end of the poller's last pause (DP 6.10.1,
 * Figure 8, Tables 22 and 23), and a poller's frame ends with an EoF that is
 * a logic 0 followed by pattern Y (DP 6.3.1.2). The chip starts its Mask receive timer at the end
 * of its EoF (DS12484 section 4.2.7; DS13541 section 4.2.6), and neither datasheet says where that
 * end lies against the last pause. With p the pause length and the last data bit 0, the last pause
 * opens the EoF's logic 0, so:
 *
 * - if the chip's EoF ends with that logic 0 bit, 128/fc after the pause
 *   began, an answer at FDT_A,LISTEN,MIN = 1172/fc starts
 *   1172 - (128 - p) = 1044 + p carrier periods after the timer starts;
 * - if it ends one bit duration later, after a bit of unmodulated carrier,
 *   it starts 1172 - (256 - p) = 916 + p carrier periods after.
 *
 * After a last data bit of 1 the last pause lies half a bit earlier and
 * FDT_A,LISTEN,MIN is 64/fc longer (1236/fc, Table 22), which gives the same
 * two numbers. 768/fc is below both for any pause length, so an answer on
 * time is never masked. Inferred from the bench, not seen: the first reading
 * is excluded, since a mask of 1024/fc would then be clean; the second
 * (916/fc plus the pause, below 960/fc) fits if a mask that ends a few carrier
 * periods into the answer's first bit still lets it be received. It is the
 * ST25R3916B's reset value of the timer
 * (mrt = 0Ch, DS13541 Table 48; the ST25R3916 resets to 08h, 512/fc, DS12484
 * Table 48) and well above the 256/fc the timer needs for the receiver's
 * transients (Table 48 of both).
 *
 * The value used before, FDT_A,LISTEN,MIN - 128/fc = 1108/fc (DP 6.10.1.5,
 * rounded down to 1088/fc by the chip), is longer than both readings, so it
 * hid the start of every on-time answer or opened the receiver inside it.
 */
#define MASK_RX_FC 768U

/* Both readings above, without the pause length, which only adds to them. */
#define MASK_RX_READING_EOF_FC   (9U * BD_FC + 20U - BD_FC)
#define MASK_RX_READING_EOF_Y_FC (9U * BD_FC + 20U - 2U * BD_FC)
BUILD_ASSERT(MASK_RX_FC < MASK_RX_READING_EOF_Y_FC);
BUILD_ASSERT(MASK_RX_READING_EOF_Y_FC < MASK_RX_READING_EOF_FC);
BUILD_ASSERT(MASK_RX_FC >= ST25R3916_NFCA_MASK_RX_FC_MIN);

/*
 * FDT_A,POLL,MIN, Poll Mode value: 6780/fc between the end of an answer and
 * the next command. DP 6.10.3.1, value in Appendix B.2 Table 109. After a
 * command with no answer the same wait is FDT_A,PP,MIN (DP 6.10.2.1), except
 * after SLP_REQ, where it is 1.1 ms (Table 109); the one SLP_REQ this app
 * sends, in step 8, is followed by ROUND_GAP_MS, 10 ms.
 */
#define FDT_A_POLL_MIN_FC 6780U
#define FDT_A_POLL_MIN_US                                                                          \
	((uint32_t)DIV_ROUND_UP((uint64_t)FDT_A_POLL_MIN_FC * USEC_PER_SEC, ST25R3916_FC_HZ))

/*
 * GT_A, the time of unmodulated carrier a poller keeps before its first
 * command: 5.1 ms. Activity 2.3 requirement 7.1.1.2, value in Appendix C
 * Table 26. (DP Appendix B.2 Table 109 gives the listener's side, 5.0 ms.)
 */
#define GT_A_US 5100U

/*
 * tFIELD_OFF, the least time the field stays off when the poller switches it
 * off: 5.1 ms. Activity 2.3 requirement 7.1.1.1, value in Appendix C Table 26.
 * A card loses its state within it (Activity 4.1.1.5) and is in IDLE once the
 * field is back for GT_A (Activity 6.1.1.1, 6.2.1.1).
 */
#define T_FIELD_OFF_US 5100U

/* SEL_CMD of SDD_REQ and SEL_REQ for cascade levels 1 to 3. DP 6.7.1, Table 13. */
#define SEL_CMD_CL1 0x93
#define SEL_CMD_CL2 0x95
#define SEL_CMD_CL3 0x97
#define CL_COUNT    3U

/*
 * SEL_PAR of an SDD_REQ: byte count in the upper four bits, bit count in the
 * lower four, of all bits sent including SEL_CMD and SEL_PAR. DP 6.7.1, Tables
 * 14 and 15. With no NFCID1 bits it is 20h.
 */
#define SEL_PAR(bits)       ((uint8_t)((((bits) / 8U) << 4) | ((bits) % 8U)))
#define SEL_PAR_SDD_NO_BITS 0x20

/* SEL_CMD and SEL_PAR: the bits of an SDD_REQ before the NFCID1 bits. DP Table 12. */
#define SDD_HEADER_BITS 16U

/*
 * At most 32 NFCID1 bits follow SEL_PAR in an SDD_REQ: DP 6.7.1, and Req
 * 6.7.1.5 (with a byte count of 6 the bit count is 0).
 */
#define SDD_DATA_BITS_MAX 32U

/* Byte 2 of SEL_REQ. DP 6.8.1, Table 18. */
#define SEL_PAR_SEL_REQ 0x70

/* A complete SDD_RES: NFCID1 CLn (4 bytes) and BCC, 40 bits. DP 6.7.2, Table 16. */
#define SDD_RES_LEN  5U
#define SDD_RES_BITS (8U * SDD_RES_LEN)

/* SEL_RES is one byte, followed by CRC_A. DP 6.8.2, Table 20; Table 5. */
#define SEL_RES_LEN 1U

/* CRC_A is two bytes, CRC_A1 (least significant) first. DP 6.4, Req 6.4.1.3. */
#define CRC_A_LEN 2U

/*
 * Initial register content of CRC_A, not inverted at the end. DP Req 6.4.1.3.
 * The routine used is the reflected form, so the preset may have to be given
 * bit-reversed: C6C6h is 6363h with the bits of each byte in reverse order.
 * Both are tried and the log says which one matches.
 */
#define CRC_A_PRESET          0x6363U
#define CRC_A_PRESET_REVERSED 0xC6C6U

/* Cascade bit of SEL_RES, b3: 1 if the NFCID1 is not complete. DP Table 20. */
#define SEL_RES_CASCADE BIT(2)

/* Platform bits of SEL_RES, b7 and b6, meaningful when b3 is 0. DP Table 20, 6.8.2.3-9. */
#define SEL_RES_PLATFORM GENMASK(6, 5)

/* Cascade tag, first byte of an SDD_RES of a cascade level that is not the last. DP 6.7.2.9. */
#define NFCID1_CT 0x88

/* SLP_REQ, sent with CRC_A; the card does not answer. DP 6.9.1 Table 21, 6.9.2. */
#define SLP_REQ_B1 0x50
#define SLP_REQ_B2 0x00

/*
 * The step functions are kept out of line, so that main's stack holds one
 * step's frame at a time, not all of them; the board's log reports the stack
 * left unused.
 */

/* Run parameters, chosen for this check. */
#define REQA_COUNT     20
#define REQA_PERIOD_MS 10
#define SDD_COUNT      10
#define SEL_COUNT      50
#define ROUND_GAP_MS   10

static const struct device *const nfc = DEVICE_DT_GET(CHECK_NODE);

/* Answers land here; larger than any answer this run asks for. */
static uint8_t rx[32];

/* Return codes counted per step. */
static const int known_rc[] = {0, -ETIMEDOUT, -EBADMSG, -EMSGSIZE, -EIO, -EINVAL};

struct tally {
	unsigned int n[ARRAY_SIZE(known_rc) + 1];
};

static const char *rc_name(int rc)
{
	switch (rc) {
	case 0:
		return "ok";
	case -ETIMEDOUT:
		return "-ETIMEDOUT";
	case -EBADMSG:
		return "-EBADMSG";
	case -EMSGSIZE:
		return "-EMSGSIZE";
	case -EIO:
		return "-EIO";
	case -EINVAL:
		return "-EINVAL";
	case -ENODEV:
		return "-ENODEV";
	case -ENOTSUP:
		return "-ENOTSUP";
	case -EALREADY:
		return "-EALREADY";
	case -ENOSYS:
		return "-ENOSYS";
	case -EBUSY:
		return "-EBUSY";
	default:
		return "other";
	}
}

static void tally_add(struct tally *t, int rc)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(known_rc); i++) {
		if (known_rc[i] == rc) {
			break;
		}
	}
	t->n[i]++;
}

static void tally_log(const char *what, const struct tally *t)
{
	LOG_INF("%s totals: 0=%u -ETIMEDOUT=%u -EBADMSG=%u -EMSGSIZE=%u -EIO=%u -EINVAL=%u "
		"other=%u",
		what, t->n[0], t->n[1], t->n[2], t->n[3], t->n[4], t->n[5], t->n[6]);
}

/*
 * Whether something was on air in answer to a frame: every result but no
 * answer (-ETIMEDOUT) and a frame that was never sent (-EINVAL). A damaged
 * answer (-EBADMSG), one too long (-EMSGSIZE) or a chip fault (-EIO) may all
 * follow a card's answer.
 */
static bool on_air(int rc)
{
	return (rc != -ETIMEDOUT) && (rc != -EINVAL);
}

/* Bytes as hex; four results stay valid at once. The log copies the string. */
static const char *hex(const uint8_t *buf, size_t len)
{
	static char out[4][3 * sizeof(rx) + 8];
	static unsigned int next;
	char *s = out[next++ % ARRAY_SIZE(out)];
	size_t pos = 0;

	s[0] = '\0';
	for (size_t i = 0; (i < len) && (i < sizeof(rx)); i++) {
		pos += snprintf(&s[pos], sizeof(out[0]) - pos, "%s%02x", (i == 0) ? "" : " ",
				buf[i]);
	}
	if (len == 0) {
		snprintf(s, sizeof(out[0]), "(none)");
	}

	return s;
}

/* Bit @p i of a bit string sent lsb first: bit i % 8 of byte i / 8 (DP 6.3.2, Figure 4). */
static bool bit_get(const uint8_t *buf, unsigned int i)
{
	return ((buf[i / 8U] >> (i % 8U)) & 1U) != 0U;
}

static void bit_put(uint8_t *buf, unsigned int i, bool val)
{
	if (val) {
		buf[i / 8U] |= BIT(i % 8U);
	} else {
		buf[i / 8U] &= ~BIT(i % 8U);
	}
}

/* BCC: exclusive-or of the four NFCID1 CLn bytes, the fifth byte. DP 6.7.2, Req 6.7.2.10. */
static bool bcc_ok(const uint8_t cl[SDD_RES_LEN])
{
	return (cl[0] ^ cl[1] ^ cl[2] ^ cl[3]) == cl[4];
}

/*
 * CRC_A over @p len bytes with preset @p seed. DP Req 6.4.1.3 gives the preset
 * 6363h and no final inversion, and leaves the polynomial to ISO/IEC 13239.
 * The routine is crc16_ccitt(), declared in Zephyr's include/zephyr/sys/crc.h
 * line 224, whose comment (line 208) lists it for CRC-16/ISO-HDLC: polynomial
 * 1021h, input and output reflected. Whether that is CRC_A's polynomial, and
 * which form of the preset it takes, is what step 8's raw rounds show.
 */
static uint16_t crc_a(uint16_t seed, const uint8_t *buf, size_t len)
{
	return crc16_ccitt(seed, buf, len);
}

/* Read one register and print its raw value with the return code. */
static uint8_t dump_reg(const char *name, uint16_t reg)
{
	uint8_t val = 0;
	int ret = st25r3916_reg_read(nfc, reg, &val);

	LOG_INF("  %-40s %s%02Xh = %02x  (rc %d %s)", name,
		((reg & ST25R3916_SPACE_B) != 0U) ? "B:" : "A:", reg & 0xFFU, val, ret,
		rc_name(ret));

	return val;
}

static void dump_masks(void)
{
	uint8_t m[4] = {0};
	int ret = st25r3916_reg_read_burst(nfc, ST25R3916_REG_MASK_MAIN_INTERRUPT, m, sizeof(m));

	LOG_INF("  %-40s A:16h..19h = %s  (rc %d %s; 1 = masked)", "Mask interrupt 16h-19h",
		hex(m, sizeof(m)), ret, rc_name(ret));
}

#if defined(CONFIG_NFC_STACK_ST25R3916_EMUL)
/*
 * native_sim only: one scripted card on the emulated chip, so that steps 7
 * and 8 run at least once there. It follows the listener state machine of
 * Activity section 6 for the commands this app sends and queues the answer the
 * card would give before each frame. It says nothing about the chip: the
 * emulator returns what it is given.
 */
enum model_state {
	MODEL_IDLE,
	MODEL_READY,
	MODEL_ACTIVE,
	MODEL_SLEEP,
};

static struct {
	enum model_state state;
	/* In READY_A* or ACTIVE_A*: woken from SLEEP_A (Activity 6.7.1.1). */
	bool star;
} model;

/* Single-size NFCID1 with its BCC; nfcid1_0 01h is a fixed number (DP Table 17). */
static const uint8_t model_cl1[SDD_RES_LEN] = {0x01, 0x23, 0x45, 0x67, 0x01 ^ 0x23 ^ 0x45 ^ 0x67};

/* SENS_RES: single size, bit frame SDD b5..b1 = 00100b, byte 2 not 1100b (DP Tables 10, 11). */
static const uint8_t model_sens_res[] = {0x04, 0x00};

static void model_push(const uint8_t *data, size_t len)
{
	struct st25r3916_emul_answer a = {
		.delay_fc = FDT_A_LISTEN_FC,
		.data = data,
		.len = len,
	};

	(void)st25r3916_emul_answer_push(EMUL_DT_GET(CHECK_NODE), &a);
}

/* OTHER: READY_A and ACTIVE_A go to IDLE, their starred forms to SLEEP_A (6.3.1.5, 6.6.1.5). */
static void model_other(void)
{
	if ((model.state == MODEL_READY) || (model.state == MODEL_ACTIVE)) {
		model.state = model.star ? MODEL_SLEEP : MODEL_IDLE;
	}
}

static void model_field_reset(void)
{
	model.state = MODEL_IDLE;
	model.star = false;
}

static void model_frame(enum st25r3916_nfca_tx kind, uint32_t flags, const uint8_t *tx,
			size_t tx_len)
{
	static uint8_t sel_res[SEL_RES_LEN + CRC_A_LEN];

	if (kind == ST25R3916_NFCA_TX_REQA) {
		if (model.state == MODEL_IDLE) {
			model.state = MODEL_READY; /* 6.2.1.4 */
			model_push(model_sens_res, sizeof(model_sens_res));
		} else {
			model_other();
		}
	} else if (kind == ST25R3916_NFCA_TX_WUPA) {
		if ((model.state == MODEL_IDLE) || (model.state == MODEL_SLEEP)) {
			model.star = (model.state == MODEL_SLEEP); /* 6.2.1.3, 6.7.1.1 */
			model.state = MODEL_READY;
			model_push(model_sens_res, sizeof(model_sens_res));
		} else {
			model_other();
		}
	} else if (((flags & ST25R3916_NFCA_ANTICOLLISION) != 0U) && (tx_len == 2U) &&
		   (tx[0] == SEL_CMD_CL1) && (tx[1] == SEL_PAR_SDD_NO_BITS) &&
		   (model.state == MODEL_READY)) {
		model_push(model_cl1, sizeof(model_cl1)); /* 6.3.1.1 */
	} else if ((tx_len == 2U + SDD_RES_LEN) && (tx[0] == SEL_CMD_CL1) &&
		   (tx[1] == SEL_PAR_SEL_REQ) && (memcmp(&tx[2], model_cl1, SDD_RES_LEN) == 0) &&
		   (model.state == MODEL_READY)) {
		uint16_t crc;

		model.state = MODEL_ACTIVE; /* 6.3.1.2; SEL_RES 00h: Type 2, complete */
		sel_res[0] = 0x00;
		crc = crc_a(CRC_A_PRESET, sel_res, SEL_RES_LEN);
		sel_res[1] = crc & 0xFFU;
		sel_res[2] = crc >> 8;
		model_push(sel_res, sizeof(sel_res));
	} else if ((tx_len == 2U) && (tx[0] == SLP_REQ_B1) && (tx[1] == SLP_REQ_B2) &&
		   (model.state == MODEL_ACTIVE)) {
		model.state = MODEL_SLEEP; /* 6.6.1.1 */
	} else {
		model_other();
	}
}
#endif /* CONFIG_NFC_STACK_ST25R3916_EMUL */

/*
 * Mask receive time and no-response wait of every frame: MASK_RX_FC and
 * NO_RESPONSE_FC, except while a row of step 9b asks for others.
 */
static uint32_t frame_mask_rx_fc = MASK_RX_FC;
static uint32_t frame_no_response_fc = NO_RESPONSE_FC;

/* One frame with this run's no-response time. Out fields are zeroed first. */
static int frame_bits(struct st25r3916_nfca_frame *f, enum st25r3916_nfca_tx kind, uint32_t flags,
		      const uint8_t *tx, size_t tx_len, uint8_t tx_last_bits)
{
	*f = (struct st25r3916_nfca_frame){
		.kind = kind,
		.flags = flags,
		.tx = tx,
		.tx_len = tx_len,
		.tx_last_bits = tx_last_bits,
		.no_response_fc = frame_no_response_fc,
		.mask_rx_fc = frame_mask_rx_fc,
		.rx = rx,
		.rx_cap = sizeof(rx),
	};

#if defined(CONFIG_NFC_STACK_ST25R3916_EMUL)
	model_frame(kind, flags, tx, tx_len);
#endif

	return st25r3916_nfca_transceive(nfc, f);
}

static int frame(struct st25r3916_nfca_frame *f, enum st25r3916_nfca_tx kind, uint32_t flags,
		 const uint8_t *tx, size_t tx_len)
{
	return frame_bits(f, kind, flags, tx, tx_len, 0U);
}

/* What came back, in one line. Out fields are only valid with rc 0. */
static void log_answer(const char *what, int rc, const struct st25r3916_nfca_frame *f)
{
	if (rc != 0) {
		LOG_INF("%s: rc %d %s", what, rc, rc_name(rc));
		return;
	}

	LOG_INF("%s: rc 0, answer [%s], rx_len %zu, rx_last_bits %u, collision %d, "
		"collision_bytes %u, collision_bits %u",
		what, hex(f->rx, f->rx_len), f->rx_len, f->rx_last_bits, f->collision,
		f->collision_bytes, f->collision_bits);
}

/* The wait the poller owes after anything a card sent (DP 6.10.3.1). */
static void after_answer(int rc)
{
	if (on_air(rc)) {
		k_busy_wait(FDT_A_POLL_MIN_US);
	}
}

/* A complete, collision-free SDD_RES whose BCC matches (DP 6.7.2.10). */
static bool sdd_res_complete(int rc, const struct st25r3916_nfca_frame *f)
{
	if ((rc != 0) || f->collision || (f->rx_len != SDD_RES_LEN) || (f->rx_last_bits != 0U)) {
		return false;
	}

	return bcc_ok(f->rx);
}

/*
 * Field off for tFIELD_OFF and on again for GT_A (Activity 7.1.1.1, 7.1.1.2):
 * every card is in IDLE afterwards (Activity 4.1.1.5, 6.1.1.1).
 */
static int field_reset(void)
{
	int ret = st25r3916_field_off(nfc);

	k_sleep(K_USEC(T_FIELD_OFF_US));
	if (ret == 0) {
		ret = st25r3916_field_on(nfc);
	}
	k_sleep(K_USEC(GT_A_US));
#if defined(CONFIG_NFC_STACK_ST25R3916_EMUL)
	model_field_reset();
#endif
	if (ret != 0) {
		LOG_INF("  field off/on: rc %d %s", ret, rc_name(ret));
	}

	return ret;
}

/* Device PM: which way this build resumes and suspends the chip. */

enum pm_way {
	/* Runtime PM is enabled on the device: get and put. */
	PM_WAY_RUNTIME,
	/* Device PM without runtime PM on the device: pm_device_action_run(). */
	PM_WAY_FRAMEWORK,
	/* No device PM: the driver's action, called directly as its tests do. */
	PM_WAY_DIRECT,
};

static enum pm_way pm_way(void)
{
	if (pm_device_runtime_is_enabled(nfc)) {
		return PM_WAY_RUNTIME;
	}

	return IS_ENABLED(CONFIG_PM_DEVICE) ? PM_WAY_FRAMEWORK : PM_WAY_DIRECT;
}

static const char *pm_way_name(enum pm_way way)
{
	switch (way) {
	case PM_WAY_RUNTIME:
		return "runtime PM enabled on the device: pm_device_runtime_get()/put()";
	case PM_WAY_FRAMEWORK:
		return "device PM, runtime PM not enabled on the device: pm_device_action_run()";
	default:
		return "no device PM: st25r3916_pm_action() called directly";
	}
}

static int pm_suspend(enum pm_way way)
{
	switch (way) {
	case PM_WAY_RUNTIME:
		return pm_device_runtime_put(nfc);
#if defined(CONFIG_PM_DEVICE)
	case PM_WAY_FRAMEWORK:
		return pm_device_action_run(nfc, PM_DEVICE_ACTION_SUSPEND);
#endif
	default:
		return st25r3916_pm_action(nfc, PM_DEVICE_ACTION_SUSPEND);
	}
}

static int pm_resume(enum pm_way way)
{
	switch (way) {
	case PM_WAY_RUNTIME:
		return pm_device_runtime_get(nfc);
#if defined(CONFIG_PM_DEVICE)
	case PM_WAY_FRAMEWORK:
		return pm_device_action_run(nfc, PM_DEVICE_ACTION_RESUME);
#endif
	default:
		return st25r3916_pm_action(nfc, PM_DEVICE_ACTION_RESUME);
	}
}

static void log_pm_state(const char *when)
{
#if defined(CONFIG_PM_DEVICE)
	enum pm_device_state state;
	int ret = pm_device_state_get(nfc, &state);

	LOG_INF("%s: PM state %s (rc %d %s)", when, (ret == 0) ? pm_device_state_str(state) : "?",
		ret, rc_name(ret));
#else
	LOG_INF("%s: PM state not tracked (CONFIG_PM_DEVICE=n)", when);
#endif
}

/* Top of the log: what was built. */
static __noinline void log_build(void)
{
	const struct st25r3916_config *cfg = nfc->config;

	LOG_INF("st25r3916_check: start");
	LOG_INF("board %s", CONFIG_BOARD_TARGET);
	LOG_INF("node %s, compatible \"%s\", device %s", DT_NODE_FULL_NAME(CHECK_NODE),
		CHECK_COMPAT, nfc->name);
	LOG_INF("SPI bus %s, chip select reg %u, spi-max-frequency %u Hz",
		DT_NODE_FULL_NAME(DT_BUS(CHECK_NODE)), (unsigned int)DT_REG_ADDR(CHECK_NODE),
		(unsigned int)DT_PROP(CHECK_NODE, spi_max_frequency));
	LOG_INF("irq-gpios %s pin %u, st,supply-mode \"%s\", st,strong-io-drive %d",
		DT_NODE_FULL_NAME(DT_GPIO_CTLR(CHECK_NODE, irq_gpios)),
		(unsigned int)DT_GPIO_PIN(CHECK_NODE, irq_gpios),
		DT_PROP(CHECK_NODE, st_supply_mode), (int)cfg->strong_io_drive);
	LOG_INF("system tick %u Hz, hardware cycles %u Hz", CONFIG_SYS_CLOCK_TICKS_PER_SEC,
		(unsigned int)sys_clock_hw_cycles_per_sec());
	LOG_INF("PM: CONFIG_PM_DEVICE=%c CONFIG_PM_DEVICE_RUNTIME=%c, runtime PM enabled on the "
		"device %c",
		IS_ENABLED(CONFIG_PM_DEVICE) ? 'y' : 'n',
		IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME) ? 'y' : 'n',
		pm_device_runtime_is_enabled(nfc) ? 'y' : 'n');
	LOG_INF("driver timeouts (chosen values in st25r3916_priv.h): oscillator %u us, Adjust "
		"regulators %u us, RC calibration %u us",
		k_ticks_to_us_floor32(ST25R3916_OSC_START_TIMEOUT.ticks),
		k_ticks_to_us_floor32(ST25R3916_ADJUST_REGULATORS_TIMEOUT.ticks),
		k_ticks_to_us_floor32(ST25R3916_RC_CALIBRATION_TIMEOUT.ticks));
	LOG_INF("frame timing: no-response time %u fc (FDT_A,LISTEN %u fc + chosen margin %u fc; "
		"the chip layer loads its timer with %u fc more), mask receive time %u fc, "
		"FDT_A,POLL,MIN %u us, GT_A %u us, tFIELD_OFF %u us",
		NO_RESPONSE_FC, FDT_A_LISTEN_FC, NRT_MARGIN_FC, ST25R3916_NFCA_RX_START_DETECT_FC,
		MASK_RX_FC, FDT_A_POLL_MIN_US, GT_A_US, T_FIELD_OFF_US);
	if (IS_ENABLED(CONFIG_NFC_STACK_ST25R3916_EMUL)) {
		LOG_INF("native_sim: one scripted card (NFCID1 01 23 45 67) answers the emulated "
			"chip; this exercises the app, not a chip");
	}
}

/* Step 1: is the device ready, and what does the chip say it is. */
static __noinline bool step1_identity(void)
{
	const struct st25r3916_config *cfg = nfc->config;
	bool ready = device_is_ready(nfc);
	uint8_t id = 0;
	int ret;

	LOG_INF("step 1: device ready and identity");
	LOG_INF("  device_is_ready: %s (the driver's init checks the IC type code)",
		ready ? "yes" : "NO");

	if (!spi_is_ready_dt(&cfg->bus)) {
		LOG_INF("  SPI bus not ready: identity not read");
		return ready;
	}

	ret = st25r3916_reg_read(nfc, ST25R3916_REG_IC_IDENTITY, &id);
	LOG_INF("  IC identity A:3Fh = %02x (rc %d %s): type code %02x, revision code %u; "
		"node expects type %02x",
		id, ret, rc_name(ret), (unsigned int)FIELD_GET(ST25R3916_FIELD_IC_TYPE, id),
		(unsigned int)FIELD_GET(ST25R3916_FIELD_IC_REV, id), cfg->ic_type);

	return ready;
}

/* Step 2: resume, timed, and what the resume left in the registers. */
static __noinline bool step2_resume(enum pm_way way)
{
	uint32_t start;
	uint32_t cycles;
	int ret;

	LOG_INF("step 2: resume (%s)", pm_way_name(way));
	log_pm_state("  before");

	if (way != PM_WAY_RUNTIME) {
		/* Init left the device active; suspend it first so that a whole resume runs. */
		ret = pm_suspend(way);
		LOG_INF("  device active since boot: suspend first: rc %d %s", ret, rc_name(ret));
		dump_reg("Operation control (after suspend)", ST25R3916_REG_OPERATION_CONTROL);
	}

	start = k_cycle_get_32();
	ret = pm_resume(way);
	cycles = k_cycle_get_32() - start;

	LOG_INF("  resume: rc %d %s, took %u cycles = %u us (includes SPI frames and the driver's "
		"debug line above, which is queued, not printed, in deferred logging)",
		ret, rc_name(ret), cycles, k_cyc_to_us_floor32(cycles));
	log_pm_state("  after");

	dump_reg("Operation control", ST25R3916_REG_OPERATION_CONTROL);
	dump_reg("IO configuration 1", ST25R3916_REG_IO_CONFIGURATION_1);
	dump_reg("IO configuration 2", ST25R3916_REG_IO_CONFIGURATION_2);
	dump_reg("Regulator voltage control", ST25R3916_REG_REGULATOR_VOLTAGE_CONTROL);
	dump_reg("Regulator display (Adjust regulators)", ST25R3916_REG_REGULATOR_DISPLAY);
	dump_reg("Auxiliary display", ST25R3916_REG_AUXILIARY_DISPLAY);
	dump_reg("Mode definition", ST25R3916_REG_MODE_DEFINITION);
	dump_masks();

	return ret == 0;
}

/* The registers st25r3916_nfca_setup() and a frame use. */
static void dump_nfca_regs(void)
{
	dump_reg("Mode definition", ST25R3916_REG_MODE_DEFINITION);
	dump_reg("Bit rate definition", ST25R3916_REG_BIT_RATE_DEFINITION);
	dump_reg("ISO14443A and NFC 106kb/s settings",
		 ST25R3916_REG_ISO14443A_AND_NFC_106KB_S_SETTINGS);
	dump_reg("Auxiliary definition", ST25R3916_REG_AUXILIARY_DEFINITION);
	dump_reg("Mask receive timer", ST25R3916_REG_MASK_RECEIVE_TIMER);
	dump_reg("No-response timer 1", ST25R3916_REG_NO_RESPONSE_TIMER_1);
	dump_reg("No-response timer 2", ST25R3916_REG_NO_RESPONSE_TIMER_2);
	dump_reg("Timer and EMV control (nrt_step)", ST25R3916_REG_TIMER_AND_EMV_CONTROL);
}

/*
 * The receiver, wave-shaping and antenna registers step 9b sweeps or depends
 * on, each on one regdump: line. The AWS registers are on the ST25R3916B only
 * (DS13541 Tables 96, 97, 107 to 111); on the ST25R3916 they are not read.
 * Other tables as in step 9b's list.
 */
static __noinline void dump_sweep_regs(const char *when)
{
	static const struct {
		uint16_t reg;
		const char *name;
		bool b_only;
	} regs[] = {
		{ST25R3916_REG_RECEIVER_CONFIGURATION_1, "Receiver configuration 1 (T40)", false},
		{ST25R3916_REG_RECEIVER_CONFIGURATION_2, "Receiver configuration 2 (T41)", false},
		{ST25R3916_REG_RECEIVER_CONFIGURATION_3, "Receiver configuration 3 (T42)", false},
		{ST25R3916_REG_RECEIVER_CONFIGURATION_4, "Receiver configuration 4 (T43)", false},
		{ST25R3916_REG_CORRELATOR_CONFIGURATION_1, "Correlator configuration 1 (T46)",
		 false},
		{ST25R3916_REG_CORRELATOR_CONFIGURATION_2, "Correlator configuration 2 (T47)",
		 false},
		{ST25R3916_REG_EMD_SUPPRESSION_CONFIGURATION, "EMD suppression configuration (T38)",
		 false},
		{ST25R3916_REG_AUXILIARY_MODULATION_SETTING, "Auxiliary modulation setting (T79)",
		 false},
		{ST25R3916_REG_AWS_CONFIG_1, "AWS configuration 1 (B T96)", true},
		{ST25R3916_REG_AWS_CONFIG_2, "AWS configuration 2 (B T97)", true},
		{ST25R3916_REG_AWS_TIME_1, "AWS time 1 (B T107)", true},
		{ST25R3916_REG_AWS_TIME_2, "AWS time 2 (B T108)", true},
		{ST25R3916_REG_AWS_TIME_3, "AWS time 3 (B T109)", true},
		{ST25R3916_REG_AWS_TIME_4, "AWS time 4 (B T110)", true},
		{ST25R3916_REG_AWS_TIME_5, "AWS time 5 (B T111)", true},
		{ST25R3916_REG_IO_CONFIGURATION_2, "IO configuration 2 (T20 / B T21)", false},
		{ST25R3916_REG_ANTENNA_TUNING_CONTROL_1, "Antenna tuning control 1 (T74)", false},
		{ST25R3916_REG_ANTENNA_TUNING_CONTROL_2, "Antenna tuning control 2 (T75)", false},
		{ST25R3916_REG_TX_DRIVER, "TX driver (T76)", false},
	};
	const struct st25r3916_config *cfg = nfc->config;
	bool is_b = cfg->ic_type == ST25R3916_IC_TYPE_ST25R3916B;

	for (size_t i = 0; i < ARRAY_SIZE(regs); i++) {
		uint8_t val = 0;
		int ret;

		if (regs[i].b_only && !is_b) {
			LOG_INF("regdump: %s: %s%02Xh %-38s not on the ST25R3916", when,
				((regs[i].reg & ST25R3916_SPACE_B) != 0U) ? "B:" : "A:",
				regs[i].reg & 0xFFU, regs[i].name);
			continue;
		}
		ret = st25r3916_reg_read(nfc, regs[i].reg, &val);
		LOG_INF("regdump: %s: %s%02Xh %-38s = %02x (rc %d %s)", when,
			((regs[i].reg & ST25R3916_SPACE_B) != 0U) ? "B:" : "A:",
			regs[i].reg & 0xFFU, regs[i].name, val, ret, rc_name(ret));
	}
}

static __noinline void step3_setup(void)
{
	int ret;

	LOG_INF("step 3: st25r3916_nfca_setup()");
	ret = st25r3916_nfca_setup(nfc);
	LOG_INF("  st25r3916_nfca_setup: rc %d %s", ret, rc_name(ret));
	dump_nfca_regs();
	dump_masks();
	dump_sweep_regs("after setup");
}

/*
 * Step 4. Open question: DS12484 and DS13541 section 4.4.2 say both that Stop
 * all activities sets nfc_ar to 01b and that it changes no register.
 */
static __noinline void step4_stop_all(void)
{
	uint8_t before;
	uint8_t after;
	int ret;

	LOG_INF("step 4: Stop all activities (C2h) alone, Mode definition before and after");
	before = dump_reg("Mode definition (before)", ST25R3916_REG_MODE_DEFINITION);
	ret = st25r3916_cmd(nfc, ST25R3916_CMD_STOP_ALL_ACTIVITIES);
	LOG_INF("  Stop all activities: rc %d %s", ret, rc_name(ret));
	after = dump_reg("Mode definition (after)", ST25R3916_REG_MODE_DEFINITION);
	LOG_INF("  Mode definition before %02x (nfc_ar %u) | after %02x (nfc_ar %u): %s", before,
		(unsigned int)FIELD_GET(ST25R3916_FIELD_NFC_AR, before), after,
		(unsigned int)FIELD_GET(ST25R3916_FIELD_NFC_AR, after),
		(before == after) ? "unchanged" : "CHANGED");

	/* Whatever the command did, the frames below need the reader setup back. */
	ret = st25r3916_nfca_setup(nfc);
	LOG_INF("  st25r3916_nfca_setup again for the next steps: rc %d %s", ret, rc_name(ret));
	dump_reg("Mode definition (after setup)", ST25R3916_REG_MODE_DEFINITION);
}

static __noinline void step5_field_on(void)
{
	int ret;

	LOG_INF("step 5: field on");
	ret = st25r3916_field_on(nfc);
	LOG_INF("  st25r3916_field_on: rc %d %s", ret, rc_name(ret));
	dump_reg("Operation control", ST25R3916_REG_OPERATION_CONTROL);
	dump_reg("Auxiliary display", ST25R3916_REG_AUXILIARY_DISPLAY);

	/* GT_A before the first command (Activity 2.3 requirement 7.1.1.2, Table 26). */
	k_sleep(K_USEC(GT_A_US));
	LOG_INF("  waited GT_A = %u us (at least; Activity 2.3 7.1.1.2, Table 26)", GT_A_US);
	dump_reg("Auxiliary display (after GT_A)", ST25R3916_REG_AUXILIARY_DISPLAY);
	dump_sweep_regs("after field on");
}

/*
 * Step 6: REQA (SENS_REQ, DP 6.6.2) several times. A card that answered goes
 * to READY_A (Activity 6.2.1.4), where another REQA is OTHER: no answer, back
 * to IDLE (6.3.1.5). So each REQA comes after a field reset, which leaves
 * every card in IDLE. Returns the number of REQAs with something on air.
 */
static __noinline unsigned int step6_reqa(void)
{
	struct st25r3916_nfca_frame f;
	struct tally t = {0};
	unsigned int seen = 0;
	char what[32];

	LOG_INF("step 6: REQA x%d, each after field off %u us and on %u us (cards in IDLE), "
		"%d ms apart; no-response time %u fc",
		REQA_COUNT, T_FIELD_OFF_US, GT_A_US, REQA_PERIOD_MS, NO_RESPONSE_FC);
	for (int i = 0; i < REQA_COUNT; i++) {
		int ret;

		(void)field_reset();
		ret = frame(&f, ST25R3916_NFCA_TX_REQA, 0U, NULL, 0);
		snprintf(what, sizeof(what), "  REQA #%02d", i + 1);
		log_answer(what, ret, &f);
		tally_add(&t, ret);
		if (on_air(ret)) {
			seen++;
		}
		k_msleep(REQA_PERIOD_MS);
	}
	tally_log("  REQA", &t);
	LOG_INF("  REQA with something on air (any result but -ETIMEDOUT): %u of %d", seen,
		REQA_COUNT);

	return seen;
}

/* What step 7 found. */
struct sdd_result {
	/* A complete, collision-free SDD_RES CL1 with a matching BCC. */
	bool found;
	uint8_t cl1[SDD_RES_LEN];
	/* The first answer with a collision, as the chip reported it. */
	bool collided;
	uint8_t coll_rx[SDD_RES_LEN];
	size_t coll_len;
	uint8_t coll_last_bits;
	uint8_t coll_bytes;
	uint8_t coll_bits;
};

/*
 * Step 7: one WUPA (ALL_REQ, DP 6.6.1) after a field reset takes every card
 * from IDLE to READY_A (Activity 6.2.1.3). Then SDD_REQ for cascade level 1
 * with no NFCID1 bits (DP 6.7.1), two whole bytes sent as the first part of a
 * bit oriented SDD frame (DP 6.3.4), ten times: a card in READY_A answers
 * each one and stays there (Activity 6.3.1.1).
 */
static __noinline void step7_sdd(struct sdd_result *res)
{
	static const uint8_t sdd_req[] = {SEL_CMD_CL1, SEL_PAR_SDD_NO_BITS};
	struct st25r3916_nfca_frame f;
	struct tally t = {0};
	char what[48];
	int ret;

	LOG_INF("step 7: one WUPA, then SDD_REQ CL1 x%d", SDD_COUNT);
	LOG_INF("  SDD_REQ sent: [%s] = 16 bits (SEL_CMD 93h, SEL_PAR 20h, no NFCID1 bits) as an "
		"anticollision frame; one card answers 40 bits (NFCID1 CL1 + BCC)",
		hex(sdd_req, sizeof(sdd_req)));

	(void)field_reset();
	ret = frame(&f, ST25R3916_NFCA_TX_WUPA, 0U, NULL, 0);
	log_answer("  WUPA (IDLE -> READY_A)", ret, &f);
	after_answer(ret);

	for (int i = 0; i < SDD_COUNT; i++) {
		ret = frame(&f, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_ANTICOLLISION, sdd_req,
			    sizeof(sdd_req));
		snprintf(what, sizeof(what), "  #%02d SDD_REQ CL1 (READY_A)", i + 1);
		log_answer(what, ret, &f);
		tally_add(&t, ret);
		if (!res->found && sdd_res_complete(ret, &f)) {
			memcpy(res->cl1, f.rx, SDD_RES_LEN);
			res->found = true;
		}
		if (!res->collided && (ret == 0) && f.collision) {
			res->collided = true;
			res->coll_len = MIN(f.rx_len, sizeof(res->coll_rx));
			memcpy(res->coll_rx, f.rx, res->coll_len);
			res->coll_last_bits = f.rx_last_bits;
			res->coll_bytes = f.collision_bytes;
			res->coll_bits = f.collision_bits;
		}
		after_answer(ret);
	}
	tally_log("  SDD_REQ", &t);
}

/* One reading of the chip's collision position, tried on air. */
struct reading {
	const char *name;
	/* Bits the chip counts before the collision that belong to the frame, not the answer. */
	unsigned int offset;
};

/*
 * Join the bits sent (@p sent bits of @p data) with the answer, under one
 * alignment of the answer in rx: its first bit at bit @p first of rx[0].
 * Returns false if rx holds too few bits.
 */
static bool join_cl(uint8_t cl[SDD_RES_LEN], const uint8_t *data, unsigned int sent,
		    const struct st25r3916_nfca_frame *f, unsigned int first)
{
	unsigned int rx_bits =
		(8U * f->rx_len) - ((f->rx_last_bits != 0U) ? (8U - f->rx_last_bits) : 0U);

	if ((f->rx_len == 0U) || (first + (SDD_RES_BITS - sent) > rx_bits)) {
		return false;
	}

	memset(cl, 0, SDD_RES_LEN);
	for (unsigned int i = 0; i < sent; i++) {
		bit_put(cl, i, bit_get(data, i));
	}
	for (unsigned int i = sent; i < SDD_RES_BITS; i++) {
		bit_put(cl, i, bit_get(f->rx, first + (i - sent)));
	}

	return true;
}

/* What one reading of the collision position gave on air in step 7b. */
enum outcome_kind {
	/* The reading gives no number of known bits that an SDD_REQ or SEL_REQ can use. */
	OUTCOME_NOT_TRIED,
	/* An SDD_REQ with the known bits and one bit set to 1 was sent. */
	OUTCOME_SDD,
	/* The collision lies in the BCC: SEL_REQ with the four CLn bytes was sent. */
	OUTCOME_BCC,
};

struct outcome {
	enum outcome_kind kind;
	/* OUTCOME_SDD: bit 0 if layout A passed the BCC check, bit 1 if layout B did. */
	unsigned int passed;
	/* OUTCOME_BCC: the SEL_REQ was answered with one clean byte. */
	bool sel_answered;
};

/*
 * A collision first reported in the BCC (CLn bits 32 to 39): every CLn bit came
 * before it, and no SDD_REQ may carry a 33rd bit (DP 6.7.1, Req 6.7.1.5). The
 * BCC is verified only for an answer without collision (DP 6.7.2.10,
 * 6.7.2.14), so, as the stack does, SEL_REQ CL1 with the four bytes received
 * and their BCC (DP 6.8.1, Table 18): only a card whose CL1 they are answers it
 * (Activity 6.3.1.2, 6.3.1.3), any other goes back to IDLE without an answer
 * (6.3.1.5). Field reset (IDLE) and REQA (READY_A, Activity 6.2.1.4)
 * first, as for an SDD_REQ. Returns true and the cascade level in @p cl if a
 * SEL_RES came back clean.
 */
static __noinline bool resolve_bcc(const struct sdd_result *res, const struct reading *r,
				   uint8_t cl[SDD_RES_LEN], struct outcome *out)
{
	uint8_t tx[2U + SDD_RES_LEN];
	struct st25r3916_nfca_frame f;
	bool ct;
	int ret;

	tx[0] = SEL_CMD_CL1;
	tx[1] = SEL_PAR_SEL_REQ;
	memcpy(&tx[2], res->coll_rx, SDD_RES_LEN - 1U);
	tx[2U + SDD_RES_LEN - 1U] = tx[2] ^ tx[3] ^ tx[4] ^ tx[5];
	ct = tx[2] == NFCID1_CT;

	out->kind = OUTCOME_BCC;
	(void)field_reset();
	ret = frame(&f, ST25R3916_NFCA_TX_REQA, 0U, NULL, 0);
	LOG_INF("  reading '%s': collision in the BCC, no SDD_REQ (at most %u data bits); field "
		"reset, REQA rc %d %s",
		r->name, SDD_DATA_BITS_MAX, ret, rc_name(ret));
	after_answer(ret);

	ret = frame(&f, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC, tx,
		    sizeof(tx));
	LOG_INF("  reading '%s': SEL_REQ CL1 sent [%s] with TX_CRC | RX_CRC, the four bytes "
		"received and their BCC",
		r->name, hex(tx, sizeof(tx)));
	log_answer("    answer", ret, &f);
	out->sel_answered = (ret == 0) && (f.rx_len == SEL_RES_LEN) && (f.rx_last_bits == 0U);
	if (out->sel_answered) {
		bool cascade = (f.rx[0] & SEL_RES_CASCADE) != 0U;

		/* DP Table 20 and Req 6.7.2.9: cascade bit set exactly when CL1 starts with CT. */
		LOG_INF("    SEL_RES %02x: cascade bit %u, CL1 %s with CT: %s", f.rx[0],
			cascade ? 1U : 0U, ct ? "starts" : "does not start",
			(cascade == ct) ? "they agree" : "they DISAGREE");
	}
	after_answer(ret);

	LOG_INF("  SUMMARY reading '%s': BCC collision: SEL_REQ %s (rc %d %s)", r->name,
		out->sel_answered ? "answered" : "not answered", ret, rc_name(ret));
	if (out->sel_answered) {
		memcpy(cl, &tx[2], SDD_RES_LEN);
	}

	return out->sel_answered;
}

/*
 * Resolve the collision under one reading. Activity 9.3.4.12 (Symbol 11): the
 * next SDD_REQ carries the valid bits before the first collision, followed by
 * a bit of either value at the collision's position; 1 here. That needs at
 * most 31 known bits (SDD_DATA_BITS_MAX); a reading that puts the collision in
 * the BCC goes to resolve_bcc() instead. Returns true and the cascade level in
 * @p cl if the answer, joined to the bits sent, passes the BCC check (DP
 * 6.7.2.14) under one of the two layouts, or if resolve_bcc() did.
 */
static __noinline bool resolve_one(const struct sdd_result *res, const struct reading *r,
				   uint8_t cl[SDD_RES_LEN], struct outcome *out)
{
	uint8_t tx[2U + SDD_RES_LEN] = {0};
	struct st25r3916_nfca_frame f;
	unsigned int counted = (8U * res->coll_bytes) + res->coll_bits;
	unsigned int rx_bits;
	unsigned int known;
	unsigned int sent;
	bool ok0 = false;
	bool ok1 = false;
	uint8_t cl0[SDD_RES_LEN];
	uint8_t cl1[SDD_RES_LEN];
	int ret;

	memset(out, 0, sizeof(*out));
	rx_bits = (8U * res->coll_len) -
		  ((res->coll_last_bits != 0U) ? (8U - res->coll_last_bits) : 0U);
	if ((counted < r->offset) || ((counted - r->offset) >= SDD_RES_BITS) ||
	    ((counted - r->offset) > rx_bits)) {
		LOG_INF("  reading '%s': %u - %u known bits is not possible (0 to %u, and at most "
			"the %u bits received): not tried",
			r->name, counted, r->offset, SDD_RES_BITS - 1U, rx_bits);
		return false;
	}

	known = counted - r->offset;
	if (known >= SDD_DATA_BITS_MAX) {
		return resolve_bcc(res, r, cl, out);
	}

	out->kind = OUTCOME_SDD;
	sent = known + 1U;
	tx[0] = SEL_CMD_CL1;
	tx[1] = SEL_PAR(SDD_HEADER_BITS + sent);
	for (unsigned int i = 0; i < known; i++) {
		bit_put(&tx[2], i, bit_get(res->coll_rx, i));
	}
	bit_put(&tx[2], known, true);

	/*
	 * The SDD_REQs before may have moved a card out of READY_A (DP 6.7.2.13
	 * and Activity 6.3.1.1 disagree on a non-matching one), so: field reset
	 * (IDLE), REQA (READY_A, Activity 6.2.1.4), then this SDD_REQ.
	 */
	(void)field_reset();
	ret = frame(&f, ST25R3916_NFCA_TX_REQA, 0U, NULL, 0);
	LOG_INF("  reading '%s': field reset, REQA rc %d %s", r->name, ret, rc_name(ret));
	after_answer(ret);

	ret = frame_bits(&f, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_ANTICOLLISION, tx,
			 2U + DIV_ROUND_UP(sent, 8U), sent % 8U);
	LOG_INF("  reading '%s': %u known bits + one 1 bit; SDD_REQ sent [%s], tx_len %u, "
		"tx_last_bits %u (SEL_PAR %02x)",
		r->name, known, hex(tx, 2U + DIV_ROUND_UP(sent, 8U)),
		(unsigned int)(2U + DIV_ROUND_UP(sent, 8U)), sent % 8U, tx[1]);
	log_answer("    answer", ret, &f);

	if (ret == 0) {
		bool fit0;
		bool fit1;

		/*
		 * Neither the datasheets nor the chip header say where the chip
		 * puts the card's part of a split byte, so two layouts are tried.
		 * A: the rest of the split byte at its own positions, bits
		 * (sent % 8) to 7 of rx[0], the lower bits undefined. B: shifted
		 * down to bit 0 of rx[0], the following bytes shifted the same.
		 * The raw answer is printed above for any other layout.
		 */
		fit1 = join_cl(cl1, &tx[2], sent, &f, sent % 8U);
		ok1 = fit1 && bcc_ok(cl1) && !f.collision;
		fit0 = join_cl(cl0, &tx[2], sent, &f, 0U);
		ok0 = fit0 && bcc_ok(cl0) && !f.collision;
		LOG_INF("    layout A (own bit positions, from bit %u of rx[0]): joined [%s], BCC "
			"%s",
			sent % 8U, fit1 ? hex(cl1, SDD_RES_LEN) : "(answer too short)",
			ok1 ? "ok" : "bad");
		LOG_INF("    layout B (shifted to bit 0 of rx[0]): joined [%s], BCC %s",
			fit0 ? hex(cl0, SDD_RES_LEN) : "(answer too short)", ok0 ? "ok" : "bad");
		LOG_INF("    expected %u answer bits; rx_len %zu, rx_last_bits %u",
			SDD_RES_BITS - sent, f.rx_len, f.rx_last_bits);
	}
	after_answer(ret);

	out->passed = (ok1 ? 1U : 0U) | (ok0 ? 2U : 0U);
	LOG_INF("  SUMMARY reading '%s': %u known bits, SDD_REQ rc %d %s; layout A %s, "
		"layout B %s",
		r->name, known, ret, rc_name(ret), ok1 ? "PASSES" : "fails",
		ok0 ? "PASSES" : "fails");
	if (ok0 || ok1) {
		memcpy(cl, ok1 ? cl1 : cl0, SDD_RES_LEN);
	}

	return ok0 || ok1;
}

/* One reading's outcome, in words, for the verdict line. */
static const char *outcome_text(const struct outcome *o)
{
	static const char *const sdd[] = {"SDD_REQ, no layout passes", "SDD_REQ, layout A passes",
					  "SDD_REQ, layout B passes", "SDD_REQ, both layouts pass"};

	switch (o->kind) {
	case OUTCOME_SDD:
		return sdd[o->passed & 3U];
	case OUTCOME_BCC:
		return o->sel_answered ? "BCC collision: SEL_REQ answered"
				       : "BCC collision: SEL_REQ not answered";
	default:
		return "not possible, not tried";
	}
}

/*
 * Step 7b: the chip reports a byte and bit count for the first collision; it
 * counts either from the start of the answer or from the start of the whole
 * frame (16 bits earlier). Each reading that gives a usable number of known
 * bits is tried on air: by an SDD_REQ as Activity 9.3.4 resolves a collision,
 * or, for a position in the BCC, by the SEL_REQ of resolve_bcc(). Returns true
 * and a cascade level, with its BCC, that a card answered.
 *
 * The verdict claims only what ran. A reading is told apart from the other
 * only by an SDD_REQ under each, one completing the level with a correct BCC
 * and the other failing in both layouts. A SEL_REQ answered under the BCC
 * reading shows that the four bytes are a card's CL1, not where the chip
 * counts from, since the other reading then gives no usable position.
 */
static __noinline bool step7b_resolve(const struct sdd_result *res, uint8_t cl[SDD_RES_LEN])
{
	static const struct reading readings[] = {
		{.name = "from the start of the answer", .offset = 0U},
		{.name = "from the start of the frame", .offset = SDD_HEADER_BITS},
	};
	struct outcome out[ARRAY_SIZE(readings)];
	uint8_t found[SDD_RES_LEN];
	bool any = false;
	bool told = false;

	LOG_INF("step 7b: resolve the first collision of step 7 under each reading of its "
		"position");
	LOG_INF("  collided answer [%s], rx_len %zu, rx_last_bits %u, collision_bytes %u, "
		"collision_bits %u = %u bits counted",
		hex(res->coll_rx, res->coll_len), res->coll_len, res->coll_last_bits,
		res->coll_bytes, res->coll_bits, (8U * res->coll_bytes) + res->coll_bits);

	for (size_t i = 0; i < ARRAY_SIZE(readings); i++) {
		if (resolve_one(res, &readings[i], found, &out[i]) && !any) {
			memcpy(cl, found, SDD_RES_LEN);
			any = true;
		}
	}

	LOG_INF("  VERDICT: reading 'answer': %s; reading 'frame': %s", outcome_text(&out[0]),
		outcome_text(&out[1]));

	for (size_t i = 0; i < ARRAY_SIZE(readings); i++) {
		const struct outcome *o = &out[i];
		const struct outcome *other = &out[1U - i];

		if ((o->kind == OUTCOME_SDD) && (o->passed != 0U) && (other->kind == OUTCOME_SDD) &&
		    (other->passed == 0U)) {
			LOG_INF("  counting origin: only reading '%s' resolved the collision by "
				"SDD_REQ; the other was tried and failed",
				readings[i].name);
			told = true;
		}
	}
	if (!told) {
		LOG_INF("  counting origin: not told apart by this run (that needs an SDD_REQ "
			"under each reading, one passing and one failing)");
	}

	return any;
}

/* Step 8 bookkeeping. */
struct sel_stats {
	struct tally wupa;
	struct tally sel_crc;
	struct tally sel_raw;
	struct tally slp;
	unsigned int crc_match;
	unsigned int crc_match_reversed;
	unsigned int crc_mismatch;
	unsigned int complete;
	uint8_t nfcid1[10];
	size_t nfcid1_len;
	uint8_t final_sel_res;
};

static const char *platform_name(uint8_t sel_res)
{
	static const char *const names[] = {"Type 2 Tag", "Type 4A Tag", "NFC-DEP",
					    "NFC-DEP and Type 4A Tag"};

	return names[FIELD_GET(SEL_RES_PLATFORM, sel_res)]; /* DP Table 20, 6.8.2.3-9 */
}

static char line[384];
static size_t line_pos;

static void line_add(const char *s)
{
	line_pos += snprintf(&line[line_pos], sizeof(line) - MIN(line_pos, sizeof(line)), "%s", s);
	line_pos = MIN(line_pos, sizeof(line) - 1U);
}

/*
 * One SEL_REQ for cascade level @p lvl. With @p raw it is sent with TX_CRC
 * only and the SEL_RES comes back with its CRC_A bytes, which the app checks
 * itself. Returns true and the SEL_RES byte on an answer of the right length.
 */
static __noinline bool select_level(unsigned int lvl, const uint8_t cl[SDD_RES_LEN], bool raw,
				    struct sel_stats *st, uint8_t *sel_res)
{
	static const uint8_t sel_cmd[CL_COUNT] = {SEL_CMD_CL1, SEL_CMD_CL2, SEL_CMD_CL3};
	uint8_t req[2U + SDD_RES_LEN];
	struct st25r3916_nfca_frame f;
	char buf[160];
	bool ok = false;
	int ret;

	req[0] = sel_cmd[lvl];
	req[1] = SEL_PAR_SEL_REQ;
	memcpy(&req[2], cl, SDD_RES_LEN);

	ret = frame(&f, ST25R3916_NFCA_TX_DATA,
		    raw ? ST25R3916_NFCA_TX_CRC : (ST25R3916_NFCA_TX_CRC | ST25R3916_NFCA_RX_CRC),
		    req, sizeof(req));
	tally_add(raw ? &st->sel_raw : &st->sel_crc, ret);

	if ((ret == 0) && raw && (f.rx_len == SEL_RES_LEN + CRC_A_LEN)) {
		uint16_t c1 = crc_a(CRC_A_PRESET, f.rx, SEL_RES_LEN);
		uint16_t c2 = crc_a(CRC_A_PRESET_REVERSED, f.rx, SEL_RES_LEN);
		uint16_t got = (uint16_t)f.rx[1] | ((uint16_t)f.rx[2] << 8); /* CRC_A1 first */

		if (got == c1) {
			st->crc_match++;
		} else if (got == c2) {
			st->crc_match_reversed++;
		} else {
			st->crc_mismatch++;
		}
		*sel_res = f.rx[0];
		ok = true;
		snprintf(buf, sizeof(buf),
			 " CL%u raw [%s]; CRC_A seed 6363h: %02x %02x, seed C6C6h: %02x %02x: %s",
			 lvl + 1U, hex(f.rx, f.rx_len), c1 & 0xFFU, c1 >> 8, c2 & 0xFFU, c2 >> 8,
			 (got == c1) ? "6363h MATCHES"
				     : ((got == c2) ? "C6C6h MATCHES" : "NEITHER"));
	} else if ((ret == 0) && !raw && (f.rx_len == SEL_RES_LEN)) {
		*sel_res = f.rx[0];
		ok = true;
		snprintf(buf, sizeof(buf), " CL%u SEL_RES [%s]", lvl + 1U, hex(f.rx, f.rx_len));
	} else if (ret == 0) {
		snprintf(buf, sizeof(buf), " CL%u answer [%s] of unexpected length", lvl + 1U,
			 hex(f.rx, f.rx_len));
	} else {
		snprintf(buf, sizeof(buf), " CL%u SEL_REQ %s", lvl + 1U, rc_name(ret));
	}
	line_add(buf);
	after_answer(ret);

	return ok;
}

/*
 * Learn cascade level @p lvl (2 or 3) with SDD_REQ CLn and no NFCID1 bits. The
 * card is in READY_A' or READY_A'' after a SEL_RES with the cascade bit
 * (Activity 6.3.1.3, 6.4.1.3) and answers it there (6.4.1.1, 6.5.1.1).
 */
static __noinline bool learn_level(unsigned int lvl, uint8_t cl[SDD_RES_LEN])
{
	static const uint8_t sel_cmd[CL_COUNT] = {SEL_CMD_CL1, SEL_CMD_CL2, SEL_CMD_CL3};
	const uint8_t req[] = {sel_cmd[lvl], SEL_PAR_SDD_NO_BITS};
	struct st25r3916_nfca_frame f;
	char what[48];
	int ret;

	ret = frame(&f, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_ANTICOLLISION, req, sizeof(req));
	snprintf(what, sizeof(what), "    SDD_REQ CL%u", lvl + 1U);
	log_answer(what, ret, &f);
	after_answer(ret);
	if (!sdd_res_complete(ret, &f)) {
		return false;
	}
	memcpy(cl, f.rx, SDD_RES_LEN);

	return true;
}

/*
 * Step 8: select the card with SEL_REQ (DP 6.8.1), every cascade level, 50
 * rounds, the SEL_REQs of alternate rounds with CRC_A checked by the chip and
 * returned raw.
 *
 * Card states: round 1 starts after a field reset and a REQA, so the card is
 * in READY_A (Activity 6.2.1.4). A SEL_REQ CL1 with its NFCID1 CL1 is valid
 * there without a new SDD_REQ (6.3.1.2), as Device Activation does (9.4.4).
 * A SEL_RES with the cascade bit leaves it in READY_A' (6.3.1.3), where the
 * next level is learnt once with SDD_REQ CL2 and selected (6.4.1.1-3), and
 * likewise for CL3 (6.5.1.1-2). Fully selected, it is in ACTIVE_A; SLP_REQ
 * puts it in SLEEP_A (6.6.1.1), and the next round's WUPA wakes it to
 * READY_A* (6.7.1.1), from where the same SEL_REQs lead to ACTIVE_A*. A second
 * card in the field is in IDLE after a SEL_REQ that does not match it (OTHER,
 * 6.3.1.5); WUPA makes it answer too, and the next SEL_REQ sends it back.
 */
static __noinline void step8_sel(const uint8_t cl1[SDD_RES_LEN])
{
	static const uint8_t slp_req[] = {SLP_REQ_B1, SLP_REQ_B2};
	static uint8_t cl[CL_COUNT][SDD_RES_LEN];
	static struct sel_stats st;
	struct st25r3916_nfca_frame f;
	unsigned int levels_known = 1U;
	int ret;

	memset(&st, 0, sizeof(st));
	memcpy(cl[0], cl1, SDD_RES_LEN);

	LOG_INF("step 8: select x%d; odd rounds SEL_REQ with TX_CRC | RX_CRC, even rounds TX_CRC "
		"only (raw SEL_RES + CRC_A, checked by the app with Zephyr crc16_ccitt(), "
		"include/zephyr/sys/crc.h line 224, the CRC-16/ISO-HDLC polynomial its comment "
		"names at line 208, the polynomial taken from there; preset %04xh and, "
		"bit-reversed, %04xh; no final XOR)",
		SEL_COUNT, CRC_A_PRESET, CRC_A_PRESET_REVERSED);
	LOG_INF("  NFCID1 CL1 + BCC [%s]%s; SLP_REQ [%s] with TX_CRC, no answer expected",
		hex(cl1, SDD_RES_LEN), (cl1[0] == NFCID1_CT) ? " (CT: more levels follow)" : "",
		hex(slp_req, sizeof(slp_req)));

	(void)field_reset();
	ret = frame(&f, ST25R3916_NFCA_TX_REQA, 0U, NULL, 0);
	log_answer("  REQA before round 1 (IDLE -> READY_A)", ret, &f);
	after_answer(ret);

	for (int i = 0; i < SEL_COUNT; i++) {
		bool raw = (i % 2) == 1;
		bool complete = false;
		uint8_t sel_res = 0;
		char buf[48];

		line_pos = 0;
		line[0] = '\0';
		snprintf(buf, sizeof(buf), "  #%02d %s:", i + 1, raw ? "raw" : "crc");
		line_add(buf);

		if (i > 0) {
			ret = frame(&f, ST25R3916_NFCA_TX_WUPA, 0U, NULL, 0);
			tally_add(&st.wupa, ret);
			snprintf(buf, sizeof(buf), " WUPA (SLEEP_A) %s,", rc_name(ret));
			line_add(buf);
			after_answer(ret);
		}

		for (unsigned int lvl = 0; lvl < CL_COUNT; lvl++) {
			if (lvl >= levels_known) {
				if (!learn_level(lvl, cl[lvl])) {
					line_add(" next level not learnt");
					break;
				}
				levels_known = lvl + 1U;
			}
			if (!select_level(lvl, cl[lvl], raw, &st, &sel_res)) {
				break;
			}
			if ((sel_res & SEL_RES_CASCADE) == 0U) {
				complete = true;
				if (st.complete == 0U) {
					st.nfcid1_len = 0;
					for (unsigned int k = 0; k <= lvl; k++) {
						size_t from = (k < lvl) ? 1U : 0U;

						memcpy(&st.nfcid1[st.nfcid1_len], &cl[k][from],
						       4U - from);
						st.nfcid1_len += 4U - from;
					}
					st.final_sel_res = sel_res;
				}
				st.complete++;
				break;
			}
		}

		ret = frame(&f, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_TX_CRC, slp_req,
			    sizeof(slp_req));
		tally_add(&st.slp, ret);
		after_answer(ret);
		snprintf(buf, sizeof(buf), ", %s, SLP_REQ %s",
			 complete ? "complete" : "NOT complete", rc_name(ret));
		line_add(buf);
		LOG_INF("%s", line);
		k_msleep(ROUND_GAP_MS);
	}

	tally_log("  WUPA (rounds 2 on)", &st.wupa);
	tally_log("  SEL_REQ TX_CRC | RX_CRC", &st.sel_crc);
	tally_log("  SEL_REQ TX_CRC only (raw)", &st.sel_raw);
	tally_log("  SLP_REQ (no answer is -ETIMEDOUT)", &st.slp);
	LOG_INF("  raw SEL_RES CRC_A: seed 6363h matches %u, seed C6C6h matches %u, neither %u",
		st.crc_match, st.crc_match_reversed, st.crc_mismatch);
	if (st.complete > 0U) {
		LOG_INF("  complete selections %u of %d; NFCID1 (%zu bytes) [%s]; final SEL_RES "
			"%02x: "
			"cascade bit 0, platform bits %lu = %s",
			st.complete, SEL_COUNT, st.nfcid1_len, hex(st.nfcid1, st.nfcid1_len),
			st.final_sel_res,
			(unsigned long)FIELD_GET(SEL_RES_PLATFORM, st.final_sel_res),
			platform_name(st.final_sel_res));
	} else {
		LOG_INF("  complete selections 0 of %d", SEL_COUNT);
	}
}

/*
 * Step 9 stays skipped: it would need an exchange that ends in a CRC error on
 * purpose. In NFC-A (DP Table 5) every command sent with CRC_A, SEL_REQ and
 * SLP_REQ, is answered with CRC_A or not at all, so a working card gives no
 * CRC error. The Type 2 Tag NACK (its value in Digital Protocol 1.0 section
 * 9.3, Table 53; its frame in DP 12.3.1.1 and 12.4.1.3) has no CRC_A, but it
 * is a 4-bit short frame: it has no CRC bytes to fail a check either. Step 8's raw
 * rounds answer the CRC question instead.
 */
static void step9_crc_error(void)
{
	LOG_INF("step 9: SKIPPED: deliberate CRC error");
	LOG_INF("  NFC-A (DP 2.3 Table 5): SEL_REQ is answered with CRC_A, SLP_REQ not at all; a "
		"Type 2 NACK (DP 2.3 12.3.1.1) is a 4-bit frame with no CRC to fail; see step 8's "
		"raw rounds for the CRC check");
}

/*
 * Step 9b: the same short exchange under a matrix of receiver settings, one
 * table line per setting. Every line starts with SWEEP_PREFIX so that the
 * table can be cut out of the log and diffed.
 *
 * Each exchange starts from a field reset (all cards in IDLE, Activity
 * 4.1.1.5, 6.1.1.1), sends REQA (IDLE -> READY_A, 6.2.1.4), then, if anything
 * was on air, SDD_REQ CL1 with no NFCID1 bits as an anticollision frame (a
 * card stays in READY_A, 6.3.1.1), then, after a clean SDD_RES with a good
 * BCC, SEL_REQ CL1 with it (READY_A -> ACTIVE_A or READY_A', 6.3.1.2-3). The
 * next exchange's field reset puts the card back in IDLE, so no WUPA is
 * needed.
 *
 * Every field and value a row writes is printed in DS12484 Rev 8
 * (ST25R3916) or DS13541 Rev 11 (ST25R3916B); each op names its table. The
 * two datasheets number these tables alike except IO configuration register
 * 2 (DS12484 Table 20, DS13541 Table 21), Operation control (DS12484 Table
 * 21, DS13541 Table 22), Bit rate coding (DS12484 Table 26, DS13541 Table
 * 27) and the ISO14443A and NFC 106kb/s settings register with antcl
 * (DS12484 Table 27, DS13541 Table 28). Tables 7, 96, 97 and 107 to 111 are DS13541 only,
 * for registers the ST25R3916 does not have. A row changes the registers it
 * names from the values read before the step, which are those
 * st25r3916_nfca_setup() leaves; every other register keeps that value. Every
 * frame the chip layer sends starts with Reset RX gain, which loads Receiver
 * configuration register 4 into the AGC, squelch and RSSI block (section
 * 4.4.9; Table 43 note 1), so a row that changes register 4 takes effect from
 * its first frame.
 */

/* Common start of every line of step 9b. */
#define SWEEP_PREFIX "rxsweep:"

/*
 * Exchanges per row. Chosen: one exchange takes about 15 ms (two waits of
 * 5.1 ms and three frames), so a row takes about 0.3 s.
 */
#define SWEEP_EXCHANGES 20

/* Register changes in one row, and distinct collision positions kept per row. */
#define SWEEP_OPS_MAX   8
#define SWEEP_COL_SLOTS 4

/* SDD_REQs per row with a collision or damage that get a coldetail line. */
#define SWEEP_COLDETAIL_MAX 5

/*
 * Field value of an op meaning: the other value of a one-bit field than
 * before the step. Above any byte, so that a whole register can take FFh.
 */
#define SWEEP_FLIP 0x100U

/* sel_last_bit before a clean SDD_RES: no SEL_REQ was sent. */
#define SWEEP_NO_BIT 0xFFU

/* Correlator configuration register 1, space B 0Ch: the ISO-A 106k meanings. Table 46. */
#define CORR1_S7    BIT(7) /* AM and PM AGC linked */
#define CORR1_S6    BIT(6) /* 1: collision level equal to the data slicer level */
#define CORR1_S5    BIT(5) /* 0: Vref -50 mV, first squelch step -100 mV; 1: -100 mV, -200 mV */
#define CORR1_S4    BIT(4) /* 1: AM and PM summed before digitizing (summation mode) */
#define CORR1_S2    BIT(2) /* 1: fast data slicer */
#define CORR1_S_1_0 GENMASK(1, 0) /* collision level: 00 16 %, 01 28 %, 10 41 %, 11 53 % */

/* Receiver configuration register 1: the four zero bits z600k, h200, h80, z12k. Table 40. */
#define RX1_ZEROS GENMASK(3, 0)

/* Receiver configuration register 3: rg1_am<2:0> and rg1_pm<2:0> together. Table 42. */
#define RX3_RG1_BOTH (ST25R3916_FIELD_RG1_AM | ST25R3916_FIELD_RG1_PM)

/*
 * AWS configuration 2, bits 5:0 (am_sym, en_modsink, am_filt<3:0>); bits 7:6
 * are RFU. DS13541 Table 97.
 */
#define AWS2_FIELDS GENMASK(5, 0)

/* A field that fills its register. */
#define REG_ALL GENMASK(7, 0)

/* Squelch timer register, space B 0Fh: sqt<7:0> fills it. Table 56. */
#define SQT_ALL REG_ALL

/*
 * sqt = 0Ah: 10 steps of 64/fc (the Mask receive timer's step with mrt_step
 * = 0, Table 56), 640/fc. Above 5 and below the app's mrt of 12 (MASK_RX_FC
 * / 64), so squelch stops at 640/fc and its gain reduction is kept as the
 * start of the AGC (Table 56). With sqt at its reset value 0, squelch runs
 * until the Mask receive timer ends. The count is chosen within that range.
 */
#define SQT_LOCK 0x0AU

/* One step of the Mask receive timer with mrt_step = 0, in carrier periods. Table 48. */
#define MRT_STEP_FC 64U

/* The app sets mrt_step to 0 through the chip layer, so the timer counts in 64/fc. */
BUILD_ASSERT((MASK_RX_FC / MRT_STEP_FC) > SQT_LOCK);

BUILD_ASSERT((MASK_RX_FC % MRT_STEP_FC) == 0U);

/*
 * The no-response rows are named by what the chip's No-response timer is
 * loaded with. The chip layer loads it with the wait it is handed plus
 * ST25R3916_NFCA_RX_START_DETECT_FC (512/fc), rounded up to the timer's
 * 64/fc step (DS12484 and DS13541 Tables 49 to 51); NRT_LOAD_FC() is that
 * sum. The digital backend hands 1428/fc for REQA, WUPA and SDD_REQ
 * (FDT_A,LISTEN,MIN 1172/fc after a last bit of 0, DP Table 22, n = 9, plus
 * its chosen 256/fc) and 1492/fc for SEL_REQ (1236/fc after a last bit of
 * 1), which load 1984/fc and 2048/fc. Before the chip layer added the delay
 * it loaded 1472/fc and 1536/fc. The rows hand 960/fc (SEL_REQ 64/fc more),
 * which loads 1472/1536 as before, then 512/fc and 1024/fc more, which load
 * 1984/2048 as now and 2496/2560.
 */
#define NRT_ROW_FC        960U
#define NRT_ROW_SEL_FC    64U
#define NRT_LOAD_FC(wait) ROUND_UP((wait) + ST25R3916_NFCA_RX_START_DETECT_FC, MRT_STEP_FC)
BUILD_ASSERT(NRT_LOAD_FC(NRT_ROW_FC) == 1472U);
BUILD_ASSERT(NRT_LOAD_FC(NRT_ROW_FC + NRT_ROW_SEL_FC) == 1536U);

/*
 * After each row the sweep waits until the log has gone out (deferred
 * logging; log_data_pending()), so that a row's lines never pile up in the
 * log buffer behind a slow console. At most this long, in steps of
 * SWEEP_DRAIN_STEP_MS; chosen: a row's worst output, about 4 KB, takes about
 * 0.35 s at 115200 baud.
 */
#define SWEEP_DRAIN_MAX_MS  2000
#define SWEEP_DRAIN_STEP_MS 5

/*
 * Last bit on air of REQA and of SDD_REQ CL1 with no NFCID1 bits. SENS_REQ is
 * the 7-bit short frame 26h, sent lsb first, so its last bit is b7 = 0 (DP
 * 6.3.2, Table 8). SDD_REQ 93h 20h is sent as whole bytes, each followed by
 * an odd parity bit (DP 6.3.3.1), so its last bit is the parity bit of 20h,
 * which has one bit set: 0. SEL_REQ ends with the parity bit of CRC_A2,
 * worked out per row from the NFCID1 CL1 the card sent.
 */
#define SENS_REQ_CODE 0x26U
#define SENS_REQ_BITS 7U

/* Which chip a row runs on. */
enum sweep_chip {
	SWEEP_BOTH,
	/* The ST25R3916B only: for a board fact that concerns that chip alone. */
	SWEEP_B_ONLY,
};

/* A register the step reads first, with its reset value on each chip. */
struct sweep_reg {
	uint16_t reg;
	const char *name;
	/*
	 * Reset value: DS12484 for the ST25R3916, DS13541 for the ST25R3916B,
	 * except where a comment says it was read on a chip after Set default.
	 */
	uint8_t reset_3916;
	uint8_t reset_3916b;
	const char *table;
	/* Some row writes it, so it is written for every row and restored. */
	bool written;
	/* The register exists on the ST25R3916B only: not touched on the ST25R3916. */
	bool b_only;
};

static const struct sweep_reg sweep_regs[] = {
	/*
	 * ST25R3916: all bits 0, DS12484 Table 40 (not seen on a chip).
	 * ST25R3916B: 08h, z600k 1, read on a chip after Set default,
	 * 2026-11-17 (nrf54lm20dk, ST25R3916B revision 1); DS13541 Table 40
	 * prints 00h.
	 */
	{ST25R3916_REG_RECEIVER_CONFIGURATION_1, "Receiver configuration 1", 0x00, 0x08,
	 "Table 40, B: 00 printed, 08 read on a chip", true, false},
	/*
	 * sqm_dyn, agc_en and agc_m 1; agc6_3 0 on the ST25R3916 and 1 on the
	 * ST25R3916B. Table 41 of each.
	 */
	{ST25R3916_REG_RECEIVER_CONFIGURATION_2, "Receiver configuration 2", 0x2C, 0x2D, "Table 41",
	 true, false},
	/* rg1_am and rg1_pm 110b, the first stage's largest gain reduction. Table 42. */
	{ST25R3916_REG_RECEIVER_CONFIGURATION_3, "Receiver configuration 3", 0xD8, 0xD8, "Table 42",
	 true, false},
	/* rg2_am and rg2_pm 0. Table 43. */
	{ST25R3916_REG_RECEIVER_CONFIGURATION_4, "Receiver configuration 4", 0x00, 0x00, "Table 43",
	 true, false},
	/* corr_s7, corr_s4, corr_s1 and corr_s0 1. Table 46. */
	{ST25R3916_REG_CORRELATOR_CONFIGURATION_1, "Correlator configuration 1", 0x93, 0x93,
	 "Table 46", true, false},
	/* All bits 0. Table 47. */
	{ST25R3916_REG_CORRELATOR_CONFIGURATION_2, "Correlator configuration 2", 0x00, 0x00,
	 "Table 47", false, false},
	/* All bits 0. Table 56. */
	{ST25R3916_REG_SQUELCH_TIMER, "Squelch timer", 0x00, 0x00, "Table 56", true, false},
	/* All bits 0, rx_start_emv among them. Table 38. */
	{ST25R3916_REG_EMD_SUPPRESSION_CONFIGURATION, "EMD suppression configuration", 0x00, 0x00,
	 "Table 38", true, false},
	/* lm_dri 1, every other bit 0 (dis_reg_am 0). Table 79. */
	{ST25R3916_REG_AUXILIARY_MODULATION_SETTING, "Auxiliary modulation setting", 0x10, 0x10,
	 "Table 79", true, false},
	/*
	 * All bits 0 (act_amsink 0 on the ST25R3916B, slow_up 0 on the
	 * ST25R3916). The driver sets sup3V and io_drv_lvl at power-on, so the
	 * value read differs from the reset value. DS12484 Table 20, DS13541
	 * Table 21.
	 */
	{ST25R3916_REG_IO_CONFIGURATION_2, "IO configuration 2", 0x00, 0x00, "T20 / B T21", true,
	 false},
	/* am_mod 7h, d_res 0. Table 76. */
	{ST25R3916_REG_TX_DRIVER, "TX driver", 0x70, 0x70, "Table 76", true, false},
	/* Defined bits 0; bits 7:4 and 2 are RFU with no default printed. DS13541 Table 96. */
	{ST25R3916_REG_AWS_CONFIG_1, "AWS configuration 1", 0x00, 0x00, "B Table 96", true, true},
	/* Defined bits 0; bits 7:6 are RFU with no default printed. DS13541 Table 97. */
	{ST25R3916_REG_AWS_CONFIG_2, "AWS configuration 2", 0x00, 0x00, "B Table 97", true, true},
	/* All bits 0. DS13541 Table 107. */
	{ST25R3916_REG_AWS_TIME_1, "AWS time 1", 0x00, 0x00, "B Table 107", true, true},
	/* All bits 0. DS13541 Table 109. */
	{ST25R3916_REG_AWS_TIME_3, "AWS time 3", 0x00, 0x00, "B Table 109", true, true},
	/* All bits 0. DS13541 Table 110. */
	{ST25R3916_REG_AWS_TIME_4, "AWS time 4", 0x00, 0x00, "B Table 110", true, true},
	/* aat_A 80h. Table 74. */
	{ST25R3916_REG_ANTENNA_TUNING_CONTROL_1, "Antenna tuning control 1", 0x80, 0x80, "Table 74",
	 true, false},
	/* aat_B 80h. Table 75. */
	{ST25R3916_REG_ANTENNA_TUNING_CONTROL_2, "Antenna tuning control 2", 0x80, 0x80, "Table 75",
	 true, false},
};

/* One field set by a row; the list ends at the first op without a field name. */
struct sweep_op {
	uint16_t reg;
	uint8_t mask;
	/* Field value, not shifted; SWEEP_FLIP for the other value of a one-bit field. */
	uint16_t val;
	const char *field;
	const char *table;
	/* The field exists on the ST25R3916B only; the row is skipped on the ST25R3916. */
	bool b_only;
};

struct sweep_row {
	const char *name;
	/* Mask receive time of the row's frames; 0 for the app's MASK_RX_FC. */
	uint32_t mask_rx_fc;
	/*
	 * No-response wait of the row's REQA and SDD_REQ, NRT_ROW_SEL_FC more
	 * for its SEL_REQ, as handed to the chip layer; 0 for NO_RESPONSE_FC.
	 */
	uint32_t no_response_fc;
	/*
	 * Correlator configuration 1 for the SDD_REQ alone: the row's value with
	 * corr_s6 0 and corr_s<1:0> = sdd_corr_s10, written just before the
	 * SDD_REQ and the row's value written back after it (Table 46).
	 */
	bool sdd_corr;
	uint8_t sdd_corr_s10;
	/* The SDD_REQ goes as a standard frame, without the anticollision flag. */
	bool sdd_standard;
	enum sweep_chip chip;
	struct sweep_op op[SWEEP_OPS_MAX];
};

#define OP_RX1(m, v, f)                                                                            \
	{                                                                                          \
		ST25R3916_REG_RECEIVER_CONFIGURATION_1, (m), (v), (f), "T40", false                \
	}
#define OP_RX2(m, v, f)                                                                            \
	{                                                                                          \
		ST25R3916_REG_RECEIVER_CONFIGURATION_2, (m), (v), (f), "T41", false                \
	}
#define OP_RX3(m, v, f)                                                                            \
	{                                                                                          \
		ST25R3916_REG_RECEIVER_CONFIGURATION_3, (m), (v), (f), "T42", false                \
	}
#define OP_RX4(m, v, f)                                                                            \
	{                                                                                          \
		ST25R3916_REG_RECEIVER_CONFIGURATION_4, (m), (v), (f), "T43", false                \
	}
#define OP_CORR(m, v, f)                                                                           \
	{                                                                                          \
		ST25R3916_REG_CORRELATOR_CONFIGURATION_1, (m), (v), (f), "T46", false              \
	}
#define OP_SQT(v)                                                                                  \
	{                                                                                          \
		ST25R3916_REG_SQUELCH_TIMER, SQT_ALL, (v), "sqt", "T56", false                     \
	}
#define OP_EMD_START(v)                                                                            \
	{                                                                                          \
		ST25R3916_REG_EMD_SUPPRESSION_CONFIGURATION, ST25R3916_BIT_RX_START_EMV, (v),      \
			"rx_start_emv", "T38", false                                               \
	}
#define OP_AUXMOD(m, v, f)                                                                         \
	{                                                                                          \
		ST25R3916_REG_AUXILIARY_MODULATION_SETTING, (m), (v), (f), "T79", false            \
	}
#define OP_AMSINK(v)                                                                               \
	{                                                                                          \
		ST25R3916_REG_IO_CONFIGURATION_2, ST25R3916_BIT_ACT_AMSINK, (v), "act_amsink",     \
			"B T21", true                                                              \
	}
#define OP_AAT_EN(v)                                                                               \
	{                                                                                          \
		ST25R3916_REG_IO_CONFIGURATION_2, ST25R3916_BIT_AAT_EN, (v), "aat_en",             \
			"T20 / B T21", false                                                       \
	}
#define OP_AM_MOD(v)                                                                               \
	{                                                                                          \
		ST25R3916_REG_TX_DRIVER, ST25R3916_FIELD_AM_MOD, (v), "am_mod", "T76", false       \
	}
#define OP_AWS1(v)                                                                                 \
	{                                                                                          \
		ST25R3916_REG_AWS_CONFIG_1, REG_ALL, (v), "AWS config 1", "B T96", true            \
	}
#define OP_AWS2(v)                                                                                 \
	{                                                                                          \
		ST25R3916_REG_AWS_CONFIG_2, AWS2_FIELDS, (v), "am_sym,en_modsink,am_filt",         \
			"B T97/T7", true                                                           \
	}
#define OP_AWST1(v)                                                                                \
	{                                                                                          \
		ST25R3916_REG_AWS_TIME_1, REG_ALL, (v), "AWS time 1", "B T107/T7", true            \
	}
#define OP_AWST3(v)                                                                                \
	{                                                                                          \
		ST25R3916_REG_AWS_TIME_3, REG_ALL, (v), "AWS time 3", "B T109/T7", true            \
	}
#define OP_AWST4(v)                                                                                \
	{                                                                                          \
		ST25R3916_REG_AWS_TIME_4, REG_ALL, (v), "AWS time 4", "B T110/T7", true            \
	}
#define OP_AAT_A(v)                                                                                \
	{                                                                                          \
		ST25R3916_REG_ANTENNA_TUNING_CONTROL_1, REG_ALL, (v), "aat_A", "T74", false        \
	}
#define OP_AAT_B(v)                                                                                \
	{                                                                                          \
		ST25R3916_REG_ANTENNA_TUNING_CONTROL_2, REG_ALL, (v), "aat_B", "T75", false        \
	}
/* Written after every field on, which writes Operation control whole. */
#define OP_OPCTL(m, v, f)                                                                          \
	{                                                                                          \
		ST25R3916_REG_OPERATION_CONTROL, (m), (v), (f), "T21 / B T22", false               \
	}

/* A row of register changes only. */
#define ROW(n, ...)                                                                                \
	{                                                                                          \
		.name = (n), .op = { __VA_ARGS__ }                                                 \
	}
/* A row on one chip only. */
#define ROW_CHIP(n, c, ...)                                                                        \
	{                                                                                          \
		.name = (n), .chip = (c), .op = { __VA_ARGS__ }                                    \
	}
/* A row with its own no-response wait. */
#define ROW_NRT(n, nrt, ...)                                                                       \
	{                                                                                          \
		.name = (n), .no_response_fc = (nrt), .op = { __VA_ARGS__ }                        \
	}
/* Correlator configuration 1 with corr_s6 1, and for the SDD_REQ corr_s6 0, corr_s<1:0> s10. */
#define ROW_CORR_SDD(n, s10)                                                                       \
	{                                                                                          \
		.name = (n), .sdd_corr = true, .sdd_corr_s10 = (s10),                              \
		.op = { OP_CORR(CORR1_S6, 1, "corr_s6") }                                          \
	}

/*
 * The DS13541 section 4.2.12 enable values for active wave shaping with OOK:
 * Auxiliary modulation setting 94h (dis_reg_am 1, lm_dri 1, rgs_am 1; Table
 * 79), act_amsink 0 (Table 21), AWS configuration 1 @p aws1 (08h in 4.2.12:
 * vddrf_cont 1; Table 96), am_mod Fh (82 %, Table 77), AWS configuration 2
 * 1xh (am_sym 0, en_modsink 1) with am_filt @p filt, and AWS time 1, 3 and 4
 * @p t1, @p t3, @p t4, the last four as Table 7 gives them per transient.
 */
#define ROW_AWS(n, aws1, filt, t1, t3, t4)                                                         \
	ROW_CHIP((n), SWEEP_B_ONLY, OP_AUXMOD(REG_ALL, 0x94, "aux mod setting"), OP_AMSINK(0),     \
		 OP_AWS1(aws1), OP_AM_MOD(0xF), OP_AWS2(0x10 | (filt)), OP_AWST1(t1),              \
		 OP_AWST3(t3), OP_AWST4(t4))

/* aat_en 1 with aat_A = aat_B = @p v (Tables 20/21, 74, 75). */
#define ROW_AAT(n, v) ROW((n), OP_AAT_EN(1), OP_AAT_A(v), OP_AAT_B(v))

/* The steps of the cumulative rows, each row the one before and one step more. */
#define CUM_1 OP_RX3(RX3_RG1_BOTH, 0, "rg1_am,rg1_pm")
#define CUM_2 CUM_1, OP_RX1(ST25R3916_BIT_Z600K, 1, "z600k")
#define CUM_3 CUM_2, OP_CORR(CORR1_S6, 1, "corr_s6")
#define CUM_4                                                                                      \
	CUM_3, OP_RX2(ST25R3916_BIT_DEMOD_MODE, 1, "demod_mode"),                                  \
		OP_RX2(ST25R3916_BIT_AMD_SEL, 1, "amd_sel")
#define CUM_5 CUM_4, OP_EMD_START(1)
#define CUM_6 CUM_5, OP_CORR(CORR1_S4, 1, "corr_s4"), OP_CORR(CORR1_S7, 0, "corr_s7")

/*
 * The matrix: one thing at a time from the state before the step, then
 * combinations. Every field and value below is printed in the datasheets.
 */
static const struct sweep_row sweep_rows[] = {
	/* (a) Everything as st25r3916_nfca_setup() leaves it. */
	ROW("base", {0}),
	/* (b) Collision level equal to the data slicer level. Table 46. */
	ROW("s6", OP_CORR(CORR1_S6, 1, "corr_s6")),
	/* (c) The other collision levels with corr_s6 = 0; 11b (53 %) is the reset. Table 46. */
	ROW("col16", OP_CORR(CORR1_S_1_0, 0, "corr_s<1:0>")),
	ROW("col28", OP_CORR(CORR1_S_1_0, 1, "corr_s<1:0>")),
	ROW("col41", OP_CORR(CORR1_S_1_0, 2, "corr_s<1:0>")),
	/* (d) AGC off; AGC on the first eight subcarrier pulses only; the other AGC ratio. T41. */
	ROW("agcoff", OP_RX2(ST25R3916_BIT_AGC_EN, 0, "agc_en")),
	ROW("agc8", OP_RX2(ST25R3916_BIT_AGC_M, 0, "agc_m")),
	ROW("agcratio", OP_RX2(ST25R3916_BIT_AGC6_3, SWEEP_FLIP, "agc6_3")),
	/* (d) Automatic squelch off; squelch ratio 6/3. Table 41. */
	ROW("sqoff", OP_RX2(ST25R3916_BIT_SQM_DYN, 0, "sqm_dyn")),
	ROW("sqr6", OP_RX2(ST25R3916_BIT_PULZ_61, 1, "pulz_61")),
	/* (d) Squelch stopped early, its gain kept as the AGC's start. Table 56. */
	ROW("sqt10", OP_SQT(SQT_LOCK)),
	/* (d) Larger Vref and first squelch step. Table 46. */
	ROW("vref100", OP_CORR(CORR1_S5, 1, "corr_s5")),
	/*
	 * (e) Manual start of the gain reduction, both channels: 4h is the
	 * widest digitizer window (+12 dB), 8h that and the second and third
	 * stage 12 dB lower. Table 43.
	 */
	ROW("rg2x44", OP_RX4(ST25R3916_FIELD_RG2_AM, 4, "rg2_am"),
	    OP_RX4(ST25R3916_FIELD_RG2_PM, 4, "rg2_pm")),
	ROW("rg2x88", OP_RX4(ST25R3916_FIELD_RG2_AM, 8, "rg2_am"),
	    OP_RX4(ST25R3916_FIELD_RG2_PM, 8, "rg2_pm")),
	/*
	 * (f) One receive channel, AM or PM (rx_chn = 1 with ch_sel; DS13541
	 * Table 4, Table 22, Table 40; DS12484 Table 4, Table 21, Table 40).
	 * Both channels with automatic selection (rx_chn = rx_man = 0) is the
	 * base row.
	 */
	ROW("chAM", OP_OPCTL(ST25R3916_BIT_RX_CHN, 1, "rx_chn"),
	    OP_RX1(ST25R3916_BIT_CH_SEL, 0, "ch_sel")),
	ROW("chPM", OP_OPCTL(ST25R3916_BIT_RX_CHN, 1, "rx_chn"),
	    OP_RX1(ST25R3916_BIT_CH_SEL, 1, "ch_sel")),
	/* AM and PM digitized separately, with their AGCs independent. Table 46. */
	ROW("nosum", OP_CORR(CORR1_S4, 0, "corr_s4"), OP_CORR(CORR1_S7, 0, "corr_s7")),
	/* The mixer as AM demodulator, from RFI1 and RFI2, instead of the peak detector. T41. */
	ROW("mixer", OP_RX2(ST25R3916_BIT_AMD_SEL, 1, "amd_sel")),
	/* Fast data slicer. Table 46. */
	ROW("fastsl", OP_CORR(CORR1_S2, 1, "corr_s2")),
	/* (h) corr_s6 = 1 with each of the options above that work against noise. */
	ROW("s6+rg44", OP_CORR(CORR1_S6, 1, "corr_s6"), OP_RX4(ST25R3916_FIELD_RG2_AM, 4, "rg2_am"),
	    OP_RX4(ST25R3916_FIELD_RG2_PM, 4, "rg2_pm")),
	ROW("s6+vref", OP_CORR(CORR1_S6, 1, "corr_s6"), OP_CORR(CORR1_S5, 1, "corr_s5")),
	ROW("s6+sqt", OP_CORR(CORR1_S6, 1, "corr_s6"), OP_SQT(SQT_LOCK)),
	/*
	 * Correlator configuration 1 per frame type (Table 46): standard frames
	 * with corr_s6 1 (collision level at the data slicer level), the
	 * SDD_REQ with corr_s6 0 and each collision level of corr_s<1:0>.
	 */
	ROW_CORR_SDD("sdd16", 0),
	ROW_CORR_SDD("sdd28", 1),
	ROW_CORR_SDD("sdd41", 2),
	ROW_CORR_SDD("sdd53", 3),
	/*
	 * Receiver configuration 1 (DS13541 Tables 5, 6 and 40; DS12484 the
	 * same numbers): each low-pass setting Table 5 lists, the zeros at
	 * 0000; then each zero setting Table 6 lists, lp at 000.
	 */
	ROW("lp001", OP_RX1(ST25R3916_FIELD_LP, 1, "lp"), OP_RX1(RX1_ZEROS, 0, "zeros")),
	ROW("lp010", OP_RX1(ST25R3916_FIELD_LP, 2, "lp"), OP_RX1(RX1_ZEROS, 0, "zeros")),
	ROW("lp100", OP_RX1(ST25R3916_FIELD_LP, 4, "lp"), OP_RX1(RX1_ZEROS, 0, "zeros")),
	ROW("lp101", OP_RX1(ST25R3916_FIELD_LP, 5, "lp"), OP_RX1(RX1_ZEROS, 0, "zeros")),
	ROW("z0100", OP_RX1(RX1_ZEROS, 0x4, "zeros"), OP_RX1(ST25R3916_FIELD_LP, 0, "lp")),
	ROW("z0010", OP_RX1(RX1_ZEROS, 0x2, "zeros"), OP_RX1(ST25R3916_FIELD_LP, 0, "lp")),
	ROW("z0001", OP_RX1(RX1_ZEROS, 0x1, "zeros"), OP_RX1(ST25R3916_FIELD_LP, 0, "lp")),
	ROW("z0011", OP_RX1(RX1_ZEROS, 0x3, "zeros"), OP_RX1(ST25R3916_FIELD_LP, 0, "lp")),
	ROW("z0101", OP_RX1(RX1_ZEROS, 0x5, "zeros"), OP_RX1(ST25R3916_FIELD_LP, 0, "lp")),
	ROW("z1000", OP_RX1(RX1_ZEROS, 0x8, "zeros"), OP_RX1(ST25R3916_FIELD_LP, 0, "lp")),
	ROW("z1100", OP_RX1(RX1_ZEROS, 0xC, "zeros"), OP_RX1(ST25R3916_FIELD_LP, 0, "lp")),
	/*
	 * Receiver configuration 2 (Table 41): I/Q demodulation, which needs
	 * amd_sel 1; the same with AM and PM digitized separately (corr_s4 0,
	 * corr_s7 0, Table 46); the AGC algorithm with reset, as a control
	 * row: Table 41 recommends the one with preset for ISO14443A.
	 */
	ROW("iq", OP_RX2(ST25R3916_BIT_DEMOD_MODE, 1, "demod_mode"),
	    OP_RX2(ST25R3916_BIT_AMD_SEL, 1, "amd_sel")),
	ROW("iqnosum", OP_RX2(ST25R3916_BIT_DEMOD_MODE, 1, "demod_mode"),
	    OP_RX2(ST25R3916_BIT_AMD_SEL, 1, "amd_sel"), OP_CORR(CORR1_S4, 0, "corr_s4"),
	    OP_CORR(CORR1_S7, 0, "corr_s7")),
	ROW("agcalg1", OP_RX2(ST25R3916_BIT_AGC_ALG, 1, "agc_alg")),
	/*
	 * Receiver configuration 3 (Table 42): the first stage's gain, 0 full,
	 * 1 to 6 reduced 2.5 dB a step, 7 boosted 5.5 dB, the same on both
	 * channels; then 6 on one channel and full gain on the other.
	 */
	ROW("rg1x0", OP_RX3(ST25R3916_FIELD_RG1_AM, 0, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 0, "rg1_pm")),
	ROW("rg1x1", OP_RX3(ST25R3916_FIELD_RG1_AM, 1, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 1, "rg1_pm")),
	ROW("rg1x2", OP_RX3(ST25R3916_FIELD_RG1_AM, 2, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 2, "rg1_pm")),
	ROW("rg1x3", OP_RX3(ST25R3916_FIELD_RG1_AM, 3, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 3, "rg1_pm")),
	ROW("rg1x4", OP_RX3(ST25R3916_FIELD_RG1_AM, 4, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 4, "rg1_pm")),
	ROW("rg1x5", OP_RX3(ST25R3916_FIELD_RG1_AM, 5, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 5, "rg1_pm")),
	ROW("rg1x7", OP_RX3(ST25R3916_FIELD_RG1_AM, 7, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 7, "rg1_pm")),
	ROW("rg1am0", OP_RX3(ST25R3916_FIELD_RG1_AM, 0, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 6, "rg1_pm")),
	ROW("rg1pm0", OP_RX3(ST25R3916_FIELD_RG1_AM, 6, "rg1_am"),
	    OP_RX3(ST25R3916_FIELD_RG1_PM, 0, "rg1_pm")),
	/* EMD suppression configuration: a reception starts despite errors in its first four bits.
	 */
	ROW("rxstart1", OP_EMD_START(1)),
	/*
	 * No-response timer loads of 1472/fc (as before the chip layer added
	 * its detection delay), 1984/fc (as now) and 2496/fc, SEL_REQ 64/fc
	 * more (NRT_ROW_FC above), each with rx_start_emv 0 (the reset value)
	 * and 1 (Table 38).
	 */
	ROW_NRT("ld1472e0", NRT_ROW_FC, OP_EMD_START(0)),
	ROW_NRT("ld1472e1", NRT_ROW_FC, OP_EMD_START(1)),
	ROW_NRT("ld1984e0", NRT_ROW_FC + 512U, OP_EMD_START(0)),
	ROW_NRT("ld1984e1", NRT_ROW_FC + 512U, OP_EMD_START(1)),
	ROW_NRT("ld2496e0", NRT_ROW_FC + 1024U, OP_EMD_START(0)),
	ROW_NRT("ld2496e1", NRT_ROW_FC + 1024U, OP_EMD_START(1)),
#if defined(CONFIG_ST25R3916_CHECK_VDD_AM_2U2)
	/* Regulator AM with the active sink, for 2.2 uF on VDD_AM. DS13541 Tables 21 and 79. */
	ROW_CHIP("amsink1", SWEEP_B_ONLY, OP_AUXMOD(ST25R3916_BIT_DIS_REG_AM, 0, "dis_reg_am"),
		 OP_AMSINK(1)),
#endif
#if defined(CONFIG_ST25R3916_CHECK_VDD_AM_SMALL)
	/* Active wave shaping for 10 to 50 nF on VDD_AM, Table 7's three presets. DS13541 4.2.12.
	 */
	ROW_AWS("awsslow", 0x08, 0xC, 0x01, 0x9C, 0x0A),
	ROW_AWS("awsmed", 0x08, 0x8, 0x01, 0x79, 0x07),
	ROW_AWS("awsfast", 0x08, 0x4, 0x01, 0x57, 0x06),
	/* Medium with rgs_txonoff 1 as well, the field's on and off shaped (Table 96). */
	ROW_AWS("awsmed09", 0x09, 0x8, 0x01, 0x79, 0x07),
#endif
#if defined(CONFIG_ST25R3916_CHECK_AAT)
	/* The antenna tuning D/A converters on, both at each level. */
	ROW_AAT("aat00", 0x00),
	ROW_AAT("aat40", 0x40),
	ROW_AAT("aat80", 0x80),
	ROW_AAT("aatC0", 0xC0),
	ROW_AAT("aatFF", 0xFF),
#endif
	/*
	 * Diagnostic: SDD_REQ 93 20 as a standard frame. A collision is then an
	 * error the chip layer logs at debug level as "collision in a standard
	 * frame": whether I_col appears at all.
	 */
	{.name = "sddstd", .sdd_standard = true},
	/*
	 * Cumulative rows to find a tuned setting, not recommended values, on
	 * both chips: (i) full first-stage gain (Table 42); (ii) + z600k (Table
	 * 40); (iii) + corr_s6 (Table 46); (iv) + I/Q demodulation, demod_mode 1
	 * with amd_sel 1 (Table 41 of both datasheets); (v) + rx_start_emv
	 * (Table 38); (vi) + corr_s7 0 with corr_s4 1. Step (vi) is a pairing
	 * Table 46 does not document: DS13541 gives corr_s7 1 for summation mode
	 * (corr_s4 1) and corr_s7 0 for non-summation mode.
	 */
	ROW("cum1", CUM_1),
	ROW("cum2", CUM_2),
	ROW("cum3", CUM_3),
	ROW("cum4", CUM_4),
	ROW("cum5", CUM_5),
	ROW("cum6", CUM_6),
};

/*
 * The mask scan: the base row's registers with these mask receive times, in
 * whole steps of 64/fc from the shortest the timer documents, 256/fc, up to
 * 1280/fc, past both readings of where an answer starts (MASK_RX_FC above).
 * All lie within ST25R3916_NFCA_MASK_RX_FC_MIN and _MAX (Table 48). It shows
 * at which mask the answers to each command stop coming back clean.
 */
#define SCAN_ROW(fc)                                                                               \
	{                                                                                          \
		.name = "mask" #fc, .mask_rx_fc = (fc)                                             \
	}

static const struct sweep_row sweep_scan[] = {
	SCAN_ROW(256),  SCAN_ROW(512),  SCAN_ROW(640),  SCAN_ROW(704),  SCAN_ROW(768),
	SCAN_ROW(832),  SCAN_ROW(896),  SCAN_ROW(960),  SCAN_ROW(1024), SCAN_ROW(1088),
	SCAN_ROW(1152), SCAN_ROW(1216), SCAN_ROW(1280),
};

#define SWEEP_SETTINGS_ROWS ARRAY_SIZE(sweep_rows)
#define SWEEP_ALL_ROWS      (ARRAY_SIZE(sweep_rows) + ARRAY_SIZE(sweep_scan))

/* Row @p idx of the table: the settings rows, then the mask scan. */
static const struct sweep_row *sweep_row_get(size_t idx)
{
	return (idx < SWEEP_SETTINGS_ROWS) ? &sweep_rows[idx]
					   : &sweep_scan[idx - SWEEP_SETTINGS_ROWS];
}

/* What one row saw. */
struct sweep_count {
	/* The row does not run on this chip. */
	bool skipped;
	uint16_t reqa_ok;
	uint16_t reqa_to;
	uint16_t reqa_bad;
	uint16_t sdd_ok;
	uint16_t sdd_col;
	uint16_t sdd_par;
	uint16_t sdd_to;
	uint16_t sdd_oth;
	uint16_t sel_ok;
	uint16_t sel_crc;
	uint16_t sel_oth;
	/* Collision positions as (bytes << 3) | bits, with their counts. */
	uint8_t col_pos[SWEEP_COL_SLOTS];
	uint16_t col_n[SWEEP_COL_SLOTS];
	uint16_t col_more;
	/* Bus errors writing the row's registers or switching the field. */
	uint16_t errors;
	/* Last bit on air of the row's SEL_REQ, 0 or 1; SWEEP_NO_BIT before a clean SDD_RES. */
	uint8_t sel_last_bit;
	/* coldetail lines printed for the row. */
	uint8_t coldetail;
	/* After the row's last frame: RSSI display, Gain reduction state, Auxiliary display. */
	uint8_t rssi;
	uint8_t grs;
	uint8_t aux;
	int read_ret;
};

/* How a row's exchanges differ from the base row's, besides its registers. */
struct sweep_ctx {
	size_t idx;
	uint8_t opctl_extra;
	uint32_t nrt_fc;
	uint32_t nrt_sel_fc;
	/* Correlator configuration 1 for the SDD_REQ, and the row's own value. */
	bool sdd_corr;
	uint8_t corr_sdd;
	uint8_t corr_row;
	bool sdd_standard;
};

static struct sweep_count sweep_counts[SWEEP_ALL_ROWS];
static char sweep_line[768];
static char sweep_text[320];
static char coldetail_line[400];

static uint8_t sweep_op_apply(uint8_t v, const struct sweep_op *op)
{
	if (op->val == SWEEP_FLIP) {
		return v ^ op->mask;
	}

	return (v & (uint8_t)~op->mask) | ((uint8_t)(op->val * LSB_GET(op->mask)) & op->mask);
}

static const char *sweep_space(uint16_t reg)
{
	return ((reg & ST25R3916_SPACE_B) != 0U) ? "B:" : "A:";
}

/* Whether the chip in the build is the ST25R3916B. */
static bool sweep_is_b(void)
{
	const struct st25r3916_config *cfg = nfc->config;

	return cfg->ic_type == ST25R3916_IC_TYPE_ST25R3916B;
}

/* Whether row @p row runs on this chip: its chip field and no B-only register or bit on the A. */
static bool sweep_row_runs(const struct sweep_row *row)
{
	bool is_b = sweep_is_b();

	if ((row->chip == SWEEP_B_ONLY) && !is_b) {
		return false;
	}
	for (size_t k = 0; (k < SWEEP_OPS_MAX) && (row->op[k].field != NULL); k++) {
		if (row->op[k].b_only && !is_b) {
			return false;
		}
	}

	return true;
}

/* Whether register @p i of sweep_regs exists on this chip. */
static bool sweep_reg_here(size_t i)
{
	return !sweep_regs[i].b_only || sweep_is_b();
}

/* Field off for tFIELD_OFF, on with the row's extra Operation control bits, GT_A. */
static int sweep_field_reset(uint8_t opctl_extra)
{
	int ret = st25r3916_field_off(nfc);

	k_sleep(K_USEC(T_FIELD_OFF_US));
	if (ret == 0) {
		ret = st25r3916_field_on(nfc);
	}
	if ((ret == 0) && (opctl_extra != 0U)) {
		/* The same value field_on() writes, with the row's channel bits. */
		ret = st25r3916_reg_write(nfc, ST25R3916_REG_OPERATION_CONTROL,
					  ST25R3916_BIT_EN | ST25R3916_BIT_RX_EN |
						  ST25R3916_BIT_TX_EN | opctl_extra);
	}
	k_sleep(K_USEC(GT_A_US));
#if defined(CONFIG_NFC_STACK_ST25R3916_EMUL)
	model_field_reset();
#endif

	return ret;
}

/* The odd parity bit sent after byte @p b: 1 if @p b has an even number of 1s (DP 6.3.3.1). */
static uint8_t odd_parity(unsigned int b)
{
	unsigned int ones = 0;

	for (unsigned int i = 0; i < 8U; i++) {
		ones += (b >> i) & 1U;
	}

	return ((ones % 2U) == 0U) ? 1U : 0U;
}

static void sweep_col_add(struct sweep_count *c, const struct st25r3916_nfca_frame *f)
{
	uint8_t pos = (uint8_t)((f->collision_bytes << 3) | (f->collision_bits & 7U));

	for (size_t i = 0; i < SWEEP_COL_SLOTS; i++) {
		if ((c->col_n[i] != 0U) && (c->col_pos[i] == pos)) {
			c->col_n[i]++;
			return;
		}
		if (c->col_n[i] == 0U) {
			c->col_pos[i] = pos;
			c->col_n[i] = 1U;
			return;
		}
	}
	c->col_more++;
}

/*
 * One coldetail line after an SDD_REQ with a collision or damage: the four
 * interrupt status registers as read now (A:1Ah-1Dh, Tables 62-65; the chip
 * layer has read and so cleared them already, so these are bits set since,
 * and the interrupt word the layer read but no wait took is printed beside
 * them), FIFO status 2 and Collision display (A:1Fh-20h, Tables 67, 68), RSSI
 * display and Gain reduction state (A:2Dh-2Eh, Tables 93, 95).
 */
static void sweep_coldetail(const struct sweep_ctx *ctx, int n, int rc,
			    const struct st25r3916_nfca_frame *f)
{
	const struct st25r3916_data *data = nfc->data;
	uint8_t irq[4] = {0};
	uint8_t fc[2] = {0};
	uint8_t rg[2] = {0};
	int r1;
	int r2;
	int r3;

	BUILD_ASSERT(ST25R3916_REG_COLLISION_DISPLAY == ST25R3916_REG_FIFO_STATUS_2 + 1);
	BUILD_ASSERT(ST25R3916_REG_PASSIVE_TARGET_INTERRUPT == ST25R3916_REG_MAIN_INTERRUPT + 3);

	r1 = st25r3916_reg_read_burst(nfc, ST25R3916_REG_MAIN_INTERRUPT, irq, sizeof(irq));
	r2 = st25r3916_reg_read_burst(nfc, ST25R3916_REG_FIFO_STATUS_2, fc, sizeof(fc));
	r3 = st25r3916_reg_read_burst(nfc, ST25R3916_REG_RSSI_DISPLAY, rg, sizeof(rg));

	snprintf(coldetail_line, sizeof(coldetail_line),
		 "coldetail: row %u %s exchange %d: SDD_REQ rc %d %s, collision %d at %u.%u; irq "
		 "A:1Ah-1Dh now [%s], read by the layer and not taken 0x%08x; FIFO status 2 %02x "
		 "(fifo_lb %u, np_lb %u); collision display %02x (c_byte %u, c_bit %u, c_pb %u); "
		 "RSSI %02x (am %u, pm %u); gain reduction %02x (am %u, pm %u)%s",
		 (unsigned int)(ctx->idx + 1U), sweep_row_get(ctx->idx)->name, n + 1, rc,
		 rc_name(rc), (rc == 0) ? (int)f->collision : 0,
		 (rc == 0) ? f->collision_bytes : 0U, (rc == 0) ? f->collision_bits : 0U,
		 hex(irq, sizeof(irq)), (unsigned int)data->irq_collected, fc[0],
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_FIFO_LB, fc[0]),
		 (unsigned int)(fc[0] & ST25R3916_BIT_NP_LB), fc[1],
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_C_BYTE, fc[1]),
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_C_BIT, fc[1]),
		 (unsigned int)(fc[1] & ST25R3916_BIT_C_PB), rg[0],
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_RSSI_AM, rg[0]),
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_RSSI_PM, rg[0]), rg[1],
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_GS_AM, rg[1]),
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_GS_PM, rg[1]),
		 ((r1 | r2 | r3) != 0) ? "; bus error reading them" : "");
	LOG_INF("%s", coldetail_line);
}

/* One exchange: field reset, REQA, SDD_REQ CL1 if anything was on air, SEL_REQ CL1 if clean. */
static __noinline void sweep_exchange(struct sweep_count *c, const struct sweep_ctx *ctx, int n)
{
	static const uint8_t sdd_req[] = {SEL_CMD_CL1, SEL_PAR_SDD_NO_BITS};
	uint8_t sel_req[2U + SDD_RES_LEN];
	struct st25r3916_nfca_frame f;
	int ret;

	if (sweep_field_reset(ctx->opctl_extra) != 0) {
		c->errors++;
	}

	/* IDLE -> READY_A (Activity 6.2.1.4). SENS_RES is two bytes (DP 6.6.3). */
	frame_no_response_fc = ctx->nrt_fc;
	ret = frame(&f, ST25R3916_NFCA_TX_REQA, 0U, NULL, 0);
	if ((ret == 0) && (f.rx_len == 2U) && (f.rx_last_bits == 0U)) {
		c->reqa_ok++;
	} else if (ret == -ETIMEDOUT) {
		c->reqa_to++;
	} else {
		c->reqa_bad++;
	}
	if (!on_air(ret)) {
		return;
	}
	after_answer(ret);

	/* READY_A: answered, card stays in READY_A (Activity 6.3.1.1). */
	if (ctx->sdd_corr && (st25r3916_reg_write(nfc, ST25R3916_REG_CORRELATOR_CONFIGURATION_1,
						  ctx->corr_sdd) != 0)) {
		c->errors++;
	}
	ret = frame(&f, ST25R3916_NFCA_TX_DATA,
		    ctx->sdd_standard ? 0U : ST25R3916_NFCA_ANTICOLLISION, sdd_req,
		    sizeof(sdd_req));
	if (ctx->sdd_corr && (st25r3916_reg_write(nfc, ST25R3916_REG_CORRELATOR_CONFIGURATION_1,
						  ctx->corr_row) != 0)) {
		c->errors++;
	}
	if (sdd_res_complete(ret, &f)) {
		c->sdd_ok++;
	} else if ((ret == 0) && f.collision) {
		c->sdd_col++;
		sweep_col_add(c, &f);
	} else if (ret == -EBADMSG) {
		c->sdd_par++;
	} else if (ret == -ETIMEDOUT) {
		c->sdd_to++;
	} else {
		c->sdd_oth++;
	}
	if ((((ret == 0) && f.collision) || (ret == -EBADMSG)) &&
	    (c->coldetail < SWEEP_COLDETAIL_MAX)) {
		c->coldetail++;
		sweep_coldetail(ctx, n, ret, &f);
	}
	after_answer(ret);
	if (!sdd_res_complete(ret, &f)) {
		return;
	}

	/*
	 * READY_A -> ACTIVE_A, or READY_A' with the cascade bit (Activity
	 * 6.3.1.2-3). SEL_RES comes back raw with its CRC_A, checked here with
	 * both forms of the preset, as in step 8, so that a CRC error is told
	 * apart from damage the chip reports itself.
	 */
	sel_req[0] = SEL_CMD_CL1;
	sel_req[1] = SEL_PAR_SEL_REQ;
	memcpy(&sel_req[2], f.rx, SDD_RES_LEN);
	frame_no_response_fc = ctx->nrt_sel_fc;
	ret = frame(&f, ST25R3916_NFCA_TX_DATA, ST25R3916_NFCA_TX_CRC, sel_req, sizeof(sel_req));
	/* The chip sends CRC_A2, the high byte, last (DP Req 6.4.1.3). */
	c->sel_last_bit = odd_parity(crc_a(CRC_A_PRESET, sel_req, sizeof(sel_req)) >> 8);
	if ((ret == 0) && (f.rx_len == SEL_RES_LEN + CRC_A_LEN) && (f.rx_last_bits == 0U)) {
		uint16_t got = (uint16_t)f.rx[1] | ((uint16_t)f.rx[2] << 8); /* CRC_A1 first */

		if (got == crc_a(CRC_A_PRESET, f.rx, SEL_RES_LEN)) {
			c->sel_ok++;
		} else if (got == crc_a(CRC_A_PRESET_REVERSED, f.rx, SEL_RES_LEN)) {
			/* The routine takes the preset bit-reversed: so does the SEL_REQ's CRC_A.
			 */
			c->sel_ok++;
			c->sel_last_bit = odd_parity(
				crc_a(CRC_A_PRESET_REVERSED, sel_req, sizeof(sel_req)) >> 8);
		} else {
			c->sel_crc++;
		}
	} else {
		c->sel_oth++;
	}
	after_answer(ret);
}

/* Append to sweep_text at @p pos; returns the new position, kept inside the buffer. */
static size_t sweep_text_add(size_t pos, const char *s)
{
	pos += snprintf(&sweep_text[pos], sizeof(sweep_text) - MIN(pos, sizeof(sweep_text)), "%s",
			s);

	return MIN(pos, sizeof(sweep_text) - 1U);
}

/* The setting of a row as text: each field with the value it got, and the row's timings. */
static void sweep_describe(const struct sweep_row *row, const uint8_t *val,
			   const struct sweep_ctx *ctx)
{
	char part[160];
	size_t pos = 0;

	sweep_text[0] = '\0';
	for (size_t k = 0; (k < SWEEP_OPS_MAX) && (row->op[k].field != NULL); k++) {
		const struct sweep_op *op = &row->op[k];
		unsigned int width = POPCOUNT(op->mask);
		uint8_t v = ctx->opctl_extra;

		for (size_t i = 0; i < ARRAY_SIZE(sweep_regs); i++) {
			if (sweep_regs[i].reg == op->reg) {
				v = val[i];
			}
		}
		snprintf(part, sizeof(part),
			 (width > 3U) ? "%s%s%02Xh %s=%Xh (%s)" : "%s%s%02Xh %s=%u (%s)",
			 (k == 0) ? "" : ", ", sweep_space(op->reg), op->reg & 0xFFU, op->field,
			 (unsigned int)((v & op->mask) / LSB_GET(op->mask)), op->table);
		pos = sweep_text_add(pos, part);
	}
	if (row->mask_rx_fc != 0U) {
		snprintf(part, sizeof(part), "%smask_rx_fc=%u: A:0Fh mrt=%02Xh (T48)",
			 (pos == 0U) ? "" : ", ", row->mask_rx_fc, row->mask_rx_fc / MRT_STEP_FC);
		pos = sweep_text_add(pos, part);
	}
	if (row->no_response_fc != 0U) {
		snprintf(part, sizeof(part),
			 "%sno_response_fc REQA,SDD=%u SEL=%u, timer loaded with %u and %u "
			 "(+%u by the chip layer, rounded to 64, T49-51)",
			 (pos == 0U) ? "" : ", ", ctx->nrt_fc, ctx->nrt_sel_fc,
			 (unsigned int)NRT_LOAD_FC(ctx->nrt_fc),
			 (unsigned int)NRT_LOAD_FC(ctx->nrt_sel_fc),
			 ST25R3916_NFCA_RX_START_DETECT_FC);
		pos = sweep_text_add(pos, part);
	}
	if (row->sdd_corr) {
		snprintf(part, sizeof(part),
			 "%sSDD_REQ only: B:0Ch=%02x corr_s6=0 corr_s<1:0>=%u (T46)",
			 (pos == 0U) ? "" : ", ", ctx->corr_sdd, row->sdd_corr_s10);
		pos = sweep_text_add(pos, part);
	}
	if (row->sdd_standard) {
		pos = sweep_text_add(pos, (pos == 0U) ? "" : ", ");
		pos = sweep_text_add(pos, "SDD_REQ as a standard frame (no antcl, T27 / B T28)");
	}
	if (pos == 0U) {
		(void)sweep_text_add(pos, "none: as st25r3916_nfca_setup() leaves it");
	}
}

/* The collision positions of a row: byte.bit x count, as the chip reported them. */
static const char *sweep_cols(const struct sweep_count *c)
{
	static char out[40];
	size_t pos = 0;

	out[0] = '\0';
	for (size_t i = 0; (i < SWEEP_COL_SLOTS) && (c->col_n[i] != 0U); i++) {
		pos += snprintf(&out[pos], sizeof(out) - MIN(pos, sizeof(out)), "%s%u.%ux%u",
				(i == 0) ? "" : " ", c->col_pos[i] >> 3, c->col_pos[i] & 7U,
				c->col_n[i]);
		pos = MIN(pos, sizeof(out) - 1U);
	}
	if (c->col_more != 0U) {
		snprintf(&out[pos], sizeof(out) - pos, " +%u", c->col_more);
	} else if (pos == 0U) {
		snprintf(out, sizeof(out), "-");
	}

	return out;
}

/*
 * The column layout of the table, shared by the header lines and the rows. In
 * order: row, name; mask receive time in carrier periods and in steps of
 * 64/fc (the mrt written to A:0Fh); the no-response wait of REQA and SDD_REQ
 * handed to the chip layer; REQA clean, timeout, bad; SDD_REQ clean,
 * collision, parity or framing, timeout, other; SEL_REQ clean, CRC error,
 * other; last bit on air of REQA, SDD_REQ and SEL_REQ; RSSI display raw, AM,
 * PM; Gain reduction state raw, AM, PM; Auxiliary display raw, channel,
 * rx_on; collision positions; setting.
 */
#define SWEEP_HDR_FMT                                                                              \
	SWEEP_PREFIX " %3s %-8s %4s %3s %4s | %5s %5s %5s | %5s %6s %6s %5s %6s | %5s %6s %6s | "  \
		     "%5s %5s %5s | %4s %2s %2s | %3s %2s %2s | %3s %2s %2s | %-23s | %s"
#define SWEEP_ROW_FMT                                                                              \
	SWEEP_PREFIX " %3u %-8s %4u %3u %4u | %5u %5u %5u | %5u %6u %6u %5u %6u | %5u %6u %6u | "  \
		     "%5u %5u %5s |   %02x %2u %2u |  %02x %2u %2u |  %02x %2s %2u | %-23s | %s%s"

/* The column header line, with the name of the block it starts. */
static void sweep_header(const char *block)
{
	LOG_INF(SWEEP_PREFIX " %s", block);
	snprintf(sweep_line, sizeof(sweep_line), SWEEP_HDR_FMT, "row", "name", "mask", "mrt", "nrt",
		 "REQok", "REQto", "REQbd", "SDDok", "SDDcol", "SDDpar", "SDDto", "SDDoth", "SELok",
		 "SELcrc", "SELoth", "REQlb", "SDDlb", "SELlb", "rssi", "am", "pm", "grs", "am",
		 "pm", "aux", "ch", "rx", "collisions byte.bit x n", "setting");
	LOG_INF("%s", sweep_line);
}

/* Mask receive time of row @p idx, in carrier periods. */
static uint32_t sweep_row_mask(size_t idx)
{
	const struct sweep_row *row = sweep_row_get(idx);

	return (row->mask_rx_fc != 0U) ? row->mask_rx_fc : MASK_RX_FC;
}

/* No-response wait of the REQA and SDD_REQ of row @p idx, in carrier periods. */
static uint32_t sweep_row_nrt(size_t idx)
{
	const struct sweep_row *row = sweep_row_get(idx);

	return (row->no_response_fc != 0U) ? row->no_response_fc : NO_RESPONSE_FC;
}

static void sweep_row_log(size_t idx, const struct sweep_count *c)
{
	uint32_t mask = sweep_row_mask(idx);
	char err[24] = "";

	if ((c->errors != 0U) || (c->read_ret != 0)) {
		snprintf(err, sizeof(err), "; bus errors %u",
			 c->errors + ((c->read_ret != 0) ? 1U : 0U));
	}
	snprintf(sweep_line, sizeof(sweep_line), SWEEP_ROW_FMT, (unsigned int)(idx + 1U),
		 sweep_row_get(idx)->name, mask, mask / MRT_STEP_FC, sweep_row_nrt(idx), c->reqa_ok,
		 c->reqa_to, c->reqa_bad, c->sdd_ok, c->sdd_col, c->sdd_par, c->sdd_to, c->sdd_oth,
		 c->sel_ok, c->sel_crc, c->sel_oth, (SENS_REQ_CODE >> (SENS_REQ_BITS - 1U)) & 1U,
		 odd_parity(SEL_PAR_SDD_NO_BITS),
		 (c->sel_last_bit == SWEEP_NO_BIT) ? "-" : ((c->sel_last_bit != 0U) ? "1" : "0"),
		 c->rssi, (unsigned int)FIELD_GET(ST25R3916_FIELD_RSSI_AM, c->rssi),
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_RSSI_PM, c->rssi), c->grs,
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_GS_AM, c->grs),
		 (unsigned int)FIELD_GET(ST25R3916_FIELD_GS_PM, c->grs), c->aux,
		 ((c->aux & ST25R3916_BIT_A_CHA) != 0U) ? "PM" : "AM",
		 ((c->aux & ST25R3916_BIT_RX_ON) != 0U) ? 1U : 0U, sweep_cols(c), sweep_text, err);
	LOG_INF("%s", sweep_line);
}

/* Rows whose log lines had not all gone out within SWEEP_DRAIN_MAX_MS. */
static unsigned int sweep_drain_late;

/*
 * Wait, bounded, until the deferred log has no message left to process. The
 * log thread is woken first: below its trigger threshold it would otherwise
 * sleep for up to CONFIG_LOG_PROCESS_THREAD_SLEEP_MS (log_ctrl.h).
 */
static void sweep_log_drain(void)
{
	log_thread_trigger();
	for (int t = 0; log_data_pending(); t += SWEEP_DRAIN_STEP_MS) {
		if (t >= SWEEP_DRAIN_MAX_MS) {
			sweep_drain_late++;
			return;
		}
		k_msleep(SWEEP_DRAIN_STEP_MS);
	}
}

/* Run one row from the values read before the step, @p saved. */
static __noinline void sweep_row_run(size_t idx, const uint8_t *saved)
{
	const struct sweep_row *row = sweep_row_get(idx);
	struct sweep_count *c = &sweep_counts[idx];
	uint8_t val[ARRAY_SIZE(sweep_regs)];
	struct sweep_ctx ctx = {.idx = idx};
	uint8_t disp[2] = {0};
	int ret;

	memset(c, 0, sizeof(*c));
	c->sel_last_bit = SWEEP_NO_BIT;

	if (!sweep_row_runs(row)) {
		c->skipped = true;
		LOG_INF(SWEEP_PREFIX " %3u %-8s skipped: not for the %s", (unsigned int)(idx + 1U),
			row->name,
			sweep_is_b() ? "ST25R3916B"
				     : "ST25R3916 (a B-only register, bit "
				       "or step)");
		return;
	}

	memcpy(val, saved, sizeof(val));
	for (size_t k = 0; (k < SWEEP_OPS_MAX) && (row->op[k].field != NULL); k++) {
		const struct sweep_op *op = &row->op[k];

		if (op->reg == ST25R3916_REG_OPERATION_CONTROL) {
			ctx.opctl_extra = sweep_op_apply(ctx.opctl_extra, op);
		}
		for (size_t i = 0; i < ARRAY_SIZE(sweep_regs); i++) {
			if (sweep_regs[i].reg == op->reg) {
				val[i] = sweep_op_apply(val[i], op);
			}
		}
	}

	ctx.nrt_fc = sweep_row_nrt(idx);
	ctx.nrt_sel_fc = (row->no_response_fc != 0U) ? (row->no_response_fc + NRT_ROW_SEL_FC)
						     : NO_RESPONSE_FC;
	ctx.sdd_standard = row->sdd_standard;
	for (size_t i = 0; i < ARRAY_SIZE(sweep_regs); i++) {
		if (sweep_regs[i].reg == ST25R3916_REG_CORRELATOR_CONFIGURATION_1) {
			ctx.corr_row = val[i];
		}
	}
	if (row->sdd_corr) {
		ctx.sdd_corr = true;
		ctx.corr_sdd = (ctx.corr_row & (uint8_t) ~(CORR1_S6 | CORR1_S_1_0)) |
			       FIELD_PREP(CORR1_S_1_0, row->sdd_corr_s10);
	}

	/* The row's registers go in with the field off; each exchange switches it on. */
	if (st25r3916_field_off(nfc) != 0) {
		c->errors++;
	}
	for (size_t i = 0; i < ARRAY_SIZE(sweep_regs); i++) {
		if (sweep_regs[i].written && sweep_reg_here(i) &&
		    (st25r3916_reg_write(nfc, sweep_regs[i].reg, val[i]) != 0)) {
			c->errors++;
		}
	}
	frame_mask_rx_fc = sweep_row_mask(idx);

	for (int n = 0; n < SWEEP_EXCHANGES; n++) {
		sweep_exchange(c, &ctx, n);
	}
	frame_no_response_fc = NO_RESPONSE_FC;

	/* RSSI display, then Gain reduction state (DS12484 Table 17; DS13541 Table 18). */
	BUILD_ASSERT(ST25R3916_REG_GAIN_REDUCTION_STATE == ST25R3916_REG_RSSI_DISPLAY + 1);
	ret = st25r3916_reg_read_burst(nfc, ST25R3916_REG_RSSI_DISPLAY, disp, sizeof(disp));
	if (ret == 0) {
		ret = st25r3916_reg_read(nfc, ST25R3916_REG_AUXILIARY_DISPLAY, &c->aux);
	}
	c->rssi = disp[0];
	c->grs = disp[1];
	c->read_ret = ret;

	sweep_describe(row, val, &ctx);
	sweep_row_log(idx, c);
	sweep_log_drain();
}

/* Clean answers of one command in row @p idx of the mask scan, and how often it was sent. */
static unsigned int sweep_scan_ok(size_t idx, unsigned int cmd, unsigned int *sent)
{
	const struct sweep_count *c = &sweep_counts[idx];

	if (cmd == 0U) {
		*sent = c->reqa_ok + c->reqa_to + c->reqa_bad;
		return c->reqa_ok;
	}
	if (cmd == 1U) {
		*sent = c->sdd_ok + c->sdd_col + c->sdd_par + c->sdd_to + c->sdd_oth;
		return c->sdd_ok;
	}
	*sent = c->sel_ok + c->sel_crc + c->sel_oth;

	return c->sel_ok;
}

/* "<fc>/fc (mrt <n>)", or "-" for no such row. */
static const char *sweep_mask_text(char *buf, size_t len, uint32_t mask)
{
	if (mask == 0U) {
		snprintf(buf, len, "-");
	} else {
		snprintf(buf, len, "%u/fc (mrt %u)", mask, mask / MRT_STEP_FC);
	}

	return buf;
}

/*
 * After the mask scan, per command: the largest mask with every answer
 * clean, and the smallest at which the command was sent and no answer was
 * clean. A command not sent in a row (no answer to the one before) does not
 * count there.
 */
static __noinline void sweep_scan_summary(void)
{
	static const char *const cmd_name[] = {"REQA", "SDD_REQ", "SEL_REQ"};
	char a[32];
	char b[32];
	size_t pos = 0;

	sweep_text[0] = '\0';
	for (unsigned int cmd = 0; cmd < ARRAY_SIZE(cmd_name); cmd++) {
		uint32_t all = 0;
		uint32_t none = 0;

		for (size_t i = SWEEP_SETTINGS_ROWS; i < SWEEP_ALL_ROWS; i++) {
			uint32_t mask = sweep_row_mask(i);
			unsigned int sent;
			unsigned int ok = sweep_scan_ok(i, cmd, &sent);

			if ((ok == SWEEP_EXCHANGES) && (mask > all)) {
				all = mask;
			}
			if ((sent != 0U) && (ok == 0U) && ((none == 0U) || (mask < none))) {
				none = mask;
			}
		}
		pos += snprintf(&sweep_text[pos], sizeof(sweep_text) - MIN(pos, sizeof(sweep_text)),
				"%s%s: largest %s, smallest %s", (cmd == 0U) ? "" : "; ",
				cmd_name[cmd], sweep_mask_text(a, sizeof(a), all),
				sweep_mask_text(b, sizeof(b), none));
		pos = MIN(pos, sizeof(sweep_text) - 1U);
	}

	LOG_INF(SWEEP_PREFIX " mask scan, per command the largest mask with %d of %d clean and the "
			     "smallest where it was sent and none was clean (-: no such row): %s",
		SWEEP_EXCHANGES, SWEEP_EXCHANGES, sweep_text);
}

/* Put back what the step changed, read it back, and say so. */
static __noinline void sweep_restore(const uint8_t *saved, uint8_t opctl)
{
	bool match = true;
	size_t pos = 0;

	frame_mask_rx_fc = MASK_RX_FC;
	frame_no_response_fc = NO_RESPONSE_FC;
	sweep_text[0] = '\0';
	for (size_t i = 0; i <= ARRAY_SIZE(sweep_regs); i++) {
		bool last = (i == ARRAY_SIZE(sweep_regs));
		uint16_t reg = last ? ST25R3916_REG_OPERATION_CONTROL : sweep_regs[i].reg;
		uint8_t want = last ? opctl : saved[i];
		uint8_t got = 0;
		int ret;

		if (!last && (!sweep_regs[i].written || !sweep_reg_here(i))) {
			continue;
		}
		ret = st25r3916_reg_write(nfc, reg, want);
		if (ret == 0) {
			ret = st25r3916_reg_read(nfc, reg, &got);
		}
		if ((ret != 0) || (got != want)) {
			match = false;
		}
		pos += snprintf(&sweep_text[pos], sizeof(sweep_text) - MIN(pos, sizeof(sweep_text)),
				" %s%02Xh=%02x%s", sweep_space(reg), reg & 0xFFU, got,
				((ret != 0) || (got != want)) ? "(!)" : "");
		pos = MIN(pos, sizeof(sweep_text) - 1U);
	}

	LOG_INF(SWEEP_PREFIX " restored, read back:%s; mask_rx_fc %u and no_response_fc %u again: "
			     "%s",
		sweep_text, MASK_RX_FC, NO_RESPONSE_FC,
		match ? "all as before the step" : "MISMATCH, (!) marks it");
}

/* Rows of the table that run on this chip. */
static size_t sweep_rows_here(size_t from, size_t to)
{
	size_t n = 0;

	for (size_t i = from; i < to; i++) {
		if (sweep_row_runs(sweep_row_get(i))) {
			n++;
		}
	}

	return n;
}

static __noinline void step9b_sweep(void)
{
	bool is_b = sweep_is_b();
	static uint8_t saved[ARRAY_SIZE(sweep_regs)];
	int64_t start = k_uptime_get();
	uint8_t opctl = 0;
	unsigned int clean = 0;
	size_t pos = 0;
	int ret;

	LOG_INF(SWEEP_PREFIX
		" step 9b: receiver settings, %zu settings rows (%zu on this chip) and %zu mask "
		"scan rows of %d exchanges each, on the %s (%s Rev %s); options: VDD_AM 2.2 uF "
		"rows %c, VDD_AM 10-50 nF (AWS) rows %c, antenna tuning rows %c; one exchange: "
		"field off %u us, on, GT_A %u us, REQA; if on air SDD_REQ CL1 [93 20] "
		"(anticollision); if a clean SDD_RES with good BCC SEL_REQ CL1, SEL_RES raw with "
		"CRC_A checked by the app (either preset form, as step 8)",
		SWEEP_SETTINGS_ROWS, sweep_rows_here(0, SWEEP_SETTINGS_ROWS),
		ARRAY_SIZE(sweep_scan), SWEEP_EXCHANGES, is_b ? "ST25R3916B" : "ST25R3916",
		is_b ? "DS13541" : "DS12484", is_b ? "11" : "8",
		IS_ENABLED(CONFIG_ST25R3916_CHECK_VDD_AM_2U2) ? 'y' : 'n',
		IS_ENABLED(CONFIG_ST25R3916_CHECK_VDD_AM_SMALL) ? 'y' : 'n',
		IS_ENABLED(CONFIG_ST25R3916_CHECK_AAT) ? 'y' : 'n', T_FIELD_OFF_US, GT_A_US);

	for (size_t i = 0; i < ARRAY_SIZE(sweep_regs); i++) {
		uint8_t reset = is_b ? sweep_regs[i].reset_3916b : sweep_regs[i].reset_3916;

		if (!sweep_reg_here(i)) {
			LOG_INF(SWEEP_PREFIX "   before: %s%02Xh %-29s: not on the ST25R3916, not "
					     "touched",
				sweep_space(sweep_regs[i].reg), sweep_regs[i].reg & 0xFFU,
				sweep_regs[i].name);
			continue;
		}
		ret = st25r3916_reg_read(nfc, sweep_regs[i].reg, &saved[i]);
		LOG_INF(SWEEP_PREFIX
			"   before: %s%02Xh %-29s = %02x (rc %d), reset %02x (%s %s): %s",
			sweep_space(sweep_regs[i].reg), sweep_regs[i].reg & 0xFFU,
			sweep_regs[i].name, saved[i], ret, reset, is_b ? "DS13541" : "DS12484",
			sweep_regs[i].table,
			(saved[i] == reset) ? "reset value" : "NOT the reset value");
	}
	ret = st25r3916_reg_read(nfc, ST25R3916_REG_OPERATION_CONTROL, &opctl);
	LOG_INF(SWEEP_PREFIX
		"   before: A:02h %-29s = %02x (rc %d); mask_rx_fc %u (A:0Fh mrt=%02Xh, "
		"written by every frame); no_response_fc %u, +%u by the chip layer",
		"Operation control", opctl, ret, MASK_RX_FC, MASK_RX_FC / MRT_STEP_FC,
		NO_RESPONSE_FC, ST25R3916_NFCA_RX_START_DETECT_FC);
	LOG_INF(SWEEP_PREFIX
		"   columns: REQ ok = SENS_RES of 2 bytes, to = no answer, bd = any "
		"other result; SDD ok = 5 bytes, BCC good, no collision; col = collision reported; "
		"par = -EBADMSG (parity, framing, a collision first in a parity bit, an answer "
		"without an end, or in row sddstd a collision); oth = anything else");
	LOG_INF(SWEEP_PREFIX
		"   columns: SEL ok = SEL_RES + CRC_A matching; crc = 3 bytes, CRC_A "
		"wrong; oth = anything else; collisions = the chip's c_byte.c_bit (A:20h, T68) x "
		"count, raw");
	LOG_INF(SWEEP_PREFIX
		"   columns: mask = mask receive time of the row's frames in carrier periods, mrt "
		"= the same in steps of 64/fc as written to A:0Fh (T48), counted by the chip from "
		"the end of its EoF; nrt = no-response wait of REQA and SDD_REQ handed to the chip "
		"layer (SEL_REQ %u more in the rows that set one), which loads the timer with %u "
		"more; REQlb, SDDlb, SELlb = last bit on air of REQA, SDD_REQ and SEL_REQ "
		"(SEL_REQ: the parity bit of its CRC_A2, - before a clean SDD_RES)",
		NRT_ROW_SEL_FC, ST25R3916_NFCA_RX_START_DETECT_FC);
	LOG_INF(SWEEP_PREFIX
		"   readings after the row's last frame: rssi = A:2Dh (T93), am = "
		"bits 7:4, pm = bits 3:0, peak level of the last reception, 2.8 dB a step, Dh the "
		"top (T94); grs = A:2Eh (T95), gain reduction used in that reception, am = bits "
		"7:4, pm = bits 3:0, coded as rg2 in A:0Eh (T43)");
	LOG_INF(SWEEP_PREFIX "   readings: aux = A:31h (T98), ch = a_cha (bit 7), the channel of "
			     "the last reception; rx = rx_on (bit 3), the receive decoder on");
	sweep_header("settings rows: one thing at a time from the base row, then combinations");

	sweep_row_run(0, saved);
	if ((sweep_counts[0].reqa_ok + sweep_counts[0].reqa_bad) == 0U) {
		LOG_INF(SWEEP_PREFIX
			" nothing on air after any REQA of the base row: the other %zu "
			"rows are skipped",
			SWEEP_ALL_ROWS - 1U);
		sweep_restore(saved, opctl);
		return;
	}

	for (size_t i = 1; i < SWEEP_SETTINGS_ROWS; i++) {
		sweep_row_run(i, saved);
	}

	sweep_text[0] = '\0';
	for (size_t i = 0; i < SWEEP_SETTINGS_ROWS; i++) {
		const struct sweep_count *c = &sweep_counts[i];

		if (!c->skipped && (c->reqa_ok == SWEEP_EXCHANGES) &&
		    (c->sdd_ok == SWEEP_EXCHANGES) && (c->sel_ok == SWEEP_EXCHANGES) &&
		    (c->sdd_col == 0U) && (c->errors == 0U)) {
			pos += snprintf(&sweep_text[pos],
					sizeof(sweep_text) - MIN(pos, sizeof(sweep_text)), " %02u",
					(unsigned int)(i + 1U));
			pos = MIN(pos, sizeof(sweep_text) - 1U);
			clean++;
		}
	}
	LOG_INF(SWEEP_PREFIX " settings rows with no collision reported and REQA, SDD_REQ and "
			     "SEL_REQ clean in %d of %d exchanges: %u rows:%s",
		SWEEP_EXCHANGES, SWEEP_EXCHANGES, clean, (clean == 0U) ? " none" : sweep_text);

	sweep_header("mask scan: the base row's registers, the mask receive time from 256/fc to "
		     "1280/fc");
	for (size_t i = SWEEP_SETTINGS_ROWS; i < SWEEP_ALL_ROWS; i++) {
		sweep_row_run(i, saved);
	}
	sweep_scan_summary();

	sweep_restore(saved, opctl);
	LOG_INF(SWEEP_PREFIX " step 9b took %u ms; rows whose log had not gone out after %d ms: %u",
		(unsigned int)(k_uptime_get() - start), SWEEP_DRAIN_MAX_MS, sweep_drain_late);
}

/* On native_sim: whether the app did anything the emulated chip counts as wrong. */
static void log_emul(void)
{
#if defined(CONFIG_NFC_STACK_ST25R3916_EMUL)
	const struct emul *emul = EMUL_DT_GET(CHECK_NODE);
	uint32_t violations = st25r3916_emul_violations(emul);

	LOG_INF("  emulator: %u violation(s)%s%s", violations, (violations != 0U) ? ", last: " : "",
		(violations != 0U) ? st25r3916_emul_violation_reason(emul) : "");
#endif
}

static __noinline void step10_end(bool ready, bool resumed, enum pm_way way)
{
	int ret;

	LOG_INF("step 10: field off and suspend");
	if (!ready) {
		LOG_INF("  device not ready: the driver did not set the chip up, nothing sent");
		return;
	}

	if (resumed) {
		ret = st25r3916_field_off(nfc);
		LOG_INF("  st25r3916_field_off: rc %d %s", ret, rc_name(ret));
		dump_reg("Operation control", ST25R3916_REG_OPERATION_CONTROL);
	} else {
		/* field_off() writes en, which would take a suspended chip to Ready mode. */
		LOG_INF("  resume failed in step 2: field not touched, the chip is in Power-down");
	}

	if ((way == PM_WAY_RUNTIME) && !resumed) {
		/* A failed get holds no reference, so there is none to put. */
		LOG_INF("  runtime PM get failed in step 2: no reference to put");
	} else {
		ret = pm_suspend(way);
		LOG_INF("  suspend: rc %d %s", ret, rc_name(ret));
	}
	log_pm_state("  after suspend");
	dump_reg("Operation control (0 = Power-down)", ST25R3916_REG_OPERATION_CONTROL);
	dump_reg("Auxiliary display", ST25R3916_REG_AUXILIARY_DISPLAY);
	dump_masks();
	log_emul();
}

/* How much of main's stack the run left untouched. */
static void log_stack(void)
{
	size_t unused = 0;
	int ret = k_thread_stack_space_get(k_current_get(), &unused);

	LOG_INF("main stack: %u bytes, %zu never used (rc %d %s)%s", CONFIG_MAIN_STACK_SIZE, unused,
		ret, rc_name(ret),
		IS_ENABLED(CONFIG_ARCH_POSIX) ? "; not meaningful here: native_sim runs main on a "
						"host thread stack"
					      : "");
}

static __noinline void steps6to9(void)
{
	static struct sdd_result res;
	uint8_t cl1[SDD_RES_LEN];
	bool have_cl1;

	if (step6_reqa() == 0U) {
		LOG_INF("step 7: SKIPPED: nothing on air after any REQA in step 6");
		LOG_INF("step 7b: SKIPPED: needs a collision in step 7");
		LOG_INF("step 8: SKIPPED: needs a complete NFCID1 CL1 from step 7 or 7b");
		step9_crc_error();
		return;
	}

	memset(&res, 0, sizeof(res));
	step7_sdd(&res);
	have_cl1 = res.found;
	if (have_cl1) {
		memcpy(cl1, res.cl1, SDD_RES_LEN);
	}

	if (res.collided) {
		uint8_t resolved[SDD_RES_LEN];

		if (step7b_resolve(&res, resolved) && !have_cl1) {
			memcpy(cl1, resolved, SDD_RES_LEN);
			have_cl1 = true;
		}
	} else {
		LOG_INF("step 7b: SKIPPED: no collision in step 7");
	}

	if (have_cl1) {
		step8_sel(cl1);
	} else {
		LOG_INF("step 8: SKIPPED: no complete NFCID1 CL1 with a matching BCC from step 7 "
			"or 7b");
	}

	step9_crc_error();
}

int main(void)
{
	enum pm_way way = pm_way();
	bool ready;
	bool resumed = false;

	log_build();

	ready = step1_identity();
	if (!ready) {
		LOG_INF("steps 2 to 9b: SKIPPED: device not ready");
	} else {
		resumed = step2_resume(way);
	}

	if (ready && !resumed) {
		LOG_INF("steps 3 to 9b: SKIPPED: the resume failed, the chip is not in Ready mode");
	} else if (ready) {
		step3_setup();
		step4_stop_all();
		step5_field_on();
		steps6to9();
		step9b_sweep();
	}

	step10_end(ready, resumed, way);
	log_stack();

	LOG_INF("st25r3916_check: complete");

	return 0;
}
