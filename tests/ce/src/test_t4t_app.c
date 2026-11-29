/*
 * Copyright (c) 2026 zephyr-nfc-stack contributors
 * SPDX-License-Identifier: Apache-2.0
 * Sources: NFC Forum Type 4 Tag Operation 3.0 (2014-01-23) sections 4.2, 5.1, 5.1.2.1, 5.2 and
 *          5.5 (Tables 4, 8, 10 to 25, 28); ISO/IEC 7816-4:2020 sections 5.6, 11.3.2 and 11.3.3
 *          (Tables 6, 7)
 */

/* The NDEF Tag Application of the emulated Type 4 tag, one command APDU at a time. */

#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "t4t_poller.h"

#define CAP      40U
#define MLE      MIN(CONFIG_NFC_STACK_CE_T4T_APDU_MAX - 2, 255)
#define MLC      MIN(CONFIG_NFC_STACK_CE_T4T_APDU_MAX - 5, 255)
#define CC_FID   0xE103U
#define NDEF_FID 0xE104U

static uint8_t msg[CAP];
static size_t msg_len;
static uint8_t ro_msg[CAP];
static size_t ro_len;
NFCS_CE_T4T_DEFINE(app_tag, &t4p_id, msg, sizeof(msg), &msg_len, false);
NFCS_CE_T4T_DEFINE(app_ro_tag, &t4p_id, ro_msg, sizeof(ro_msg), &ro_len, true);

static struct t4p rd;
static uint8_t rsp[300];
static size_t rsp_len;

static void before(void *f)
{
	ce_before(f);
	for (size_t i = 0U; i < CAP; i++) {
		msg[i] = (uint8_t)(0x40U + i);
		ro_msg[i] = (uint8_t)(0x40U + i);
	}
	msg_len = 5U;
	ro_len = 5U;
}

static void start(const struct nfcs_ce_profile *p)
{
	t4p_start(&rd, &ce_stack, p);
	(void)t4p_rats(&rd, T4P_PARAM);
}

static uint16_t sw(const uint8_t *cmd, size_t len)
{
	return t4p_sw(&rd, cmd, len, rsp, sizeof(rsp), &rsp_len);
}

static uint16_t read_bin(uint16_t off, uint8_t le)
{
	uint8_t cmd[5] = {0x00, 0xB0, 0x00, 0x00, le};

	sys_put_be16(off, &cmd[2]);
	return sw(cmd, sizeof(cmd));
}

static uint16_t update(uint16_t off, const uint8_t *data, uint8_t n)
{
	uint8_t cmd[5 + 255];

	cmd[0] = 0x00;
	cmd[1] = 0xD6;
	sys_put_be16(off, &cmd[2]);
	cmd[4] = n;
	memcpy(&cmd[5], data, n);
	return sw(cmd, 5U + n);
}

static uint16_t select_fid(uint16_t fid)
{
	uint8_t cmd[7] = {0x00, 0xA4, 0x00, 0x0C, 0x02};

	sys_put_be16(fid, &cmd[5]);
	return sw(cmd, sizeof(cmd));
}

ZTEST(ce_t4t_app, test_the_cc_describes_the_ndef_file)
{
	const uint8_t want[15] = {
		0x00, 0x0F, 0x20, 0x00, MLE,      0x00, MLC,  0x04,
		0x06, 0xE1, 0x04, 0x00, CAP + 2U, 0x00, 0x00,
	};

	start(&app_tag);
	t4p_select(&rd, CC_FID);
	zassert_equal(read_bin(0U, 15U), 0x9000U);
	zassert_equal(rsp_len, 17U);
	zassert_mem_equal(rsp, want, sizeof(want));
}

ZTEST(ce_t4t_app, test_a_read_only_tag_says_so_in_its_cc)
{
	start(&app_ro_tag);
	t4p_select(&rd, CC_FID);
	zassert_equal(read_bin(0U, 15U), 0x9000U);
	zassert_equal(rsp[13], 0x00U, "read access");
	zassert_equal(rsp[14], 0xFFU, "write access");
}

ZTEST(ce_t4t_app, test_the_ndef_file_is_nlen_then_the_message)
{
	const uint8_t want[7] = {0x00, 0x05, 0x40, 0x41, 0x42, 0x43, 0x44};

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(read_bin(0U, 7U), 0x9000U);
	zassert_equal(rsp_len, 9U);
	zassert_mem_equal(rsp, want, sizeof(want));
	zassert_equal(read_bin(3U, 2U), 0x9000U);
	zassert_equal(rsp[0], 0x41U);
}

ZTEST(ce_t4t_app, test_a_read_returns_at_most_what_the_file_and_mle_hold)
{
	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	/* Le 00h asks for 256 bytes (T4TOP section 4.2.1). */
	zassert_equal(read_bin(0U, 0x00U), 0x9000U);
	zassert_equal(rsp_len, MIN(CAP + 2U, MLE) + 2U);
	zassert_equal(read_bin(CAP, 10U), 0x9000U);
	zassert_equal(rsp_len, 2U + 2U, "the last two bytes of the file");
}

ZTEST(ce_t4t_app, test_select_by_name_takes_p2_0c_and_no_le)
{
	const uint8_t sel[12] = {0x00, 0xA4, 0x04, 0x0C, 0x07, 0xD2,
				 0x76, 0x00, 0x00, 0x85, 0x01, 0x01};

	start(&app_tag);
	zassert_equal(sw(sel, sizeof(sel)), 0x9000U);
	zassert_equal(rsp_len, 2U, "no FCI");
	zassert_equal(select_fid(NDEF_FID), 0x9000U);
}

ZTEST(ce_t4t_app, test_another_application_is_not_found_and_the_selection_stays)
{
	const uint8_t v1[13] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
				0x00, 0x00, 0x85, 0x01, 0x00, 0x00};
	const uint8_t short_name[11] = {0x00, 0xA4, 0x04, 0x00, 0x05, 0xD2,
					0x76, 0x00, 0x00, 0x85, 0x00};

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(sw(v1, sizeof(v1)), 0x6A82U);
	zassert_equal(sw(short_name, sizeof(short_name)), 0x6A82U);
	zassert_equal(read_bin(0U, 2U), 0x9000U, "the NDEF file is still selected");
}

ZTEST(ce_t4t_app, test_a_file_is_found_only_in_the_application)
{
	start(&app_tag);
	zassert_equal(select_fid(CC_FID), 0x6A82U);
	t4p_select(&rd, CC_FID);
	zassert_equal(select_fid(0xE105U), 0x6A82U);
	zassert_equal(select_fid(0x3F00U), 0x6A82U);
	zassert_equal(read_bin(0U, 2U), 0x9000U, "the CC is still selected");
	zassert_equal(rsp[1], 0x0FU);
}

ZTEST(ce_t4t_app, test_a_file_select_with_p2_00_or_le_is_taken)
{
	const uint8_t p2_00[7] = {0x00, 0xA4, 0x00, 0x00, 0x02, 0xE1, 0x04};
	const uint8_t with_le[8] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x03, 0x00};

	start(&app_tag);
	t4p_select(&rd, CC_FID);
	zassert_equal(sw(p2_00, sizeof(p2_00)), 0x9000U);
	zassert_equal(sw(with_le, sizeof(with_le)), 0x9000U);
}

ZTEST(ce_t4t_app, test_other_select_parameters_are_6a86)
{
	const uint8_t p1_02[7] = {0x00, 0xA4, 0x02, 0x0C, 0x02, 0xE1, 0x04};
	const uint8_t p2_04[13] = {0x00, 0xA4, 0x04, 0x04, 0x07, 0xD2, 0x76,
				   0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

	start(&app_tag);
	zassert_equal(sw(p1_02, sizeof(p1_02)), 0x6A86U);
	zassert_equal(sw(p2_04, sizeof(p2_04)), 0x6A86U);
}

ZTEST(ce_t4t_app, test_read_or_update_with_no_file_selected_is_6986)
{
	const uint8_t b = 0x00;

	start(&app_tag);
	zassert_equal(read_bin(0U, 2U), 0x6986U);
	t4p_select(&rd, NDEF_FID);
	/* A select of the application again clears the file. */
	{
		const uint8_t app[13] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76,
					 0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

		zassert_equal(sw(app, sizeof(app)), 0x9000U);
	}
	zassert_equal(update(0U, &b, 1U), 0x6986U);
	zassert_equal(msg_len, 5U);
}

ZTEST(ce_t4t_app, test_offsets_outside_the_file_are_6b00)
{
	const uint8_t b = 0x00;

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(read_bin(CAP + 2U, 1U), 0x6B00U);
	zassert_equal(read_bin(0x8000U, 1U), 0x6B00U, "P1 b8 set");
	zassert_equal(update(CAP + 2U, &b, 1U), 0x6B00U);
	zassert_equal(update(0x8002U, &b, 1U), 0x6B00U);
	t4p_select(&rd, CC_FID);
	zassert_equal(read_bin(15U, 1U), 0x6B00U);
}

ZTEST(ce_t4t_app, test_updates_where_writing_is_not_allowed_are_6982)
{
	const uint8_t data[2] = {0x00, 0x00};

	start(&app_tag);
	t4p_select(&rd, CC_FID);
	zassert_equal(update(0U, data, 2U), 0x6982U);
	(void)nfcs_stop(&ce_stack);
	start(&app_ro_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(update(0U, data, 2U), 0x6982U);
	zassert_equal(ro_len, 5U, "NLEN changed");
}

ZTEST(ce_t4t_app, test_data_past_the_end_of_the_file_is_6a84)
{
	const uint8_t data[4] = {1, 2, 3, 4};

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(update(CAP - 1U, data, 4U), 0x6A84U);
	zassert_equal(msg[CAP - 3U], 0x40U + CAP - 3U, "changed");
	zassert_equal(update(CAP - 2U, data, 4U), 0x9000U, "up to the last byte");
	zassert_equal(msg[CAP - 1U], 4U);
}

ZTEST(ce_t4t_app, test_an_nlen_above_the_buffer_is_6a80_and_changes_nothing)
{
	const uint8_t too_long[4] = {0x00, CAP + 1U, 0xAA, 0xBB};
	const uint8_t fits[2] = {0x00, CAP};

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(update(0U, too_long, sizeof(too_long)), 0x6A80U);
	zassert_equal(msg_len, 5U);
	zassert_equal(msg[0], 0x40U, "the message changed");
	zassert_equal(update(0U, fits, sizeof(fits)), 0x9000U);
	zassert_equal(msg_len, CAP);
	zassert_equal(rd.written, 1U);
}

ZTEST(ce_t4t_app, test_class_and_instruction_refusals)
{
	const uint8_t cla[5] = {0x80, 0xB0, 0x00, 0x00, 0x02};
	const uint8_t ins[5] = {0x00, 0xB2, 0x00, 0x00, 0x02};

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(sw(cla, sizeof(cla)), 0x6E00U);
	zassert_equal(sw(ins, sizeof(ins)), 0x6D00U);
}

ZTEST(ce_t4t_app, test_lengths_that_do_not_match_are_6700)
{
	const uint8_t tiny[3] = {0x00, 0xB0, 0x00};
	const uint8_t read_no_le[4] = {0x00, 0xB0, 0x00, 0x00};
	const uint8_t read_lc[7] = {0x00, 0xB0, 0x00, 0x00, 0x01, 0x00, 0x02};
	const uint8_t upd_no_data[5] = {0x00, 0xD6, 0x00, 0x02, 0x01};
	const uint8_t upd_short[6] = {0x00, 0xD6, 0x00, 0x02, 0x02, 0x11};
	const uint8_t upd_le[8] = {0x00, 0xD6, 0x00, 0x02, 0x02, 0x11, 0x22, 0x00};
	const uint8_t upd_ext[8] = {0x00, 0xD6, 0x00, 0x02, 0x00, 0x00, 0x01, 0x11};
	const uint8_t sel_lc[6] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1};
	const uint8_t sel_no_lc[4] = {0x00, 0xA4, 0x00, 0x0C};
	const uint8_t sel_fid3[8] = {0x00, 0xA4, 0x00, 0x0C, 0x03, 0xE1, 0x03, 0x00};
	static uint8_t big[CONFIG_NFC_STACK_CE_T4T_APDU_MAX + 4];

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(sw(tiny, sizeof(tiny)), 0x6700U);
	zassert_equal(sw(read_no_le, sizeof(read_no_le)), 0x6700U);
	zassert_equal(sw(read_lc, sizeof(read_lc)), 0x6700U);
	zassert_equal(sw(upd_no_data, sizeof(upd_no_data)), 0x6700U);
	zassert_equal(sw(upd_short, sizeof(upd_short)), 0x6700U);
	zassert_equal(sw(upd_le, sizeof(upd_le)), 0x6700U);
	zassert_equal(sw(upd_ext, sizeof(upd_ext)), 0x6700U, "extended Lc");
	zassert_equal(sw(sel_lc, sizeof(sel_lc)), 0x6700U);
	zassert_equal(sw(sel_no_lc, sizeof(sel_no_lc)), 0x6700U);
	zassert_equal(sw(sel_fid3, sizeof(sel_fid3)), 0x6700U, "a file identifier of 3 bytes");
	/* Longer than the buffer: cut short, refused. */
	big[0] = 0x00;
	big[1] = 0xD6;
	big[2] = 0x00;
	big[3] = 0x02;
	big[4] = 0xFF;
	zassert_equal(sw(big, sizeof(big)), 0x6700U);
	zassert_equal(msg_len, 5U);
	zassert_equal(msg[0], 0x40U, "the message changed");
	zassert_equal(read_bin(0U, 2U), 0x9000U, "the tag goes on");
}

ZTEST(ce_t4t_app, test_the_update_procedure_reports_the_write_once)
{
	const uint8_t zero[2] = {0x00, 0x00};
	const uint8_t body[3] = {0xD0, 0x00, 0x00};
	const uint8_t nlen[2] = {0x00, 0x03};

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(update(0U, zero, sizeof(zero)), 0x9000U);
	zassert_equal(msg_len, 0U);
	zassert_equal(rd.written, 0U, "NLEN 0 is no message");
	zassert_equal(update(2U, body, sizeof(body)), 0x9000U);
	zassert_equal(rd.written, 0U);
	zassert_equal(update(0U, nlen, sizeof(nlen)), 0x9000U);
	zassert_equal(rd.written, 1U);
	zassert_equal(msg_len, 3U);
	zassert_mem_equal(msg, body, sizeof(body));
}

/*
 * ce.h: the write is carried out when the command arrives, and NFCS_EVT_CE_NDEF_WRITTEN follows
 * only once its 9000h has gone out; an answer not sent in time goes out on the reader's R(NAK)
 * (ISO/IEC 14443-4 rule 11), and the event with it, once.
 */
ZTEST(ce_t4t_app, test_the_written_event_waits_for_the_answer_to_go_out)
{
	const uint8_t nlen[2] = {0x00, 0x03};
	uint8_t blk[1 + 5 + sizeof(nlen)];
	uint8_t r_nak[1];
	const struct fake_rf_sent *s;

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	blk[0] = T4P_I | rd.bn;
	blk[1] = 0x00;
	blk[2] = 0xD6;
	blk[3] = 0x00;
	blk[4] = 0x00;
	blk[5] = sizeof(nlen);
	memcpy(&blk[6], nlen, sizeof(nlen));
	fake_rf_fail_next(&ce_fake, FAKE_RF_OP_LISTEN_SEND, -ETIMEDOUT);
	zassert_is_null(t4p_frame(&rd, blk, sizeof(blk)));
	zassert_equal(msg_len, 3U, "the write is carried out on receipt");
	zassert_equal(rd.written, 0U, "an event for an answer that did not go out");
	/* The reader's R(NAK) of its own number gets the 9000h, and the event comes. */
	r_nak[0] = T4P_R_NAK | rd.bn;
	s = t4p_frame(&rd, r_nak, sizeof(r_nak));
	zassert_not_null(s);
	zassert_equal(s->tx[1], 0x90U);
	zassert_equal(s->tx[2], 0x00U);
	zassert_equal(rd.written, 1U);
	/* The answer lost on air and asked for again: no second event. */
	s = t4p_frame(&rd, r_nak, sizeof(r_nak));
	zassert_not_null(s);
	zassert_equal(rd.written, 1U, "a second event for one write");
}

ZTEST(ce_t4t_app, test_one_byte_of_nlen_and_a_write_across_nlen_and_the_message)
{
	const uint8_t low = 0x07;
	const uint8_t across[4] = {0x00, 0x02, 0xAA, 0xBB};

	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(update(1U, &low, 1U), 0x9000U);
	zassert_equal(msg_len, 7U);
	zassert_equal(rd.written, 1U);
	zassert_equal(update(0U, across, sizeof(across)), 0x9000U);
	zassert_equal(msg_len, 2U);
	zassert_equal(msg[0], 0xAAU);
	zassert_equal(msg[1], 0xBBU);
	zassert_equal(rd.written, 2U);
	zassert_equal(read_bin(0U, 4U), 0x9000U);
	zassert_mem_equal(rsp, across, sizeof(across));
}

ZTEST(ce_t4t_app, test_a_long_update_arrives_in_a_chain)
{
	uint8_t data[CAP];
	const uint8_t n = (uint8_t)MIN(CAP, MLC);

	for (size_t i = 0U; i < sizeof(data); i++) {
		data[i] = (uint8_t)(0xA0U ^ i);
	}
	start(&app_tag);
	t4p_select(&rd, NDEF_FID);
	zassert_equal(update(2U, data, n), 0x9000U);
	zassert_mem_equal(msg, data, n);
	if (5U + n > rd.fsc - 3U) {
		zassert_true(rd.reader_chained >= 1U, "not chained");
	}
}

ZTEST_SUITE(ce_t4t_app, NULL, NULL, before, ce_after, NULL);
