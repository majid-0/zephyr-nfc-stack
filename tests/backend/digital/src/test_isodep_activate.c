/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Digital Protocol 2.3 (2021-08-03) sections 1.9.3, 6.8.2, 6.10, 14.6 to
 *          14.8, 16.1, 16.2.7 and B.7, B.9 (Tables 20, 54 to 63, 77, 78, 114, 116); NFC Forum
 *          Activity 2.3 (2023-02-03) sections 6.6, 9.4.4 and 9.6.5
 */

/*
 * Type 4A activation: RATS on air, every kind of ATS, the target reported,
 * the SFGT wait, ATS errors, a cancel during the SFGT wait, a mixed antenna.
 * Through the backend (wait_event()) and, for the return codes, through
 * nfcs_dig_isodep_activate() and nfcs_dig_isodep_deselect() directly.
 */

#include <string.h>

#include <zephyr/kernel.h>

#include "digital_isodep.h"
#include "isodep_fixture.h"

static const uint8_t id7[] = {0x04, 0x51, 0x52, 0x53, 0x54, 0x55, 0x56};
static const uint8_t id4[] = {0x21, 0x22, 0x23, 0x24};
static const uint8_t id4b[] = {0x31, 0x32, 0x33, 0x34};

ZTEST_SUITE(digital_isodep_activation, NULL, NULL, iso_before, iso_after, NULL);

/* The first air log frame at or after @p from whose bytes start with @p b0, or UINT32_MAX. */
static uint32_t find_frame(uint32_t from, uint8_t b0, uint16_t len)
{
	for (uint32_t i = from; i < test_air_count(); i++) {
		struct st25r3916_emul_air_event ev = test_air(i);

		if (ev.kind == ST25R3916_EMUL_AIR_FRAME && ev.bytes[0] == b0 &&
		    (len == 0 || ev.len == len)) {
			return i;
		}
	}

	return UINT32_MAX;
}

static uint32_t count_frames(uint32_t from, uint8_t b0, uint16_t len)
{
	uint32_t n = 0;

	for (uint32_t i = find_frame(from, b0, len); i != UINT32_MAX;
	     i = find_frame(i + 1, b0, len)) {
		n++;
	}

	return n;
}

/*
 * RATS on air: E0h 80h with CRC_A added by the chip (Tables 54, 55), after
 * FDT_A,POLL,MIN; no-response time FWT_T4AT,ACTIVATION + Delta FWT_T4AT +
 * Delta T_T4AT,POLL - margin (Req 14.8.1.1) after the chip's rounding; mask
 * by the last bit (Req 6.10.1.5). The target: NFC-A, ISO-DEP, max_xfer 512.
 */
DTEST(digital_isodep_activation, test_rats_on_air)
{
	struct st25r3916_emul_air_event ev;
	uint32_t i;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
	iso_activate_be(id7, sizeof(id7));
	i = find_frame(0, 0xE0, 2);
	zassert_not_equal(i, UINT32_MAX, "no RATS");
	ev = test_air(i);
	zassert_true(ev.tx_crc, "RATS without CRC_A");
	zassert_equal(ev.bytes[1], 0x80, "PARAM %02x", ev.bytes[1]);
	zassert_equal(ev.outcome, ST25R3916_EMUL_AIR_RX);
	zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_RATS_WAIT_FC), "no-response %u", ev.nrt_fc);
	iso_expect_mask(&ev, iso_last_bit((const uint8_t[]){0xE0, 0x80}, 2));
	zassert_equal(count_frames(0, 0xE0, 2), 1, "RATS sent once");
	zassert_equal(iso_stats(0)->rats, 1);
	zassert_equal(iso_stats(0)->fsdi, 8);
	zassert_equal(iso_stats(0)->did, 0);
	zassert_true(isodep_card_active(&iso_cards[0].iso));
	test_check_timing(0);
	zassert_equal(BE_API->presence(&test_be), -EAGAIN, "no ISO-DEP presence check");
}

/* One ATS variation and what the reader made of it. */
struct ats_case {
	const char *what;
	/* Sets the card's ATS. */
	void (*set)(struct isodep_card_ats *ats);
	/* What the reader should read: FSC (frame bytes) and FWI. */
	uint16_t fsc;
	uint8_t fwi;
};

static void ats_default(struct isodep_card_ats *a)
{
	ARG_UNUSED(a);
}
static void ats_tl1(struct isodep_card_ats *a)
{
	a->t0 = false;
}
static void ats_tl2(struct isodep_card_ats *a)
{
	a->ta = a->tb = a->tc = false;
	a->fsci = 0;
}
static void ats_tb_only(struct isodep_card_ats *a)
{
	a->ta = a->tc = false;
	a->fsci = 5;
	a->fwi = 7;
}
static void ats_fsci_rfu(struct isodep_card_ats *a)
{
	a->fsci = 0xC;
}
static void ats_fwi15(struct isodep_card_ats *a)
{
	a->fwi = 15;
	a->sfgi = 15;
	a->fsci = 1;
}
static void ats_fwi0(struct isodep_card_ats *a)
{
	a->fwi = 0;
	a->fsci = 6;
}
static void ats_ta_rates(struct isodep_card_ats *a)
{
	a->ta1 = 0xF7;
	a->fsci = 7;
	a->fwi = 2;
}
static void ats_ta_rfu(struct isodep_card_ats *a)
{
	a->ta1 = 0xFF;
	a->fsci = 3;
}
static void ats_tc_did_nad(struct isodep_card_ats *a)
{
	a->tc1 = 0x13;
	a->fsci = 2;
}
static void ats_hist15(struct isodep_card_ats *a)
{
	a->hist_len = 15;
	memset(a->hist, 0xA5, 15);
	a->fsci = 4;
	a->fwi = 6;
}
static void ats_tl25(struct isodep_card_ats *a)
{
	a->hist_len = 20;
	memset(a->hist, 0x3C, 20);
	a->fsci = 8;
	a->fwi = 1;
}
static void ats_t0_b8(struct isodep_card_ats *a)
{
	a->t0_b8 = true;
	a->fsci = 0;
	a->fwi = 3;
}

static const struct ats_case ats_cases[] = {
	{"default", ats_default, 256, 4},
	{"TL 1, the defaults of Req 14.6.2.15", ats_tl1, 32, 4},
	{"TL 2, T0 only", ats_tl2, 16, 4},
	{"TB(1) only", ats_tb_only, 64, 7},
	{"FSCI Ch, 4096, held to 256 (CHOSEN)", ats_fsci_rfu, 256, 4},
	{"FWI 15 read as 4", ats_fwi15, 24, 4},
	{"FWI 0", ats_fwi0, 96, 0},
	{"TA(1) rates", ats_ta_rates, 128, 2},
	{"TA(1) b4 RFU", ats_ta_rfu, 40, 4},
	{"TC(1) DID and NAD", ats_tc_did_nad, 32, 4},
	{"15 historical bytes", ats_hist15, 48, 6},
	{"TL 25", ats_tl25, 256, 1},
	{"T0 b8", ats_t0_b8, 16, 3},
};

/*
 * Each ATS (Reqs 14.6.2.1 to 14.6.2.32 and the header's choices): the target
 * is ISO-DEP; a 300-byte command then shows the FSC the reader read (every
 * chaining block is FSC long, Req 16.2.3.2; no block is longer, Req
 * 14.6.2.9) and the FWI (the no-response time of its first block, Req
 * 14.8.1.3; FWI 0 is in range, section 14.6.2). The reader sends no DID and
 * no NAD whatever TC(1) says (Reqs 16.1.2.11, 16.1.2.17).
 */
DTEST(digital_isodep_activation, test_ats_variations)
{
	static uint8_t cmd[300];
	static uint8_t rx[300];

	for (size_t c = 0; c < ARRAY_SIZE(ats_cases); c++) {
		const struct ats_case *k = &ats_cases[c];
		uint32_t mark;
		uint32_t blocks = DIV_ROUND_UP(sizeof(cmd), k->fsc - 3U);
		size_t rx_len = 0;
		struct st25r3916_emul_air_event ev;

		for (size_t i = 0; i < sizeof(cmd); i++) {
			cmd[i] = (uint8_t)(i ^ c);
		}
		iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A);
		k->set(&iso_cfg[0].ats);
		iso_activate_be(id7, sizeof(id7));
		mark = test_air_count();
		zassert_ok(iso_xchg(cmd, sizeof(cmd), rx, sizeof(rx), &rx_len, K_SECONDS(5)), "%s",
			   k->what);
		zassert_equal(rx_len, sizeof(cmd), "%s", k->what);
		zassert_mem_equal(rx, cmd, sizeof(cmd), "%s", k->what);
		zassert_equal(iso_stats(0)->i_blocks, blocks, "%s: %u blocks", k->what,
			      iso_stats(0)->i_blocks);
		zassert_equal(iso_stats(0)->chain_len_bad, 0, "%s: chaining block not FSC",
			      k->what);
		zassert_equal(iso_stats(0)->fsc_over, 0, "%s: block over FSC", k->what);
		zassert_equal(iso_stats(0)->longest_rx, k->fsc, "%s: longest %u", k->what,
			      iso_stats(0)->longest_rx);
		zassert_equal(iso_stats(0)->did_nad, 0, "%s", k->what);
		ev = test_air(iso_air_frame(mark, 0));
		zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_WAIT_FC(DOC_FWT_FC(k->fwi))),
			      "%s: no-response %u", k->what, ev.nrt_fc);
		test_stop();
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
	}
}

/*
 * SFGT: the first frame after the ATS waits at least SFGT + Delta SFGT_T4AT
 * (Req 14.8.2.1), and FDT_A,POLL,MIN with SFGI 0 or 15 (Reqs 14.8.2.3,
 * 14.6.2.28); not much longer: the wait is slept as digital_backend.h says.
 * SFGI 14, SFGI_T4AT,MAX (Req 14.6.2.26, Table 114), is a 5.41 s wait on air.
 */
DTEST(digital_isodep_activation, test_sfgt_wait)
{
	static const uint8_t sfgis[] = {0, 1, 2, 3, 4, 8, 10, 14, 15};
	unsigned int bad = 0;

	for (size_t k = 0; k < ARRAY_SIZE(sfgis); k++) {
		uint8_t s = sfgis[k];
		uint32_t want_fc = s == 15 ? 0 : DOC_SFGT_FC(s);
		struct st25r3916_emul_air_event rats;
		struct st25r3916_emul_air_event next;
		uint8_t rx[4];
		int64_t gap;
		uint32_t i;

		st25r3916_emul_air_clear(test_emul);
		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		iso_cfg[0].ats.sfgi = s;
		iso_activate_be(id4, sizeof(id4));
		zassert_ok(iso_xchg((const uint8_t[]){0x01}, 1, rx, sizeof(rx), NULL, K_MSEC(200)));
		i = find_frame(0, 0xE0, 2);
		rats = test_air(i);
		next = test_air(iso_air_frame(i + 1, 0));
		gap = next.start_us - rats.end_us;
		TC_PRINT("SFGI %u: first block %lld us after the ATS, SFGT + Delta SFGT %lld us\n",
			 s, gap, iso_fc_us_ceil(want_fc));

		if (gap < MAX(iso_fc_us_ceil(want_fc), DOC_FDT_POLL_US) ||
		    gap > iso_fc_us_ceil(want_fc) + 3 * test_tick_us() + 3000) {
			bad++;
		}
		test_stop();
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
	}
	zassert_equal(bad, 0, "%u SFGI values with a first block out of the window", bad);
}

/*
 * ATS errors: no target, the poll goes on, RATS not sent again in that poll
 * (nT4AT,RETRY,RATS = 0, CHOSEN within Table 114; Req 14.7.1.1).
 */
static void expect_no_target(const char *what)
{
	uint32_t polls;
	uint32_t rats;
	int64_t end;

	test_start();
	/* Two polls at least; at 10 ms a tick a poll takes most of a period. */
	end = k_uptime_get() + 20 * TEST_PERIOD_MS;
	do {
		test_wait(K_MSEC(TEST_PERIOD_MS), -EAGAIN);
		polls = test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON);
	} while (polls < 2 && k_uptime_get() < end);
	rats = count_frames(0, 0xE0, 2);
	zassert_true(polls >= 2, "%s: %u polls", what, polls);
	zassert_equal(rats, polls, "%s: %u RATS in %u polls", what, rats, polls);
	test_expect_idle_power();
}

DTEST(digital_isodep_activation, test_ats_errors)
{
	static const struct {
		const char *what;
		uint32_t flags;
	} faults[] = {
		{"silent", ISODEP_CARD_F_SILENT},
		{"damaged CRC_A", ISODEP_CARD_F_CRC},
		{"parity", ISODEP_CARD_F_PARITY},
		/*
		 * 2 bytes: KNOWN DEPARTURE from Req 4.1.1.1 (digital_isodep.h,
		 * EMD), which would have the reader ignore it and wait on.
		 */
		{"cut short", ISODEP_CARD_F_SHORT},
		/*
		 * 500/fc before FDT_A,LISTEN,MIN: inside the mask of digital_nfca.h
		 * (768/fc after the timers) under both readings of st25r3916_emul.h.
		 */
		{"inside the mask", ISODEP_CARD_F_EARLY},
	};
	struct nfcs_backend_event evt;

	/* A one-shot fault: that poll finds nothing, the next one finds the card. */
	for (size_t k = 0; k < ARRAY_SIZE(faults); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_ATS,
						    .flags = faults[k].flags,
						    .cut_bytes = 2,
						    .early_fc = 500};
		uint32_t on;

		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		iso_fault(0, &f);
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		iso_expect_activated(&evt, id4, sizeof(id4));
		on = test_air_events(0, ST25R3916_EMUL_AIR_FIELD_ON);
		zassert_equal(on, 2, "%s: activated on poll %u", faults[k].what, on);
		zassert_equal(count_frames(0, 0xE0, 2), 2, "%s", faults[k].what);
		zassert_true(test_air_events(0, ST25R3916_EMUL_AIR_FIELD_OFF) >= 1);
		test_stop();
		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_settle();
	}
}

/* A malformed ATS every time: never a target (Protocol Error, nfcs_dig_isodep_ats_parse()). */
DTEST(digital_isodep_activation, test_ats_malformed)
{
	static const struct {
		const char *what;
		uint8_t bytes[8];
		uint8_t len;
	} bad[] = {
		{"TL 0", {0x00}, 1},
		{"TL one more", {0x06, 0x78, 0x00, 0x40, 0x00}, 5},
		{"TL one less", {0x04, 0x78, 0x00, 0x40, 0x00}, 5},
		{"T0 flags, no bytes", {0x02, 0x70}, 2},
		{"TB flagged, missing", {0x03, 0x30, 0x00}, 3},
	};

	for (size_t k = 0; k < ARRAY_SIZE(bad); k++) {
		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		iso_cfg[0].ats.use_raw = true;
		memcpy(iso_cfg[0].ats.raw, bad[k].bytes, bad[k].len);
		iso_cfg[0].ats.raw_len = bad[k].len;
		expect_no_target(bad[k].what);
		test_stop();
		st25r3916_emul_listeners_clear(test_emul);
		st25r3916_emul_air_clear(test_emul);
		test_settle();
	}
	/* Longer than FSD: 255 bytes and CRC_A (Req 14.6.1.4). */
	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.use_raw = true;
	memset(iso_cfg[0].ats.raw, 0x11, 255);
	iso_cfg[0].ats.raw[0] = 255;
	iso_cfg[0].ats.raw[1] = 0x70;
	iso_cfg[0].ats.raw_len = 255;
	expect_no_target("longer than FSD");
}

/* A card that says both ISO-DEP and NFC-DEP (11b) is activated as ISO-DEP (CHOSEN). */
DTEST(digital_isodep_activation, test_isodep_and_dep)
{
	uint8_t rx[3];
	size_t n = 0;

	iso_card_add(0, id7, sizeof(id7), DOC_SEL_RES_T4A_DEP);
	iso_activate_be(id7, sizeof(id7));
	zassert_ok(iso_xchg((const uint8_t[]){1, 2, 3}, 3, rx, sizeof(rx), &n, K_MSEC(100)));
	zassert_equal(n, 3);
}

/*
 * A Type 2 tag and a Type 4A card: both candidates; each, selected, is
 * reported with its protocol and answers its own commands. The one
 * resolved first is asleep and is woken into ACTIVE_A*, where RATS is valid
 * too (Activity 2.3 Req 6.6.1.3).
 */
DTEST(digital_isodep_activation, test_mixed_antenna)
{
	struct nfcs_backend_event evt;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	test_card_add(0, id4b, sizeof(id4b), NFCA_CARD_SEL_RES_T2T);
	for (uint8_t pick = 0; pick < 2; pick++) {
		bool iso;

		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		zassert_equal(evt.count, 2);
		zassert_ok(BE_API->select(&test_be, pick, test_cand_proto(&test_be, pick)));
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_ACTIVATED);
		iso = memcmp(evt.target.id, id4, 4) == 0;
		if (iso) {
			uint8_t rx[2];
			size_t n;

			iso_expect_activated(&evt, id4, 4);
			zassert_ok(iso_xchg((const uint8_t[]){9, 8}, 2, rx, 2, &n, K_MSEC(100)));
			zassert_equal(n, 2);
		} else {
			uint8_t rx[16];

			test_expect_activated(&evt, id4b, 4);
			zassert_ok(test_read(1, rx, K_MSEC(100)));
			zassert_mem_equal(rx, &test_memory[0][4], 16);
		}
		test_stop();
		test_settle();
	}
	zassert_equal(iso_stats(0)->rats, 1, "RATS only to the ISO-DEP card");
}

/* Two Type 4A cards: the one asleep is woken (ACTIVE_A*) and answers RATS. */
DTEST(digital_isodep_activation, test_two_isodep_cards)
{
	struct nfcs_backend_event evt;
	uint8_t rx[1];

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_card_add(1, id4b, sizeof(id4b), DOC_SEL_RES_T4A);
	for (uint8_t pick = 0; pick < 2; pick++) {
		test_start();
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
		zassert_ok(BE_API->select(&test_be, pick, test_cand_proto(&test_be, pick)));
		evt = test_wait(TEST_EVENT_TIMEOUT, 0);
		zassert_equal(evt.target.protocol, NFCS_PROTO_ISO_DEP);
		zassert_ok(iso_xchg((const uint8_t[]){0x44}, 1, rx, 1, NULL, K_MSEC(100)));
		zassert_equal(rx[0], 0x44);
		test_stop();
		test_settle();
	}
	zassert_equal(iso_stats(0)->rats + iso_stats(1)->rats, 2);
	zassert_equal(iso_stats(0)->commands, 1);
	zassert_equal(iso_stats(1)->commands, 1);
}

/*
 * Two Type 4A cards; the one asleep is selected, and before its Device
 * Activation its SEL_RES turns to that of a Type 2 tag (Digital 2.3 Table
 * 20, b7 b6 00b). The device was kept as ISO-DEP, so its last SEL_RES must
 * name ISO-DEP (activity_nfca.h, nfcs_act_nfca_activate(): -EPROTO for the
 * wrong platform): the activation fails on air, no RATS is sent, the poll
 * is gone (digital_backend.h, wait_event() in SELECTED): the field off, and
 * DEACTIVATED.
 * Catches RATS sent to a device that no longer says ISO-DEP.
 */
DTEST(digital_isodep_activation, test_candidate_sel_res_changes)
{
	const struct nfcs_digital_data *d = test_data();
	struct nfcs_backend_event evt;
	uint8_t pick = UINT8_MAX;
	uint32_t mark;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_card_add(1, id4b, sizeof(id4b), DOC_SEL_RES_T4A);
	test_start();
	evt = test_wait(TEST_EVENT_TIMEOUT, 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DISCOVERED);
	zassert_equal(evt.count, 2);
	for (uint8_t i = 0; i < d->count; i++) {
		if (d->devs[i].asleep) {
			pick = i;
		}
	}
	zassert_not_equal(pick, UINT8_MAX, "no candidate asleep");
	iso_ncfg[memcmp(d->devs[pick].nfcid1, id4, sizeof(id4)) == 0 ? 0 : 1].sel_res =
		NFCA_CARD_SEL_RES_T2T;
	zassert_ok(BE_API->select(&test_be, pick, test_cand_proto(&test_be, pick)));
	mark = test_air_count();
	evt = test_wait(K_MSEC(TEST_PERIOD_MS / 2), 0);
	zassert_equal(evt.type, NFCS_BE_EVT_DEACTIVATED);
	zassert_equal(test_air_frames(mark, TEST_CMD_ALL_REQ), 1, "no Device Activation");
	zassert_equal(iso_rats_on_air(mark, false), 0, "RATS to a Type 2 SEL_RES");
	zassert_equal(iso_stats(0)->rats + iso_stats(1)->rats, 0);
	test_expect_idle_power();
}

/* abort() from a k_timer expiry (an interrupt) or from the system work queue (a thread). */
static struct k_timer abort_timer;
static struct k_work_delayable abort_work;
static bool abort_isr;
static bool abort_in_isr;
static bool abort_armed;
static uint32_t abort_delay_ms;

static void abort_timer_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	abort_in_isr = k_is_in_isr();
	BE_API->abort(&test_be);
}

static void abort_work_fn(struct k_work *w)
{
	ARG_UNUSED(w);
	abort_in_isr = k_is_in_isr();
	BE_API->abort(&test_be);
}

/* A listener that never answers; on the first frame starting with E0h it arms the abort. */
static bool trigger_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			  struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(answer);
	if (!abort_armed && frame->bits == 32 && frame->data[0] == 0xE0) {
		abort_armed = true;
		if (abort_isr) {
			k_timer_start(&abort_timer, K_MSEC(abort_delay_ms), K_NO_WAIT);
		} else {
			(void)k_work_schedule(&abort_work, K_MSEC(abort_delay_ms));
		}
	}

	return false;
}

static void trigger_field(void *ctx, bool on)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(on);
}

/*
 * A cancel during the SFGT wait (SFGI 10, 338 ms): wait_event() returns
 * -ECANCELED soon after the abort, long before the SFGT is over; no frame
 * follows the ATS; the field stays on for stop(), which then works.
 */
DTEST(digital_isodep_activation, test_cancel_during_sfgt)
{
	const struct st25r3916_emul_listener l = {.field = trigger_field, .frame = trigger_frame};

	k_timer_init(&abort_timer, abort_timer_fn, NULL);
	k_work_init_delayable(&abort_work, abort_work_fn);
	for (int isr = 0; isr <= 1; isr++) {
		struct st25r3916_emul_air_event rats;
		int64_t took;
		uint32_t i;

		abort_isr = isr != 0;
		abort_armed = false;
		abort_in_isr = !abort_isr;
		abort_delay_ms = 30;
		st25r3916_emul_air_clear(test_emul);
		iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
		iso_cfg[0].ats.sfgi = 10;
		zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
		test_start();
		test_wait(TEST_EVENT_TIMEOUT, -ECANCELED);
		took = test_now_us();
		zassert_equal(abort_in_isr, abort_isr, "abort() context");
		i = find_frame(0, 0xE0, 2);
		zassert_not_equal(i, UINT32_MAX);
		rats = test_air(i);
		zassert_equal(rats.outcome, ST25R3916_EMUL_AIR_RX, "the ATS came");
		/* The abort was armed when RATS went on air. */
		took -= rats.start_us;
		zassert_true(took < iso_fc_us_floor(DOC_SFGT_FC(10)) / 2,
			     "returned %lld us after RATS", took);
		zassert_true(took >= abort_delay_ms * 1000 - test_tick_us(),
			     "returned %lld us after RATS, before the abort", took);
		zassert_equal(iso_air_frames(i + 1), 0, "a frame after the ATS");
		zassert_true(st25r3916_emul_field_is_on(test_emul));
		test_stop();
		test_expect_idle_power();
		st25r3916_emul_listeners_clear(test_emul);
		test_settle();
	}
}

/*
 * The calls of digital_isodep.h directly, on a card selected by
 * activity_nfca.h, for the return codes each header lists.
 */
ZTEST_SUITE(digital_isodep_direct, NULL, NULL, iso_before_any, iso_after, NULL);

static atomic_t no_cancel = ATOMIC_INIT(0);
static atomic_t cancelled = ATOMIC_INIT(1);
static K_SEM_DEFINE(wake, 0, 1);
static uint8_t buf[NFCS_DIG_ISODEP_BUF_SIZE];

static uint32_t rf_count(void)
{
	return st25r3916_emul_rf_frame_count(test_emul);
}

/*
 * Field reset, then one card found by Collision Resolution, which leaves it
 * asleep (activity_nfca.h, nfcs_act_nfca_resolve(): every end but the limit),
 * and selected by Device Activation from SLEEP_A (ALL_REQ, SEL_REQ; Activity
 * 2.3 Reqs 9.4.4.1, 9.4.4.4, 9.4.4.7), into ACTIVE_A*, where RATS is taken
 * (Activity 2.3 Req 6.6.1.3).
 */
static void select_card(void)
{
	struct nfcs_act_nfca_device devs[NFCS_ACT_NFCA_DEVICES_LIMIT];
	uint8_t count = 0;
	bool complete = false;

	test_chip_down();
	k_sleep(K_USEC(DOC_FIELD_OFF_US));
	test_chip_up();
	zassert_ok(nfcs_act_nfca_detect(test_rf, &no_cancel));
	zassert_ok(nfcs_act_nfca_resolve(test_rf, &no_cancel, devs, &count, &complete));
	zassert_equal(count, 1);
	zassert_true(complete);
	zassert_true(devs[0].asleep, "not asleep after Symbol 22");
	zassert_true(nfcs_dig_isodep_sel_res(devs[0].sel_res));
	zassert_ok(nfcs_act_nfca_activate(test_rf, &no_cancel, &devs[0]));
	zassert_equal(nfca_card_state(&iso_cards[0].card), NFCA_CARD_ACTIVE);
}

static int activate(struct nfcs_dig_isodep *s)
{
	return nfcs_dig_isodep_activate(test_rf, &no_cancel, &wake, s, buf, sizeof(buf));
}

/* 0: the session from the ATS (fwt_fc, fsc, bn 0, Req 16.2.4.1); errors leave it untouched. */
DTEST(digital_isodep_direct, test_activate_codes)
{
	struct nfcs_dig_isodep s;
	struct isodep_card_fault f = {.on = ISODEP_CARD_ON_ATS};
	uint32_t n;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	iso_cfg[0].ats.fsci = 5;
	iso_cfg[0].ats.fwi = 9;
	select_card();
	memset(&s, 0xEE, sizeof(s));
	zassert_ok(activate(&s));
	zassert_equal(s.fwt_fc, DOC_FWT_FC(9));
	zassert_equal(s.fsc, 64);
	zassert_equal(s.bn, 0);

	static const struct {
		uint32_t flags;
		int code;
	} cases[] = {
		{ISODEP_CARD_F_SILENT, -ETIMEDOUT},
		{ISODEP_CARD_F_CRC, -EBADMSG},
		{ISODEP_CARD_F_PARITY, -EBADMSG},
		/* 3 bytes and 4 bits: KNOWN DEPARTURE from Req 4.1.1.1 (EMD, digital_isodep.h). */
		{ISODEP_CARD_F_SHORT, -EBADMSG},
		{ISODEP_CARD_F_LONG, -EPROTO},
	};
	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		f.flags = cases[k].flags;
		f.cut_bytes = 3;
		f.cut_bits = 4;
		f.extra = 1;
		iso_fault(0, &f);
		select_card();
		memset(&s, 0xEE, sizeof(s));
		n = rf_count();
		zassert_equal(activate(&s), cases[k].code, "fault %x", cases[k].flags);
		zassert_equal(rf_count(), n + 1, "RATS sent once");
		zassert_equal(s.fsc, 0xEEEE, "session written on an error");
	}
	/* TL wrong: -EPROTO. */
	iso_cfg[0].ats.tl_delta = 1;
	select_card();
	zassert_equal(activate(&s), -EPROTO);
	iso_cfg[0].ats.tl_delta = 0;
	/* Longer than FSD: the chip's -EMSGSIZE is -EPROTO. */
	iso_cfg[0].ats.use_raw = true;
	iso_cfg[0].ats.raw_len = 255;
	memset(iso_cfg[0].ats.raw, 0, 255);
	iso_cfg[0].ats.raw[0] = 255;
	select_card();
	zassert_equal(activate(&s), -EPROTO);
	iso_cfg[0].ats.use_raw = false;
	/* Chip errors. */
	select_card();
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(activate(&s), -EIO);
	/* Nothing sent: a small buffer, a cancel. */
	select_card();
	n = rf_count();
	zassert_equal(nfcs_dig_isodep_activate(test_rf, &no_cancel, &wake, &s, buf,
					       NFCS_DIG_ISODEP_BUF_SIZE - 1),
		      -EINVAL);
	zassert_equal(nfcs_dig_isodep_activate(test_rf, &cancelled, &wake, &s, buf, sizeof(buf)),
		      -ECANCELED);
	zassert_equal(rf_count(), n, "a frame was sent");
	zassert_ok(activate(&s), "the card is still waiting for RATS");
}

/* The cancel flag a listener sets when RATS goes on air, so that it is set during the frame. */
static atomic_t rats_cancel = ATOMIC_INIT(0);

static bool rats_cancel_frame(void *ctx, const struct st25r3916_emul_poll_frame *frame,
			      struct st25r3916_emul_listen_frame *answer)
{
	ARG_UNUSED(ctx);
	ARG_UNUSED(answer);
	if (frame->bits == 32 && frame->data[0] == 0xE0) {
		atomic_set(&rats_cancel, 1);
	}

	return false;
}

/*
 * A cancel that comes while RATS is on air, so after the check before the
 * frame: the ATS comes, and the SFGT sleep ends with -ECANCELED, both as a
 * busy wait (SFGI 1, 660 us) and as a sleep on the semaphore (SFGI 4, 5.3 ms)
 * (digital_isodep.h, Sleeps: @p cancel read after every sleep). The session
 * is left untouched (nfcs_dig_isodep_activate(), step 5), and nothing follows
 * the ATS.
 */
DTEST(digital_isodep_direct, test_activate_cancel_in_rats)
{
	static const uint8_t sfgis[] = {1, 4};
	const struct st25r3916_emul_listener l = {.field = trigger_field,
						  .frame = rats_cancel_frame};

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	zassert_ok(st25r3916_emul_listener_add(test_emul, &l));
	for (size_t k = 0; k < ARRAY_SIZE(sfgis); k++) {
		struct nfcs_dig_isodep s;
		uint32_t n;

		iso_cfg[0].ats.sfgi = sfgis[k];
		select_card();
		atomic_set(&rats_cancel, 0);
		memset(&s, 0xEE, sizeof(s));
		n = rf_count();
		zassert_equal(nfcs_dig_isodep_activate(test_rf, &rats_cancel, &wake, &s, buf,
						       sizeof(buf)),
			      -ECANCELED, "SFGI %u", sfgis[k]);
		zassert_equal(rf_count(), n + 1, "SFGI %u: RATS only", sfgis[k]);
		zassert_equal(iso_stats(0)->rats, k + 1, "SFGI %u: the card took RATS", sfgis[k]);
		zassert_equal(s.fsc, 0xEEEE, "SFGI %u: fsc written on a cancel", sfgis[k]);
		zassert_equal(s.bn, 0xEE, "SFGI %u: bn written on a cancel", sfgis[k]);
		zassert_equal(s.fwt_fc, 0xEEEEEEEE, "SFGI %u: fwt_fc written on a cancel",
			      sfgis[k]);
	}
}

/*
 * An S(DESELECT) response longer than FSD (the request, 254 bytes more and
 * CRC_A: 257 bytes) is a Syntax Error (Req 14.6.1.4): -EPROTO, not the
 * chip's -EMSGSIZE (digital_isodep.h, nfcs_dig_isodep_deselect()).
 */
DTEST(digital_isodep_direct, test_deselect_longer_than_fsd)
{
	const struct isodep_card_fault f = {
		.on = ISODEP_CARD_ON_DESELECT, .flags = ISODEP_CARD_F_LONG, .extra = 254};
	struct nfcs_dig_isodep s;
	uint32_t n;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	select_card();
	zassert_ok(activate(&s));
	iso_fault(0, &f);
	n = rf_count();
	zassert_equal(nfcs_dig_isodep_deselect(test_rf, &no_cancel, buf, sizeof(buf)), -EPROTO);
	zassert_equal(rf_count(), n + 1, "sent once");
	zassert_equal(iso_stats(0)->deselects, 1);
}

/*
 * nfcs_dig_isodep_deselect(): one C2h with the wait of
 * NFCS_DIG_ISODEP_DESELECT_WAIT_FC (FWT_ISODEP,DEACTIVATION, Reqs 16.2.7.3
 * and 16.2.7.7), never again (nISODEP,RETRY,DESELECT = 0, CHOSEN within Table
 * 116); 0 on S(DESELECT) back, the card in SLEEP_A; each error code (Reqs
 * 16.2.7.5 to 16.2.7.7). A response with a DID field naming DID 0 is the
 * response (Reqs 16.1.2.5, 16.1.2.12); another DID, or a wrong Fixed Value
 * of Table 77, is a Syntax Error (Req 1.9.3.4).
 */
DTEST(digital_isodep_direct, test_deselect_codes)
{
	static const struct {
		uint32_t flags;
		/* The PCB for ISODEP_CARD_F_PCB, the DID field for ISODEP_CARD_F_DID. */
		uint8_t pcb;
		int code;
	} cases[] = {
		{0, 0, 0},
		{ISODEP_CARD_F_SILENT, 0, -ETIMEDOUT},
		{ISODEP_CARD_F_CRC, 0, -EBADMSG},
		/* 1 byte: KNOWN DEPARTURE from Req 4.1.1.1 (EMD, digital_isodep.h). */
		{ISODEP_CARD_F_SHORT, 0, -EBADMSG},
		{ISODEP_CARD_F_I_BLOCK, 0, -EPROTO},
		{ISODEP_CARD_F_RACK, 0, -EPROTO},
		{ISODEP_CARD_F_PCB, 0xF2, -EPROTO},
		{ISODEP_CARD_F_PCB, 0xCA, -EPROTO},
		{ISODEP_CARD_F_PCB, 0xC0, -EPROTO},
		{ISODEP_CARD_F_PCB, 0xC3, -EPROTO},
		{ISODEP_CARD_F_PCB, 0xC6, -EPROTO},
		{ISODEP_CARD_F_DID, 0x00, 0},
		{ISODEP_CARD_F_DID, 0xC0, 0},
		{ISODEP_CARD_F_DID, 0x01, -EPROTO},
		{ISODEP_CARD_F_DID, 0x10, -EPROTO},
		{ISODEP_CARD_F_LONG, 0, -EPROTO},
	};
	struct nfcs_dig_isodep s;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_DESELECT,
						    .flags = cases[k].flags,
						    .pcb = cases[k].pcb,
						    .did = cases[k].pcb,
						    .extra = 1,
						    .cut_bytes = 1};
		struct st25r3916_emul_air_event ev;
		uint32_t mark;
		uint32_t before = iso_stats(0)->deselects;

		select_card();
		zassert_ok(activate(&s));
		iso_fault(0, &f);
		mark = test_air_count();
		zassert_equal(nfcs_dig_isodep_deselect(test_rf, &no_cancel, buf, sizeof(buf)),
			      cases[k].code, "case %u", (unsigned int)k);
		zassert_equal(iso_air_frames(mark), 1, "case %u: sent once", (unsigned int)k);
		ev = test_air(iso_air_frame(mark, 0));
		zassert_equal(ev.len, 1);
		zassert_equal(ev.bytes[0], 0xC2);
		zassert_true(ev.tx_crc);
		zassert_equal(ev.nrt_fc, iso_chip_nrt(TEST_ISO_DESELECT_WAIT_FC));
		iso_expect_mask(&ev, iso_last_bit((const uint8_t[]){0xC2}, 1));
		zassert_equal(iso_stats(0)->deselects, before + 1);
		zassert_equal(nfca_card_state(&iso_cards[0].card), NFCA_CARD_SLEEP,
			      "the card in SLEEP_A");
	}
	select_card();
	zassert_ok(activate(&s));
	{
		uint32_t n = rf_count();

		zassert_equal(nfcs_dig_isodep_deselect(test_rf, &cancelled, buf, sizeof(buf)),
			      -ECANCELED);
		zassert_equal(nfcs_dig_isodep_deselect(test_rf, &no_cancel, buf,
						       NFCS_DIG_ISODEP_BUF_SIZE - 1),
			      -EINVAL);
		zassert_equal(rf_count(), n, "a frame was sent");
	}
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(nfcs_dig_isodep_deselect(test_rf, &no_cancel, buf, sizeof(buf)), -EIO);
}

/*
 * The S(DESELECT) response at the edges of FWT_ISODEP,DEACTIVATION (Digital
 * 2.3 Reqs 16.2.7.3 and 16.2.7.7, Table 116): 2000/fc before it, where the
 * reader SHALL still wait, it is taken (0); 4 bd after it, past the Timeout
 * Error point and past the chip's start of counting at the end of its EoF
 * (at most 320/fc after the last pause), it is not (-ETIMEDOUT), and the
 * request is not sent again; the chip's timer holds the wait plus its
 * detection delay (test_chip_nrt()). Catches a wait shorter than the
 * document's, or one with a margin added past it.
 */
DTEST(digital_isodep_direct, test_deselect_window_edges)
{
	static const struct {
		uint32_t delay_fc;
		int code;
	} cases[] = {
		{DOC_FWT_DEACT_FC - 2000U, 0},
		{DOC_FWT_DEACT_FC + 4U * DOC_BD_FC, -ETIMEDOUT},
	};
	struct nfcs_dig_isodep s;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	for (size_t k = 0; k < ARRAY_SIZE(cases); k++) {
		struct st25r3916_emul_air_event ev;
		uint32_t mark;
		uint8_t outcome;

		iso_cfg[0].deselect_delay_fc = cases[k].delay_fc;
		select_card();
		zassert_ok(activate(&s));
		mark = test_air_count();
		zassert_equal(nfcs_dig_isodep_deselect(test_rf, &no_cancel, buf, sizeof(buf)),
			      cases[k].code, "reading %d, response %u fc after S(DESELECT)",
			      CONFIG_TEST_EOF_READING, cases[k].delay_fc);
		zassert_equal(iso_air_frames(mark), 1, "case %u: sent once", (unsigned int)k);
		ev = test_air(iso_air_frame(mark, 0));
		zassert_equal(ev.nrt_fc, iso_chip_nrt(DOC_FWT_DEACT_FC));
		outcome = ST25R3916_EMUL_AIR_NRE;
		if (cases[k].code == 0) {
			outcome = ST25R3916_EMUL_AIR_RX;
		}
		zassert_equal(ev.outcome, outcome, "case %u", (unsigned int)k);
	}
}

/* nfcs_dig_isodep_exchange(): the checks before anything is sent. */
DTEST(digital_isodep_direct, test_exchange_checks)
{
	static uint8_t cmd[NFCS_DIG_ISODEP_MAX_XFER + 1];
	struct nfcs_dig_isodep s;
	uint8_t rx[8];
	struct nfcs_xfer x = {.tx = cmd, .tx_len = 1, .rx = rx, .rx_cap = 8, .timeout = K_MSEC(50)};
	uint32_t n;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	select_card();
	zassert_ok(activate(&s));
	n = rf_count();
	x.flags = NFCS_XFER_NO_RX;
	zassert_equal(nfcs_dig_isodep_exchange(test_rf, &no_cancel, &s, &x, buf, sizeof(buf)),
		      -EINVAL, "NO_RX");
	x.flags = 0;
	x.tx_len = sizeof(cmd);
	zassert_equal(nfcs_dig_isodep_exchange(test_rf, &no_cancel, &s, &x, buf, sizeof(buf)),
		      -EMSGSIZE, "513 bytes");
	x.tx_len = 1;
	zassert_equal(nfcs_dig_isodep_exchange(test_rf, &no_cancel, &s, &x, buf,
					       NFCS_DIG_ISODEP_BUF_SIZE - 1),
		      -EINVAL, "small buffer");
	zassert_equal(nfcs_dig_isodep_exchange(test_rf, &cancelled, &s, &x, buf, sizeof(buf)),
		      -ECANCELED);
	zassert_equal(rf_count(), n, "a frame was sent");
	zassert_equal(s.bn, 0, "bn changed");
	/* In step: the next exchange works, its first block carries bn 0. */
	x.tx_len = NFCS_DIG_ISODEP_MAX_XFER;
	x.rx = buf + 0;
	{
		static uint8_t big_rx[NFCS_DIG_ISODEP_MAX_XFER];

		memset(cmd, 0x42, sizeof(cmd));
		x.rx = big_rx;
		x.rx_cap = sizeof(big_rx);
		x.timeout = K_SECONDS(2);
		zassert_ok(nfcs_dig_isodep_exchange(test_rf, &no_cancel, &s, &x, buf, sizeof(buf)));
		zassert_equal(x.rx_len, NFCS_DIG_ISODEP_MAX_XFER);
		zassert_mem_equal(big_rx, cmd, NFCS_DIG_ISODEP_MAX_XFER);
		zassert_equal(iso_log_at(0, 2)->bytes[0], 0x12, "first block I(0) chaining");
	}
}

/* Sets the cancel flag of a direct exchange from a k_timer expiry, during a long wait. */
static atomic_t mid_cancel = ATOMIC_INIT(0);
static struct k_timer mid_cancel_timer;

static void mid_cancel_fn(struct k_timer *t)
{
	ARG_UNUSED(t);
	atomic_set(&mid_cancel, 1);
}

/* One direct exchange of a one-byte command, @p timeout, cancel flag @p cancel. */
static int direct_xchg(struct nfcs_dig_isodep *s, const atomic_t *cancel, uint8_t b, size_t len,
		       k_timeout_t timeout)
{
	static uint8_t cmd[NFCS_DIG_ISODEP_MAX_XFER + 1];
	static uint8_t rx[300];
	struct nfcs_xfer x = {
		.tx = cmd, .tx_len = len, .rx = rx, .rx_cap = sizeof(rx), .timeout = timeout};
	int ret;

	memset(cmd, b, sizeof(cmd));
	ret = nfcs_dig_isodep_exchange(test_rf, cancel, s, &x, buf, sizeof(buf));
	if (ret == 0) {
		zassert_equal(x.rx_len, len);
		zassert_equal(rx[0], b, "the answer of another command");
	}

	return ret;
}

/*
 * nfcs_dig_isodep_exchange(), Session (digital_isodep.h): once a frame
 * of the call has gone out, every code but 0 and -EMSGSIZE makes the
 * session dead (s.dead); the next call returns -EPROTO and sends nothing;
 * nfcs_dig_isodep_deselect() still sends S(DESELECT) once; the next
 * activation clears it. Here after -ETIMEDOUT, -EBADMSG, -EPROTO, after the
 * chip's -EIO on the second block of a chain, and after a cancel set during
 * the first block's wait. A cancel found before the first frame, and the
 * checks, leave the session as it was.
 */
DTEST(digital_isodep_direct, test_exchange_session_end)
{
	static const struct {
		const char *what;
		uint32_t flags;
		int code;
	} air[] = {
		{"Timeout Errors", ISODEP_CARD_F_SILENT, -ETIMEDOUT},
		{"Transmission Errors", ISODEP_CARD_F_CRC, -EBADMSG},
		{"Protocol Error", ISODEP_CARD_F_RNAK, -EPROTO},
	};
	struct nfcs_dig_isodep s;
	uint32_t n;

	iso_card_add(0, id4, sizeof(id4), DOC_SEL_RES_T4A);
	for (size_t k = 0; k < ARRAY_SIZE(air) + 2; k++) {
		/* Four answers lost or damaged: the I-block's and three R(NAK)s'. */
		const char *what = k < ARRAY_SIZE(air) ? air[k].what : k == 3 ? "-EIO" : "cancel";
		int want = k < ARRAY_SIZE(air) ? air[k].code : k == 3 ? -EIO : -ECANCELED;
		const atomic_t *cancel = &no_cancel;
		size_t len = 1;
		int ret;

		iso_fault(0, &(const struct isodep_card_fault){0});
		select_card();
		zassert_ok(activate(&s));
		zassert_false(s.dead, "%s: a new session is dead", what);
		if (k < ARRAY_SIZE(air)) {
			const struct isodep_card_fault f = {
				.on = ISODEP_CARD_ON_BLOCK, .flags = air[k].flags, .count = 4};

			iso_fault(0, &f);
		} else if (k == 3) {
			st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 1, 1);
			len = 300;
		} else {
			const struct isodep_card_fault f = {.on = ISODEP_CARD_ON_BLOCK,
							    .flags = ISODEP_CARD_F_SILENT,
							    .count = 4};

			iso_fault(0, &f);
			atomic_set(&mid_cancel, 0);
			k_timer_init(&mid_cancel_timer, mid_cancel_fn, NULL);
			k_timer_start(&mid_cancel_timer, K_MSEC(5), K_NO_WAIT);
			cancel = &mid_cancel;
		}
		n = rf_count();
		ret = direct_xchg(&s, cancel, 0x71, len, K_SECONDS(1));
		zassert_equal(ret, want, "%s: %d", what, ret);
		zassert_true(rf_count() > n, "%s: nothing went out", what);
		zassert_true(s.dead, "%s: the session is not dead", what);
		st25r3916_emul_fail_cmd(test_emul, 0, 0, 0);
		n = rf_count();
		zassert_equal(direct_xchg(&s, &no_cancel, 0x72, 1, K_SECONDS(1)), -EPROTO, "%s",
			      what);
		zassert_equal(direct_xchg(&s, &no_cancel, 0x73, 300, K_SECONDS(1)), -EPROTO, "%s",
			      what);
		zassert_equal(rf_count(), n, "%s: a frame on a dead session", what);
		zassert_ok(nfcs_dig_isodep_deselect(test_rf, &no_cancel, buf, sizeof(buf)), "%s",
			   what);
		zassert_equal(rf_count(), n + 1, "%s: S(DESELECT) once", what);
	}

	/*
	 * The checks come before the dead session in their stated order: a
	 * command too long is -EMSGSIZE on a dead session too. The chip's -EIO
	 * on the very first frame counts as a frame gone out (Session: the line
	 * is the call of nfcs_dig_nfca_frame()), so the session is dead.
	 */
	select_card();
	zassert_ok(activate(&s));
	st25r3916_emul_fail_cmd(test_emul, ST25R3916_CMD_TRANSMIT_WITH_CRC, 0, 1);
	zassert_equal(direct_xchg(&s, &no_cancel, 0x76, 1, K_SECONDS(1)), -EIO);
	st25r3916_emul_fail_cmd(test_emul, 0, 0, 0);
	zassert_true(s.dead, "-EIO on the first frame left the session alive");
	n = rf_count();
	zassert_equal(direct_xchg(&s, &no_cancel, 0x77, NFCS_DIG_ISODEP_MAX_XFER + 1, K_SECONDS(1)),
		      -EMSGSIZE, "the length check comes first");
	zassert_equal(direct_xchg(&s, &cancelled, 0x77, 1, K_SECONDS(1)), -ECANCELED,
		      "the cancel check comes before the dead session");
	zassert_equal(direct_xchg(&s, &no_cancel, 0x77, 1, K_SECONDS(1)), -EPROTO);
	zassert_equal(rf_count(), n);

	/* A cancel before the first frame and the checks: nothing sent, the session kept. */
	select_card();
	zassert_ok(activate(&s));
	n = rf_count();
	zassert_equal(direct_xchg(&s, &cancelled, 0x74, 1, K_SECONDS(1)), -ECANCELED);
	zassert_equal(direct_xchg(&s, &no_cancel, 0x74, NFCS_DIG_ISODEP_MAX_XFER + 1, K_SECONDS(1)),
		      -EMSGSIZE);
	zassert_equal(rf_count(), n);
	zassert_false(s.dead);
	zassert_ok(direct_xchg(&s, &no_cancel, 0x75, 1, K_SECONDS(1)));
}
