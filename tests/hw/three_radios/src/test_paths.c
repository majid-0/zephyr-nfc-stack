/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 6.6 to 6.8 (Table 20: SEL_RES of
 *          a Type 2 and of a Type 4A tag), 7.6 (NFC-B), 8.6 (NFC-F), 14.6 (RATS, ATS), 16.2
 * (ISO-DEP blocks), 12.6.1.2 (retry after a timeout); NFC Forum Type 2 Tag Operation 1.1
 *          (2011-05-31) section 6.1 (READ, command 30h); ISO/IEC 14443-3:2018 annex B
 *          (CRC_A) and clause 6.2.4 (odd parity); ISO/IEC 7816-4 section 5.4 (status word
 *          9000h)
 */

/*
 * Hands-free paths of the three radios on the nRF54LM20 DK that the first suite
 * (test_poll.c, test_ce.c) does not run, and the helpers that test_select.c and
 * test_recover.c share.
 *
 * Every card-emulation kind against every poller that can read it: an APDU card, a frame
 * card, a raw NFC-A card; the raw exchange, the presence check and a stop in the middle of
 * an exchange; a restart of discovery on the PN7160 between two NFC-A cards; the two leftover
 * rows (the PN7160 polling NFC-F, the PN7160 presenting a Type 4 tag over NFC-B).
 *
 * The cases of a poller that is the ST25R3916 skip in the image without the digital backend, and
 * the cases where the ST25R3916 presents skip in the image with it (a node with the digital
 * backend never emulates, core/stack.c).
 *
 * The console shows a TIMING line for every find and every emulation case, and a NOTE line for
 * what a leftover row saw on each side. Each ZTEST's own PASS or FAIL line is the row's result.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>
#include <zephyr/ztest.h>

#include <nfc_stack/ce.h>
#include <nfc_stack/rf.h>
#include <nfc_stack/rw.h>
#include <nfc_stack/stack.h>

/* The stacks and the helpers of test_poll.c. */
extern struct nfcs_stack hw_st_stack;
extern struct nfcs_stack hw_nci_stack;
extern struct nfcs_stack hw_nfct_stack;
extern const uint8_t hw_msg_old[9];
extern const uint8_t hw_msg_new[10];

void hw_t2t_image(uint8_t mem[64], const struct nfcs_listen_a *id);
void hw_t4t_message(uint8_t *msg, size_t cap, size_t *len);
const struct nfcs_target *hw_wait_found(struct nfcs_stack *reader, struct nfcs_event *evt);

/* One pump thread per card presented, so that two cards can be presented at once. */
#define EMU_SLOTS    2
#define EMU_STACK    4096
#define EMU_PRIO     K_PRIO_COOP(1)
#define EMU_END      K_SECONDS(5)
#define LAT_SAMPLES  32
#define STOPPER_SIZE 1536

struct hw_emu {
	struct k_thread thread;
	struct nfcs_stack *stack;
	const struct nfcs_ce_profile *profile;
	struct nfcs_ce_latency lat;
	uint32_t samples[LAT_SAMPLES];
	struct k_sem started;
	int start_ret;
	/* The pump's last nfcs_process() result, the one that ended it. */
	int end_ret;
	atomic_t activated;
	atomic_t written;
	size_t stack_unused;
	bool running;
};

static struct hw_emu emu[EMU_SLOTS];
static K_THREAD_STACK_ARRAY_DEFINE(emu_stacks, EMU_SLOTS, EMU_STACK);

static void emu_entry(void *p1, void *p2, void *p3)
{
	struct hw_emu *e = p1;
	const struct nfcs_discovery_cfg cfg = {.listen = e->profile};
	struct nfcs_event evt;
	int ret;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	e->start_ret = nfcs_start(e->stack, &cfg);
	k_sem_give(&e->started);
	while (e->start_ret == 0) {
		ret = nfcs_process(e->stack, &evt, K_FOREVER);
		if (ret == 0) {
			if (evt.type == NFCS_EVT_CE_ACTIVATED) {
				(void)atomic_inc(&e->activated);
			} else if (evt.type == NFCS_EVT_CE_NDEF_WRITTEN) {
				(void)atomic_inc(&e->written);
			}
		} else if (ret != -EAGAIN) {
			e->end_ret = ret;
			break;
		}
	}
}

int hw_emu_start(unsigned int slot, struct nfcs_stack *stack, const struct nfcs_ce_profile *profile)
{
	struct hw_emu *e = &emu[slot];

	zassert_true(slot < EMU_SLOTS);
	zassert_false(e->running, "slot %u is running", slot);
	memset(&e->lat, 0, sizeof(e->lat));
	e->lat.samples = e->samples;
	e->lat.samples_cap = LAT_SAMPLES;
	e->stack = stack;
	e->profile = profile;
	e->start_ret = -EINVAL;
	e->end_ret = 0;
	atomic_set(&e->activated, 0);
	atomic_set(&e->written, 0);
	e->stack_unused = 0U;
	k_sem_init(&e->started, 0, 1);
	zassert_ok(nfcs_ce_latency_attach(stack, &e->lat));
	(void)k_thread_create(&e->thread, emu_stacks[slot], K_THREAD_STACK_SIZEOF(emu_stacks[slot]),
			      emu_entry, e, NULL, NULL, EMU_PRIO, 0, K_NO_WAIT);
	e->running = true;
	zassert_ok(k_sem_take(&e->started, K_SECONDS(10)), "the card did not start");
	if (e->start_ret != 0) {
		struct nfcs_fault fault = {0};

		(void)nfcs_last_fault(stack, &fault);
		printk("NOTE card start %d: fault layer %d cause %d detail 0x%x\n", e->start_ret,
		       (int)fault.layer, fault.cause, (unsigned int)fault.detail);
	}
	return e->start_ret;
}

/*
 * Stops the card of slot and joins its pump. Returns nfcs_stop()'s result; when that is 0 and
 * the stack recorded a fault since its start (stack.h: the record of a run stays after the
 * stop), or the pump ended on anything but what a stop gives it (-ECANCELED inside the stack,
 * -EBUSY at its next call, stack.h nfcs_stop()), -EIO and a NOTE line: no case passes over a
 * fault of the stop.
 */
int hw_emu_stop(unsigned int slot)
{
	struct hw_emu *e = &emu[slot];
	struct nfcs_fault fault = {0};
	int ret = 0;

	if (!e->running) {
		return 0;
	}
	if (e->start_ret == 0) {
		ret = nfcs_stop(e->stack);
	}
	zassert_ok(k_thread_join(&e->thread, EMU_END), "the pump of slot %u did not end", slot);
	e->running = false;
	(void)k_thread_stack_space_get(&e->thread, &e->stack_unused);
	if (e->start_ret != 0) {
		return ret;
	}
	(void)nfcs_last_fault(e->stack, &fault);
	if ((fault.layer != NFCS_FAULT_NONE) ||
	    ((e->end_ret != -ECANCELED) && (e->end_ret != -EBUSY))) {
		printk("NOTE card stop %d, pump end %d: fault layer %d cause %d detail 0x%x\n", ret,
		       e->end_ret, (int)fault.layer, fault.cause, (unsigned int)fault.detail);
		if (ret == 0) {
			ret = -EIO;
		}
	}
	return ret;
}

int hw_emu_written(unsigned int slot)
{
	return (int)atomic_get(&emu[slot].written);
}

int hw_emu_activated(unsigned int slot)
{
	return (int)atomic_get(&emu[slot].activated);
}

/* The latency record of slot as a TIMING line: the radio's answer times from ce.h, Latency. */
void hw_emu_report(unsigned int slot, const char *radio, const char *kind)
{
	struct hw_emu *e = &emu[slot];
	uint32_t s[LAT_SAMPLES];
	uint32_t n = MIN(e->lat.count, (uint32_t)LAT_SAMPLES);
	uint32_t median = 0U;

	for (uint32_t i = 0U; i < n; i++) {
		uint32_t v = e->samples[i];
		uint32_t j = i;

		while ((j > 0U) && (s[j - 1U] > v)) {
			s[j] = s[j - 1U];
			j--;
		}
		s[j] = v;
	}
	if (n > 0U) {
		median = s[n / 2U];
	}
	printk("TIMING reply %s %s count=%u missed=%u min=%u median=%u max=%u us\n", radio, kind,
	       e->lat.count, e->lat.missed, (n > 0U) ? e->lat.min_us : 0U, median,
	       (n > 0U) ? e->lat.max_us : 0U);
}

/* Stack left unused on the pump of slot, after it ended: a value checked on the board. */
size_t hw_emu_stack_unused(unsigned int slot)
{
	return emu[slot].stack_unused;
}

const struct nfcs_discovery_cfg hw_poll_a = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A)};
const struct nfcs_discovery_cfg hw_poll_b = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_B)};
const struct nfcs_discovery_cfg hw_poll_f = {.poll_techs = NFCS_TECH_BIT(NFCS_TECH_F)};
const struct nfcs_discovery_cfg hw_poll_a_manual = {
	.poll_techs = NFCS_TECH_BIT(NFCS_TECH_A),
	.flags = NFCS_DISCOVERY_SELECT_MANUAL,
};

/* Starts the reader and waits for its first target; prints how long that took. */
const struct nfcs_target *hw_find(struct nfcs_stack *reader, const struct nfcs_discovery_cfg *cfg,
				  const char *radio, const char *tech, struct nfcs_event *evt)
{
	int64_t t0 = k_uptime_get();
	const struct nfcs_target *tgt;

	zassert_ok(nfcs_start(reader, cfg));
	tgt = hw_wait_found(reader, evt);
	/* The reader's radio had been stopped before the start, so it slept (power rule, stack.h).
	 */
	printk("TIMING find %s %s %d ms slept=yes\n", radio, tech, (int)(k_uptime_get() - t0));
	return tgt;
}

int hw_exchange(struct nfcs_stack *reader, const uint8_t *tx, size_t tx_len, uint8_t *rx,
		size_t rx_cap, size_t *rx_len, int timeout_ms)
{
	struct nfcs_xfer xfer = {
		.tx = tx,
		.tx_len = tx_len,
		.rx = rx,
		.rx_cap = rx_cap,
		.timeout = K_MSEC(timeout_ms),
	};
	int ret = nfcs_rw_exchange(reader, &xfer);

	*rx_len = xfer.rx_len;
	return ret;
}

/* ---- identities and card handlers ---------------------------------------------------- */

/* SENS_RES 44h 00h: double-size NFCID1. SEL_RES 00h: Type 2 tag; 20h: Type 4A tag. */
#define ID7(sel, b1)                                                                               \
	{.sens_res = {0x44, 0x00},                                                                 \
	 .sel_res = (sel),                                                                         \
	 .nfcid1_len = 7U,                                                                         \
	 .nfcid1 = {0x04, (b1), 0x2A, 0x3A, 0x4A, 0x5A, 0x6A}}

static const struct nfcs_listen_a apdu_id = ID7(0x20, 0x31);
static const struct nfcs_listen_a frame_id = ID7(0x00, 0x32);
static const struct nfcs_listen_a raw_id = ID7(0x00, 0x33);
static const struct nfcs_listen_a pn_apdu_id = ID7(0x20, 0x34);
static const struct nfcs_listen_a st_apdu_id = ID7(0x20, 0x35);
static const struct nfcs_listen_a st_frame_id = ID7(0x00, 0x36);
static const struct nfcs_listen_a t2t_a_id = ID7(0x00, 0x37);
static const struct nfcs_listen_a t4t_b_id = ID7(0x20, 0x38);

/* NFC-F identity of the ST25R3916 (Digital 2.3 Table 45): system code, NFCID2, PAD. */
static const struct nfcs_listen_f st_f_id = {
	.system_code = {0x12, 0xFC},
	.nfcid2 = {0x01, 0xFE, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60},
	.pad = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7},
};

/*
 * NFC-B identity of the PN7160 (Digital 2.3 Table 28), with a Protocol Info (Table 30): 106 kbit/s
 * only; FSCI 8 (the controller's), Type 4B; FWI 7, ADC b3 0, no DID. FWI, ADC b3 and DID differ
 * from the PN7160's default (UM11495 Table 14: LB_FWI_ADC_FO 05h), and so do the NFCID0 and the
 * Application Data; the bit rate and the ISO-DEP bit are the defaults' (106 kbit/s; Type 4B, which
 * the kind needs), and no SFGI is stated (3 bytes).
 */
static const struct nfcs_listen_b pn_b_id = {
	.nfcid0 = {0x08, 0x11, 0x22, 0x33},
	.application_data = {0x5A, 0x6B, 0x7C, 0x8D},
	.protocol_info = {0x00, 0x81, 0x70},
	.protocol_info_len = 3U,
};

/* The command APDU every reader sends, and what the card answers: "ok", then 9000h. */
static const uint8_t select_apdu[5] = {0x00, 0xA4, 0x04, 0x00, 0x00};
static const uint8_t apdu_answer[4] = {'o', 'k', 0x90, 0x00};
/* READ of block 0 of a Type 2 tag (T2TOP 6.1), and the 16 bytes a frame card answers. */
static const uint8_t t2t_read[2] = {0x30, 0x00};
static const uint8_t frame_block[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
					0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};

static enum nfcs_ce_action apdu_handler(void *user, const uint8_t *cmd, size_t cmd_len,
					uint8_t *rsp, size_t rsp_cap, size_t *rsp_len)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);

	if (rsp_cap < sizeof(apdu_answer)) {
		return NFCS_CE_SILENT;
	}
	memcpy(rsp, apdu_answer, sizeof(apdu_answer));
	*rsp_len = sizeof(apdu_answer);
	return NFCS_CE_SEND;
}

static enum nfcs_ce_action frame_handler(void *user, const uint8_t *cmd, size_t cmd_len,
					 uint8_t *rsp, size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);

	if ((cmd_len < sizeof(t2t_read)) || (cmd[0] != t2t_read[0]) ||
	    (rsp_cap < sizeof(frame_block))) {
		return NFCS_CE_SILENT;
	}
	memcpy(rsp, frame_block, sizeof(frame_block));
	*rsp_bits = 8U * sizeof(frame_block);
	return NFCS_CE_SEND;
}

/* NFC-F: after SENSF_RES every frame is the caller's; this card answers nothing. */
static enum nfcs_ce_action frame_f_handler(void *user, const uint8_t *cmd, size_t cmd_len,
					   uint8_t *rsp, size_t rsp_cap, size_t *rsp_bits)
{
	ARG_UNUSED(user);
	ARG_UNUSED(cmd);
	ARG_UNUSED(cmd_len);
	ARG_UNUSED(rsp);
	ARG_UNUSED(rsp_cap);
	ARG_UNUSED(rsp_bits);
	return NFCS_CE_SILENT;
}

/* CRC_A of ISO/IEC 14443-3 annex B: initial value 6363h, polynomial 8408h (reflected). */
static uint16_t crc_a(const uint8_t *data, size_t len)
{
	uint16_t crc = 0x6363U;

	for (size_t i = 0U; i < len; i++) {
		crc ^= data[i];
		for (uint8_t b = 0U; b < 8U; b++) {
			crc = ((crc & 1U) != 0U) ? (uint16_t)((crc >> 1) ^ 0x8408U)
						 : (uint16_t)(crc >> 1);
		}
	}
	return crc;
}

/*
 * A raw card answers READ with the 16 bytes and the CRC_A, each byte followed by its odd parity
 * bit.
 */
static enum nfcs_ce_action raw_handler(void *user, const uint8_t *cmd, const uint8_t *cmd_par,
				       size_t cmd_bits, uint8_t *rsp, uint8_t *rsp_par,
				       size_t rsp_cap, size_t *rsp_bits)
{
	const size_t n = sizeof(frame_block) + 2U;
	uint16_t crc;

	ARG_UNUSED(user);
	ARG_UNUSED(cmd_par);

	if ((cmd_bits < 32U) || (cmd[0] != t2t_read[0]) || (rsp_cap < n)) {
		return NFCS_CE_SILENT;
	}
	memcpy(rsp, frame_block, sizeof(frame_block));
	crc = crc_a(rsp, sizeof(frame_block));
	rsp[sizeof(frame_block)] = (uint8_t)(crc & 0xFFU);
	rsp[sizeof(frame_block) + 1U] = (uint8_t)(crc >> 8);
	for (size_t i = 0U; i < n; i++) {
		if ((POPCOUNT(rsp[i]) & 1U) == 0U) {
			rsp_par[i / 8U] |= (uint8_t)BIT(i % 8U);
		}
	}
	*rsp_bits = 8U * n;
	return NFCS_CE_SEND;
}

/*
 * The caller's ATS (ce.h, NFCS_CE_APDU_A_ATS_DEFINE()): TA(1) 80h, the same divisor both ways
 * and none above 1, so 106 kbit/s only (Digital 2.3 Table 61), and historical bytes of the
 * test's own choice, one set per card so a reader's report tells them apart.
 */
static const uint8_t hist_nfct[] = {0x4E, 0x46, 0x43, 0x54};
static const uint8_t hist_pn[] = {0x50, 0x4E, 0x37, 0x31};
static const uint8_t hist_st[] = {0x53, 0x54, 0x32, 0x35};
static const struct nfcs_ce_ats ats_nfct = {
	.ta1 = 0x80, .hist = hist_nfct, .hist_len = sizeof(hist_nfct)};
static const struct nfcs_ce_ats ats_pn = {
	.ta1 = 0x80, .hist = hist_pn, .hist_len = sizeof(hist_pn)};
static const struct nfcs_ce_ats ats_st = {
	.ta1 = 0x80, .hist = hist_st, .hist_len = sizeof(hist_st)};

NFCS_CE_APDU_A_ATS_DEFINE(hw_apdu_nfct, &apdu_id, &ats_nfct, apdu_handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(hw_apdu_pn, &pn_apdu_id, &ats_pn, apdu_handler, NULL);
NFCS_CE_APDU_A_ATS_DEFINE(hw_apdu_st, &st_apdu_id, &ats_st, apdu_handler, NULL);
NFCS_CE_FRAME_A_DEFINE(hw_frame_nfct, &frame_id, frame_handler, NULL);
NFCS_CE_FRAME_A_DEFINE(hw_frame_st, &st_frame_id, frame_handler, NULL);
NFCS_CE_RAW_A_DEFINE(hw_raw_nfct, &raw_id, raw_handler, NULL);
NFCS_CE_FRAME_F_DEFINE(hw_frame_f_st, &st_f_id, frame_f_handler, NULL);
NFCS_CE_APDU_B_DEFINE(hw_apdu_b_pn, &pn_b_id, apdu_handler, NULL);

static uint8_t t2t_mem[64];
static uint8_t t4t_msg[64];
static size_t t4t_len;
NFCS_CE_T2T_DEFINE(hw_t2t_nfct, &t2t_a_id, t2t_mem, sizeof(t2t_mem), false);
NFCS_CE_T4T_DEFINE(hw_t4t_nfct, &t4t_b_id, t4t_msg, sizeof(t4t_msg), &t4t_len, false);

/* ---- suite --------------------------------------------------------------------------- */

static void before(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&hw_nfct_stack);
	(void)nfcs_stop(&hw_nci_stack);
	(void)nfcs_stop(&hw_st_stack);
	hw_t2t_image(t2t_mem, &t2t_a_id);
	hw_t4t_message(t4t_msg, sizeof(t4t_msg), &t4t_len);
}

/* A failed assert must leave no pump running: it would corrupt the next case. */
static void after(void *fixture)
{
	ARG_UNUSED(fixture);

	(void)nfcs_stop(&hw_st_stack);
	(void)nfcs_stop(&hw_nci_stack);
	for (unsigned int s = 0U; s < EMU_SLOTS; s++) {
		(void)hw_emu_stop(s);
	}
	(void)nfcs_stop(&hw_nfct_stack);
}

ZTEST_SUITE(three_radios_paths, NULL, NULL, before, after, NULL);

/* The ST25R3916 is the reader of a case: skipped in the image without the digital backend. */
void hw_skip_without_digital(void)
{
	if (!IS_ENABLED(CONFIG_NFC_STACK_DIGITAL)) {
		ztest_test_skip();
	}
}

/* The ST25R3916 presents a card: skipped in the image with the digital backend. */
void hw_skip_with_digital(void)
{
	if (IS_ENABLED(CONFIG_NFC_STACK_DIGITAL)) {
		ztest_test_skip();
	}
}

/* ---- the cases ------------------------------------------------------------------------ */

/*
 * Bench aid for a reader held by hand (a phone): built only with
 * --cmake-arg -DEXTRA_CFLAGS=-DHW_HAND_READER_S=<seconds>, skipped otherwise. The PN7160 presents
 * pn_b_id's NFC-B card (NFCS_CE_APDU_B_DEFINE()) for that long while no other radio polls; each
 * new activation and answered command is printed. Named to run first in this suite.
 */
ZTEST(three_radios_paths, test_a_pn7160_nfcb_card_for_a_hand_held_reader)
{
#if defined(HW_HAND_READER_S)
	int seen = 0;
	int ret = hw_emu_start(0U, &hw_nci_stack, &hw_apdu_b_pn);

	zassert_ok(ret, "the PN7160 did not start the NFC-B card: %d", ret);
	printk("HAND LISTENING NOW: NFC-B, NFCID0 %02x%02x%02x%02x, for %d s\n", pn_b_id.nfcid0[0],
	       pn_b_id.nfcid0[1], pn_b_id.nfcid0[2], pn_b_id.nfcid0[3], HW_HAND_READER_S);
	for (int s = 0; s < HW_HAND_READER_S; s++) {
		int now = hw_emu_activated(0U);

		if (now != seen) {
			printk("HAND t=%d s: activations %d\n", s, now);
			seen = now;
		}
		k_sleep(K_SECONDS(1));
	}
	zassert_ok(hw_emu_stop(0U));
	hw_emu_report(0U, "pn7160", "apdu_b_hand");
	printk("HAND END: activations %d\n", hw_emu_activated(0U));
#else
	ztest_test_skip();
#endif
}

/* T0 b7, b6, b5: TC(1), TB(1), TA(1) present. Digital 2.3 Table 59. */
#define ATS_T0_TA1 BIT(4)
#define ATS_T0_IFB GENMASK(6, 4)

/*
 * The ATS the reader reports (stack.h, nfcs_target_iso_dep(), from T0 on), printed, and checked
 * against the card's: the historical bytes after the interface bytes T0 announces and, with
 * @p ta1_is_cards, TA(1) (ce.h: on a radio of rf.h the stack sends it as given; on a controller
 * the controller forms it, so it is only printed).
 */
static void ats_check(const struct nfcs_target *tgt, const struct nfcs_ce_ats *ats,
		      const char *card_radio, bool ta1_is_cards)
{
	const struct nfcs_iso_dep_params *iso = nfcs_target_iso_dep(tgt);
	size_t at;

	zassert_not_null(iso, "no ATS reported");
	zassert_true(iso->ats_len >= 1U, "ATS of %u bytes", iso->ats_len);
	printk("ATS card %s gave TA(1) %02x hist", card_radio, ats->ta1);
	for (size_t i = 0U; i < ats->hist_len; i++) {
		printk(" %02x", ats->hist[i]);
	}
	printk("; reader reported (from T0)");
	for (size_t i = 0U; i < iso->ats_len; i++) {
		printk(" %02x", iso->ats[i]);
	}
	printk("\n");
	at = 1U + (size_t)POPCOUNT(iso->ats[0] & ATS_T0_IFB);
	if ((iso->ats[0] & ATS_T0_TA1) != 0U) {
		printk("ATS card %s TA(1) read %02x\n", card_radio, iso->ats[1]);
		if (ta1_is_cards) {
			zassert_equal(iso->ats[1], ats->ta1, "TA(1) %02x", iso->ats[1]);
		}
	} else {
		zassert_false(ta1_is_cards, "no TA(1) in the ATS");
	}
	zassert_equal(iso->ats_len, at + ats->hist_len,
		      "ATS of %u bytes, historical bytes from %zu", iso->ats_len, at);
	zassert_mem_equal(&iso->ats[at], ats->hist, ats->hist_len, "historical bytes");
}

/*
 * An ISO-DEP card by APDU: the reader finds it as ISO-DEP and exchanges one APDU; with @p ats,
 * the ATS it reports carries the card's (ats_check()).
 */
static void apdu_case(struct nfcs_stack *reader, const char *radio, unsigned int slot,
		      struct nfcs_stack *card, const struct nfcs_ce_profile *profile,
		      const char *card_radio, const struct nfcs_ce_ats *ats, bool ta1_is_cards)
{
	uint8_t rx[16];
	size_t rx_len = 0U;
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;

	zassert_ok(hw_emu_start(slot, card, profile));
	tgt = hw_find(reader, &hw_poll_a, radio, "A", &evt);
	zassert_equal(tgt->protocol, NFCS_PROTO_ISO_DEP, "protocol %d", tgt->protocol);
	if (ats != NULL) {
		ats_check(tgt, ats, card_radio, ta1_is_cards);
	}
	zassert_ok(hw_exchange(reader, select_apdu, sizeof(select_apdu), rx, sizeof(rx), &rx_len,
			       1000));
	zassert_equal(rx_len, sizeof(apdu_answer), "answer %zu bytes", rx_len);
	zassert_mem_equal(rx, apdu_answer, sizeof(apdu_answer));
	zassert_ok(nfcs_rw_release(reader, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(reader));
	zassert_ok(hw_emu_stop(slot));
	hw_emu_report(slot, card_radio, "apdu");
	zassert_true(hw_emu_activated(slot) >= 1, "the card was never activated");
}

ZTEST(three_radios_paths, test_apdu_card_of_nfct_read_by_st25r)
{
	hw_skip_without_digital();
	apdu_case(&hw_st_stack, "st25r3916", 0U, &hw_nfct_stack, &hw_apdu_nfct, "nfct", &ats_nfct,
		  true);
}

ZTEST(three_radios_paths, test_apdu_card_of_nfct_read_by_pn7160)
{
	hw_skip_without_digital();
	apdu_case(&hw_nci_stack, "pn7160", 0U, &hw_nfct_stack, &hw_apdu_nfct, "nfct", &ats_nfct,
		  true);
}

ZTEST(three_radios_paths, test_apdu_card_of_pn7160_read_by_st25r)
{
	hw_skip_without_digital();
	apdu_case(&hw_st_stack, "st25r3916", 0U, &hw_nci_stack, &hw_apdu_pn, "pn7160", &ats_pn,
		  false);
}

/* Not read on the bench (doc/status.md, finding 3): the ATS is not checked. */
ZTEST(three_radios_paths, test_apdu_card_of_st25r_read_by_pn7160)
{
	hw_skip_with_digital();
	apdu_case(&hw_nci_stack, "pn7160", 0U, &hw_st_stack, &hw_apdu_st, "st25r3916", NULL, false);
}

/* A Type 2 style frame card: one raw READ, 16 bytes back. */
static void frame_case(struct nfcs_stack *reader, const char *radio, unsigned int slot,
		       struct nfcs_stack *card, const struct nfcs_ce_profile *profile,
		       const char *card_radio, const char *kind)
{
	uint8_t rx[32];
	size_t rx_len = 0U;
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;

	zassert_ok(hw_emu_start(slot, card, profile));
	tgt = hw_find(reader, &hw_poll_a, radio, "A", &evt);
	zassert_equal(tgt->protocol, NFCS_PROTO_T2T, "protocol %d", tgt->protocol);
	/* Ten READs in a row: the card answers each; the first alone proves too little. */
	for (int n = 0; n < 10; n++) {
		int ret = hw_exchange(reader, t2t_read, sizeof(t2t_read), rx, sizeof(rx), &rx_len,
				      500);

		printk("NOTE frame %s: READ %d returned %d, %zu bytes\n", radio, n, ret, rx_len);
		zassert_ok(ret, "READ %d: %d", n, ret);
		zassert_true(rx_len >= sizeof(frame_block), "answer %zu bytes", rx_len);
		zassert_mem_equal(rx, frame_block, sizeof(frame_block));
	}
	zassert_ok(nfcs_rw_release(reader, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(reader));
	zassert_ok(hw_emu_stop(slot));
	hw_emu_report(slot, card_radio, kind);
}

ZTEST(three_radios_paths, test_frame_card_of_nfct_read_by_st25r)
{
	hw_skip_without_digital();
	frame_case(&hw_st_stack, "st25r3916", 0U, &hw_nfct_stack, &hw_frame_nfct, "nfct", "frame");
}

ZTEST(three_radios_paths, test_frame_card_of_nfct_read_by_pn7160)
{
	hw_skip_without_digital();
	frame_case(&hw_nci_stack, "pn7160", 0U, &hw_nfct_stack, &hw_frame_nfct, "nfct", "frame");
}

ZTEST(three_radios_paths, test_frame_card_of_st25r_read_by_pn7160)
{
	hw_skip_with_digital();
	frame_case(&hw_nci_stack, "pn7160", 0U, &hw_st_stack, &hw_frame_st, "st25r3916", "frame");
}

/*
 * Raw NFC-A emulation on the NFCT read by the PN7160: nine rounds of find, one READ, release
 * (9 of 9 on the bench on 2026-11-24, once the reader was polling).
 */
ZTEST(three_radios_paths, test_zzz_raw_a_card_of_nfct_read_by_pn7160)
{
	uint8_t rx[32];
	size_t rx_len = 0U;
	struct nfcs_event evt = {0};
	int ok = 0;

	hw_skip_without_digital();
	zassert_equal(crc_a((const uint8_t[]){0x00, 0x00}, 2U), 0x1EA0U);
	zassert_equal(crc_a((const uint8_t[]){0x12, 0x34}, 2U), 0xCF26U);

	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_raw_nfct));
	(void)hw_find(&hw_nci_stack, &hw_poll_a, "pn7160", "A", &evt);
	for (int round = 0; round < 9; round++) {
		if (round > 0) {
			(void)hw_wait_found(&hw_nci_stack, &evt);
		}
		if ((hw_exchange(&hw_nci_stack, t2t_read, sizeof(t2t_read), rx, sizeof(rx), &rx_len,
				 500) == 0) &&
		    (rx_len >= sizeof(frame_block)) &&
		    (memcmp(rx, frame_block, sizeof(frame_block)) == 0)) {
			ok++;
		}
		zassert_ok(nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP));
	}
	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(0U));
	hw_emu_report(0U, "nfct", "raw_a");
	printk("NOTE raw_a rounds %d of 9\n", ok);
	zassert_equal(ok, 9, "%d of 9 rounds", ok);
}

/*
 * Runs after the raw NFC-A case (the names put it last): the NFCT must start a card again.
 * On the first bench run it did not, after that case; the case that follows it is where that
 * shows.
 */
ZTEST(three_radios_paths, test_zzzz_nfct_starts_again_after_raw_a)
{
	int ret;

	hw_skip_without_digital();
	ret = hw_emu_start(0U, &hw_nfct_stack, &hw_t2t_nfct);
	printk("NOTE nfct start after the raw NFC-A case: %d\n", ret);
	zassert_ok(ret, "nfcs_start: %d", ret);
	zassert_ok(hw_emu_stop(0U));
}

/* Rounds of the case below; an even round waits this long before its stop. */
#define NOFIELD_ROUNDS  20
#define NOFIELD_WAIT_MS 2000

/*
 * A Type 2 card on the NFCT with no reader polling, started and stopped twenty times: odd rounds
 * stop at once, even rounds after 2 s. Each start and stop is 0 with no fault recorded
 * (hw_emu_stop()), so each round is also the proof that the one before left the NFCT able to
 * start. The names put it after every other case: until the stop works, a failed one takes the
 * NFCT away from the cases after it.
 */
ZTEST(three_radios_paths, test_zzzzz_nfct_stops_without_a_field)
{
	int ok = 0;

	hw_skip_without_digital();
	for (int round = 1; round <= NOFIELD_ROUNDS; round++) {
		int start = hw_emu_start(0U, &hw_nfct_stack, &hw_t2t_nfct);
		int stop;

		if ((start == 0) && ((round % 2) == 0)) {
			k_msleep(NOFIELD_WAIT_MS);
		}
		stop = hw_emu_stop(0U);
		printk("NOTE no-field round %d: start %d stop %d\n", round, start, stop);
		zassert_ok(start, "round %d: start %d", round, start);
		zassert_ok(stop, "round %d: stop %d", round, stop);
		ok++;
	}
	printk("NOTE no-field rounds %d of %d\n", ok, NOFIELD_ROUNDS);
}

/* Rounds of the case below, the listen of each under a polling reader, and the steps of a poll. */
#define PROVOKE_ROUNDS    200
#define PROVOKE_LISTEN_MS 1000
#define PROVOKE_AFTER_MS  5000
#define PROVOKE_STEP_MS   50

/*
 * Pumps a started reader for @p ms: every target it finds is released at once, so that it goes on
 * polling and its field goes off and on. Counts the targets in @p found. 0, or the first result
 * of the reader that is neither 0 nor -EAGAIN.
 */
static int provoke_poll(struct nfcs_stack *reader, int ms, int *found)
{
	int64_t end = k_uptime_get() + ms;
	struct nfcs_event evt;
	int ret;

	while (k_uptime_get() < end) {
		ret = nfcs_process(reader, &evt, K_MSEC(PROVOKE_STEP_MS));
		if ((ret == 0) && (evt.type == NFCS_EVT_TARGET_FOUND)) {
			(*found)++;
			ret = nfcs_rw_release(reader, NFCS_RELEASE_DROP);
		}
		if ((ret != 0) && (ret != -EAGAIN)) {
			return ret;
		}
	}
	return 0;
}

/*
 * The two readings after the first failed round, on the same boot: the reader polls the stopped
 * NFCT for 5 s (does a stopped NFCT answer it), then one more card start (does a field give the
 * NFCT back).
 */
static void provoke_readings(struct nfcs_stack *reader, const char *radio)
{
	int found = 0;
	int poll;
	int start;
	int stop;

	zassert_ok(nfcs_start(reader, &hw_poll_a));
	poll = provoke_poll(reader, PROVOKE_AFTER_MS, &found);
	(void)nfcs_stop(reader);
	printk("NOTE stop_provoked reading: %s polled the stopped NFCT %d ms: %d, targets found "
	       "%d\n",
	       radio, PROVOKE_AFTER_MS, poll, found);
	start = hw_emu_start(0U, &hw_nfct_stack, &hw_raw_nfct);
	stop = hw_emu_stop(0U);
	printk("NOTE stop_provoked reading: card start after that field %d, its stop %d\n", start,
	       stop);
}

/*
 * A raw NFC-A card on the NFCT (caller parity) under a reader that polls NFC-A, so that the field
 * goes on and off round after round: 200 rounds of a listen of 1 s, odd rounds under the
 * ST25R3916, even rounds under the PN7160; in two of every four the card stops while the reader
 * still polls, in the other two after the reader stopped. Each round's stop is 0 with no fault
 * recorded (hw_emu_stop()) and the next round's start is 0. A first start that fails means an
 * earlier case left the NFCT stuck: VOID, skipped. At the first round that fails, the two
 * readings of provoke_readings() on that boot, then the case fails. The names put it last.
 */
ZTEST(three_radios_paths, test_zzzzzz_nfct_stop_provoked)
{
	int ok = 0;

	hw_skip_without_digital();
	for (int round = 1; round <= PROVOKE_ROUNDS; round++) {
		bool pn = (round % 2) == 0;
		struct nfcs_stack *reader = pn ? &hw_nci_stack : &hw_st_stack;
		const char *radio = pn ? "pn7160" : "st25r3916";
		bool stop_polling = ((round / 2) % 2) == 0;
		int found = 0;
		int reader_stop = 0;
		int start = hw_emu_start(0U, &hw_nfct_stack, &hw_raw_nfct);
		int poll;
		int stop;

		if (start != 0) {
			(void)hw_emu_stop(0U);
			if (round == 1) {
				printk("NOTE stop_provoked VOID: first start %d\n", start);
				ztest_test_skip();
			}
			printk("NOTE stop_provoked FAIL round %d: start %d\n", round, start);
			provoke_readings(reader, radio);
			zassert_ok(start, "round %d: start %d", round, start);
		}
		zassert_ok(nfcs_start(reader, &hw_poll_a));
		poll = provoke_poll(reader, PROVOKE_LISTEN_MS, &found);
		if (!stop_polling) {
			reader_stop = nfcs_stop(reader);
		}
		stop = hw_emu_stop(0U);
		if (stop_polling) {
			reader_stop = nfcs_stop(reader);
		}
		printk("NOTE stop_provoked round %d %s %s: stop %d, poll %d, found %d\n", round,
		       radio, stop_polling ? "polling" : "after", stop, poll, found);
		if (stop != 0) {
			printk("NOTE stop_provoked FAIL round %d: stop %d\n", round, stop);
			provoke_readings(reader, radio);
			zassert_ok(stop, "round %d: stop %d", round, stop);
		}
		zassert_ok(poll, "round %d: %s poll %d", round, radio, poll);
		zassert_ok(reader_stop, "round %d: %s stop %d", round, radio, reader_stop);
		ok++;
	}
	printk("NOTE stop_provoked rounds %d of %d\n", ok, PROVOKE_ROUNDS);
}

/* The presence check on a card that is there, and after it has gone. */
static void presence_case(struct nfcs_stack *reader, const char *radio,
			  const struct nfcs_ce_profile *profile, enum nfcs_protocol protocol)
{
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;
	int there;
	int gone;

	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, profile));
	tgt = hw_find(reader, &hw_poll_a, radio, "A", &evt);
	zassert_equal(tgt->protocol, protocol, "protocol %d", tgt->protocol);
	there = nfcs_rw_presence(reader);
	printk("NOTE presence %s of a card that is there: %d\n", radio, there);
	/* 0: it answered; -EAGAIN: the backend cannot tell without disturbing the session (rw.h).
	 */
	zassert_true((there == 0) || (there == -EAGAIN), "presence of a card that is there: %d",
		     there);
	zassert_ok(hw_emu_stop(0U));
	gone = nfcs_rw_presence(reader);
	printk("NOTE presence %s after the card went: %d\n", radio, gone);
	zassert_not_equal(gone, 0, "presence of a card that went");
	(void)nfcs_rw_release(reader, NFCS_RELEASE_DROP);
	(void)nfcs_stop(reader);
}

ZTEST(three_radios_paths, test_presence_type2_st25r)
{
	hw_skip_without_digital();
	presence_case(&hw_st_stack, "st25r3916", &hw_t2t_nfct, NFCS_PROTO_T2T);
}

ZTEST(three_radios_paths, test_presence_type2_pn7160)
{
	hw_skip_without_digital();
	presence_case(&hw_nci_stack, "pn7160", &hw_t2t_nfct, NFCS_PROTO_T2T);
}

ZTEST(three_radios_paths, test_presence_type4_st25r)
{
	hw_skip_without_digital();
	presence_case(&hw_st_stack, "st25r3916", &hw_t4t_nfct, NFCS_PROTO_ISO_DEP);
}

ZTEST(three_radios_paths, test_presence_type4_pn7160)
{
	hw_skip_without_digital();
	presence_case(&hw_nci_stack, "pn7160", &hw_t4t_nfct, NFCS_PROTO_ISO_DEP);
}

/* Stop during an exchange: a silent card, a stop from another thread after 300 ms. */
static struct k_thread stopper;
static K_THREAD_STACK_DEFINE(stopper_stack, STOPPER_SIZE);
static int stopper_ret;

static void stopper_entry(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	stopper_ret = nfcs_stop(p1);
}

static void stop_case(struct nfcs_stack *reader, const char *radio)
{
	uint8_t rx[32];
	size_t rx_len = 0U;
	struct nfcs_event evt = {0};
	int64_t t0;
	int ret;

	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_apdu_nfct));
	(void)hw_find(reader, &hw_poll_a, radio, "A", &evt);

	/*
	 * The reader exchanges one APDU after another with a card that answers each; another thread
	 * stops it after 300 ms. A silent card would end the exchange at the backend's own timeout
	 * (27 ms on the ST25R3916) before the stop came. The exchange in progress, or the next one,
	 * is cancelled (stack.h, nfcs_stop()).
	 */
	stopper_ret = -EINVAL;
	t0 = k_uptime_get();
	(void)k_thread_create(&stopper, stopper_stack, K_THREAD_STACK_SIZEOF(stopper_stack),
			      stopper_entry, reader, NULL, NULL, K_PRIO_COOP(2), 0, K_MSEC(300));
	do {
		ret = hw_exchange(reader, select_apdu, sizeof(select_apdu), rx, sizeof(rx), &rx_len,
				  500);
	} while ((ret == 0) && ((k_uptime_get() - t0) < 3000));
	printk("NOTE stop in exchange %s: exchange %d after %d ms\n", radio, ret,
	       (int)(k_uptime_get() - t0));
	zassert_ok(k_thread_join(&stopper, K_SECONDS(5)), "the stop did not return");
	zassert_ok(stopper_ret, "nfcs_stop: %d", stopper_ret);
	zassert_true((ret == -ECANCELED) || (ret == -EBUSY), "exchange: %d", ret);
	zassert_true((k_uptime_get() - t0) < 3000, "the exchange was not stopped");
	zassert_ok(hw_emu_stop(0U));
}

ZTEST(three_radios_paths, test_stop_during_exchange_st25r)
{
	hw_skip_without_digital();
	stop_case(&hw_st_stack, "st25r3916");
}

ZTEST(three_radios_paths, test_stop_during_exchange_pn7160)
{
	hw_skip_without_digital();
	stop_case(&hw_nci_stack, "pn7160");
}

/*
 * A restart of discovery on the PN7160 between two NFC-A cards, with no pause: stop, start again.
 * It exercises the 25 ms floor after a deactivation (plans/nfcs-architecture.md, hardware
 * matrix). The first card is a Type 2 tag, the second a Type 4 tag.
 */
ZTEST(three_radios_paths, test_pn7160_restart_between_two_nfca_cards)
{
	uint8_t buf[64];
	size_t len = 0U;
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;

	hw_skip_without_digital();
	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_t2t_nfct));
	tgt = hw_find(&hw_nci_stack, &hw_poll_a, "pn7160", "A", &evt);
	zassert_equal(tgt->protocol, NFCS_PROTO_T2T);
	zassert_ok(nfcs_rw_read_ndef(&hw_nci_stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_old));
	zassert_ok(nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(0U));

	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_t4t_nfct));
	tgt = hw_find(&hw_nci_stack, &hw_poll_a, "pn7160", "A", &evt);
	zassert_equal(tgt->protocol, NFCS_PROTO_ISO_DEP);
	zassert_ok(nfcs_rw_read_ndef(&hw_nci_stack, buf, sizeof(buf), &len));
	zassert_equal(len, sizeof(hw_msg_old));
	zassert_mem_equal(buf, hw_msg_old, sizeof(hw_msg_old));
	zassert_ok(nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(0U));
}

/*
 * Leftover row, never run on hardware: the PN7160 polls NFC-F and finds the ST25R3916
 * listening (the image needs CONFIG_NFC_STACK_ST25R3916_LISTEN_F and no digital backend).
 */
ZTEST(three_radios_paths, test_pn7160_finds_st25r_listening_nfcf)
{
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;
	int ret;

	hw_skip_with_digital();
	ret = hw_emu_start(0U, &hw_st_stack, &hw_frame_f_st);
	if (ret == -ENOTSUP) {
		printk("NOTE nfcf st25r3916 side: nfcs_start %d (NFC-F listen not built)\n", ret);
		ztest_test_skip();
	}
	zassert_ok(ret, "the ST25R3916's NFC-F listen: %d", ret);
	tgt = hw_find(&hw_nci_stack, &hw_poll_f, "pn7160", "F", &evt);
	printk("NOTE nfcf pn7160 side: found tech %d protocol %d id_len %u\n", tgt->tech,
	       tgt->protocol, tgt->id_len);
	zassert_equal(tgt->tech, NFCS_TECH_F);
	zassert_equal(tgt->id_len, 8U);
	zassert_mem_equal(tgt->id, st_f_id.nfcid2, 8);
	zassert_ok(nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(0U));
	hw_emu_report(0U, "st25r3916", "frame_f");
}

/* SENSB_RES from byte 2 (stack.h): NFCID0, Application Data, Protocol Info. Digital 2.3 Table 28.
 */
#define SENSB_APP          4U
#define SENSB_PI           8U
/* Bit_Rate_Capability: a divisor above 1 either way (b7-b5, b3-b1). Digital 2.3 Table 31. */
#define PI_RATES_ABOVE_106 0x77U
/* Protocol_Type b1, Type 4B (Table 33); FWI, ADC b3 and DID (Tables 30, 35, 36; NCI 2.0 Table 37).
 */
#define PI_ISO_DEP         0x01U
#define PI_HOST_BYTE3      0xF5U

/*
 * Leftover row, open since the baseline: the PN7160 presents an ISO-DEP card over NFC-B with the
 * profile's identity and the ST25R3916 reads it. The SENSB_RES the reader reports carries the
 * NFCID0, the Application Data and the host's fields of the Protocol Info (ce.h, Controller); the
 * others are the controller's and are printed.
 */
ZTEST(three_radios_paths, test_st25r_reads_pn7160_type4_over_nfcb)
{
	struct nfcs_event evt = {0};
	const struct nfcs_target *tgt;
	const struct nfcs_nfcb_params *b;
	const uint8_t *pi;
	uint8_t rx[16];
	size_t rx_len = 0U;
	int ret;

	hw_skip_without_digital();
	if (!IS_ENABLED(CONFIG_NFC_STACK_POLL_B)) {
		printk("NOTE nfcb st25r3916 side: NFC-B poll not built\n");
		ztest_test_skip();
	}
	ret = hw_emu_start(0U, &hw_nci_stack, &hw_apdu_b_pn);
	printk("NOTE nfcb pn7160 side: nfcs_start %d\n", ret);
	zassert_ok(ret, "the PN7160 did not start the NFC-B card");
	printk("NOTE nfcb profile: NFCID0 %02x%02x%02x%02x app %02x%02x%02x%02x pi %02x %02x "
	       "%02x\n",
	       pn_b_id.nfcid0[0], pn_b_id.nfcid0[1], pn_b_id.nfcid0[2], pn_b_id.nfcid0[3],
	       pn_b_id.application_data[0], pn_b_id.application_data[1],
	       pn_b_id.application_data[2], pn_b_id.application_data[3], pn_b_id.protocol_info[0],
	       pn_b_id.protocol_info[1], pn_b_id.protocol_info[2]);

	tgt = hw_find(&hw_st_stack, &hw_poll_b, "st25r3916", "B", &evt);
	b = nfcs_target_nfcb(tgt);
	zassert_not_null(b, "no NFC-B data");
	printk("NOTE nfcb st25r3916 side: protocol %d SENSB_RES of %u bytes:", tgt->protocol,
	       b->sensb_res_len);
	for (uint8_t i = 0U; i < b->sensb_res_len; i++) {
		printk(" %02x", b->sensb_res[i]);
	}
	printk("\n");
	zassert_true(b->sensb_res_len >= (SENSB_PI + 3U), "SENSB_RES of %u bytes",
		     b->sensb_res_len);
	pi = &b->sensb_res[SENSB_PI];
	printk("NOTE nfcb protocol info read: bit rates %02x FSCI %u type %x FWI %u ADC %u FO "
	       "%u%s\n",
	       pi[0], pi[1] >> 4, pi[1] & 0x0FU, pi[2] >> 4, (pi[2] >> 2) & 0x03U, pi[2] & 0x03U,
	       (b->sensb_res_len > (SENSB_PI + 3U)) ? " (extended byte sent)" : "");
	zassert_mem_equal(b->sensb_res, pn_b_id.nfcid0, 4U, "NFCID0");
	zassert_mem_equal(&b->sensb_res[SENSB_APP], pn_b_id.application_data, 4U,
			  "Application Data");
	/* The host's fields (NCI 2.0 Tables 35 to 37): at most 106 kbit/s; Type 4B; FWI, ADC, DID.
	 */
	zassert_equal(pi[0] & PI_RATES_ABOVE_106, 0U, "bit rates %02x", pi[0]);
	zassert_equal(pi[1] & PI_ISO_DEP, PI_ISO_DEP, "Protocol_Type %x", pi[1] & 0x0FU);
	zassert_equal(pi[2] & PI_HOST_BYTE3, pn_b_id.protocol_info[2] & PI_HOST_BYTE3,
		      "byte 3 %02x", pi[2]);

	zassert_equal(tgt->protocol, NFCS_PROTO_ISO_DEP, "protocol %d", tgt->protocol);
	zassert_ok(hw_exchange(&hw_st_stack, select_apdu, sizeof(select_apdu), rx, sizeof(rx),
			       &rx_len, 1000));
	zassert_equal(rx_len, sizeof(apdu_answer), "answer %zu bytes", rx_len);
	zassert_mem_equal(rx, apdu_answer, sizeof(apdu_answer));
	zassert_ok(nfcs_rw_release(&hw_st_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&hw_st_stack));
	zassert_ok(hw_emu_stop(0U));
	hw_emu_report(0U, "pn7160", "apdu_b");
	zassert_true(hw_emu_activated(0U) >= 1, "the card was never activated");
}

/* How long one NFCID0 reading polls NFC-B before it notes that no card was found. */
#define NFCID0_READING_MS 3000

/*
 * One reading for the case below: the PN7160 presents @p profile, the ST25R3916 polls NFC-B for
 * at most NFCID0_READING_MS and prints the NFCID0 of the SENSB_RES it reads, or that it found
 * none. Asserts nothing; both stacks are stopped after it.
 */
static void nfcid0_reading(const char *when, const struct nfcs_ce_profile *profile)
{
	struct nfcs_event evt = {0};
	const struct nfcs_nfcb_params *b = NULL;
	int64_t end = k_uptime_get() + NFCID0_READING_MS;
	int ret = hw_emu_start(0U, &hw_nci_stack, profile);

	printk("NOTE nfcid0 %s: pn7160 start %d\n", when, ret);
	if (ret == 0) {
		ret = nfcs_start(&hw_st_stack, &hw_poll_b);
	}
	while ((ret == 0) || (ret == -EAGAIN)) {
		ret = nfcs_process(&hw_st_stack, &evt, K_MSEC(100));
		if ((ret == 0) && (evt.type == NFCS_EVT_TARGET_FOUND) && (evt.target != NULL)) {
			b = nfcs_target_nfcb(evt.target);
			break;
		}
		if (k_uptime_get() >= end) {
			break;
		}
	}
	if ((b != NULL) && (b->sensb_res_len >= 4U)) {
		printk("NOTE nfcid0 %s: NFCID0 %02x%02x%02x%02x (SENSB_RES of %u bytes)\n", when,
		       b->sensb_res[0], b->sensb_res[1], b->sensb_res[2], b->sensb_res[3],
		       b->sensb_res_len);
		(void)nfcs_rw_release(&hw_st_stack, NFCS_RELEASE_DROP);
	} else {
		printk("NOTE nfcid0 %s: no NFC-B card found (last %d)\n", when, ret);
	}
	(void)nfcs_stop(&hw_st_stack);
	(void)hw_emu_stop(0U);
}

/*
 * Notes only, for the owner: what the PN7160 presents on NFC-B for an NFC-A APDU profile, with
 * LB_NFCID0 written back to 00000000h (NCI 2.0 Table 35: the NFCC generates it; UM11495 Table 14
 * does not say what 00000000h presents). Two readings in one boot, then one with pn_b_id's
 * NFC-B card presented, then one more with the NFC-A profile. "No NFC-B card found" is a reading,
 * and the one expected for the NFC-A profile since it listens on NFC-A alone (nci_backend.h).
 */
ZTEST(three_radios_paths, test_st25r_reads_nfcb_nfcid0_of_an_nfca_card)
{
	hw_skip_without_digital();
	if (!IS_ENABLED(CONFIG_NFC_STACK_POLL_B)) {
		ztest_test_skip();
	}
	nfcid0_reading("1, nfc-a profile", &hw_apdu_pn);
	nfcid0_reading("2, nfc-a profile", &hw_apdu_pn);
	nfcid0_reading("3, nfc-b card", &hw_apdu_b_pn);
	nfcid0_reading("4, nfc-a profile after the nfc-b card", &hw_apdu_pn);
}

/*
 * The pump's peak stack use, a value checked on a board (doc/footprint.md): the thread of this
 * case is the pump of the reader; the card's pump is the thread of its slot. Named to run last.
 */
ZTEST(three_radios_paths, test_zz_pump_stack_peak)
{
	size_t unused = 0U;
	struct nfcs_event evt = {0};

	hw_skip_without_digital();
	zassert_ok(hw_emu_start(0U, &hw_nfct_stack, &hw_t4t_nfct));
	(void)hw_find(&hw_nci_stack, &hw_poll_a, "pn7160", "A", &evt);
	zassert_ok(nfcs_rw_release(&hw_nci_stack, NFCS_RELEASE_DROP));
	zassert_ok(nfcs_stop(&hw_nci_stack));
	zassert_ok(hw_emu_stop(0U));

	zassert_ok(k_thread_stack_space_get(k_current_get(), &unused));
	printk("STACK reader pump (ztest thread): %d of %d bytes never used\n", (int)unused,
	       CONFIG_ZTEST_STACK_SIZE);
	printk("STACK card pump (nfct, Type 4 tag): %d of %d bytes never used\n",
	       (int)hw_emu_stack_unused(0U), EMU_STACK);
}
