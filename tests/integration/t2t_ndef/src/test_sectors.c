/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 2 Tag Operation 1.1 (T2TOP, 2011-05-31) sections 2, 5.3, 6.1 and
 *          Appendix D; NFC Forum Digital Protocol 2.3 (2021-08-03) Req 12.6.1.2 and its NOTE,
 *          Table 109; NFC Forum Digital Protocol 1.0 (2010-11-17) Req 9.8.3.3 and Table 118;
 *          include/nfc_stack/rw.h (the contract under test)
 */

/*
 * A tag whose data go beyond its first 1024 bytes, read and written from
 * the public calls down to the card's memory: SECTOR SELECT on air, the
 * return to sector 0, and its failure replacing the result (rw.h,
 * "Sectors, on a Type 2 tag").
 */

#include <string.h>

#include "itest.h"

/* SECTOR SELECT packet 1: C2h FFh; packet 2: 4 bytes. T2TOP Table 5. */
#define DOC_SS          0xC2U
#define DOC_SS_2        0xFFU
/* Packet 2 bytes 2 to 4: RFU, set to 00h. T2TOP RQ_T2T_CSE_017. */
#define DOC_SS2_RFU     0x00U
/* fc, 13.56 MHz (Digital 2.3 section 3.1), in carrier periods per second. */
#define DOC_FC_HZ       13560000U
/*
 * The window for packet 2's answer (rw.h, "How long an NDEF call takes"):
 * the tag layer's timeout of 21 ms, which Zephyr rounds up to whole system
 * ticks (30 ms at 100 Hz), and the backend's own of 271200 fc (20 ms, whole
 * ticks at 100 Hz, 1 kHz and 10 kHz); each at least that long and at most
 * one tick longer. Both longer than PAT_T2T,SL,MAX (1 ms, Digital 1.0
 * Table 118), the stated departure from Req 9.8.3.3.
 */
#define DOC_SEL2_TAG_MS 21U
#define DOC_SEL2_OWN_FC 271200U

static struct img im;
static struct exp_writes xw;
static uint8_t buf[2100];
static uint8_t wmsg[2100];

/* CC2 FFh and four reserved areas of 256 bytes at 512, 1024, 1536, 2048: B = 769 (t2t.h). */
static void build_max(uint16_t n, uint8_t lf)
{
	img_start(&im, 0xFF);
	for (uint8_t p = 1U; p <= 4U; p++) {
		/* Memory Control V0 = PageAddr p, offset 0; V1 = 00h, 256 bytes; V2 = 2^9. */
		img_ctrl(&im, 0x02, (uint8_t)(p << 4), 0x00, 0x09, (uint32_t)p * 512U, 256U);
	}
	img_ndef(&im, lf, n, NULL);
	if (im.t + 1U + lf + n < im.d) {
		t2t_tlvs_byte(&im.s, DOC_TERMINATOR);
	}
	/* Room for the READ of block 768, which brings B = 769 (t2t.h "READs"). */
	im.blocks = 772U;
	img_commit(&im);
}

struct air_counts {
	uint32_t ss1;
	uint32_t ss2;
	uint32_t recoveries;
};

/* System ticks in carrier periods, rounded up. */
static uint64_t ticks_fc(uint64_t ticks)
{
	return DIV_ROUND_UP(ticks * DOC_FC_HZ, CONFIG_SYS_CLOCK_TICKS_PER_SEC);
}

/*
 * A packet 2's window as the chip was loaded with it: at least @p fc and the
 * chip's start-detection delay, at most one tick more than @p fc rounded up
 * to whole ticks, that delay and one step of the No-response timer (64/fc;
 * rw.h, "How long an NDEF call takes").
 */
static void expect_window(const struct st25r3916_emul_air_event *ev, uint32_t k, uint64_t fc)
{
	uint64_t ticks = DIV_ROUND_UP(fc * CONFIG_SYS_CLOCK_TICKS_PER_SEC, DOC_FC_HZ);

	zassert_true(ev->nrt_fc >= fc + DOC_RX_START_DETECT_FC, "frame %u: packet 2 window %u fc",
		     k, ev->nrt_fc);
	zassert_true(ev->nrt_fc <= ticks_fc(ticks + 1U) + DOC_RX_START_DETECT_FC + 64U,
		     "frame %u: packet 2 window %u fc", k, ev->nrt_fc);
}

/*
 * Every frame since it_air_begin() is a READ, a WRITE, SECTOR SELECT packet
 * 1, a packet 2 right after a packet 1, or a recovery's ALL_REQ and SEL_REQ
 * (digital_backend.h, exchange()); FDT_A,POLL,MIN between frames (Digital
 * 2.3 Table 109); the field stays on; every packet 2 is SecNo and three bytes
 * 00h (T2TOP Table 5), and its answer is looked for during the window of
 * expect_window(): the tag layer's 21 ms in whole ticks, or for the
 * selection the backend makes after the recovery of a READ or WRITE, its
 * own 20 ms.
 */
static struct air_counts check_air(void)
{
	uint64_t tag_fc = ticks_fc(
		DIV_ROUND_UP((uint64_t)DOC_SEL2_TAG_MS * CONFIG_SYS_CLOCK_TICKS_PER_SEC, 1000U));
	struct air_counts c = {0};
	struct st25r3916_emul_air_event prev = {0};
	bool have_prev = false;
	/* The last command was a READ or WRITE; the selection on air is the backend's. */
	bool after_rw = false;
	bool own = false;

	for (uint32_t k = 0; k < st25r3916_emul_air_count(it_emul); k++) {
		struct st25r3916_emul_air_event ev;

		zassert_ok(st25r3916_emul_air_get(it_emul, k, &ev));
		zassert_equal(ev.kind, ST25R3916_EMUL_AIR_FRAME, "event %u: the field changed", k);
		if (have_prev) {
			zassert_true(ev.start_us - prev.end_us >= DOC_FDT_POLL_US,
				     "frame %u: %lld us after the previous one", k,
				     ev.start_us - prev.end_us);
		}
		if (ev.cmd == ST25R3916_CMD_TRANSMIT_WUPA) {
			c.recoveries++;
			own = after_rw;
		} else if (ev.len == 7 && ev.bytes[1] == 0x70) {
			/* SEL_REQ of a recovery. Digital 2.3 Table 18. */
		} else if (ev.len == 2 && ev.bytes[0] == DOC_SS && ev.bytes[1] == DOC_SS_2) {
			c.ss1++;
			after_rw = false;
		} else if (ev.len == 4) {
			zassert_true(have_prev && prev.len == 2 && prev.bytes[0] == DOC_SS,
				     "frame %u: a 4-byte frame not after packet 1", k);
			zassert_true(ev.bytes[1] == DOC_SS2_RFU && ev.bytes[2] == DOC_SS2_RFU &&
					     ev.bytes[3] == DOC_SS2_RFU,
				     "frame %u: packet 2 %02x %02x %02x %02x", k, ev.bytes[0],
				     ev.bytes[1], ev.bytes[2], ev.bytes[3]);
			expect_window(&ev, k, own ? DOC_SEL2_OWN_FC : tag_fc);
			own = false;
			c.ss2++;
		} else {
			zassert_true((ev.len == DOC_READ_LEN && ev.bytes[0] == DOC_READ) ||
					     (ev.len == DOC_WRITE_LEN && ev.bytes[0] == DOC_WRITE),
				     "frame %u: %u bytes, %02x", k, ev.len, ev.bytes[0]);
			after_rw = true;
			own = false;
		}
		prev = ev;
		have_prev = true;
	}

	return c;
}

/* Read the message into buf; returns the code, *len the length. */
static int read_ndef(size_t *len)
{
	*len = 0;
	memset(buf, 0xA5, sizeof(buf));

	return nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), len);
}

static void expect_message(size_t len)
{
	zassert_equal(len, im.n, "%zu bytes, expected %u", len, im.n);
	for (size_t k = 0; k < im.n; k++) {
		zassert_equal(buf[k], msg_pattern(k), "byte %zu", k);
	}
}

/*
 * The largest layout (t2t.h, B = 769), its message in all four sectors,
 * read: sectors 1, 2 and 3 selected on the way, sector 0 again at the end,
 * and no recovery. The card's memory is unchanged.
 */
ZTEST(it_sectors, test_read_four_sectors)
{
	struct air_counts c;
	size_t len;

	build_max(2016U, 3U);
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	zassert_ok(read_ndef(&len));
	expect_message(len);
	c = check_air();
	zassert_equal(c.ss1, 4, "%u packets 1", c.ss1);
	zassert_equal(c.ss2, 4);
	zassert_equal(c.recoveries, 0);
	zassert_equal(tag.sector, 0, "left in sector %u", tag.sector);
	zassert_equal(tag.bad_cmds, 0);
	zassert_mem_equal(tag.mem, pristine.mem, sizeof(tag.mem));
	it_stop_idle();
}

/*
 * The same layout written with a message to its last data byte: the WRITEs
 * the tag layer's procedure gives (oracle_write(), t2t.h), each carried out
 * in its block's sector, the card holding the new message and nothing else
 * changed; then read back.
 */
ZTEST(it_sectors, test_write_four_sectors)
{
	size_t len;

	build_max(0U, 1U);
	for (size_t k = 0; k < 2016U; k++) {
		wmsg[k] = (uint8_t)(0x29U + k * 5U + (k >> 7));
	}
	oracle_write(&pristine, &im, wmsg, 2016U, &xw);
	it_card_add(0, it_id1, sizeof(it_id1), &tag);
	it_start();
	(void)it_find(it_id1, sizeof(it_id1));
	it_air_begin();
	zassert_ok(nfcs_rw_write_ndef(&it_stack, wmsg, 2016U));
	/* About 1000 frames: more than the emulator's air log holds, so the tag model's counts. */
	zassert_true(tag.sel2s >= 4U, "%u packets 2", tag.sel2s);
	zassert_equal(tag.bad_cmds, 0);
	check_write_log(&tag, &xw);
	zassert_equal(tag.sector, 0);

	zassert_ok(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len));
	zassert_equal(len, 2016U);
	zassert_mem_equal(buf, wmsg, 2016U);
	it_stop_idle();
}

/*
 * rw.h, "Sectors, on a Type 2 tag": when the selection of sector 0 before
 * the call returns fails, the call returns its code. The card answers the
 * return's packet 2 on all three tries (a NACK, which the backend takes as a
 * Protocol Error, recovers and returns as -EPROTO; the card falls back each
 * time, NOTE to Digital 2.3 Req 12.6.1.2): -EPROTO, though the whole message
 * was read. The next call reads it again and returns 0.
 */
ZTEST(it_sectors, test_the_failed_return_replaces_the_result)
{
	unsigned int sel2s;
	size_t len;

	build_max(1300U, 3U);
	it_card_add(0, it_id0, sizeof(it_id0), &tag);
	it_start();
	(void)it_find(it_id0, sizeof(it_id0));
	it_air_begin();
	zassert_ok(read_ndef(&len));
	sel2s = tag.sel2s;

	it_air_begin();
	tag.fault = (struct t2t_fault){.at = sel2s,
				       .on = T2T_ON_SEL2,
				       .kind = T2T_FAULT_ERRNO,
				       .ret = -EPROTO,
				       .count = 3U};
	zassert_equal(read_ndef(&len), -EPROTO);
	expect_message(len);
	zassert_equal(check_air().recoveries, 3);

	it_air_begin();
	zassert_ok(read_ndef(&len));
	expect_message(len);
	it_stop_idle();
}

/*
 * One refusal of a packet 2 on the way, under both readings of where the
 * tag is after it (t2t.h, "Selecting sector s"; t2t_tag.h assumption 13):
 * the card falls back and is activated in sector 0 (Digital 2.3, NOTE under
 * Req 12.6.1.2), or it stays active in its sector, so the backend's ALL_REQ
 * is OTHER to it (T2TOP Appendix D) and the next try finds it in IDLE. Both
 * give the message and leave the tag in sector 0.
 */
ZTEST(it_sectors, test_a_refused_packet_2_under_both_readings)
{
	for (int r = 0; r < 2; r++) {
		size_t len;

		st25r3916_emul_listeners_clear(it_emul);
		build_max(1300U, 3U);
		it_card_add(0, it_id0, sizeof(it_id0), &tag);
		if (r == 1) {
			it_cards[0].cfg.t2t_error_idle = false;
			tag.after = T2T_AFTER_STAYS;
		}
		it_start();
		(void)it_find(it_id0, sizeof(it_id0));
		it_air_begin();
		tag.fault = (struct t2t_fault){
			.at = 2U, .on = T2T_ON_SEL2, .kind = T2T_FAULT_ERRNO, .ret = -EPROTO};
		zassert_ok(read_ndef(&len), "reading %d", r);
		expect_message(len);
		(void)check_air();
		zassert_equal(tag.sector, 0, "reading %d: sector %u", r, tag.sector);
		it_stop_idle();
	}
}

/* The number, counted from 1, of the first READ (WRITE) of the log sent in sector 1 or above. */
static unsigned int first_beyond_sector_0(const struct t2t_tag *tg, bool write)
{
	unsigned int nth = 0U;

	for (unsigned int k = 0U; k < MIN(tg->exchanges, T2T_TAG_LOG_MAX); k++) {
		const struct t2t_log_entry *e = &tg->log[k];

		if (write ? t2t_log_is_write(e) : t2t_log_is_read(e)) {
			nth++;
			if (e->sector != 0U) {
				return nth;
			}
		}
	}
	zassert_unreachable("no %s beyond sector 0", write ? "WRITE" : "READ");

	return 0U;
}

/*
 * A READ, then a WRITE, in sector 1 that the tag does not answer, through the
 * whole stack: the card falls back (NOTE to Digital 2.3 Req 12.6.1.2), the
 * backend activates it again, selects sector 1 again with packet 1 and
 * packet 2 SecNo 01h and three bytes 00h, and sends the command once more
 * there (digital_backend.h, exchange()), so the call succeeds: the message
 * read whole, the message written read back. One recovery, one SECTOR
 * SELECT more than the clean call, and the tag in sector 0 at the end.
 * Under both readings of where the tag is after the fall (t2t_tag.h
 * assumption 13: sector 0, or its sector kept). The card and the tag model
 * take a packet 2 with an RFU byte other than 00h as OTHER (INFERRED,
 * nfca_card.h, t2t_tag.h assumption 11), so a backend whose selection sends one resends
 * into a tag in IDLE and the call fails. Catches a resend without the
 * selection, a selection of the wrong sector, and a malformed packet 2.
 */
ZTEST(it_sectors, test_a_read_and_a_write_recovered_in_sector_1)
{
	static const enum t2t_after afters[] = {T2T_AFTER_FALLS_BACK, T2T_AFTER_STAYS};

	for (size_t r = 0; r < ARRAY_SIZE(afters); r++) {
		struct air_counts clean;
		struct air_counts c;
		unsigned int nth;
		size_t len;

		/* No area, CC2 FFh: the message from ByteAddr 20 to 1069, into sector 1. */
		st25r3916_emul_listeners_clear(it_emul);
		img_start(&im, 0xFF);
		img_ndef(&im, 3U, 1050U, NULL);
		t2t_tlvs_byte(&im.s, DOC_TERMINATOR);
		img_commit(&im);
		tag.after = afters[r];
		it_card_add(0, it_id0, sizeof(it_id0), &tag);
		it_start();
		(void)it_find(it_id0, sizeof(it_id0));

		it_air_begin();
		t2t_tag_clear_log(&tag);
		zassert_ok(read_ndef(&len), "reading %zu", r);
		clean = check_air();
		nth = first_beyond_sector_0(&tag, false);
		it_air_begin();
		t2t_tag_clear_log(&tag);
		tag.fault = (struct t2t_fault){
			.at = nth, .on = T2T_ON_READ, .kind = T2T_FAULT_ERRNO, .ret = -ETIMEDOUT};
		zassert_ok(read_ndef(&len), "reading %zu", r);
		expect_message(len);
		c = check_air();
		zassert_equal(c.recoveries, 1, "reading %zu: %u recoveries", r, c.recoveries);
		zassert_equal(c.ss1, clean.ss1 + 1U, "reading %zu", r);
		zassert_equal(c.ss2, clean.ss2 + 1U, "reading %zu", r);
		zassert_equal(tag.sector, 0, "reading %zu: left in sector %u", r, tag.sector);
		zassert_equal(tag.bad_cmds, 0, "reading %zu", r);

		/* The same tag with an empty message, written with 1050 bytes. */
		img_start(&im, 0xFF);
		img_ndef(&im, 3U, 0U, NULL);
		img_commit(&im);
		tag.after = afters[r];
		tag.air = true;
		for (size_t k = 0; k < 1050U; k++) {
			wmsg[k] = (uint8_t)(0x47U + k * 3U + (k >> 6));
		}
		it_air_begin();
		zassert_ok(nfcs_rw_write_ndef(&it_stack, wmsg, 1050U), "reading %zu", r);
		clean = check_air();
		nth = first_beyond_sector_0(&tag, true);
		memcpy(tag.mem, pristine.mem, sizeof(tag.mem));
		t2t_tag_clear_log(&tag);
		it_air_begin();
		tag.fault = (struct t2t_fault){
			.at = nth, .on = T2T_ON_WRITE, .kind = T2T_FAULT_ERRNO, .ret = -ETIMEDOUT};
		zassert_ok(nfcs_rw_write_ndef(&it_stack, wmsg, 1050U), "reading %zu", r);
		c = check_air();
		zassert_equal(c.recoveries, 1, "reading %zu: %u recoveries", r, c.recoveries);
		zassert_equal(c.ss1, clean.ss1 + 1U, "reading %zu", r);
		zassert_equal(c.ss2, clean.ss2 + 1U, "reading %zu", r);
		zassert_equal(tag.sector, 0, "reading %zu", r);
		zassert_equal(tag.bad_cmds, 0, "reading %zu", r);
		zassert_ok(nfcs_rw_read_ndef(&it_stack, buf, sizeof(buf), &len));
		zassert_equal(len, 1050U);
		zassert_mem_equal(buf, wmsg, 1050U, "reading %zu", r);
		it_stop_idle();
	}
}

ZTEST_SUITE(it_sectors, NULL, NULL, it_before, it_after, NULL);
